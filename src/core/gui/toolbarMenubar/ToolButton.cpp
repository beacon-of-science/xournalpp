#include "ToolButton.h"

#include <algorithm>  // for clamp, remove
#include <cmath>
#include <utility>    // for move

#include <cairo.h>
#include <glib.h>
#include <gtk/gtk.h>

#include "gui/toolbarMenubar/AbstractToolItem.h"  // for AbstractToolItem
#include "util/GVariantTemplate.h"
#include "util/GtkUtil.h"
#include "util/gtk4_helper.h"
#include "util/raii/GObjectSPtr.h"  // for WidgetSPtr

namespace {
constexpr gint64 THICKNESS_MORPH_US = 150000;

std::function<std::vector<double>()> g_activeDashProvider;
std::function<ToolButton::ThicknessPreviewState()> g_thicknessPreviewProvider;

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

void drawSlantedHighlighterBand(cairo_t* cr, double cx, double cy, double totalW, double bandH, double slant) {
    const double hw = totalW * 0.5;
    const double hh = bandH * 0.5;
    const double r = std::min(2.2, hh * 0.38);

    const double xTL = cx - hw + slant;
    const double xTR = cx + hw + slant;
    const double xBR = cx + hw - slant;
    const double xBL = cx - hw - slant;
    const double yT = cy - hh;
    const double yB = cy + hh;

    cairo_new_sub_path(cr);
    cairo_move_to(cr, xTL + r, yT);
    cairo_line_to(cr, xTR - r, yT);
    cairo_curve_to(cr, xTR, yT, xTR, yT, xTR - slant * 0.16, yT + r);
    cairo_line_to(cr, xBR + slant * 0.16, yB - r);
    cairo_curve_to(cr, xBR, yB, xBR, yB, xBR - r, yB);
    cairo_line_to(cr, xBL + r, yB);
    cairo_curve_to(cr, xBL, yB, xBL, yB, xBL + slant * 0.16, yB - r);
    cairo_line_to(cr, xTL - slant * 0.16, yT + r);
    cairo_curve_to(cr, xTL, yT, xTL, yT, xTL + r, yT);
    cairo_close_path(cr);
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

    // Draw pen solid/dashed round-capped ink segment on an adaptive sample-paper backing pill
    if (m < 0.99) {
        const double penVis = 1.0 - m;
        const double segHalfW = std::min(11.8, std::max(7.5, width * 0.34));
        const double baseAlpha = active ? 1.0 : 0.85;
        const double effAlpha = baseAlpha * penVis;

        // Adaptive sample-paper capsule whenever ink nearly matches toolbar background
        const bool needLightPaper = dark && lum < 0.30;
        const bool needDarkPaper = !dark && lum > 0.72;
        if (needLightPaper || needDarkPaper) {
            const double pw = std::min(static_cast<double>(width) - 2.0, segHalfW * 2.0 + 9.0);
            const double ph = std::min(static_cast<double>(height) - 4.0, std::max(14.0, d->penHeight + 10.0));
            const double px = cx - pw * 0.5;
            const double py = cy - ph * 0.5;
            const double rad = std::min(6.0, ph * 0.45);
            cairo_save(cr);
            cairo_new_sub_path(cr);
            cairo_arc(cr, px + pw - rad, py + rad, rad, -M_PI * 0.5, 0.0);
            cairo_arc(cr, px + pw - rad, py + ph - rad, rad, 0.0, M_PI * 0.5);
            cairo_arc(cr, px + rad, py + ph - rad, rad, M_PI * 0.5, M_PI);
            cairo_arc(cr, px + rad, py + rad, rad, M_PI, M_PI * 1.5);
            cairo_close_path(cr);
            if (needLightPaper) {
                cairo_set_source_rgba(cr, 0.945, 0.961, 0.976, 0.94 * penVis);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0.06, 0.09, 0.16, 0.16 * penVis);
            } else {
                cairo_set_source_rgba(cr, 0.157, 0.192, 0.251, 0.94 * penVis);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.18 * penVis);
            }
            cairo_set_line_width(cr, 0.85);
            cairo_stroke(cr);
            cairo_restore(cr);
        }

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
        cairo_move_to(cr, cx - segHalfW, cy);
        cairo_line_to(cr, cx + segHalfW, cy);
        cairo_stroke(cr);
        cairo_restore(cr);
    }

    // Draw slanted translucent chisel-tip highlighter marker band
    if (m > 0.01) {
        const double hlVis = m;
        const double bandW = 21.0;
        const double slant = 3.0;
        const double fillAlpha = (active ? std::clamp(d->hlAlpha + 0.30, 0.50, 0.88) :
                                           std::clamp(d->hlAlpha + 0.08, 0.32, 0.66)) *
                                 hlVis;
        const double edgeAlpha = (active ? 0.85 : 0.46) * hlVis;

        cairo_save(cr);
        drawSlantedHighlighterBand(cr, cx, cy, bandW, d->hlHeight, slant);
        cairo_set_source_rgba(cr, r, g, b, fillAlpha);
        cairo_fill_preserve(cr);

        // Edge pigment pooling outline so bright lemon yellow stays refined & crisp on white paper
        const double edgeFactor = (!dark && lum > 0.72) ? 0.72 : 0.86;
        cairo_set_source_rgba(cr, r * edgeFactor, g * edgeFactor, b * (lum > 0.72 ? 0.48 : 0.86), edgeAlpha);
        cairo_set_line_width(cr, active ? 1.15 : 0.9);
        cairo_stroke(cr);

        // Soft glossy streak inside the chisel tip band for tactile marker texture
        drawSlantedHighlighterBand(cr, cx, cy - d->hlHeight * 0.14, bandW - 5.0, std::max(1.5, d->hlHeight * 0.24),
                                   slant * 0.5);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, (active ? 0.30 : 0.18) * hlVis);
        cairo_fill(cr);
        cairo_restore(cr);
    }

    return FALSE;
}

