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
        g_object_add_weak_pointer(G_OBJECT(this->tbSelectTab), reinterpret_cast<gpointer*>(&this->tbSelectTab));
        gtk_widget_set_hexpand(GTK_WIDGET(this->tbSelectTab), TRUE);
        gtk_box_set_homogeneous(this->tbSelectTab, TRUE);
        this->segDrawHandlerId = g_signal_connect(this->tbSelectTab, "draw", G_CALLBACK(onSegDraw), this);
    }

    this->initTabs(sidebarContents);

    registerListener(control);
}

Sidebar::~Sidebar() {
    stopSegTick();
    if (this->tbSelectTab) {
        g_object_remove_weak_pointer(G_OBJECT(this->tbSelectTab), reinterpret_cast<gpointer*>(&this->tbSelectTab));
        if (this->segDrawHandlerId != 0 && G_IS_OBJECT(this->tbSelectTab)) {
            g_signal_handler_disconnect(this->tbSelectTab, this->segDrawHandlerId);
        }
        this->segDrawHandlerId = 0;
        this->tbSelectTab = nullptr;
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

        if (i <= 3) {
            const char* lblTxt = (i == 0) ? "目录" : ((i == 1) ? "页面" : ((i == 2) ? "批注" : "图层"));
            GtkWidget* hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
            gtk_widget_set_halign(hb, GTK_ALIGN_CENTER);
            gtk_widget_set_valign(hb, GTK_ALIGN_CENTER);

            GtkWidget* ico = gtk_drawing_area_new();
            gtk_widget_set_size_request(ico, 16, 16);
            gtk_widget_set_valign(ico, GTK_ALIGN_CENTER);
            g_object_set_data(G_OBJECT(ico), "tab-idx", GINT_TO_POINTER(static_cast<int>(i)));
            g_signal_connect(
                    ico, "draw",
                    G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer) -> gboolean {
                        const int ti = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "tab-idx"));
                        const double ww = gtk_widget_get_allocated_width(w);
                        const double hh = gtk_widget_get_allocated_height(w);
                        const double sc = std::min(ww, hh) / 24.0;
                        GtkStyleContext* ctx = gtk_widget_get_style_context(w);
                        GdkRGBA col{};
                        gtk_style_context_get_color(ctx, gtk_widget_get_state_flags(w), &col);
                        cairo_save(cr);
                        cairo_translate(cr, (ww - 24.0 * sc) * 0.5, (hh - 24.0 * sc) * 0.5);
                        cairo_scale(cr, sc, sc);
                        cairo_set_source_rgba(cr, col.red, col.green, col.blue, col.alpha);
                        cairo_set_line_width(cr, 1.7);
                        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                        if (ti == 0) {
                            // Directory / TOC lines with bullets
                            cairo_move_to(cr, 9, 6);
                            cairo_line_to(cr, 20, 6);
                            cairo_move_to(cr, 9, 12);
                            cairo_line_to(cr, 20, 12);
                            cairo_move_to(cr, 9, 18);
                            cairo_line_to(cr, 20, 18);
                            cairo_stroke(cr);
                            cairo_arc(cr, 4.5, 6, 1.3, 0, 2 * M_PI);
                            cairo_arc(cr, 4.5, 12, 1.3, 0, 2 * M_PI);
                            cairo_arc(cr, 4.5, 18, 1.3, 0, 2 * M_PI);
                            cairo_fill(cr);
                        } else if (ti == 1) {
                            // Matches Studio-Tools-SVG line/pages.svg
                            cairo_rectangle(cr, 5, 3, 14, 18);
                            cairo_move_to(cr, 9, 8);
                            cairo_line_to(cr, 15, 8);
                            cairo_move_to(cr, 9, 12);
                            cairo_line_to(cr, 15, 12);
                            cairo_move_to(cr, 9, 16);
                            cairo_line_to(cr, 12, 16);
                            cairo_stroke(cr);
                        } else if (ti == 2) {
                            // Matches Studio-Tools-SVG line/note.svg
                            cairo_move_to(cr, 5, 4);
                            cairo_line_to(cr, 19, 4);
                            cairo_curve_to(cr, 20.5, 4, 21, 4.8, 21, 6);
                            cairo_line_to(cr, 21, 15);
                            cairo_curve_to(cr, 21, 16.5, 20.2, 17, 19, 17);
                            cairo_line_to(cr, 11, 17);
                            cairo_line_to(cr, 6, 21);
                            cairo_line_to(cr, 6, 17);
                            cairo_line_to(cr, 5, 17);
                            cairo_curve_to(cr, 3.5, 17, 3, 16.2, 3, 15);
                            cairo_line_to(cr, 3, 6);
                            cairo_curve_to(cr, 3, 4.5, 3.8, 4, 5, 4);
                            cairo_move_to(cr, 7, 9);
                            cairo_line_to(cr, 17, 9);
                            cairo_move_to(cr, 7, 13);
                            cairo_line_to(cr, 13, 13);
                            cairo_stroke(cr);
                        } else {
                            // Stacked layers diamond icon
                            cairo_move_to(cr, 12, 4);
                            cairo_line_to(cr, 21, 9);
                            cairo_line_to(cr, 12, 14);
                            cairo_line_to(cr, 3, 9);
                            cairo_close_path(cr);
                            cairo_move_to(cr, 3, 13.5);
                            cairo_line_to(cr, 12, 18.5);
                            cairo_line_to(cr, 21, 13.5);
                            cairo_move_to(cr, 3, 17.5);
                            cairo_line_to(cr, 12, 22.0);
                            cairo_line_to(cr, 21, 17.5);
                            cairo_stroke(cr);
                        }
                        cairo_restore(cr);
                        return FALSE;
                    }),
                    nullptr);
            GtkWidget* lbl = gtk_label_new(lblTxt);
            gtk_box_pack_start(GTK_BOX(hb), ico, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(hb), lbl, FALSE, FALSE, 0);
            gtk_container_add(GTK_CONTAINER(btn), hb);
            gtk_widget_show_all(hb);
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

