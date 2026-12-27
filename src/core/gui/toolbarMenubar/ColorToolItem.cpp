#include "ColorToolItem.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <utility>

#include "control/ToolHandler.h"
#include "enums/Action.enum.h"
#include "gui/StudioSpring.h"
#include "gui/toolbarMenubar/icon/ColorIcon.h"
#include "util/GtkUtil.h"
#include "util/gtk4_helper.h"

namespace {
constexpr double SWATCH_STIFFNESS = 22.0;
constexpr gint64 MORPH_DURATION_US = 150000;  // 150ms palette switch transition

double lerpD(double a, double b, double t) { return a + (b - a) * t; }

Color lerpColor(Color a, Color b, double t) {
    auto ch = [t](uint8_t x, uint8_t y) -> uint8_t {
        return static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(x + (y - x) * t)), 0, 255));
    };
    return Color(ch(a.red, b.red), ch(a.green, b.green), ch(a.blue, b.blue), 0xFFU);
}

void drawRoundedBox(cairo_t* cr, double cx, double cy, double w, double h, double r) {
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

struct SwatchAnimState {
    GtkWidget* area = nullptr;
    GtkToggleButton* btn = nullptr;
    Color displayColor{};
    Color fromColor{};
    Color targetColor{};
    double shapeMorph = 0.0;      // 0 = circle (pen), 1 = rounded rect (highlighter)
    double fromShape = 0.0;
    double targetShape = 0.0;
    double morphProgress = 1.0;
    gint64 morphStartUs = 0;

    std::optional<Color> secondaryColor;
    double activeProgress = 0.0;
    double hoverProgress = 0.0;
    double rippleProgress = 1.0;
    StudioSpring::State scaleSpring{1.0, 0.0, 1.0};
    StudioSpring::State morphSpring{0.0, 0.0, 0.0};
    bool pressed = false;
    bool wasActive = false;
    gint64 lastTimeUs = 0;
    guint tickId = 0;
    bool hovered = false;
};

void startSwatchTick(SwatchAnimState* st);

gboolean onSwatchTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData) {
    auto* st = static_cast<SwatchAnimState*>(userData);
    const double dt = StudioSpring::computeDt(st->lastTimeUs, clock);
    if (dt <= 0.0) {
        return G_SOURCE_CONTINUE;
    }

    const double factor = 1.0 - std::exp(-dt * SWATCH_STIFFNESS);
    const double targetActive = (st->btn && gtk_toggle_button_get_active(st->btn)) ? 1.0 : 0.0;
    const double targetHover = st->hovered ? 1.0 : 0.0;

    st->activeProgress += (targetActive - st->activeProgress) * factor;
    st->hoverProgress += (targetHover - st->hoverProgress) * factor;
    if (st->rippleProgress < 1.0) {
        st->rippleProgress = std::min(1.0, st->rippleProgress + dt / 0.16);
    }

    st->scaleSpring.step(dt, st->pressed ? StudioSpring::Settle : StudioSpring::Pop);
    st->morphSpring.step(dt, StudioSpring::Glide);
    st->shapeMorph = std::clamp(st->morphSpring.x, 0.0, 1.0);

    bool morphDone = st->morphSpring.settled(0.002, 0.03);
    if (st->morphProgress < 1.0) {
        const gint64 now = StudioSpring::frameTimeUs(clock);
        const double rawT = std::clamp(static_cast<double>(now - st->morphStartUs) / MORPH_DURATION_US, 0.0, 1.0);
        const double inv = 1.0 - rawT;
        const double ease = 1.0 - inv * inv * inv;
        st->morphProgress = rawT;
        st->displayColor = lerpColor(st->fromColor, st->targetColor, ease);
        if (rawT >= 1.0) {
            st->displayColor = st->targetColor;
        } else {
            morphDone = false;
        }
    }
    if (morphDone) {
        st->morphSpring.snap(st->morphSpring.target);
        st->shapeMorph = st->morphSpring.target;
    }

    const bool scaleDone = st->scaleSpring.settled(0.0015, 0.025);
    if (scaleDone) {
        st->scaleSpring.snap(st->scaleSpring.target);
    }

    gtk_widget_queue_draw(widget);

    if (morphDone && scaleDone && std::abs(targetActive - st->activeProgress) < 0.01 &&
        std::abs(targetHover - st->hoverProgress) < 0.01 && st->rippleProgress >= 1.0) {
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
        st->lastTimeUs = 0;
        st->tickId = gtk_widget_add_tick_callback(st->area, onSwatchTick, st, nullptr);
    }
}

