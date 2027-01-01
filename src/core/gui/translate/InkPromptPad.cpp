#include "InkPromptPad.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <string_view>

#include <cairo.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <pango/pangocairo.h>

#include "gui/DpiScale.h"
#include "translate/DocumentContextExtractor.h"

#ifdef _WIN32
#include <objbase.h>
#include <shellapi.h>
#endif

namespace AcademicTranslate {

namespace {

constexpr std::array<double, 3> kPadHeightTiersDp = {152.0, 212.0, 272.0};
constexpr double kMinStrokeWidthDp = 1.3;
constexpr double kMaxStrokeWidthDp = 3.6;
constexpr double kDefaultPressure = 0.55;
constexpr double kTightPaddingPx = 10.0;
constexpr int kCompositeBannerHeightPx = 22;

constexpr size_t kMaxBase64InputBytes = 24ULL * 1024ULL * 1024ULL;
constexpr size_t kMaxDecodedImageBytes = 18ULL * 1024ULL * 1024ULL;
constexpr int kMaxContextDecodeEdgePx = 1280;
constexpr int64_t kMaxContextDecodePixels = 1638400LL;  // 1280 * 1280
constexpr int kMaxCompositeEdgePx = 2048;
constexpr int kBezierFlattenSteps = 6;
constexpr size_t kMaxEchoedQuestionBytes = 2048;

struct InkPoint {
    double x = 0.0;
    double y = 0.0;
    double halfWidth = 1.1;
};

/// Flattens the exact midpoint quadratic/cubic spline rendered by `drawStrokeSmooth`
/// so bounding boxes and eraser hit-testing match the visible curve within <0.5px.
void flattenSmoothStrokePoints(const std::vector<InkPoint>& raw, std::vector<InkPoint>& outFlat) {
    outFlat.clear();
    const size_t n = raw.size();
    if (n == 0) {
        return;
    }
    if (n <= 2) {
        outFlat.assign(raw.begin(), raw.end());
        return;
    }

    outFlat.reserve((n - 2) * static_cast<size_t>(kBezierFlattenSteps) + 2);
    outFlat.push_back(InkPoint{raw[0].x, raw[0].y, raw[1].halfWidth});

    double prevMx = raw[0].x;
    double prevMy = raw[0].y;
    for (size_t i = 1; i + 1 < n; ++i) {
        const auto& ctrl = raw[i];
        const auto& next = raw[i + 1];
        const double nextMx = 0.5 * (ctrl.x + next.x);
        const double nextMy = 0.5 * (ctrl.y + next.y);

        // Degree-elevated cubic in `drawStrokeSmooth` is algebraically identical to
        // quadratic Bezier Q(t) = (1-t)^2 * prevM + 2(1-t)t * ctrl + t^2 * nextM.
        for (int step = 1; step <= kBezierFlattenSteps; ++step) {
            const double t = static_cast<double>(step) / static_cast<double>(kBezierFlattenSteps);
            const double u = 1.0 - t;
            const double qx = u * u * prevMx + 2.0 * u * t * ctrl.x + t * t * nextMx;
            const double qy = u * u * prevMy + 2.0 * u * t * ctrl.y + t * t * nextMy;
            outFlat.push_back(InkPoint{qx, qy, ctrl.halfWidth});
        }

        prevMx = nextMx;
        prevMy = nextMy;
    }

    const auto& lastPrev = raw[n - 2];
    const auto& lastPt = raw[n - 1];
    const double tailHalfW = 0.5 * (lastPrev.halfWidth + lastPt.halfWidth);
    outFlat.back().halfWidth = std::max(outFlat.back().halfWidth, tailHalfW);
    outFlat.push_back(InkPoint{lastPt.x, lastPt.y, tailHalfW});
}

struct InkStroke {
    std::vector<InkPoint> points;
    std::vector<InkPoint> flattened;
    double minX = 0.0;
    double minY = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;
    double maxCenterY = 0.0;

    void recomputeBounds() {
        flattenSmoothStrokePoints(this->points, this->flattened);
        if (this->flattened.empty()) {
            this->minX = this->minY = this->maxX = this->maxY = this->maxCenterY = 0.0;
            return;
        }
        this->minX = std::numeric_limits<double>::infinity();
        this->minY = std::numeric_limits<double>::infinity();
        this->maxX = -std::numeric_limits<double>::infinity();
        this->maxY = -std::numeric_limits<double>::infinity();
        this->maxCenterY = -std::numeric_limits<double>::infinity();
        for (const auto& pt: this->flattened) {
            this->minX = std::min(this->minX, pt.x - pt.halfWidth);
            this->minY = std::min(this->minY, pt.y - pt.halfWidth);
            this->maxX = std::max(this->maxX, pt.x + pt.halfWidth);
            this->maxY = std::max(this->maxY, pt.y + pt.halfWidth);
            this->maxCenterY = std::max(this->maxCenterY, pt.y);
        }
    }
};

double mapPressureToHalfWidthPx(double pressure, double dpiScale) noexcept {
    const double t = std::clamp(pressure, 0.0, 1.0);
    // Smooth cubic Hermite curve: h(t) = t^2 * (3 - 2t)
    const double hermite = t * t * (3.0 - 2.0 * t);
    const double widthDp = kMinStrokeWidthDp + (kMaxStrokeWidthDp - kMinStrokeWidthDp) * hermite;
    return 0.5 * widthDp * dpiScale;
}

double pointToSegmentDistSq(double px, double py, double ax, double ay, double bx, double by) noexcept {
    const double abx = bx - ax;
    const double aby = by - ay;
    const double lenSq = abx * abx + aby * aby;
    if (lenSq <= 1e-9) {
        const double dx = px - ax;
        const double dy = py - ay;
        return dx * dx + dy * dy;
    }
    const double t = std::clamp(((px - ax) * abx + (py - ay) * aby) / lenSq, 0.0, 1.0);
    const double cx = ax + t * abx;
    const double cy = ay + t * aby;
    const double dx = px - cx;
    const double dy = py - cy;
    return dx * dx + dy * dy;
}

bool segmentsCross2D(double ax, double ay, double bx, double by,
                     double cx, double cy, double dx, double dy) noexcept {
    auto cross = [](double ux, double uy, double vx, double vy) noexcept {
        return ux * vy - uy * vx;
    };
    const double d1 = cross(dx - cx, dy - cy, ax - cx, ay - cy);
    const double d2 = cross(dx - cx, dy - cy, bx - cx, by - cy);
    const double d3 = cross(bx - ax, by - ay, cx - ax, cy - ay);
    const double d4 = cross(bx - ax, by - ay, dx - ax, dy - ay);
    return ((d1 > 0.0 && d2 < 0.0) || (d1 < 0.0 && d2 > 0.0)) &&
           ((d3 > 0.0 && d4 < 0.0) || (d3 < 0.0 && d4 > 0.0));
}

double segmentToSegmentDistSq(double ax, double ay, double bx, double by,
                              double cx, double cy, double dx, double dy) noexcept {
    if (segmentsCross2D(ax, ay, bx, by, cx, cy, dx, dy)) {
        return 0.0;
    }
    return std::min({
            pointToSegmentDistSq(ax, ay, cx, cy, dx, dy),
            pointToSegmentDistSq(bx, by, cx, cy, dx, dy),
            pointToSegmentDistSq(cx, cy, ax, ay, bx, by),
            pointToSegmentDistSq(dx, dy, ax, ay, bx, by),
    });
}

bool strokeHitByEraserSegment(const InkStroke& stroke, double ex0, double ey0, double ex1, double ey1,
                              double eraserRadius) noexcept {
    const auto& geom = stroke.flattened.empty() ? stroke.points : stroke.flattened;
    if (geom.empty()) {
        return false;
    }
    const double eMinX = std::min(ex0, ex1) - eraserRadius;
    const double eMinY = std::min(ey0, ey1) - eraserRadius;
    const double eMaxX = std::max(ex0, ex1) + eraserRadius;
    const double eMaxY = std::max(ey0, ey1) + eraserRadius;
    if (stroke.maxX < eMinX || stroke.minX > eMaxX || stroke.maxY < eMinY || stroke.minY > eMaxY) {
        return false;
    }
    if (geom.size() == 1) {
        const auto& p = geom.front();
        const double r = eraserRadius + p.halfWidth;
        return pointToSegmentDistSq(p.x, p.y, ex0, ey0, ex1, ey1) <= r * r;
    }
    for (size_t i = 0; i + 1 < geom.size(); ++i) {
        const auto& p0 = geom[i];
        const auto& p1 = geom[i + 1];
        const double r = eraserRadius + 0.5 * (p0.halfWidth + p1.halfWidth);
        if (segmentToSegmentDistSq(ex0, ey0, ex1, ey1, p0.x, p0.y, p1.x, p1.y) <= r * r) {
            return true;
        }
    }
    return false;
}

void drawStrokeSmooth(cairo_t* cr, const InkStroke& stroke) {
    const size_t n = stroke.points.size();
    if (n == 0) {
        return;
    }
    if (n == 1) {
        const auto& p = stroke.points.front();
        cairo_new_sub_path(cr);
        cairo_arc(cr, p.x, p.y, std::max(0.6, p.halfWidth), 0.0, 2.0 * M_PI);
        cairo_fill(cr);
        return;
    }

    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    if (n == 2) {
        const auto& p0 = stroke.points[0];
        const auto& p1 = stroke.points[1];
        cairo_set_line_width(cr, std::max(1.0, p0.halfWidth + p1.halfWidth));
        cairo_move_to(cr, p0.x, p0.y);
        cairo_line_to(cr, p1.x, p1.y);
        cairo_stroke(cr);
        return;
    }

    // Midpoint quadratic-to-cubic spline segments for C1 smooth variable-width ink
    double prevMx = stroke.points[0].x;
    double prevMy = stroke.points[0].y;
    for (size_t i = 1; i + 1 < n; ++i) {
        const auto& ctrl = stroke.points[i];
        const auto& next = stroke.points[i + 1];
        const double nextMx = 0.5 * (ctrl.x + next.x);
        const double nextMy = 0.5 * (ctrl.y + next.y);

        const double c1x = prevMx + (2.0 / 3.0) * (ctrl.x - prevMx);
        const double c1y = prevMy + (2.0 / 3.0) * (ctrl.y - prevMy);
        const double c2x = nextMx + (2.0 / 3.0) * (ctrl.x - nextMx);
        const double c2y = nextMy + (2.0 / 3.0) * (ctrl.y - nextMy);

        cairo_set_line_width(cr, std::max(1.0, 2.0 * ctrl.halfWidth));
        cairo_move_to(cr, prevMx, prevMy);
        cairo_curve_to(cr, c1x, c1y, c2x, c2y, nextMx, nextMy);
        cairo_stroke(cr);

        prevMx = nextMx;
        prevMy = nextMy;
    }

    const auto& lastPrev = stroke.points[n - 2];
    const auto& lastPt = stroke.points[n - 1];
    cairo_set_line_width(cr, std::max(1.0, lastPrev.halfWidth + lastPt.halfWidth));
    cairo_move_to(cr, prevMx, prevMy);
    cairo_line_to(cr, lastPt.x, lastPt.y);
    cairo_stroke(cr);
}

void drawRoundedRect(cairo_t* cr, double x, double y, double w, double h, double r) {
    const double rr = std::min(r, 0.5 * std::min(w, h));
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rr, y + rr, rr, -0.5 * M_PI, 0.0);
    cairo_arc(cr, x + w - rr, y + h - rr, rr, 0.0, 0.5 * M_PI);
    cairo_arc(cr, x + rr, y + h - rr, rr, 0.5 * M_PI, M_PI);
    cairo_arc(cr, x + rr, y + rr, rr, M_PI, 1.5 * M_PI);
    cairo_close_path(cr);
}

double extractEventPressure(const GdkEvent* ev) noexcept {
    if (!ev) {
        return kDefaultPressure;
    }
    double p = kDefaultPressure;
    if (gdk_event_get_axis(ev, GDK_AXIS_PRESSURE, &p) && std::isfinite(p) && p > 0.0) {
        return std::clamp(p, 0.02, 1.0);
    }
    return kDefaultPressure;
}

bool isEraserDeviceEvent(const GdkEvent* ev) noexcept {
    if (ev) {
        if (GdkDevice* srcDev = gdk_event_get_source_device(ev)) {
            return gdk_device_get_source(srcDev) == GDK_SOURCE_ERASER;
        }
    }
    return false;
}

bool isEraserInputEvent(const GdkEvent* ev, guint button, guint state) noexcept {
    if (button == GDK_BUTTON_SECONDARY || (state & GDK_BUTTON3_MASK) != 0) {
        return true;
    }
    return isEraserDeviceEvent(ev);
}

void warmUpPangoFontMapOnce() {
    static std::once_flag onceFlag;
    std::call_once(onceFlag, []() {
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, 1, 1);
        if (!surf) {
            return;
        }
        cairo_t* cr = cairo_create(surf);
        if (cr) {
            PangoLayout* layout = pango_cairo_create_layout(cr);
            if (layout) {
                PangoFontDescription* desc = pango_font_description_from_string("Sans Bold");
                if (desc) {
                    pango_font_description_set_absolute_size(desc, 11 * PANGO_SCALE);
                    pango_layout_set_font_description(layout, desc);
                    pango_font_description_free(desc);
                }
                pango_layout_set_text(layout, "▼ USER (用户)", -1);
                int w = 0;
                int h = 0;
                pango_layout_get_pixel_size(layout, &w, &h);
                g_object_unref(layout);
            }
            cairo_destroy(cr);
        }
        cairo_surface_destroy(surf);
    });
}

