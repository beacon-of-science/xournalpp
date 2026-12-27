#include "SidebarPreviewPages.h"

#include <algorithm>  // for max
#include <map>        // for map
#include <memory>     // for uniqu...
#include <utility>    // for pair

#include <glib-object.h>  // for g_obj...

#include "control/Control.h"                                    // for Control
#include "gui/MainWindow.h"
#include "gui/sidebar/previews/base/SidebarPreviewBaseEntry.h"  // for Sideb...
#include "model/Document.h"                                     // for Document
#include "model/PageRef.h"                                      // for PageRef
#include "util/Assert.h"                                        // for xoj_assert
#include "util/Util.h"                                          // for npos
#include "util/gtk4_helper.h"
#include "util/i18n.h"        // for _
#include "util/safe_casts.h"  // for as_signed

#include "SidebarPreviewPageEntry.h"  // for Sideb...

constexpr auto MENU_ID = "PreviewPagesContextMenu";
constexpr auto TOOLBAR_ID = "PreviewPagesToolbar";

SidebarPreviewPages::SidebarPreviewPages(Control* control):
        SidebarPreviewBase(control, MENU_ID, TOOLBAR_ID), iconNameHelper(control->getSettings()) {
    // Add compact "全局网格总览" launcher icon button to the front of PreviewPagesToolbar
    if (this->mainBox) {
        GList* children = gtk_container_get_children(GTK_CONTAINER(this->mainBox.get()));
        for (GList* it = children; it != nullptr; it = it->next) {
            GtkWidget* child = GTK_WIDGET(it->data);
            if (GTK_IS_BOX(child) && g_strcmp0(gtk_widget_get_name(child), TOOLBAR_ID) == 0) {
                GtkWidget* btnGrid = gtk_button_new();
                gtk_button_set_relief(GTK_BUTTON(btnGrid), GTK_RELIEF_NONE);
                gtk_widget_set_can_focus(btnGrid, FALSE);
                gtk_widget_set_tooltip_text(btnGrid, "展开全窗口网格总览所有页面");
                GtkWidget* ico = gtk_drawing_area_new();
                gtk_widget_set_size_request(ico, 21, 21);
                gtk_widget_set_valign(ico, GTK_ALIGN_CENTER);
                gtk_widget_set_halign(ico, GTK_ALIGN_CENTER);
                auto onGridIcoDraw = +[](GtkWidget* w, cairo_t* cr, gpointer) -> gboolean {
                    const double ww = gtk_widget_get_allocated_width(w);
                    const double hh = gtk_widget_get_allocated_height(w);
                    const double sc = std::min(ww, hh) / 21.0;
                    GtkStyleContext* ctx = gtk_widget_get_style_context(w);
                    GdkRGBA col{};
                    gtk_style_context_get_color(ctx, gtk_widget_get_state_flags(w), &col);
                    cairo_save(cr);
                    cairo_translate(cr, (ww - 21.0 * sc) * 0.5, (hh - 21.0 * sc) * 0.5);
                    cairo_scale(cr, sc, sc);
                    cairo_set_source_rgba(cr, col.red, col.green, col.blue, col.alpha);
                    cairo_set_line_width(cr, 1.6);
                    auto cell = [&](double x, double y, double s) {
                        const double r = 1.6;
                        cairo_new_sub_path(cr);
                        cairo_arc(cr, x + s - r, y + r, r, -M_PI * 0.5, 0.0);
                        cairo_arc(cr, x + s - r, y + s - r, r, 0.0, M_PI * 0.5);
                        cairo_arc(cr, x + r, y + s - r, r, M_PI * 0.5, M_PI);
                        cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
                        cairo_close_path(cr);
                        cairo_stroke(cr);
                    };
                    cell(3.0, 3.0, 6.2);
                    cell(11.8, 3.0, 6.2);
                    cell(3.0, 11.8, 6.2);
                    cell(11.8, 11.8, 6.2);
                    cairo_restore(cr);
                    return FALSE;
                };
                g_signal_connect(ico, "draw", G_CALLBACK(onGridIcoDraw), nullptr);
                gtk_container_add(GTK_CONTAINER(btnGrid), ico);
                auto onOpenGrid = +[](GtkButton*, gpointer selfPtr) {
                    auto* self = static_cast<SidebarPreviewPages*>(selfPtr);
                    if (self->control && self->control->getWindow()) {
                        self->control->getWindow()->setPageOverviewVisible(true);
                    }
                };
                g_signal_connect(btnGrid, "clicked", G_CALLBACK(onOpenGrid), this);
                gtk_box_pack_start(GTK_BOX(child), btnGrid, TRUE, TRUE, 0);
                gtk_box_reorder_child(GTK_BOX(child), btnGrid, 0);
                gtk_widget_show_all(btnGrid);
                break;
            }
        }
        g_list_free(children);
    }
}

