#include "PopplerGlibPage.h"

#include <algorithm>  // for max, min
#include <cmath>      // for abs, floor, ceil, isfinite
#include <cstdlib>    // for abs, NULL, ptrdiff_t
#include <limits>     // for numeric_limits
#include <memory>     // for make_unique
#include <sstream>    // for operator<<, ostringstream, bas...
#include <vector>     // for vector

#include <glib.h>          // for g_free, g_utf8_offset_to_pointer
#include <poppler-page.h>  // for _PopplerRectangle, _PopplerLin...
#include <poppler.h>       // for PopplerRectangle, g_object_ref

#include "pdf/base/XojPdfAction.h"     // for XojPdfAction
#include "pdf/base/XojPdfPage.h"       // for XojPdfRectangle, XojPdfPage::Link
#include "util/Assert.h"               // for xoj_assert
#include "util/GListView.h"            // for GListView, GListView<>::GListV...
#include "util/raii/CLibrariesSPtr.h"  // for adopt
#include "util/raii/CairoWrappers.h"   // for CairoRegionSPtr

#include "PopplerGlibAction.h"  // for PopplerGlibAction
#include "cairo.h"              // for cairo_region_create, cairo_reg...

PopplerGlibPage::PopplerGlibPage(PopplerPage* page, PopplerDocument* parentDoc,
                                 std::shared_ptr<std::recursive_mutex> mutex):
        page(page), document(parentDoc), mutex(mutex) {
    if (page != nullptr) {
        std::lock_guard guard(*this->mutex);
        g_object_ref(page);
    }
}

PopplerGlibPage::PopplerGlibPage(const PopplerGlibPage& other):
        page(nullptr), document(other.document), mutex(other.mutex) {
    if (mutex) {
        std::lock_guard<std::recursive_mutex> guard(*mutex);
        page = other.page;
        if (page != nullptr) {
            g_object_ref(page);
        }
    } else {
        page = other.page;
        if (page != nullptr) {
            g_object_ref(page);
        }
    }
}

PopplerGlibPage::~PopplerGlibPage() {
    if (mutex) {
        std::lock_guard<std::recursive_mutex> guard(*mutex);
        if (page) {
            g_object_unref(page);
            page = nullptr;
        }
    } else if (page) {
        g_object_unref(page);
        page = nullptr;
    }
}

PopplerGlibPage& PopplerGlibPage::operator=(const PopplerGlibPage& other) {
    if (&other == this) {
        return *this;
    }
    PopplerPage* oldPage = page;
    std::shared_ptr<std::recursive_mutex> oldMutex = mutex;
    page = nullptr;

    if (oldPage) {
        if (oldMutex) {
            std::lock_guard<std::recursive_mutex> guard(*oldMutex);
            g_object_unref(oldPage);
        } else {
            g_object_unref(oldPage);
        }
    }

    auto newMutex = other.mutex;
    PopplerPage* newPage = nullptr;
    PopplerDocument* newDoc = nullptr;
    if (newMutex) {
        std::lock_guard<std::recursive_mutex> guard(*newMutex);
        newPage = other.page;
        newDoc = other.document;
        if (newPage != nullptr) {
            g_object_ref(newPage);
        }
    } else {
        newPage = other.page;
        newDoc = other.document;
        if (newPage != nullptr) {
            g_object_ref(newPage);
        }
    }

    page = newPage;
    document = newDoc;
    mutex = std::move(newMutex);

    return *this;
}

auto PopplerGlibPage::getWidth() const -> double {
    std::lock_guard guard(*mutex);
    double width = 0;
    poppler_page_get_size(const_cast<PopplerPage*>(page), &width, nullptr);

    return width;
}

auto PopplerGlibPage::getHeight() const -> double {
    std::lock_guard guard(*mutex);
    double height = 0;
    poppler_page_get_size(const_cast<PopplerPage*>(page), nullptr, &height);

    return height;
}

void PopplerGlibPage::render(cairo_t* cr) const {
    std::lock_guard guard(*mutex);
    cairo_save(cr);
    cairo_set_source_rgb(cr, 1., 1., 1.);
    cairo_paint(cr);
    poppler_page_render(page, cr);
    cairo_restore(cr);
}

