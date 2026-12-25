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

    g_signal_connect(overlay, "get-child-position", G_CALLBACK(this->getOverlayPosition), this);

    g_signal_connect(theMainWindow->get("pdfTbHighlight"), "clicked", G_CALLBACK(this->highlightCb), this);
    g_signal_connect(theMainWindow->get("pdfTbCopyText"), "clicked", G_CALLBACK(this->copyTextCb), this);
    g_signal_connect(theMainWindow->get("pdfTbUnderline"), "clicked", G_CALLBACK(this->underlineCb), this);
    g_signal_connect(theMainWindow->get("pdfTbStrikethrough"), "clicked", G_CALLBACK(this->strikethroughCb), this);
    g_signal_connect(theMainWindow->get("pdfTbChangeType"), "clicked", G_CALLBACK(this->switchSelectTypeCb), this);

    // Rebuild legacy vertical GtkGrid inside GtkRevealer into a sleek horizontal pill:
    // [译 翻译 | 复制 | 高亮 | 下划线 | 删除线 | 切换框选]
    GtkWidget* btCopy = theMainWindow->get("pdfTbCopyText");
    GtkWidget* btHl = theMainWindow->get("pdfTbHighlight");
    GtkWidget* btUl = theMainWindow->get("pdfTbUnderline");
    GtkWidget* btSt = theMainWindow->get("pdfTbStrikethrough");
    GtkWidget* btChg = theMainWindow->get("pdfTbChangeType");

    GtkWidget* pillBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(pillBox), "modern-pdf-sel-pill");

    this->btnTranslate = gtk_button_new_with_label("翻译");
    gtk_button_set_relief(GTK_BUTTON(this->btnTranslate), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnTranslate, FALSE);
    gtk_widget_set_tooltip_text(this->btnTranslate, "学术语境翻译 (T / Ctrl+T)");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnTranslate), "pdf-sel-translate-btn");
    g_signal_connect(this->btnTranslate, "clicked", G_CALLBACK(this->translateCb), this);
    gtk_box_pack_start(GTK_BOX(pillBox), this->btnTranslate, FALSE, FALSE, 0);

    GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_margin_top(sep, 4);
    gtk_widget_set_margin_bottom(sep, 4);
    gtk_box_pack_start(GTK_BOX(pillBox), sep, FALSE, FALSE, 2);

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
            gtk_image_set_pixel_size(GTK_IMAGE(img), 22);
        }
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(btn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "pdf-sel-action-btn");
        gtk_box_pack_start(GTK_BOX(pillBox), btn, FALSE, FALSE, 0);
        g_object_unref(btn);
    };
    reparentBtn(btCopy);
    reparentBtn(btHl);
    reparentBtn(btUl);
    reparentBtn(btSt);
    reparentBtn(btChg);

    if (GTK_IS_BIN(this->floatingToolbox)) {
        if (GtkWidget* oldChild = gtk_bin_get_child(GTK_BIN(this->floatingToolbox))) {
            gtk_container_remove(GTK_CONTAINER(this->floatingToolbox), oldChild);
        }
        gtk_container_add(GTK_CONTAINER(this->floatingToolbox), pillBox);
    }
    gtk_widget_show_all(pillBox);

    this->clearSelection();
    this->hide();
}

PdfFloatingToolbox::~PdfFloatingToolbox() = default;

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

bool PdfFloatingToolbox::triggerTranslate() {
    if (!this->pdfElemSelection) {
        return false;
    }
    const std::string text = this->pdfElemSelection->getSelectedText();
    if (text.empty()) {
        return false;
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
    this->hide();
    pop->showForSelection(pageIdx, pdfPageNr, text, anchor, wx, wy);
    return true;
}

void PdfFloatingToolbox::translateCb(GtkButton*, PdfFloatingToolbox* pft) {
    if (pft) {
        pft->triggerTranslate();
    }
}

void PdfFloatingToolbox::setColor(Color color) { this->color = color; }

void PdfFloatingToolbox::hide() {
    if (isHidden())
        return;

    gtk_widget_hide(this->floatingToolbox);
}

auto PdfFloatingToolbox::getOverlayPosition(GtkOverlay* overlay, GtkWidget* widget, GdkRectangle* allocation,
                                            PdfFloatingToolbox* self) -> gboolean {
    if (widget != self->floatingToolbox) {
        return false;
    }
    GtkRequisition natural{};
    gtk_widget_get_preferred_size(widget, nullptr, &natural);
    allocation->width = natural.width;
    allocation->height = natural.height;

    GtkWidget* scrolledWindow =
            gtk_widget_get_ancestor(self->theMainWindow->getXournal()->getWidget(), GTK_TYPE_SCROLLED_WINDOW);
    const int swW = scrolledWindow ? gtk_widget_get_allocated_width(scrolledWindow) : 1200;
    const int swH = scrolledWindow ? gtk_widget_get_allocated_height(scrolledWindow) : 800;
    const int gap = 10;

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
            const int vx1 = pagePix.x - static_cast<int>(std::lround(scroll.x)) + static_cast<int>(std::lround(x1 * zoom));
            const int vy1 = pagePix.y - static_cast<int>(std::lround(scroll.y)) + static_cast<int>(std::lround(y1 * zoom));
            const int vx2 = pagePix.x - static_cast<int>(std::lround(scroll.x)) + static_cast<int>(std::lround(x2 * zoom));
            const int vy2 = pagePix.y - static_cast<int>(std::lround(scroll.y)) + static_cast<int>(std::lround(y2 * zoom));

            sx = std::clamp((vx1 + vx2 - allocation->width) / 2, 10, std::max(10, swW - allocation->width - 10));
            if (vy1 - allocation->height - gap >= 8) {
                sy = vy1 - allocation->height - gap;
            } else {
                sy = std::clamp(vy2 + gap, 8, std::max(8, swH - allocation->height - 12));
            }
            usedBbox = true;
        }
    }

    if (!usedBbox) {
        bool rightOK = self->position.x + allocation->width + gap <= swW;
        bool bottomOK = self->position.y - allocation->height - gap >= 8;
        sx = rightOK ? self->position.x : std::max(10, self->position.x - allocation->width);
        sy = bottomOK ? self->position.y - allocation->height - gap : self->position.y + gap;
    }

    allocation->x = sx;
    allocation->y = sy;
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
        markupColor = th->getTool(TOOL_HIGHLIGHTER).getColor();
        opacity = std::clamp(static_cast<double>(th->getHighlighterOpacityAlpha()) / 255.0, 0.20, 0.70);
    } else {
        ToolType activeType = th->getLastWritingToolType();
        markupColor = (activeType == TOOL_PEN) ? th->getTool(TOOL_PEN).getColor()
                                               : th->getTool(TOOL_HIGHLIGHTER).getColor();
        opacity = 0.94;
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
    gtk_widget_hide(this->floatingToolbox);  // force showing in new position
    gtk_widget_show_all(this->floatingToolbox);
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
    ToolType type = pft->theMainWindow->getControl()->getToolHandler()->getToolType();

    type = type == ToolType::TOOL_SELECT_PDF_TEXT_LINEAR ? ToolType::TOOL_SELECT_PDF_TEXT_RECT :
                                                           ToolType::TOOL_SELECT_PDF_TEXT_LINEAR;

    pft->theMainWindow->getControl()->selectTool(type);

    pft->pdfElemSelection->setToolType(type);
    pft->pdfElemSelection->finalizeSelection(PdfElemSelection::selectionStyleForToolType(type));
}

bool PdfFloatingToolbox::isHidden() const { return !gtk_widget_is_visible(this->floatingToolbox); }