std::string_view stripDataUriPrefix(std::string_view b64) noexcept {
    while (!b64.empty() && (b64.front() == ' ' || b64.front() == '\t' || b64.front() == '\r' || b64.front() == '\n')) {
        b64.remove_prefix(1);
    }
    if (b64.size() > 12 && b64.substr(0, 5) == "data:") {
        const size_t commaPos = b64.find(',');
        if (commaPos != std::string_view::npos && commaPos < 96) {
            b64.remove_prefix(commaPos + 1);
        }
    }
    return b64;
}

struct PixbufSizeGuard {
    bool rejected = false;
};

void onPixbufLoaderSizePrepared(GdkPixbufLoader* loader, gint width, gint height, gpointer userData) {
    auto* guard = static_cast<PixbufSizeGuard*>(userData);
    if (width <= 0 || height <= 0 || width > 32768 || height > 32768) {
        if (guard) {
            guard->rejected = true;
        }
        gdk_pixbuf_loader_set_size(loader, 1, 1);
        return;
    }

    const double dw = static_cast<double>(width);
    const double dh = static_cast<double>(height);
    const double maxEdge = static_cast<double>(kMaxContextDecodeEdgePx);
    const double maxPixels = static_cast<double>(kMaxContextDecodePixels);

    double scale = std::min({1.0, maxEdge / dw, maxEdge / dh});
    if ((dw * scale) * (dh * scale) > maxPixels) {
        scale = std::min(scale, std::sqrt(maxPixels / (dw * dh)));
    }
    if (scale < 1.0) {
        const int targetW = std::clamp(static_cast<int>(std::floor(dw * scale)), 1, kMaxContextDecodeEdgePx);
        const int targetH = std::clamp(static_cast<int>(std::floor(dh * scale)), 1, kMaxContextDecodeEdgePx);
        gdk_pixbuf_loader_set_size(loader, targetW, targetH);
    }
}

GdkPixbuf* decodeBase64ToPixbuf(const std::string& rawB64) {
    if (rawB64.empty() || rawB64.size() > kMaxBase64InputBytes) {
        return nullptr;
    }
    const std::string_view cleanView = stripDataUriPrefix(rawB64);
    if (cleanView.empty() || cleanView.size() > kMaxBase64InputBytes) {
        return nullptr;
    }

    std::string cleanStr(cleanView);
    gsize decodedLen = 0;
    guchar* decodedBytes = g_base64_decode(cleanStr.c_str(), &decodedLen);
    if (!decodedBytes || decodedLen == 0 || decodedLen > kMaxDecodedImageBytes) {
        g_free(decodedBytes);
        return nullptr;
    }

    GdkPixbufLoader* loader = gdk_pixbuf_loader_new();
    if (!loader) {
        g_free(decodedBytes);
        return nullptr;
    }

    PixbufSizeGuard sizeGuard{};
    g_signal_connect(loader, "size-prepared", G_CALLBACK(&onPixbufLoaderSizePrepared), &sizeGuard);

    GError* err = nullptr;
    const gboolean wroteOk = gdk_pixbuf_loader_write(loader, decodedBytes, decodedLen, &err);
    if (err) {
        g_error_free(err);
        err = nullptr;
    }
    const gboolean closedOk = gdk_pixbuf_loader_close(loader, &err);
    if (err) {
        g_error_free(err);
        err = nullptr;
    }
    g_free(decodedBytes);

    GdkPixbuf* pb = (!sizeGuard.rejected && wroteOk && closedOk) ? gdk_pixbuf_loader_get_pixbuf(loader) : nullptr;
    if (pb) {
        const int w = gdk_pixbuf_get_width(pb);
        const int h = gdk_pixbuf_get_height(pb);
        const int64_t area = static_cast<int64_t>(w) * static_cast<int64_t>(h);
        if (w > 0 && h > 0 && w <= kMaxContextDecodeEdgePx && h <= kMaxContextDecodeEdgePx &&
            area <= kMaxContextDecodePixels) {
            g_object_ref(pb);
        } else {
            pb = nullptr;
        }
    }
    g_object_unref(loader);
    return pb;
}

std::string utf8TruncateMaxBytes(std::string_view sv, size_t maxBytes) {
    if (sv.size() <= maxBytes) {
        return std::string(sv);
    }
    size_t cut = maxBytes;
    while (cut > 0 && (static_cast<unsigned char>(sv[cut]) & 0xC0U) == 0x80U) {
        --cut;
    }
    while (cut > 0 && (sv[cut - 1] == ' ' || sv[cut - 1] == '\t' || sv[cut - 1] == '\r')) {
        --cut;
    }
    return std::string(sv.substr(0, cut));
}

}  // namespace

struct InkPromptPad::Impl {
    GtkWidget* refWindow = nullptr;
    GtkWidget* root = nullptr;
    GtkWidget* titleLabel = nullptr;
    GtkWidget* heightBtn = nullptr;
    GtkWidget* toolModeBtn = nullptr;
    GtkWidget* clearBtn = nullptr;
    GtkWidget* submitBtn = nullptr;
    GtkWidget* closeBtn = nullptr;
    GtkWidget* canvas = nullptr;