gboolean onSwatchDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* st = static_cast<SwatchAnimState*>(userData);
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);

    const double cx = w * 0.5;
    const double cy = h * 0.5;

    const Color col = st->displayColor;
    const double r = col.red / 255.0;
    const double g = col.green / 255.0;
    const double b = col.blue / 255.0;

    const double minDim = static_cast<double>(std::min(w, h));
    const double baseDotR = std::clamp(minDim * 0.32, 6.2, 11.8);
    double scale = std::clamp(st->scaleSpring.x, 0.78, 1.18);
    if (st->morphProgress < 1.0) {
        // Gentle dip-scale during 150ms pen <-> highlighter palette morph
        scale *= (1.0 - 0.07 * std::sin(st->morphProgress * M_PI));
    }

    const double m = std::clamp(st->shapeMorph, 0.0, 1.0);
    const double baseW = lerpD(baseDotR * 2.0, std::min(static_cast<double>(w) - 10.0, 23.0), m);
    const double baseH = lerpD(baseDotR * 2.0, std::min(static_cast<double>(h) - 12.0, 17.6), m);
    const double baseRad = lerpD(baseDotR, 5.6, m);

    const double curW = baseW * scale;
    const double curH = baseH * scale;
    const double curRad = baseRad * scale;

    GtkWidget* toplevel = gtk_widget_get_toplevel(widget);
    const bool dark = toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");

    // Delicate expanding ink halo ripple
    if (st->rippleProgress < 1.0) {
        const double inv = 1.0 - st->rippleProgress;
        const double spread = 4.5 + st->rippleProgress * 15.0;
        drawRoundedBox(cr, cx, cy, baseW + spread, baseH + spread, baseRad + spread * 0.5);
        cairo_set_source_rgba(cr, r, g, b, 0.42 * inv * inv);
        cairo_set_line_width(cr, std::max(0.6, 2.1 * inv));
        cairo_stroke(cr);
    }

    // Restrained high-contrast double-ring selection matching circle or rounded-rect shape
    const double lum = col.getRelativeLuminance();
    if (st->activeProgress > 0.02) {
        drawRoundedBox(cr, cx, cy, baseW + 3.8, baseH + 3.8, baseRad + 1.9);
        if (dark) {
            cairo_set_source_rgba(cr, 0.141, 0.161, 0.200, st->activeProgress);
        } else {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, st->activeProgress);
        }
        cairo_set_line_width(cr, 2.4);
        cairo_stroke(cr);

        drawRoundedBox(cr, cx, cy, baseW + 8.0, baseH + 8.0, baseRad + 4.0);
        if (dark && lum < 0.28) {
            cairo_set_source_rgba(cr, 0.796, 0.835, 0.882, st->activeProgress);
        } else if (!dark && lum > 0.78) {
            // Darker outline ring so bright lemon yellow stays unmistakable on white toolbars
            cairo_set_source_rgba(cr, r * 0.72, g * 0.62, b * 0.45, st->activeProgress * 0.92);
        } else {
            cairo_set_source_rgba(cr, r, g, b, st->activeProgress);
        }
        cairo_set_line_width(cr, 2.1);
        cairo_stroke(cr);
    } else if (st->hoverProgress > 0.02) {
        drawRoundedBox(cr, cx, cy, baseW + 6.8, baseH + 6.8, baseRad + 3.4);
        if (dark && lum < 0.25) {
            cairo_set_source_rgba(cr, 0.796, 0.835, 0.882, 0.34 * st->hoverProgress);
        } else if (!dark && lum > 0.78) {
            cairo_set_source_rgba(cr, r * 0.75, g * 0.66, b * 0.45, 0.42 * st->hoverProgress);
        } else {
            cairo_set_source_rgba(cr, r, g, b, 0.30 * st->hoverProgress);
        }
        cairo_set_line_width(cr, 1.8);
        cairo_stroke(cr);
    }

    // Main solid ink / highlighter swatch
    drawRoundedBox(cr, cx, cy, curW, curH, curRad);
    cairo_set_source_rgb(cr, r, g, b);
    cairo_fill_preserve(cr);

    if (dark && lum < 0.10) {
        cairo_set_source_rgba(cr, 0.89, 0.92, 0.97, 0.56);
        cairo_set_line_width(cr, 1.25);
    } else if (lum > 0.72) {
        cairo_set_source_rgba(cr, 0.067, 0.094, 0.153, 0.26);
        cairo_set_line_width(cr, 1.0);
    } else {
        cairo_set_source_rgba(cr, 0.067, 0.094, 0.153, 0.12);
        cairo_set_line_width(cr, 1.0);
    }
    cairo_stroke(cr);

    if (st->secondaryColor && m < 0.5) {
        const auto& sc = *st->secondaryColor;
        cairo_arc(cr, cx + curW * 0.29, cy + curH * 0.29, 3.0, 0.0, 2.0 * M_PI);
        cairo_set_source_rgb(cr, sc.red / 255.0, sc.green / 255.0, sc.blue / 255.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.85);
        cairo_set_line_width(cr, 0.9);
        cairo_stroke(cr);
    }

    return FALSE;
}

