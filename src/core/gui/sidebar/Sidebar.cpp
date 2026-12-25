#include "Sidebar.h"

#include <algorithm>  // for clamp, min, max
#include <cmath>      // for abs, exp, M_PI
#include <cstdint>    // for int64_t
#include <memory>     // for std::make_unique
#include <string>     // for string, to_string

#include <config-features.h>
#include <gdk/gdk.h>      // for gdk_display_get_default
#include <glib-object.h>  // for G_CALLBACK
#include <gtk/gtk.h>      // for GtkStack, GtkToggleButton

#include "control/Control.h"                         // for Control
#include "control/settings/Settings.h"               // for Settings
#include "gui/GladeGui.h"                            // for GladeGui
#include "gui/sidebar/AbstractSidebarPage.h"         // for AbstractSidebarPage
#include "gui/sidebar/annotations/SidebarAnnotationsPage.h"
#include "gui/sidebar/indextree/SidebarIndexPage.h"  // for SidebarIndexPage
#include "model/Document.h"                          // for Document
#include "model/XojPage.h"                           // for XojPage
#include "pdf/base/XojPdfPage.h"                     // for XojPdfPageSPtr
#include "previews/base/SidebarPreviewBase.h"      // for SidebarPreviewBase
#include "previews/layer/SidebarPreviewLayers.h"     // for SidebarPreviewLayers
#include "previews/page/SidebarPreviewPages.h"       // for SidebarPreviewPages
#include "util/Util.h"                               // for npos
#include "util/glib_casts.h"                         // for closure_notify_cb
#include "util/gtk4_helper.h"                        // for gtk_box_append

namespace {
constexpr double SEG_ANIM_STIFFNESS = 24.0;
constexpr double SEG_PILL_RADIUS = 6.5;

void drawRoundedRect(cairo_t* cr, double x, double y, double w, double h, double r) {
    r = std::min({r, w * 0.5, h * 0.5});
    if (w <= 0.0 || h <= 0.0) {
        return;
    }
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}
}  // namespace

Sidebar::Sidebar(GladeGui* gui, Control* control): control(control) {
    this->lbSidebarTitle = gui->get("lbSidebarTitle");
    this->tbSelectTab = GTK_BOX(gui->get("bxSidebarTopActions"));
    this->buttonCloseSidebar = gui->get("buttonCloseSidebar");
    this->sidebarContents = gui->get("sidebarContents");

    if (this->tbSelectTab) {
        this->segDrawHandlerId = g_signal_connect(this->tbSelectTab, "draw", G_CALLBACK(onSegDraw), this);
    }

    this->initTabs(sidebarContents);

    registerListener(control);
}

Sidebar::~Sidebar() {
    stopSegTick();
    if (this->tbSelectTab && this->segDrawHandlerId != 0) {
        g_signal_handler_disconnect(this->tbSelectTab, this->segDrawHandlerId);
        this->segDrawHandlerId = 0;
    }
}

void Sidebar::initTabs(GtkWidget* sidebarContents) {
    addTab(std::make_unique<SidebarIndexPage>(this->control));
    addTab(std::make_unique<SidebarPreviewPages>(this->control));
    addTab(std::make_unique<SidebarAnnotationsPage>(this->control));
    addTab(std::make_unique<SidebarPreviewLayers>(this->control, false));
    addTab(std::make_unique<SidebarPreviewLayers>(this->control, true));

    this->sidebarStack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(this->sidebarStack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(this->sidebarStack), 160);
    gtk_stack_set_homogeneous(GTK_STACK(this->sidebarStack), FALSE);
    gtk_widget_set_vexpand(this->sidebarStack, TRUE);
    gtk_widget_set_hexpand(this->sidebarStack, TRUE);
    gtk_box_append(GTK_BOX(sidebarContents), this->sidebarStack);
    gtk_widget_show(this->sidebarStack);

    size_t i = 0;
    for (auto&& p: this->tabs) {
        GtkWidget* btn = gtk_toggle_button_new();
        p->tabButton = btn;
        gtk_widget_set_can_focus(btn, FALSE);
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "sidebar-seg-btn");

        if (i == 0) {
            gtk_button_set_label(GTK_BUTTON(btn), "目录");
        } else if (i == 1) {
            gtk_button_set_label(GTK_BUTTON(btn), "页面");
        } else if (i == 2) {
            gtk_button_set_label(GTK_BUTTON(btn), "批注");
        } else {
            gtk_button_set_icon_name(GTK_BUTTON(btn), p->getIconName().c_str());
        }

        g_signal_connect_data(btn, "clicked", G_CALLBACK(&buttonClicked), new SidebarTabButton(this, i, p.get()),
                              xoj::util::closure_notify_cb<SidebarTabButton>, GConnectFlags(0));
        gtk_widget_set_tooltip_text(btn, p->getName().c_str());
        gtk_box_append(tbSelectTab, btn);

        GtkWidget* pageWidget = p->getWidget();
        gtk_widget_set_vexpand(pageWidget, TRUE);
        gtk_widget_set_hexpand(pageWidget, TRUE);
        gtk_widget_show(pageWidget);
        const std::string childName = "tab_" + std::to_string(i);
        gtk_stack_add_named(GTK_STACK(this->sidebarStack), pageWidget, childName.c_str());

        i++;
    }

    updateVisibleTabs();
}

