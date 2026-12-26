#include "ToolButton.h"

#include <algorithm>  // for clamp, remove
#include <cmath>
#include <cstring>
#include <utility>    // for move

#include <cairo.h>
#include <glib.h>
#include <gtk/gtk.h>

#include "gui/toolbarMenubar/AbstractToolItem.h"  // for AbstractToolItem
#include "control/ToolEnums.h"
#include "util/GVariantTemplate.h"
#include "util/GtkUtil.h"
#include "util/gtk4_helper.h"
#include "util/raii/GObjectSPtr.h"  // for WidgetSPtr

namespace {
constexpr gint64 THICKNESS_MORPH_US = 150000;
constexpr gint64 STATIONERY_LIFT_US = 160000;

std::function<std::vector<double>()> g_activeDashProvider;
std::function<ToolButton::ThicknessPreviewState()> g_thicknessPreviewProvider;
std::function<ToolButton::StationeryColorState()> g_stationeryColorProvider;
int g_lastSelectedShapeType = 0;

bool isSpecificShapeType(int dt) {
    return dt != DRAWING_TYPE_DONT_CHANGE && dt != DRAWING_TYPE_DEFAULT;
}

const char* drawingActionNameForType(int dt) {
    switch (static_cast<DrawingType>(dt)) {
        case DRAWING_TYPE_LINE:
            return "win.tool-draw-line";
        case DRAWING_TYPE_RECTANGLE:
            return "win.tool-draw-rectangle";
        case DRAWING_TYPE_ELLIPSE:
            return "win.tool-draw-ellipse";
        case DRAWING_TYPE_ARROW:
            return "win.tool-draw-arrow";
        case DRAWING_TYPE_DOUBLE_ARROW:
            return "win.tool-draw-double-arrow";
        case DRAWING_TYPE_COORDINATE_SYSTEM:
            return "win.tool-draw-coordinate-system";
        case DRAWING_TYPE_SPLINE:
            return "win.tool-draw-spline";
        case DRAWING_TYPE_SHAPE_RECOGNIZER:
            return "win.tool-draw-shape-recognizer";
        default:
            return "win.tool-draw-line";
    }
}

const char* bareDrawingActionNameForType(int dt) {
    const char* full = drawingActionNameForType(dt);
    return (full && std::strncmp(full, "win.", 4) == 0) ? (full + 4) : full;
}

enum class CustomToolIconKind {
    None,
    FountainPen,
    Highlighter,
    Eraser,
    Lasso,
    Shape,
    Text,
    Hand,
};

CustomToolIconKind classifyCustomToolIcon(const std::string& id) {
    if (id == "PEN") return CustomToolIconKind::FountainPen;
    if (id == "HIGHLIGHTER") return CustomToolIconKind::Highlighter;
    if (id == "ERASER") return CustomToolIconKind::Eraser;
    if (id == "SELECT_REGION") return CustomToolIconKind::Lasso;
    if (id == "RULER" || id == "SHAPE_RECOGNIZER") return CustomToolIconKind::Shape;
    if (id == "TEXT") return CustomToolIconKind::Text;
    if (id == "HAND") return CustomToolIconKind::Hand;
    return CustomToolIconKind::None;
}

bool isStationeryKind(CustomToolIconKind k) {
    return k == CustomToolIconKind::FountainPen || k == CustomToolIconKind::Highlighter ||
           k == CustomToolIconKind::Eraser;
}

struct StationeryIconData {
    GtkWidget* area = nullptr;
    GtkToggleButton* btn = nullptr;
    CustomToolIconKind kind = CustomToolIconKind::None;
    bool hasPopover = false;
    bool isShapePicker = false;
    double lift = 0.0;      // 0 = recessed (+4px), 1 = lifted (-4px)
    double fromLift = 0.0;
    double targetLift = 0.0;
    gint64 animStartUs = 0;
    guint tickId = 0;
};

static std::vector<StationeryIconData*> g_stationeryIcons;

void drawRoundedBoxPath(cairo_t* cr, double x, double y, double w, double h, double r) {
    r = std::min({r, w * 0.5, h * 0.5});
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

void drawFountainPenCairo(cairo_t* cr, Color inkCol) {
    // Exact geometry & gradients from Studio-Tools-SVG/fountain-pen.svg (40x46 viewBox)
    cairo_pattern_t* nibGrad = cairo_pattern_create_linear(12, 4, 28, 28);
    cairo_pattern_add_color_stop_rgb(nibGrad, 0.0, 0x70 / 255.0, 0x82 / 255.0, 0x96 / 255.0);
    cairo_pattern_add_color_stop_rgb(nibGrad, 0.4, 0xFD / 255.0, 0xFE / 255.0, 0xFE / 255.0);
    cairo_pattern_add_color_stop_rgb(nibGrad, 0.6, 0xC7 / 255.0, 0xD5 / 255.0, 0xDE / 255.0);
    cairo_pattern_add_color_stop_rgb(nibGrad, 1.0, 0x85 / 255.0, 0x92 / 255.0, 0xA3 / 255.0);

    cairo_move_to(cr, 20, 4);
    cairo_line_to(cr, 28, 19);
    cairo_line_to(cr, 24, 28);
    cairo_line_to(cr, 16, 28);
    cairo_line_to(cr, 12, 19);
    cairo_close_path(cr);
    cairo_set_source(cr, nibGrad);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 0x42 / 255.0, 0x57 / 255.0, 0x79 / 255.0);
    cairo_set_line_width(cr, 0.9);
    cairo_stroke(cr);
    cairo_pattern_destroy(nibGrad);

    cairo_move_to(cr, 20, 4);
    cairo_line_to(cr, 20, 17);
    cairo_set_source_rgb(cr, 0x19 / 255.0, 0x2E / 255.0, 0x50 / 255.0);
    cairo_set_line_width(cr, 1.2);
    cairo_stroke(cr);

    cairo_arc(cr, 20, 17, 1.8, 0.0, 2.0 * M_PI);
    cairo_set_source_rgb(cr, 0x25 / 255.0, 0x3B / 255.0, 0x56 / 255.0);
    cairo_fill(cr);

    cairo_pattern_t* barrelGrad = cairo_pattern_create_linear(12, 25, 28, 25);
    cairo_pattern_add_color_stop_rgb(barrelGrad, 0.0, 0x20 / 255.0, 0x2F / 255.0, 0x4A / 255.0);
    cairo_pattern_add_color_stop_rgb(barrelGrad, 0.34, 0x47 / 255.0, 0x62 / 255.0, 0x85 / 255.0);
    cairo_pattern_add_color_stop_rgb(barrelGrad, 0.6, 0x22 / 255.0, 0x38 / 255.0, 0x51 / 255.0);
    cairo_pattern_add_color_stop_rgb(barrelGrad, 1.0, 0x14 / 255.0, 0x21 / 255.0, 0x39 / 255.0);

    cairo_move_to(cr, 12, 44);
    cairo_line_to(cr, 14, 25);
    cairo_line_to(cr, 26, 25);
    cairo_line_to(cr, 28, 44);
    cairo_close_path(cr);
    cairo_set_source(cr, barrelGrad);
    cairo_fill(cr);
    cairo_pattern_destroy(barrelGrad);

    // Dynamic ink collar band
    drawRoundedBoxPath(cr, 13, 24, 14, 3, 1);
    cairo_set_source_rgb(cr, inkCol.red / 255.0, inkCol.green / 255.0, inkCol.blue / 255.0);
    cairo_fill(cr);

    // Gold trim ring
    cairo_move_to(cr, 14, 29);
    cairo_line_to(cr, 26, 29);
    cairo_set_source_rgb(cr, 0xD0 / 255.0, 0xAE / 255.0, 0x69 / 255.0);
    cairo_set_line_width(cr, 1.4);
    cairo_stroke(cr);
}

void drawHighlighterCairo(cairo_t* cr, Color hlCol) {
    // Exact geometry from Studio-Tools-SVG/highlighter.svg (40x46 viewBox)
    const double r = hlCol.red / 255.0;
    const double g = hlCol.green / 255.0;
    const double b = hlCol.blue / 255.0;

    // Chisel tip
    cairo_move_to(cr, 13, 17);
    cairo_line_to(cr, 13, 10);
    cairo_line_to(cr, 26, 5);
    cairo_line_to(cr, 26, 17);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, r, g, b);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0x76 / 255.0, 0x58 / 255.0, 0x19 / 255.0, 0.38);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    // Chisel ridge (darkened 22%)
    cairo_move_to(cr, 14, 11);
    cairo_line_to(cr, 25, 7);
    cairo_set_source_rgb(cr, r * 0.78, g * 0.70, b * 0.55);
    cairo_set_line_width(cr, 2.0);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_stroke(cr);

    // Dark grip collar
    cairo_move_to(cr, 12, 15);
    cairo_line_to(cr, 28, 15);
    cairo_line_to(cr, 30, 27);
    cairo_line_to(cr, 10, 27);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 0x3E / 255.0, 0x4D / 255.0, 0x61 / 255.0);
    cairo_fill(cr);

    // Marker body
    drawRoundedBoxPath(cr, 9, 24, 22, 24, 3);
    cairo_set_source_rgb(cr, r, g, b);
    cairo_fill(cr);

    // Seam + sheen + side shadow
    cairo_move_to(cr, 12, 27);
    cairo_line_to(cr, 28, 27);
    cairo_set_source_rgba(cr, 0x90 / 255.0, 0x61 / 255.0, 0x19 / 255.0, 0.52);
    cairo_set_line_width(cr, 0.8);
    cairo_stroke(cr);

    cairo_move_to(cr, 13, 29);
    cairo_line_to(cr, 13, 45);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.45);
    cairo_set_line_width(cr, 2.4);
    cairo_stroke(cr);

    cairo_move_to(cr, 28, 27);
    cairo_line_to(cr, 28, 45);
    cairo_set_source_rgba(cr, 0x28 / 255.0, 0x17 / 255.0, 0x04 / 255.0, 0.08);
    cairo_set_line_width(cr, 4.0);
    cairo_stroke(cr);
}