    bool rootDestroyed = false;
    bool destroying = false;
    bool visible = false;
    bool darkMode = false;
    bool eraserToolActive = false;
    size_t heightTierIdx = 0;
    double customHeightDp = 0.0;
    int currentHeightPx = 0;
    int animStartHeightPx = 0;
    int animTargetHeightPx = 0;
    gint64 heightAnimStartUs = 0;
    guint heightAnimTickId = 0;
    bool resizingBottom = false;
    double resizeStartRootY = 0.0;
    int resizeStartHeightPx = 0;
    gint64 lastStylusEventUs = 0;

    std::vector<InkStroke> strokes;
    InkStroke activeStroke;
    bool isDrawing = false;
    bool isErasing = false;
    double lastPressure = kDefaultPressure;
    double eraserX = 0.0;
    double eraserY = 0.0;
    bool showEraserCursor = false;

    std::function<void(bool)> onInkChanged;
    std::function<void()> onSubmitRequested;
    std::function<void()> onCloseRequested;
    std::function<void(bool)> onToolModeChanged;

    /// Rejects touchscreen palm contacts shortly after stylus activity without blocking pure-touch users.
    bool shouldIgnoreTouchPalm(const GdkEvent* ev) {
        if (!ev) {
            return false;
        }
        GdkDevice* srcDev = gdk_event_get_source_device(ev);
        if (!srcDev) {
            return false;
        }
        const GdkInputSource src = gdk_device_get_source(srcDev);
        const gint64 nowUs = g_get_monotonic_time();
        if (src == GDK_SOURCE_PEN || src == GDK_SOURCE_ERASER) {
            this->lastStylusEventUs = nowUs;
            return false;
        }
        if (src == GDK_SOURCE_TOUCHSCREEN && this->lastStylusEventUs > 0 &&
            (nowUs - this->lastStylusEventUs) < 1500000) {
            return true;
        }
        return false;
    }

    GtkWidget* dpiContextWidget() const noexcept {
        if (this->canvas && !this->rootDestroyed) {
            return this->canvas;
        }
        return this->refWindow;
    }

    double currentDpiScale() const noexcept {
        return StudioDpi::getUiDpiScale(dpiContextWidget());
    }

    void stopHeightAnim() {
        if (this->heightAnimTickId != 0 && this->canvas && !this->rootDestroyed) {
            gtk_widget_remove_tick_callback(this->canvas, this->heightAnimTickId);
        }
        this->heightAnimTickId = 0;
    }

    int targetHeightPx() const noexcept {
        const double hDp = (this->customHeightDp > 10.0)
                                   ? std::clamp(this->customHeightDp, 120.0, 320.0)
                                   : kPadHeightTiersDp[this->heightTierIdx % kPadHeightTiersDp.size()];
        return StudioDpi::dp(hDp, dpiContextWidget());
    }

    bool isReduceMotionEnabled() const noexcept {
        gboolean anim = TRUE;
        if (GtkSettings* gs = gtk_settings_get_default()) {
            g_object_get(gs, "gtk-enable-animations", &anim, nullptr);
        }
        return anim == FALSE;
    }

    void applyCanvasHeightTier(bool animate = false) {
        if (!this->canvas || this->rootDestroyed) {
            return;
        }
        const int targetPx = targetHeightPx();
        if (!animate || isReduceMotionEnabled() || !gtk_widget_get_realized(this->canvas) ||
            !gtk_widget_get_mapped(this->canvas) || this->currentHeightPx <= 0 ||
            this->currentHeightPx == targetPx) {
            stopHeightAnim();
            this->currentHeightPx = targetPx;
            gtk_widget_set_size_request(this->canvas, -1, targetPx);
            gtk_widget_queue_resize(this->canvas);
            return;
        }
        stopHeightAnim();
        this->animStartHeightPx = this->currentHeightPx;
        this->animTargetHeightPx = targetPx;
        this->heightAnimStartUs = g_get_monotonic_time();
        this->heightAnimTickId = gtk_widget_add_tick_callback(
                this->canvas,
                +[](GtkWidget* w, GdkFrameClock*, gpointer p) -> gboolean {
                    auto* self = static_cast<Impl*>(p);
                    if (!self || self->rootDestroyed) {
                        return G_SOURCE_REMOVE;
                    }
                    const double ms = static_cast<double>(g_get_monotonic_time() - self->heightAnimStartUs) / 1000.0;
                    const double t = std::clamp(ms / 140.0, 0.0, 1.0);
                    const double inv = 1.0 - t;
                    const double ease = 1.0 - inv * inv * inv;
                    const int curPx = static_cast<int>(std::lround(
                            self->animStartHeightPx + (self->animTargetHeightPx - self->animStartHeightPx) * ease));
                    if (curPx != self->currentHeightPx) {
                        self->currentHeightPx = curPx;
                        gtk_widget_set_size_request(w, -1, curPx);
                        gtk_widget_queue_resize(w);
                    }
                    if (t >= 1.0) {
                        self->heightAnimTickId = 0;
                        return G_SOURCE_REMOVE;
                    }
                    return G_SOURCE_CONTINUE;
                },
                this, nullptr);
    }

    void syncToolModeButton() {
        if (!this->toolModeBtn || this->rootDestroyed) {
            return;
        }
        GtkStyleContext* sc = gtk_widget_get_style_context(this->toolModeBtn);
        if (this->eraserToolActive) {
            gtk_button_set_label(GTK_BUTTON(this->toolModeBtn), "⌫ 橡皮");
            gtk_widget_set_tooltip_text(this->toolModeBtn, "当前为橡皮擦，点击或按 E 切回手写笔");
            gtk_style_context_add_class(sc, "ink-eraser-active");
        } else {
            gtk_button_set_label(GTK_BUTTON(this->toolModeBtn), "✍ 笔");
            gtk_widget_set_tooltip_text(this->toolModeBtn, "当前为手写笔，点击或按 E 切换橡皮擦");
            gtk_style_context_remove_class(sc, "ink-eraser-active");
        }
    }

    void setCursorName(const char* name) {
        if (!this->canvas || this->rootDestroyed) {
            return;
        }
        GdkWindow* gwin = gtk_widget_get_window(this->canvas);
        if (!gwin) {
            return;
        }
        if (!name || !*name) {
            gdk_window_set_cursor(gwin, nullptr);
            return;
        }
        if (GdkCursor* cur = gdk_cursor_new_from_name(gtk_widget_get_display(this->canvas), name)) {
            gdk_window_set_cursor(gwin, cur);
            g_object_unref(cur);
        }
    }

    bool isInBottomResizeHandle(double y) const noexcept {
        if (!this->canvas || this->rootDestroyed) {
            return false;
        }
        const int allocH = gtk_widget_get_allocated_height(this->canvas);
        return allocH > 24 && y >= static_cast<double>(allocH) - StudioDpi::dpf(9.0, dpiContextWidget());
    }

    void syncActionButtons() {
        if (this->rootDestroyed) {
            return;
        }
        const gboolean hasAny = this->strokes.empty() ? FALSE : TRUE;
        if (this->clearBtn) {
            gtk_widget_set_sensitive(this->clearBtn, hasAny);
        }
        if (this->submitBtn) {
            gtk_widget_set_sensitive(this->submitBtn, hasAny);
        }
        syncToolModeButton();
    }

    void queueCanvasRedraw() {
        if (this->canvas && !this->rootDestroyed) {
            gtk_widget_queue_draw(this->canvas);
        }
    }

    void notifyInkChanged() {
        syncActionButtons();
        if (this->onInkChanged && !this->destroying) {
            this->onInkChanged(!this->strokes.empty());
        }
    }

    bool eraseAlongSegment(double x0, double y0, double x1, double y1) {
        if (this->strokes.empty()) {
            return false;
        }
        const double radius = StudioDpi::dpf(7.5, dpiContextWidget());
        const size_t beforeCount = this->strokes.size();
        this->strokes.erase(
                std::remove_if(this->strokes.begin(), this->strokes.end(),
                               [&](const InkStroke& s) {
                                   return strokeHitByEraserSegment(s, x0, y0, x1, y1, radius);
                               }),
                this->strokes.end());
        if (this->strokes.size() != beforeCount) {
            queueCanvasRedraw();
            notifyInkChanged();
            return true;
        }
        return false;
    }

    /// Cleanly resets active drawing/erasing state on focus loss, grab-broken, unmap, hide, or button-up drift.
    void resetActivePointerInteraction(bool commitMultiPointStroke) {
        const bool hadVisualState = this->isDrawing || this->isErasing || this->resizingBottom ||
                                    this->showEraserCursor || !this->activeStroke.points.empty();
        this->isDrawing = false;
        this->isErasing = false;
        this->resizingBottom = false;
        this->showEraserCursor = false;

        if (!this->activeStroke.points.empty()) {
            if (commitMultiPointStroke && this->activeStroke.points.size() >= 2) {
                this->activeStroke.recomputeBounds();
                this->strokes.push_back(std::move(this->activeStroke));
                this->activeStroke = InkStroke{};
                queueCanvasRedraw();
                notifyInkChanged();
                return;
            }
            this->activeStroke = InkStroke{};
        }

        if (hadVisualState) {
            queueCanvasRedraw();
        }
    }

