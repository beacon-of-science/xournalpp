#include "PdfFloatingToolbox.h"

#include <algorithm>  // for max, min
#include <cmath>      // for abs
#include <cstddef>    // for size_t
#include <ctime>
#include <memory>
#include <sstream>
#include <string>   // for string
#include <utility>  // for move
#include <vector>   // for vector

#include <glib-object.h>  // for G_CALLBACK, g_signal_connect
#include <gtk/gtk.h>

#include "control/Control.h"      // for Control
#include "control/ToolEnums.h"    // for ToolType, TOOL_SELECT_PDF_TEXT_LI...
#include "control/ToolHandler.h"  // for ToolHandler
#include "control/tools/PdfElemSelection.h"
#include "gui/DpiScale.h"
#include "gui/FloatingHud.h"
#include "gui/PageView.h"
#include "gui/scroll/ScrollHandling.h"           // for XojPageView
#include "gui/XournalView.h"        // for XournalView
#include "gui/translate/AcademicTranslatePopover.h"
#include "model/Document.h"         // for Document
#include "model/Layer.h"            // for Layer
#include "model/PageRef.h"          // for PageRef
#include "model/Point.h"            // for Point
#include "model/Stroke.h"           // for Stroke, BUTT, StrokeTool::HIGHLIG...
#include "model/XojPage.h"          // for XojPage
#include "undo/GroupUndoAction.h"   // for GroupUndoAction
#include "undo/InsertUndoAction.h"  // for InsertUndoAction
#include "undo/TextMarkupUndoAction.h"
#include "undo/UndoAction.h"        // for UndoAction
#include "undo/UndoRedoHandler.h"   // for UndoRedoHandler
#include "util/Assert.h"            // for xoj_assert
#include "util/gtk4_helper.h"       // for gtk_widget_get_clipboard

#include "MainWindow.h"  // for MainWindow

PdfFloatingToolbox::PdfFloatingToolbox(MainWindow* theMainWindow, GtkOverlay* overlay):
        theMainWindow(theMainWindow), overlay(overlay, xoj::util::ref), position({0, 0}) {
    this->floatingToolbox = theMainWindow->get("pdfFloatingToolbox");

    gtk_overlay_add_overlay(overlay, this->floatingToolbox);
    gtk_overlay_set_overlay_pass_through(overlay, this->floatingToolbox, true);

    this->overlayPosHandlerId =
            g_signal_connect(overlay, "get-child-position", G_CALLBACK(this->getOverlayPosition), this);

    g_signal_connect(theMainWindow->get("pdfTbHighlight"), "clicked", G_CALLBACK(this->highlightCb), this);
    g_signal_connect(theMainWindow->get("pdfTbCopyText"), "clicked", G_CALLBACK(this->copyTextCb), this);
    g_signal_connect(theMainWindow->get("pdfTbUnderline"), "clicked", G_CALLBACK(this->underlineCb), this);
    g_signal_connect(theMainWindow->get("pdfTbStrikethrough"), "clicked", G_CALLBACK(this->strikethroughCb), this);
    g_signal_connect(theMainWindow->get("pdfTbChangeType"), "clicked", G_CALLBACK(this->switchSelectTypeCb), this);

    // Rebuild legacy vertical GtkGrid inside GtkRevealer into a sleek horizontal pill
    // with independent text-highlight color dot, right-click swatch/order menu & collision-aware placement.
    this->btnCopy = theMainWindow->get("pdfTbCopyText");
    this->btnHl = theMainWindow->get("pdfTbHighlight");
    this->btnUl = theMainWindow->get("pdfTbUnderline");
    this->btnSt = theMainWindow->get("pdfTbStrikethrough");
    this->btnChg = theMainWindow->get("pdfTbChangeType");

    this->pillBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_app_paintable(this->pillBox, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->pillBox), "modern-pdf-sel-pill");
    g_signal_connect(this->pillBox, "draw", G_CALLBACK(PdfFloatingToolbox::onPillDraw), this);

    this->btnTranslate = gtk_button_new_with_label("✦ AI 翻译");
    gtk_button_set_relief(GTK_BUTTON(this->btnTranslate), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnTranslate, FALSE);
    gtk_widget_set_tooltip_text(this->btnTranslate, "展开下滑面板并调用 AI 语境精翻 (T / Ctrl+T，按 Q 直接问 AI)");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnTranslate), "pdf-sel-translate-btn");
    g_signal_connect(this->btnTranslate, "clicked", G_CALLBACK(this->translateCb), this);

    this->btnAskAi = nullptr;

    this->pillSep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_margin_top(this->pillSep, 4);
    gtk_widget_set_margin_bottom(this->pillSep, 4);

    auto reparentBtn = [&](GtkWidget* btn) {
        if (!btn) {
            return;
        }
        g_object_ref(btn);
        if (GtkWidget* p = gtk_widget_get_parent(btn)) {
            gtk_container_remove(GTK_CONTAINER(p), btn);
        }
        GtkWidget* img = gtk_button_get_image(GTK_BUTTON(btn));
        if (!img && GTK_IS_BIN(btn)) {
            GtkWidget* child = gtk_bin_get_child(GTK_BIN(btn));
            if (GTK_IS_IMAGE(child)) {
                img = child;
            }
        }
        if (img && GTK_IS_IMAGE(img)) {
            gtk_image_set_pixel_size(GTK_IMAGE(img), 20);
        }
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(btn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "pdf-sel-action-btn");
        g_object_unref(btn);
    };
    reparentBtn(this->btnCopy);
    reparentBtn(this->btnHl);
    reparentBtn(this->btnUl);
    reparentBtn(this->btnSt);
    if (this->btnChg) {
        gtk_widget_set_no_show_all(this->btnChg, TRUE);
        gtk_widget_hide(this->btnChg);
    }
    if (this->btnUl) {
        gtk_widget_set_tooltip_text(this->btnUl, "文本下划线");
    }
    if (this->btnSt) {
        gtk_widget_set_tooltip_text(this->btnSt, "文本删除线");
    }
    if (this->btnCopy) {
        gtk_widget_set_tooltip_text(this->btnCopy, "复制选中文本 (Ctrl+C)");
    }

    // Embed live highlight color swatch dot beside the Highlight icon
    if (this->btnHl) {
        GtkWidget* oldChild = gtk_bin_get_child(GTK_BIN(this->btnHl));
        if (oldChild) {
            g_object_ref(oldChild);
            gtk_container_remove(GTK_CONTAINER(this->btnHl), oldChild);
        }
        GtkWidget* hlInner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        if (oldChild) {
            gtk_box_pack_start(GTK_BOX(hlInner), oldChild, FALSE, FALSE, 0);
            g_object_unref(oldChild);
        }
        this->hlColorDot = gtk_drawing_area_new();
        gtk_widget_set_size_request(this->hlColorDot, 11, 11);
        gtk_widget_set_valign(this->hlColorDot, GTK_ALIGN_CENTER);
        g_signal_connect(this->hlColorDot, "draw",
                         G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
                             auto* self = static_cast<PdfFloatingToolbox*>(p);
                             uint32_t argb = 0xFFFFDC33U;
                             if (self && self->theMainWindow && self->theMainWindow->getControl() &&
                                 self->theMainWindow->getControl()->getSettings()) {
                                 argb = self->theMainWindow->getControl()->getSettings()->getPdfTextMarkupColor();
                             }
                             const double r = ((argb >> 16) & 0xFFU) / 255.0;
                             const double g = ((argb >> 8) & 0xFFU) / 255.0;
                             const double b = (argb & 0xFFU) / 255.0;
                             const double ww = gtk_widget_get_allocated_width(w);
                             const double hh = gtk_widget_get_allocated_height(w);
                             cairo_arc(cr, ww * 0.5, hh * 0.5, std::min(ww, hh) * 0.44, 0.0, 2.0 * M_PI);
                             cairo_set_source_rgb(cr, r, g, b);
                             cairo_fill_preserve(cr);
                             cairo_set_source_rgba(cr, 0.1, 0.14, 0.22, 0.28);
                             cairo_set_line_width(cr, 1.0);
                             cairo_stroke(cr);
                             return FALSE;
                         }),
                         this);
        gtk_box_pack_start(GTK_BOX(hlInner), this->hlColorDot, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(this->btnHl), hlInner);
        gtk_widget_set_tooltip_text(this->btnHl, "文本高亮（点击右侧色点换色，右键可调整按钮顺序）");

        gtk_widget_add_events(this->btnHl, GDK_BUTTON_PRESS_MASK);
        auto onHlClick = +[](GtkWidget* w, GdkEventButton* ev, gpointer p) -> gboolean {
            if (!ev) {
                return FALSE;
            }
            auto* self = static_cast<PdfFloatingToolbox*>(p);
            if (ev->button == 3) {
                self->openHighlightColorMenu(w, reinterpret_cast<const GdkEvent*>(ev));
                return TRUE;
            }
            if (ev->button == 1 && self->hlColorDot) {
                // Allow touch/stylus users to tap the right-side color dot directly to pick highlight color
                GtkAllocation btnAlloc{};
                gtk_widget_get_allocation(w, &btnAlloc);
                if (ev->x >= btnAlloc.width - 22.0) {
                    self->openHighlightColorMenu(w, reinterpret_cast<const GdkEvent*>(ev));
                    return TRUE;
                }
            }
            return FALSE;
        };
        g_signal_connect(this->btnHl, "button-press-event", G_CALLBACK(onHlClick), this);
    }

    if (GTK_IS_BIN(this->floatingToolbox)) {
        if (GtkWidget* oldChild = gtk_bin_get_child(GTK_BIN(this->floatingToolbox))) {
            gtk_container_remove(GTK_CONTAINER(this->floatingToolbox), oldChild);
        }
        gtk_container_add(GTK_CONTAINER(this->floatingToolbox), this->pillBox);
    }
    applyPillOrder();
    refreshDpiMetrics();
    gtk_widget_show_all(this->pillBox);
    gtk_widget_set_opacity(this->floatingToolbox, 0.0);
    gtk_widget_hide(this->floatingToolbox);
    gtk_widget_set_no_show_all(this->floatingToolbox, TRUE);

    this->clearSelection();
    this->hide();
}

