#include "PageGridOverview.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "control/Control.h"
#include "gui/DpiScale.h"
#include "gui/sidebar/previews/base/SidebarLayout.h"
#include "model/Document.h"
#include "model/XojPage.h"
#include "util/Util.h"
#include "util/gdk4_helper.h"
#include "util/gtk4_helper.h"

#include "SidebarPreviewPageEntry.h"

namespace {
class OverviewPageEntry final: public SidebarPreviewPageEntry {
public:
    OverviewPageEntry(PageGridOverview* overview, const PageRef& page, size_t index):
            SidebarPreviewPageEntry(overview, page, index), overview(overview) {}

protected:
    void mouseButtonPressCallback() override {
        SidebarPreviewPageEntry::mouseButtonPressCallback();
        if (!isContextMenuClick() && this->overview) {
            this->overview->requestClose();
        }
    }

private:
    PageGridOverview* overview = nullptr;
};

void drawGridIcon(cairo_t* cr, double size) {
    cairo_set_line_width(cr, 1.55);
    auto drawCell = [&](double x, double y, double s) {
        const double r = 1.6;
        cairo_new_sub_path(cr);
        cairo_arc(cr, x + s - r, y + r, r, -M_PI * 0.5, 0.0);
        cairo_arc(cr, x + s - r, y + s - r, r, 0.0, M_PI * 0.5);
        cairo_arc(cr, x + r, y + s - r, r, M_PI * 0.5, M_PI);
        cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
        cairo_close_path(cr);
        cairo_fill(cr);
    };
    const double pad = size * 0.11;
    const double gap = size * 0.14;
    const double cell = (size - pad * 2.0 - gap) * 0.5;
    drawCell(pad, pad, cell);
    drawCell(pad + cell + gap, pad, cell);
    drawCell(pad, pad + cell + gap, cell);
    drawCell(pad + cell + gap, pad + cell + gap, cell);
}
}  // namespace

PageGridOverview::PageGridOverview(Control* control, std::function<void()> onCloseRequested):
        SidebarPreviewPages(control), onCloseRequested(std::move(onCloseRequested)) {
    GtkWidget* root = this->mainBox.get();
    gtk_style_context_add_class(gtk_widget_get_style_context(root), "page-grid-overview-root");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->scrollableBox.get()), "page-grid-overview-scroll");
    gtk_widget_set_hexpand(root, TRUE);
    gtk_widget_set_vexpand(root, TRUE);

    // Hide the inherited narrow sidebar bottom toolbar; overview uses a dedicated top header strip.
    GList* children = gtk_container_get_children(GTK_CONTAINER(root));
    for (GList* it = children; it != nullptr; it = it->next) {
        GtkWidget* child = GTK_WIDGET(it->data);
        if (child != this->scrollableBox.get()) {
            gtk_widget_set_no_show_all(child, TRUE);
            gtk_widget_hide(child);
        }
    }
    g_list_free(children);

    buildHeaderStrip();

    // Support Ctrl+Scroll to step between Compact / Standard / Large gallery card sizes
    gtk_widget_add_events(this->scrollableBox.get(), GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    auto onScroll = +[](GtkWidget*, GdkEventScroll* ev, gpointer selfPtr) -> gboolean {
        auto* self = static_cast<PageGridOverview*>(selfPtr);
        const auto mods =
                gdk_event_get_modifier_state(reinterpret_cast<GdkEvent*>(ev)) & gtk_accelerator_get_default_mod_mask();
        if ((mods & GDK_CONTROL_MASK) == 0) {
            return FALSE;
        }
        int dir = 0;
        if (ev->direction == GDK_SCROLL_UP) dir = 1;
        else if (ev->direction == GDK_SCROLL_DOWN) dir = -1;
        else if (ev->direction == GDK_SCROLL_SMOOTH) {
            if (ev->delta_y < -0.05) dir = 1;
            else if (ev->delta_y > 0.05) dir = -1;
        }
        if (dir != 0) {
            const int next = std::clamp(static_cast<int>(self->sizeTier) + dir, 0, 2);
            self->setSizeTier(static_cast<GridSizeTier>(next));
            return TRUE;
        }
        return FALSE;
    };
    g_signal_connect(this->scrollableBox.get(), "scroll-event", G_CALLBACK(onScroll), this);

    gtk_widget_set_no_show_all(root, TRUE);
    gtk_widget_hide(root);
}