void drawEraserCairo(cairo_t* cr) {
    // Exact geometry from Studio-Tools-SVG/eraser.svg (40x46 viewBox, rotated 32 deg around (20,24))
    cairo_save(cr);
    cairo_translate(cr, 20, 24);
    cairo_rotate(cr, 32.0 * M_PI / 180.0);
    cairo_translate(cr, -20, -24);

    drawRoundedBoxPath(cr, 10, 9, 20, 31, 4);
    cairo_set_source_rgb(cr, 0xE4 / 255.0, 0xA1 / 255.0, 0x98 / 255.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0xA2 / 255.0, 0x5F / 255.0, 0x5B / 255.0, 0.32);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    drawRoundedBoxPath(cr, 10, 9, 17, 30, 4);
    cairo_set_source_rgb(cr, 0xF3 / 255.0, 0xB5 / 255.0, 0xAB / 255.0);
    cairo_fill(cr);

    cairo_rectangle(cr, 10, 23, 20, 13);
    cairo_set_source_rgb(cr, 0x66 / 255.0, 0x82 / 255.0, 0x9D / 255.0);
    cairo_fill(cr);

    cairo_rectangle(cr, 10, 23, 17, 13);
    cairo_set_source_rgb(cr, 0x91 / 255.0, 0xAB / 255.0, 0xC3 / 255.0);
    cairo_fill(cr);

    cairo_move_to(cr, 12, 26);
    cairo_line_to(cr, 24, 26);
    cairo_set_source_rgba(cr, 0xEF / 255.0, 0xF6 / 255.0, 0xFD / 255.0, 0.80);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    cairo_restore(cr);
}

