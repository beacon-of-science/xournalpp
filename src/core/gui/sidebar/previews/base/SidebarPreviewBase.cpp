#include "SidebarPreviewBase.h"

#include <algorithm>  // for clamp, max
#include <cmath>      // for abs
#include <cstdlib>    // for size_t

#include <glib-object.h>  // for g_object_ref, G_CALLBACK, g_sig...
#include <glib.h>         // for g_idle_add

#include "control/Control.h"                // for Control
#include "control/PdfCache.h"               // for PdfCache
#include "control/jobs/XournalScheduler.h"  // for XournalScheduler
#include "gui/Builder.h"       // for Builder
#include "gui/DpiScale.h"
#include "gui/MainWindow.h"    // for MainWindow
#include "model/Document.h"    // for Document
#include "model/XojPage.h"     // for XojPage
#include "util/Util.h"         // for npos
#include "util/glib_casts.h"   // for wrap_for_once_v
#include "util/gtk4_helper.h"

#include "SidebarLayout.h"            // for SidebarLayout
#include "SidebarPreviewBaseEntry.h"  // for SidebarPreviewBaseEntry

constexpr auto XML_FILE = "sidebar.ui";

SidebarPreviewBase::SidebarPreviewBase(Control* control, const char* menuId, const char* toolbarId):
        AbstractSidebarPage(control),
        scrollableBox(gtk_scrolled_window_new(), xoj::util::adopt),
        mainBox(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), xoj::util::adopt),
        miniaturesContainer(GTK_FIXED(gtk_fixed_new()), xoj::util::adopt) {
    gtk_box_append(GTK_BOX(mainBox.get()), scrollableBox.get());
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrollableBox.get()), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrollableBox.get()), GTK_WIDGET(miniaturesContainer.get()));
    gtk_widget_set_vexpand(scrollableBox.get(), true);

    Document* doc = this->control->getDocument();
    doc->lock_shared();
    if (doc->getPdfPageCount() != 0) {
        this->cache = std::make_unique<PdfCache>(doc->getPdfDocument(), control->getSettings());
        // Thumbnails are small and rendered sequentially; 2 slots suffice for multi-layer previews on the active page.
        this->cache->setMaxSize(2);
    }
    doc->unlock_shared();


    registerListener(this->control);
    this->control->addChangedDocumentListener(this);

    auto* adj = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scrollableBox.get()));
    g_signal_connect(
            adj, "notify::page-size", G_CALLBACK(+[](GObject* adj, GParamSpec*, gpointer d) {
                static_cast<SidebarPreviewBase*>(d)->newWidth(gtk_adjustment_get_page_size(GTK_ADJUSTMENT(adj)));
            }),
            this);

    auto* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scrollableBox.get()));
    auto onVScrollTrim = +[](GtkAdjustment*, gpointer d) {
        auto* self = static_cast<SidebarPreviewBase*>(d);
        if (!self->enabled || self->previews.size() <= 40) {
            return;
        }
        if (self->scrollTrimTimeoutId != 0) {
            g_source_remove(self->scrollTrimTimeoutId);
            self->scrollTrimTimeoutId = 0;
        }
        struct TrimCtx {
            SidebarPreviewBase* self;
            std::weak_ptr<bool> weakAlive;
        };
        auto* ctx = new TrimCtx{self, self->aliveToken};
        self->scrollTrimTimeoutId = g_timeout_add_full(
                G_PRIORITY_DEFAULT_IDLE, 180,
                +[](gpointer ptr) -> gboolean {
                    auto* c = static_cast<TrimCtx*>(ptr);
                    auto alive = c->weakAlive.lock();
                    if (alive && *alive) {
                        c->self->scrollTrimTimeoutId = 0;
                        c->self->trimDistantPreviewBuffers(false);
                    }
                    return G_SOURCE_REMOVE;
                },
                ctx, +[](gpointer ptr) { delete static_cast<TrimCtx*>(ptr); });
    };
    g_signal_connect(vadj, "value-changed", G_CALLBACK(onVScrollTrim), this);

    Builder builder(control->getGladeSearchPath(), XML_FILE);
    GMenuModel* menu = G_MENU_MODEL(builder.getObject(menuId));
    contextMenu.reset(GTK_MENU(gtk_menu_new_from_model(menu)), xoj::util::adopt);
    gtk_menu_attach_to_widget(contextMenu.get(), mainBox.get(), nullptr);

    gtk_box_append(GTK_BOX(mainBox.get()), builder.get(toolbarId));

    gtk_widget_show_all(mainBox.get());
}

