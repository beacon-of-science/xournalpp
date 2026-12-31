#include "SidebarPreviewBaseEntry.h"

#include <gdk/gdk.h>      // for GdkEvent, GDK_BUTTON_PRESS
#include <glib-object.h>  // for G_CALLBACK, g_object_ref
#include <gtk/gtk.h>      //

#include "control/Control.h"                // for Control
#include "control/jobs/XournalScheduler.h"  // for XournalScheduler
#include "control/settings/Settings.h"      // for Settings
#include "gui/Shadow.h"                     // for Shadow
#include "model/XojPage.h"                  // for XojPage
#include "util/Color.h"                     // for cairo_set_source_rgbi
#include "util/gtk4_helper.h"               //
#include "util/i18n.h"                      // for _
#include "util/safe_casts.h"                // for floor_cast

#include "SidebarPreviewBase.h"  // for SidebarPreviewBase

static constexpr int MAX_MINIATURE_SIZE = 720;  ///< in pixels - avoid things going very wrong when pages are huge

SidebarPreviewBaseEntry::SidebarPreviewBaseEntry(SidebarPreviewBase* sidebar, const PageRef& page):
        sidebar(sidebar), page(page), button(gtk_button_new(), xoj::util::adopt) {

    updateSize();
    gtk_widget_set_events(this->button.get(), GDK_EXPOSURE_MASK);

    g_signal_connect(this->button.get(), "draw", G_CALLBACK(drawCallback), this);

    g_signal_connect(this->button.get(), "clicked", G_CALLBACK(+[](GtkButton*, gpointer self) {
                         static_cast<SidebarPreviewBaseEntry*>(self)->mouseButtonPressCallback();
                     }),
                     this);

    const auto clickCallback = G_CALLBACK(+[](GtkWidget*, GdkEvent* event, gpointer self) {
        // Open context menu on right mouse click
        if (event->type == GDK_BUTTON_PRESS) {
            auto mouseEvent = reinterpret_cast<GdkEventButton*>(event);
            if (mouseEvent->button == 3) {
                auto* entry = static_cast<SidebarPreviewBaseEntry*>(self);
                entry->contextMenuClick = true;
                entry->mouseButtonPressCallback();
                entry->contextMenuClick = false;
                entry->sidebar->openPreviewContextMenu(event);
                return true;
            }
        }
        return false;
    });
    g_signal_connect_after(this->button.get(), "button-press-event", clickCallback, this);
}

SidebarPreviewBaseEntry::~SidebarPreviewBaseEntry() {
    this->sidebar->getControl()->getScheduler()->removeSidebar(this);
}

auto SidebarPreviewBaseEntry::drawCallback(GtkWidget* widget, cairo_t* cr, SidebarPreviewBaseEntry* preview)
        -> gboolean {
    preview->paint(cr);
    return true;
}

void SidebarPreviewBaseEntry::setSelected(bool selected) {
    if (this->selected == selected) {
        return;
    }
    this->selected = selected;

    gtk_widget_queue_draw(this->button.get());
}

void SidebarPreviewBaseEntry::repaint() { sidebar->getControl()->getScheduler()->addRepaintSidebar(this); }

void SidebarPreviewBaseEntry::drawLoadingPage() {
    this->buffer.reset(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, imageWidth, imageHeight), xoj::util::adopt);

    double zoom = sidebar->getZoom();

    cairo_t* cr2 = cairo_create(this->buffer.get());
    cairo_matrix_t defaultMatrix = {0};
    cairo_get_matrix(cr2, &defaultMatrix);

    const int inset = getContentInset();
    cairo_translate(cr2, inset, inset);

    cairo_scale(cr2, zoom, zoom);

    const char* txtLoading = _("Loading...");

    cairo_text_extents_t ex;
    cairo_set_source_rgb(cr2, 0.5, 0.5, 0.5);
    cairo_select_font_face(cr2, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr2, 70.0);
    cairo_text_extents(cr2, txtLoading, &ex);
    cairo_move_to(cr2, (page->getWidth() - ex.width) / 2 - ex.x_bearing,
                  (page->getHeight() - ex.height) / 2 - ex.y_bearing);
    cairo_text_path(cr2, txtLoading);

    cairo_destroy(cr2);
}

