#include "ColorToolItem.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "enums/Action.enum.h"
#include "gui/toolbarMenubar/icon/ColorIcon.h"
#include "util/GtkUtil.h"
#include "util/gtk4_helper.h"

namespace {
constexpr double SWATCH_SIZE = 34.0;
constexpr double SWATCH_STIFFNESS = 20.0;

struct SwatchAnimState {
    GtkWidget* area = nullptr;
    GtkToggleButton* btn = nullptr;
    Color color{};
    std::optional<Color> secondaryColor;
    double activeProgress = 0.0;
    double hoverProgress = 0.0;
    double rippleProgress = 1.0;
    bool wasActive = false;
    gint64 lastTimeUs = 0;
    guint tickId = 0;
    bool hovered = false;
};

void startSwatchTick(SwatchAnimState* st);

gboolean onSwatchTick(GtkWidget* widget, GdkFrameClock*, gpointer userData) {
    auto* st = static_cast<SwatchAnimState*>(userData);
    const gint64 now = g_get_monotonic_time();
    double dt = static_cast<double>(now - st->lastTimeUs) / 1000000.0;
    st->lastTimeUs = now;
    dt = std::clamp(dt, 0.001, 0.05);

    const double factor = 1.0 - std::exp(-dt * SWATCH_STIFFNESS);
    const double targetActive = (st->btn && gtk_toggle_button_get_active(st->btn)) ? 1.0 : 0.0;
    const double targetHover = st->hovered ? 1.0 : 0.0;

    st->activeProgress += (targetActive - st->activeProgress) * factor;
    st->hoverProgress += (targetHover - st->hoverProgress) * factor;
    if (st->rippleProgress < 1.0) {
        st->rippleProgress = std::min(1.0, st->rippleProgress + dt / 0.30);
    }

    gtk_widget_queue_draw(widget);

    if (std::abs(targetActive - st->activeProgress) < 0.01 && std::abs(targetHover - st->hoverProgress) < 0.01 &&
        st->rippleProgress >= 1.0) {
        st->activeProgress = targetActive;
        st->hoverProgress = targetHover;
        st->rippleProgress = 1.0;
        st->tickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void startSwatchTick(SwatchAnimState* st) {
    if (st->tickId == 0 && st->area) {
        st->lastTimeUs = g_get_monotonic_time();
        st->tickId = gtk_widget_add_tick_callback(st->area, onSwatchTick, st, nullptr);
    }
}

gboolean onSwatchDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* st = static_cast<SwatchAnimState*>(userData);
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);

    const double cx = w * 0.5;
    const double cy = h * 0.5;

    const double r = st->color.red / 255.0;
    const double g = st->color.green / 255.0;
    const double b = st->color.blue / 255.0;

    const double minDim = static_cast<double>(std::min(w, h));
    const double baseDotRadius = std::clamp(minDim * 0.35, 8.5, 12.5);
    double dotRadius = baseDotRadius;
    if (st->rippleProgress < 1.0) {
        // Subtle under-damped spring pulse on ink selection
        const double pulse = std::sin(st->rippleProgress * M_PI) * (1.0 - st->rippleProgress * 0.4);
        dotRadius *= (1.0 + 0.11 * pulse);
    }

    GtkWidget* toplevel = gtk_widget_get_toplevel(widget);
    const bool dark =
            toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");

    // Delicate expanding ink halo ripple
    if (st->rippleProgress < 1.0) {
        const double inv = 1.0 - st->rippleProgress;
        cairo_arc(cr, cx, cy, baseDotRadius + 2.5 + st->rippleProgress * 9.5, 0.0, 2.0 * M_PI);
        cairo_set_source_rgba(cr, r, g, b, 0.42 * inv * inv);
        cairo_set_line_width(cr, std::max(0.6, 2.2 * inv));
        cairo_stroke(cr);
    }

    // Restrained high-contrast double-ring selection for light & dark toolbars
    const double lum = st->color.getRelativeLuminance();
    if (st->activeProgress > 0.02) {
        // Inner background gap ring (keeps dark ink swatches cleanly detached from outer ring)
        cairo_arc(cr, cx, cy, baseDotRadius + 1.8, 0.0, 2.0 * M_PI);
        if (dark) {
            cairo_set_source_rgba(cr, 0.141, 0.161, 0.200, st->activeProgress);  // #242933
        } else {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, st->activeProgress);
        }
        cairo_set_line_width(cr, 2.4);
        cairo_stroke(cr);

        cairo_arc(cr, cx, cy, baseDotRadius + 3.9, 0.0, 2.0 * M_PI);
        if (dark && lum < 0.28) {
            cairo_set_source_rgba(cr, 0.796, 0.835, 0.882, st->activeProgress);  // #CBD5E1 high-contrast ring
        } else if (!dark && lum > 0.78) {
            cairo_set_source_rgba(cr, 0.200, 0.255, 0.333, st->activeProgress);  // #334155
        } else {
            cairo_set_source_rgba(cr, r, g, b, st->activeProgress);
        }
        cairo_set_line_width(cr, 2.1);
        cairo_stroke(cr);
    } else if (st->hoverProgress > 0.02) {
        cairo_arc(cr, cx, cy, baseDotRadius + 3.4, 0.0, 2.0 * M_PI);
        if (dark && lum < 0.25) {
            cairo_set_source_rgba(cr, 0.796, 0.835, 0.882, 0.34 * st->hoverProgress);
        } else {
            cairo_set_source_rgba(cr, r, g, b, 0.28 * st->hoverProgress);
        }
        cairo_set_line_width(cr, 1.8);
        cairo_stroke(cr);
    }