void drawCommandLineIconCairo(cairo_t* cr, CustomToolIconKind kind, bool active, bool dark, int activeDrawingType) {
    if (active) {
        if (dark) {
            cairo_set_source_rgb(cr, 0x99 / 255.0, 0xBC / 255.0, 0xFF / 255.0);
        } else {
            cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
        }
    } else if (dark) {
        cairo_set_source_rgb(cr, 0xCC / 255.0, 0xD5 / 255.0, 0xE3 / 255.0);
    } else {
        cairo_set_source_rgb(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0);
    }
    cairo_set_line_width(cr, kind == CustomToolIconKind::Shape ? (active ? 2.15 : 2.0) : 1.78);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    switch (kind) {
        case CustomToolIconKind::Lasso: {
            const double dashes[2] = {2.7, 3.0};
            cairo_set_dash(cr, dashes, 2, 0.0);
            cairo_move_to(cr, 7, 17);
            cairo_curve_to(cr, -2, 14, 2, 4, 12, 4);
            cairo_curve_to(cr, 23, 4, 26, 15, 14, 17);
            cairo_curve_to(cr, 10.6, 17.6, 8.6, 17.3, 8, 16);
            cairo_curve_to(cr, 7, 14, 11, 13, 11, 16);
            cairo_curve_to(cr, 11, 18.0, 9.7, 19.6, 7, 21);
            cairo_stroke(cr);
            cairo_set_dash(cr, nullptr, 0, 0.0);
            break;
        }
        case CustomToolIconKind::Shape: {
            switch (static_cast<DrawingType>(activeDrawingType)) {
                case DRAWING_TYPE_LINE:
                    cairo_move_to(cr, 3.2, 20.8);
                    cairo_line_to(cr, 20.8, 3.2);
                    cairo_stroke(cr);
                    cairo_arc(cr, 3.2, 20.8, 2.2, 0.0, 2.0 * M_PI);
                    cairo_fill(cr);
                    cairo_arc(cr, 20.8, 3.2, 2.2, 0.0, 2.0 * M_PI);
                    cairo_fill(cr);
                    break;
                case DRAWING_TYPE_RECTANGLE:
                    drawRoundedBoxPath(cr, 2.5, 4.5, 19.0, 15.0, 2.2);
                    cairo_stroke(cr);
                    break;
                case DRAWING_TYPE_ELLIPSE:
                    cairo_arc(cr, 12.0, 12.0, 9.4, 0.0, 2.0 * M_PI);
                    cairo_stroke(cr);
                    break;
                case DRAWING_TYPE_ARROW:
                    cairo_move_to(cr, 3.5, 20.5);
                    cairo_line_to(cr, 20.2, 3.8);
                    cairo_move_to(cr, 12.2, 3.8);
                    cairo_line_to(cr, 20.2, 3.8);
                    cairo_line_to(cr, 20.2, 11.8);
                    cairo_stroke(cr);
                    break;
                case DRAWING_TYPE_DOUBLE_ARROW:
                    cairo_move_to(cr, 3.5, 20.5);
                    cairo_line_to(cr, 20.5, 3.5);
                    cairo_move_to(cr, 13.0, 3.5);
                    cairo_line_to(cr, 20.5, 3.5);
                    cairo_line_to(cr, 20.5, 11.0);
                    cairo_move_to(cr, 11.0, 20.5);
                    cairo_line_to(cr, 3.5, 20.5);
                    cairo_line_to(cr, 3.5, 13.0);
                    cairo_stroke(cr);
                    break;
                case DRAWING_TYPE_COORDINATE_SYSTEM:
                    cairo_move_to(cr, 4.2, 20.8);
                    cairo_line_to(cr, 4.2, 2.8);
                    cairo_move_to(cr, 1.8, 5.8);
                    cairo_line_to(cr, 4.2, 2.8);
                    cairo_line_to(cr, 6.6, 5.8);
                    cairo_move_to(cr, 3.0, 19.6);
                    cairo_line_to(cr, 21.2, 19.6);
                    cairo_move_to(cr, 18.2, 17.2);
                    cairo_line_to(cr, 21.2, 19.6);
                    cairo_line_to(cr, 18.2, 22.0);
                    cairo_stroke(cr);
                    break;
                case DRAWING_TYPE_SPLINE:
                    cairo_move_to(cr, 2.5, 18.8);
                    cairo_curve_to(cr, 7.5, 1.5, 16.5, 22.5, 21.5, 5.2);
                    cairo_stroke(cr);
                    break;
                case DRAWING_TYPE_SHAPE_RECOGNIZER:
                    drawRoundedBoxPath(cr, 2.6, 7.4, 12.6, 12.6, 2.4);
                    cairo_stroke(cr);
                    // Prominent 4-point sparkle in top-right indicating smart auto-recognition
                    cairo_move_to(cr, 18.0, 1.0);
                    cairo_line_to(cr, 19.3, 4.5);
                    cairo_line_to(cr, 22.8, 5.8);
                    cairo_line_to(cr, 19.3, 7.1);
                    cairo_line_to(cr, 18.0, 10.6);
                    cairo_line_to(cr, 16.7, 7.1);
                    cairo_line_to(cr, 13.2, 5.8);
                    cairo_line_to(cr, 16.7, 4.5);
                    cairo_close_path(cr);
                    cairo_fill(cr);
                    break;
                default:
                    // Balanced full-bleed combined Shapes glyph (rounded square + overlapping circle)
                    drawRoundedBoxPath(cr, 2.4, 3.2, 13.0, 12.4, 2.0);
                    cairo_new_sub_path(cr);
                    cairo_arc(cr, 15.8, 15.2, 6.6, 0.0, 2.0 * M_PI);
                    cairo_stroke(cr);
                    break;
            }
            break;
        }
        case CustomToolIconKind::Text: {
            cairo_move_to(cr, 5, 8);
            cairo_line_to(cr, 5, 4);
            cairo_line_to(cr, 19, 4);
            cairo_line_to(cr, 19, 8);
            cairo_move_to(cr, 12, 4);
            cairo_line_to(cr, 12, 20);
            cairo_move_to(cr, 8, 20);
            cairo_line_to(cr, 16, 20);
            cairo_stroke(cr);
            break;
        }
        case CustomToolIconKind::Hand: {
            cairo_move_to(cr, 7, 12);
            cairo_line_to(cr, 7, 6);
            cairo_arc(cr, 8.6, 6, 1.6, M_PI, 0.0);
            cairo_line_to(cr, 10.2, 10);
            cairo_line_to(cr, 10.2, 3.8);
            cairo_arc(cr, 11.8, 3.8, 1.6, M_PI, 0.0);
            cairo_line_to(cr, 13.4, 10);
            cairo_line_to(cr, 13.4, 5);
            cairo_arc(cr, 15.0, 5, 1.6, M_PI, 0.0);
            cairo_line_to(cr, 16.6, 11);
            cairo_line_to(cr, 16.6, 8);
            cairo_arc(cr, 18.2, 8, 1.6, M_PI, 0.0);
            cairo_line_to(cr, 19.8, 14);
            cairo_curve_to(cr, 20.0, 19.5, 17.6, 22.0, 13.0, 22.0);
            cairo_curve_to(cr, 10.0, 22.0, 8.0, 20.8, 7.0, 19.0);
            cairo_line_to(cr, 2.5, 12.5);
            cairo_curve_to(cr, 2.1, 10.2, 3.3, 9.8, 5.0, 11.0);
            cairo_line_to(cr, 7.0, 13.0);
            cairo_close_path(cr);
            cairo_stroke(cr);
            break;
        }
        default:
            break;
    }
}