    cairo_surface_t* renderTightHandwritingSurface(int* outWidthPx, int* outHeightPx) const {
        if (outWidthPx) {
            *outWidthPx = 0;
        }
        if (outHeightPx) {
            *outHeightPx = 0;
        }
        if (this->strokes.empty()) {
            return nullptr;
        }

        double minX = std::numeric_limits<double>::infinity();
        double minY = std::numeric_limits<double>::infinity();
        double maxX = -std::numeric_limits<double>::infinity();
        double maxY = -std::numeric_limits<double>::infinity();

        for (const auto& s: this->strokes) {
            if (s.points.empty()) {
                continue;
            }
            minX = std::min(minX, s.minX);
            minY = std::min(minY, s.minY);
            maxX = std::max(maxX, s.maxX);
            maxY = std::max(maxY, s.maxY);
        }
        if (!std::isfinite(minX) || !std::isfinite(minY)) {
            return nullptr;
        }

        minX -= kTightPaddingPx;
        minY -= kTightPaddingPx;
        maxX += kTightPaddingPx;
        maxY += kTightPaddingPx;

        const double cropW = std::max(1.0, maxX - minX);
        const double cropH = std::max(1.0, maxY - minY);
        const double maxH = (cropH < 110.0) ? 84.0 : 220.0;
        const double maxW = 640.0;

        double desiredScale = 1.0;
        const double minDim = std::min(cropW, cropH);
        if (minDim < 32.0) {
            desiredScale = std::min(1.25, 32.0 / minDim);
        }
        const double scale = std::min({desiredScale, maxW / cropW, maxH / cropH});

        const int surfW = std::clamp(static_cast<int>(std::lround(cropW * scale)), 32, 640);
        const int surfH = std::clamp(static_cast<int>(std::lround(cropH * scale)), 32, static_cast<int>(maxH));

        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, surfW, surfH);
        if (!surf || cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
            if (surf) {
                cairo_surface_destroy(surf);
            }
            return nullptr;
        }

        cairo_t* cr = cairo_create(surf);
        // Pure white background #FFFFFF
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_paint(cr);

        const double offsetX = (static_cast<double>(surfW) - cropW * scale) * 0.5;
        const double offsetY = (static_cast<double>(surfH) - cropH * scale) * 0.5;
        cairo_save(cr);
        cairo_translate(cr, offsetX, offsetY);
        cairo_scale(cr, scale, scale);
        cairo_translate(cr, -minX, -minY);

        // High-contrast deep black ink #111620 regardless of UI theme
        cairo_set_source_rgb(cr, 17.0 / 255.0, 22.0 / 255.0, 32.0 / 255.0);
        for (const auto& s: this->strokes) {
            drawStrokeSmooth(cr, s);
        }
        cairo_restore(cr);
        cairo_destroy(cr);