GtkWidget* createAnimatedSwatchWidget(GtkToggleButton* btn, Color color, bool isHighlighter,
                                      std::optional<Color> secondaryColor) {
    GtkWidget* area = gtk_drawing_area_new();
    // Safe floor preventing 0x0 collapse in legacy/customize grids while staying below .pill-size-sm responsive targets
    gtk_widget_set_size_request(area, 20, 20);

    auto* st = new SwatchAnimState();
    st->area = area;
    st->btn = btn;
    st->displayColor = color;
    st->fromColor = color;
    st->targetColor = color;
    st->shapeMorph = isHighlighter ? 1.0 : 0.0;
    st->fromShape = st->shapeMorph;
    st->targetShape = st->shapeMorph;
    st->morphSpring.snap(st->shapeMorph);
    st->scaleSpring.snap(1.0);
    st->secondaryColor = secondaryColor;
    st->activeProgress = gtk_toggle_button_get_active(btn) ? 1.0 : 0.0;
    st->wasActive = gtk_toggle_button_get_active(btn);

    gtk_widget_add_events(GTK_WIDGET(btn),
                          GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK);

    g_object_set_data_full(G_OBJECT(area), "swatch-anim-state", st, [](gpointer data) {
        auto* s = static_cast<SwatchAnimState*>(data);
        if (s->tickId != 0) {
            if (s->area && GTK_IS_WIDGET(s->area) && !gtk_widget_in_destruction(s->area)) {
                gtk_widget_remove_tick_callback(s->area, s->tickId);
            }
            s->tickId = 0;
        }
        delete s;
    });

    g_signal_connect(area, "draw", G_CALLBACK(onSwatchDraw), st);
    g_signal_connect_object(
            btn, "button-press-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventButton* ev, gpointer areaPtr) -> gboolean {
                if (!ev || ev->button != 1) return FALSE;
                auto* s = static_cast<SwatchAnimState*>(g_object_get_data(G_OBJECT(areaPtr), "swatch-anim-state"));
                gboolean animEnabled = TRUE;
                if (GtkSettings* gs = gtk_settings_get_default()) {
                    g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
                }
                if (!s || !animEnabled) return FALSE;
                s->pressed = true;
                s->scaleSpring.retarget(0.85);
                startSwatchTick(s);
                return FALSE;
            }),
            area, GConnectFlags(0));
    g_signal_connect_object(
            btn, "button-release-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventButton* ev, gpointer areaPtr) -> gboolean {
                if (!ev || ev->button != 1) return FALSE;
                auto* s = static_cast<SwatchAnimState*>(g_object_get_data(G_OBJECT(areaPtr), "swatch-anim-state"));
                if (!s) return FALSE;
                const bool wasPressed = s->pressed;
                s->pressed = false;
                gboolean animEnabled = TRUE;
                if (GtkSettings* gs = gtk_settings_get_default()) {
                    g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
                }
                if (!animEnabled) {
                    s->scaleSpring.snap(1.0);
                    if (s->area) gtk_widget_queue_draw(s->area);
                    return FALSE;
                }
                s->scaleSpring.retarget(1.0);
                if (wasPressed) {
                    s->scaleSpring.impulse(2.8, 10.0);
                }
                startSwatchTick(s);
                return FALSE;
            }),
            area, GConnectFlags(0));
    g_signal_connect_object(
            btn, "toggled",
            G_CALLBACK(+[](GtkToggleButton* b, gpointer areaPtr) {
                auto* s = static_cast<SwatchAnimState*>(g_object_get_data(G_OBJECT(areaPtr), "swatch-anim-state"));
                if (!s) return;
                const bool nowActive = gtk_toggle_button_get_active(b);
                gboolean animEnabled = TRUE;
                if (GtkSettings* gs = gtk_settings_get_default()) {
                    g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
                }
                if (nowActive && !s->wasActive && animEnabled) {
                    s->rippleProgress = 0.0;
                    s->scaleSpring.retarget(1.0);
                    s->scaleSpring.impulse(2.8, 10.0);
                } else {
                    s->rippleProgress = 1.0;
                }
                s->wasActive = nowActive;
                if (!animEnabled) {
                    s->activeProgress = nowActive ? 1.0 : 0.0;
                    s->scaleSpring.snap(1.0);
                    if (s->area) gtk_widget_queue_draw(s->area);
                } else {
                    startSwatchTick(s);
                }
            }),
            area, GConnectFlags(0));
    g_signal_connect_object(
            btn, "enter-notify-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventCrossing*, gpointer areaPtr) -> gboolean {
                auto* s = static_cast<SwatchAnimState*>(g_object_get_data(G_OBJECT(areaPtr), "swatch-anim-state"));
                if (!s) return FALSE;
                s->hovered = true;
                gboolean animEnabled = TRUE;
                if (GtkSettings* gs = gtk_settings_get_default()) {
                    g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
                }
                if (!animEnabled) {
                    s->hoverProgress = 1.0;
                    if (s->area) gtk_widget_queue_draw(s->area);
                } else {
                    startSwatchTick(s);
                }
                return FALSE;
            }),
            area, GConnectFlags(0));
    g_signal_connect_object(
            btn, "leave-notify-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventCrossing*, gpointer areaPtr) -> gboolean {
                auto* s = static_cast<SwatchAnimState*>(g_object_get_data(G_OBJECT(areaPtr), "swatch-anim-state"));
                if (!s) return FALSE;
                s->hovered = false;
                s->pressed = false;
                gboolean animEnabled = TRUE;
                if (GtkSettings* gs = gtk_settings_get_default()) {
                    g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
                }
                if (!animEnabled) {
                    s->hoverProgress = 0.0;
                    s->scaleSpring.snap(1.0);
                    if (s->area) gtk_widget_queue_draw(s->area);
                } else {
                    s->scaleSpring.retarget(1.0);
                    startSwatchTick(s);
                }
                return FALSE;
            }),
            area, GConnectFlags(0));

    gtk_widget_show(area);
    return area;
}
}  // namespace