SidebarPreviewBase::~SidebarPreviewBase() {
    if (this->aliveToken) {
        *this->aliveToken = false;
    }
    if (this->scrollTrimTimeoutId != 0) {
        g_source_remove(this->scrollTrimTimeoutId);
        this->scrollTrimTimeoutId = 0;
    }
    if (this->scrollableBox && GTK_IS_SCROLLED_WINDOW(this->scrollableBox.get())) {
        GtkWidget* hsb = gtk_scrolled_window_get_hscrollbar(GTK_SCROLLED_WINDOW(this->scrollableBox.get()));
        if (hsb && GTK_IS_RANGE(hsb)) {
            if (GtkAdjustment* adj = gtk_range_get_adjustment(GTK_RANGE(hsb))) {
                g_signal_handlers_disconnect_by_data(adj, this);
            }
        }
        GtkWidget* vsb = gtk_scrolled_window_get_vscrollbar(GTK_SCROLLED_WINDOW(this->scrollableBox.get()));
        if (vsb && GTK_IS_RANGE(vsb)) {
            if (GtkAdjustment* vadj = gtk_range_get_adjustment(GTK_RANGE(vsb))) {
                g_signal_handlers_disconnect_by_data(vadj, this);
            }
        }
        g_signal_handlers_disconnect_by_data(this->scrollableBox.get(), this);
    }
    this->previews.clear();
    this->control->removeChangedDocumentListener(this);
}

void SidebarPreviewBase::enableSidebar() {
    if (!this->enabled) {
        enabled = true;
        layout();
    }
}

void SidebarPreviewBase::disableSidebar() {
    enabled = false;
    if (this->scrollTrimTimeoutId != 0) {
        g_source_remove(this->scrollTrimTimeoutId);
        this->scrollTrimTimeoutId = 0;
    }
    trimDistantPreviewBuffers(true);
}

void SidebarPreviewBase::trimDistantPreviewBuffers(bool aggressiveForHiddenSidebar) {
    if (aggressiveForHiddenSidebar) {
        if (this->cache) {
            this->cache->tryEvictAllExcept({});
        }
        if (this->previews.size() <= 16) {
            return;
        }
        auto* scheduler = this->control ? this->control->getScheduler() : nullptr;
        const size_t n = this->previews.size();
        for (size_t i = 0; i < n; ++i) {
            const bool keep = (this->selectedEntry != npos)
                                      ? (i <= this->selectedEntry + 6 && this->selectedEntry <= i + 6)
                                      : (i < 8);
            if (!keep) {
                if (scheduler) {
                    scheduler->removeSidebar(this->previews[i].get());
                }
                this->previews[i]->releaseBuffer();
            }
        }
        return;
    }

    if (!this->enabled || this->previews.size() <= 40 || !this->scrollableBox) {
        return;
    }
    GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(this->scrollableBox.get()));
    if (!vadj) {
        return;
    }
    const double val = gtk_adjustment_get_value(vadj);
    const double pageSize = gtk_adjustment_get_page_size(vadj);
    if (pageSize <= 10.0) {
        return;
    }
    const double keepTop = val - pageSize * 3.5;
    const double keepBottom = val + pageSize * 4.5;
    auto* scheduler = this->control ? this->control->getScheduler() : nullptr;
    const size_t n = this->previews.size();
    for (size_t i = 0; i < n; ++i) {
        if (this->selectedEntry != npos && i <= this->selectedEntry + 8 && this->selectedEntry <= i + 8) {
            continue;
        }
        GtkWidget* w = this->previews[i]->getWidget();
        if (!w) {
            continue;
        }
        GtkAllocation alloc{};
        gtk_widget_get_allocation(w, &alloc);
        if (alloc.height <= 0) {
            continue;
        }
        const double top = static_cast<double>(alloc.y);
        const double bottom = top + static_cast<double>(alloc.height);
        if (bottom < keepTop || top > keepBottom) {
            if (scheduler) {
                scheduler->removeSidebar(this->previews[i].get());
            }
            this->previews[i]->releaseBuffer();
        }
    }
}