        if (outWidthPx) {
            *outWidthPx = surfW;
        }
        if (outHeightPx) {
            *outHeightPx = surfH;
        }
        return surf;
    }

    static void onRootDestroy(GtkWidget* /*w*/, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        if (!self) {
            return;
        }
        self->stopHeightAnim();
        self->rootDestroyed = true;
        self->isDrawing = false;
        self->isErasing = false;
        self->resizingBottom = false;
        self->showEraserCursor = false;
        self->activeStroke = InkStroke{};
        self->titleLabel = nullptr;
        self->heightBtn = nullptr;
        self->toolModeBtn = nullptr;
        self->clearBtn = nullptr;
        self->submitBtn = nullptr;
        self->closeBtn = nullptr;
        self->canvas = nullptr;
    }

    static void onCanvasRealize(GtkWidget* widget, gpointer /*data*/) {
        if (GdkWindow* win = gtk_widget_get_window(widget)) {
            gdk_window_set_event_compression(win, FALSE);
        }
    }

    static void onCanvasUnmap(GtkWidget* /*widget*/, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        if (!self || self->rootDestroyed) {
            return;
        }
        self->resetActivePointerInteraction(/*commitMultiPointStroke=*/true);
    }

    static gboolean onCanvasGrabBroken(GtkWidget* /*widget*/, GdkEventGrabBroken* /*ev*/, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        if (!self || self->rootDestroyed) {
            return FALSE;
        }
        self->resetActivePointerInteraction(/*commitMultiPointStroke=*/true);
        return FALSE;
    }

    static gboolean onCanvasDraw(GtkWidget* widget, cairo_t* cr, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        if (!self || self->rootDestroyed) {
            return FALSE;
        }

        const int w = std::max(1, gtk_widget_get_allocated_width(widget));
        const int h = std::max(1, gtk_widget_get_allocated_height(widget));
        const double dw = static_cast<double>(w);
        const double dh = static_cast<double>(h);
        const double dpiScale = self->currentDpiScale();

        cairo_save(cr);
        drawRoundedRect(cr, 0.0, 0.0, dw, dh, 8.0 * dpiScale);
        cairo_clip(cr);

        // Background fill: Light #FAFBFD / Dark #1B212C
        if (self->darkMode) {
            cairo_set_source_rgb(cr, 27.0 / 255.0, 33.0 / 255.0, 44.0 / 255.0);
        } else {
            cairo_set_source_rgb(cr, 250.0 / 255.0, 251.0 / 255.0, 253.0 / 255.0);
        }
        cairo_paint(cr);

        // Subtle dot grid
        const double gridStep = std::max(10.0, 16.0 * dpiScale);
        const double dotRadius = std::max(0.65, 0.85 * dpiScale);
        if (self->darkMode) {
            cairo_set_source_rgba(cr, 180.0 / 255.0, 194.0 / 255.0, 218.0 / 255.0, 0.15);
        } else {
            cairo_set_source_rgba(cr, 100.0 / 255.0, 122.0 / 255.0, 156.0 / 255.0, 0.22);
        }
        for (double y = gridStep * 0.75; y < dh; y += gridStep) {
            for (double x = gridStep * 0.75; x < dw; x += gridStep) {
                cairo_new_sub_path(cr);
                cairo_arc(cr, x, y, dotRadius, 0.0, 2.0 * M_PI);
            }
        }
        cairo_fill(cr);

        const bool emptyCanvas = self->strokes.empty() && self->activeStroke.points.empty();
        if (emptyCanvas) {
            PangoLayout* layout = pango_cairo_create_layout(cr);
            if (layout) {
                PangoFontDescription* desc = pango_font_description_from_string("Sans");
                if (desc) {
                    pango_font_description_set_absolute_size(
                            desc, static_cast<int>(std::lround(13.0 * dpiScale * PANGO_SCALE)));
                    pango_layout_set_font_description(layout, desc);
                    pango_font_description_free(desc);
                }
                pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
                pango_layout_set_width(
                        layout, std::max(40, w - static_cast<int>(std::lround(24.0 * dpiScale))) * PANGO_SCALE);
                pango_layout_set_text(layout, "直接用数位笔手写你的问题或公式…", -1);

                int tw = 0;
                int th = 0;
                pango_layout_get_pixel_size(layout, &tw, &th);
                if (self->darkMode) {
                    cairo_set_source_rgba(cr, 148.0 / 255.0, 163.0 / 255.0, 184.0 / 255.0, 0.56);
                } else {
                    cairo_set_source_rgba(cr, 87.0 / 255.0, 103.0 / 255.0, 125.0 / 255.0, 0.58);
                }
                cairo_move_to(cr, std::max(0.0, (dw - static_cast<double>(tw)) * 0.5),
                              std::max(0.0, (dh - static_cast<double>(th)) * 0.5));
                pango_cairo_show_layout(cr, layout);
                g_object_unref(layout);
            }
        } else {
            // Ink strokes: Light #182232 / Dark #EEF3FB
            if (self->darkMode) {
                cairo_set_source_rgb(cr, 238.0 / 255.0, 243.0 / 255.0, 251.0 / 255.0);
            } else {
                cairo_set_source_rgb(cr, 24.0 / 255.0, 34.0 / 255.0, 50.0 / 255.0);
            }
            for (const auto& s: self->strokes) {
                drawStrokeSmooth(cr, s);
            }
            if (!self->activeStroke.points.empty()) {
                drawStrokeSmooth(cr, self->activeStroke);
            }
        }

        if (self->showEraserCursor) {
            const double er = StudioDpi::dpf(7.5, self->dpiContextWidget());
            cairo_new_sub_path(cr);
            cairo_arc(cr, self->eraserX, self->eraserY, er, 0.0, 2.0 * M_PI);
            if (self->darkMode) {
                cairo_set_source_rgba(cr, 248.0 / 255.0, 113.0 / 255.0, 113.0 / 255.0, 0.22);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 248.0 / 255.0, 113.0 / 255.0, 113.0 / 255.0, 0.72);
            } else {
                cairo_set_source_rgba(cr, 220.0 / 255.0, 38.0 / 255.0, 38.0 / 255.0, 0.14);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 220.0 / 255.0, 38.0 / 255.0, 38.0 / 255.0, 0.65);
            }
            cairo_set_line_width(cr, std::max(1.0, 1.1 * dpiScale));
            cairo_stroke(cr);
        }

        // Subtle centered bottom drag handle bar for smooth manual height resizing
        const double handleW = 28.0 * dpiScale;
        const double handleH = 3.0 * dpiScale;
        const double handleX = (dw - handleW) * 0.5;
        const double handleY = dh - 5.5 * dpiScale;
        drawRoundedRect(cr, handleX, handleY, handleW, handleH, handleH * 0.5);
        if (self->darkMode) {
            cairo_set_source_rgba(cr, 180.0 / 255.0, 196.0 / 255.0, 222.0 / 255.0,
                                  self->resizingBottom ? 0.56 : 0.24);
        } else {
            cairo_set_source_rgba(cr, 71.0 / 255.0, 85.0 / 255.0, 105.0 / 255.0,
                                  self->resizingBottom ? 0.50 : 0.22);
        }
        cairo_fill(cr);

        cairo_restore(cr);
        return TRUE;
    }

    static gboolean onCanvasProximityIn(GtkWidget* widget, GdkEventProximity* /*ev*/, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        if (!self || self->rootDestroyed) {
            return FALSE;
        }
        if (widget && gtk_widget_get_can_focus(widget) && !gtk_widget_has_focus(widget)) {
            gtk_widget_grab_focus(widget);
        }
        return FALSE;
    }

    static gboolean onCanvasKeyPress(GtkWidget* /*widget*/, GdkEventKey* key, gpointer data) {
        auto* pad = static_cast<InkPromptPad*>(data);
        if (!pad || !key || !pad->impl || pad->impl->rootDestroyed) {
            return FALSE;
        }
        const auto mods = key->state & gtk_accelerator_get_default_mod_mask();
        if (mods == GDK_CONTROL_MASK && (key->keyval == GDK_KEY_z || key->keyval == GDK_KEY_Z)) {
            pad->undoLastStroke();
            return TRUE;
        }
        return FALSE;
    }

    static gboolean onCanvasButtonPress(GtkWidget* widget, GdkEventButton* bev, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        if (!self || !bev || self->rootDestroyed || bev->type != GDK_BUTTON_PRESS) {
            return FALSE;
        }

        const GdkEvent* ev = reinterpret_cast<const GdkEvent*>(bev);
        if (self->shouldIgnoreTouchPalm(ev)) {
            return TRUE;
        }
        if (widget && gtk_widget_get_can_focus(widget) && !gtk_widget_has_focus(widget)) {
            gtk_widget_grab_focus(widget);
        }
        if (bev->button == GDK_BUTTON_PRIMARY && !self->eraserToolActive && !isEraserDeviceEvent(ev) &&
            self->isInBottomResizeHandle(bev->y)) {
            self->stopHeightAnim();
            self->resizingBottom = true;
            self->resizeStartRootY = bev->y_root;
            self->resizeStartHeightPx = std::max(StudioDpi::dp(120.0, widget), gtk_widget_get_allocated_height(widget));
            self->setCursorName("ns-resize");
            return TRUE;
        }
        if (isEraserInputEvent(ev, bev->button, bev->state) ||
            (self->eraserToolActive && bev->button == GDK_BUTTON_PRIMARY)) {
            self->isDrawing = false;
            self->activeStroke = InkStroke{};
            self->isErasing = true;
            self->eraserX = bev->x;
            self->eraserY = bev->y;
            self->showEraserCursor = true;
            self->eraseAlongSegment(bev->x, bev->y, bev->x, bev->y);
            self->queueCanvasRedraw();
            return TRUE;
        }

        if (bev->button != GDK_BUTTON_PRIMARY) {
            return FALSE;
        }

        self->isErasing = false;
        self->showEraserCursor = false;
        self->isDrawing = true;
        self->activeStroke = InkStroke{};
        self->lastPressure = extractEventPressure(ev);
        const double hw = mapPressureToHalfWidthPx(self->lastPressure, self->currentDpiScale());
        self->activeStroke.points.push_back(InkPoint{bev->x, bev->y, hw});
        self->queueCanvasRedraw();
        return TRUE;
    }

    static gboolean onCanvasMotion(GtkWidget* widget, GdkEventMotion* mev, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        if (!self || !mev || self->rootDestroyed) {
            return FALSE;
        }

        const GdkEvent* ev = reinterpret_cast<const GdkEvent*>(mev);
        if (self->shouldIgnoreTouchPalm(ev)) {
            return TRUE;
        }
        if (self->resizingBottom) {
            if ((mev->state & GDK_BUTTON1_MASK) == 0) {
                self->resizingBottom = false;
                self->setCursorName(nullptr);
                self->queueCanvasRedraw();
                return TRUE;
            }
            const double dpiScale = std::max(0.5, self->currentDpiScale());
            const int minPx = StudioDpi::dp(120.0, widget);
            const int maxPx = StudioDpi::dp(320.0, widget);
            const int nextPx =
                    std::clamp(self->resizeStartHeightPx + static_cast<int>(std::lround(mev->y_root - self->resizeStartRootY)),
                               minPx, maxPx);
            if (nextPx != self->currentHeightPx) {
                self->currentHeightPx = nextPx;
                self->customHeightDp = static_cast<double>(nextPx) / dpiScale;
                gtk_widget_set_size_request(widget, -1, nextPx);
                gtk_widget_queue_resize(widget);
            }
            return TRUE;
        }
        const bool btn1Held = (mev->state & GDK_BUTTON1_MASK) != 0;
        const bool btn3Held = (mev->state & GDK_BUTTON3_MASK) != 0;
        const bool eraserDevice = isEraserDeviceEvent(ev);
        const bool toolEraser = self->eraserToolActive && !eraserDevice;

        if (!self->isDrawing && !self->isErasing && !btn1Held && !btn3Held && !eraserDevice && !toolEraser) {
            self->setCursorName(self->isInBottomResizeHandle(mev->y) ? "ns-resize" : nullptr);
        }

        // Eraser motion: right-button drag, physical eraser tip, or active eraser tool mode
        if (btn3Held || eraserDevice || toolEraser || self->isErasing) {
            const bool activelyErasing = btn3Held || ((eraserDevice || toolEraser) && btn1Held);
            if (!activelyErasing) {
                self->isErasing = false;
                if (eraserDevice || toolEraser) {
                    self->eraserX = mev->x;
                    self->eraserY = mev->y;
                    self->showEraserCursor = true;
                    self->queueCanvasRedraw();
                } else if (self->showEraserCursor) {
                    self->showEraserCursor = false;
                    self->queueCanvasRedraw();
                }
                return FALSE;
            }

            const double prevX = (self->isErasing && self->showEraserCursor) ? self->eraserX : mev->x;
            const double prevY = (self->isErasing && self->showEraserCursor) ? self->eraserY : mev->y;
            self->isDrawing = false;
            self->activeStroke = InkStroke{};
            self->isErasing = true;
            self->eraserX = mev->x;
            self->eraserY = mev->y;
            self->showEraserCursor = true;
            self->eraseAlongSegment(prevX, prevY, mev->x, mev->y);
            self->queueCanvasRedraw();
            return TRUE;
        }

        if (self->showEraserCursor) {
            self->showEraserCursor = false;
            self->queueCanvasRedraw();
        }

        // If button-release happened outside the widget, finalize the active stroke immediately
        if (!btn1Held) {
            if (self->isDrawing) {
                self->resetActivePointerInteraction(/*commitMultiPointStroke=*/true);
            }
            return FALSE;
        }

        if (!self->isDrawing) {
            return FALSE;
        }

        const double rawP = extractEventPressure(ev);
        const double smoothP = 0.65 * rawP + 0.35 * self->lastPressure;
        self->lastPressure = smoothP;
        const double hw = mapPressureToHalfWidthPx(smoothP, self->currentDpiScale());

        if (!self->activeStroke.points.empty()) {
            auto& lastPt = self->activeStroke.points.back();
            const double dx = mev->x - lastPt.x;
            const double dy = mev->y - lastPt.y;
            if (dx * dx + dy * dy < 0.36) {
                lastPt.halfWidth = std::max(lastPt.halfWidth, hw);
                return TRUE;
            }
        }

        self->activeStroke.points.push_back(InkPoint{mev->x, mev->y, hw});
        self->queueCanvasRedraw();
        return TRUE;
    }

    static gboolean onCanvasButtonRelease(GtkWidget* /*widget*/, GdkEventButton* bev, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        if (!self || !bev || self->rootDestroyed) {
            return FALSE;
        }

        if (self->shouldIgnoreTouchPalm(reinterpret_cast<const GdkEvent*>(bev))) {
            return TRUE;
        }

        if (self->resizingBottom) {
            self->resizingBottom = false;
            self->setCursorName(self->isInBottomResizeHandle(bev->y) ? "ns-resize" : nullptr);
            self->queueCanvasRedraw();
            return TRUE;
        }

        if (self->isErasing || bev->button == GDK_BUTTON_SECONDARY) {
            if (self->isErasing) {
                const double prevX = self->showEraserCursor ? self->eraserX : bev->x;
                const double prevY = self->showEraserCursor ? self->eraserY : bev->y;
                self->eraseAlongSegment(prevX, prevY, bev->x, bev->y);
            }
            self->isErasing = false;
            self->showEraserCursor = self->eraserToolActive;
            self->queueCanvasRedraw();
            return TRUE;
        }

        if (!self->isDrawing) {
            return FALSE;
        }

        const GdkEvent* ev = reinterpret_cast<const GdkEvent*>(bev);
        const double rawP = extractEventPressure(ev);
        const double smoothP = 0.5 * rawP + 0.5 * self->lastPressure;
        const double hw = mapPressureToHalfWidthPx(smoothP, self->currentDpiScale());
        if (self->activeStroke.points.empty()) {
            self->activeStroke.points.push_back(InkPoint{bev->x, bev->y, hw});
        } else {
            const auto& lastPt = self->activeStroke.points.back();
            const double dx = bev->x - lastPt.x;
            const double dy = bev->y - lastPt.y;
            if (dx * dx + dy * dy >= 0.25) {
                self->activeStroke.points.push_back(InkPoint{bev->x, bev->y, hw});
            }
        }

        self->isDrawing = false;
        self->activeStroke.recomputeBounds();
        commitActiveStrokeIfNonEmpty(self);
        return TRUE;
    }

    static void commitActiveStrokeIfNonEmpty(Impl* self) {
        if (!self || self->activeStroke.points.empty()) {
            return;
        }
        self->strokes.push_back(std::move(self->activeStroke));
        self->activeStroke = InkStroke{};
        self->queueCanvasRedraw();
        self->notifyInkChanged();
    }

    static gboolean onCanvasLeaveOrProximityOut(GtkWidget* /*widget*/, GdkEvent* ev, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        if (!self || self->rootDestroyed) {
            return FALSE;
        }
        if (ev && ev->type == GDK_PROXIMITY_OUT) {
            self->resetActivePointerInteraction(/*commitMultiPointStroke=*/true);
            return FALSE;
        }
        if (!self->resizingBottom) {
            self->setCursorName(nullptr);
        }
        if (self->showEraserCursor && !self->isErasing) {
            self->showEraserCursor = false;
            self->queueCanvasRedraw();
        }
        return FALSE;
    }

    static void onHeightClicked(GtkButton* /*btn*/, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        if (!self || self->rootDestroyed) {
            return;
        }
        self->customHeightDp = 0.0;
        self->heightTierIdx = (self->heightTierIdx + 1) % kPadHeightTiersDp.size();
        self->applyCanvasHeightTier(/*animate=*/true);
    }

    static void onToolModeClicked(GtkButton* /*btn*/, gpointer data) {
        auto* pad = static_cast<InkPromptPad*>(data);
        if (!pad || !pad->impl || pad->impl->rootDestroyed) {
            return;
        }
        pad->toggleEraserMode();
        if (pad->impl->onToolModeChanged && !pad->impl->destroying) {
            pad->impl->onToolModeChanged(pad->impl->eraserToolActive);
        }
    }

    static void onClearClicked(GtkButton* /*btn*/, gpointer data) {
        auto* pad = static_cast<InkPromptPad*>(data);
        if (pad) {
            pad->clear();
        }
    }

    static void onSubmitClicked(GtkButton* /*btn*/, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        if (!self || self->rootDestroyed || self->strokes.empty()) {
            return;
        }
        if (self->onSubmitRequested && !self->destroying) {
            self->onSubmitRequested();
        }
    }

    static void onCloseClicked(GtkButton* /*btn*/, gpointer data) {
        auto* pad = static_cast<InkPromptPad*>(data);
        if (!pad || !pad->impl || pad->impl->rootDestroyed) {
            return;
        }
        if (pad->impl->onCloseRequested && !pad->impl->destroying) {
            pad->impl->onCloseRequested();
        } else {
            pad->setVisible(false);
        }
    }

    static gboolean onCanvasTouch(GtkWidget* /*widget*/, GdkEventTouch* tev, gpointer data) {
        auto* self = static_cast<Impl*>(data);
        if (!self || self->rootDestroyed) {
            return FALSE;
        }
        if (self->shouldIgnoreTouchPalm(reinterpret_cast<const GdkEvent*>(tev))) {
            return TRUE;
        }
        return FALSE;
    }
};