void PdfFloatingToolbox::refreshDpiMetrics() {
    this->basePlacementValid = false;
    GtkWidget* refWin = this->theMainWindow ? this->theMainWindow->getWindow() : nullptr;
    if (this->pillBox) {
        gtk_box_set_spacing(GTK_BOX(this->pillBox), StudioDpi::dp(5.0, refWin));
    }
    if (this->pillSep) {
        const int m = StudioDpi::dp(4.0, refWin);
        gtk_widget_set_margin_top(this->pillSep, m);
        gtk_widget_set_margin_bottom(this->pillSep, m);
    }
    const int iconSz = StudioDpi::dp(20.0, refWin);
    for (GtkWidget* btn: {this->btnCopy, this->btnHl, this->btnUl, this->btnSt, this->btnChg}) {
        if (!btn) continue;
        GtkWidget* img = gtk_button_get_image(GTK_BUTTON(btn));
        if (!img && GTK_IS_BIN(btn)) {
            GtkWidget* child = gtk_bin_get_child(GTK_BIN(btn));
            if (GTK_IS_IMAGE(child)) {
                img = child;
            } else if (GTK_IS_CONTAINER(child)) {
                GList* kids = gtk_container_get_children(GTK_CONTAINER(child));
                for (GList* it = kids; it != nullptr; it = it->next) {
                    if (GTK_IS_IMAGE(it->data)) {
                        img = GTK_WIDGET(it->data);
                        break;
                    }
                }
                g_list_free(kids);
            }
        }
        if (img && GTK_IS_IMAGE(img)) {
            gtk_image_set_pixel_size(GTK_IMAGE(img), iconSz);
        }
    }
    if (this->hlColorDot) {
        const int dotSz = StudioDpi::dp(12.0, refWin);
        gtk_widget_set_size_request(this->hlColorDot, dotSz, dotSz);
    }
}

bool PdfFloatingToolbox::getOverlayAllocation(GdkRectangle& outRect) const {
    if (!this->animShowing || !this->floatingToolbox || !gtk_widget_get_visible(this->floatingToolbox) ||
        !gtk_widget_get_mapped(this->floatingToolbox)) {
        return false;
    }
    GtkAllocation alloc{};
    gtk_widget_get_allocation(this->floatingToolbox, &alloc);
    if (alloc.width <= 1 || alloc.height <= 1) {
        return false;
    }
    outRect = alloc;
    return true;
}

void PdfFloatingToolbox::refreshHighlightColorDot() {
    if (this->hlColorDot) {
        gtk_widget_queue_draw(this->hlColorDot);
    }
}

void PdfFloatingToolbox::applyPillOrder() {
    if (!this->pillBox) {
        return;
    }
    auto take = [&](GtkWidget* w) {
        if (!w) return;
        g_object_ref(w);
        if (GtkWidget* p = gtk_widget_get_parent(w)) {
            gtk_container_remove(GTK_CONTAINER(p), w);
        }
    };
    take(this->btnTranslate);
    take(this->btnAskAi);
    take(this->pillSep);
    take(this->btnHl);
    take(this->btnUl);
    take(this->btnSt);
    take(this->btnCopy);

    const bool hlFirst = this->theMainWindow && this->theMainWindow->getControl() &&
                         this->theMainWindow->getControl()->getSettings() &&
                         this->theMainWindow->getControl()->getSettings()->isPdfToolboxHighlightFirst();

    auto pack = [&](GtkWidget* w) {
        if (w) {
            gtk_box_pack_start(GTK_BOX(this->pillBox), w, FALSE, FALSE, 0);
            g_object_unref(w);
        }
    };
    if (this->btnTranslate) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->btnTranslate);
        if (hlFirst) {
            gtk_style_context_add_class(sc, "pdf-sel-translate-secondary");
        } else {
            gtk_style_context_remove_class(sc, "pdf-sel-translate-secondary");
        }
    }
    if (hlFirst) {
        pack(this->btnHl);
        pack(this->btnUl);
        pack(this->btnSt);
        pack(this->btnCopy);
        pack(this->pillSep);
        pack(this->btnTranslate);
        pack(this->btnAskAi);
    } else {
        pack(this->btnTranslate);
        pack(this->btnAskAi);
        pack(this->pillSep);
        pack(this->btnCopy);
        pack(this->btnHl);
        pack(this->btnUl);
        pack(this->btnSt);
    }
    gtk_widget_show_all(this->pillBox);
    invalidateBasePlacement();
    if (this->floatingToolbox && gtk_widget_get_visible(this->floatingToolbox)) {
        gtk_widget_queue_allocate(GTK_WIDGET(this->overlay.get()));
    }
}