PageGridOverview::~PageGridOverview() {
    if (this->aliveToken) {
        *this->aliveToken = false;
    }
    auto disconnectRecursive = [](GtkWidget* w, gpointer target, auto& selfFn) -> void {
        if (!w || !GTK_IS_WIDGET(w)) {
            return;
        }
        g_signal_handlers_disconnect_by_data(w, target);
        if (GTK_IS_CONTAINER(w)) {
            GList* children = gtk_container_get_children(GTK_CONTAINER(w));
            for (GList* it = children; it != nullptr; it = it->next) {
                selfFn(GTK_WIDGET(it->data), target, selfFn);
            }
            g_list_free(children);
        }
    };
    if (this->mainBox && GTK_IS_WIDGET(this->mainBox.get())) {
        disconnectRecursive(this->mainBox.get(), this, disconnectRecursive);
        if (GtkWidget* parent = gtk_widget_get_parent(this->mainBox.get())) {
            if (GTK_IS_CONTAINER(parent) && !gtk_widget_in_destruction(parent) &&
                !gtk_widget_in_destruction(this->mainBox.get())) {
                gtk_container_remove(GTK_CONTAINER(parent), this->mainBox.get());
            }
        }
    }
}

void PageGridOverview::buildHeaderStrip() {
    GtkWidget* root = this->mainBox.get();
    GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(10.0, root));
    gtk_style_context_add_class(gtk_widget_get_style_context(bar), "page-overview-header");
    gtk_widget_set_hexpand(bar, TRUE);
    gtk_widget_set_size_request(bar, -1, StudioDpi::dp(48.0, root));

    // Left: grid glyph + title + page count summary
    GtkWidget* left = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, root));
    gtk_widget_set_valign(left, GTK_ALIGN_CENTER);

    GtkWidget* ico = gtk_drawing_area_new();
    const int icoSz = StudioDpi::dp(18.0, root);
    gtk_widget_set_size_request(ico, icoSz, icoSz);
    gtk_widget_set_valign(ico, GTK_ALIGN_CENTER);
    auto onIcoDraw = +[](GtkWidget* w, cairo_t* cr, gpointer) -> gboolean {
        GtkWidget* top = gtk_widget_get_toplevel(w);
        const bool dark = top && gtk_style_context_has_class(gtk_widget_get_style_context(top), "darkMode");
        const double ww = gtk_widget_get_allocated_width(w);
        const double hh = gtk_widget_get_allocated_height(w);
        cairo_save(cr);
        if (dark) {
            cairo_set_source_rgb(cr, 0x93 / 255.0, 0xC5 / 255.0, 0xFD / 255.0);
        } else {
            cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
        }
        drawGridIcon(cr, std::min(ww, hh));
        cairo_restore(cr);
        return FALSE;
    };
    g_signal_connect(ico, "draw", G_CALLBACK(onIcoDraw), nullptr);

    GtkWidget* title = gtk_label_new("全局页面总览");
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "page-overview-title");
    this->lbPageSummary = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->lbPageSummary), "page-overview-summary");

    gtk_box_pack_start(GTK_BOX(left), ico, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(left), title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(left), this->lbPageSummary, FALSE, FALSE, 4);

    // Center: compact page organization actions bound directly to existing win.* GActions
    GtkWidget* center = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4.0, root));
    gtk_widget_set_halign(center, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(center, TRUE);
    gtk_widget_set_valign(center, GTK_ALIGN_CENTER);

    auto makeActionBtn = [&](const char* label, const char* actionName, const char* tooltip) {
        GtkWidget* btn = gtk_button_new_with_label(label);
        gtk_actionable_set_action_name(GTK_ACTIONABLE(btn), actionName);
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(btn, FALSE);
        gtk_widget_set_tooltip_text(btn, tooltip);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "page-overview-tool-btn");
        gtk_box_pack_start(GTK_BOX(center), btn, FALSE, FALSE, 0);
    };
    makeActionBtn("＋ 插入页", "win.new-page-after", "在当前页后插入新页 (Ctrl+D)");
    makeActionBtn("复制", "win.duplicate-page", "复制当前页");
    makeActionBtn("↑ 前移", "win.move-page-towards-beginning", "前移当前页");
    makeActionBtn("↓ 后移", "win.move-page-towards-end", "后移当前页");
    makeActionBtn("删除", "win.delete-page", "删除当前页");

    // Right: size tier segmented switcher + close button
    GtkWidget* right = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(10.0, root));
    gtk_widget_set_valign(right, GTK_ALIGN_CENTER);

    GtkWidget* seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_box_set_homogeneous(GTK_BOX(seg), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(seg), "status-layout-seg");
    gtk_style_context_add_class(gtk_widget_get_style_context(seg), "page-overview-tier-seg");
    static constexpr const char* kTierNames[3] = {"紧凑", "标准", "大图"};
    for (int i = 0; i < 3; ++i) {
        GtkWidget* b = gtk_button_new_with_label(kTierNames[i]);
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), "status-layout-btn");
        g_object_set_data(G_OBJECT(b), "grid-tier", GINT_TO_POINTER(i));
        auto onTierClick = +[](GtkButton* btn, gpointer selfPtr) {
            auto* self = static_cast<PageGridOverview*>(selfPtr);
            const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "grid-tier"));
            self->setSizeTier(static_cast<GridSizeTier>(std::clamp(idx, 0, 2)));
        };
        g_signal_connect(b, "clicked", G_CALLBACK(onTierClick), this);
        gtk_box_pack_start(GTK_BOX(seg), b, TRUE, TRUE, 0);
        this->tierBtns[i] = b;
    }
    syncTierButtons();

    GtkWidget* closeBtn = gtk_button_new_with_label("返回阅读");
    gtk_button_set_relief(GTK_BUTTON(closeBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(closeBtn, FALSE);
    gtk_widget_set_tooltip_text(closeBtn, "退出全局页面总览 (Esc)");
    gtk_style_context_add_class(gtk_widget_get_style_context(closeBtn), "page-overview-close-btn");
    auto onCloseClick = +[](GtkButton*, gpointer selfPtr) {
        static_cast<PageGridOverview*>(selfPtr)->requestClose();
    };
    g_signal_connect(closeBtn, "clicked", G_CALLBACK(onCloseClick), this);

    gtk_box_pack_start(GTK_BOX(right), seg, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right), closeBtn, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(bar), left, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), center, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(bar), right, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(root), bar, FALSE, FALSE, 0);
    gtk_box_reorder_child(GTK_BOX(root), bar, 0);
    gtk_widget_show_all(bar);
}