void SidebarPreviewBaseEntry::paint(cairo_t* cr) {
    double height = page->getHeight() * sidebar->getZoom();
    double width = page->getWidth() * sidebar->getZoom();
    const double left = static_cast<double>(getContentInset());
    const double top = static_cast<double>(getContentInset());

    GtkWidget* toplevel = gtk_widget_get_toplevel(this->button.get());
    const bool dark =
            toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");

    // Soft ambient shadow under every thumbnail
    Shadow::drawShadow(cr, static_cast<int>(left), static_cast<int>(top), round_cast<int>(width),
                       round_cast<int>(height));

    this->drawingMutex.lock();

    bool doRepaint = false;
    if (!this->buffer) {
        drawLoadingPage();
        doRepaint = true;
    }

    cairo_set_source_surface(cr, this->buffer.get(), 0, 0);
    cairo_paint(cr);

    this->drawingMutex.unlock();

    const auto& recolorParams = sidebar->getControl()->getSettings()->getRecolorParameters();
    auto recolor = recolorParams.recolorizeSidebarMiniatures ? std::make_optional(recolorParams.recolor) : std::nullopt;

    if (recolor) {
        // encapsulate in save/restore to limit the scope of the clip operation
        xoj::util::CairoSaveGuard const saveGuard(cr);
        cairo_rectangle(cr, left, top, width, height);
        // constrain the area which is painted on
        cairo_clip(cr);
        recolor->recolorCurrentCairoRegion(cr);
    }

    // Crisp neutral paper edge for unselected thumbnails; offset 2px blue ring (#477BEA) for active page
    {
        xoj::util::CairoSaveGuard const borderGuard(cr);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
        if (this->selected) {
            cairo_set_source_rgb(cr, 0.278, 0.482, 0.918);  // #477BEA
            cairo_set_line_width(cr, 2.0);
            cairo_rectangle(cr, left - 2.0, top - 2.0, width + 4.0, height + 4.0);
            cairo_stroke(cr);
        } else {
            if (dark) {
                cairo_set_source_rgb(cr, 0.200, 0.231, 0.282);  // #333B48
            } else {
                cairo_set_source_rgb(cr, 0.855, 0.878, 0.910);  // #DAE0E8
            }
            cairo_set_line_width(cr, 1.0);
            cairo_rectangle(cr, left - 0.5, top - 0.5, width + 1.0, height + 1.0);
            cairo_stroke(cr);
        }
    }

    if (doRepaint) {
        repaint();
    }
}

void SidebarPreviewBaseEntry::updateSize() {
    std::lock_guard<std::mutex> lock(this->drawingMutex);
    this->DPIscaling = std::max(1, gtk_widget_get_scale_factor(this->button.get()));

    const int shadowPadding = Shadow::getShadowBottomRightSize() + Shadow::getShadowTopLeftSize() + 4;
    // To avoid having a black line, we use floor rather than ceil
    this->imageWidth =
            std::min(floor_cast<int>(page->getWidth() * sidebar->getZoom()) + shadowPadding, MAX_MINIATURE_SIZE);
    this->imageHeight =
            std::min(floor_cast<int>(page->getHeight() * sidebar->getZoom()) + shadowPadding, MAX_MINIATURE_SIZE);
    gtk_widget_set_size_request(this->button.get(), imageWidth, imageHeight);
}

void SidebarPreviewBaseEntry::invalidateAndResize() {
    {
        std::lock_guard<std::mutex> lock(this->drawingMutex);
        ++this->renderGeneration;
        this->buffer.reset();
    }
    updateSize();
    gtk_widget_queue_draw(this->button.get());
}

auto SidebarPreviewBaseEntry::captureRenderSnapshot() -> RenderSnapshot {
    std::lock_guard<std::mutex> lock(this->drawingMutex);
    return RenderSnapshot{
            this->imageWidth,
            this->imageHeight,
            std::max(1, this->DPIscaling),
            this->sidebar ? this->sidebar->getZoom() : 0.30,
            this->getContentInset(),
            this->renderGeneration,
    };
}

auto SidebarPreviewBaseEntry::commitRenderBuffer(uint64_t jobGeneration, xoj::util::CairoSurfaceSPtr&& newBuffer)
        -> bool {
    std::lock_guard<std::mutex> lock(this->drawingMutex);
    if (jobGeneration != this->renderGeneration) {
        return false;
    }
    this->buffer = std::move(newBuffer);
    return true;
}

auto SidebarPreviewBaseEntry::releaseBuffer() -> bool {
    std::lock_guard<std::mutex> lock(this->drawingMutex);
    if (!this->buffer) {
        return false;
    }
    ++this->renderGeneration;
    this->buffer.reset();
    return true;
}

auto SidebarPreviewBaseEntry::getWidget() const -> GtkWidget* { return this->button.get(); }

auto SidebarPreviewBaseEntry::getWidth() const -> int { return imageWidth; }

auto SidebarPreviewBaseEntry::getHeight() const -> int { return imageHeight; }

auto SidebarPreviewBaseEntry::getContentInset() const -> int { return Shadow::getShadowTopLeftSize() + 2; }