PdfFloatingToolbox::~PdfFloatingToolbox() {
    stopRevealAnim();
    disconnectScrollListeners();
    if (this->overlay && G_IS_OBJECT(this->overlay.get())) {
        g_signal_handlers_disconnect_by_data(this->overlay.get(), this);
    }
    this->overlayPosHandlerId = 0;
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
    if (this->floatingToolbox && GTK_IS_WIDGET(this->floatingToolbox)) {
        disconnectRecursive(this->floatingToolbox, this, disconnectRecursive);
    }
}

void PdfFloatingToolbox::stopRevealAnim() {
    if (this->animTickId != 0) {
        if (this->floatingToolbox && GTK_IS_WIDGET(this->floatingToolbox) &&
            !gtk_widget_in_destruction(this->floatingToolbox)) {
            gtk_widget_remove_tick_callback(this->floatingToolbox, this->animTickId);
        }
        this->animTickId = 0;
    }
}

bool PdfFloatingToolbox::isReduceMotionEnabled() const {
    return this->theMainWindow && this->theMainWindow->getControl() &&
           this->theMainWindow->getControl()->getSettings() &&
           this->theMainWindow->getControl()->getSettings()->isReduceMotionEnabled();
}

gboolean PdfFloatingToolbox::onPillDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<PdfFloatingToolbox*>(userData);
    const double w = gtk_widget_get_allocated_width(widget);
    const double h = gtk_widget_get_allocated_height(widget);
    if (w <= 8.0 || h <= 8.0) {
        return FALSE;
    }
    const bool dark = self && self->theMainWindow && self->theMainWindow->isDarkTheme();
    const double pad = 4.0;
    const double rx = pad;
    const double ry = pad - 1.0;
    const double rw = w - pad * 2.0;
    const double rh = h - pad * 2.0;
    const double radius = 13.0;

    auto roundedPath = [&](double x, double y, double bw, double bh, double r) {
        const double rr = std::min(r, std::min(bw, bh) * 0.5);
        cairo_new_sub_path(cr);
        cairo_arc(cr, x + bw - rr, y + rr, rr, -M_PI * 0.5, 0.0);
        cairo_arc(cr, x + bw - rr, y + bh - rr, rr, 0.0, M_PI * 0.5);
        cairo_arc(cr, x + rr, y + bh - rr, rr, M_PI * 0.5, M_PI);
        cairo_arc(cr, x + rr, y + rr, rr, M_PI, M_PI * 1.5);
        cairo_close_path(cr);
    };

    // Soft internal drop shadow strictly inside widget allocation (zero Win32 GtkOverlay box artifacts)
    cairo_save(cr);
    for (int i = 3; i >= 1; --i) {
        const double spread = static_cast<double>(i);
        roundedPath(rx - spread * 0.55, ry + 1.0 + spread * 0.55, rw + spread * 1.1, rh + spread * 0.7,
                    radius + spread * 0.45);
        const double alpha = dark ? (0.14 / i) : (0.045 / i);
        cairo_set_source_rgba(cr, dark ? 0.0 : 0.059, dark ? 0.0 : 0.090, dark ? 0.0 : 0.165, alpha);
        cairo_fill(cr);
    }

    roundedPath(rx, ry, rw, rh, radius);
    if (dark) {
        cairo_set_source_rgba(cr, 0x22 / 255.0, 0x28 / 255.0, 0x34 / 255.0, 0.99);
    } else {
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.99);
    }
    cairo_fill_preserve(cr);

    if (dark) {
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14);
    } else {
        cairo_set_source_rgb(cr, 0xD3 / 255.0, 0xDC / 255.0, 0xE8 / 255.0);
    }
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    cairo_restore(cr);
    return FALSE;
}

void PdfFloatingToolbox::ensureScrollListeners() {
    if (this->hAdjWatched || this->vAdjWatched || !this->theMainWindow || !this->theMainWindow->getXournal()) {
        return;
    }
    GtkWidget* xojW = this->theMainWindow->getXournal()->getWidget();
    GtkWidget* sw = xojW ? gtk_widget_get_ancestor(xojW, GTK_TYPE_SCROLLED_WINDOW) : nullptr;
    if (!sw) {
        return;
    }
    if (GtkAdjustment* hadj = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(sw))) {
        this->hAdjWatched = static_cast<GtkAdjustment*>(g_object_ref(hadj));
        this->hAdjHandlerId = g_signal_connect(hadj, "value-changed", G_CALLBACK(onScrollAdjChanged), this);
    }
    if (GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(sw))) {
        this->vAdjWatched = static_cast<GtkAdjustment*>(g_object_ref(vadj));
        this->vAdjHandlerId = g_signal_connect(vadj, "value-changed", G_CALLBACK(onScrollAdjChanged), this);
    }
}

void PdfFloatingToolbox::disconnectScrollListeners() {
    if (this->hAdjWatched) {
        if (this->hAdjHandlerId != 0 && g_signal_handler_is_connected(this->hAdjWatched, this->hAdjHandlerId)) {
            g_signal_handler_disconnect(this->hAdjWatched, this->hAdjHandlerId);
        }
        g_object_unref(this->hAdjWatched);
        this->hAdjWatched = nullptr;
        this->hAdjHandlerId = 0;
    }
    if (this->vAdjWatched) {
        if (this->vAdjHandlerId != 0 && g_signal_handler_is_connected(this->vAdjWatched, this->vAdjHandlerId)) {
            g_signal_handler_disconnect(this->vAdjWatched, this->vAdjHandlerId);
        }
        g_object_unref(this->vAdjWatched);
        this->vAdjWatched = nullptr;
        this->vAdjHandlerId = 0;
    }
}