gboolean onStationeryTick(GtkWidget* widget, GdkFrameClock*, gpointer ptr) {
    auto* d = static_cast<StationeryIconData*>(ptr);
    const double rawT =
            std::clamp(static_cast<double>(g_get_monotonic_time() - d->animStartUs) / STATIONERY_LIFT_US, 0.0, 1.0);
    const double inv = 1.0 - rawT;
    const double ease = 1.0 - inv * inv * inv;
    d->lift = d->fromLift + (d->targetLift - d->fromLift) * ease;
    gtk_widget_queue_draw(widget);
    if (rawT >= 1.0) {
        d->lift = d->targetLift;
        d->tickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean onStationeryDraw(GtkWidget* w, cairo_t* cr, gpointer ptr) {
    auto* d = static_cast<StationeryIconData*>(ptr);
    const double ww = gtk_widget_get_allocated_width(w);
    const double hh = gtk_widget_get_allocated_height(w);
    if (ww <= 2.0 || hh <= 2.0) {
        return FALSE;
    }
    GtkWidget* toplevel = gtk_widget_get_toplevel(w);
    bool dark = toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");
    Color penCol{0xFF295FCFU};
    Color hlCol{0xFFF3CE45U};
    int activeDrawingType = 0;
    int displayDrawingType = g_lastSelectedShapeType;
    if (g_stationeryColorProvider) {
        const auto st = g_stationeryColorProvider();
        penCol = st.penColor;
        hlCol = st.highlighterColor;
        dark = st.darkMode;
        activeDrawingType = st.activeDrawingType;
        if (isSpecificShapeType(activeDrawingType)) {
            g_lastSelectedShapeType = activeDrawingType;
        }
        displayDrawingType = isSpecificShapeType(activeDrawingType)
                                     ? activeDrawingType
                                     : (isSpecificShapeType(st.displayDrawingType) ? st.displayDrawingType
                                                                                  : g_lastSelectedShapeType);
    }
    const bool active =
            d->isShapePicker ? isSpecificShapeType(activeDrawingType) : (d->btn && gtk_toggle_button_get_active(d->btn));

    cairo_save(cr);
    if (isStationeryKind(d->kind)) {
        // Clip at bottom edge so recessed pens sit cleanly behind the toolbar rim
        cairo_rectangle(cr, 0, 0, ww, hh);
        cairo_clip(cr);

        const double scale = std::min(ww / 36.0, hh / 40.0) * 0.80;
        const double ox = (ww - 40.0 * scale) * 0.5;
        // Selected lifts up gently; inactive sits slightly recessed keeping tip identifiable
        const double liftPx = 3.0 + (-2.5 - 3.0) * std::clamp(d->lift, 0.0, 1.0);
        const double oy = (hh - 46.0 * scale) * 0.5 + 2.5 + liftPx;
        cairo_translate(cr, ox, oy);
        cairo_scale(cr, scale, scale);
        switch (d->kind) {
            case CustomToolIconKind::FountainPen:
                drawFountainPenCairo(cr, penCol);
                break;
            case CustomToolIconKind::Highlighter:
                drawHighlighterCairo(cr, hlCol);
                break;
            case CustomToolIconKind::Eraser:
                drawEraserCairo(cr);
                break;
            default:
                break;
        }
    } else {
        const double iconSz = (d->kind == CustomToolIconKind::Shape)
                                      ? (std::min(ww, hh) * 0.88)
                                      : std::min(std::min(ww, hh) * 0.86, 27.0);
        const double sc = iconSz / 24.0;
        cairo_translate(cr, (ww - 24.0 * sc) * 0.5, (hh - 24.0 * sc) * 0.5);
        cairo_scale(cr, sc, sc);
        drawCommandLineIconCairo(cr, d->kind, active, dark, d->isShapePicker ? displayDrawingType : activeDrawingType);
    }
    cairo_restore(cr);

    // Subtle integrated corner triangle indicator when popover is attached to the tool button itself.
    // The multi-shape picker displays it permanently so discoverability is immediate.
    const bool hovered = d->btn && (gtk_widget_get_state_flags(GTK_WIDGET(d->btn)) & GTK_STATE_FLAG_PRELIGHT) != 0;
    if (d->hasPopover && (d->isShapePicker || active || hovered)) {
        cairo_save(cr);
        if (dark) {
            cairo_set_source_rgba(cr, active ? 0x99 / 255.0 : 0xCC / 255.0,
                                 active ? 0xBC / 255.0 : 0xD5 / 255.0,
                                 active ? 1.0 : 0xE3 / 255.0, active ? 0.90 : 0.68);
        } else {
            cairo_set_source_rgba(cr, active ? 0x29 / 255.0 : 0x3F / 255.0,
                                 active ? 0x5F / 255.0 : 0x51 / 255.0,
                                 active ? 0xCF / 255.0 : 0x6A / 255.0, active ? 0.88 : 0.62);
        }
        const double triSz = d->isShapePicker ? 6.6 : 4.5;
        cairo_move_to(cr, ww - 1.0, hh - 1.0 - triSz);
        cairo_line_to(cr, ww - 1.0, hh - 1.0);
        cairo_line_to(cr, ww - 1.0 - triSz, hh - 1.0);
        cairo_close_path(cr);
        cairo_fill(cr);
        cairo_restore(cr);
    }
    return FALSE;
}

GtkWidget* createStationeryWidget(GtkToggleButton* btn, CustomToolIconKind kind, bool hasPopover, bool isShapePicker) {
    GtkWidget* area = gtk_drawing_area_new();
    const bool isStat = isStationeryKind(kind);
    const bool isShape = isShapePicker || (kind == CustomToolIconKind::Shape);
    gtk_widget_set_size_request(area, isStat ? 36 : (isShape ? 36 : 31), isStat ? 40 : (isShape ? 36 : 31));

    auto* d = new StationeryIconData{};
    d->area = area;
    d->btn = btn;
    d->kind = kind;
    d->hasPopover = hasPopover;
    d->isShapePicker = isShapePicker;
    const bool initActive = btn && gtk_toggle_button_get_active(btn);
    d->lift = initActive ? 1.0 : 0.0;
    d->fromLift = d->lift;
    d->targetLift = d->lift;
    g_stationeryIcons.push_back(d);
    g_object_set_data(G_OBJECT(area), "stationery-icon-data", d);

    g_signal_connect_data(
            area, "draw", G_CALLBACK(onStationeryDraw), d,
            [](gpointer p, GClosure*) {
                auto* sd = static_cast<StationeryIconData*>(p);
                if (sd->tickId != 0 && sd->area && GTK_IS_WIDGET(sd->area) && !gtk_widget_in_destruction(sd->area)) {
                    gtk_widget_remove_tick_callback(sd->area, sd->tickId);
                    sd->tickId = 0;
                }
                g_stationeryIcons.erase(std::remove(g_stationeryIcons.begin(), g_stationeryIcons.end(), sd),
                                        g_stationeryIcons.end());
                delete sd;
            },
            GConnectFlags(0));

    if (btn) {
        g_signal_connect_object(
                btn, "toggled",
                G_CALLBACK(+[](GtkToggleButton* b, gpointer areaPtr) {
                    auto* sd = static_cast<StationeryIconData*>(
                            g_object_get_data(G_OBJECT(areaPtr), "stationery-icon-data"));
                    if (!sd || !sd->area) {
                        return;
                    }
                    const double tgt = gtk_toggle_button_get_active(b) ? 1.0 : 0.0;
                    const bool reduce = g_stationeryColorProvider ? g_stationeryColorProvider().reduceMotion : false;
                    if (!isStationeryKind(sd->kind) || reduce) {
                        sd->lift = tgt;
                        sd->fromLift = tgt;
                        sd->targetLift = tgt;
                        gtk_widget_queue_draw(sd->area);
                        return;
                    }
                    if (std::abs(sd->targetLift - tgt) > 0.01) {
                        sd->fromLift = sd->lift;
                        sd->targetLift = tgt;
                        sd->animStartUs = g_get_monotonic_time();
                        if (sd->tickId == 0) {
                            sd->tickId = gtk_widget_add_tick_callback(sd->area, onStationeryTick, sd, nullptr);
                        }
                    }
                }),
                area, GConnectFlags(0));
    }
    gtk_widget_show(area);
    return area;
}

double lerpD(double a, double b, double t) { return a + (b - a) * t; }

Color lerpColor(Color a, Color b, double t) {
    auto ch = [t](uint8_t x, uint8_t y) -> uint8_t {
        return static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(x + (y - x) * t)), 0, 255));
    };
    return Color(ch(a.red, b.red), ch(a.green, b.green), ch(a.blue, b.blue), 0xFFU);
}