void PopplerGlibPage::renderForPrinting(cairo_t* cr) const {
    std::lock_guard guard(*mutex);
    poppler_page_render_for_printing(page, cr);
}

auto PopplerGlibPage::getPageId() const -> int {
    std::lock_guard guard(*mutex);
    return poppler_page_get_index(page);
}

auto PopplerGlibPage::getPageLabel() const -> std::string {
    std::lock_guard guard(*mutex);
    gchar* label{poppler_page_get_label(page)};
    std::string cpp_label{label ? label : ""};
    g_free(label);
    return cpp_label;
}

auto PopplerGlibPage::findText(const std::string& text) -> std::vector<XojPdfRectangle> {
    return findTextCase(text, false);
}

auto PopplerGlibPage::findTextCase(const std::string& text, bool caseSensitive) -> std::vector<XojPdfRectangle> {
    std::lock_guard guard(*mutex);
    std::vector<XojPdfRectangle> findings;

    double height = getHeight();
    const PopplerFindFlags flags = caseSensitive ? POPPLER_FIND_CASE_SENSITIVE : POPPLER_FIND_DEFAULT;
    GList* matches = poppler_page_find_text_with_options(page, text.c_str(), flags);
    for (auto& rect: GListView<PopplerRectangle>(matches)) {
        findings.emplace_back(rect.x1, height - rect.y2, rect.x2, height - rect.y1);
        poppler_rectangle_free(&rect);
    }
    g_list_free(matches);

    return findings;
}

auto getPopplerSelectionStyle(XojPdfPageSelectionStyle style) -> PopplerSelectionStyle {
    switch (style) {
        case XojPdfPageSelectionStyle::Word:
            return POPPLER_SELECTION_WORD;
        case XojPdfPageSelectionStyle::Line:
            return POPPLER_SELECTION_LINE;
        case XojPdfPageSelectionStyle::Linear:
        case XojPdfPageSelectionStyle::Area:
            return POPPLER_SELECTION_GLYPH;
        default:
            xoj_assert_message(false, "unimplemented");
    }
    return POPPLER_SELECTION_GLYPH;
}