void PdfFloatingToolbox::onScrollAdjChanged(GtkAdjustment*, gpointer userData) {
    auto* self = static_cast<PdfFloatingToolbox*>(userData);
    if (!self || self->isHidden() || !self->hasOpenScrollBaseline) {
        return;
    }
    XournalView* xoj = self->theMainWindow ? self->theMainWindow->getXournal() : nullptr;
    ScrollHandling* sh = xoj ? xoj->getScrollHandling() : nullptr;
    if (!sh) {
        return;
    }
    const auto scroll = sh->getPosition();
    const double dy = std::abs(scroll.y - self->openScrollY);
    const double dx = std::abs(scroll.x - self->openScrollX);
    GtkWidget* refWin = self->theMainWindow ? self->theMainWindow->getWindow() : nullptr;
    const double dismissThresh = StudioDpi::dp(38.0, refWin);
    if (dy > dismissThresh || dx > dismissThresh * 1.4) {
        self->hide();
    } else if (self->overlay) {
        self->basePlacementValid = false;
        gtk_widget_queue_allocate(GTK_WIDGET(self->overlay.get()));
    }
}

PdfElemSelection* PdfFloatingToolbox::getSelection() const { return this->pdfElemSelection.get(); }
bool PdfFloatingToolbox::hasSelection() const { return this->getSelection() != nullptr; }

void PdfFloatingToolbox::clearSelection() { this->pdfElemSelection.reset(); }

auto PdfFloatingToolbox::newSelection(double x, double y) -> const PdfElemSelection* {
    this->pdfElemSelection = std::make_unique<PdfElemSelection>(x, y, this->theMainWindow->getControl());
    return this->pdfElemSelection.get();
}

void PdfFloatingToolbox::show(int x, int y) {
    xoj_assert(this->getSelection());
    this->position = {x, y};
    // Always use active highlighter color with 40% opacity defaults for clean Multiply highlights
    this->color = theMainWindow->getXournal()->getControl()->getToolHandler()->getTool(TOOL_HIGHLIGHTER).getColor();
    this->show();
}

bool PdfFloatingToolbox::triggerTranslate(bool hideToolbox) {
    if (!this->pdfElemSelection) {
        return false;
    }
    const std::string text = this->pdfElemSelection->getSelectedText();
    if (text.empty()) {
        return triggerAskAi(hideToolbox);
    }
    auto* pop = this->theMainWindow->getTranslatePopover();
    if (!pop) {
        return false;
    }
    const size_t pdfPageNr = this->pdfElemSelection->getSelectionPageNr();
    const size_t pageIdx = this->theMainWindow->getXournal()->getCurrentPage();
    const auto rects = this->pdfElemSelection->getSelectedTextRects();
    XojPdfRectangle anchor{100.0, 100.0, 300.0, 120.0};
    if (!rects.empty()) {
        anchor = rects.front();
        for (const auto& r: rects) {
            anchor.x1 = std::min(anchor.x1, std::min(r.x1, r.x2));
            anchor.y1 = std::min(anchor.y1, std::min(r.y1, r.y2));
            anchor.x2 = std::max(anchor.x2, std::max(r.x1, r.x2));
            anchor.y2 = std::max(anchor.y2, std::max(r.y1, r.y2));
        }
    }
    int wx = this->position.x;
    int wy = this->position.y;
    GtkWidget* scrolledWindow =
            gtk_widget_get_ancestor(this->theMainWindow->getXournal()->getWidget(), GTK_TYPE_SCROLLED_WINDOW);
    if (scrolledWindow) {
        gtk_widget_translate_coordinates(scrolledWindow, GTK_WIDGET(this->overlay.get()), wx, wy, &wx, &wy);
    }
    if (hideToolbox) {
        this->hide();
    }
    pop->showForSelection(pageIdx, pdfPageNr, text, anchor, wx, wy);
    return true;
}

bool PdfFloatingToolbox::triggerAskAi(bool hideToolbox) {
    if (!this->pdfElemSelection) {
        return false;
    }
    const std::string text = this->pdfElemSelection->getSelectedText();
    const bool isRectMode = (this->pdfElemSelection->getToolType() == ToolType::TOOL_SELECT_PDF_TEXT_RECT);
    const size_t pdfPageNr = this->pdfElemSelection->getSelectionPageNr();
    const size_t pageIdx = this->theMainWindow->getXournal()->getCurrentPage();
    const auto rects = this->pdfElemSelection->getSelectedTextRects();
    XojPdfRectangle anchor = this->pdfElemSelection->getBounds();
    if (!rects.empty()) {
        anchor = rects.front();
        for (const auto& r: rects) {
            anchor.x1 = std::min(anchor.x1, std::min(r.x1, r.x2));
            anchor.y1 = std::min(anchor.y1, std::min(r.y1, r.y2));
            anchor.x2 = std::max(anchor.x2, std::max(r.x1, r.x2));
            anchor.y2 = std::max(anchor.y2, std::max(r.y1, r.y2));
        }
    }
    int wx = this->position.x;
    int wy = this->position.y;
    GtkWidget* scrolledWindow =
            gtk_widget_get_ancestor(this->theMainWindow->getXournal()->getWidget(), GTK_TYPE_SCROLLED_WINDOW);
    if (scrolledWindow) {
        gtk_widget_translate_coordinates(scrolledWindow, GTK_WIDGET(this->overlay.get()), wx, wy, &wx, &wy);
    }

    if (isRectMode || text.empty()) {
        if (hideToolbox) {
            this->hide();
        }
        if (this->theMainWindow->triggerVisionAskForPdfRect(pageIdx, pdfPageNr, anchor, text, wx, wy)) {
            return true;
        }
        if (text.empty()) {
            return false;
        }
    }

    auto* pop = this->theMainWindow->getTranslatePopover();
    if (!pop) {
        return false;
    }
    if (hideToolbox) {
        this->hide();
    }
    pop->showAiForSelection(pageIdx, pdfPageNr, text, anchor, wx, wy);
    return true;
}

void PdfFloatingToolbox::askAiCb(GtkButton*, PdfFloatingToolbox* pft) {
    if (pft) {
        pft->triggerAskAi(true);
    }
}

bool PdfFloatingToolbox::applySelectionMarkup(PdfMarkupKind kind) {
    if (!this->pdfElemSelection) {
        return false;
    }
    createTextMarkup(kind);
    userCancelSelection();
    return true;
}

bool PdfFloatingToolbox::copySelectionAndClear() {
    if (!this->pdfElemSelection) {
        return false;
    }
    copyTextToClipboard();
    userCancelSelection();
    return true;
}