void Sidebar::buttonClicked(GtkButton* button, SidebarTabButton* buttonData) {
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(button))) {
        if (buttonData->sidebar->visibleTab != buttonData->page->getWidget()) {
            buttonData->sidebar->setSelectedTab(buttonData->index);
        }
    } else if (buttonData->sidebar->visibleTab == buttonData->page->getWidget()) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button), true);
    }
}

void Sidebar::addTab(std::unique_ptr<AbstractSidebarPage> tab) { this->tabs.push_back(std::move(tab)); }

void Sidebar::refreshAnnotationsTab() {
    for (auto&& p: this->tabs) {
        if (auto* ap = dynamic_cast<SidebarAnnotationsPage*>(p.get())) {
            ap->rebuildList();
        }
    }
}

void Sidebar::selectPageNr(size_t page, size_t pdfPage) {
    for (auto&& p: this->tabs) {
        p->selectPageNr(page, pdfPage);
    }
}

void Sidebar::setSelectedTab(size_t tab) {
    this->visibleTab = nullptr;

    size_t i = 0;
    for (auto&& t: this->tabs) {
        if (tab == i) {
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(t->tabButton), true);
            this->visibleTab = t->getWidget();
            this->currentTabIdx = i;
            if (this->sidebarStack) {
                gtk_stack_set_visible_child(GTK_STACK(this->sidebarStack), t->getWidget());
            }
            t->enableSidebar();
        } else {
            t->disableSidebar();
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(t->tabButton), false);
        }

        i++;
    }

    if (this->tbSelectTab) {
        gtk_widget_queue_draw(GTK_WIDGET(this->tbSelectTab));
        startSegTickIfNeeded();
    }

    if (this->visibleTab) {
        g_idle_add(
                [](gpointer data) -> gboolean {
                    Sidebar* sidebar = static_cast<Sidebar*>(data);
                    sidebar->layout();
                    return G_SOURCE_REMOVE;
                },
                this);
    }
}

void Sidebar::updateVisibleTabs() {
    size_t i = 0;
    size_t selected = npos;
    // Always expose the segmented switcher so users can reach the "批注" tab (index 2) even when PDF has no outline.
    const bool showSwitcher = true;

    for (auto&& p: this->tabs) {
        const bool has = p->hasData();
        const bool showBtn = (i < 2 && has) || (i == 2) || (i == this->currentTabIdx && has);
        gtk_widget_set_visible(GTK_WIDGET(p->tabButton), showBtn);

        if (showBtn && selected == npos && i != 2) {
            selected = i;
        }

        i++;
    }

    if (selected == npos) {
        selected = 1;
    }
    if (this->currentTabIdx == 2 ||
        (this->currentTabIdx < this->tabs.size() && this->tabs[this->currentTabIdx]->hasData())) {
        selected = this->currentTabIdx;
    }

    if (this->lbSidebarTitle) {
        gtk_widget_set_visible(this->lbSidebarTitle, !showSwitcher);
    }
    if (this->tbSelectTab) {
        gtk_widget_set_visible(GTK_WIDGET(this->tbSelectTab), showSwitcher);
    }
    if (this->buttonCloseSidebar) {
        gtk_widget_set_visible(this->buttonCloseSidebar, false);
    }

    setSelectedTab(selected);
}

bool Sidebar::findActiveSegRect(GdkRectangle& outRect) const {
    if (!this->tbSelectTab) {
        return false;
    }
    for (auto&& t: this->tabs) {
        GtkWidget* btn = t->tabButton;
        if (!btn || !gtk_widget_get_visible(btn) || !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(btn))) {
            continue;
        }
        GtkAllocation alloc{};
        gtk_widget_get_allocation(btn, &alloc);
        if (alloc.width <= 0 || alloc.height <= 0) {
            continue;
        }
        int tx = 0;
        int ty = 0;
        if (gtk_widget_translate_coordinates(btn, GTK_WIDGET(this->tbSelectTab), 0, 0, &tx, &ty)) {
            outRect = {tx, ty, alloc.width, alloc.height};
            return true;
        }
    }
    return false;
}

void Sidebar::startSegTickIfNeeded() {
    if (this->segTickId == 0 && this->tbSelectTab) {
        this->segLastTimeUs = g_get_monotonic_time();
        this->segTickId = gtk_widget_add_tick_callback(GTK_WIDGET(this->tbSelectTab), onSegTick, this, nullptr);
    }
}

void Sidebar::stopSegTick() {
    if (this->segTickId != 0 && this->tbSelectTab) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(this->tbSelectTab), this->segTickId);
        this->segTickId = 0;
    }
}