auto PopplerGlibPage::computeColumnAwareLinearSelection(const XojPdfRectangle& selectRect) -> ColumnSelectionResult {
    ColumnSelectionResult out;
    if (!this->page) {
        return out;
    }

    double pageW = 0.0;
    double pageH = 0.0;
    poppler_page_get_size(this->page, &pageW, &pageH);
    if (!std::isfinite(pageW) || pageW <= 100.0) {
        return out;
    }

    PopplerRectangle* rectArray = nullptr;
    guint numRects = 0;
    if (!poppler_page_get_text_layout(this->page, &rectArray, &numRects) || !rectArray || numRects == 0) {
        g_free(rectArray);
        return out;
    }

    char* textBytes = poppler_page_get_text(this->page);
    if (!textBytes) {
        g_free(rectArray);
        return out;
    }

    struct GlyphItem {
        double x1, y1, x2, y2, cy, h;
        const char* utf8Ptr;
        size_t utf8Len;
        guint origIdx;
    };

    struct LineSegment {
        double x1, y1, x2, y2, cy, avgH;
        size_t rowIdx = 0;
        std::vector<GlyphItem> glyphs;
    };

    std::vector<GlyphItem> visibleGlyphs;
    visibleGlyphs.reserve(numRects);
    std::vector<bool> isOrigSpace(numRects, false);

    const char* cur = textBytes;
    for (guint i = 0; i < numRects; ++i) {
        if (*cur == '\0') {
            break;
        }
        const char* next = g_utf8_next_char(cur);
        const size_t len = static_cast<size_t>(next - cur);
        const bool isWS = (len == 1 && (*cur == ' ' || *cur == '\t' || *cur == '\n' || *cur == '\r'));
        const bool isNL = (len == 1 && (*cur == '\n' || *cur == '\r'));
        isOrigSpace[i] = (len == 1 && (*cur == ' ' || *cur == '\t'));

        const auto& r = rectArray[i];
        const bool validRect = std::isfinite(r.x1) && std::isfinite(r.y1) && std::isfinite(r.x2) &&
                               std::isfinite(r.y2) && (r.x2 > r.x1 + 0.01) && (r.y2 > r.y1 + 0.01);
        if (!isWS && !isNL && validRect) {
            const double h = r.y2 - r.y1;
            visibleGlyphs.push_back(GlyphItem{r.x1, r.y1, r.x2, r.y2, 0.5 * (r.y1 + r.y2), h, cur, len, i});
        }
        cur = next;
    }

    if (visibleGlyphs.size() < 4) {
        g_free(textBytes);
        g_free(rectArray);
        return out;
    }

    // Group visible glyphs into horizontal visual rows based on vertical center proximity.
    std::sort(visibleGlyphs.begin(), visibleGlyphs.end(), [](const GlyphItem& a, const GlyphItem& b) {
        if (std::abs(a.cy - b.cy) > 1e-3) {
            return a.cy < b.cy;
        }
        return a.x1 < b.x1;
    });

    struct VisualRow {
        double avgCy = 0.0;
        double avgH = 0.0;
        std::vector<GlyphItem> glyphs;
    };
    std::vector<VisualRow> rows;
    for (const auto& g: visibleGlyphs) {
        if (rows.empty()) {
            rows.push_back(VisualRow{g.cy, g.h, {g}});
            continue;
        }
        auto& row = rows.back();
        const double tol = std::max(row.avgH, g.h) * 0.55;
        if (std::abs(g.cy - row.avgCy) <= tol) {
            const double n = static_cast<double>(row.glyphs.size());
            row.avgCy = (row.avgCy * n + g.cy) / (n + 1.0);
            row.avgH = (row.avgH * n + g.h) / (n + 1.0);
            row.glyphs.push_back(g);
        } else {
            rows.push_back(VisualRow{g.cy, g.h, {g}});
        }
    }

    // Split each visual row into contiguous horizontal line segments across large inter-column gaps.
    std::vector<LineSegment> allSegments;
    for (size_t ri = 0; ri < rows.size(); ++ri) {
        auto& row = rows[ri];
        std::sort(row.glyphs.begin(), row.glyphs.end(),
                  [](const GlyphItem& a, const GlyphItem& b) { return a.x1 < b.x1; });

        const double splitGap = std::max(24.0, std::min(48.0, row.avgH * 2.2));
        LineSegment seg;
        seg.rowIdx = ri;
        seg.avgH = row.avgH;

        auto flushSeg = [&]() {
            if (seg.glyphs.empty()) {
                return;
            }
            seg.x1 = seg.glyphs.front().x1;
            seg.x2 = seg.glyphs.back().x2;
            seg.y1 = seg.glyphs.front().y1;
            seg.y2 = seg.glyphs.front().y2;
            double sumCy = 0.0;
            for (const auto& gg: seg.glyphs) {
                seg.x1 = std::min(seg.x1, gg.x1);
                seg.x2 = std::max(seg.x2, gg.x2);
                seg.y1 = std::min(seg.y1, gg.y1);
                seg.y2 = std::max(seg.y2, gg.y2);
                sumCy += gg.cy;
            }
            seg.cy = sumCy / static_cast<double>(seg.glyphs.size());
            allSegments.push_back(std::move(seg));
            seg = LineSegment{};
            seg.rowIdx = ri;
            seg.avgH = row.avgH;
        };

        for (const auto& g: row.glyphs) {
            if (!seg.glyphs.empty() && (g.x1 - seg.x2) >= splitGap) {
                flushSeg();
            }
            if (seg.glyphs.empty()) {
                seg.x2 = g.x2;
            } else {
                seg.x2 = std::max(seg.x2, g.x2);
            }
            seg.glyphs.push_back(g);
        }
        flushSeg();
    }

    // Separate full-width spans (titles, captions, spanning equations) from column segments.
    std::vector<LineSegment> colCandidates;
    std::vector<LineSegment> wideSegments;
    const double midX = pageW * 0.5;
    for (const auto& seg: allSegments) {
        const double w = seg.x2 - seg.x1;
        if (w > pageW * 0.58 && seg.x1 < midX && seg.x2 > midX) {
            wideSegments.push_back(seg);
        } else {
            colCandidates.push_back(seg);
        }
    }

    // Build vertical gutter histogram across [28%, 72%] of page width.
    const int xStart = std::max(0, static_cast<int>(std::floor(pageW * 0.28)));
    const int xEnd = std::min(static_cast<int>(std::ceil(pageW)), static_cast<int>(std::ceil(pageW * 0.72)));
    if (xEnd - xStart < 14) {
        g_free(textBytes);
        g_free(rectArray);
        return out;
    }

    std::vector<std::vector<const LineSegment*>> byRow(rows.size());
    for (const auto& seg: colCandidates) {
        byRow[seg.rowIdx].push_back(&seg);
    }

    int bestL = -1;
    int bestR = -1;
    int curL = -1;
    for (int x = xStart; x <= xEnd; ++x) {
        int coverRows = 0;
        int splitRows = 0;
        const double dx = static_cast<double>(x);
        for (const auto& rSegs: byRow) {
            if (rSegs.empty()) {
                continue;
            }
            bool covered = false;
            bool hasLeft = false;
            bool hasRight = false;
            for (const auto* s: rSegs) {
                if (s->x1 < dx && s->x2 > dx) {
                    covered = true;
                    break;
                }
                if (s->x2 <= dx) {
                    hasLeft = true;
                }
                if (s->x1 >= dx) {
                    hasRight = true;
                }
            }
            if (covered) {
                ++coverRows;
            } else if (hasLeft && hasRight) {
                ++splitRows;
            }
        }
        const bool isGutterCol = (coverRows == 0 && splitRows >= 2);
        if (isGutterCol) {
            if (curL < 0) {
                curL = x;
            }
            if (bestL < 0 || (x - curL) > (bestR - bestL)) {
                bestL = curL;
                bestR = x;
            }
        } else {
            curL = -1;
        }
    }

    if (bestL < 0 || (bestR - bestL) < 14) {
        g_free(textBytes);
        g_free(rectArray);
        return out;
    }

    const double gutterCenter = 0.5 * static_cast<double>(bestL + bestR);
    const double gL = static_cast<double>(bestL);
    const double gR = static_cast<double>(bestR);

    // Ensure start and end points lie cleanly on the same side of the gutter.
    const bool startLeft = selectRect.x1 <= gutterCenter;
    const bool endLeft = selectRect.x2 <= gutterCenter;
    if (startLeft != endLeft) {
        g_free(textBytes);
        g_free(rectArray);
        return out;
    }

    // Do not lock to a column if a full-width span crosses the gutter inside the drag Y range.
    const double dragMinY = std::min(selectRect.y1, selectRect.y2);
    const double dragMaxY = std::max(selectRect.y1, selectRect.y2);
    for (const auto& ws: wideSegments) {
        if (ws.x1 < gL - 8.0 && ws.x2 > gR + 8.0 && ws.y2 >= dragMinY - 6.0 && ws.y1 <= dragMaxY + 6.0) {
            g_free(textBytes);
            g_free(rectArray);
            return out;
        }
    }

    int leftCount = 0;
    int rightCount = 0;
    std::vector<const LineSegment*> colSegs;
    for (const auto& seg: colCandidates) {
        if (seg.x2 <= gutterCenter + 2.0) {
            ++leftCount;
            if (startLeft) {
                colSegs.push_back(&seg);
            }
        } else if (seg.x1 >= gutterCenter - 2.0) {
            ++rightCount;
            if (!startLeft) {
                colSegs.push_back(&seg);
            }
        }
    }

    if (leftCount < 2 || rightCount < 2 || colSegs.empty()) {
        g_free(textBytes);
        g_free(rectArray);
        return out;
    }

    // Require at least one segment in the selected column within the drag Y range.
    bool hitsAnyInDrag = false;
    for (const auto* s: colSegs) {
        if (s->y2 >= dragMinY - 12.0 && s->y1 <= dragMaxY + 12.0) {
            hitsAnyInDrag = true;
            break;
        }
    }
    if (!hitsAnyInDrag) {
        g_free(textBytes);
        g_free(rectArray);
        return out;
    }

    std::sort(colSegs.begin(), colSegs.end(), [](const LineSegment* a, const LineSegment* b) {
        if (a->rowIdx != b->rowIdx) {
            return a->rowIdx < b->rowIdx;
        }
        return a->x1 < b->x1;
    });

    // Helper: snap a point to the nearest segment in reading order.
    auto findSegIdxForPoint = [&](double px, double py) -> int {
        int bestIdx = -1;
        double bestScore = std::numeric_limits<double>::max();
        for (size_t i = 0; i < colSegs.size(); ++i) {
            const auto* s = colSegs[i];
            double dy = 0.0;
            if (py < s->y1) {
                dy = s->y1 - py;
            } else if (py > s->y2) {
                dy = py - s->y2;
            }
            double dx = 0.0;
            if (px < s->x1) {
                dx = s->x1 - px;
            } else if (px > s->x2) {
                dx = px - s->x2;
            }
            const double score = dy * 100.0 + dx;
            if (score < bestScore) {
                bestScore = score;
                bestIdx = static_cast<int>(i);
            }
        }
        return bestIdx;
    };

    double sx = selectRect.x1;
    double sy = selectRect.y1;
    double ex = selectRect.x2;
    double ey = selectRect.y2;

    int sIdx = findSegIdxForPoint(sx, sy);
    int eIdx = findSegIdxForPoint(ex, ey);
    if (sIdx < 0 || eIdx < 0) {
        g_free(textBytes);
        g_free(rectArray);
        return out;
    }

    if (sIdx > eIdx || (sIdx == eIdx && sx > ex)) {
        std::swap(sx, ex);
        std::swap(sy, ey);
        std::swap(sIdx, eIdx);
    }

    // Build unified text, line rects, and Cairo region strictly from selected column segments.
    out.active = true;
    out.region.reset(cairo_region_create(), xoj::util::adopt);
    std::ostringstream ss;
    size_t prevRowIdx = std::numeric_limits<size_t>::max();
    bool firstSegEmitted = false;

    for (int i = sIdx; i <= eIdx; ++i) {
        const auto* seg = colSegs[static_cast<size_t>(i)];
        if (seg->glyphs.empty()) {
            continue;
        }
        size_t gStart = 0;
        size_t gEnd = seg->glyphs.size();  // exclusive

        if (i == sIdx) {
            // Skip glyphs wholly left of startX unless startX is inside/after the glyph midpoint.
            gStart = seg->glyphs.size();
            for (size_t gi = 0; gi < seg->glyphs.size(); ++gi) {
                const auto& g = seg->glyphs[gi];
                if (0.5 * (g.x1 + g.x2) >= sx || g.x2 >= sx + 0.5) {
                    gStart = gi;
                    break;
                }
            }
            // If drag started above the segment in whitespace, select from the beginning of the segment.
            if (sy < seg->y1 - 4.0) {
                gStart = 0;
            }
        }
        if (i == eIdx) {
            gEnd = 0;
            for (size_t gi = 0; gi < seg->glyphs.size(); ++gi) {
                const auto& g = seg->glyphs[gi];
                if (0.5 * (g.x1 + g.x2) <= ex || g.x1 <= ex - 0.5) {
                    gEnd = gi + 1;
                }
            }
            // If drag ended below the segment in whitespace, select through the end of the segment.
            if (ey > seg->y2 + 4.0) {
                gEnd = seg->glyphs.size();
            }
        }

        if (gStart >= gEnd || gStart >= seg->glyphs.size()) {
            continue;
        }

        if (firstSegEmitted) {
            if (seg->rowIdx != prevRowIdx) {
                ss << '\n';
            } else {
                ss << ' ';
            }
        }
        firstSegEmitted = true;
        prevRowIdx = seg->rowIdx;

        double rx1 = std::numeric_limits<double>::max();
        double ry1 = std::numeric_limits<double>::max();
        double rx2 = -std::numeric_limits<double>::max();
        double ry2 = -std::numeric_limits<double>::max();

        for (size_t gi = gStart; gi < gEnd; ++gi) {
            const auto& g = seg->glyphs[gi];
            if (gi > gStart) {
                const auto& prevG = seg->glyphs[gi - 1];
                bool hadOrigWS = false;
                if (g.origIdx > prevG.origIdx + 1) {
                    for (guint k = prevG.origIdx + 1; k < g.origIdx && k < numRects; ++k) {
                        if (isOrigSpace[k]) {
                            hadOrigWS = true;
                            break;
                        }
                    }
                }
                const double gap = g.x1 - prevG.x2;
                if (hadOrigWS || gap > std::max(1.2, seg->avgH * 0.22)) {
                    ss << ' ';
                }
            }
            ss.write(g.utf8Ptr, static_cast<std::streamsize>(g.utf8Len));

            rx1 = std::min(rx1, g.x1);
            ry1 = std::min(ry1, g.y1);
            rx2 = std::max(rx2, g.x2);
            ry2 = std::max(ry2, g.y2);
        }

        if (rx2 > rx1 && ry2 > ry1) {
            out.rects.emplace_back(rx1, ry1, rx2, ry2);
            const int ix1 = static_cast<int>(std::floor(rx1));
            const int iy1 = static_cast<int>(std::floor(ry1));
            const int ix2 = static_cast<int>(std::ceil(rx2));
            const int iy2 = static_cast<int>(std::ceil(ry2));
            cairo_rectangle_int_t crect{ix1, iy1, std::max(1, ix2 - ix1), std::max(1, iy2 - iy1)};
            cairo_region_union_rectangle(out.region.get(), &crect);
        }
    }

    out.text = ss.str();
    g_free(textBytes);
    g_free(rectArray);
    return out;
}