ColorToolItem::ColorToolItem(NamedColor namedColor, const std::optional<Recolor>& recolor):
        AbstractToolItem(std::string("COLOR(") + std::to_string(namedColor.getIndex()) + ")", Category::COLORS),
        namedColor(namedColor),
        inkNamedColor(std::move(namedColor)),
        target(xoj::util::makeGVariantSPtr(this->namedColor.getColor())) {
    if (recolor) {
        secondaryColor = std::make_optional(recolor->convertColor(this->namedColor.getColor()));
    } else {
        secondaryColor = std::nullopt;
    }
}

ColorToolItem::~ColorToolItem() {
    for (const auto& r: this->instances) {
        if (r.btn && G_IS_OBJECT(r.btn)) {
            g_signal_handlers_disconnect_by_data(r.btn, this);
        }
    }
    this->instances.clear();
}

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
    GtkWidget* area = createAnimatedSwatchWidget(GTK_TOGGLE_BUTTON(btn), this->namedColor.getColor(),
                                                 this->highlighterMode, this->secondaryColor);
    gtk_button_set_child(GTK_BUTTON(btn), area);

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
    GtkWidget* proxy = createProxy();
    gtk_tool_item_set_proxy_menu_item(it, "", proxy);

    this->instances.push_back(InstanceRef{btn, area, proxy});
    g_signal_connect(btn, "destroy", G_CALLBACK(+[](GtkWidget* deadBtn, gpointer selfPtr) {
                         auto* self = static_cast<ColorToolItem*>(selfPtr);
                         self->instances.erase(
                                 std::remove_if(self->instances.begin(), self->instances.end(),
                                                [deadBtn](const InstanceRef& r) { return r.btn == deadBtn; }),
                                 self->instances.end());
                     }),
                     this);

    return xoj::util::WidgetSPtr(GTK_WIDGET(it), xoj::util::adopt);
}

auto ColorToolItem::getToolDisplayName() const -> std::string { return this->namedColor.getName(); }