double penStrokeHeightForId(const std::string& id) {
    if (id == "VERY_FINE") {
        return 1.8;
    }
    if (id == "FINE") {
        return 2.8;
    }
    if (id == "MEDIUM") {
        return 4.8;
    }
    if (id == "THICK") {
        return 7.4;
    }
    if (id == "VERY_THICK") {
        return 9.8;
    }
    return 4.0;
}

double hlBandHeightForId(const std::string& id) {
    if (id == "VERY_FINE") {
        return 5.4;
    }
    if (id == "FINE") {
        return 7.4;
    }
    if (id == "MEDIUM") {
        return 11.0;
    }
    if (id == "THICK") {
        return 14.8;
    }
    if (id == "VERY_THICK") {
        return 17.6;
    }
    return 10.0;
}

struct ThicknessGlyphData {
    GtkWidget* area = nullptr;
    GtkToggleButton* btn = nullptr;
    double penHeight = 4.0;
    double hlHeight = 10.0;

    Color displayColor{0xFF222F40U};
    Color fromColor{0xFF222F40U};
    Color targetColor{0xFF222F40U};

    double hlMorph = 0.0;  // 0 = pen round ink segment, 1 = slanted flat highlighter band
    double fromHlMorph = 0.0;
    double targetHlMorph = 0.0;

    double hlAlpha = 0.40;
    bool flatHlCap = true;
    std::vector<double> dashes;

    gint64 animStartUs = 0;
    guint tickId = 0;
};

static std::vector<ThicknessGlyphData*> g_thicknessGlyphs;

gboolean onThicknessTick(GtkWidget* widget, GdkFrameClock*, gpointer ptr) {
    auto* d = static_cast<ThicknessGlyphData*>(ptr);
    const double rawT =
            std::clamp(static_cast<double>(g_get_monotonic_time() - d->animStartUs) / THICKNESS_MORPH_US, 0.0, 1.0);
    const double inv = 1.0 - rawT;
    const double ease = 1.0 - inv * inv * inv;
    d->displayColor = lerpColor(d->fromColor, d->targetColor, ease);
    d->hlMorph = lerpD(d->fromHlMorph, d->targetHlMorph, ease);
    gtk_widget_queue_draw(widget);
    if (rawT >= 1.0) {
        d->displayColor = d->targetColor;
        d->hlMorph = d->targetHlMorph;
        d->tickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean onThicknessDraw(GtkWidget* w, cairo_t* cr, gpointer ptr) {
    auto* d = static_cast<ThicknessGlyphData*>(ptr);
    const int width = gtk_widget_get_allocated_width(w);
    const int height = gtk_widget_get_allocated_height(w);
    const double cx = width * 0.5;
    const double cy = height * 0.5;

    const bool active = d->btn && gtk_toggle_button_get_active(d->btn);
    GtkWidget* toplevel = gtk_widget_get_toplevel(w);
    const bool dark = toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");

    const Color col = d->displayColor;
    const double r = col.red / 255.0;
    const double g = col.green / 255.0;
    const double b = col.blue / 255.0;
    const double lum = col.getRelativeLuminance();

    const double m = std::clamp(d->hlMorph, 0.0, 1.0);

    // Draw pen solid/dashed round-capped ink segment on shared toolbar sample-paper strip
    if (m < 0.99) {
        const double penVis = 1.0 - m;
        const double segHalfW = std::min(11.8, std::max(7.5, width * 0.34));
        const double baseAlpha = active ? 1.0 : 0.86;
        const double effAlpha = baseAlpha * penVis;

        cairo_save(cr);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        if (!d->dashes.empty()) {
            std::vector<double> scaled;
            scaled.reserve(d->dashes.size());
            for (size_t i = 0; i < d->dashes.size(); ++i) {
                const double raw = d->dashes[i];
                if (i % 2 == 0) {
                    scaled.push_back(raw <= 1.2 ? 0.8 : std::clamp(raw * 1.4, 3.0, 7.0));
                } else {
                    scaled.push_back(std::clamp(raw * 1.7 + d->penHeight * 0.55, 4.5, 8.0));
                }
            }
            cairo_set_dash(cr, scaled.data(), static_cast<int>(scaled.size()), 0.0);
        }

        cairo_set_source_rgba(cr, r, g, b, effAlpha);
        cairo_set_line_width(cr, d->penHeight);
        cairo_move_to(cr, cx - segHalfW, cy - 1.5);
        cairo_line_to(cr, cx + segHalfW, cy - 1.5);
        cairo_stroke(cr);
        cairo_restore(cr);
    }

    // Draw highlighter band: upright flat rectangle vs round-capped capsule
    if (m > 0.01) {
        const double hlVis = m;
        const double fillAlpha = (active ? std::clamp(d->hlAlpha + 0.30, 0.50, 0.88) :
                                           std::clamp(d->hlAlpha + 0.08, 0.32, 0.66)) *
                                 hlVis;
        const double edgeAlpha = (active ? 0.85 : 0.46) * hlVis;
        const double edgeFactor = (!dark && lum > 0.72) ? 0.72 : 0.86;

        cairo_save(cr);
        if (!d->flatHlCap) {
            const double totalW = 20.0;
            const double rad = d->hlHeight * 0.5;
            const double halfSpan = std::max(1.0, totalW * 0.5 - rad);
            auto traceCapsule = [&](double hs, double rr, double yMid) {
                cairo_new_sub_path(cr);
                cairo_arc(cr, cx + hs, yMid, rr, -M_PI * 0.5, M_PI * 0.5);
                cairo_arc(cr, cx - hs, yMid, rr, M_PI * 0.5, M_PI * 1.5);
                cairo_close_path(cr);
            };
            traceCapsule(halfSpan, rad, cy);
            cairo_set_source_rgba(cr, r, g, b, fillAlpha);
            cairo_fill_preserve(cr);

            cairo_set_source_rgba(cr, r * edgeFactor, g * edgeFactor, b * (lum > 0.72 ? 0.48 : 0.86), edgeAlpha);
            cairo_set_line_width(cr, active ? 1.15 : 0.9);
            cairo_stroke(cr);

            const double sheenR = std::max(0.7, d->hlHeight * 0.11);
            if (halfSpan > 1.5) {
                traceCapsule(halfSpan - 1.2, sheenR, cy - d->hlHeight * 0.16);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, (active ? 0.28 : 0.16) * hlVis);
                cairo_fill(cr);
            }
        } else {
            const double bandW = 20.0;
            const double rx = cx - bandW * 0.5;
            const double ry = cy - d->hlHeight * 0.5;
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
            cairo_rectangle(cr, rx, ry, bandW, d->hlHeight);
            cairo_set_source_rgba(cr, r, g, b, fillAlpha);
            cairo_fill_preserve(cr);

            cairo_set_source_rgba(cr, r * edgeFactor, g * edgeFactor, b * (lum > 0.72 ? 0.48 : 0.86), edgeAlpha);
            cairo_set_line_width(cr, active ? 1.15 : 0.9);
            cairo_stroke(cr);

            // Subtle horizontal flat highlight sheen
            const double sheenH = std::max(1.4, d->hlHeight * 0.22);
            cairo_rectangle(cr, rx + 2.2, ry + d->hlHeight * 0.18, bandW - 4.4, sheenH);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, (active ? 0.28 : 0.16) * hlVis);
            cairo_fill(cr);
        }
        cairo_restore(cr);
    }

    return FALSE;
}

