/*
 * Xournal++
 *
 * A preview entry in a sidebar
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <mutex>  // for mutex

#include <cairo.h>    // for cairo_t, cairo_surface_t
#include <glib.h>     // for gboolean
#include <gtk/gtk.h>  // for GtkWidget

#include "model/PageRef.h"  // for PageRef
#include "util/raii/CairoWrappers.h"
#include "util/raii/GObjectSPtr.h"

class SidebarPreviewBase;

typedef enum {
    /**
     * Render the whole page
     */
    RENDER_TYPE_PAGE_PREVIEW = 1,

    /**
     * Render only a layer
     */
    RENDER_TYPE_PAGE_LAYER,

    /**
     * Render the stack up to a layer
     */
    RENDER_TYPE_PAGE_LAYERSTACK
} PreviewRenderType;


class SidebarPreviewBaseEntry {
public:
    SidebarPreviewBaseEntry(SidebarPreviewBase* sidebar, const PageRef& page);
    virtual ~SidebarPreviewBaseEntry();

public:
    virtual GtkWidget* getWidget() const;
    virtual int getWidth() const;
    virtual int getHeight() const;
    virtual int getContentInset() const;
    bool isContextMenuClick() const { return this->contextMenuClick; }

    virtual void setSelected(bool selected);

    virtual void repaint();
    virtual void updateSize();
    virtual void invalidateAndResize();

    /**
     * @return What should be rendered
     */
    virtual PreviewRenderType getRenderType() const = 0;

    /// Returns a mutex-synchronized snapshot of geometry & generation for background PreviewJob rendering.
    struct RenderSnapshot {
        int width = 0;
        int height = 0;
        int dpiScale = 1;
        double zoom = 0.30;
        int contentInset = 0;
        uint64_t generation = 0;
    };
    RenderSnapshot captureRenderSnapshot();
    bool commitRenderBuffer(uint64_t jobGeneration, xoj::util::CairoSurfaceSPtr&& newBuffer);
    /// Releases the cached thumbnail surface and bumps generation so in-flight PreviewJobs cannot restore stale bits.
    bool releaseBuffer();

private:
    static gboolean drawCallback(GtkWidget* widget, cairo_t* cr, SidebarPreviewBaseEntry* preview);

protected:
    virtual void mouseButtonPressCallback() = 0;

    virtual void drawLoadingPage();
    virtual void paint(cairo_t* cr);

protected:
    /**
     * If this page is currently selected
     */
    bool selected = false;
    bool contextMenuClick = false;

    int imageWidth;
    int imageHeight;
    int DPIscaling;  ///< 1, maybe 2 in HiDPI setups

    /**
     * The sidebar which displays the previews
     */
    SidebarPreviewBase* sidebar;

    /**
     * The page which is representated
     */
    PageRef page;

    /// Mutex protecting the buffer & render metadata snapshot
    std::mutex drawingMutex{};
    uint64_t renderGeneration = 0;

    /// Buffer because of performance reasons
    xoj::util::CairoSurfaceSPtr buffer;

    /// The main widget, containing the miniature
    xoj::util::WidgetSPtr button;

    friend class PreviewJob;
};