    // Main solid ink swatch dot
    cairo_arc(cr, cx, cy, dotRadius, 0.0, 2.0 * M_PI);
    cairo_set_source_rgb(cr, r, g, b);
    cairo_fill_preserve(cr);

    // Subtle crisp edge so dark ink on dark bar (#222F40 on #242933) and white ink on light bar stay distinct
    if (dark && lum < 0.20) {
        cairo_set_source_rgba(cr, 0.796, 0.835, 0.882, 0.46);
        cairo_set_line_width(cr, 1.2);
    } else if (lum > 0.72) {
        cairo_set_source_rgba(cr, 0.067, 0.094, 0.153, 0.24);
        cairo_set_line_width(cr, 1.0);
    } else {
        cairo_set_source_rgba(cr, 0.067, 0.094, 0.153, 0.12);
        cairo_set_line_width(cr, 1.0);
    }
    cairo_stroke(cr);

    // Recolor secondary indicator dot if active
    if (st->secondaryColor) {
        const auto& sc = *st->secondaryColor;
        cairo_arc(cr, cx + dotRadius * 0.58, cy + dotRadius * 0.58, 3.0, 0.0, 2.0 * M_PI);
        cairo_set_source_rgb(cr, sc.red / 255.0, sc.green / 255.0, sc.blue / 255.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.85);
        cairo_set_line_width(cr, 0.9);
        cairo_stroke(cr);
    }

    return FALSE;
}

GtkWidget* createAnimatedSwatchWidget(GtkToggleButton* btn, Color color, std::optional<Color> secondaryColor) {
    GtkWidget* area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, static_cast<int>(SWATCH_SIZE), static_cast<int>(SWATCH_SIZE));

    auto* st = new SwatchAnimState();
    st->area = area;
    st->btn = btn;
    st->color = color;
    st->secondaryColor = secondaryColor;
    st->activeProgress = gtk_toggle_button_get_active(btn) ? 1.0 : 0.0;
    st->wasActive = gtk_toggle_button_get_active(btn);

    gtk_widget_add_events(GTK_WIDGET(btn), GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);

    g_signal_connect(area, "draw", G_CALLBACK(onSwatchDraw), st);
    g_signal_connect(btn, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
                         auto* s = static_cast<SwatchAnimState*>(data);
                         const bool nowActive = gtk_toggle_button_get_active(b);
                         gboolean animEnabled = TRUE;
                         if (GtkSettings* gs = gtk_settings_get_default()) {
                             g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
                         }
                         if (nowActive && !s->wasActive && animEnabled) {
                             s->rippleProgress = 0.0;
                         } else {
                             s->rippleProgress = 1.0;
                         }
                         s->wasActive = nowActive;
                         if (!animEnabled) {
                             s->activeProgress = nowActive ? 1.0 : 0.0;
                             gtk_widget_queue_draw(s->area);
                         } else {
                             startSwatchTick(s);
                         }
                     }),
                     st);
    g_signal_connect(btn, "enter-notify-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventCrossing*, gpointer data) -> gboolean {
                         auto* s = static_cast<SwatchAnimState*>(data);
                         s->hovered = true;
                         startSwatchTick(s);
                         return FALSE;
                     }),
                     st);
    g_signal_connect(btn, "leave-notify-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventCrossing*, gpointer data) -> gboolean {
                         auto* s = static_cast<SwatchAnimState*>(data);
                         s->hovered = false;
                         startSwatchTick(s);
                         return FALSE;
                     }),
                     st);
    g_object_set_data_full(G_OBJECT(area), "swatch-anim-state", st, [](gpointer data) {
        auto* s = static_cast<SwatchAnimState*>(data);
        if (s->tickId != 0 && s->area) {
            gtk_widget_remove_tick_callback(s->area, s->tickId);
            s->tickId = 0;
        }
        delete s;
    });

    gtk_widget_show(area);
    return area;
}
}  // namespace

