#include "ToolButton.h"

#include <algorithm>  // for clamp, remove
#include <cmath>
#include <cstring>
#include <utility>    // for move

#include <cairo.h>
#include <glib.h>
#include <gtk/gtk.h>

#include "gui/StudioSpring.h"
#include "gui/toolbarMenubar/AbstractToolItem.h"  // for AbstractToolItem
#include "control/ToolEnums.h"
#include "util/GVariantTemplate.h"
#include "util/GtkUtil.h"
#include "util/gtk4_helper.h"
#include "util/raii/GObjectSPtr.h"  // for WidgetSPtr

namespace {
constexpr gint64 THICKNESS_MORPH_US = 150000;
constexpr guint TOOL_LONG_PRESS_MS = 320;
constexpr double CORNER_HOTZONE_PX = 20.0;

struct LongPressPopoverState {
    GtkWidget* btn = nullptr;
    guint timerId = 0;
    bool triggered = false;
    bool shapePressPending = false;
};

void cancelLongPressTimer(LongPressPopoverState* st) {
    if (st && st->timerId != 0) {
        g_source_remove(st->timerId);
        st->timerId = 0;
    }
}

bool toggleIntegratedPopover(GtkWidget* w) {
    auto* pop = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(w), "integrated-tool-popover"));
    if (pop && GTK_IS_POPOVER(pop)) {
        if (gtk_widget_get_visible(pop)) {
            gtk_popover_popdown(GTK_POPOVER(pop));
        } else {
            gtk_popover_popup(GTK_POPOVER(pop));
        }
        return true;
    }
    return false;
}

void scheduleLongPressPopover(GtkWidget* w) {
    auto* st = static_cast<LongPressPopoverState*>(g_object_get_data(G_OBJECT(w), "tool-long-press-state"));
    if (!st) {
        return;
    }
    cancelLongPressTimer(st);
    st->triggered = false;
    st->timerId = g_timeout_add(
            TOOL_LONG_PRESS_MS,
            [](gpointer data) -> gboolean {
                auto* s = static_cast<LongPressPopoverState*>(data);
                s->timerId = 0;
                if (!s->btn || !GTK_IS_WIDGET(s->btn) || gtk_widget_in_destruction(s->btn) ||
                    !gtk_widget_get_mapped(s->btn)) {
                    return G_SOURCE_REMOVE;
                }
                if (toggleIntegratedPopover(s->btn)) {
                    s->triggered = true;
                    s->shapePressPending = false;
                }
                return G_SOURCE_REMOVE;
            },
            st);
}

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
    Image,
    MathTex,
    Hand,
};