InkPromptPad::InkPromptPad(GtkWidget* refWindow) : impl(std::make_unique<Impl>()) {
    warmUpPangoFontMapOnce();

    this->impl->refWindow = refWindow;
    if (this->impl->refWindow) {
        g_object_add_weak_pointer(G_OBJECT(this->impl->refWindow),
                                  reinterpret_cast<gpointer*>(&this->impl->refWindow));
    }

    GtkWidget* rootBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(5.0, refWindow));
    g_object_ref_sink(rootBox);
    this->impl->root = rootBox;
    gtk_style_context_add_class(gtk_widget_get_style_context(rootBox), "ink-prompt-pad-card");
    gtk_widget_set_no_show_all(rootBox, TRUE);
    g_signal_connect(rootBox, "destroy", G_CALLBACK(&Impl::onRootDestroy), this->impl.get());

    // Compact header bar
    GtkWidget* headerBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4.0, refWindow));
    GtkWidget* titleLbl = gtk_label_new("✍ 手写提问（支持公式与草图）");
    gtk_label_set_xalign(GTK_LABEL(titleLbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(titleLbl), PANGO_ELLIPSIZE_END);
    gtk_widget_set_halign(titleLbl, GTK_ALIGN_START);
    this->impl->titleLabel = titleLbl;
    gtk_box_pack_start(GTK_BOX(headerBox), titleLbl, TRUE, TRUE, 0);

    auto makeToolBtn = [](const char* labelText, const char* tooltip, bool primaryAccent) -> GtkWidget* {
        GtkWidget* btn = gtk_button_new_with_label(labelText);
        gtk_widget_set_can_focus(btn, FALSE);
        GtkStyleContext* ctx = gtk_widget_get_style_context(btn);
        gtk_style_context_add_class(ctx, "ai-chip-btn");
        if (primaryAccent) {
            gtk_style_context_add_class(ctx, "active");
        }
        if (tooltip && *tooltip) {
            gtk_widget_set_tooltip_text(btn, tooltip);
        }
        return btn;
    };

    this->impl->heightBtn = makeToolBtn("↕ 高度", "平滑切换手写区高度（也可拖拽手写框底边自由调高）", false);
    this->impl->toolModeBtn = makeToolBtn("✍ 笔", "当前为手写笔，点击或按 E 切换橡皮擦", false);
    this->impl->clearBtn = makeToolBtn("清空", "清空全部手写笔迹", false);
    this->impl->submitBtn = makeToolBtn("✦ 发送", "发送手写问题", true);
    this->impl->closeBtn = makeToolBtn("×", "收起手写提问板", false);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->impl->closeBtn), "ink-pad-close-btn");

    g_signal_connect(this->impl->heightBtn, "clicked", G_CALLBACK(&Impl::onHeightClicked), this->impl.get());
    g_signal_connect(this->impl->toolModeBtn, "clicked", G_CALLBACK(&Impl::onToolModeClicked), this);
    g_signal_connect(this->impl->clearBtn, "clicked", G_CALLBACK(&Impl::onClearClicked), this);
    g_signal_connect(this->impl->submitBtn, "clicked", G_CALLBACK(&Impl::onSubmitClicked), this->impl.get());
    g_signal_connect(this->impl->closeBtn, "clicked", G_CALLBACK(&Impl::onCloseClicked), this);

    gtk_box_pack_start(GTK_BOX(headerBox), this->impl->heightBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(headerBox), this->impl->toolModeBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(headerBox), this->impl->clearBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(headerBox), this->impl->submitBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(headerBox), this->impl->closeBtn, FALSE, FALSE, 0);

    // Stylus drawing canvas
    GtkWidget* canvasArea = gtk_drawing_area_new();
    this->impl->canvas = canvasArea;
    gtk_style_context_add_class(gtk_widget_get_style_context(canvasArea), "ink-pad-canvas");
    gtk_widget_set_hexpand(canvasArea, TRUE);
    gtk_widget_set_vexpand(canvasArea, FALSE);
    gtk_widget_set_can_focus(canvasArea, TRUE);
    gtk_widget_add_events(canvasArea,
                          GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK |
                                  GDK_BUTTON_MOTION_MASK | GDK_LEAVE_NOTIFY_MASK | GDK_PROXIMITY_IN_MASK |
                                  GDK_PROXIMITY_OUT_MASK | GDK_TOUCH_MASK | GDK_KEY_PRESS_MASK);

    g_signal_connect(canvasArea, "realize", G_CALLBACK(&Impl::onCanvasRealize), this->impl.get());
    g_signal_connect(canvasArea, "unmap", G_CALLBACK(&Impl::onCanvasUnmap), this->impl.get());
    g_signal_connect(canvasArea, "grab-broken-event", G_CALLBACK(&Impl::onCanvasGrabBroken), this->impl.get());
    g_signal_connect(canvasArea, "draw", G_CALLBACK(&Impl::onCanvasDraw), this->impl.get());
    g_signal_connect(canvasArea, "proximity-in-event", G_CALLBACK(&Impl::onCanvasProximityIn), this->impl.get());
    g_signal_connect(canvasArea, "key-press-event", G_CALLBACK(&Impl::onCanvasKeyPress), this);
    g_signal_connect(canvasArea, "button-press-event", G_CALLBACK(&Impl::onCanvasButtonPress), this->impl.get());
    g_signal_connect(canvasArea, "motion-notify-event", G_CALLBACK(&Impl::onCanvasMotion), this->impl.get());
    g_signal_connect(canvasArea, "button-release-event", G_CALLBACK(&Impl::onCanvasButtonRelease), this->impl.get());
    g_signal_connect(canvasArea, "touch-event", G_CALLBACK(&Impl::onCanvasTouch), this->impl.get());
    g_signal_connect(canvasArea, "leave-notify-event", G_CALLBACK(&Impl::onCanvasLeaveOrProximityOut),
                     this->impl.get());
    g_signal_connect(canvasArea, "proximity-out-event", G_CALLBACK(&Impl::onCanvasLeaveOrProximityOut),
                     this->impl.get());

    this->impl->applyCanvasHeightTier();
    this->impl->syncActionButtons();

    gtk_box_pack_start(GTK_BOX(rootBox), headerBox, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(rootBox), canvasArea, TRUE, TRUE, 0);

    // Show internal children while keeping root hidden until setVisible(true)
    gtk_widget_show_all(headerBox);
    gtk_widget_show(canvasArea);
}

