#include "ToolButton.h"

#include <algorithm>  // for clamp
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
std::function<std::vector<double>()> g_activeDashProvider;

double strokeSegmentHeightForId(const std::string& id) {
    if (id == "VERY_FINE") {
        return 2.0;
    }
    if (id == "FINE") {
        return 3.0;
    }
    if (id == "MEDIUM") {
        return 5.2;
    }
    if (id == "THICK") {
        return 7.8;
    }
    if (id == "VERY_THICK") {
        return 10.2;
    }
    return 4.0;
}

struct ThicknessGlyphData {
    GtkToggleButton* btn = nullptr;
    double lineWidth = 4.0;
};

GtkWidget* createThicknessSegmentWidget(GtkToggleButton* btn, const std::string& id) {
    GtkWidget* area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, 34, 34);

    auto* data = new ThicknessGlyphData{btn, strokeSegmentHeightForId(id)};
    g_signal_connect_data(
            area, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer ptr) -> gboolean {
                auto* d = static_cast<ThicknessGlyphData*>(ptr);
                const int width = gtk_widget_get_allocated_width(w);
                const int height = gtk_widget_get_allocated_height(w);
                const double cy = height * 0.5;
                const double segHalfW = 12.0;  // 24px rounded horizontal segment
                const double cx = width * 0.5;

                const bool active = d->btn && gtk_toggle_button_get_active(d->btn);
                GtkWidget* toplevel = gtk_widget_get_toplevel(w);
                const bool dark = toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel),
                                                                          "darkMode");
                if (active) {
                    if (dark) {
                        cairo_set_source_rgb(cr, 0.478, 0.655, 1.0);  // #7AA7FF
                    } else {
                        cairo_set_source_rgb(cr, 0.161, 0.373, 0.812);  // #295FCF
                    }
                } else {
                    if (dark) {
                        cairo_set_source_rgb(cr, 0.886, 0.910, 0.941);  // #E2E8F0
                    } else {
                        cairo_set_source_rgb(cr, 0.141, 0.204, 0.290);  // #24344A
                    }
                }
                cairo_set_line_width(cr, d->lineWidth);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                if (g_activeDashProvider) {
                    const auto dashes = g_activeDashProvider();
                    if (!dashes.empty()) {
                        // Scale dash preview cleanly to the 24px toolbar sample line
                        std::vector<double> scaled;
                        scaled.reserve(dashes.size());
                        for (size_t i = 0; i < dashes.size(); ++i) {
                            const double raw = dashes[i];
                            if (i % 2 == 0) {
                                scaled.push_back(raw <= 1.2 ? 0.8 : std::clamp(raw * 1.4, 3.0, 7.0));
                            } else {
                                scaled.push_back(std::clamp(raw * 1.7 + d->lineWidth * 0.55, 4.5, 8.0));
                            }
                        }
                        cairo_set_dash(cr, scaled.data(), static_cast<int>(scaled.size()), 0.0);
                    }
                }
                cairo_move_to(cr, cx - segHalfW, cy);
                cairo_line_to(cr, cx + segHalfW, cy);
                cairo_stroke(cr);
                return FALSE;
            }),
            data, [](gpointer ptr, GClosure*) { delete static_cast<ThicknessGlyphData*>(ptr); }, GConnectFlags(0));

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

void ToolButton::setPopoverFactory(const PopoverFactory* factory) { popoverFactory = factory; }