auto PopplerGlibPage::selectText(const XojPdfRectangle& rect, XojPdfPageSelectionStyle style) -> std::string {
    std::lock_guard guard(*mutex);
    if (style == XojPdfPageSelectionStyle::Linear) {
        auto colSel = computeColumnAwareLinearSelection(rect);
        if (colSel.active) {
            return colSel.text;
        }
    }
    PopplerRectangle pRect = {rect.x1, rect.y1, rect.x2, rect.y2};
    const auto pStyle = getPopplerSelectionStyle(style);
    if (style == XojPdfPageSelectionStyle::Area) {
        PopplerRectangle* rectArray = nullptr;
        guint numRects = 0;
        if (!poppler_page_get_text_layout_for_area(this->page, &pRect, &rectArray, &numRects)) {
            return "";
        }
        char* textBytes = poppler_page_get_text_for_area(page, &pRect);
        xoj_assert(textBytes);

        double y = rectArray[0].y2;
        std::ostringstream ss;
        for (guint i = 0; i < numRects; i++) {
            // do not copy characters whose bounding box has a non-empty intersection with rect
            const auto& r = rectArray[i];
            {
                auto x1 = std::max(rect.x1, r.x1);
                auto y1 = std::max(rect.y1, r.y1);
                auto x2 = std::min(rect.x2, r.x2);
                auto y2 = std::min(rect.y2, r.y2);

                bool inBounds = x2 > x1 && y2 > y1;
                if (!inBounds)
                    continue;
            }

            const auto eps = 1e-5;
            if (std::abs(y - r.y2) > eps) {
                // new line
                ss << '\n';
                y = rectArray[i].y2;
            }

            char* const startPos = g_utf8_offset_to_pointer(textBytes, i);
            char* const endPos = g_utf8_offset_to_pointer(textBytes, i + 1);
            for (long j = 0; j < static_cast<ptrdiff_t>(endPos - startPos); ++j) { ss << startPos[j]; }
        }
        g_free(textBytes);
        g_free(rectArray);
        return ss.str();
    } else {
        char* text = poppler_page_get_selected_text(page, pStyle, &pRect);
        if (text) {
            std::string ret(text);
            g_free(text);
            return ret;
        } else {
            return "";
        }
    }
}