void PdfFloatingToolbox::openHighlightColorMenu(GtkWidget* anchorWidget, const GdkEvent* ev) {
    Settings* s = (this->theMainWindow && this->theMainWindow->getControl())
                          ? this->theMainWindow->getControl()->getSettings()
                          : nullptr;
    if (!s || !anchorWidget) {
        return;
    }
    GtkWidget* menu = gtk_menu_new();
    if (this->theMainWindow && this->theMainWindow->isDarkTheme()) {
        gtk_style_context_add_class(gtk_widget_get_style_context(menu), "darkMode");
    }
    struct SwCtx {
        PdfFloatingToolbox* self;
        uint32_t col;
    };
    for (const auto& sw: ToolHandler::HIGHLIGHTER_SWATCHES) {
        GtkWidget* mi = gtk_menu_item_new_with_label(sw.name);
        auto onSw = +[](GtkMenuItem*, gpointer cp) {
            auto* c = static_cast<SwCtx*>(cp);
            c->self->theMainWindow->getControl()->getSettings()->setPdfTextMarkupColor(
                    static_cast<uint32_t>(c->col) | 0xFF000000U);
            c->self->refreshHighlightColorDot();
        };
        g_signal_connect_data(
                mi, "activate", G_CALLBACK(onSw),
                new SwCtx{this, static_cast<uint32_t>(sw.color)},
                [](gpointer cp, GClosure*) { delete static_cast<SwCtx*>(cp); }, GConnectFlags(0));
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    const bool hlFirst = s->isPdfToolboxHighlightFirst();
    GtkWidget* miOrder = gtk_menu_item_new_with_label(hlFirst ? "将「翻译」排在首位" : "将「高亮」排在首位");
    g_signal_connect(miOrder, "activate",
                     G_CALLBACK(+[](GtkMenuItem*, gpointer cp) {
                         auto* selfPtr = static_cast<PdfFloatingToolbox*>(cp);
                         Settings* st = selfPtr->theMainWindow->getControl()->getSettings();
                         st->setPdfToolboxHighlightFirst(!st->isPdfToolboxHighlightFirst());
                         selfPtr->applyPillOrder();
                     }),
                     this);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), miOrder);

    gtk_widget_show_all(menu);
    g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), nullptr);
    gtk_menu_popup_at_widget(GTK_MENU(menu), anchorWidget, GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, ev);
}

void PdfFloatingToolbox::translateCb(GtkButton*, PdfFloatingToolbox* pft) {
    if (pft) {
        pft->triggerTranslate();
    }
}

void PdfFloatingToolbox::setColor(Color color) {
    this->color = color;
    if (!this->theMainWindow || !this->theMainWindow->getControl()) {
        return;
    }
    Control* ctrl = this->theMainWindow->getControl();
    Settings* s = ctrl->getSettings();
    ToolHandler* th = ctrl->getToolHandler();
    const bool updateMarkupColor =
            !this->isHidden() || this->hasSelection() || (th && th->getToolType() == TOOL_HIGHLIGHTER);
    if (s && updateMarkupColor) {
        s->setPdfTextMarkupColor(static_cast<uint32_t>(color) | 0xFF000000U);
        refreshHighlightColorDot();
    }
}

void PdfFloatingToolbox::hide() {
    if (isHidden() && !this->animShowing) {
        return;
    }
    this->animShowing = false;
    if (this->overlay && this->floatingToolbox) {
        gtk_overlay_set_overlay_pass_through(this->overlay.get(), this->floatingToolbox, TRUE);
    }
    if (isReduceMotionEnabled() || !this->floatingToolbox || !gtk_widget_get_mapped(this->floatingToolbox)) {
        stopRevealAnim();
        this->revealProgress = 0.0;
        this->revealOpacity = 0.0;
        if (this->floatingToolbox) {
            gtk_widget_set_opacity(this->floatingToolbox, 0.0);
            gtk_widget_hide(this->floatingToolbox);
        }
        return;
    }
    stopRevealAnim();
    this->animFromProgress = this->revealProgress;
    this->animFromOpacity = std::clamp(this->revealOpacity, 0.0, 1.0);
    this->animStartUs = g_get_monotonic_time();
    this->animTickId = gtk_widget_add_tick_callback(
            this->floatingToolbox,
            +[](GtkWidget* w, GdkFrameClock* clk, gpointer p) -> gboolean {
                auto* self = static_cast<PdfFloatingToolbox*>(p);
                const double ms =
                        static_cast<double>(StudioSpring::frameTimeUs(clk) - self->animStartUs) / 1000.0;
                const double rawT = std::clamp(ms / 95.0, 0.0, 1.0);
                const double inv = 1.0 - rawT;
                const double ease = 1.0 - inv * inv * inv;
                self->revealProgress = self->animFromProgress * (1.0 - ease);
                self->revealOpacity = std::clamp(self->animFromOpacity * (1.0 - ease), 0.0, 1.0);
                gtk_widget_set_opacity(w, self->revealOpacity);
                if (rawT >= 1.0) {
                    self->revealProgress = 0.0;
                    self->revealOpacity = 0.0;
                    self->animTickId = 0;
                    gtk_widget_hide(w);
                    return G_SOURCE_REMOVE;
                }
                return G_SOURCE_CONTINUE;
            },
            this, nullptr);
}