InkPromptPad::~InkPromptPad() {
    if (!this->impl) {
        return;
    }
    this->impl->stopHeightAnim();
    this->impl->destroying = true;
    if (this->impl->refWindow) {
        g_object_remove_weak_pointer(G_OBJECT(this->impl->refWindow),
                                     reinterpret_cast<gpointer*>(&this->impl->refWindow));
        this->impl->refWindow = nullptr;
    }
    if (this->impl->root) {
        g_signal_handlers_disconnect_by_data(this->impl->root, this->impl.get());
        if (!this->impl->rootDestroyed) {
            gtk_widget_destroy(this->impl->root);
            this->impl->rootDestroyed = true;
        }
        g_object_unref(this->impl->root);
        this->impl->root = nullptr;
    }
}

GtkWidget* InkPromptPad::getWidget() const noexcept {
    if (!this->impl || this->impl->rootDestroyed) {
        return nullptr;
    }
    return this->impl->root;
}

void InkPromptPad::setVisible(bool visible) {
    if (!this->impl) {
        return;
    }
    if (!visible) {
        this->impl->stopHeightAnim();
        this->impl->resetActivePointerInteraction(/*commitMultiPointStroke=*/true);
    }
    this->impl->visible = visible;
    if (this->impl->root && !this->impl->rootDestroyed) {
        if (visible) {
            gtk_widget_show(this->impl->root);
            grabCanvasFocus();
        } else {
            gtk_widget_hide(this->impl->root);
        }
    }
}

bool InkPromptPad::isVisible() const noexcept {
    if (!this->impl) {
        return false;
    }
    if (this->impl->root && !this->impl->rootDestroyed) {
        return gtk_widget_get_visible(this->impl->root) != FALSE;
    }
    return this->impl->visible;
}

void InkPromptPad::setDarkMode(bool dark) {
    if (!this->impl || this->impl->darkMode == dark) {
        return;
    }
    this->impl->darkMode = dark;
    this->impl->queueCanvasRedraw();
}

bool InkPromptPad::hasInk() const noexcept {
    return this->impl && !this->impl->strokes.empty();
}

size_t InkPromptPad::getStrokeCount() const noexcept {
    return this->impl ? this->impl->strokes.size() : 0;
}

void InkPromptPad::clear() {
    if (!this->impl) {
        return;
    }
    const bool hadCompleted = !this->impl->strokes.empty();
    const bool hadActive = !this->impl->activeStroke.points.empty() || this->impl->isDrawing || this->impl->isErasing;
    this->impl->strokes.clear();
    this->impl->activeStroke = InkStroke{};
    this->impl->isDrawing = false;
    this->impl->isErasing = false;
    this->impl->showEraserCursor = false;
    this->impl->syncActionButtons();
    if (hadCompleted || hadActive) {
        this->impl->queueCanvasRedraw();
    }
    if (hadCompleted) {
        this->impl->notifyInkChanged();
    }
}

void InkPromptPad::undoLastStroke() {
    if (!this->impl || this->impl->strokes.empty()) {
        return;
    }
    this->impl->strokes.pop_back();
    this->impl->queueCanvasRedraw();
    this->impl->notifyInkChanged();
}

void InkPromptPad::addSimulatedStroke(const std::vector<std::pair<double, double>>& points, double pressure) {
    if (!this->impl || points.empty()) {
        return;
    }
    const double hw = mapPressureToHalfWidthPx(pressure, this->impl->currentDpiScale());
    InkStroke stroke;
    stroke.points.reserve(points.size());
    for (const auto& [x, y]: points) {
        stroke.points.push_back(InkPoint{x, y, hw});
    }
    stroke.recomputeBounds();
    this->impl->strokes.push_back(std::move(stroke));
    this->impl->queueCanvasRedraw();
    this->impl->notifyInkChanged();
}

void InkPromptPad::setOnInkChanged(std::function<void(bool hasInkNow)> cb) {
    if (this->impl) {
        this->impl->onInkChanged = std::move(cb);
    }
}

void InkPromptPad::setOnSubmitRequested(std::function<void()> cb) {
    if (this->impl) {
        this->impl->onSubmitRequested = std::move(cb);
    }
}

void InkPromptPad::setOnCloseRequested(std::function<void()> cb) {
    if (this->impl) {
        this->impl->onCloseRequested = std::move(cb);
    }
}

void InkPromptPad::setOnToolModeChanged(std::function<void(bool isEraser)> cb) {
    if (this->impl) {
        this->impl->onToolModeChanged = std::move(cb);
    }
}

void InkPromptPad::setEraserMode(bool eraser) {
    if (!this->impl || this->impl->eraserToolActive == eraser) {
        return;
    }
    this->impl->eraserToolActive = eraser;
    if (!eraser) {
        this->impl->isErasing = false;
        this->impl->showEraserCursor = false;
    }
    this->impl->syncToolModeButton();
    this->impl->queueCanvasRedraw();
}

bool InkPromptPad::isEraserMode() const noexcept {
    return this->impl && this->impl->eraserToolActive;
}

void InkPromptPad::toggleEraserMode() {
    if (!this->impl) {
        return;
    }
    setEraserMode(!this->impl->eraserToolActive);
}

void InkPromptPad::grabCanvasFocus() {
    if (this->impl && this->impl->canvas && !this->impl->rootDestroyed && gtk_widget_get_can_focus(this->impl->canvas)) {
        gtk_widget_grab_focus(this->impl->canvas);
    }
}

void InkPromptPad::resetHeightTier() {
    if (!this->impl) {
        return;
    }
    this->impl->customHeightDp = 0.0;
    this->impl->heightTierIdx = 0;
    this->impl->applyCanvasHeightTier(false);
}

std::string InkPromptPad::renderTightHandwritingBase64(int* outWidthPx, int* outHeightPx) const {
    if (!this->impl) {
        if (outWidthPx) *outWidthPx = 0;
        if (outHeightPx) *outHeightPx = 0;
        return {};
    }
    cairo_surface_t* surf = this->impl->renderTightHandwritingSurface(outWidthPx, outHeightPx);
    if (!surf) {
        return {};
    }
    return DocumentContextExtractor::encodeSurfaceToFastImageBase64AndDestroy(surf, 88);
}

std::string InkPromptPad::renderCompositeWithContextBase64(const std::string& contextImageBase64,
                                                           int* outWidthPx,
                                                           int* outHeightPx) const {
    if (outWidthPx) {
        *outWidthPx = 0;
    }
    if (outHeightPx) {
        *outHeightPx = 0;
    }
    if (!this->impl || this->impl->strokes.empty()) {
        return {};
    }
    if (contextImageBase64.empty()) {
        return renderTightHandwritingBase64(outWidthPx, outHeightPx);
    }

    // Non-empty contextImageBase64 MUST decode cleanly; never silently drop the context image on decode error.
    GdkPixbuf* ctxPixbuf = decodeBase64ToPixbuf(contextImageBase64);
    if (!ctxPixbuf) {
        return {};
    }

    int hwW = 0;
    int hwH = 0;
    cairo_surface_t* hwSurf = this->impl->renderTightHandwritingSurface(&hwW, &hwH);
    if (!hwSurf || hwW <= 0 || hwH <= 0) {
        if (hwSurf) {
            cairo_surface_destroy(hwSurf);
        }
        g_object_unref(ctxPixbuf);
        return {};
    }

    const int rawCtxW = gdk_pixbuf_get_width(ctxPixbuf);
    const int rawCtxH = gdk_pixbuf_get_height(ctxPixbuf);
    const int sepH = kCompositeBannerHeightPx;
    const int maxAllowedCtxH = std::max(1, kMaxCompositeEdgePx - sepH - hwH - 8);

    double ctxScale = 1.0;
    if (rawCtxW > 1280) {
        ctxScale = std::min(ctxScale, 1280.0 / static_cast<double>(rawCtxW));
    }
    if (rawCtxH > maxAllowedCtxH) {
        ctxScale = std::min(ctxScale, static_cast<double>(maxAllowedCtxH) / static_cast<double>(rawCtxH));
    }

    const int ctxW = std::clamp(static_cast<int>(std::floor(static_cast<double>(rawCtxW) * ctxScale)), 1, 1280);
    const int ctxH =
            std::clamp(static_cast<int>(std::floor(static_cast<double>(rawCtxH) * ctxScale)), 1, maxAllowedCtxH);

    const int totalW = std::clamp(std::max(ctxW, std::min(hwW, 640)), 220, 1280);
    const int64_t totalH64 =
            static_cast<int64_t>(ctxH) + static_cast<int64_t>(sepH) + static_cast<int64_t>(hwH) + 8LL;
    if (totalW <= 0 || totalW > kMaxCompositeEdgePx || totalH64 <= 0 || totalH64 > kMaxCompositeEdgePx) {
        cairo_surface_destroy(hwSurf);
        g_object_unref(ctxPixbuf);
        return {};
    }
    const int totalH = static_cast<int>(totalH64);

    cairo_surface_t* compSurf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, totalW, totalH);
    if (!compSurf || cairo_surface_status(compSurf) != CAIRO_STATUS_SUCCESS) {
        if (compSurf) {
            cairo_surface_destroy(compSurf);
        }
        cairo_surface_destroy(hwSurf);
        g_object_unref(ctxPixbuf);
        return {};
    }

    cairo_t* cr = cairo_create(compSurf);
    // Pure white canvas base
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_paint(cr);

    // Top section: context image
    cairo_save(cr);
    if (ctxScale != 1.0) {
        cairo_scale(cr, ctxScale, ctxScale);
    }
    gdk_cairo_set_source_pixbuf(cr, ctxPixbuf, 0.0, 0.0);
    cairo_paint(cr);
    cairo_restore(cr);
    g_object_unref(ctxPixbuf);

    // Middle section: 22px #1E293B separator banner with white Pango label
    cairo_set_source_rgb(cr, 30.0 / 255.0, 41.0 / 255.0, 59.0 / 255.0);
    cairo_rectangle(cr, 0.0, static_cast<double>(ctxH), static_cast<double>(totalW), static_cast<double>(sepH));
    cairo_fill(cr);

    if (PangoLayout* layout = pango_cairo_create_layout(cr)) {
        if (PangoFontDescription* desc = pango_font_description_from_string("Sans Bold")) {
            pango_font_description_set_absolute_size(desc, static_cast<int>(std::lround(11.5 * PANGO_SCALE)));
            pango_layout_set_font_description(layout, desc);
            pango_font_description_free(desc);
        }
        pango_layout_set_text(layout, "▼ USER HANDWRITTEN QUESTION (用户手写提问)", -1);
        int textW = 0;
        int textH = 0;
        pango_layout_get_pixel_size(layout, &textW, &textH);
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        const double textY = static_cast<double>(ctxH) + static_cast<double>(sepH - textH) * 0.5;
        cairo_move_to(cr, 8.0, textY);
        pango_cairo_show_layout(cr, layout);
        g_object_unref(layout);
    }

    // Bottom section: tight handwriting strip with 8px left margin
    const double availHwW = static_cast<double>(std::max(1, totalW - 8));
    const double hwScale = (static_cast<double>(hwW) > availHwW) ? (availHwW / static_cast<double>(hwW)) : 1.0;
    cairo_save(cr);
    cairo_translate(cr, 8.0, static_cast<double>(ctxH + sepH + 4));
    if (hwScale != 1.0) {
        cairo_scale(cr, hwScale, hwScale);
    }
    cairo_set_source_surface(cr, hwSurf, 0.0, 0.0);
    cairo_paint(cr);
    cairo_restore(cr);

    cairo_destroy(cr);
    cairo_surface_destroy(hwSurf);

    if (outWidthPx) {
        *outWidthPx = totalW;
    }
    if (outHeightPx) {
        *outHeightPx = totalH;
    }
    return DocumentContextExtractor::encodeSurfaceToFastImageBase64AndDestroy(compSurf, 88);
}