CustomToolIconKind classifyCustomToolIcon(const std::string& id) {
    if (id == "PEN") return CustomToolIconKind::FountainPen;
    if (id == "HIGHLIGHTER") return CustomToolIconKind::Highlighter;
    if (id == "ERASER") return CustomToolIconKind::Eraser;
    if (id == "SELECT_REGION") return CustomToolIconKind::Lasso;
    if (id == "RULER" || id == "SHAPE_RECOGNIZER") return CustomToolIconKind::Shape;
    if (id == "TEXT") return CustomToolIconKind::Text;
    if (id == "IMAGE") return CustomToolIconKind::Image;
    if (id == "MATH_TEX") return CustomToolIconKind::MathTex;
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
    StudioSpring::State liftSpring{};
    StudioSpring::State scaleSpring{1.0, 0.0, 1.0};
    bool pressed = false;
    gint64 lastTickUs = 0;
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

void drawColorBadgeOrOutline(cairo_t* cr, Color col, bool dark, double x, double y, double w, double h, double r) {
    drawRoundedBoxPath(cr, x, y, w, h, r);
    cairo_set_source_rgb(cr, col.red / 255.0, col.green / 255.0, col.blue / 255.0);
    cairo_fill(cr);
    if (dark && col.getRelativeLuminance() < 0.16) {
        drawRoundedBoxPath(cr, x, y, w, h, r);
        cairo_set_source_rgba(cr, 0.89, 0.92, 0.97, 0.55);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    } else if (!dark && col.getRelativeLuminance() > 0.78) {
        drawRoundedBoxPath(cr, x, y, w, h, r);
        cairo_set_source_rgba(cr, 0.25, 0.32, 0.42, 0.38);
        cairo_set_line_width(cr, 0.9);
        cairo_stroke(cr);
    }
}

void drawStrokeFg(cairo_t* cr, bool active, bool dark) {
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
}

void drawMinimalPenCairo(cairo_t* cr, Color inkCol, bool active, bool dark, bool filled) {
    // Enlarged unified 24x24 minimalist 1.85px vector fountain-pen nib with live ink collar badge
    cairo_set_line_width(cr, 1.85);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    drawStrokeFg(cr, active, dark);
    cairo_move_to(cr, 12.0, 2.2);
    cairo_line_to(cr, 19.0, 11.2);
    cairo_line_to(cr, 16.2, 16.2);
    cairo_line_to(cr, 7.8, 16.2);
    cairo_line_to(cr, 5.0, 11.2);
    cairo_close_path(cr);
    cairo_stroke(cr);

    // Nib slit & breather hole
    cairo_move_to(cr, 12.0, 2.5);
    cairo_line_to(cr, 12.0, 9.5);
    cairo_stroke(cr);
    cairo_arc(cr, 12.0, 10.9, 1.55, 0.0, 2.0 * M_PI);
    cairo_fill(cr);

    // Dynamic ink color bar
    drawColorBadgeOrOutline(cr, inkCol, dark, 6.4, 17.8, 11.2, 3.5, 1.6);

    if (filled) {
        cairo_arc(cr, 19.8, 5.0, 2.7, 0.0, 2.0 * M_PI);
        cairo_set_source_rgb(cr, inkCol.red / 255.0, inkCol.green / 255.0, inkCol.blue / 255.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, dark ? 0.9 : 1.0, dark ? 0.94 : 1.0, 1.0, 0.85);
        cairo_set_line_width(cr, 0.9);
        cairo_stroke(cr);
    }
}

void drawMinimalHighlighterCairo(cairo_t* cr, Color hlCol, bool flatTip, bool active, bool dark, bool filled) {
    // Enlarged unified 24x24 minimalist 1.85px vector highlighter that morphs tip between chisel & bullet
    cairo_set_line_width(cr, 1.85);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    const double lum = hlCol.getRelativeLuminance();
    if (flatTip) {
        // Upright wide slanted chisel tip filled with active highlighter color
        cairo_move_to(cr, 7.8, 8.8);
        cairo_line_to(cr, 7.8, 4.8);
        cairo_line_to(cr, 16.2, 2.2);
        cairo_line_to(cr, 16.2, 8.8);
        cairo_close_path(cr);
        cairo_set_source_rgba(cr, hlCol.red / 255.0, hlCol.green / 255.0, hlCol.blue / 255.0, 0.94);
        cairo_fill_preserve(cr);
        drawStrokeFg(cr, active, dark);
        cairo_stroke(cr);
    } else {
        // Smooth full round bullet tip filled with active highlighter color
        cairo_move_to(cr, 7.8, 8.8);
        cairo_line_to(cr, 7.8, 6.4);
        cairo_arc(cr, 12.0, 6.4, 4.2, M_PI, 2.0 * M_PI);
        cairo_line_to(cr, 16.2, 8.8);
        cairo_close_path(cr);
        cairo_set_source_rgba(cr, hlCol.red / 255.0, hlCol.green / 255.0, hlCol.blue / 255.0, 0.94);
        cairo_fill_preserve(cr);
        drawStrokeFg(cr, active, dark);
        cairo_stroke(cr);
    }

    // Wide marker barrel with soft tinted fill for clear silhouette
    drawRoundedBoxPath(cr, 5.6, 8.8, 12.8, 8.6, 2.2);
    cairo_set_source_rgba(cr, hlCol.red / 255.0, hlCol.green / 255.0, hlCol.blue / 255.0, 0.15);
    cairo_fill_preserve(cr);
    drawStrokeFg(cr, active, dark);
    cairo_stroke(cr);

    // Live color indicator band
    drawColorBadgeOrOutline(cr, hlCol, dark, 5.6, 19.0, 12.8, 3.2, 1.5);
    (void)lum;

    if (filled) {
        cairo_arc(cr, 19.8, 5.0, 2.7, 0.0, 2.0 * M_PI);
        cairo_set_source_rgb(cr, hlCol.red / 255.0, hlCol.green / 255.0, hlCol.blue / 255.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, dark ? 0.9 : 1.0, dark ? 0.94 : 1.0, 1.0, 0.85);
        cairo_set_line_width(cr, 0.9);
        cairo_stroke(cr);
    }
}

void drawMinimalEraserCairo(cairo_t* cr, bool active, bool dark) {
    // Enlarged upright unified 24x24 minimalist 1.85px vector sleeved eraser
    cairo_set_line_width(cr, 1.85);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    // Lower sleeve region shaded softly inside clipped rounded body for instant tip/sleeve separation
    cairo_save(cr);
    drawRoundedBoxPath(cr, 5.4, 3.0, 13.2, 15.6, 2.8);
    cairo_clip(cr);
    if (dark) {
        cairo_set_source_rgba(cr, active ? 0x99 / 255.0 : 0xCC / 255.0, active ? 0xBC / 255.0 : 0xD5 / 255.0,
                             active ? 1.0 : 0xE3 / 255.0, 0.20);
    } else {
        cairo_set_source_rgba(cr, active ? 0x29 / 255.0 : 0x3F / 255.0, active ? 0x5F / 255.0 : 0x51 / 255.0,
                             active ? 0xCF / 255.0 : 0x6A / 255.0, 0.13);
    }
    cairo_rectangle(cr, 5.4, 10.8, 13.2, 7.8);
    cairo_fill(cr);
    cairo_restore(cr);

    drawStrokeFg(cr, active, dark);
    drawRoundedBoxPath(cr, 5.4, 3.0, 13.2, 15.6, 2.8);
    cairo_stroke(cr);

    // Sleeve divider line
    cairo_move_to(cr, 5.4, 10.8);
    cairo_line_to(cr, 18.6, 10.8);
    cairo_stroke(cr);

    // Clean baseline wipe cue
    cairo_move_to(cr, 3.8, 21.0);
    cairo_line_to(cr, 20.2, 21.0);
    cairo_set_line_width(cr, 1.65);
    cairo_stroke(cr);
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
                    // Balanced combined Shapes glyph matching pen/eraser visual weight with comfortable inset
                    drawRoundedBoxPath(cr, 3.2, 3.8, 12.0, 11.4, 2.0);
                    cairo_new_sub_path(cr);
                    cairo_arc(cr, 15.2, 14.8, 5.8, 0.0, 2.0 * M_PI);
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
        case CustomToolIconKind::Image: {
            drawRoundedBoxPath(cr, 3.0, 4.5, 18.0, 15.0, 2.4);
            cairo_stroke(cr);
            cairo_arc(cr, 8.2, 9.2, 1.8, 0.0, 2.0 * M_PI);
            cairo_fill(cr);
            cairo_move_to(cr, 4.4, 17.6);
            cairo_line_to(cr, 9.8, 12.2);
            cairo_line_to(cr, 13.4, 15.6);
            cairo_line_to(cr, 16.0, 12.8);
            cairo_line_to(cr, 19.6, 17.6);
            cairo_stroke(cr);
            break;
        }
        case CustomToolIconKind::MathTex: {
            // Crisp geometric Sigma symbol matching 1.78px stroke weight
            cairo_move_to(cr, 18.2, 5.2);
            cairo_line_to(cr, 5.8, 5.2);
            cairo_line_to(cr, 12.6, 12.0);
            cairo_line_to(cr, 5.8, 18.8);
            cairo_line_to(cr, 18.2, 18.8);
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

bool isStationeryReduceMotion() {
    if (g_stationeryColorProvider && g_stationeryColorProvider().reduceMotion) {
        return true;
    }
    gboolean animEnabled = TRUE;
    if (GtkSettings* gs = gtk_settings_get_default()) {
        g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
    }
    return !animEnabled;
}

gboolean onStationeryTick(GtkWidget* widget, GdkFrameClock* clock, gpointer ptr) {
    auto* d = static_cast<StationeryIconData*>(ptr);
    const double dt = StudioSpring::computeDt(d->lastTickUs, clock);
    if (dt <= 0.0) {
        return G_SOURCE_CONTINUE;
    }
    d->liftSpring.step(dt, StudioSpring::Pop);
    d->scaleSpring.step(dt, d->pressed ? StudioSpring::Settle : StudioSpring::Pop);
    gtk_widget_queue_draw(widget);
    if (d->liftSpring.settled(0.002, 0.03) && d->scaleSpring.settled(0.0015, 0.025)) {
        d->liftSpring.snap(d->liftSpring.target);
        d->scaleSpring.snap(d->scaleSpring.target);
        d->tickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void ensureStationeryTick(StationeryIconData* d) {
    if (d && d->tickId == 0 && d->area) {
        d->lastTickUs = 0;
        d->tickId = gtk_widget_add_tick_callback(d->area, onStationeryTick, d, nullptr);
    }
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
    bool flatHlTip = true;
    bool penFilled = false;
    bool hlFilled = false;
    int activeDrawingType = 0;
    int displayDrawingType = g_lastSelectedShapeType;
    if (g_stationeryColorProvider) {
        const auto st = g_stationeryColorProvider();
        penCol = st.penColor;
        hlCol = st.highlighterColor;
        flatHlTip = st.flatHighlighterCap;
        penFilled = st.penFilled;
        hlFilled = st.hlFilled;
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
    const double iconSz = (d->kind == CustomToolIconKind::Shape)
                                  ? std::min(std::min(ww, hh) * 0.88, 32.0)
                                  : (isStationeryKind(d->kind) ? std::min(std::min(ww, hh) * 0.94, 37.0)
                                                               : std::min(std::min(ww, hh) * 0.86, 29.5));
    const double sc = iconSz / 24.0;
    const double liftVal =
            isStationeryKind(d->kind) ? StudioSpring::softClamp(d->liftSpring.x, -0.25, 1.25, 0.25) : 0.0;
    const double popScale = std::clamp(d->scaleSpring.x, 0.82, 1.18);
    const double pressSinkY = (1.0 - std::min(1.0, popScale)) * 8.0;
    const double liftY = isStationeryKind(d->kind) ? (-0.6 - 1.55 * liftVal + pressSinkY) : pressSinkY;
    const double tiltRad = (d->kind == CustomToolIconKind::FountainPen || d->kind == CustomToolIconKind::Highlighter)
                                   ? std::clamp(d->liftSpring.v * 0.0085, -0.055, 0.055)
                                   : 0.0;
    const double pivotX = ww * 0.5;
    const double pivotY = hh * 0.58;
    cairo_translate(cr, pivotX, pivotY + liftY);
    if (std::abs(tiltRad) > 0.0005) {
        cairo_rotate(cr, tiltRad);
    }
    cairo_scale(cr, popScale, popScale);
    cairo_translate(cr, -12.0 * sc, -13.92 * sc);
    cairo_scale(cr, sc, sc);
    switch (d->kind) {
        case CustomToolIconKind::FountainPen:
            drawMinimalPenCairo(cr, penCol, active, dark, penFilled);
            break;
        case CustomToolIconKind::Highlighter:
            drawMinimalHighlighterCairo(cr, hlCol, flatHlTip, active, dark, hlFilled);
            break;
        case CustomToolIconKind::Eraser:
            drawMinimalEraserCairo(cr, active, dark);
            break;
        default:
            drawCommandLineIconCairo(cr, d->kind, active, dark, d->isShapePicker ? displayDrawingType : activeDrawingType);
            break;
    }
    cairo_restore(cr);

    // Always display a subtle corner triangle for any button with an integrated popover so discoverability is universal.
    if (d->hasPopover) {
        cairo_save(cr);
        const bool hovered = d->btn && (gtk_widget_get_state_flags(GTK_WIDGET(d->btn)) & GTK_STATE_FLAG_PRELIGHT) != 0;
        const double alpha = active ? 0.90 : (hovered ? 0.78 : 0.46);
        if (dark) {
            cairo_set_source_rgba(cr, active ? 0x99 / 255.0 : 0xCC / 255.0,
                                 active ? 0xBC / 255.0 : 0xD5 / 255.0,
                                 active ? 1.0 : 0xE3 / 255.0, alpha);
        } else {
            cairo_set_source_rgba(cr, active ? 0x29 / 255.0 : 0x3F / 255.0,
                                 active ? 0x5F / 255.0 : 0x51 / 255.0,
                                 active ? 0xCF / 255.0 : 0x6A / 255.0, alpha);
        }
        const double triSz = d->isShapePicker ? 6.2 : 5.0;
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
    // Safe floor preventing 0x0 collapse in legacy/customize grids while staying below .pill-size-sm responsive targets
    gtk_widget_set_size_request(area, 20, 20);

    auto* d = new StationeryIconData{};
    d->area = area;
    d->btn = btn;
    d->kind = kind;
    d->hasPopover = hasPopover;
    d->isShapePicker = isShapePicker;
    const bool initActive = btn && gtk_toggle_button_get_active(btn);
    d->liftSpring.snap(initActive ? 1.0 : 0.0);
    d->scaleSpring.snap(1.0);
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
        gtk_widget_add_events(GTK_WIDGET(btn), GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_LEAVE_NOTIFY_MASK);
        g_signal_connect_object(
                btn, "button-press-event",
                G_CALLBACK(+[](GtkWidget*, GdkEventButton* ev, gpointer areaPtr) -> gboolean {
                    if (!ev || ev->button != 1) return FALSE;
                    auto* sd = static_cast<StationeryIconData*>(
                            g_object_get_data(G_OBJECT(areaPtr), "stationery-icon-data"));
                    if (!sd || !sd->area || isStationeryReduceMotion()) return FALSE;
                    sd->pressed = true;
                    sd->scaleSpring.retarget(0.90);
                    ensureStationeryTick(sd);
                    return FALSE;
                }),
                area, GConnectFlags(0));
        g_signal_connect_object(
                btn, "button-release-event",
                G_CALLBACK(+[](GtkWidget*, GdkEventButton* ev, gpointer areaPtr) -> gboolean {
                    if (!ev || ev->button != 1) return FALSE;
                    auto* sd = static_cast<StationeryIconData*>(
                            g_object_get_data(G_OBJECT(areaPtr), "stationery-icon-data"));
                    if (!sd || !sd->area) return FALSE;
                    const bool wasPressed = sd->pressed;
                    sd->pressed = false;
                    if (isStationeryReduceMotion()) {
                        sd->scaleSpring.snap(1.0);
                        gtk_widget_queue_draw(sd->area);
                        return FALSE;
                    }
                    sd->scaleSpring.retarget(1.0);
                    if (wasPressed) {
                        sd->scaleSpring.impulse(2.2, 8.0);
                    }
                    ensureStationeryTick(sd);
                    return FALSE;
                }),
                area, GConnectFlags(0));
        g_signal_connect_object(
                btn, "leave-notify-event",
                G_CALLBACK(+[](GtkWidget*, GdkEventCrossing*, gpointer areaPtr) -> gboolean {
                    auto* sd = static_cast<StationeryIconData*>(
                            g_object_get_data(G_OBJECT(areaPtr), "stationery-icon-data"));
                    if (!sd || !sd->area || !sd->pressed) return FALSE;
                    sd->pressed = false;
                    if (isStationeryReduceMotion()) {
                        sd->scaleSpring.snap(1.0);
                        gtk_widget_queue_draw(sd->area);
                        return FALSE;
                    }
                    sd->scaleSpring.retarget(1.0);
                    ensureStationeryTick(sd);
                    return FALSE;
                }),
                area, GConnectFlags(0));
        g_signal_connect_object(
                btn, "toggled",
                G_CALLBACK(+[](GtkToggleButton* b, gpointer areaPtr) {
                    auto* sd = static_cast<StationeryIconData*>(
                            g_object_get_data(G_OBJECT(areaPtr), "stationery-icon-data"));
                    if (!sd || !sd->area) {
                        return;
                    }
                    const bool active = gtk_toggle_button_get_active(b);
                    const double tgt = active ? 1.0 : 0.0;
                    if (!isStationeryKind(sd->kind) || isStationeryReduceMotion()) {
                        sd->liftSpring.snap(tgt);
                        sd->scaleSpring.snap(1.0);
                        gtk_widget_queue_draw(sd->area);
                        return;
                    }
                    if (std::abs(sd->liftSpring.target - tgt) > 0.01) {
                        sd->liftSpring.retarget(tgt);
                        if (active) {
                            sd->liftSpring.impulse(1.8, 6.0);
                        }
                        ensureStationeryTick(sd);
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

double eraserRingDiameterForId(const std::string& id) {
    if (id == "VERY_FINE") return 5.0;
    if (id == "FINE") return 8.0;
    if (id == "MEDIUM") return 12.0;
    if (id == "THICK") return 16.0;
    if (id == "VERY_THICK") return 20.0;
    return 12.0;
}

struct ThicknessGlyphData {
    GtkWidget* area = nullptr;
    GtkToggleButton* btn = nullptr;
    double penHeight = 4.0;
    double hlHeight = 10.0;
    double eraserDiameter = 12.0;

    Color displayColor{0xFF222F40U};
    Color fromColor{0xFF222F40U};
    Color targetColor{0xFF222F40U};

    double hlMorph = 0.0;  // 0 = pen round ink segment, 1 = slanted flat highlighter band
    double fromHlMorph = 0.0;
    double targetHlMorph = 0.0;

    double hlAlpha = 0.40;
    bool flatHlCap = true;
    bool isEraser = false;
    bool darkMode = false;
    std::vector<double> dashes;

    bool morphActive = false;
    gint64 animStartUs = 0;
    StudioSpring::State popScale{1.0, 0.0, 1.0};
    bool pressed = false;
    bool wasActive = false;
    gint64 lastSpringUs = 0;
    guint tickId = 0;
};

static std::vector<ThicknessGlyphData*> g_thicknessGlyphs;

bool isThicknessReduceMotion() {
    if (g_thicknessPreviewProvider && g_thicknessPreviewProvider().reduceMotion) {
        return true;
    }
    gboolean animEnabled = TRUE;
    if (GtkSettings* gs = gtk_settings_get_default()) {
        g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
    }
    return !animEnabled;
}

gboolean onThicknessTick(GtkWidget* widget, GdkFrameClock* clock, gpointer ptr) {
    auto* d = static_cast<ThicknessGlyphData*>(ptr);
    bool morphDone = true;
    if (d->morphActive) {
        const double rawT = std::clamp(
                static_cast<double>(StudioSpring::frameTimeUs(clock) - d->animStartUs) / THICKNESS_MORPH_US, 0.0, 1.0);
        const double inv = 1.0 - rawT;
        const double ease = 1.0 - inv * inv * inv;
        d->displayColor = lerpColor(d->fromColor, d->targetColor, ease);
        d->hlMorph = lerpD(d->fromHlMorph, d->targetHlMorph, ease);
        if (rawT >= 1.0) {
            d->displayColor = d->targetColor;
            d->hlMorph = d->targetHlMorph;
            d->morphActive = false;
        } else {
            morphDone = false;
        }
    }

    const double dt = StudioSpring::computeDt(d->lastSpringUs, clock);
    if (dt > 0.0) {
        d->popScale.step(dt, d->pressed ? StudioSpring::Settle : StudioSpring::Pop);
    }
    const bool scaleDone = d->popScale.settled(0.0015, 0.025);
    if (scaleDone) {
        d->popScale.snap(d->popScale.target);
    }

    gtk_widget_queue_draw(widget);
    if (morphDone && scaleDone) {
        d->tickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void ensureThicknessTick(ThicknessGlyphData* d) {
    if (d && d->tickId == 0 && d->area) {
        d->lastSpringUs = 0;
        d->tickId = gtk_widget_add_tick_callback(d->area, onThicknessTick, d, nullptr);
    }
}

gboolean onThicknessDraw(GtkWidget* w, cairo_t* cr, gpointer ptr) {
    auto* d = static_cast<ThicknessGlyphData*>(ptr);
    const int width = gtk_widget_get_allocated_width(w);
    const int height = gtk_widget_get_allocated_height(w);
    const double cx = width * 0.5;
    const double cy = height * 0.5;

    const bool active = d->btn && gtk_toggle_button_get_active(d->btn);
    GtkWidget* toplevel = gtk_widget_get_toplevel(w);
    const bool dark =
            d->darkMode || (toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode"));

    const double pScale = std::clamp(d->popScale.x, 0.80, 1.22);
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_scale(cr, pScale, pScale);
    cairo_translate(cr, -cx, -cy);

    // Eraser mode: draw crisp hollow circular size ring matching actual eraser diameter ladder
    if (d->isEraser) {
        cairo_save(cr);
        const double rad = std::min(d->eraserDiameter * 0.5, std::min(width, height) * 0.44);
        cairo_arc(cr, cx, cy, rad, 0.0, 2.0 * M_PI);
        if (dark) {
            cairo_set_source_rgba(cr, active ? 0x99 / 255.0 : 0xCC / 255.0, active ? 0xBC / 255.0 : 0xD5 / 255.0,
                                 active ? 1.0 : 0xE3 / 255.0, active ? 0.20 : 0.08);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, active ? 0x99 / 255.0 : 0xD2 / 255.0, active ? 0xBC / 255.0 : 0xDA / 255.0,
                                 active ? 1.0 : 0xE8 / 255.0, active ? 0.96 : 0.78);
        } else {
            cairo_set_source_rgba(cr, active ? 0x29 / 255.0 : 0x3F / 255.0, active ? 0x5F / 255.0 : 0x51 / 255.0,
                                 active ? 0xCF / 255.0 : 0x6A / 255.0, active ? 0.14 : 0.06);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, active ? 0x29 / 255.0 : 0x3F / 255.0, active ? 0x5F / 255.0 : 0x51 / 255.0,
                                 active ? 0xCF / 255.0 : 0x6A / 255.0, active ? 0.95 : 0.76);
        }
        cairo_set_line_width(cr, active ? 1.8 : 1.45);
        cairo_stroke(cr);
        cairo_restore(cr);
        cairo_restore(cr);
        return FALSE;
    }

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

        // Subtle pale halo behind very dark ink on dark toolbar surfaces so #222F40 stays crisp without a white patch
        if (dark && lum < 0.16) {
            cairo_set_source_rgba(cr, 0.89, 0.92, 0.97, 0.52 * penVis);
            cairo_set_line_width(cr, d->penHeight + 2.0);
            cairo_move_to(cr, cx - segHalfW, cy - 1.5);
            cairo_line_to(cr, cx + segHalfW, cy - 1.5);
            cairo_stroke(cr);
        } else if (!dark && lum > 0.82) {
            cairo_set_source_rgba(cr, 0.25, 0.32, 0.42, 0.45 * penVis);
            cairo_set_line_width(cr, d->penHeight + 1.6);
            cairo_move_to(cr, cx - segHalfW, cy - 1.5);
            cairo_line_to(cr, cx + segHalfW, cy - 1.5);
            cairo_stroke(cr);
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
        const double bandSpan = std::min(20.0, std::max(12.0, width - 6.0));
        if (!d->flatHlCap) {
            const double totalW = bandSpan;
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
            const double bandW = bandSpan;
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

    cairo_restore(cr);
    return FALSE;
}

GtkWidget* createThicknessSegmentWidget(GtkToggleButton* btn, const std::string& id) {
    GtkWidget* area = gtk_drawing_area_new();
    // Safe floor preventing 0x0 collapse in legacy/customize grids while staying below .pill-size-sm responsive targets
    gtk_widget_set_size_request(area, 20, 20);

    auto* data = new ThicknessGlyphData{};
    data->area = area;
    data->btn = btn;
    data->penHeight = penStrokeHeightForId(id);
    data->hlHeight = hlBandHeightForId(id);
    data->eraserDiameter = eraserRingDiameterForId(id);

    if (g_thicknessPreviewProvider) {
        const auto st = g_thicknessPreviewProvider();
        data->displayColor = st.color;
        data->fromColor = st.color;
        data->targetColor = st.color;
        data->hlMorph = st.isHighlighter ? 1.0 : 0.0;
        data->fromHlMorph = data->hlMorph;
        data->targetHlMorph = data->hlMorph;
        data->hlAlpha = st.highlighterAlpha;
        data->flatHlCap = st.flatHighlighterCap;
        data->isEraser = st.isEraser;
        data->darkMode = st.darkMode;
        data->dashes = st.dashes;
    }

    data->wasActive = btn && gtk_toggle_button_get_active(btn);
    data->popScale.snap(1.0);
    g_thicknessGlyphs.push_back(data);
    g_object_set_data(G_OBJECT(area), "thickness-glyph-data", data);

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

    gtk_widget_add_events(GTK_WIDGET(btn), GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_LEAVE_NOTIFY_MASK);
    g_signal_connect_object(
            btn, "button-press-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventButton* ev, gpointer areaPtr) -> gboolean {
                if (!ev || ev->button != 1) return FALSE;
                auto* d = static_cast<ThicknessGlyphData*>(
                        g_object_get_data(G_OBJECT(areaPtr), "thickness-glyph-data"));
                if (!d || isThicknessReduceMotion()) return FALSE;
                d->pressed = true;
                d->popScale.retarget(0.87);
                ensureThicknessTick(d);
                return FALSE;
            }),
            area, GConnectFlags(0));
    g_signal_connect_object(
            btn, "button-release-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventButton* ev, gpointer areaPtr) -> gboolean {
                if (!ev || ev->button != 1) return FALSE;
                auto* d = static_cast<ThicknessGlyphData*>(
                        g_object_get_data(G_OBJECT(areaPtr), "thickness-glyph-data"));
                if (!d) return FALSE;
                const bool wasPressed = d->pressed;
                d->pressed = false;
                if (isThicknessReduceMotion()) {
                    d->popScale.snap(1.0);
                    gtk_widget_queue_draw(d->area);
                    return FALSE;
                }
                d->popScale.retarget(1.0);
                if (wasPressed) {
                    d->popScale.impulse(2.4, 9.0);
                }
                ensureThicknessTick(d);
                return FALSE;
            }),
            area, GConnectFlags(0));
    g_signal_connect_object(
            btn, "leave-notify-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventCrossing*, gpointer areaPtr) -> gboolean {
                auto* d = static_cast<ThicknessGlyphData*>(
                        g_object_get_data(G_OBJECT(areaPtr), "thickness-glyph-data"));
                if (!d || !d->pressed) return FALSE;
                d->pressed = false;
                if (isThicknessReduceMotion()) {
                    d->popScale.snap(1.0);
                    gtk_widget_queue_draw(d->area);
                    return FALSE;
                }
                d->popScale.retarget(1.0);
                ensureThicknessTick(d);
                return FALSE;
            }),
            area, GConnectFlags(0));
    g_signal_connect_object(btn, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer areaPtr) {
                                auto* d = static_cast<ThicknessGlyphData*>(
                                        g_object_get_data(G_OBJECT(areaPtr), "thickness-glyph-data"));
                                const bool nowActive = gtk_toggle_button_get_active(b);
                                if (d && nowActive && !d->wasActive && !isThicknessReduceMotion()) {
                                    d->popScale.retarget(1.0);
                                    d->popScale.impulse(2.4, 9.0);
                                    ensureThicknessTick(d);
                                }
                                if (d) {
                                    d->wasActive = nowActive;
                                }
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
            auto* lpState = new LongPressPopoverState{btn, 0, false, false};
            g_object_set_data_full(G_OBJECT(btn), "tool-long-press-state", lpState, [](gpointer p) {
                auto* st = static_cast<LongPressPopoverState*>(p);
                cancelLongPressTimer(st);
                delete st;
            });
            g_signal_connect(btn, "button-release-event",
                             G_CALLBACK(+[](GtkWidget* w, GdkEventButton* ev, gpointer p) -> gboolean {
                                 auto* st = static_cast<LongPressPopoverState*>(p);
                                 if (!ev || ev->button != 1) {
                                     return FALSE;
                                 }
                                 cancelLongPressTimer(st);
                                 if (st->triggered) {
                                     st->triggered = false;
                                     st->shapePressPending = false;
                                     return TRUE;
                                 }
                                 if (st->shapePressPending) {
                                     st->shapePressPending = false;
                                     const int curActive =
                                             g_stationeryColorProvider ? g_stationeryColorProvider().activeDrawingType
                                                                       : 0;
                                     GtkWidget* toplevel = gtk_widget_get_toplevel(w);
                                     if (GTK_IS_WINDOW(toplevel) && G_IS_ACTION_GROUP(toplevel)) {
                                         const int targetDt = isSpecificShapeType(curActive) ? curActive
                                                                                             : g_lastSelectedShapeType;
                                         g_action_group_change_action_state(
                                                 G_ACTION_GROUP(toplevel), bareDrawingActionNameForType(targetDt),
                                                 g_variant_new_boolean(!isSpecificShapeType(curActive)));
                                         return TRUE;
                                     }
                                     return toggleIntegratedPopover(w) ? TRUE : FALSE;
                                 }
                                 return FALSE;
                             }),
                             lpState);
            g_signal_connect(btn, "leave-notify-event",
                             G_CALLBACK(+[](GtkWidget*, GdkEventCrossing* ev, gpointer p) -> gboolean {
                                 if (ev && ev->detail != GDK_NOTIFY_INFERIOR) {
                                     auto* st = static_cast<LongPressPopoverState*>(p);
                                     cancelLongPressTimer(st);
                                     st->shapePressPending = false;
                                 }
                                 return FALSE;
                             }),
                             lpState);
            g_signal_connect(btn, "grab-broken-event",
                             G_CALLBACK(+[](GtkWidget*, GdkEventGrabBroken*, gpointer p) -> gboolean {
                                 auto* st = static_cast<LongPressPopoverState*>(p);
                                 cancelLongPressTimer(st);
                                 st->shapePressPending = false;
                                 return FALSE;
                             }),
                             lpState);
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
                             if (ev->button == 3) {
                                 return toggleIntegratedPopover(w) ? TRUE : FALSE;
                             }
                             if (ev->type != GDK_BUTTON_PRESS) {
                                 return FALSE;
                             }
                             GtkAllocation alloc{};
                             gtk_widget_get_allocation(w, &alloc);
                             const bool hitCorner = (ev->x >= alloc.width - CORNER_HOTZONE_PX &&
                                                     ev->y >= alloc.height - CORNER_HOTZONE_PX);
                             if (hitCorner || !isSpecificShapeType(g_lastSelectedShapeType)) {
                                 return toggleIntegratedPopover(w) ? TRUE : FALSE;
                             }
                             // Defer toggle to release so a 320ms long-press on the body opens the popover instead
                             if (auto* st = static_cast<LongPressPopoverState*>(
                                         g_object_get_data(G_OBJECT(w), "tool-long-press-state"))) {
                                 st->shapePressPending = true;
                                 scheduleLongPressPopover(w);
                                 return TRUE;
                             }
                             return toggleIntegratedPopover(w) ? TRUE : FALSE;
                         }),
                         nullptr);
    } else if (toggle && (action == Action::SELECT_TOOL || integratePopoverOnToolBtn)) {
        auto onActiveToolPressed = +[](GtkWidget* w, GdkEventButton* ev, gpointer) -> gboolean {
            if (!ev) {
                return FALSE;
            }
            GtkWidget* pop = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(w), "integrated-tool-popover"));
            if (ev->button == 3) {
                return toggleIntegratedPopover(w) ? TRUE : FALSE;
            }
            if (ev->button != 1 || ev->type != GDK_BUTTON_PRESS) {
                return FALSE;
            }
            // Clicking the corner indicator opens the popover immediately (even when inactive or drawing a shape)
            GtkAllocation alloc{};
            gtk_widget_get_allocation(w, &alloc);
            if (pop && ev->x >= alloc.width - CORNER_HOTZONE_PX && ev->y >= alloc.height - CORNER_HOTZONE_PX) {
                return toggleIntegratedPopover(w) ? TRUE : FALSE;
            }
            if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w))) {
                // Allow 320ms long-press on inactive tool body to peek/open its secondary settings popover
                if (pop) {
                    scheduleLongPressPopover(w);
                }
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
            if (!exitedShape && pop) {
                return toggleIntegratedPopover(w) ? TRUE : FALSE;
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
        d->isEraser = st.isEraser;
        d->darkMode = st.darkMode;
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
            d->morphActive = false;
            d->popScale.snap(1.0);
            gtk_widget_queue_draw(d->area);
        } else if (needMorph) {
            d->fromColor = d->displayColor;
            d->targetColor = st.color;
            d->fromHlMorph = d->hlMorph;
            d->targetHlMorph = targetHl;
            d->morphActive = true;
            d->animStartUs = now;
            ensureThicknessTick(d);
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
