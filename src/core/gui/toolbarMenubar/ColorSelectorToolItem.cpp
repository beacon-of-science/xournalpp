#include "ColorSelectorToolItem.h"

#include <cmath>

#include <cairo.h>
#include <gtk/gtk.h>

#include "control/actions/ActionDatabase.h"
#include "gui/toolbarMenubar/icon/ColorIcon.h"  // for ColorIcon
#include "util/GtkUtil.h"                       // for fixActionableInitialSensitivity
#include "util/gtk4_helper.h"                   // for gtk_button_set_child
#include "util/i18n.h"                          // for _

namespace {
constexpr int RING_WIDGET_SIZE = 34;

struct ColorRingData {
    GAction* action = nullptr;
    Color currentColor{};
};

gboolean onColorWheelDraw(GtkWidget* w, cairo_t* cr, gpointer ptr) {
    auto* d = static_cast<ColorRingData*>(ptr);
    const int width = gtk_widget_get_allocated_width(w);
    const int height = gtk_widget_get_allocated_height(w);
    const double cx = width * 0.5;
    const double cy = height * 0.5;

    // Soft 6-hue color wheel ring matching sibling 25px ink swatches
    const double outerR = 10.5;
    const double ringW = 3.2;
    const double colors[6][3] = {
            {0.84, 0.29, 0.26},  // vermilion
            {0.92, 0.63, 0.16},  // amber
            {0.91, 0.80, 0.24},  // gold
            {0.10, 0.56, 0.42},  // pine green
            {0.16, 0.37, 0.81},  // indigo
            {0.51, 0.31, 0.71},  // violet
    };
    cairo_set_line_width(cr, ringW);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
    const double seg = (2.0 * M_PI) / 6.0;
    for (int i = 0; i < 6; ++i) {
        const double a0 = -M_PI * 0.5 + i * seg - 0.02;
        const double a1 = a0 + seg + 0.04;
        cairo_set_source_rgb(cr, colors[i][0], colors[i][1], colors[i][2]);
        cairo_arc(cr, cx, cy, outerR, a0, a1);
        cairo_stroke(cr);
    }

    // Current active ink center dot
    const double innerR = 5.2;
    cairo_arc(cr, cx, cy, innerR, 0.0, 2.0 * M_PI);
    cairo_set_source_rgb(cr, d->currentColor.red / 255.0, d->currentColor.green / 255.0,
                         d->currentColor.blue / 255.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.067, 0.094, 0.153, 0.18);
    cairo_set_line_width(cr, 0.8);
    cairo_stroke(cr);
    return FALSE;
}

GtkWidget* createColorWheelWidget(GAction* action, Color initialColor) {
    GtkWidget* area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, RING_WIDGET_SIZE, RING_WIDGET_SIZE);

    auto* data = new ColorRingData{action, initialColor};
    g_signal_connect_data(area, "draw", G_CALLBACK(onColorWheelDraw), data,
                          [](gpointer ptr, GClosure*) { delete static_cast<ColorRingData*>(ptr); }, GConnectFlags(0));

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

ColorSelectorToolItem::ColorSelectorToolItem(ActionDatabase& db):
        AbstractToolItem("COLOR_SELECT", Category::COLORS), gAction(db.getAction(Action::TOOL_COLOR)) {}

auto ColorSelectorToolItem::createItem(bool) -> xoj::util::WidgetSPtr {
    GtkWidget* btn = gtk_button_new();
    gtk_widget_set_can_focus(btn, false);  // todo(gtk4) not necessary anymore
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "modern-color-swatch");
    xoj::util::GVariantSPtr v(g_action_get_state(G_ACTION(gAction.get())), xoj::util::adopt);
    Color initialColor = getGVariantValue<Color>(v.get());
    gtk_button_set_child(GTK_BUTTON(btn), createColorWheelWidget(G_ACTION(gAction.get()), initialColor));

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