auto PopplerGlibPage::selectTextRegion(const XojPdfRectangle& rect, XojPdfPageSelectionStyle style) -> cairo_region_t* {
    std::lock_guard guard(*mutex);
    if (style == XojPdfPageSelectionStyle::Linear) {
        auto colSel = computeColumnAwareLinearSelection(rect);
        if (colSel.active && colSel.region) {
            return cairo_region_copy(colSel.region.get());
        }
    }
    PopplerRectangle pRect = {rect.x1, rect.y1, rect.x2, rect.y2};
    const auto pStyle = getPopplerSelectionStyle(style);
    // The computed region is technically wrong for
    // XojPdfPageSelectionStyle::Area, but there is no selection preview with
    // area select.
    cairo_region_t* region = poppler_page_get_selected_region(page, 1.0, pStyle, &pRect);
    return region;
}

namespace {
cairo_rectangle_int_t cairoRectFromDouble(double x1, double y1, double width, double height) {
    return {static_cast<int>(x1), static_cast<int>(y1), static_cast<int>(width), static_cast<int>(height)};
}
}  // namespace

auto PopplerGlibPage::selectTextLines(const XojPdfRectangle& selectRect, XojPdfPageSelectionStyle style)
        -> TextSelection {
    std::lock_guard guard(*mutex);
    if (style == XojPdfPageSelectionStyle::Linear) {
        auto colSel = computeColumnAwareLinearSelection(selectRect);
        if (colSel.active && colSel.region) {
            return {std::move(colSel.region), std::move(colSel.rects)};
        }
    }
    std::vector<XojPdfRectangle> textRects;

    // The selection rectangle may be "improper" by having x2 <= x1 or y1 <= y2 (e.g., if user
    // selects from right to left or from bottom to top). This is incompatible with cairo, so
    // construct a proper rectangle satisfying x1 <= x2 and y1 <= y2.
    PopplerRectangle rect{std::min(selectRect.x1, selectRect.x2), std::min(selectRect.y1, selectRect.y2),
                          std::max(selectRect.x1, selectRect.x2), std::max(selectRect.y1, selectRect.y2)};

    PopplerRectangle* rectArray = nullptr;
    guint numRects = 0;
    if (style == XojPdfPageSelectionStyle::Area) {
        // We always want to select in the "proper" rectangle.
        PopplerRectangle area{rect.x1, rect.y1, rect.x2, rect.y2};
        if (!poppler_page_get_text_layout_for_area(this->page, &area, &rectArray, &numRects)) {
            return {xoj::util::CairoRegionSPtr(cairo_region_create(), xoj::util::adopt), textRects};
        }
    } else {
        if (!poppler_page_get_text_layout(this->page, &rectArray, &numRects)) {
            return {xoj::util::CairoRegionSPtr(cairo_region_create(), xoj::util::adopt), textRects};
        }
    }

    // construct the region later for area selection, but use poppler's region
    // for other selection styles
    cairo_region_t* region = nullptr;
    if (style != XojPdfPageSelectionStyle::Area) {
        // do not use the "proper" rectangle here as it may be different from the actual selection.
        region = selectTextRegion(selectRect, style);
    }

    const auto isSameLine = [&](const auto& r1, const auto& r2) {
        const auto eps = 1e-5;
        return std::abs(r1.y1 - r2.y1) < eps && std::abs(r1.y2 - r2.y2) < eps;
    };

    PopplerRectangle prevRect = rectArray[0];
    if (style == XojPdfPageSelectionStyle::Area) {
        // helper to add only those rectangles that have nonempty intersection with the selected area
        const auto addTextRectsInArea = [&](const PopplerRectangle& r) {
            auto x1 = std::max(rect.x1, r.x1);
            auto y1 = std::max(rect.y1, r.y1);
            auto x2 = std::min(rect.x2, r.x2);
            auto y2 = std::min(rect.y2, r.y2);

            bool inBounds = x2 > x1 && y2 > y1;
            if (inBounds) {
                textRects.emplace_back(r.x1, r.y1, r.x2, r.y2);
            }
        };

        // construct the text rectangles
        for (guint i = 1; i < numRects; i++) {
            PopplerRectangle nextRect = rectArray[i];
            if (isSameLine(prevRect, nextRect)) {
                // Merge if both prev & next rectangles are in bounds. Note that
                // only x is checked since rectArray was constructed for the
                // selected area.
                bool shouldMerge = (rect.x1 <= prevRect.x1 && prevRect.x2 <= rect.x2 && rect.x1 <= nextRect.x1 &&
                                    nextRect.x2 <= rect.x2);
                if (shouldMerge) {
                    prevRect.x1 = std::min(prevRect.x1, nextRect.x2);
                    prevRect.x2 = std::max(prevRect.x2, nextRect.x2);
                    continue;
                }
            }

            addTextRectsInArea(prevRect);
            prevRect = nextRect;
        }
        addTextRectsInArea(prevRect);

        region = cairo_region_create();
        for (const XojPdfRectangle& r: textRects) {
            const auto x1 = std::min(r.x1, r.x2);
            const auto x2 = std::max(r.x1, r.x2);
            const auto y1 = std::min(r.y1, r.y2);
            const auto y2 = std::max(r.y1, r.y2);
            cairo_rectangle_int_t crect = cairoRectFromDouble(x1, y1, x2 - x1, y2 - y1);
            cairo_region_union_rectangle(region, &crect);
        }
    } else {
        // this is for all other styles (e.g., linear)

        // helper to add only those rectangles that are contained in the selection region
        const auto addTextRectsInRegion = [&](const PopplerRectangle& r) {
            auto crect = cairoRectFromDouble(r.x1, r.y1, r.x2 - r.x1, r.y2 - r.y1);
            if (cairo_region_contains_rectangle(region, &crect) == CAIRO_REGION_OVERLAP_IN) {
                textRects.emplace_back(r.x1, r.y1, r.x2, r.y2);
            }
        };

        // construct the text rectangles
        for (guint i = 1; i < numRects; i++) {
            PopplerRectangle nextRect = rectArray[i];
            if (isSameLine(prevRect, nextRect)) {
                // merge the rectangles if they, when combined, are contained in the selection region
                auto x1 = std::min(prevRect.x1, nextRect.x2);
                auto x2 = std::max(prevRect.x2, nextRect.x2);
                auto crect = cairoRectFromDouble(x1, prevRect.y1, x2 - x1, prevRect.y2 - prevRect.y1);
                if (cairo_region_contains_rectangle(region, &crect) == CAIRO_REGION_OVERLAP_IN) {
                    prevRect.x1 = x1;
                    prevRect.x2 = x2;
                    continue;
                }
            }
            addTextRectsInRegion(prevRect);
            prevRect = nextRect;
        }
        addTextRectsInRegion(prevRect);
    }

    g_free(rectArray);
    xoj_assert(region);
    return {xoj::util::CairoRegionSPtr(region, xoj::util::adopt), textRects};
}