auto ColorToolItem::getNewToolIcon() const -> GtkWidget* {
    return ColorIcon::newGtkImage(this->namedColor.getColor(), 16, true, this->secondaryColor);
}

void ColorToolItem::setPaletteMode(bool isHighlighter, bool animate, bool flatHighlighterCap) {
    const size_t idx = this->inkNamedColor.getIndex();
    const bool useHl = isHighlighter && idx < ToolHandler::HIGHLIGHTER_SWATCHES.size();

    Color nextColor = this->inkNamedColor.getColor();
    std::string nextName = this->inkNamedColor.getName();
    if (useHl) {
        const auto& spec = ToolHandler::HIGHLIGHTER_SWATCHES[idx];
        nextColor = spec.color;
        nextName = spec.name;
    }
    nextColor.alpha = 0xFFU;

    const bool changed = (this->highlighterMode != isHighlighter) ||
                         (this->flatHighlighterCap != flatHighlighterCap) ||
                         (this->namedColor.getColor() != nextColor) || (this->namedColor.getName() != nextName);
    this->highlighterMode = isHighlighter;
    this->flatHighlighterCap = flatHighlighterCap;
    {
        NamedColor parsed(idx);
        std::istringstream iss(std::to_string(nextColor.red) + " " + std::to_string(nextColor.green) + " " +
                               std::to_string(nextColor.blue) + " " + nextName);
        if (iss >> parsed) {
            this->namedColor = std::move(parsed);
        } else {
            this->namedColor = NamedColor(nextColor);
        }
    }
    this->target = xoj::util::makeGVariantSPtr(nextColor);

    gboolean animEnabled = animate ? TRUE : FALSE;
    if (animEnabled) {
        if (GtkSettings* gs = gtk_settings_get_default()) {
            g_object_get(gs, "gtk-enable-animations", &animEnabled, nullptr);
        }
    }

    for (const auto& inst: this->instances) {
        if (inst.btn) {
            gtk_actionable_set_action_target_value(GTK_ACTIONABLE(inst.btn), this->target.get());
            gtk_widget_set_tooltip_text(inst.btn, nextName.c_str());
        }
        if (inst.proxy) {
            gtk_actionable_set_action_target_value(GTK_ACTIONABLE(inst.proxy), this->target.get());
        }
        if (inst.area) {
            auto* st = static_cast<SwatchAnimState*>(g_object_get_data(G_OBJECT(inst.area), "swatch-anim-state"));
            if (st) {
                const double targetShape = (isHighlighter && flatHighlighterCap) ? 1.0 : 0.0;
                if (!changed || !animEnabled) {
                    st->displayColor = nextColor;
                    st->fromColor = nextColor;
                    st->targetColor = nextColor;
                    st->shapeMorph = targetShape;
                    st->fromShape = targetShape;
                    st->targetShape = targetShape;
                    st->morphSpring.snap(targetShape);
                    st->scaleSpring.snap(1.0);
                    st->morphProgress = 1.0;
                    if (inst.btn) {
                        st->wasActive = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(inst.btn));
                        st->activeProgress = st->wasActive ? 1.0 : 0.0;
                    }
                    gtk_widget_queue_draw(inst.area);
                } else {
                    st->fromColor = st->displayColor;
                    st->targetColor = nextColor;
                    st->fromShape = st->shapeMorph;
                    st->targetShape = targetShape;
                    st->morphSpring.retarget(targetShape);
                    st->morphProgress = 0.0;
                    st->morphStartUs = g_get_monotonic_time();
                    startSwatchTick(st);
                }
            }
        }
    }
}

void ColorToolItem::updateColor(const Palette& palette) {
    this->inkNamedColor = palette.getColorAt(this->inkNamedColor.getIndex());
    if (!this->highlighterMode) {
        setPaletteMode(false, false);
    }
}

void ColorToolItem::updateSecondaryColor(const std::optional<Recolor>& recolor) {
    if (recolor) {
        secondaryColor = std::make_optional(recolor->convertColor(this->inkNamedColor.getColor()));
    } else {
        secondaryColor = std::nullopt;
    }
    for (const auto& inst: this->instances) {
        if (inst.area) {
            auto* st = static_cast<SwatchAnimState*>(g_object_get_data(G_OBJECT(inst.area), "swatch-anim-state"));
            if (st) {
                st->secondaryColor = this->secondaryColor;
                gtk_widget_queue_draw(inst.area);
            }
        }
    }
}