auto PdfFloatingToolbox::getOverlayPosition(GtkOverlay* overlay, GtkWidget* widget, GdkRectangle* allocation,
                                            PdfFloatingToolbox* self) -> gboolean {
    if (widget != self->floatingToolbox) {
        return false;
    }
    GtkWidget* refWin = self->theMainWindow ? self->theMainWindow->getWindow() : nullptr;
    GtkWidget* scrolledWindow =
            gtk_widget_get_ancestor(self->theMainWindow->getXournal()->getWidget(), GTK_TYPE_SCROLLED_WINDOW);
    const int swW = scrolledWindow ? gtk_widget_get_allocated_width(scrolledWindow) : 1200;
    const int swH = scrolledWindow ? gtk_widget_get_allocated_height(scrolledWindow) : 800;

    if (self->basePlacementValid && (swW != self->cachedSwW || swH != self->cachedSwH)) {
        self->basePlacementValid = false;
    }

    if (!self->basePlacementValid) {
        const int gap = StudioDpi::dp(14.0, refWin);
        const int sidePad = StudioDpi::dp(10.0, refWin);
        int topPad = StudioDpi::dp(8.0, refWin);
        if (self->theMainWindow && self->theMainWindow->isTopPillVisible()) {
            topPad = std::max(topPad, self->theMainWindow->getTopPillClearance() + StudioDpi::dp(6.0, refWin));
        }
        const int botPad = StudioDpi::dp(12.0, refWin);
        const int sideGap = StudioDpi::dp(14.0, refWin);

        GtkRequisition natural{};
        gtk_widget_get_preferred_size(widget, nullptr, &natural);
        const int pw = std::min(natural.width, std::max(StudioDpi::dp(160.0, refWin), swW - sidePad * 2));
        const int ph = natural.height;

        // Prefer blank space centered above the FULL selection bounding box so we never cover
        // the adjacent column in two-column papers (fixes ReaderQA report issue).
        int sx = self->position.x;
        int sy = self->position.y;
        bool usedBbox = false;
        if (self->pdfElemSelection && scrolledWindow) {
            const auto rects = self->pdfElemSelection->getSelectedTextRects();
            XournalView* xoj = self->theMainWindow->getXournal();
            const size_t curPage = xoj ? xoj->getCurrentPage() : npos;
            XojPageView* pv = (xoj && curPage != npos) ? xoj->getViewFor(curPage) : nullptr;
            ScrollHandling* sh = xoj ? xoj->getScrollHandling() : nullptr;
            if (!rects.empty() && pv && sh) {
                double x1 = std::min(rects.front().x1, rects.front().x2);
                double y1 = std::min(rects.front().y1, rects.front().y2);
                double x2 = std::max(rects.front().x1, rects.front().x2);
                double y2 = std::max(rects.front().y1, rects.front().y2);
                for (const auto& r: rects) {
                    x1 = std::min(x1, std::min(r.x1, r.x2));
                    y1 = std::min(y1, std::min(r.y1, r.y2));
                    x2 = std::max(x2, std::max(r.x1, r.x2));
                    y2 = std::max(y2, std::max(r.y1, r.y2));
                }
                const double zoom = xoj->getZoom();
                const auto scroll = sh->getPosition();
                const auto pagePix = pv->getPixelPosition();
                auto toVpRect = [&](double rx1, double ry1, double rx2, double ry2) -> GdkRectangle {
                    const int px1 = pagePix.x - static_cast<int>(std::lround(scroll.x)) +
                                    static_cast<int>(std::lround(std::min(rx1, rx2) * zoom));
                    const int py1 = pagePix.y - static_cast<int>(std::lround(scroll.y)) +
                                    static_cast<int>(std::lround(std::min(ry1, ry2) * zoom));
                    const int px2 = pagePix.x - static_cast<int>(std::lround(scroll.x)) +
                                    static_cast<int>(std::lround(std::max(rx1, rx2) * zoom));
                    const int py2 = pagePix.y - static_cast<int>(std::lround(scroll.y)) +
                                    static_cast<int>(std::lround(std::max(ry1, ry2) * zoom));
                    return {px1, py1, std::max(1, px2 - px1), std::max(1, py2 - py1)};
                };
                const GdkRectangle selBox = toVpRect(x1, y1, x2, y2);
                const int vx1 = selBox.x;
                const int vy1 = selBox.y;
                const int vx2 = selBox.x + selBox.width;
                const int vy2 = selBox.y + selBox.height;

                std::vector<GdkRectangle> obstacles;
                obstacles.push_back(selBox);
                PageRef pg = pv->getPage();
                for (const auto& mk: pg->getTextMarkups()) {
                    for (const auto& q: mk.quads) {
                        obstacles.push_back(toVpRect(q.x1, q.y1, q.x2, q.y2));
                    }
                }
                for (const auto& nt: pg->getStickyNotes()) {
                    obstacles.push_back(toVpRect(nt.x, nt.y, nt.x + 24.0, nt.y + 24.0));
                }
                if (self->theMainWindow && self->theMainWindow->getFloatingHud()) {
                    const int hudW = std::min(swW, StudioDpi::dp(420.0, refWin));
                    const int hudH = StudioDpi::dp(68.0, refWin);
                    obstacles.push_back({swW - hudW, swH - hudH, hudW, hudH});
                }
                if (self->theMainWindow) {
                    if (GtkWidget* lassoPill = self->theMainWindow->getLassoAiPillForTest();
                        lassoPill && gtk_widget_get_visible(lassoPill)) {
                        GtkAllocation la{};
                        gtk_widget_get_allocation(lassoPill, &la);
                        if (la.width > 0 && la.height > 0) {
                            obstacles.push_back({la.x, la.y, la.width, la.height});
                        }
                    }
                }

                const int minX = sidePad;
                const int maxX = std::max(minX, swW - pw - sidePad);
                const int minY = topPad;
                const int maxY = std::max(minY, swH - ph - botPad);

                auto overlapArea = [&](int cx, int cy) -> long long {
                    long long sum = 0;
                    for (const auto& ob: obstacles) {
                        const int ix1 = std::max(cx, ob.x);
                        const int iy1 = std::max(cy, ob.y);
                        const int ix2 = std::min(cx + pw, ob.x + ob.width);
                        const int iy2 = std::min(cy + ph, ob.y + ob.height);
                        if (ix2 > ix1 && iy2 > iy1) {
                            sum += static_cast<long long>(ix2 - ix1) * static_cast<long long>(iy2 - iy1);
                        }
                    }
                    return sum;
                };

                const int cxMid = (vx1 + vx2 - pw) / 2;
                const int aboveY = vy1 - ph - gap;
                const int belowY = vy2 + gap;
                if (self->lockedPlacementSide == 0) {
                    if (belowY <= maxY) {
                        self->lockedPlacementSide = 1;
                    } else if (aboveY >= minY) {
                        self->lockedPlacementSide = -1;
                    } else {
                        self->lockedPlacementSide = ((swH - vy2) >= vy1) ? 1 : -1;
                    }
                }
                const int preferredY = (self->lockedPlacementSide >= 0) ? belowY : aboveY;
                std::vector<std::pair<int, int>> candidates = {
                        {cxMid, preferredY},
                        {vx1, preferredY},
                        {vx2 - pw, preferredY},
                        {vx1 - pw - sideGap, vy1},
                        {vx2 + sideGap, vy1},
                };

                bool foundZero = false;
                long long bestScore = (1LL << 60);
                int bestX = std::clamp(cxMid, minX, maxX);
                int bestY = std::clamp(preferredY, minY, maxY);
                for (const auto& [rawX, rawY]: candidates) {
                    if (rawY < minY || rawY > maxY) {
                        continue;
                    }
                    const int cx = std::clamp(rawX, minX, maxX);
                    const int cy = std::clamp(rawY, minY, maxY);
                    const long long area = overlapArea(cx, cy);
                    if (area == 0 && !foundZero) {
                        bestX = cx;
                        bestY = cy;
                        bestScore = 0;
                        foundZero = true;
                        break;
                    }
                    if (area < bestScore) {
                        bestScore = area;
                        bestX = cx;
                        bestY = cy;
                    }
                }
                sx = bestX;
                sy = bestY;
                usedBbox = true;
            }
        }

        if (!usedBbox) {
            bool rightOK = self->position.x + pw + gap <= swW;
            bool bottomOK = self->position.y - ph - gap >= topPad;
            sx = rightOK ? self->position.x : std::max(sidePad, self->position.x - pw);
            sy = bottomOK ? self->position.y - ph - gap : self->position.y + gap;
        }

        sy = std::clamp(sy, topPad, std::max(topPad, swH - botPad - ph));
        self->cachedBaseX = sx;
        self->cachedBaseY = sy;
        self->cachedBaseW = pw;
        self->cachedBaseH = ph;
        self->cachedSwW = swW;
        self->cachedSwH = swH;
        self->basePlacementValid = true;
    }

    const int slideDir = (self->lockedPlacementSide >= 0) ? -1 : 1;
    const int offsetPx = slideDir * static_cast<int>(
                                            std::lround((1.0 - self->revealProgress) * StudioDpi::dp(7.0, refWin)));
    self->lastAppliedOffsetPx = offsetPx;

    allocation->width = self->cachedBaseW;
    allocation->height = self->cachedBaseH;
    allocation->x = self->cachedBaseX;
    allocation->y = std::clamp(self->cachedBaseY + offsetPx, 2, std::max(2, swH - self->cachedBaseH - 2));
    if (scrolledWindow) {
        gtk_widget_translate_coordinates(scrolledWindow, GTK_WIDGET(overlay), allocation->x, allocation->y,
                                         &allocation->x, &allocation->y);
    }
    return true;
}

