/*
 * Xournal++
 *
 * Three-layer ink halo, high-contrast rim, and screen-downward micro-elevation shadow
 * for active canvas selections.
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#include "SelectionInkEffects.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "util/raii/CairoWrappers.h"

namespace xoj::view {

namespace {

constexpr int kGuardBandPx = 14;
constexpr int kMaxContentDimPx = 8192;
constexpr int64_t kFullResMaxContentPixels = 1310720LL;
constexpr int64_t kMediumMaxContentPixels = 3686400LL;
constexpr int kMaxScaledLongEdgePx = 1536;
constexpr int64_t kMaxMaskTotalPixels = 2000000LL;
constexpr int kBlurRadiusPx = 3;

struct SurfaceDeleter {
    void operator()(cairo_surface_t* surf) const noexcept {
        if (surf != nullptr) {
            cairo_surface_destroy(surf);
        }
    }
};
using SurfacePtr = std::unique_ptr<cairo_surface_t, SurfaceDeleter>;

struct PatternDeleter {
    void operator()(cairo_pattern_t* pat) const noexcept {
        if (pat != nullptr) {
            cairo_pattern_destroy(pat);
        }
    }
};
using PatternPtr = std::unique_ptr<cairo_pattern_t, PatternDeleter>;

struct PrecomputedLuts {
    std::array<uint8_t, 256> coverage{};
    std::array<uint8_t, 256> protect{};
};

constexpr PrecomputedLuts buildPrecomputedLuts() noexcept {
    PrecomputedLuts luts{};
    for (int a = 0; a < 256; ++a) {
        const double norm = static_cast<double>(a) / 255.0;

        // coverageLut[a] = round(255 * (1 - (1 - a/255)^6))
        const double inv = 1.0 - norm;
        const double inv2 = inv * inv;
        const double inv6 = inv2 * inv2 * inv2;
        const double cov = 255.0 * (1.0 - inv6);
        luts.coverage[static_cast<size_t>(a)] =
                static_cast<uint8_t>(cov <= 0.0 ? 0 : (cov >= 255.0 ? 255 : static_cast<int>(cov + 0.5)));

        // protectLut[a] = round(255 * smoothstep(0.025, 0.18, a/255))
        constexpr double kEdge0 = 0.025;
        constexpr double kEdge1 = 0.18;
        double u = (norm - kEdge0) / (kEdge1 - kEdge0);
        if (u < 0.0) {
            u = 0.0;
        } else if (u > 1.0) {
            u = 1.0;
        }
        const double s = u * u * (3.0 - 2.0 * u);
        const double prot = 255.0 * s;
        luts.protect[static_cast<size_t>(a)] =
                static_cast<uint8_t>(prot <= 0.0 ? 0 : (prot >= 255.0 ? 255 : static_cast<int>(prot + 0.5)));
    }
    return luts;
}

constexpr PrecomputedLuts kLuts = buildPrecomputedLuts();

SurfacePtr createClearedA8Surface(int width, int height) noexcept {
    if (width <= 0 || height <= 0) {
        return nullptr;
    }
    SurfacePtr surf(cairo_image_surface_create(CAIRO_FORMAT_A8, width, height));
    if (!surf || cairo_surface_status(surf.get()) != CAIRO_STATUS_SUCCESS) {
        return nullptr;
    }
    cairo_surface_flush(surf.get());
    uint8_t* data = cairo_image_surface_get_data(surf.get());
    const int stride = cairo_image_surface_get_stride(surf.get());
    if (data == nullptr || stride < width) {
        return nullptr;
    }
    std::memset(data, 0, static_cast<size_t>(stride) * static_cast<size_t>(height));
    return surf;
}

void computeMaskContentDimensions(int contentW, int contentH, int& outScaledW, int& outScaledH) noexcept {
    const int64_t contentPixels = static_cast<int64_t>(contentW) * static_cast<int64_t>(contentH);
    if (contentPixels <= kFullResMaxContentPixels) {
        outScaledW = contentW;
        outScaledH = contentH;
    } else {
        const double targetArea =
                (contentPixels <= kMediumMaxContentPixels) ? 1310720.0 : 1048576.0;
        const double scaleArea = std::sqrt(targetArea / static_cast<double>(contentPixels));
        const double scaleLongEdge =
                static_cast<double>(kMaxScaledLongEdgePx) / static_cast<double>(std::max(contentW, contentH));
        const double maskScale = std::min({1.0, scaleArea, scaleLongEdge});

        outScaledW = std::clamp(static_cast<int>(std::lround(static_cast<double>(contentW) * maskScale)), 1,
                                kMaxScaledLongEdgePx);
        outScaledH = std::clamp(static_cast<int>(std::lround(static_cast<double>(contentH) * maskScale)), 1,
                                kMaxScaledLongEdgePx);
    }

    while (static_cast<int64_t>(outScaledW + 2 * kGuardBandPx) *
                   static_cast<int64_t>(outScaledH + 2 * kGuardBandPx) >
           kMaxMaskTotalPixels) {
        if (outScaledW >= outScaledH && outScaledW > 1) {
            --outScaledW;
        } else if (outScaledH > 1) {
            --outScaledH;
        } else {
            break;
        }
    }
}

struct SampleSpan {
    int i0 = 0;
    int i1 = 0;
    uint32_t wFirst = 256U;
    uint32_t wLast = 256U;
    uint32_t totalWeight = 256U;
};

void buildSampleSpans(int srcLen, int dstLen, std::vector<SampleSpan>& spans) {
    constexpr double kWeightScale = 256.0;
    spans.resize(static_cast<size_t>(dstLen));
    const double ratio = static_cast<double>(srcLen) / static_cast<double>(dstLen);

    for (int d = 0; d < dstLen; ++d) {
        const double f0 = static_cast<double>(d) * ratio;
        const double f1 = static_cast<double>(d + 1) * ratio;
        const int i0 = static_cast<int>(std::floor(f0));
        const int i1 = std::max(i0 + 1, static_cast<int>(std::ceil(f1)));

        SampleSpan sp{};
        sp.i0 = i0;
        sp.i1 = i1;
        if (i1 - i0 == 1) {
            sp.wFirst = 256U;
            sp.wLast = 256U;
            sp.totalWeight = 256U;
        } else {
            const double ovFirst = std::max(0.0, std::min(f1, static_cast<double>(i0 + 1)) - f0);
            const double ovLast = std::max(0.0, f1 - std::max(f0, static_cast<double>(i1 - 1)));
            sp.wFirst = static_cast<uint32_t>(std::clamp(static_cast<int>( std::lround(ovFirst * kWeightScale)), 1, 256));
            sp.wLast = static_cast<uint32_t>(std::clamp(static_cast<int>(std::lround(ovLast * kWeightScale)), 1, 256));
            const uint32_t midCount = static_cast<uint32_t>(std::max(0, i1 - i0 - 2));
            sp.totalWeight = sp.wFirst + midCount * 256U + sp.wLast;
        }
        spans[static_cast<size_t>(d)] = sp;
    }
}

void dilateHorizontal(const uint8_t* src, uint8_t* dst, int w, int h, int radius) noexcept {
    for (int y = 0; y < h; ++y) {
        const uint8_t* sRow = src + static_cast<size_t>(y) * static_cast<size_t>(w);
        uint8_t* dRow = dst + static_cast<size_t>(y) * static_cast<size_t>(w);

        if (radius == 1 && w > 2) {
            dRow[0] = std::max(sRow[0], sRow[1]);
            for (int x = 1; x < w - 1; ++x) {
                dRow[x] = std::max({sRow[x - 1], sRow[x], sRow[x + 1]});
            }
            dRow[w - 1] = std::max(sRow[w - 2], sRow[w - 1]);
        } else if (radius == 2 && w > 4) {
            for (int x = 0; x < 2; ++x) {
                uint8_t m = 0;
                for (int k = 0; k <= x + 2; ++k) {
                    m = std::max(m, sRow[k]);
                }
                dRow[x] = m;
            }
            for (int x = 2; x < w - 2; ++x) {
                dRow[x] = std::max({sRow[x - 2], sRow[x - 1], sRow[x], sRow[x + 1], sRow[x + 2]});
            }
            for (int x = w - 2; x < w; ++x) {
                uint8_t m = 0;
                for (int k = x - 2; k < w; ++k) {
                    m = std::max(m, sRow[k]);
                }
                dRow[x] = m;
            }
        } else {
            for (int x = 0; x < w; ++x) {
                const int k0 = std::max(0, x - radius);
                const int k1 = std::min(w - 1, x + radius);
                uint8_t m = 0;
                for (int k = k0; k <= k1; ++k) {
                    m = std::max(m, sRow[k]);
                }
                dRow[x] = m;
            }
        }
    }
}

void dilateVertical(const uint8_t* src, uint8_t* dst, int w, int h, int radius) noexcept {
    const size_t rowBytes = static_cast<size_t>(w);
    for (int y = 0; y < h; ++y) {
        uint8_t* dRow = dst + static_cast<size_t>(y) * rowBytes;
        const int y0 = std::max(0, y - radius);
        const int y1 = std::min(h - 1, y + radius);
        std::memcpy(dRow, src + static_cast<size_t>(y0) * rowBytes, rowBytes);
        for (int ky = y0 + 1; ky <= y1; ++ky) {
            const uint8_t* sRow = src + static_cast<size_t>(ky) * rowBytes;
            for (int x = 0; x < w; ++x) {
                dRow[x] = std::max(dRow[x], sRow[x]);
            }
        }
    }
}

void dilateSeparable(const uint8_t* src, uint8_t* tmp, uint8_t* dst, int w, int h, int radius) noexcept {
    dilateHorizontal(src, tmp, w, h, radius);
    dilateVertical(tmp, dst, w, h, radius);
}

void boxBlurHorizontal1Pass(const uint8_t* src, uint8_t* dst, int w, int h, int radius) noexcept {
    const uint32_t win = static_cast<uint32_t>(2 * radius + 1);
    const uint32_t halfWin = static_cast<uint32_t>(radius);

    for (int y = 0; y < h; ++y) {
        const uint8_t* sRow = src + static_cast<size_t>(y) * static_cast<size_t>(w);
        uint8_t* dRow = dst + static_cast<size_t>(y) * static_cast<size_t>(w);

        uint32_t acc = 0;
        const int initEnd = std::min(w - 1, radius);
        for (int k = 0; k <= initEnd; ++k) {
            acc += sRow[k];
        }

        if (w > 2 * radius + 1) {
            int x = 0;
            for (; x < radius; ++x) {
                dRow[x] = static_cast<uint8_t>((acc + halfWin) / win);
                acc += sRow[x + radius + 1];
            }
            for (; x < w - radius - 1; ++x) {
                dRow[x] = static_cast<uint8_t>((acc + halfWin) / win);
                acc += static_cast<uint32_t>(sRow[x + radius + 1]) - static_cast<uint32_t>(sRow[x - radius]);
            }
            for (; x < w; ++x) {
                dRow[x] = static_cast<uint8_t>((acc + halfWin) / win);
                acc -= sRow[x - radius];
            }
        } else {
            for (int x = 0; x < w; ++x) {
                dRow[x] = static_cast<uint8_t>((acc + halfWin) / win);
                const int outIdx = x - radius;
                if (outIdx >= 0) {
                    acc -= sRow[outIdx];
                }
                const int inIdx = x + radius + 1;
                if (inIdx < w) {
                    acc += sRow[inIdx];
                }
            }
        }
    }
}

void boxBlurVertical1Pass(const uint8_t* src, uint8_t* dst, uint32_t* colAcc, int w, int h, int radius) noexcept {
    const uint32_t win = static_cast<uint32_t>(2 * radius + 1);
    const uint32_t halfWin = static_cast<uint32_t>(radius);
    const size_t rowStride = static_cast<size_t>(w);

    std::memset(colAcc, 0, rowStride * sizeof(uint32_t));
    const int initEnd = std::min(h - 1, radius);
    for (int ky = 0; ky <= initEnd; ++ky) {
        const uint8_t* sRow = src + static_cast<size_t>(ky) * rowStride;
        for (int x = 0; x < w; ++x) {
            colAcc[x] += sRow[x];
        }
    }

    for (int y = 0; y < h; ++y) {
        uint8_t* dRow = dst + static_cast<size_t>(y) * rowStride;
        for (int x = 0; x < w; ++x) {
            dRow[x] = static_cast<uint8_t>((colAcc[x] + halfWin) / win);
        }

        const int outY = y - radius;
        const int inY = y + radius + 1;
        if (outY >= 0 && inY < h) {
            const uint8_t* outRow = src + static_cast<size_t>(outY) * rowStride;
            const uint8_t* inRow = src + static_cast<size_t>(inY) * rowStride;
            for (int x = 0; x < w; ++x) {
                colAcc[x] += static_cast<uint32_t>(inRow[x]) - static_cast<uint32_t>(outRow[x]);
            }
        } else {
            if (outY >= 0) {
                const uint8_t* outRow = src + static_cast<size_t>(outY) * rowStride;
                for (int x = 0; x < w; ++x) {
                    colAcc[x] -= outRow[x];
                }
            }
            if (inY < h) {
                const uint8_t* inRow = src + static_cast<size_t>(inY) * rowStride;
                for (int x = 0; x < w; ++x) {
                    colAcc[x] += inRow[x];
                }
            }
        }
    }
}

void boxBlur3Pass(const uint8_t* src, uint8_t* bufA, uint8_t* bufB, uint32_t* colAcc, int w, int h,
                  int radius) noexcept {
    boxBlurHorizontal1Pass(src, bufA, w, h, radius);
    boxBlurVertical1Pass(bufA, bufB, colAcc, w, h, radius);

    boxBlurHorizontal1Pass(bufB, bufA, w, h, radius);
    boxBlurVertical1Pass(bufA, bufB, colAcc, w, h, radius);

    boxBlurHorizontal1Pass(bufB, bufA, w, h, radius);
    boxBlurVertical1Pass(bufA, bufB, colAcc, w, h, radius);
}

void buildRimSurfaceFromRaw(const uint8_t* rawRim, uint16_t* tmp16, const uint8_t* bufK, cairo_surface_t* rimSurf,
                            int w, int h) noexcept {
    // Gentle 1-pass separable [1, 4, 1] anti-aliased smoothing with peak-preserving normalization
    // so a 1px contour ring stays crisp and bright while diagonal staircases smooth out cleanly.
    for (int y = 0; y < h; ++y) {
        const uint8_t* sRow = rawRim + static_cast<size_t>(y) * static_cast<size_t>(w);
        uint16_t* tRow = tmp16 + static_cast<size_t>(y) * static_cast<size_t>(w);
        if (w == 1) {
            tRow[0] = static_cast<uint16_t>(4U * sRow[0]);
        } else {
            tRow[0] = static_cast<uint16_t>(4U * sRow[0] + sRow[1]);
            for (int x = 1; x < w - 1; ++x) {
                tRow[x] = static_cast<uint16_t>(sRow[x - 1] + 4U * sRow[x] + sRow[x + 1]);
            }
            tRow[w - 1] = static_cast<uint16_t>(sRow[w - 2] + 4U * sRow[w - 1]);
        }
    }

    uint8_t* dstData = cairo_image_surface_get_data(rimSurf);
    const int dstStride = cairo_image_surface_get_stride(rimSurf);
    const size_t rowW = static_cast<size_t>(w);

    for (int y = 0; y < h; ++y) {
        const uint16_t* prevRow = (y > 0) ? (tmp16 + static_cast<size_t>(y - 1) * rowW) : nullptr;
        const uint16_t* currRow = tmp16 + static_cast<size_t>(y) * rowW;
        const uint16_t* nextRow = (y + 1 < h) ? (tmp16 + static_cast<size_t>(y + 1) * rowW) : nullptr;
        const uint8_t* kRow = bufK + static_cast<size_t>(y) * rowW;
        uint8_t* outRow = dstData + static_cast<ptrdiff_t>(y) * dstStride;

        for (int x = 0; x < w; ++x) {
            uint32_t sum = 4U * static_cast<uint32_t>(currRow[x]);
            if (prevRow != nullptr) {
                sum += prevRow[x];
            }
            if (nextRow != nullptr) {
                sum += nextRow[x];
            }
            if (sum == 0U) {
                outRow[x] = 0U;
                continue;
            }
            const uint32_t smoothed = std::min<uint32_t>(255U, (sum * 29U + 360U) / 720U);
            const uint32_t invK = 255U - static_cast<uint32_t>(kRow[x]);
            outRow[x] = static_cast<uint8_t>((smoothed * invK + 127U) / 255U);
        }
    }
    cairo_surface_mark_dirty(rimSurf);
}

struct RGBAColor {
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
    double a = 1.0;
};

struct VisualRecipe {
    RGBAColor rim{};
    RGBAColor halo{};
    RGBAColor shadow{};
};

VisualRecipe resolveVisualRecipe(const SelectionEffectInput& input) noexcept {
    const double selR = std::clamp(input.selectionColor.red, 0.0, 1.0);
    const double selG = std::clamp(input.selectionColor.green, 0.0, 1.0);
    const double selB = std::clamp(input.selectionColor.blue, 0.0, 1.0);

    VisualRecipe recipe{};
    switch (input.backdrop) {
        case SelectionBackdrop::Light:
            recipe.rim = {1.0, 1.0, 1.0, 0.78};
            recipe.halo = {selR, selG, selB, 0.44};
            recipe.shadow = {0x10 / 255.0, 0x24 / 255.0, 0x42 / 255.0, 0.15};
            break;

        case SelectionBackdrop::Warm:
            recipe.rim = {0xFF / 255.0, 0xFC / 255.0, 0xF2 / 255.0, 0.72};
            recipe.halo = {selR, selG, selB, 0.40};
            recipe.shadow = {0x30 / 255.0, 0x29 / 255.0, 0x1F / 255.0, 0.13};
            break;

        case SelectionBackdrop::Dark: {
            recipe.rim = {0xDC / 255.0, 0xEB / 255.0, 0xFF / 255.0, 0.58};
            const bool isDefaultBlue = (std::abs(selR - 0.16) < 0.08 && std::abs(selG - 0.37) < 0.08 &&
                                        std::abs(selB - 0.81) < 0.08);
            if (isDefaultBlue) {
                recipe.halo = {0x69 / 255.0, 0xA8 / 255.0, 1.0, 0.48};
            } else {
                recipe.halo = {std::clamp(selR * 0.62 + 0.38, 0.0, 1.0),
                               std::clamp(selG * 0.62 + 0.38, 0.0, 1.0),
                               std::clamp(selB * 0.62 + 0.38, 0.0, 1.0), 0.48};
            }
            recipe.shadow = {0.0, 0.0, 0.0, 0.22};
            break;
        }
    }

    if (input.singleOpaqueImage) {
        recipe.halo.a = 0.25;
    }
    return recipe;
}

PatternPtr makeBilinearMaskPattern(cairo_surface_t* maskSurface) noexcept {
    if (maskSurface == nullptr) {
        return nullptr;
    }
    PatternPtr pat(cairo_pattern_create_for_surface(maskSurface));
    if (!pat || cairo_pattern_status(pat.get()) != CAIRO_STATUS_SUCCESS) {
        return nullptr;
    }
    cairo_pattern_set_filter(pat.get(), CAIRO_FILTER_BILINEAR);
    cairo_pattern_set_extend(pat.get(), CAIRO_EXTEND_NONE);
    return pat;
}

void drawMaskAt(cairo_t* cr, cairo_pattern_t* maskPattern, double baseX, double baseY, double effScaleX,
                double effScaleY, cairo_operator_t op, const RGBAColor& color) noexcept {
    xoj::util::CairoSaveGuard guard(cr);
    cairo_translate(cr, baseX, baseY);
    cairo_scale(cr, effScaleX, effScaleY);
    cairo_set_operator(cr, op);
    cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a);
    cairo_mask(cr, maskPattern);
}

}  // namespace

struct SelectionInkEffects::Impl {
    struct CacheKey {
        int contentWidthPx = 0;
        int contentHeightPx = 0;
        bool flipX = false;
        bool flipY = false;
        bool singleOpaqueImage = false;
        uint64_t contentRevision = 0;

        bool operator==(const CacheKey& other) const noexcept {
            return contentWidthPx == other.contentWidthPx && contentHeightPx == other.contentHeightPx &&
                   flipX == other.flipX && flipY == other.flipY && singleOpaqueImage == other.singleOpaqueImage &&
                   contentRevision == other.contentRevision;
        }
    };

    bool valid = false;
    bool hasVisibleInk = false;
    CacheKey key{};
    int scaledContentW = 0;
    int scaledContentH = 0;
    int maskW = 0;
    int maskH = 0;

    SurfacePtr rimMask;
    SurfacePtr haloMask;
    SurfacePtr shadowSeedMask;
    SurfacePtr protectMask;

    uint64_t buildCount = 0;
    double lastBuildDurationUs = 0.0;

    // Reusable scratch buffers to eliminate per-rebuild heap churn
    std::vector<uint8_t> bufM;
    std::vector<uint8_t> bufK;
    std::vector<uint8_t> bufA;
    std::vector<uint8_t> bufB;
    std::vector<uint16_t> bufTmp16;
    std::vector<uint32_t> colAcc;
    std::vector<SampleSpan> spansX;
    std::vector<SampleSpan> spansY;

    void resetState() noexcept {
        valid = false;
        hasVisibleInk = false;
        key = CacheKey{};
        scaledContentW = 0;
        scaledContentH = 0;
        maskW = 0;
        maskH = 0;
        rimMask.reset();
        haloMask.reset();
        shadowSeedMask.reset();
        protectMask.reset();
    }
};

SelectionInkEffects::SelectionInkEffects(): impl(std::make_unique<Impl>()) {}

SelectionInkEffects::~SelectionInkEffects() = default;

void SelectionInkEffects::clear() noexcept {
    if (this->impl) {
        this->impl->resetState();
    }
}

bool SelectionInkEffects::isValid() const noexcept { return this->impl && this->impl->valid; }

int SelectionInkEffects::getGuardBandPx() const noexcept { return kGuardBandPx; }

uint64_t SelectionInkEffects::getBuildCount() const noexcept {
    return this->impl ? this->impl->buildCount : 0ULL;
}

double SelectionInkEffects::getLastBuildDurationUs() const noexcept {
    return this->impl ? this->impl->lastBuildDurationUs : 0.0;
}

SelectionBackdrop SelectionInkEffects::classifyBackdrop(Color effectiveBgColor, bool darkUiActive) noexcept {
    const double lum = effectiveBgColor.getRelativeLuminance();
    if (lum < 0.35 || (darkUiActive && lum < 0.50)) {
        return SelectionBackdrop::Dark;
    }
    const int redMinusBlue = static_cast<int>(effectiveBgColor.red) - static_cast<int>(effectiveBgColor.blue);
    if (redMinusBlue > 14 && lum > 0.72) {
        return SelectionBackdrop::Warm;
    }
    return SelectionBackdrop::Light;
}

bool SelectionInkEffects::ensureBuilt(cairo_surface_t* cleanContentArgb32, const SelectionEffectInput& input) {
    if (!this->impl) {
        return false;
    }

    if (cleanContentArgb32 == nullptr || cairo_surface_status(cleanContentArgb32) != CAIRO_STATUS_SUCCESS ||
        cairo_surface_get_type(cleanContentArgb32) != CAIRO_SURFACE_TYPE_IMAGE ||
        cairo_image_surface_get_format(cleanContentArgb32) != CAIRO_FORMAT_ARGB32) {
        clear();
        return false;
    }

    cairo_surface_flush(cleanContentArgb32);

    const int surfW = cairo_image_surface_get_width(cleanContentArgb32);
    const int surfH = cairo_image_surface_get_height(cleanContentArgb32);
    if (surfW <= 0 || surfH <= 0 || surfW > kMaxContentDimPx || surfH > kMaxContentDimPx) {
        clear();
        return false;
    }

    int effectiveW = surfW;
    int effectiveH = surfH;
    if (input.contentWidthPx != 0 || input.contentHeightPx != 0) {
        if (input.contentWidthPx <= 0 || input.contentHeightPx <= 0 || input.contentWidthPx > kMaxContentDimPx ||
            input.contentHeightPx > kMaxContentDimPx || input.contentWidthPx != surfW ||
            input.contentHeightPx != surfH) {
            clear();
            return false;
        }
        effectiveW = input.contentWidthPx;
        effectiveH = input.contentHeightPx;
    }

    const Impl::CacheKey candidateKey{effectiveW, effectiveH, input.flipX, input.flipY, input.singleOpaqueImage,
                                      input.contentRevision};
    if (this->impl->valid && this->impl->key == candidateKey) {
        return true;
    }

    const auto tStart = std::chrono::steady_clock::now();

    const uint8_t* srcData = cairo_image_surface_get_data(cleanContentArgb32);
    const int srcStride = cairo_image_surface_get_stride(cleanContentArgb32);
    if (srcData == nullptr || srcStride < effectiveW * 4) {
        clear();
        return false;
    }

    int scaledW = 0;
    int scaledH = 0;
    computeMaskContentDimensions(effectiveW, effectiveH, scaledW, scaledH);

    const int totalW = scaledW + 2 * kGuardBandPx;
    const int totalH = scaledH + 2 * kGuardBandPx;

    SurfacePtr newRim = createClearedA8Surface(totalW, totalH);
    SurfacePtr newHalo = createClearedA8Surface(totalW, totalH);
    SurfacePtr newShadowSeed = createClearedA8Surface(totalW, totalH);
    SurfacePtr newProtect = createClearedA8Surface(totalW, totalH);
    if (!newRim || !newHalo || !newShadowSeed || !newProtect) {
        clear();
        return false;
    }

    const size_t totalMaskPixels = static_cast<size_t>(totalW) * static_cast<size_t>(totalH);
    this->impl->bufM.assign(totalMaskPixels, 0U);
    this->impl->bufK.assign(totalMaskPixels, 0U);
    this->impl->bufA.resize(totalMaskPixels);
    this->impl->bufB.resize(totalMaskPixels);
    this->impl->bufTmp16.resize(totalMaskPixels);
    this->impl->colAcc.resize(static_cast<size_t>(totalW));

    uint8_t* protectData = cairo_image_surface_get_data(newProtect.get());
    const int protectStride = cairo_image_surface_get_stride(newProtect.get());

    bool anyNonZeroAlpha = false;

    if (scaledW == effectiveW && scaledH == effectiveH) {
        for (int y = 0; y < effectiveH; ++y) {
            const uint8_t* srcRow = srcData + static_cast<ptrdiff_t>(y) * srcStride;
            const size_t dstRowOffset =
                    static_cast<size_t>(y + kGuardBandPx) * static_cast<size_t>(totalW) + static_cast<size_t>(kGuardBandPx);
            uint8_t* mRow = this->impl->bufM.data() + dstRowOffset;
            uint8_t* kRow = this->impl->bufK.data() + dstRowOffset;
            uint8_t* pRow = protectData + static_cast<ptrdiff_t>(y + kGuardBandPx) * protectStride + kGuardBandPx;

            uint8_t rowOr = 0U;
            for (int x = 0; x < effectiveW; ++x) {
                uint32_t px = 0U;
                std::memcpy(&px, srcRow + static_cast<ptrdiff_t>(x) * 4, 4);
                const uint8_t alpha = static_cast<uint8_t>(px >> 24U);
                rowOr |= alpha;
                mRow[x] = kLuts.coverage[alpha];
                const uint8_t kVal = kLuts.protect[alpha];
                kRow[x] = kVal;
                pRow[x] = kVal;
            }
            if (rowOr != 0U) {
                anyNonZeroAlpha = true;
            }
        }
    } else {
        buildSampleSpans(effectiveW, scaledW, this->impl->spansX);
        buildSampleSpans(effectiveH, scaledH, this->impl->spansY);

        for (int dy = 0; dy < scaledH; ++dy) {
            const SampleSpan& sy = this->impl->spansY[static_cast<size_t>(dy)];
            const size_t dstRowOffset =
                    static_cast<size_t>(dy + kGuardBandPx) * static_cast<size_t>(totalW) + static_cast<size_t>(kGuardBandPx);
            uint8_t* mRow = this->impl->bufM.data() + dstRowOffset;
            uint8_t* kRow = this->impl->bufK.data() + dstRowOffset;
            uint8_t* pRow = protectData + static_cast<ptrdiff_t>(dy + kGuardBandPx) * protectStride + kGuardBandPx;

            uint8_t rowOr = 0U;
            for (int dx = 0; dx < scaledW; ++dx) {
                const SampleSpan& sx = this->impl->spansX[static_cast<size_t>(dx)];
                uint64_t weightedSum = 0ULL;
                uint8_t maxAlpha = 0U;

                for (int iy = sy.i0; iy < sy.i1; ++iy) {
                    if (iy < 0 || iy >= effectiveH) {
                        continue;
                    }
                    const uint32_t wy = (iy == sy.i0) ? sy.wFirst : ((iy == sy.i1 - 1) ? sy.wLast : 256U);
                    const uint8_t* srcRow = srcData + static_cast<ptrdiff_t>(iy) * srcStride;

                    uint32_t rowSum = 0U;
                    for (int ix = sx.i0; ix < sx.i1; ++ix) {
                        if (ix < 0 || ix >= effectiveW) {
                            continue;
                        }
                        uint32_t px = 0U;
                        std::memcpy(&px, srcRow + static_cast<ptrdiff_t>(ix) * 4, 4);
                        const uint8_t alpha = static_cast<uint8_t>(px >> 24U);
                        if (alpha == 0U) {
                            continue;
                        }
                        maxAlpha = std::max(maxAlpha, alpha);
                        const uint32_t wx = (ix == sx.i0) ? sx.wFirst : ((ix == sx.i1 - 1) ? sx.wLast : 256U);
                        rowSum += static_cast<uint32_t>(alpha) * wx;
                    }
                    weightedSum += static_cast<uint64_t>(rowSum) * static_cast<uint64_t>(wy);
                }

                if (maxAlpha == 0U) {
                    continue;
                }
                const double totalAreaWeight =
                        static_cast<double>(sx.totalWeight) * static_cast<double>(sy.totalWeight);
                const double meanAlpha = static_cast<double>(weightedSum) / totalAreaWeight;
                const int blended = std::clamp(
                        static_cast<int>(std::lround(0.78 * meanAlpha + 0.22 * static_cast<double>(maxAlpha))), 0, 255);
                const auto blendedIdx = static_cast<uint8_t>(blended);
                rowOr |= maxAlpha;
                mRow[dx] = kLuts.coverage[blendedIdx];
                const uint8_t kVal = kLuts.protect[maxAlpha];
                kRow[dx] = kVal;
                pRow[dx] = kVal;
            }
            if (rowOr != 0U) {
                anyNonZeroAlpha = true;
            }
        }
    }

    cairo_surface_mark_dirty(newProtect.get());

    if (anyNonZeroAlpha) {
        // 1. rimMask: dilate(M, r=1) - M -> gentle 1-pass smooth -> hollow interior via (255 - K)/255
        dilateSeparable(this->impl->bufM.data(), this->impl->bufA.data(), this->impl->bufB.data(), totalW, totalH, 1);
        for (size_t i = 0; i < totalMaskPixels; ++i) {
            const uint8_t d1 = this->impl->bufB[i];
            const uint8_t m0 = this->impl->bufM[i];
            this->impl->bufA[i] = (d1 > m0) ? static_cast<uint8_t>(d1 - m0) : 0U;
        }
        buildRimSurfaceFromRaw(this->impl->bufA.data(), this->impl->bufTmp16.data(), this->impl->bufK.data(),
                               newRim.get(), totalW, totalH);

        // 2. haloMask: dilate(M, r=2) -> 3-pass separable box blur -> hollow interior via (255 - K)/255
        dilateSeparable(this->impl->bufM.data(), this->impl->bufA.data(), this->impl->bufB.data(), totalW, totalH, 2);
        boxBlur3Pass(this->impl->bufB.data(), this->impl->bufA.data(), this->impl->bufB.data(),
                     this->impl->colAcc.data(), totalW, totalH, kBlurRadiusPx);
        {
            uint8_t* haloData = cairo_image_surface_get_data(newHalo.get());
            const int haloStride = cairo_image_surface_get_stride(newHalo.get());
            for (int y = 0; y < totalH; ++y) {
                const uint8_t* bRow = this->impl->bufB.data() + static_cast<size_t>(y) * static_cast<size_t>(totalW);
                const uint8_t* kRow = this->impl->bufK.data() + static_cast<size_t>(y) * static_cast<size_t>(totalW);
                uint8_t* dstRow = haloData + static_cast<ptrdiff_t>(y) * haloStride;
                for (int x = 0; x < totalW; ++x) {
                    const uint32_t invK = 255U - static_cast<uint32_t>(kRow[x]);
                    dstRow[x] = static_cast<uint8_t>((static_cast<uint32_t>(bRow[x]) * invK + 127U) / 255U);
                }
            }
            cairo_surface_mark_dirty(newHalo.get());
        }

        // 3. shadowSeedMask: 3-pass separable box blur on M (unshifted, unhollowed)
        boxBlur3Pass(this->impl->bufM.data(), this->impl->bufA.data(), this->impl->bufB.data(),
                     this->impl->colAcc.data(), totalW, totalH, kBlurRadiusPx);
        {
            uint8_t* shadowData = cairo_image_surface_get_data(newShadowSeed.get());
            const int shadowStride = cairo_image_surface_get_stride(newShadowSeed.get());
            const size_t rowBytes = static_cast<size_t>(totalW);
            for (int y = 0; y < totalH; ++y) {
                const uint8_t* bRow = this->impl->bufB.data() + static_cast<size_t>(y) * rowBytes;
                uint8_t* dstRow = shadowData + static_cast<ptrdiff_t>(y) * shadowStride;
                std::memcpy(dstRow, bRow, rowBytes);
            }
            cairo_surface_mark_dirty(newShadowSeed.get());
        }
    } else {
        cairo_surface_mark_dirty(newRim.get());
        cairo_surface_mark_dirty(newHalo.get());
        cairo_surface_mark_dirty(newShadowSeed.get());
    }

    const auto tEnd = std::chrono::steady_clock::now();
    const double elapsedUs =
            std::chrono::duration<double, std::micro>(tEnd - tStart).count();

    this->impl->valid = true;
    this->impl->hasVisibleInk = anyNonZeroAlpha;
    this->impl->key = candidateKey;
    this->impl->scaledContentW = scaledW;
    this->impl->scaledContentH = scaledH;
    this->impl->maskW = totalW;
    this->impl->maskH = totalH;
    this->impl->rimMask = std::move(newRim);
    this->impl->haloMask = std::move(newHalo);
    this->impl->shadowSeedMask = std::move(newShadowSeed);
    this->impl->protectMask = std::move(newProtect);
    ++this->impl->buildCount;
    this->impl->lastBuildDurationUs = elapsedUs;

    return true;
}

void SelectionInkEffects::paintUnderlay(cairo_t* cr, double contentOriginX, double contentOriginY, double scaleX,
                                        double scaleY, double rotationRad, const SelectionEffectInput& input) const {
    if (cr == nullptr || cairo_status(cr) != CAIRO_STATUS_SUCCESS || !isValid()) {
        return;
    }
    if (!this->impl->hasVisibleInk || this->impl->scaledContentW <= 0 || this->impl->scaledContentH <= 0 ||
        this->impl->key.contentWidthPx <= 0 || this->impl->key.contentHeightPx <= 0) {
        return;
    }
    if (!std::isfinite(contentOriginX) || !std::isfinite(contentOriginY) || !std::isfinite(scaleX) ||
        !std::isfinite(scaleY) || !std::isfinite(rotationRad)) {
        return;
    }
    if (std::abs(scaleX) < 1e-6 || std::abs(scaleY) < 1e-6) {
        return;
    }

    xoj::util::CairoSaveGuard outerGuard(cr);

    const double maskToContentX =
            static_cast<double>(this->impl->key.contentWidthPx) / static_cast<double>(this->impl->scaledContentW);
    const double maskToContentY =
            static_cast<double>(this->impl->key.contentHeightPx) / static_cast<double>(this->impl->scaledContentH);
    const double effScaleX = scaleX * maskToContentX;
    const double effScaleY = scaleY * maskToContentY;
    if (!std::isfinite(effScaleX) || !std::isfinite(effScaleY) || std::abs(effScaleX) < 1e-6 ||
        std::abs(effScaleY) < 1e-6) {
        return;
    }

    // Mask pixel (kGuardBandPx, kGuardBandPx) maps strictly to (contentOriginX, contentOriginY).
    const double baseX = contentOriginX - static_cast<double>(kGuardBandPx) * effScaleX;
    const double baseY = contentOriginY - static_cast<double>(kGuardBandPx) * effScaleY;

    // Inverse-rotate screen-downward offset (0, +shadowPx) by -rotationRad into the rotated cr frame.
    const double shadowPx = input.singleOpaqueImage ? 2.0 : 1.6;
    const double offX = shadowPx * std::sin(rotationRad);
    const double offY = shadowPx * std::cos(rotationRad);

    const VisualRecipe recipe = resolveVisualRecipe(input);

    // 1. Screen-downward micro-elevation shadow isolated inside a temporary ALPHA group
    //    so CAIRO_OPERATOR_DEST_OUT never touches the main page canvas.
    PatternPtr seedPat = makeBilinearMaskPattern(this->impl->shadowSeedMask.get());
    PatternPtr protectPat = makeBilinearMaskPattern(this->impl->protectMask.get());
    if (seedPat && protectPat) {
        xoj::util::CairoSaveGuard shadowClipGuard(cr);

        const double endX = baseX + static_cast<double>(this->impl->maskW) * effScaleX;
        const double endY = baseY + static_cast<double>(this->impl->maskH) * effScaleY;
        const double minX = std::min(baseX, endX);
        const double maxX = std::max(baseX, endX);
        const double minY = std::min(baseY, endY);
        const double maxY = std::max(baseY, endY);

        const double clipX0 = std::min(minX, minX + offX) - 2.0;
        const double clipY0 = std::min(minY, minY + offY) - 2.0;
        const double clipX1 = std::max(maxX, maxX + offX) + 2.0;
        const double clipY1 = std::max(maxY, maxY + offY) + 2.0;
        cairo_rectangle(cr, clipX0, clipY0, clipX1 - clipX0, clipY1 - clipY0);
        cairo_clip(cr);

        cairo_push_group_with_content(cr, CAIRO_CONTENT_ALPHA);
        drawMaskAt(cr, seedPat.get(), baseX + offX, baseY + offY, effScaleX, effScaleY, CAIRO_OPERATOR_OVER,
                   RGBAColor{0.0, 0.0, 0.0, 1.0});
        drawMaskAt(cr, protectPat.get(), baseX, baseY, effScaleX, effScaleY, CAIRO_OPERATOR_DEST_OUT,
                   RGBAColor{0.0, 0.0, 0.0, 1.0});

        cairo_pop_group_to_source(cr);
        PatternPtr shadowGroupPat(cairo_pattern_reference(cairo_get_source(cr)));
        if (shadowGroupPat && cairo_pattern_status(shadowGroupPat.get()) == CAIRO_STATUS_SUCCESS &&
            cairo_pattern_get_type(shadowGroupPat.get()) == CAIRO_PATTERN_TYPE_SURFACE) {
            cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
            cairo_set_source_rgba(cr, recipe.shadow.r, recipe.shadow.g, recipe.shadow.b, recipe.shadow.a);
            cairo_mask(cr, shadowGroupPat.get());
        }
    }

    // 2. Soft theme halo at unshifted origin
    if (PatternPtr haloPat = makeBilinearMaskPattern(this->impl->haloMask.get())) {
        drawMaskAt(cr, haloPat.get(), baseX, baseY, effScaleX, effScaleY, CAIRO_OPERATOR_OVER, recipe.halo);
    }

    // 3. High-contrast separation rim right beneath actual content
    if (PatternPtr rimPat = makeBilinearMaskPattern(this->impl->rimMask.get())) {
        drawMaskAt(cr, rimPat.get(), baseX, baseY, effScaleX, effScaleY, CAIRO_OPERATOR_OVER, recipe.rim);
    }
}

}  // namespace xoj::view