ColorToolItem::ColorToolItem(NamedColor namedColor, const std::optional<Recolor>& recolor):
        AbstractToolItem(std::string("COLOR(") + std::to_string(namedColor.getIndex()) + ")", Category::COLORS),
        namedColor(std::move(namedColor)),
        target(xoj::util::makeGVariantSPtr(this->namedColor.getColor())) {
    if (recolor) {
        secondaryColor = std::make_optional(recolor->convertColor(namedColor.getColor()));
    } else {
        secondaryColor = std::nullopt;
    }
}

ColorToolItem::~ColorToolItem() = default;

auto ColorToolItem::getColor() const -> Color { return this->namedColor.getColor(); }

auto ColorToolItem::createItem(bool) -> xoj::util::WidgetSPtr {
    auto* btn = gtk_toggle_button_new();
    gtk_widget_set_can_focus(btn, false);
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "modern-color-swatch");
    auto actionName = std::string("win.") + Action_toString(Action::TOOL_COLOR);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(btn), actionName.data());
    gtk_actionable_set_action_target_value(GTK_ACTIONABLE(btn), target.get());
    xoj::util::gtk::setToggleButtonUnreleasable(GTK_TOGGLE_BUTTON(btn));

    gtk_widget_set_tooltip_text(btn, this->namedColor.getName().c_str());
    gtk_button_set_child(GTK_BUTTON(btn),
                         createAnimatedSwatchWidget(GTK_TOGGLE_BUTTON(btn), this->namedColor.getColor(),
                                                    this->secondaryColor));

    GtkToolItem* it = gtk_tool_item_new();
    gtk_container_add(GTK_CONTAINER(it), btn);
    auto createProxy = [this]() {
        GtkWidget* proxy = gtk_check_menu_item_new();
        gtk_check_menu_item_set_draw_as_radio(GTK_CHECK_MENU_ITEM(proxy), true);

        auto* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_container_add(GTK_CONTAINER(proxy), box);
        gtk_box_append(GTK_BOX(box), getNewToolIcon());
        gtk_box_append(GTK_BOX(box), gtk_label_new(getToolDisplayName().c_str()));

        gtk_actionable_set_action_name(GTK_ACTIONABLE(proxy),
                                       (std::string("win.") + Action_toString(Action::TOOL_COLOR)).c_str());
        if (target) {
            gtk_actionable_set_action_target_value(GTK_ACTIONABLE(proxy), target.get());
        }
        xoj::util::gtk::fixActionableInitialSensitivity(GTK_ACTIONABLE(proxy));
        return proxy;
    };
    gtk_tool_item_set_proxy_menu_item(it, "", createProxy());
    return xoj::util::WidgetSPtr(GTK_WIDGET(it), xoj::util::adopt);
}

auto ColorToolItem::getToolDisplayName() const -> std::string { return this->namedColor.getName(); }

auto ColorToolItem::getNewToolIcon() const -> GtkWidget* {
    return ColorIcon::newGtkImage(this->namedColor.getColor(), 16, true, this->secondaryColor);
}

void ColorToolItem::updateColor(const Palette& palette) { namedColor = palette.getColorAt(namedColor.getIndex()); }

void ColorToolItem::updateSecondaryColor(const std::optional<Recolor>& recolor) {
    if (recolor) {
        secondaryColor = std::make_optional(recolor->convertColor(namedColor.getColor()));
    } else {
        secondaryColor = std::nullopt;
    }
}
