#include "SidebarPreviewLayers.h"

#include <algorithm>  // for max
#include <vector>     // for vector

#include <gtk/gtk.h>  // for gtk...

#include "control/Control.h"                                    // for Con...
#include "control/layer/LayerController.h"                      // for Lay...
#include "gui/DpiScale.h"
#include "gui/sidebar/previews/base/SidebarPreviewBaseEntry.h"  // for Sid...
#include "model/PageRef.h"                                      // for Pag...
#include "model/XojPage.h"                                      // for Xoj...
#include "util/Util.h"                                          // for npos
#include "util/gtk4_helper.h"
#include "util/i18n.h"  // for _

#include "SidebarPreviewLayerEntry.h"  // for Sid...

constexpr auto MENU_ID = "PreviewLayersContextMenu";
constexpr auto TOOLBAR_ID = "PreviewLayersToolbar";

SidebarPreviewLayers::SidebarPreviewLayers(Control* control, bool stacked):
        SidebarPreviewBase(control, MENU_ID, TOOLBAR_ID),
        lc(control->getLayerController()),
        stacked(stacked),
        iconNameHelper(control->getSettings()) {
    LayerCtrlListener::registerListener(lc);

    // Replace GtkFixed miniature grid with a clean vertical single-column stack of modern compact layer cards
    this->layersListBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(8.0, this->mainBox.get()));
    gtk_widget_set_margin_start(this->layersListBox, StudioDpi::dp(10.0, this->mainBox.get()));
    gtk_widget_set_margin_end(this->layersListBox, StudioDpi::dp(10.0, this->mainBox.get()));
    gtk_widget_set_margin_top(this->layersListBox, StudioDpi::dp(10.0, this->mainBox.get()));
    gtk_widget_set_margin_bottom(this->layersListBox, StudioDpi::dp(10.0, this->mainBox.get()));
    gtk_widget_set_hexpand(this->layersListBox, TRUE);
    gtk_widget_set_valign(this->layersListBox, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->layersListBox), "studio-layer-list");

    if (GtkWidget* oldChild = gtk_bin_get_child(GTK_BIN(this->scrollableBox.get()))) {
        gtk_container_remove(GTK_CONTAINER(this->scrollableBox.get()), oldChild);
    }
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->scrollableBox.get()), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(this->scrollableBox.get()), this->layersListBox);
    gtk_widget_show(this->layersListBox);
}

void SidebarPreviewLayers::updateZoomForSidebarWidth(double /*width*/) {
    PageRef page = this->lc ? this->lc->getCurrentPage() : PageRef{};
    const double pw = page ? std::max(100.0, page->getWidth()) : 595.0;
    const double ph = page ? std::max(100.0, page->getHeight()) : 842.0;
    const double maxThumbW = static_cast<double>(StudioDpi::dp(44.0, this->mainBox.get()));
    const double maxThumbH = static_cast<double>(StudioDpi::dp(60.0, this->mainBox.get()));
    const double targetZ = std::clamp(std::min(maxThumbW / pw, maxThumbH / ph), 0.01, 0.22);
    if (std::abs(targetZ - getZoom()) > 0.002) {
        setZoomDirect(targetZ);
        for (auto& entry: this->previews) {
            entry->invalidateAndResize();
        }
    }
}

void SidebarPreviewLayers::layout() {
    if (!this->enabled) {
        return;
    }
    updateZoomForSidebarWidth(gtk_widget_get_width(this->scrollableBox.get()));
    if (this->layersListBox) {
        gtk_widget_queue_resize(this->layersListBox);
    }
}

SidebarPreviewLayers::~SidebarPreviewLayers() = default;

void SidebarPreviewLayers::enableSidebar() {
    SidebarPreviewBase::enableSidebar();
    rebuildLayerMenu();
}

auto SidebarPreviewLayers::getName() -> std::string { return stacked ? _("Layerstack Preview") : _("Layer Preview"); }