void PdfFloatingToolbox::userCancelSelection() {
    this->pdfElemSelection.reset();
    this->hide();
}

void PdfFloatingToolbox::highlightCb(GtkButton*, PdfFloatingToolbox* pft) {
    pft->createTextMarkup(PdfMarkupKind::Highlight);
    pft->userCancelSelection();
}

void PdfFloatingToolbox::copyTextCb(GtkButton*, PdfFloatingToolbox* pft) {
    pft->copyTextToClipboard();
    pft->userCancelSelection();
}

void PdfFloatingToolbox::underlineCb(GtkButton*, PdfFloatingToolbox* pft) {
    pft->createTextMarkup(PdfMarkupKind::Underline);
    pft->userCancelSelection();
}

void PdfFloatingToolbox::strikethroughCb(GtkButton*, PdfFloatingToolbox* pft) {
    pft->createTextMarkup(PdfMarkupKind::StrikeOut);
    pft->userCancelSelection();
}

void PdfFloatingToolbox::createTextMarkup(PdfMarkupKind kind) {
    if (!this->pdfElemSelection) {
        return;
    }
    const size_t pdfPageNo = this->pdfElemSelection->getSelectionPageNr();
    const size_t currentPage = this->theMainWindow->getXournal()->getCurrentPage();

    auto* control = this->theMainWindow->getControl();
    Document* doc = control->getDocument();
    doc->lock_shared();
    const bool pageMatch = currentPage < doc->getPageCount() && doc->getPage(currentPage)->getPdfPageNr() == pdfPageNo;
    doc->unlock_shared();
    if (!pageMatch) {
        g_warning("The current page's PDF page is not the same as the PDF page of the selection!");
        return;
    }

    const auto textRects = this->pdfElemSelection->getSelectedTextRects();
    if (textRects.empty()) {
        return;
    }

    ToolHandler* th = control->getToolHandler();
    Color markupColor = th->getTool(TOOL_HIGHLIGHTER).getColor();
    double opacity = 0.40;
    if (kind == PdfMarkupKind::Highlight) {
        if (Settings* s = control->getSettings()) {
            markupColor = Color(s->getPdfTextMarkupColor());
        } else {
            markupColor = th->getTool(TOOL_HIGHLIGHTER).getColor();
        }
        opacity = std::clamp(static_cast<double>(th->getHighlighterOpacityAlpha()) / 255.0, 0.20, 0.70);
    } else {
        ToolType activeType = th->getLastWritingToolType();
        markupColor = (activeType == TOOL_PEN) ? th->getTool(TOOL_PEN).getColor()
                                               : th->getTool(TOOL_HIGHLIGHTER).getColor();
        if (kind == PdfMarkupKind::StrikeOut) {
            // Default near-black pen ink turns strikeout into a muddy black bar over dark text; use vermilion red.
            if (markupColor.red < 75 && markupColor.green < 85 && markupColor.blue < 105) {
                markupColor = Color(0xFFD9383AU);
            }
            opacity = 0.86;
        } else {
            opacity = 0.94;
        }
    }
    markupColor.alpha = 0xFFU;

    std::string quote = this->pdfElemSelection->getSelectedText();
    for (char& ch: quote) {
        if (ch == '\r' || ch == '\n') {
            ch = ' ';
        }
    }

    static uint64_t s_markupSeq = 0;
    ++s_markupSeq;
    std::time_t now = std::time(nullptr);
    auto* tm = std::gmtime(&now);
    char dateBuf[32]{};
    if (tm) {
        std::strftime(dateBuf, sizeof(dateBuf), "D:%Y%m%d%H%M%SZ", tm);
    }

    const char* kindPrefix = (kind == PdfMarkupKind::Highlight) ? "hl"
                             : (kind == PdfMarkupKind::Underline) ? "ul"
                                                                  : "so";
    std::ostringstream idOss;
    idOss << "xopp-" << kindPrefix << "-p" << currentPage << "-" << static_cast<long long>(now) << "-" << s_markupSeq;

    PdfTextMarkup m;
    m.id = idOss.str();
    m.kind = kind;
    m.color = markupColor;
    m.opacity = opacity;
    m.quoteText = std::move(quote);
    m.author = "";
    m.modDate = dateBuf;
    m.fromExternalPdf = false;
    m.dirty = true;
    m.quads.reserve(textRects.size());
    for (const auto& r: textRects) {
        m.quads.push_back({std::min(r.x1, r.x2), std::min(r.y1, r.y2), std::max(r.x1, r.x2), std::max(r.y1, r.y2)});
    }

    PageRef page = control->getCurrentPage();
    doc->lock();
    page->addOrUpdateTextMarkup(m);
    doc->unlock();

    const char* desc = (kind == PdfMarkupKind::Highlight) ? "添加文本高亮"
                       : (kind == PdfMarkupKind::Underline) ? "添加文本下划线"
                                                            : "添加文本删除线";
    control->getUndoRedoHandler()->addUndoAction(
            std::make_unique<TextMarkupUndoAction>(page, std::nullopt, m, desc));

    page->firePageChanged();
    if (this->theMainWindow) {
        this->theMainWindow->refreshAnnotationsSidebar();
    }
}