std::unique_ptr<SidebarPreviewBaseEntry> SidebarPreviewPages::createPageEntry(const PageRef& page, size_t index) {
    return std::make_unique<SidebarPreviewPageEntry>(this, page, index);
}

SidebarPreviewPages::~SidebarPreviewPages() = default;

void SidebarPreviewPages::enableSidebar() {
    SidebarPreviewBase::enableSidebar();

    pageSelected(this->selectedEntry);
    // Re-ensure current page thumbnail is scrolled into view once stack switch finishes layout
    struct ScrollIdleCtx {
        SidebarPreviewPages* self;
        std::weak_ptr<bool> weakAlive;
    };
    auto* ctx = new ScrollIdleCtx{this, getAliveToken()};
    g_idle_add_full(
            G_PRIORITY_DEFAULT_IDLE,
            +[](gpointer ptr) -> gboolean {
                auto* c = static_cast<ScrollIdleCtx*>(ptr);
                auto alive = c->weakAlive.lock();
                if (alive && *alive && c->self->enabled && c->self->selectedEntry != npos &&
                    c->self->selectedEntry < c->self->previews.size()) {
                    SidebarPreviewBase::scrollToPreview(c->self);
                }
                return G_SOURCE_REMOVE;
            },
            ctx, +[](gpointer ptr) { delete static_cast<ScrollIdleCtx*>(ptr); });
}

auto SidebarPreviewPages::getName() -> std::string { return _("Page Preview"); }

auto SidebarPreviewPages::getIconName() -> std::string { return this->iconNameHelper.iconName("sidebar-page-preview"); }

void SidebarPreviewPages::updatePreviews() {
    this->previews.clear();

    Document* doc = this->getControl()->getDocument();
    doc->lock_shared();
    size_t len = doc->getPageCount();
    for (size_t i = 0; i < len; i++) {
        auto p = createPageEntry(doc->getPage(i), i);
        gtk_fixed_put(this->miniaturesContainer.get(), p->getWidget(), 0, 0);
        this->previews.emplace_back(std::move(p));
    }
    doc->unlock_shared();

    layout();
}

void SidebarPreviewPages::pageSizeChanged(size_t page) {
    if (page == npos || page >= this->previews.size()) {
        return;
    }
    auto& p = this->previews[page];
    p->updateSize();
    p->repaint();

    layout();
}

void SidebarPreviewPages::pageChanged(size_t page) {
    if (page == npos || page >= this->previews.size()) {
        return;
    }

    auto& p = this->previews[page];
    p->repaint();
}

void SidebarPreviewPages::pageDeleted(size_t page) {
    if (page >= previews.size()) {
        return;
    }

    previews.erase(previews.begin() + as_signed(page));

    // Unselect page, to prevent double selection displaying
    unselectPage();

    updateIndices();

    layout();
}

void SidebarPreviewPages::pageInserted(size_t page) {
    Document* doc = control->getDocument();
    doc->lock_shared();
    auto p = createPageEntry(doc->getPage(page), page);
    doc->unlock_shared();

    gtk_fixed_put(this->miniaturesContainer.get(), p->getWidget(), 0, 0);
    this->previews.insert(this->previews.begin() + as_signed(page), std::move(p));

    // Unselect page, to prevent double selection displaying
    unselectPage();

    updateIndices();

    layout();
}

/**
 * Unselect the last selected page, if any
 */
void SidebarPreviewPages::unselectPage() {
    for (auto& p: this->previews) {
        p->setSelected(false);
    }
}

void SidebarPreviewPages::pageSelected(size_t page) {
    if (this->selectedEntry != npos && this->selectedEntry < this->previews.size()) {
        this->previews[this->selectedEntry]->setSelected(false);
    }
    this->selectedEntry = page;

    if (!this->enabled) {
        return;
    }

    if (this->selectedEntry != npos && this->selectedEntry < this->previews.size()) {
        auto& p = this->previews[this->selectedEntry];
        p->setSelected(true);
        scrollToPreview(this);
    }
}

void SidebarPreviewPages::updateIndices() {
    size_t index = 0;
    for (auto& preview: this->previews) {
        dynamic_cast<SidebarPreviewPageEntry*>(preview.get())->setIndex(index++);
    }
}