void SidebarPreviewBase::updateZoomForSidebarWidth(double width) {
    if (width < 120.0) {
        return;
    }
    double refPageW = 595.0;
    double refPageH = 842.0;
    Document* doc = this->control->getDocument();
    if (doc) {
        doc->lock_shared();
        if (doc->getPageCount() > 0) {
            const size_t refIdx = (this->selectedEntry != npos && this->selectedEntry < doc->getPageCount())
                                          ? this->selectedEntry
                                          : 0;
            refPageW = std::max(100.0, doc->getPage(refIdx)->getWidth());
            refPageH = std::max(100.0, doc->getPage(refIdx)->getHeight());
        }
        doc->unlock_shared();
    }
    const double padX = static_cast<double>(StudioDpi::dp(36.0, this->mainBox.get()));
    const double maxW = static_cast<double>(StudioDpi::dp(260.0, this->mainBox.get()));
    const double maxH = static_cast<double>(StudioDpi::dp(340.0, this->mainBox.get()));
    const double availW = std::clamp(width - padX, 72.0, maxW);
    const double targetZoom = std::clamp(std::min(availW / refPageW, maxH / refPageH), 0.14, 0.78);
    if (std::abs(targetZoom - this->zoom) > 0.008) {
        this->zoom = targetZoom;
        for (auto& entry: this->previews) {
            entry->invalidateAndResize();
        }
    }
}

void SidebarPreviewBase::setLayoutFrozen(bool frozen) {
    if (this->layoutFrozen == frozen) {
        return;
    }
    this->layoutFrozen = frozen;
    if (!frozen && this->enabled && this->scrollableBox && gtk_widget_get_visible(this->scrollableBox.get())) {
        newWidth(gtk_widget_get_width(this->scrollableBox.get()));
    }
}

void SidebarPreviewBase::newWidth(double width) {
    static constexpr double TRIGGER = 8.;
    if (this->layoutFrozen || width < 120.0) {
        return;
    }

    if (std::abs(lastWidth - width) > TRIGGER) {
        updateZoomForSidebarWidth(width);
        this->layout();
        lastWidth = width;
    }
}

auto SidebarPreviewBase::getZoom() const -> double { return this->zoom; }

auto SidebarPreviewBase::getCache() -> PdfCache* { return this->cache.get(); }

void SidebarPreviewBase::layout() {
    if (enabled) {
        updateZoomForSidebarWidth(gtk_widget_get_width(this->scrollableBox.get()));
        SidebarLayout::layout(this);
    }
}

auto SidebarPreviewBase::hasData() -> bool { return true; }

auto SidebarPreviewBase::getWidget() -> GtkWidget* { return this->mainBox.get(); }

void SidebarPreviewBase::documentChanged(DocumentChangeType type) {
    if (type == DOCUMENT_CHANGE_COMPLETE || type == DOCUMENT_CHANGE_CLEARED) {
        this->cache.reset();

        Document* doc = control->getDocument();
        doc->lock_shared();
        if (doc->getPdfPageCount() != 0) {
            this->cache = std::make_unique<PdfCache>(doc->getPdfDocument(), control->getSettings());
            this->cache->setMaxSize(2);
        }
        doc->unlock_shared();
        updatePreviews();
    }
}

auto SidebarPreviewBase::scrollToPreview(SidebarPreviewBase* sidebar) -> bool {
    if (!sidebar->enabled) {
        return false;
    }

    MainWindow* win = sidebar->control->getWindow();
    if (win == nullptr) {
        return false;
    }

    if (!sidebar->mainBox || !gtk_widget_get_visible(sidebar->mainBox.get())) {
        return false;
    }

    if (sidebar->selectedEntry != npos && sidebar->selectedEntry < sidebar->previews.size()) {
        auto& p = sidebar->previews[sidebar->selectedEntry];

        // scroll to preview
        GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(sidebar->scrollableBox.get()));
        GtkWidget* widget = p->getWidget();

        GtkAllocation allocation;
        gtk_widget_get_allocation(widget, &allocation);
        int x = allocation.x;
        int y = allocation.y;

        if (x == -1) {
            struct ScrollIdleCtx {
                SidebarPreviewBase* self;
                std::weak_ptr<bool> weakAlive;
            };
            auto* ctx = new ScrollIdleCtx{sidebar, sidebar->aliveToken};
            g_idle_add_full(
                    G_PRIORITY_DEFAULT_IDLE,
                    +[](gpointer ptr) -> gboolean {
                        auto* c = static_cast<ScrollIdleCtx*>(ptr);
                        auto alive = c->weakAlive.lock();
                        if (alive && *alive) {
                            SidebarPreviewBase::scrollToPreview(c->self);
                        }
                        return G_SOURCE_REMOVE;
                    },
                    ctx, +[](gpointer ptr) { delete static_cast<ScrollIdleCtx*>(ptr); });
            return false;
        }

        gtk_adjustment_clamp_page(vadj, y, y + allocation.height);
    }
    return false;
}

void SidebarPreviewBase::pageDeleted(size_t page) {}

void SidebarPreviewBase::pageInserted(size_t page) {}

void SidebarPreviewBase::openPreviewContextMenu(GdkEvent* currentEvent) {
    gtk_menu_popup_at_pointer(contextMenu.get(), currentEvent);
}