GtkWidget* createThicknessSegmentWidget(GtkToggleButton* btn, const std::string& id) {
    GtkWidget* area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, 34, 30);

    auto* data = new ThicknessGlyphData{};
    data->area = area;
    data->btn = btn;
    data->penHeight = penStrokeHeightForId(id);
    data->hlHeight = hlBandHeightForId(id);

    if (g_thicknessPreviewProvider) {
        const auto st = g_thicknessPreviewProvider();
        data->displayColor = st.color;
        data->fromColor = st.color;
        data->targetColor = st.color;
        data->hlMorph = st.isHighlighter ? 1.0 : 0.0;
        data->fromHlMorph = data->hlMorph;
        data->targetHlMorph = data->hlMorph;
        data->hlAlpha = st.highlighterAlpha;
        data->dashes = st.dashes;
    }

    g_thicknessGlyphs.push_back(data);

    g_signal_connect_data(
            area, "draw", G_CALLBACK(onThicknessDraw), data,
            [](gpointer ptr, GClosure*) {
                auto* d = static_cast<ThicknessGlyphData*>(ptr);
                if (d->tickId != 0 && d->area && GTK_IS_WIDGET(d->area) && !gtk_widget_in_destruction(d->area)) {
                    gtk_widget_remove_tick_callback(d->area, d->tickId);
                    d->tickId = 0;
                }
                g_thicknessGlyphs.erase(std::remove(g_thicknessGlyphs.begin(), g_thicknessGlyphs.end(), d),
                                        g_thicknessGlyphs.end());
                delete d;
            },
            GConnectFlags(0));

    g_signal_connect_object(btn, "toggled", G_CALLBACK(+[](GtkToggleButton*, gpointer areaPtr) {
                                gtk_widget_queue_draw(GTK_WIDGET(areaPtr));
                            }),
                            area, GConnectFlags(0));
    gtk_widget_show(area);
    return area;
}
}  // namespace


ToolButton::ToolButton(std::string id, Category cat, Action action, std::string iconName, std::string description,
                       bool toggle):
        AbstractToolItem(std::move(id), cat),
        iconName(std::move(iconName)),
        description(std::move(description)),
        action(action),
        toggle(toggle) {}

ToolButton::ToolButton(std::string id, Category cat, Action action, GVariant* target, std::string iconName,
                       std::string description):
        AbstractToolItem(std::move(id), cat),
        iconName(std::move(iconName)),
        description(std::move(description)),
        action(action),
        target(target, xoj::util::refsink),
        toggle(true) {}