void Sidebar::showDockedTranslation(GtkWidget* panel) {
    if (!panel || !this->sidebarContents) {
        return;
    }
    this->dockedTranslationWidget = panel;
    this->dockedTranslationActive = true;
    if (gtk_widget_get_parent(panel) == nullptr) {
        gtk_box_pack_start(GTK_BOX(this->sidebarContents), panel, TRUE, TRUE, 0);
    }
    if (this->tbSelectTab) {
        if (GtkWidget* hdrBar = gtk_widget_get_parent(GTK_WIDGET(this->tbSelectTab))) {
            gtk_widget_hide(hdrBar);
        }
        gtk_widget_hide(GTK_WIDGET(this->tbSelectTab));
    }
    if (this->sidebarStack) {
        gtk_widget_hide(this->sidebarStack);
    }
    gtk_widget_show(panel);
}

void Sidebar::hideDockedTranslation() {
    this->dockedTranslationActive = false;
    if (this->dockedTranslationWidget) {
        gtk_widget_hide(this->dockedTranslationWidget);
    }
    if (this->tbSelectTab) {
        if (GtkWidget* hdrBar = gtk_widget_get_parent(GTK_WIDGET(this->tbSelectTab))) {
            gtk_widget_show(hdrBar);
        }
        gtk_widget_show(GTK_WIDGET(this->tbSelectTab));
    }
    if (this->sidebarStack) {
        gtk_widget_show(this->sidebarStack);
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
        const bool showBtn = (i < 2 && has) || (i == 2) || (i == 3) || (i == this->currentTabIdx && has);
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
        gtk_widget_set_visible(this->lbSidebarTitle, false);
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
        this->segLastTimeUs = 0;
        this->segTickId = gtk_widget_add_tick_callback(GTK_WIDGET(this->tbSelectTab), onSegTick, this, nullptr);
    }
}

void Sidebar::stopSegTick() {
    if (this->segTickId != 0) {
        if (this->tbSelectTab && GTK_IS_WIDGET(this->tbSelectTab) &&
            !gtk_widget_in_destruction(GTK_WIDGET(this->tbSelectTab))) {
            gtk_widget_remove_tick_callback(GTK_WIDGET(this->tbSelectTab), this->segTickId);
        }
        this->segTickId = 0;
    }
}