bool InkPromptPad::tryToggleWindowsTouchKeyboard() {
#ifdef _WIN32
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnon-virtual-dtor"
    struct ITipInvocationMin : public IUnknown {
        virtual HRESULT STDMETHODCALLTYPE Toggle(HWND hwndDesktop) = 0;
    };
#pragma GCC diagnostic pop

    // CLSID_UIHostNoLaunch: {4ce576fa-83dc-4f88-951c-9d0782b4e376}
    static const GUID kClsidUiHostNoLaunch = {
            0x4ce576fa, 0x83dc, 0x4f88, {0x95, 0x1c, 0x9d, 0x07, 0x82, 0xb4, 0xe3, 0x76}};
    // IID_ITipInvocation: {37c994e7-432b-4834-a2f7-dce1f13b834b}
    static const GUID kIidTipInvocation = {
            0x37c994e7, 0x432b, 0x4834, {0xa2, 0xf7, 0xdc, 0xe1, 0xf1, 0x3b, 0x83, 0x4b}};

    const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool shouldUninit = (hrInit == S_OK || hrInit == S_FALSE);
    if (SUCCEEDED(hrInit) || hrInit == RPC_E_CHANGED_MODE) {
        void* rawTip = nullptr;
        const HRESULT hrCreate = CoCreateInstance(kClsidUiHostNoLaunch, nullptr,
                                                  CLSCTX_INPROC_HANDLER | CLSCTX_LOCAL_SERVER,
                                                  kIidTipInvocation, &rawTip);
        if (SUCCEEDED(hrCreate) && rawTip != nullptr) {
            auto* tip = static_cast<ITipInvocationMin*>(rawTip);
            const HRESULT hrToggle = tip->Toggle(GetDesktopWindow());
            tip->Release();
            if (shouldUninit) {
                CoUninitialize();
            }
            if (SUCCEEDED(hrToggle)) {
                return true;
            }
        } else if (shouldUninit) {
            CoUninitialize();
        }
    }

    const wchar_t* commonFiles = _wgetenv(L"CommonProgramFiles");
    const std::wstring baseDir = (commonFiles && *commonFiles) ? std::wstring(commonFiles)
                                                               : std::wstring(L"C:\\Program Files\\Common Files");
    const std::wstring tabTipPath = baseDir + L"\\microsoft shared\\ink\\TabTip.exe";
    const DWORD attrs = GetFileAttributesW(tabTipPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        HINSTANCE hInst = ShellExecuteW(nullptr, L"open", tabTipPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(hInst) > 32) {
            return true;
        }
    }
    return false;
#else
    return false;
#endif
}

std::string InkPromptPad::extractEchoedQuestionFirstLine(const std::string& assistantReply) {
    if (assistantReply.empty()) {
        return {};
    }

    std::string_view sv(assistantReply);
    size_t nonEmptyScanned = 0;
    size_t pos = 0;

    while (pos < sv.size() && nonEmptyScanned < 2) {
        const size_t nl = sv.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos) ? sv.substr(pos) : sv.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? sv.size() : (nl + 1);

        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
            line.remove_suffix(1);
        }
        std::string_view cur = line;
        while (!cur.empty() && (cur.front() == ' ' || cur.front() == '\t')) {
            cur.remove_prefix(1);
        }
        if (cur.empty()) {
            continue;
        }
        ++nonEmptyScanned;

        // Strip optional leading quote/emphasis/icon markers: '>', '*', whitespace, '📝', '✍', U+FE0F
        bool hasExplicitEchoMarker = false;
        bool strippedAny = true;
        while (strippedAny && !cur.empty()) {
            strippedAny = false;
            if (cur.front() == '>') {
                hasExplicitEchoMarker = true;
                cur.remove_prefix(1);
                strippedAny = true;
            } else if (cur.front() == '*' || cur.front() == ' ' || cur.front() == '\t') {
                cur.remove_prefix(1);
                strippedAny = true;
            } else if (cur.size() >= 4 && cur.substr(0, 4) == "\xF0\x9F\x93\x9D") {  // 📝
                hasExplicitEchoMarker = true;
                cur.remove_prefix(4);
                strippedAny = true;
            } else if (cur.size() >= 3 && cur.substr(0, 3) == "\xE2\x9C\x8D") {  // ✍
                hasExplicitEchoMarker = true;
                cur.remove_prefix(3);
                strippedAny = true;
            } else if (cur.size() >= 3 && cur.substr(0, 3) == "\xEF\xB8\x8F") {  // VS16
                cur.remove_prefix(3);
                strippedAny = true;
            }
        }

        // Only line #1 may match bare "识别问题：..."; line #2 requires an explicit '>' or '📝'/'✍' echo marker
        // so normal body paragraphs starting with "识别问题：..." on line 2 are never misclassified.
        if (nonEmptyScanned > 1 && !hasExplicitEchoMarker) {
            continue;
        }

        constexpr std::string_view kKeyRecognized = "识别问题";
        constexpr std::string_view kKeyHandwritten = "手写问题";
        if (cur.size() >= kKeyRecognized.size() && cur.substr(0, kKeyRecognized.size()) == kKeyRecognized) {
            cur.remove_prefix(kKeyRecognized.size());
        } else if (cur.size() >= kKeyHandwritten.size() && cur.substr(0, kKeyHandwritten.size()) == kKeyHandwritten) {
            cur.remove_prefix(kKeyHandwritten.size());
        } else {
            continue;
        }

        while (!cur.empty() && (cur.front() == '*' || cur.front() == ' ' || cur.front() == '\t')) {
            cur.remove_prefix(1);
        }

        // Must be immediately followed by ':' or '：' (U+FF1A)
        if (!cur.empty() && cur.front() == ':') {
            cur.remove_prefix(1);
        } else if (cur.size() >= 3 && cur.substr(0, 3) == "\xEF\xBC\x9A") {
            cur.remove_prefix(3);
        } else {
            continue;
        }

        // Strip trailing bold closing markers when colon was inside bold: "**识别问题：** ..."
        if (cur.size() >= 2 && cur.substr(0, 2) == "**") {
            cur.remove_prefix(2);
        }

        while (!cur.empty() && (cur.front() == ' ' || cur.front() == '\t')) {
            cur.remove_prefix(1);
        }
        while (!cur.empty() && (cur.back() == ' ' || cur.back() == '\t' || cur.back() == '\r')) {
            cur.remove_suffix(1);
        }
        if (!cur.empty()) {
            return utf8TruncateMaxBytes(cur, kMaxEchoedQuestionBytes);
        }
    }

    return {};
}

}  // namespace AcademicTranslate