void PageGridOverview::syncTierButtons() {
    const int active = static_cast<int>(this->sizeTier);
    for (int i = 0; i < 3; ++i) {
        if (!this->tierBtns[i]) continue;
        GtkStyleContext* sc = gtk_widget_get_style_context(this->tierBtns[i]);
        if (i == active) gtk_style_context_add_class(sc, "active");
        else gtk_style_context_remove_class(sc, "active");
    }
}

void PageGridOverview::refreshSummaryLabel() {
    if (!this->lbPageSummary) return;
    size_t total = this->previews.size();
    if (total == 0 && this->control && this->control->getDocument()) {
        Document* doc = this->control->getDocument();
        doc->lock_shared();
        total = doc->getPageCount();
        doc->unlock_shared();
    }
    const size_t cur = (this->selectedEntry != npos && this->selectedEntry < total) ? (this->selectedEntry + 1) : 1;
    std::string txt = "共 " + std::to_string(total) + " 页";
    if (total > 0) {
        txt += " · 当前第 " + std::to_string(cur) + " 页";
    }
    gtk_label_set_text(GTK_LABEL(this->lbPageSummary), txt.c_str());
}

int PageGridOverview::getGridHorizontalGap() const { return StudioDpi::dp(26.0, this->mainBox.get()); }

int PageGridOverview::getGridVerticalGap() const { return StudioDpi::dp(24.0, this->mainBox.get()); }

std::unique_ptr<SidebarPreviewBaseEntry> PageGridOverview::createPageEntry(const PageRef& page, size_t index) {
    return std::make_unique<OverviewPageEntry>(this, page, index);
}