auto SidebarPreviewLayers::getIconName() -> std::string {
    const char* icon = stacked ? "sidebar-layerstack" : "sidebar-layer";
    return this->iconNameHelper.iconName(icon);
}

void SidebarPreviewLayers::pageSizeChanged(size_t page) {
    if (page != this->lc->getCurrentPageId() || !enabled) {
        return;
    }

    updatePreviews();
}

void SidebarPreviewLayers::pageChanged(size_t page) {
    if (page != this->lc->getCurrentPageId() || !enabled) {
        return;
    }

    // Repaint all layer
    for (auto& p: this->previews) { p->repaint(); }
}

void SidebarPreviewLayers::updatePreviews() {
    if (!enabled) {
        return;
    }

    // clear old previews
    this->previews.clear();
    this->selectedEntry = npos;

    PageRef page = lc->getCurrentPage();
    if (!page) {
        return;
    }

    auto layerCount = page->getLayerCount();
    updateZoomForSidebarWidth(gtk_widget_get_width(this->scrollableBox.get()));

    for (auto i = layerCount + 1; i != 0;) {
        --i;
        std::string name = lc->getLayerNameById(i);
        auto p = std::make_unique<SidebarPreviewLayerEntry>(this, page, i, name, this->stacked);
        gtk_box_pack_start(GTK_BOX(this->layersListBox), p->getWidget(), FALSE, FALSE, 0);
        this->previews.emplace_back(std::move(p));
    }

    gtk_widget_show_all(this->layersListBox);
    updateSelectedLayer();
    layerVisibilityChanged();
}

void SidebarPreviewLayers::rebuildLayerMenu() {
    if (!enabled) {
        return;
    }

    updatePreviews();
}

void SidebarPreviewLayers::layerVisibilityChanged() {
    PageRef p = lc->getCurrentPage();
    if (!p) {
        return;
    }

    Layer::Index i = p->getLayerCount();
    for (auto& e: this->previews) {
        dynamic_cast<SidebarPreviewLayerEntry*>(e.get())->setVisibleCheckbox(p->isLayerVisible(i--));
    }
    updateSelectedLayer();
}

void SidebarPreviewLayers::updateSelectedLayer() {
    // Layers are in reverse order (top index: 0, but bottom preview is 0)
    size_t entryIndex = this->previews.size() - lc->getCurrentLayerId() - 1;

    if (this->selectedEntry == entryIndex) {
        return;
    }

    if (this->selectedEntry != npos && this->selectedEntry < this->previews.size()) {
        this->previews[this->selectedEntry]->setSelected(false);
    }

    this->selectedEntry = entryIndex;
    if (this->selectedEntry != npos && this->selectedEntry < this->previews.size()) {
        auto& p = this->previews[this->selectedEntry];
        p->setSelected(true);
        if (this->scrollableBox && GTK_IS_SCROLLED_WINDOW(this->scrollableBox.get())) {
            GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(this->scrollableBox.get()));
            GtkAllocation alloc{};
            gtk_widget_get_allocation(p->getWidget(), &alloc);
            if (vadj && alloc.height > 0 && alloc.y >= 0) {
                gtk_adjustment_clamp_page(vadj, alloc.y, alloc.y + alloc.height);
            }
        }
    }
}

void SidebarPreviewLayers::layerSelected(Layer::Index layerId) {
    if (layerId != 0) {  // We can't select the background
        lc->switchToLay(layerId);
        updateSelectedLayer();
    }
}

/**
 * A layer was hidden / showed
 */
void SidebarPreviewLayers::layerVisibilityChanged(Layer::Index layerIndex, bool enabled) {
    lc->setLayerVisible(layerIndex, enabled);
}

void SidebarPreviewLayers::layerOpacityChanged() {
    for (auto& p: this->previews) {
        p->repaint();
    }
    lc->notifyLayerContentChanged();
}

void SidebarPreviewLayers::scheduleRevealLayoutTick(bool) {
    // Native GtkBox + GtkRevealer animates card expansion smoothly with zero manual GtkFixed relayout ticks.
}
