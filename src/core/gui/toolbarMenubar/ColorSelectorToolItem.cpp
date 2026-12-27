#include "ColorSelectorToolItem.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <cairo.h>
#include <gtk/gtk.h>

#include "control/actions/ActionDatabase.h"
#include "gui/StudioSpring.h"
#include "gui/toolbarMenubar/icon/ColorIcon.h"  // for ColorIcon
#include "util/GtkUtil.h"                       // for fixActionableInitialSensitivity
#include "util/gtk4_helper.h"                   // for gtk_button_set_child
#include "util/i18n.h"                          // for _

namespace {
constexpr int RING_WIDGET_SIZE = 34;
constexpr gint64 RING_MORPH_US = 150000;

struct ColorRingData {
    GtkWidget* area = nullptr;
    GAction* action = nullptr;
    Color currentColor{};
    double shapeMorph = 0.0;
    double fromShape = 0.0;
    double targetShape = 0.0;
    bool morphActive = false;
    gint64 morphStartUs = 0;
    StudioSpring::State radialScale{1.0, 0.0, 1.0};
    bool pressed = false;
    gint64 lastSpringUs = 0;
    guint tickId = 0;
};

static std::vector<ColorRingData*> g_colorRings;
static bool g_globalRingHighlighter = false;

void drawRingCenterShape(cairo_t* cr, double cx, double cy, double w, double h, double r) {
    const double rad = std::min({r, w * 0.5, h * 0.5});
    const double x = cx - w * 0.5;
    const double y = cy - h * 0.5;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rad, y + rad, rad, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - rad, y + h - rad, rad, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + rad, y + h - rad, rad, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + rad, y + rad, rad, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

gboolean onColorRingTick(GtkWidget* widget, GdkFrameClock* clock, gpointer ptr) {
    auto* d = static_cast<ColorRingData*>(ptr);
    bool morphDone = true;
    if (d->morphActive) {
        const double rawT = std::clamp(
                static_cast<double>(StudioSpring::frameTimeUs(clock) - d->morphStartUs) / RING_MORPH_US, 0.0, 1.0);
        const double inv = 1.0 - rawT;
        const double ease = 1.0 - inv * inv * inv;
        d->shapeMorph = d->fromShape + (d->targetShape - d->fromShape) * ease;
        if (rawT >= 1.0) {
            d->shapeMorph = d->targetShape;
            d->morphActive = false;
        } else {
            morphDone = false;
        }
    }

    const double dt = StudioSpring::computeDt(d->lastSpringUs, clock);
    if (dt > 0.0) {
        d->radialScale.step(dt, d->pressed ? StudioSpring::Settle : StudioSpring::Pop);
    }
    const bool scaleDone = d->radialScale.settled(0.0015, 0.025);
    if (scaleDone) {
        d->radialScale.snap(d->radialScale.target);
    }

    gtk_widget_queue_draw(widget);
    if (morphDone && scaleDone) {
        d->tickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void ensureColorRingTick(ColorRingData* d) {
    if (d && d->tickId == 0 && d->area) {
        d->lastSpringUs = 0;
        d->tickId = gtk_widget_add_tick_callback(d->area, onColorRingTick, d, nullptr);
    }
}

bool isColorRingAnimEnabled() {
    gboolean animEnabled = TRUE;
    if (GtkSettings* gs = gtk_settings_get_default()) {
        g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
    }
    return animEnabled != FALSE;
}

gboolean onColorWheelDraw(GtkWidget* w, cairo_t* cr, gpointer ptr) {
    auto* d = static_cast<ColorRingData*>(ptr);
    const int width = gtk_widget_get_allocated_width(w);
    const int height = gtk_widget_get_allocated_height(w);
    const double cx = width * 0.5;
    const double cy = height * 0.5;

    const double rScale = std::clamp(d->radialScale.x, 0.84, 1.15);
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_scale(cr, rScale, rScale);
    cairo_translate(cr, -cx, -cy);

    const double outerR = 10.6;
    const double ringW = 3.2;
    const double colors[6][3] = {
            {1.00, 0.86, 0.20},  // lemon yellow
            {1.00, 0.60, 0.30},  // peach orange
            {1.00, 0.47, 0.62},  // sakura pink
            {0.70, 0.57, 1.00},  // lavender
            {0.30, 0.73, 1.00},  // sky blue
            {0.28, 0.85, 0.59},  // mint green
    };
    const double inkColors[6][3] = {
            {0.84, 0.29, 0.26},  // vermilion
            {0.92, 0.63, 0.16},  // amber
            {0.91, 0.80, 0.24},  // gold
            {0.10, 0.56, 0.42},  // pine green
            {0.16, 0.37, 0.81},  // indigo
            {0.51, 0.31, 0.71},  // violet
    };
    const double m = std::clamp(d->shapeMorph, 0.0, 1.0);
    cairo_set_line_width(cr, ringW);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
    const double seg = (2.0 * M_PI) / 6.0;
    for (int i = 0; i < 6; ++i) {
        const double a0 = -M_PI * 0.5 + i * seg - 0.02;
        const double a1 = a0 + seg + 0.04;
        cairo_set_source_rgb(cr, inkColors[i][0] + (colors[i][0] - inkColors[i][0]) * m,
                             inkColors[i][1] + (colors[i][1] - inkColors[i][1]) * m,
                             inkColors[i][2] + (colors[i][2] - inkColors[i][2]) * m);
        cairo_arc(cr, cx, cy, outerR, a0, a1);
        cairo_stroke(cr);
    }

    // Center active indicator smoothly morphs between circle (pen) and rounded rect (highlighter)
    GtkWidget* toplevel = gtk_widget_get_toplevel(w);
    const bool dark = toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");
    const double lum = d->currentColor.getRelativeLuminance();

    const double cw = 10.4 + (11.6 - 10.4) * m;
    const double ch = 10.4 + (8.6 - 10.4) * m;
    const double crd = 5.2 + (2.6 - 5.2) * m;
    drawRingCenterShape(cr, cx, cy, cw, ch, crd);
    cairo_set_source_rgb(cr, d->currentColor.red / 255.0, d->currentColor.green / 255.0,
                         d->currentColor.blue / 255.0);
    cairo_fill_preserve(cr);
    if (dark && lum < 0.08) {
        cairo_set_source_rgba(cr, 0.89, 0.92, 0.97, 0.65);
        cairo_set_line_width(cr, 1.15);
    } else if (!dark && lum > 0.75) {
        cairo_set_source_rgba(cr, 0.25, 0.32, 0.42, 0.42);
        cairo_set_line_width(cr, 1.0);
    } else {
        cairo_set_source_rgba(cr, 0.067, 0.094, 0.153, 0.22);
        cairo_set_line_width(cr, 0.8);
    }
    cairo_stroke(cr);

    // Outer selection highlight ring when using a custom/non-primary color
    bool isPresetSix = false;
    for (int i = 0; i < 6; ++i) {
        const auto& pc = (m > 0.5) ? colors[i] : inkColors[i];
        const double dr = std::abs(d->currentColor.red / 255.0 - pc[0]);
        const double dg = std::abs(d->currentColor.green / 255.0 - pc[1]);
        const double db = std::abs(d->currentColor.blue / 255.0 - pc[2]);
        if (dr < 0.08 && dg < 0.08 && db < 0.08) {
            isPresetSix = true;
            break;
        }
    }
    if (!isPresetSix && !(d->currentColor == Color(0xFF222F40U) && m <= 0.5)) {
        cairo_arc(cr, cx, cy, outerR + ringW * 0.72 + 1.2, 0.0, 2.0 * M_PI);
        cairo_set_source_rgba(cr, dark ? 0x99 / 255.0 : 0x29 / 255.0, dark ? 0xBC / 255.0 : 0x5F / 255.0,
                             dark ? 1.0 : 0xCF / 255.0, 0.88);
        cairo_set_line_width(cr, 1.6);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
    return FALSE;
}

GtkWidget* createColorWheelWidget(GAction* action, Color initialColor) {
    GtkWidget* area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, RING_WIDGET_SIZE, RING_WIDGET_SIZE);

    auto* data = new ColorRingData{area, action, initialColor, g_globalRingHighlighter ? 1.0 : 0.0,
                                   g_globalRingHighlighter ? 1.0 : 0.0, g_globalRingHighlighter ? 1.0 : 0.0,
                                   false, 0, {1.0, 0.0, 1.0}, false, 0, 0};
    g_colorRings.push_back(data);

    g_signal_connect_data(
            area, "draw", G_CALLBACK(onColorWheelDraw), data,
            [](gpointer ptr, GClosure*) {
                auto* d = static_cast<ColorRingData*>(ptr);
                if (d->tickId != 0) {
                    if (d->area && GTK_IS_WIDGET(d->area) && !gtk_widget_in_destruction(d->area)) {
                        gtk_widget_remove_tick_callback(d->area, d->tickId);
                    }
                    d->tickId = 0;
                }
                g_colorRings.erase(std::remove(g_colorRings.begin(), g_colorRings.end(), d), g_colorRings.end());
                delete d;
            },
            GConnectFlags(0));

    g_signal_connect_object(action, "notify::state", G_CALLBACK(+[](GObject* a, GParamSpec*, gpointer areaPtr) {
                                GtkWidget* w = GTK_WIDGET(areaPtr);
                                auto* d = static_cast<ColorRingData*>(g_object_get_data(G_OBJECT(w), "ring-data"));
                                if (!d) {
                                    return;
                                }
                                xoj::util::GVariantSPtr state(g_action_get_state(G_ACTION(a)), xoj::util::adopt);
                                d->currentColor = getGVariantValue<Color>(state.get());
                                gtk_widget_queue_draw(w);
                            }),
                            area, GConnectFlags(0));
    g_object_set_data(G_OBJECT(area), "ring-data", data);
    gtk_widget_show(area);
    return area;
}
}  // namespace

void ColorSelectorToolItem::setGlobalHighlighterMode(bool isHighlighter, bool animate) {
    g_globalRingHighlighter = isHighlighter;
    gboolean animEnabled = animate ? TRUE : FALSE;
    if (animEnabled) {
        if (GtkSettings* gs = gtk_settings_get_default()) {
            g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
        }
    }
    const double target = isHighlighter ? 1.0 : 0.0;
    for (auto* d: g_colorRings) {
        if (!d || !d->area) {
            continue;
        }
        if (!animEnabled) {
            if (d->tickId != 0) {
                if (GTK_IS_WIDGET(d->area) && !gtk_widget_in_destruction(d->area)) {
                    gtk_widget_remove_tick_callback(d->area, d->tickId);
                }
                d->tickId = 0;
            }
            d->shapeMorph = target;
            d->fromShape = target;
            d->targetShape = target;
            d->morphActive = false;
            d->radialScale.snap(1.0);
            gtk_widget_queue_draw(d->area);
        } else {
            d->fromShape = d->shapeMorph;
            d->targetShape = target;
            d->morphActive = true;
            d->morphStartUs = g_get_monotonic_time();
            d->radialScale.retarget(1.0);
            d->radialScale.impulse(1.9, 7.0);
            ensureColorRingTick(d);
        }
    }
}

ColorSelectorToolItem::ColorSelectorToolItem(ActionDatabase& db):
        AbstractToolItem("COLOR_SELECT", Category::COLORS), gAction(db.getAction(Action::TOOL_COLOR)) {}

auto ColorSelectorToolItem::createItem(bool) -> xoj::util::WidgetSPtr {
    GtkWidget* btn = gtk_button_new();
    gtk_widget_set_can_focus(btn, false);  // todo(gtk4) not necessary anymore
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "modern-color-swatch");
    xoj::util::GVariantSPtr v(g_action_get_state(G_ACTION(gAction.get())), xoj::util::adopt);
    Color initialColor = getGVariantValue<Color>(v.get());
    GtkWidget* wheelArea = createColorWheelWidget(G_ACTION(gAction.get()), initialColor);
    gtk_button_set_child(GTK_BUTTON(btn), wheelArea);
    gtk_widget_add_events(btn, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_LEAVE_NOTIFY_MASK);
    g_signal_connect_object(
            btn, "button-press-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventButton* ev, gpointer areaPtr) -> gboolean {
                if (!ev || ev->button != 1) return FALSE;
                auto* d = static_cast<ColorRingData*>(g_object_get_data(G_OBJECT(areaPtr), "ring-data"));
                if (!d || !isColorRingAnimEnabled()) return FALSE;
                d->pressed = true;
                d->radialScale.retarget(0.91);
                ensureColorRingTick(d);
                return FALSE;
            }),
            wheelArea, GConnectFlags(0));
    g_signal_connect_object(
            btn, "button-release-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventButton* ev, gpointer areaPtr) -> gboolean {
                if (!ev || ev->button != 1) return FALSE;
                auto* d = static_cast<ColorRingData*>(g_object_get_data(G_OBJECT(areaPtr), "ring-data"));
                if (!d) return FALSE;
                const bool wasPressed = d->pressed;
                d->pressed = false;
                if (!isColorRingAnimEnabled()) {
                    d->radialScale.snap(1.0);
                    gtk_widget_queue_draw(d->area);
                    return FALSE;
                }
                d->radialScale.retarget(1.0);
                if (wasPressed) {
                    d->radialScale.impulse(2.1, 7.5);
                }
                ensureColorRingTick(d);
                return FALSE;
            }),
            wheelArea, GConnectFlags(0));
    g_signal_connect_object(
            btn, "leave-notify-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventCrossing*, gpointer areaPtr) -> gboolean {
                auto* d = static_cast<ColorRingData*>(g_object_get_data(G_OBJECT(areaPtr), "ring-data"));
                if (!d || !d->pressed) return FALSE;
                d->pressed = false;
                if (!isColorRingAnimEnabled()) {
                    d->radialScale.snap(1.0);
                    gtk_widget_queue_draw(d->area);
                    return FALSE;
                }
                d->radialScale.retarget(1.0);
                ensureColorRingTick(d);
                return FALSE;
            }),
            wheelArea, GConnectFlags(0));

    gtk_widget_set_tooltip_text(btn, this->getToolDisplayName().c_str());
    gtk_widget_set_sensitive(btn, g_action_get_enabled(G_ACTION(gAction.get())));
    gtk_actionable_set_action_name(GTK_ACTIONABLE(btn),
                                   (std::string("win.") + Action_toString(Action::SELECT_COLOR)).c_str());

    // Make a proxy for GtkToolbar
    GtkToolItem* it = gtk_tool_item_new();
    gtk_container_add(GTK_CONTAINER(it), btn);
    /// Makes a proxy item for the toolbar's overflow menu
    auto createProxy = [&]() {
        constexpr int PROXY_ICON_SIZE = 20;
        GtkWidget* proxy = gtk_menu_item_new();
        auto* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_container_add(GTK_CONTAINER(proxy), box);
        gtk_box_append(GTK_BOX(box), ColorIcon::newGtkImage(Colors::gray, PROXY_ICON_SIZE, true));
        gtk_box_append(GTK_BOX(box), gtk_label_new(getToolDisplayName().c_str()));
        gtk_actionable_set_action_name(GTK_ACTIONABLE(proxy),
                                       (std::string("win.") + Action_toString(Action::SELECT_COLOR)).c_str());
        xoj::util::gtk::fixActionableInitialSensitivity(GTK_ACTIONABLE(proxy));
        return proxy;
    };
    gtk_tool_item_set_proxy_menu_item(it, "", createProxy());
    return xoj::util::WidgetSPtr(GTK_WIDGET(it), xoj::util::adopt);
}

auto ColorSelectorToolItem::getToolDisplayName() const -> std::string { return _("Select color"); }

auto ColorSelectorToolItem::getNewToolIcon() const -> GtkWidget* {
    return ColorIcon::newGtkImage(Colors::gray, 24, true);
}