auto PopplerGlibPage::getLinks() -> std::vector<Link> {
    std::lock_guard guard(*mutex);
    std::vector<Link> results;
    const double height = getHeight();

    GList* links = poppler_page_get_link_mapping(this->page);
    for (GList* l = links; l != NULL; l = g_list_next(l)) {
        const auto& link = *static_cast<PopplerLinkMapping*>(l->data);

        if (link.action) {
            XojPdfRectangle rect{link.area.x1, height - link.area.y2, link.area.x2, height - link.area.y1};
            results.emplace_back(Link{rect, std::make_unique<PopplerGlibAction>(link.action, document, mutex)});
        }
    }
    poppler_page_free_link_mapping(links);

    return results;
}

auto PopplerGlibPage::getTextLayout() -> std::vector<GlyphLayoutItem> {
    std::lock_guard guard(*mutex);
    std::vector<GlyphLayoutItem> items;
    if (!this->page) {
        return items;
    }

    PopplerRectangle* rectArray = nullptr;
    guint numRects = 0;
    if (!poppler_page_get_text_layout(this->page, &rectArray, &numRects) || !rectArray || numRects == 0) {
        g_free(rectArray);
        return items;
    }

    char* textBytes = poppler_page_get_text(this->page);
    if (!textBytes) {
        g_free(rectArray);
        return items;
    }

    items.reserve(numRects);
    const char* cur = textBytes;
    for (guint i = 0; i < numRects; i++) {
        if (*cur == '\0') {
            break;
        }
        const char* next = g_utf8_next_char(cur);
        // poppler_page_get_text_layout uses top-left origin matching cairo/Xournal++ page coordinates.
        items.push_back(GlyphLayoutItem{
                XojPdfRectangle{rectArray[i].x1, rectArray[i].y1, rectArray[i].x2, rectArray[i].y2},
                std::string(cur, static_cast<size_t>(next - cur))});
        cur = next;
    }

    g_free(textBytes);
    g_free(rectArray);
    return items;
}

auto PopplerGlibPage::getFullPageText() -> std::string {
    std::lock_guard guard(*mutex);
    if (!this->page) {
        return "";
    }
    char* textBytes = poppler_page_get_text(this->page);
    if (!textBytes) {
        return "";
    }
    std::string out(textBytes);
    g_free(textBytes);
    return out;
}
