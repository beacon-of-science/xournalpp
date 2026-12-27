/*
 * Xournal++
 *
 * A Sidebar preview widget
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstddef>  // for size_t
#include <memory>
#include <string>   // for string

#include <gtk/gtk.h>  // for GtkWi...

#include "gui/sidebar/previews/base/SidebarPreviewBaseEntry.h"  // for Previ...
#include "model/Layer.h"                                        // for Layer
#include "model/PageRef.h"                                      // for PageRef
#include "util/raii/GObjectSPtr.h"

class SidebarPreviewLayers;
class LayerOpacityUndoAction;

class SidebarPreviewLayerEntry: public SidebarPreviewBaseEntry {
public:
    SidebarPreviewLayerEntry(SidebarPreviewLayers* sidebar, const PageRef& page, Layer::Index layerId,
                             const std::string& layerName, bool stacked);
    ~SidebarPreviewLayerEntry() override;

public:
    int getHeight() const override;
    int getContentInset() const override;
    void updateSize() override;
    void paint(cairo_t* cr) override;

    /**
     * @return What should be rendered
     * @override
     */
    PreviewRenderType getRenderType() const override;

    /**
     * @return The layer to be rendered
     */
    Layer::Index getLayer() const;

    GtkWidget* getWidget() const override;

    /**
     * Set the value of the visible checkbox
     */
    void setVisibleCheckbox(bool enabled);

    void setSelected(bool selected) override;

protected:
    void mouseButtonPressCallback() override;

    SidebarPreviewLayers* sidebar;

private:
    /// Layer to render
    Layer::Index layerId;

    /// Container box for the preview and the button
    xoj::util::WidgetSPtr box;

    /// Visibility checkbox (modern eye toggle button)
    GtkWidget* cbVisible = nullptr;
    GtkWidget* lockBtn = nullptr;
    GtkWidget* metaLabel = nullptr;
    GtkWidget* opacityPctLabel = nullptr;
    GtkWidget* controlsRevealer = nullptr;
    GtkWidget* controlsContainer = nullptr;
    GtkWidget* blendBtns[3]{};
    Layer* layerRawPtr = nullptr;
    gulong callbackId = 0;

    /// Accordion reveal animation & throttled opacity redraw state
    guint opacityRedrawIdleId = 0;

    /// Immediate mergeable opacity undo state (zero 250ms lost-undo window)
    bool opacityDragging = false;
    LayerOpacityUndoAction* activeOpacityUndo = nullptr;
    std::shared_ptr<bool> aliveToken = std::make_shared<bool>(true);
    void endOpacityUndoMerge();
    void scheduleOpacityRedraw();
    void syncBlendButtons(Layer::BlendMode mode);
    void refreshMetaSummary();

    /// render as stacked
    bool stacked = false;

    friend class PreviewJob;
};