gboolean Sidebar::onSegTick(GtkWidget* widget, GdkFrameClock*, gpointer userData) {
    auto* self = static_cast<Sidebar*>(userData);
    const gint64 now = g_get_monotonic_time();
    double dt = static_cast<double>(now - self->segLastTimeUs) / 1000000.0;
    self->segLastTimeUs = now;
    dt = std::clamp(dt, 0.001, 0.05);

    const double factor = 1.0 - std::exp(-dt * SEG_ANIM_STIFFNESS);
    self->segCurrX += (self->segTargetX - self->segCurrX) * factor;
    self->segCurrY += (self->segTargetY - self->segCurrY) * factor;
    self->segCurrW += (self->segTargetW - self->segCurrW) * factor;
    self->segCurrH += (self->segTargetH - self->segCurrH) * factor;

    gtk_widget_queue_draw(widget);

    const bool settled = std::abs(self->segTargetX - self->segCurrX) < 0.35 &&
                         std::abs(self->segTargetY - self->segCurrY) < 0.35 &&
                         std::abs(self->segTargetW - self->segCurrW) < 0.35 &&
                         std::abs(self->segTargetH - self->segCurrH) < 0.35;
    if (settled) {
        self->segCurrX = self->segTargetX;
        self->segCurrY = self->segTargetY;
        self->segCurrW = self->segTargetW;
        self->segCurrH = self->segTargetH;
        self->segTickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean Sidebar::onSegDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<Sidebar*>(userData);
    GdkRectangle rect{};
    if (self->findActiveSegRect(rect)) {
        const double nx = rect.x;
        const double ny = rect.y;
        const double nw = rect.width;
        const double nh = rect.height;

        if (!self->segHasCurrent) {
            self->segHasCurrent = true;
            self->segCurrX = nx;
            self->segCurrY = ny;
            self->segCurrW = nw;
            self->segCurrH = nh;
        }
        const bool changed = !self->segHasTarget || std::abs(nx - self->segTargetX) > 0.5 ||
                             std::abs(ny - self->segTargetY) > 0.5 || std::abs(nw - self->segTargetW) > 0.5 ||
                             std::abs(nh - self->segTargetH) > 0.5;
        self->segHasTarget = true;
        self->segTargetX = nx;
        self->segTargetY = ny;
        self->segTargetW = nw;
        self->segTargetH = nh;
        if (changed) {
            self->startSegTickIfNeeded();
        }
    }

    if (self->segHasCurrent && self->segCurrW > 1.0 && self->segCurrH > 1.0) {
        GtkWidget* toplevel = gtk_widget_get_toplevel(widget);
        const bool dark = toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");

        cairo_save(cr);
        // Soft drop shadow beneath active segmented thumb in light mode
        if (!dark) {
            drawRoundedRect(cr, self->segCurrX, self->segCurrY + 1.0, self->segCurrW, self->segCurrH, SEG_PILL_RADIUS);
            cairo_set_source_rgba(cr, 0.059, 0.090, 0.165, 0.07);
            cairo_fill(cr);
        }

        drawRoundedRect(cr, self->segCurrX, self->segCurrY, self->segCurrW, self->segCurrH, SEG_PILL_RADIUS);
        if (dark) {
            cairo_set_source_rgba(cr, 0.176, 0.200, 0.251, 1.0);  // #2D3340 warm graphite thumb
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.08);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        } else {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 1.0);  // #FFFFFF clean paper thumb
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 0.059, 0.090, 0.165, 0.06);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        }
        cairo_restore(cr);
    }

    return FALSE;
}

void Sidebar::setTmpDisabled(bool disabled) {
    gtk_widget_set_sensitive(this->buttonCloseSidebar, !disabled);
    gtk_widget_set_sensitive(GTK_WIDGET(this->tbSelectTab), !disabled);

    for (auto&& t: this->tabs) {
        t->setTmpDisabled(disabled);
    }

    gdk_display_sync(gdk_display_get_default());
}

void Sidebar::saveSize() {
    GtkAllocation alloc;
    gtk_widget_get_allocation(this->sidebarContents, &alloc);

    if (alloc.width >= 160) {
        this->control->getSettings()->setSidebarWidth(alloc.width);
    }
}

size_t Sidebar::getNumberOfTabs() const { return this->tabs.size(); }

size_t Sidebar::getSelectedTab() const { return this->currentTabIdx; }

auto Sidebar::getControl() -> Control* { return this->control; }

void Sidebar::documentChanged(DocumentChangeType type) {
    if (type == DOCUMENT_CHANGE_CLEARED || type == DOCUMENT_CHANGE_COMPLETE || type == DOCUMENT_CHANGE_PDF_BOOKMARKS) {
        updateVisibleTabs();
    }
}

SidebarTabButton::SidebarTabButton(Sidebar* sidebar, size_t index, AbstractSidebarPage* page):
        sidebar(sidebar), index(index), page(page) {}

void Sidebar::layout() {
    for (auto&& tab: this->tabs) {
        tab->layout();
    }
}

void Sidebar::setAnimating(bool animating) {
    if (this->sidebarStack) {
        gtk_stack_set_transition_duration(GTK_STACK(this->sidebarStack), animating ? 0 : 160);
    }
    for (auto&& tab: this->tabs) {
        if (auto* preview = dynamic_cast<SidebarPreviewBase*>(tab.get())) {
            preview->setLayoutFrozen(animating);
        }
    }
}