void PageGridOverview::updateZoomForSidebarWidth(double width) {
    double refPageW = 595.0;
    Document* doc = this->control->getDocument();
    if (doc) {
        doc->lock_shared();
        if (doc->getPageCount() > 0) {
            const size_t refIdx = (this->selectedEntry != npos && this->selectedEntry < doc->getPageCount())
                                          ? this->selectedEntry
                                          : 0;
            refPageW = std::max(100.0, doc->getPage(refIdx)->getWidth());
        }
        doc->unlock_shared();
    }
    static constexpr double kTargetWidths[3] = {136.0, 196.0, 268.0};
    double targetCardW =
            static_cast<double>(StudioDpi::dp(kTargetWidths[static_cast<int>(this->sizeTier)], this->mainBox.get()));
    if (width > 120.0) {
        const double maxAvail =
                std::max(96.0, width - static_cast<double>(StudioDpi::dp(72.0, this->mainBox.get())));
        targetCardW = std::min(targetCardW, maxAvail);
    }
    const double targetZoom = std::clamp(targetCardW / refPageW, 0.14, 0.65);
    if (std::abs(targetZoom - getZoom()) > 0.004) {
        setZoomDirect(targetZoom);
        for (auto& entry: this->previews) {
            entry->invalidateAndResize();
        }
    }
}

void PageGridOverview::setSizeTier(GridSizeTier tier) {
    if (this->sizeTier == tier) return;
    this->sizeTier = tier;
    syncTierButtons();
    updateZoomForSidebarWidth(gtk_widget_get_width(this->scrollableBox.get()));
    SidebarLayout::layout(this);
}

void PageGridOverview::openOverview(size_t currentPageIdx) {
    this->selectedEntry = currentPageIdx;
    this->enabled = true;
    updateZoomForSidebarWidth(gtk_widget_get_width(this->scrollableBox.get()));
    if (this->previews.empty() || this->dirty) {
        this->dirty = false;
        updatePreviews();
    } else {
        SidebarLayout::layout(this);
    }
    pageSelected(currentPageIdx);
    refreshSummaryLabel();
    gtk_widget_show(this->mainBox.get());
    gtk_widget_show(this->scrollableBox.get());
    gtk_widget_show_all(GTK_WIDGET(this->miniaturesContainer.get()));
    struct ScrollCtx {
        PageGridOverview* self;
        std::weak_ptr<bool> weakAlive;
    };
    auto* ctx = new ScrollCtx{this, this->aliveToken};
    g_idle_add_full(
            G_PRIORITY_DEFAULT_IDLE,
            +[](gpointer ptr) -> gboolean {
                auto* c = static_cast<ScrollCtx*>(ptr);
                auto alive = c->weakAlive.lock();
                if (alive && *alive && c->self->enabled) {
                    SidebarLayout::layout(c->self);
                    SidebarPreviewBase::scrollToPreview(c->self);
                }
                return G_SOURCE_REMOVE;
            },
            ctx, +[](gpointer ptr) { delete static_cast<ScrollCtx*>(ptr); });
}

void PageGridOverview::closeOverview() {
    disableSidebar();
    this->previews.clear();
    this->dirty = true;
    gtk_widget_hide(this->mainBox.get());
}

void PageGridOverview::requestClose() {
    if (this->onCloseRequested) {
        this->onCloseRequested();
    }
}

void PageGridOverview::updatePreviews() {
    if (!this->enabled) {
        this->previews.clear();
        this->dirty = true;
        refreshSummaryLabel();
        return;
    }
    this->dirty = false;
    SidebarPreviewPages::updatePreviews();
    refreshSummaryLabel();
}

void PageGridOverview::pageSizeChanged(size_t page) {
    if (!this->enabled) {
        this->dirty = true;
        return;
    }
    SidebarPreviewPages::pageSizeChanged(page);
}

void PageGridOverview::pageChanged(size_t page) {
    if (!this->enabled) {
        this->dirty = true;
        return;
    }
    SidebarPreviewPages::pageChanged(page);
}

void PageGridOverview::pageSelected(size_t page) {
    SidebarPreviewPages::pageSelected(page);
    refreshSummaryLabel();
}

void PageGridOverview::pageInserted(size_t page) {
    if (!this->enabled) {
        this->dirty = true;
        refreshSummaryLabel();
        return;
    }
    SidebarPreviewPages::pageInserted(page);
    refreshSummaryLabel();
}

void PageGridOverview::pageDeleted(size_t page) {
    if (!this->enabled) {
        this->dirty = true;
        refreshSummaryLabel();
        return;
    }
    SidebarPreviewPages::pageDeleted(page);
    refreshSummaryLabel();
}