void PdfFloatingToolbox::show() {
    ensureScrollListeners();
    this->lockedPlacementSide = 0;
    this->basePlacementValid = false;
    this->lastAppliedOffsetPx = 0;
    this->hasOpenScrollBaseline = false;
    if (XournalView* xoj = this->theMainWindow ? this->theMainWindow->getXournal() : nullptr) {
        if (ScrollHandling* sh = xoj->getScrollHandling()) {
            const auto pos = sh->getPosition();
            this->openScrollX = pos.x;
            this->openScrollY = pos.y;
            this->hasOpenScrollBaseline = true;
        }
    }
    this->animShowing = true;
    if (this->overlay && this->floatingToolbox) {
        gtk_overlay_set_overlay_pass_through(this->overlay.get(), this->floatingToolbox, FALSE);
    }
    gtk_widget_show(this->floatingToolbox);
    if (this->pillBox) {
        gtk_widget_show_all(this->pillBox);
    }
    if (isReduceMotionEnabled() || !gtk_widget_get_realized(this->floatingToolbox)) {
        stopRevealAnim();
        this->revealProgress = 1.0;
        this->revealOpacity = 1.0;
        gtk_widget_set_opacity(this->floatingToolbox, 1.0);
        return;
    }
    stopRevealAnim();
    this->revealProgress = 0.0;
    this->revealOpacity = 0.0;
    this->animFromProgress = 0.0;
    this->animFromOpacity = 0.0;
    gtk_widget_set_opacity(this->floatingToolbox, 0.0);
    if (this->overlay) {
        gtk_widget_queue_allocate(GTK_WIDGET(this->overlay.get()));
    }
    this->animStartUs = g_get_monotonic_time();
    this->animTickId = gtk_widget_add_tick_callback(
            this->floatingToolbox,
            +[](GtkWidget* w, GdkFrameClock* clk, gpointer p) -> gboolean {
                auto* self = static_cast<PdfFloatingToolbox*>(p);
                const double ms =
                        static_cast<double>(StudioSpring::frameTimeUs(clk) - self->animStartUs) / 1000.0;
                const double sec = std::max(0.0, ms / 1000.0);
                self->revealProgress = StudioSpring::sample(sec, StudioSpring::Float);
                self->revealOpacity = std::clamp(ms / 110.0, 0.0, 1.0);
                gtk_widget_set_opacity(w, self->revealOpacity);
                GtkWidget* refWin = self->theMainWindow ? self->theMainWindow->getWindow() : nullptr;
                const int slideDir = (self->lockedPlacementSide >= 0) ? -1 : 1;
                const int offsetPx = slideDir * static_cast<int>(
                                                        std::lround((1.0 - self->revealProgress) *
                                                                    StudioDpi::dp(7.0, refWin)));
                if (self->overlay && offsetPx != self->lastAppliedOffsetPx) {
                    gtk_widget_queue_allocate(GTK_WIDGET(self->overlay.get()));
                }
                if (ms >= 260.0) {
                    self->revealProgress = 1.0;
                    self->revealOpacity = 1.0;
                    gtk_widget_set_opacity(w, 1.0);
                    if (self->overlay && self->lastAppliedOffsetPx != 0) {
                        gtk_widget_queue_allocate(GTK_WIDGET(self->overlay.get()));
                    }
                    self->animTickId = 0;
                    return G_SOURCE_REMOVE;
                }
                return G_SOURCE_CONTINUE;
            },
            this, nullptr);
}

void PdfFloatingToolbox::copyTextToClipboard() {
    GtkClipboard* clipboard = gtk_widget_get_clipboard(this->theMainWindow->getWindow());
    if (const std::string& text = this->pdfElemSelection->getSelectedText(); !text.empty()) {
        gtk_clipboard_set_text(clipboard, text.c_str(), -1);
    }
}

void PdfFloatingToolbox::createStrokes(PdfMarkerStyle position, PdfMarkerStyle width, int markerOpacity) {
    const size_t pdfPageNo = this->pdfElemSelection->getSelectionPageNr();
    const size_t currentPage = theMainWindow->getXournal()->getCurrentPage();

    // Get the PDF page that the current page corresponds to.
    // It should be the same as the PDF page of the selection.
    auto doc = this->theMainWindow->getControl()->getDocument();
    doc->lock_shared();
    const size_t pdfPageOfCurrentPage = doc->getPage(currentPage)->getPdfPageNr();
    doc->unlock_shared();

    if (pdfPageOfCurrentPage != pdfPageNo) {
        // There's probably a bug that violates our assumptions, so no-op.
        g_warning("The current page's PDF page is not the same as the PDF page of the selection!");
        return;
    }

    const auto textRects = this->pdfElemSelection->getSelectedTextRects();
    if (textRects.empty()) {
        return;
    }

    auto* control = this->theMainWindow->getControl();
    PageRef page = control->getCurrentPage();
    Layer* layer = page->getSelectedLayer();
    const auto layerId = page->getSelectedLayerId();
    if (!page->isLayerVisible(layerId) || (layer && layer->isLocked())) {
        if (this->theMainWindow) {
            const bool isLock = layer && layer->isLocked() && page->isLayerVisible(layerId);
            this->theMainWindow->showQuickToolToast(
                    isLock ? "当前图层已锁定，请先解锁或切换图层" : "当前图层已隐藏，请先显示或切换图层",
                    Color(0xFFF59E0BU), false);
        }
        return;
    }

    Range dirtyRange;
    std::vector<ElementPtr> strokes;
    for (XojPdfRectangle rect: textRects) {
        const double topOfLine = std::min(rect.y1, rect.y2);
        const double middleOfLine = (rect.y1 + rect.y2) / 2;
        const double bottomOfLine = std::max(rect.y1, rect.y2);
        const double rectWidth = std::abs(rect.y2 - rect.y1);

        // the center line position of stroke
        const double h = position == PdfMarkerStyle::POS_TEXT_BOTTOM ? bottomOfLine :
                         position == PdfMarkerStyle::POS_TEXT_MIDDLE ? middleOfLine :
                                                                       topOfLine;
        // the width of stroke
        const double w = width == PdfMarkerStyle::WIDTH_TEXT_LINE ? 1 : rectWidth;

        auto stroke = std::make_unique<Stroke>();
        stroke->setColor(this->color);
        stroke->setFill(markerOpacity);
        stroke->setToolType(StrokeTool::HIGHLIGHTER);
        stroke->setWidth(w);
        stroke->addPoint(Point(rect.x1, h, -1));
        stroke->addPoint(Point(rect.x2, h, -1));
        stroke->setStrokeCapStyle(StrokeCapStyle::BUTT);

        dirtyRange.addPoint(rect.x1, h - 0.5 * w);
        dirtyRange.addPoint(rect.x2, h + 0.5 * w);

        strokes.push_back(std::move(stroke));
    }

    std::vector<const Element*> strokePtrs(strokes.size());
    std::transform(strokes.begin(), strokes.end(), strokePtrs.begin(), [](auto& e) { return e.get(); });

    doc->lock();
    for (auto&& s: strokes) {
        layer->addElement(std::move(s));
    }
    doc->unlock();
    page->fireElementsChanged(strokePtrs, dirtyRange);

    auto undoAct = std::make_unique<GroupUndoAction>();
    for (auto* stroke: strokePtrs) {
        undoAct->addAction(std::make_unique<InsertUndoAction>(page, layer, stroke));
    }
    control->getUndoRedoHandler()->addUndoAction(std::move(undoAct));
}

void PdfFloatingToolbox::switchSelectTypeCb(GtkButton* button, PdfFloatingToolbox* pft) {
    if (!pft || !pft->pdfElemSelection) {
        return;
    }
    ToolType type = pft->theMainWindow->getControl()->getToolHandler()->getToolType();

    type = type == ToolType::TOOL_SELECT_PDF_TEXT_LINEAR ? ToolType::TOOL_SELECT_PDF_TEXT_RECT :
                                                           ToolType::TOOL_SELECT_PDF_TEXT_LINEAR;

    pft->theMainWindow->getControl()->selectTool(type);

    pft->pdfElemSelection->setToolType(type);
    pft->pdfElemSelection->finalizeSelection(PdfElemSelection::selectionStyleForToolType(type));
}

bool PdfFloatingToolbox::isHidden() const {
    return !gtk_widget_is_visible(this->floatingToolbox) || !this->animShowing;
}