gboolean Sidebar::onSegTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData) {
    auto* self = static_cast<Sidebar*>(userData);
    const double dt = StudioSpring::computeDt(self->segLastTimeUs, clock);
    if (dt <= 0.0) {
        return G_SOURCE_CONTINUE;
    }

    self->segCenterX.step(dt, StudioSpring::Glide);
    self->segWidthSpring.step(dt, StudioSpring::Glide);
    self->segCurrY = self->segTargetY;
    self->segCurrH = self->segTargetH;

    gtk_widget_queue_draw(widget);

    if (self->segCenterX.settled(0.12, 3.0) && self->segWidthSpring.settled(0.15, 4.0)) {
        self->segCenterX.snap(self->segCenterX.target);
        self->segWidthSpring.snap(self->segWidthSpring.target);
        self->segTickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean Sidebar::onSegDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<Sidebar*>(userData);
    const bool reduceMotion = self->control && self->control->getSettings() &&
                              self->control->getSettings()->isReduceMotionEnabled();
    GdkRectangle rect{};
    if (self->findActiveSegRect(rect)) {
        const double ncx = rect.x + rect.width * 0.5;
        const double ny = rect.y;
        const double nw = rect.width;
        const double nh = rect.height;

        if (!self->segHasCurrent || reduceMotion) {
            self->segHasCurrent = true;
            self->segCenterX.snap(ncx);
            self->segWidthSpring.snap(nw);
            self->segCurrY = ny;
            self->segCurrH = nh;
            if (reduceMotion) {
                self->stopSegTick();
            }
        }
        const bool changed = !self->segHasTarget || std::abs(ncx - self->segCenterX.target) > 0.4 ||
                             std::abs(nw - self->segWidthSpring.target) > 0.4 ||
                             std::abs(ny - self->segTargetY) > 0.4 || std::abs(nh - self->segTargetH) > 0.4;
        self->segHasTarget = true;
        self->segTargetY = ny;
        self->segTargetH = nh;
        self->segCurrY = ny;
        self->segCurrH = nh;
        if (!reduceMotion) {
            self->segCenterX.retarget(ncx);
            self->segWidthSpring.retarget(nw);
            if (changed || !self->segCenterX.settled(0.12, 3.0) || !self->segWidthSpring.settled(0.15, 4.0)) {
                self->startSegTickIfNeeded();
            }
        }
    }

    if (self->segHasCurrent && self->segWidthSpring.x > 1.0 && self->segCurrH > 1.0) {
        GtkWidget* toplevel = gtk_widget_get_toplevel(widget);
        const bool dark = toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");
        const int totalH = gtk_widget_get_allocated_height(widget);

        cairo_save(cr);
        // Subtle 1px bottom hairline divider across the tab bar
        const int totalW = gtk_widget_get_allocated_width(widget);
        if (dark) {
            cairo_set_source_rgb(cr, 0x36 / 255.0, 0x3E / 255.0, 0x4C / 255.0);
        } else {
            cairo_set_source_rgb(cr, 0xDC / 255.0, 0xE3 / 255.0, 0xEC / 255.0);
        }
        cairo_rectangle(cr, 0, std::max(0, totalH - 1), totalW, 1.0);
        cairo_fill(cr);

        // Scholarly 2px brand-blue bottom underline with fluid velocity stretch
        const double lineH = 2.2;
        const double baseLineW = std::max(28.0, self->segWidthSpring.x - 14.0);
        const double speed = std::abs(self->segCenterX.v) / std::max(baseLineW, 16.0);
        const double stretch = reduceMotion ? 0.0 : std::min(baseLineW * 0.30, 18.0) * std::tanh(speed / 10.0);
        const double lineW = baseLineW + stretch;
        const double maxCenter = std::max(lineW * 0.5 + 2.0, static_cast<double>(totalW) - lineW * 0.5 - 2.0);
        const double cx = StudioSpring::softClamp(self->segCenterX.x, lineW * 0.5 + 2.0, maxCenter, 2.0);
        const double lineX = std::clamp(cx - lineW * 0.5, 1.0, std::max(1.0, static_cast<double>(totalW) - lineW - 1.0));
        const double lineY = std::max(0.0, static_cast<double>(totalH) - lineH);
        drawRoundedRect(cr, lineX, lineY, lineW, lineH, 1.1);
        if (dark) {
            cairo_set_source_rgb(cr, 0x99 / 255.0, 0xBC / 255.0, 0xFF / 255.0);
        } else {
            cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
        }
        cairo_fill(cr);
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