auto ToolButton::createItem(bool horizontal) -> xoj::util::WidgetSPtr {
    const auto customKind = classifyCustomToolIcon(getId());
    const bool isShapePicker = (getId() == "RULER") && (popoverFactory != nullptr);
    const bool integratePopoverOnToolBtn =
            (popoverFactory != nullptr) && toggle && (customKind != CustomToolIconKind::None);

    GtkWidget* btn = toggle ? gtk_toggle_button_new() : gtk_button_new();
    gtk_widget_set_can_focus(btn, false);  // todo(gtk4) not necessary anymore
    if (toggle && action == Action::TOOL_SIZE) {
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "modern-thickness-btn");
        gtk_button_set_child(GTK_BUTTON(btn), createThicknessSegmentWidget(GTK_TOGGLE_BUTTON(btn), getId()));
    } else if (toggle && customKind != CustomToolIconKind::None) {
        if (isStationeryKind(customKind)) {
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), "stationery-tool-btn");
        } else {
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), "linear-cmd-btn");
        }
        gtk_button_set_child(
                GTK_BUTTON(btn),
                createStationeryWidget(GTK_TOGGLE_BUTTON(btn), customKind, integratePopoverOnToolBtn, isShapePicker));
    } else {
        gtk_button_set_child(GTK_BUTTON(btn), getNewToolIcon());
    }

    std::string tip = isShapePicker ? "绘制几何图形（点击选择直线、矩形、圆形、箭头、坐标系等）" : getToolDisplayName();
    if (integratePopoverOnToolBtn && !isShapePicker) {
        tip += "（再次点击或右键展开设置）";
    }
    gtk_widget_set_tooltip_text(btn, tip.c_str());
    gtk_actionable_set_action_name(GTK_ACTIONABLE(btn), (std::string("win.") + Action_toString(action)).c_str());
    if (target) {
        gtk_actionable_set_action_target_value(GTK_ACTIONABLE(btn), target.get());
        xoj::util::gtk::setToggleButtonUnreleasable(GTK_TOGGLE_BUTTON(btn));
    }

    GtkWidget* integratedPopover = nullptr;
    if (integratePopoverOnToolBtn) {
        integratedPopover = popoverFactory->createPopover();
        if (integratedPopover) {
            gtk_popover_set_relative_to(GTK_POPOVER(integratedPopover), btn);
            gtk_popover_set_position(GTK_POPOVER(integratedPopover), GTK_POS_BOTTOM);
            g_object_ref_sink(integratedPopover);
            g_object_set_data(G_OBJECT(btn), "integrated-tool-popover", integratedPopover);
            g_signal_connect(btn, "destroy",
                             G_CALLBACK(+[](GtkWidget* b, gpointer) {
                                 if (auto* pop = static_cast<GtkWidget*>(
                                             g_object_steal_data(G_OBJECT(b), "integrated-tool-popover"))) {
                                     if (GTK_IS_POPOVER(pop)) {
                                         gtk_popover_set_relative_to(GTK_POPOVER(pop), nullptr);
                                     }
                                     if (GTK_IS_WIDGET(pop)) {
                                         gtk_widget_destroy(pop);
                                     }
                                     g_object_unref(pop);
                                 }
                             }),
                             nullptr);
        }
    }

    if (isShapePicker) {
        g_object_set_data(G_OBJECT(btn), "is-shape-picker-btn", GINT_TO_POINTER(1));
        g_signal_connect(btn, "button-press-event",
                         G_CALLBACK(+[](GtkWidget* w, GdkEventButton* ev, gpointer) -> gboolean {
                             if (!ev || (ev->button != 1 && ev->button != 3)) {
                                 return FALSE;
                             }
                             GtkWidget* pop = static_cast<GtkWidget*>(
                                     g_object_get_data(G_OBJECT(w), "integrated-tool-popover"));
                             auto togglePop = [&]() -> gboolean {
                                 if (pop && GTK_IS_POPOVER(pop)) {
                                     if (gtk_widget_get_visible(pop)) {
                                         gtk_popover_popdown(GTK_POPOVER(pop));
                                     } else {
                                         gtk_popover_popup(GTK_POPOVER(pop));
                                     }
                                     return TRUE;
                                 }
                                 return FALSE;
                             };
                             if (ev->button == 3) {
                                 return togglePop();
                             }
                             GtkAllocation alloc{};
                             gtk_widget_get_allocation(w, &alloc);
                             const bool hitCorner = (ev->x >= alloc.width - 14.0 && ev->y >= alloc.height - 14.0);
                             const int curActive =
                                     g_stationeryColorProvider ? g_stationeryColorProvider().activeDrawingType : 0;
                             if (hitCorner || isSpecificShapeType(curActive) ||
                                 !isSpecificShapeType(g_lastSelectedShapeType)) {
                                 return togglePop();
                             }
                             // Inactive with a remembered shape: single left-click immediately re-activates it
                             GtkWidget* toplevel = gtk_widget_get_toplevel(w);
                             if (GTK_IS_WINDOW(toplevel) && G_IS_ACTION_GROUP(toplevel)) {
                                 g_action_group_change_action_state(
                                         G_ACTION_GROUP(toplevel),
                                         bareDrawingActionNameForType(g_lastSelectedShapeType),
                                         g_variant_new_boolean(TRUE));
                                 return TRUE;
                             }
                             return togglePop();
                         }),
                         nullptr);
    } else if (toggle && (action == Action::SELECT_TOOL || integratePopoverOnToolBtn)) {
        auto onActiveToolPressed = +[](GtkWidget* w, GdkEventButton* ev, gpointer) -> gboolean {
            if (!ev) {
                return FALSE;
            }
            GtkWidget* pop = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(w), "integrated-tool-popover"));
            if (ev->button == 3 && pop && GTK_IS_POPOVER(pop)) {
                if (gtk_widget_get_visible(pop)) {
                    gtk_popover_popdown(GTK_POPOVER(pop));
                } else {
                    gtk_popover_popup(GTK_POPOVER(pop));
                }
                return TRUE;
            }
            if (ev->button != 1) {
                return FALSE;
            }
            if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w))) {
                return FALSE;
            }
            bool exitedShape = false;
            GtkWidget* toplevel = gtk_widget_get_toplevel(w);
            if (GTK_IS_WINDOW(toplevel) && G_IS_ACTION_GROUP(toplevel)) {
                auto* ag = G_ACTION_GROUP(toplevel);
                static constexpr const char* kShapeActions[] = {
                        "tool-draw-line",        "tool-draw-rectangle",     "tool-draw-ellipse",
                        "tool-draw-arrow",       "tool-draw-double-arrow",  "tool-draw-coordinate-system",
                        "tool-draw-spline",      "tool-draw-shape-recognizer",
                };
                for (const char* name: kShapeActions) {
                    if (GVariant* st = g_action_group_get_action_state(ag, name)) {
                        const bool isOn = g_variant_get_boolean(st) != FALSE;
                        g_variant_unref(st);
                        if (isOn) {
                            g_action_group_change_action_state(ag, name, g_variant_new_boolean(FALSE));
                            exitedShape = true;
                        }
                    }
                }
            }
            if (!exitedShape && pop && GTK_IS_POPOVER(pop)) {
                if (gtk_widget_get_visible(pop)) {
                    gtk_popover_popdown(GTK_POPOVER(pop));
                } else {
                    gtk_popover_popup(GTK_POPOVER(pop));
                }
                return TRUE;
            }
            return FALSE;
        };
        g_signal_connect(btn, "button-press-event", G_CALLBACK(onActiveToolPressed), nullptr);
    }

    // For the sake of deprecated GtkToolbar, wrap the button in a GtkToolItem
    // Todo(gtk4): remove
    GtkToolItem* it = gtk_tool_item_new();
    if (popoverFactory && !integratePopoverOnToolBtn) {
        GtkMenuButton* menubutton = GTK_MENU_BUTTON(gtk_menu_button_new());
        gtk_widget_set_can_focus(GTK_WIDGET(menubutton), false);  // todo(gtk4) not necessary anymore
        gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(menubutton)), "combo-arrow-btn");
        gtk_menu_button_set_popover(menubutton, popoverFactory->createPopover());
        gtk_menu_button_set_direction(menubutton, GTK_ARROW_DOWN);

        GtkBox* box = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
        gtk_box_append(box, btn);
        gtk_box_append(box, GTK_WIDGET(menubutton));

        gtk_container_add(GTK_CONTAINER(it), GTK_WIDGET(box));

        g_signal_connect_object(it, "toolbar-reconfigured", G_CALLBACK(+[](GtkToolItem* it, gpointer box) {
                                    gtk_orientable_set_orientation(GTK_ORIENTABLE(box),
                                                                   gtk_tool_item_get_orientation(it));
                                }),
                                box, GConnectFlags(0));
        g_signal_connect_object(it, "toolbar-reconfigured", G_CALLBACK(+[](GtkToolItem* it, gpointer btn) {
                                    const bool h = gtk_tool_item_get_orientation(it) == GTK_ORIENTATION_HORIZONTAL;
                                    gtk_menu_button_set_direction(GTK_MENU_BUTTON(btn),
                                                                  h ? GTK_ARROW_DOWN : GTK_ARROW_RIGHT);
                                    if (!gtk_menu_button_get_popover(GTK_MENU_BUTTON(btn))) {
                                        printf("no popover in callback\n");
                                    }
                                }),
                                menubutton, GConnectFlags(0));

    } else {
        gtk_container_add(GTK_CONTAINER(it), GTK_WIDGET(btn));
    }

    /// Makes a proxy item for the toolbar's overflow menu
    auto createProxy = [this]() {
        GtkWidget* proxy;
        if (toggle) {
            proxy = gtk_check_menu_item_new();
            if (target) {
                gtk_check_menu_item_set_draw_as_radio(GTK_CHECK_MENU_ITEM(proxy), true);
            }
        } else {
            proxy = gtk_menu_item_new();
        }

        auto* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_container_add(GTK_CONTAINER(proxy), box);
        gtk_box_append(GTK_BOX(box), getNewToolIcon());
        gtk_box_append(GTK_BOX(box), gtk_label_new(getToolDisplayName().c_str()));

        gtk_actionable_set_action_name(GTK_ACTIONABLE(proxy), (std::string("win.") + Action_toString(action)).c_str());
        if (target) {
            gtk_actionable_set_action_target_value(GTK_ACTIONABLE(proxy), target.get());
        }
        xoj::util::gtk::fixActionableInitialSensitivity(GTK_ACTIONABLE(proxy));
        return proxy;
    };
    gtk_tool_item_set_proxy_menu_item(it, "", createProxy());
    return xoj::util::WidgetSPtr(GTK_WIDGET(it), xoj::util::adopt);
}

