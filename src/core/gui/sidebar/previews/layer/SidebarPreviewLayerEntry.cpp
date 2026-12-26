#include "SidebarPreviewLayerEntry.h"

#include <gdk/gdk.h>      // for GdkEvent, GDK_BUTTON_PRESS, GdkEve...
#include <glib-object.h>  // for G_CALLBACK, g_signal_connect, g_si...

#include "gui/Shadow.h"  // for Shadow
#include "model/Layer.h"
#include "model/XojPage.h"
#include "util/gtk4_helper.h"

#include "SidebarPreviewLayers.h"  // for SidebarPreviewLayers


SidebarPreviewLayerEntry::SidebarPreviewLayerEntry(SidebarPreviewLayers* sidebar, const PageRef& page,
                                                   Layer::Index layerId, const std::string& layerName, bool stacked):
        SidebarPreviewBaseEntry(sidebar, page),
        sidebar(sidebar),
        layerId(layerId),
        box(gtk_box_new(GTK_ORIENTATION_VERTICAL, 4), xoj::util::adopt),
        stacked(stacked) {

#if GTK_CHECK_VERSION(4, 8, 0)
    cbVisible = gtk_check_button_new();
    GtkWidget* lbl = gtk_label_new(layerName.c_str());
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    gtk_check_button_set_child(GTK_CHECK_BUTTON(cbVisible), lbl);
#else
    cbVisible = gtk_check_button_new_with_label(layerName.c_str());
#endif

    callbackId = g_signal_connect(
            cbVisible, "toggled", G_CALLBACK(+[](GtkCheckButton* btn, gpointer d) {
                auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
                bool check = gtk_check_button_get_active(btn);
                (dynamic_cast<SidebarPreviewLayers*>(self->sidebar))->layerVisibilityChanged(self->layerId, check);
            }),
            this);
    gtk_widget_set_margin_start(cbVisible, Shadow::getShadowTopLeftSize());
    gtk_widget_set_margin_top(cbVisible, 2);

    toolbarHeight = 32 + Shadow::getShadowTopLeftSize();
    gtk_box_append(GTK_BOX(box.get()), this->button.get());
    gtk_box_append(GTK_BOX(box.get()), cbVisible);

    // Compact lock toggle & opacity slider for each annotation layer (layerId > 0)
    if (layerId > 0) {
        GtkWidget* ctrlRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_set_margin_start(ctrlRow, Shadow::getShadowTopLeftSize());
        gtk_widget_set_margin_end(ctrlRow, Shadow::getShadowTopLeftSize());
        gtk_widget_set_margin_top(ctrlRow, 2);
        gtk_widget_set_margin_bottom(ctrlRow, 6);

        Layer* layerPtr = page->getLayers().at(layerId - 1);
        GtkWidget* lockBtn = gtk_toggle_button_new_with_label(layerPtr->isLocked() ? "已锁" : "锁定");
        gtk_button_set_relief(GTK_BUTTON(lockBtn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(lockBtn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(lockBtn), "layer-lock-btn");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(lockBtn), layerPtr->isLocked());
        g_signal_connect(lockBtn, "toggled",
                         G_CALLBACK(+[](GtkToggleButton* tb, gpointer d) {
                             auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
                             if (!self || self->layerId == 0 || !self->page ||
                                 self->layerId > self->page->getLayerCount()) {
                                 return;
                             }
                             Layer* l = self->page->getLayers().at(self->layerId - 1);
                             if (!l) return;
                             const bool on = gtk_toggle_button_get_active(tb) != FALSE;
                             l->setLocked(on);
                             gtk_button_set_label(GTK_BUTTON(tb), on ? "已锁" : "锁定");
                         }),
                         this);

        GtkWidget* opScale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 10.0, 100.0, 5.0);
        gtk_scale_set_draw_value(GTK_SCALE(opScale), FALSE);
        gtk_widget_set_tooltip_text(opScale, "图层不透明度");
        gtk_range_set_value(GTK_RANGE(opScale), layerPtr->getOpacity() * 100.0);
        g_signal_connect(opScale, "value-changed",
                         G_CALLBACK(+[](GtkRange* r, gpointer d) {
                             auto* self = static_cast<SidebarPreviewLayerEntry*>(d);
                             if (!self || self->layerId == 0 || !self->page ||
                                 self->layerId > self->page->getLayerCount()) {
                                 return;
                             }
                             Layer* l = self->page->getLayers().at(self->layerId - 1);
                             auto* sb = dynamic_cast<SidebarPreviewLayers*>(self->sidebar);
                             if (!l || !sb) return;
                             l->setOpacity(gtk_range_get_value(r) / 100.0);
                             sb->layerOpacityChanged();
                         }),
                         this);

        gtk_box_pack_start(GTK_BOX(ctrlRow), lockBtn, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(ctrlRow), opScale, TRUE, TRUE, 0);
        gtk_box_append(GTK_BOX(box.get()), ctrlRow);
        toolbarHeight += 42;
    }

    gtk_widget_show_all(box.get());
}

SidebarPreviewLayerEntry::~SidebarPreviewLayerEntry() {
    GtkWidget* w = this->getWidget();
    GtkWidget* parent = w ? gtk_widget_get_parent(w) : nullptr;
    if (parent && GTK_IS_FIXED(parent)) {
        gtk_fixed_remove(GTK_FIXED(parent), w);
    }
}

void SidebarPreviewLayerEntry::mouseButtonPressCallback() {
    (dynamic_cast<SidebarPreviewLayers*>(sidebar))->layerSelected(layerId);
}

auto SidebarPreviewLayerEntry::getRenderType() const -> PreviewRenderType {
    return stacked ? RENDER_TYPE_PAGE_LAYERSTACK : RENDER_TYPE_PAGE_LAYER;
}

auto SidebarPreviewLayerEntry::getHeight() const -> int {
    int minH = 0;
    int natH = 0;
    if (this->box && GTK_IS_WIDGET(this->box.get())) {
        gtk_widget_get_preferred_height(this->box.get(), &minH, &natH);
    }
    return std::max(imageHeight + toolbarHeight, std::max(minH, natH) + 6);
}

auto SidebarPreviewLayerEntry::getLayer() const -> Layer::Index { return layerId; }

auto SidebarPreviewLayerEntry::getWidget() const -> GtkWidget* { return this->box.get(); }

/**
 * Set the value of the visible checkbox
 */
void SidebarPreviewLayerEntry::setVisibleCheckbox(bool enabled) {
    g_signal_handler_block(cbVisible, callbackId);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(cbVisible), enabled);
    g_signal_handler_unblock(cbVisible, callbackId);
}