GtkWidget* createThicknessSegmentWidget(GtkToggleButton* btn, const std::string& id) {
    GtkWidget* area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, 34, 34);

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
                if (d->tickId != 0 && d->area) {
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
    GtkWidget* btn = toggle ? gtk_toggle_button_new() : gtk_button_new();
    gtk_widget_set_can_focus(btn, false);  // todo(gtk4) not necessary anymore
    if (toggle && action == Action::TOOL_SIZE) {
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "modern-thickness-btn");
        gtk_button_set_child(GTK_BUTTON(btn), createThicknessSegmentWidget(GTK_TOGGLE_BUTTON(btn), getId()));
    } else {
        gtk_button_set_child(GTK_BUTTON(btn), getNewToolIcon());
    }
    gtk_widget_set_tooltip_text(btn, getToolDisplayName().c_str());
    gtk_actionable_set_action_name(GTK_ACTIONABLE(btn), (std::string("win.") + Action_toString(action)).c_str());
    if (target) {
        gtk_actionable_set_action_target_value(GTK_ACTIONABLE(btn), target.get());
        xoj::util::gtk::setToggleButtonUnreleasable(GTK_TOGGLE_BUTTON(btn));
    }

    // Re-clicking an already-active Pen/Highlighter button immediately exits Draw Line (or other shape) mode
    if (toggle && action == Action::SELECT_TOOL) {
        auto onActiveToolPressed = +[](GtkWidget* w, GdkEventButton* ev, gpointer) -> gboolean {
            if (!ev || ev->button != 1) {
                return FALSE;
            }
            if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w))) {
                return FALSE;
            }
            GtkWidget* toplevel = gtk_widget_get_toplevel(w);
            if (!GTK_IS_WINDOW(toplevel) || !G_IS_ACTION_GROUP(toplevel)) {
                return FALSE;
            }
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
                    }
                }
            }
            return FALSE;
        };
        g_signal_connect(btn, "button-press-event", G_CALLBACK(onActiveToolPressed), nullptr);
    }

    // For the sake of deprecated GtkToolbar, wrap the button in a GtkToolItem
    // Todo(gtk4): remove
    GtkToolItem* it = gtk_tool_item_new();
    if (popoverFactory) {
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
        d->dashes = st.dashes;
        const bool needMorph = (d->targetColor != st.color) || (std::abs(d->targetHlMorph - targetHl) > 0.01);
        if (st.reduceMotion) {
            if (d->tickId != 0) {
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