auto ToolButton::getToolDisplayName() const -> std::string { return description; }

auto ToolButton::getNewToolIcon() const -> GtkWidget* {
    GtkWidget* img = gtk_image_new_from_icon_name(iconName.c_str(), GTK_ICON_SIZE_LARGE_TOOLBAR);
    gtk_image_set_pixel_size(GTK_IMAGE(img), 24);
    return img;
}

void ToolButton::setActiveDashProvider(std::function<std::vector<double>()> provider) {
    g_activeDashProvider = std::move(provider);
}

void ToolButton::setThicknessPreviewProvider(std::function<ThicknessPreviewState()> provider) {
    g_thicknessPreviewProvider = std::move(provider);
}

void ToolButton::queueRepaintThicknessButtons() {
    ThicknessPreviewState st{};
    if (g_thicknessPreviewProvider) {
        st = g_thicknessPreviewProvider();
    } else if (g_activeDashProvider) {
        st.dashes = g_activeDashProvider();
    }

    const double targetHl = st.isHighlighter ? 1.0 : 0.0;
    const gint64 now = g_get_monotonic_time();

    for (auto* d: g_thicknessGlyphs) {
        if (!d || !d->area) {
            continue;
        }
        d->hlAlpha = st.highlighterAlpha;
        d->flatHlCap = st.flatHighlighterCap;
        d->dashes = st.dashes;
        const bool needMorph = (d->targetColor != st.color) || (std::abs(d->targetHlMorph - targetHl) > 0.01);
        if (st.reduceMotion) {
            if (d->tickId != 0 && GTK_IS_WIDGET(d->area) && !gtk_widget_in_destruction(d->area)) {
                gtk_widget_remove_tick_callback(d->area, d->tickId);
                d->tickId = 0;
            }
            d->displayColor = st.color;
            d->fromColor = st.color;
            d->targetColor = st.color;
            d->hlMorph = targetHl;
            d->fromHlMorph = targetHl;
            d->targetHlMorph = targetHl;
            gtk_widget_queue_draw(d->area);
        } else if (needMorph) {
            d->fromColor = d->displayColor;
            d->targetColor = st.color;
            d->fromHlMorph = d->hlMorph;
            d->targetHlMorph = targetHl;
            d->animStartUs = now;
            if (d->tickId == 0) {
                d->tickId = gtk_widget_add_tick_callback(d->area, onThicknessTick, d, nullptr);
            }
        } else {
            gtk_widget_queue_draw(d->area);
        }
    }
}

void ToolButton::setPopoverFactory(const PopoverFactory* factory) { popoverFactory = factory; }

void ToolButton::setStationeryColorProvider(std::function<StationeryColorState()> provider) {
    g_stationeryColorProvider = std::move(provider);
}

void ToolButton::setLastSelectedShapeType(int drawingType) {
    g_lastSelectedShapeType = drawingType;
}

int ToolButton::getLastSelectedShapeType() {
    return g_lastSelectedShapeType;
}

void ToolButton::queueRepaintStationeryIcons() {
    const int activeDrawType = g_stationeryColorProvider ? g_stationeryColorProvider().activeDrawingType : 0;
    if (isSpecificShapeType(activeDrawType)) {
        g_lastSelectedShapeType = activeDrawType;
    }
    const int targetType = isSpecificShapeType(activeDrawType) ? activeDrawType : g_lastSelectedShapeType;
    const char* shapeAct = drawingActionNameForType(targetType);
    for (auto* d: g_stationeryIcons) {
        if (!d || !d->area) {
            continue;
        }
        if (d->isShapePicker && d->btn && GTK_IS_ACTIONABLE(d->btn)) {
            const char* cur = gtk_actionable_get_action_name(GTK_ACTIONABLE(d->btn));
            if (!cur || std::strcmp(cur, shapeAct) != 0) {
                gtk_actionable_set_action_name(GTK_ACTIONABLE(d->btn), shapeAct);
            }
        }
        gtk_widget_queue_draw(d->area);
    }
}
