#include "SidebarAnnotationsPage.h"

#include <algorithm>
#include <cctype>
#include <string>

#include "control/Control.h"
#include "control/NavigationHistory.h"
#include "control/ScrollHandler.h"
#include "gui/MainWindow.h"
#include "gui/XournalView.h"
#include "model/Document.h"
#include "model/Layer.h"
#include "model/PageRef.h"
#include "model/Stroke.h"
#include "model/XojPage.h"
#include "undo/StickyNoteUndoAction.h"
#include "undo/UndoRedoHandler.h"

namespace {
std::string lowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
}  // namespace

SidebarAnnotationsPage::SidebarAnnotationsPage(Control* control): AbstractSidebarPage(control) {
    this->rootBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(this->rootBox, 8);
    gtk_widget_set_margin_end(this->rootBox, 8);
    gtk_widget_set_margin_top(this->rootBox, 8);
    gtk_widget_set_margin_bottom(this->rootBox, 8);

    GtkWidget* topRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    this->searchEntry = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->searchEntry), "筛选译注 / 页码…");
    gtk_widget_set_hexpand(this->searchEntry, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->searchEntry), "modern-toc-search");
    g_signal_connect(this->searchEntry, "search-changed",
                     G_CALLBACK(+[](GtkSearchEntry*, gpointer selfPtr) {
                         static_cast<SidebarAnnotationsPage*>(selfPtr)->rebuildList();
                     }),
                     this);

    this->countLabel = gtk_label_new("0 条");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->countLabel), "sidebar-annot-count");

    gtk_box_pack_start(GTK_BOX(topRow), this->searchEntry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(topRow), this->countLabel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->rootBox), topRow, FALSE, FALSE, 0);

    this->scrollWin = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->scrollWin), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(this->scrollWin, TRUE);

    this->listBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_add(GTK_CONTAINER(this->scrollWin), this->listBox);
    gtk_box_pack_start(GTK_BOX(this->rootBox), this->scrollWin, TRUE, TRUE, 0);
    gtk_widget_show_all(this->rootBox);
}

SidebarAnnotationsPage::~SidebarAnnotationsPage() = default;

void SidebarAnnotationsPage::enableSidebar() {
    this->enabled = true;
    rebuildList();
}

void SidebarAnnotationsPage::disableSidebar() { this->enabled = false; }

void SidebarAnnotationsPage::layout() {}

std::string SidebarAnnotationsPage::getName() { return "批注与译注"; }

std::string SidebarAnnotationsPage::getIconName() { return "xopp-sidebar-index"; }

bool SidebarAnnotationsPage::hasData() { return true; }

GtkWidget* SidebarAnnotationsPage::getWidget() { return this->rootBox; }

void SidebarAnnotationsPage::documentChanged(DocumentChangeType) {
    if (this->enabled) {
        rebuildList();
    }
}

void SidebarAnnotationsPage::selectPageNr(size_t, size_t) {}

void SidebarAnnotationsPage::rebuildList() {
    if (!this->listBox || !this->control || !this->control->getDocument()) {
        return;
    }

    GList* children = gtk_container_get_children(GTK_CONTAINER(this->listBox));
    for (GList* l = children; l != nullptr; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    const std::string filter = lowerAscii(gtk_entry_get_text(GTK_ENTRY(this->searchEntry)));
    Document* doc = this->control->getDocument();
    size_t totalItems = 0;

    struct JumpCtx {
        SidebarAnnotationsPage* self;
        size_t pageIdx;
        double topY;
    };
    struct DeleteCtx {
        SidebarAnnotationsPage* self;
        size_t pageIdx;
        std::string noteId;
    };

    doc->lock_shared();
    const size_t nPages = doc->getPageCount();
    for (size_t i = 0; i < nPages; ++i) {
        PageRef page = doc->getPage(i);
        // 1. Saved sticky/translation notes
        for (const auto& note: page->getStickyNotes()) {
            const std::string hay = lowerAscii(note.quoteText + " " + note.noteText + " " + std::to_string(i + 1));
            if (!filter.empty() && hay.find(filter) == std::string::npos) {
                continue;
            }
            ++totalItems;

            GtkWidget* outerRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
            gtk_style_context_add_class(gtk_widget_get_style_context(outerRow), "sidebar-annot-card");

            GtkWidget* cardBody = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            gtk_widget_set_hexpand(cardBody, TRUE);

            std::string badgeTxt = "第 " + std::to_string(i + 1) + " 页 · 译注便签";
            GtkWidget* lblPage = gtk_label_new(badgeTxt.c_str());
            gtk_label_set_xalign(GTK_LABEL(lblPage), 0.0f);
            gtk_style_context_add_class(gtk_widget_get_style_context(lblPage), "sidebar-annot-badge");
            gtk_box_pack_start(GTK_BOX(cardBody), lblPage, FALSE, FALSE, 0);

            if (!note.quoteText.empty()) {
                GtkWidget* qLbl = gtk_label_new(note.quoteText.c_str());
                gtk_label_set_xalign(GTK_LABEL(qLbl), 0.0f);
                gtk_label_set_ellipsize(GTK_LABEL(qLbl), PANGO_ELLIPSIZE_END);
                gtk_label_set_lines(GTK_LABEL(qLbl), 2);
                gtk_label_set_line_wrap(GTK_LABEL(qLbl), TRUE);
                gtk_style_context_add_class(gtk_widget_get_style_context(qLbl), "sidebar-annot-quote");
                gtk_box_pack_start(GTK_BOX(cardBody), qLbl, FALSE, FALSE, 0);
            }

            GtkWidget* nLbl = gtk_label_new(note.noteText.c_str());
            gtk_label_set_xalign(GTK_LABEL(nLbl), 0.0f);
            gtk_label_set_ellipsize(GTK_LABEL(nLbl), PANGO_ELLIPSIZE_END);
            gtk_label_set_lines(GTK_LABEL(nLbl), 3);
            gtk_label_set_line_wrap(GTK_LABEL(nLbl), TRUE);
            gtk_style_context_add_class(gtk_widget_get_style_context(nLbl), "sidebar-annot-body");
            gtk_box_pack_start(GTK_BOX(cardBody), nLbl, FALSE, FALSE, 0);

            GtkWidget* jumpBtn = gtk_button_new();
            gtk_button_set_relief(GTK_BUTTON(jumpBtn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(jumpBtn, FALSE);
            gtk_widget_set_hexpand(jumpBtn, TRUE);
            gtk_style_context_add_class(gtk_widget_get_style_context(jumpBtn), "sidebar-annot-jump");
            gtk_container_add(GTK_CONTAINER(jumpBtn), cardBody);
            g_signal_connect_data(
                    jumpBtn, "clicked",
                    G_CALLBACK(+[](GtkButton*, gpointer ptr) {
                        auto* ctx = static_cast<JumpCtx*>(ptr);
                        if (auto* nav = ctx->self->control->getNavigationHistory()) {
                            nav->recordNavPoint();
                        }
                        ctx->self->control->getScrollHandler()->scrollToPage(
                                ctx->pageIdx, XojPdfRectangle{0.0, ctx->topY, -1.0, ctx->topY + 1.0});
                    }),
                    new JumpCtx{this, i, std::max(0.0, note.y - 36.0)},
                    [](gpointer p, GClosure*) { delete static_cast<JumpCtx*>(p); }, GConnectFlags(0));

            GtkWidget* btnDel = gtk_button_new_with_label("×");
            gtk_button_set_relief(GTK_BUTTON(btnDel), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btnDel, FALSE);
            gtk_widget_set_valign(btnDel, GTK_ALIGN_START);
            gtk_style_context_add_class(gtk_widget_get_style_context(btnDel), "sidebar-annot-del");
            g_signal_connect_data(
                    btnDel, "clicked",
                    G_CALLBACK(+[](GtkButton*, gpointer ptr) {
                        auto* ctx = static_cast<DeleteCtx*>(ptr);
                        Document* d = ctx->self->control->getDocument();
                        PageRef targetPage;
                        std::optional<PdfStickyNote> prevNote;
                        d->lock();
                        if (ctx->pageIdx < d->getPageCount()) {
                            targetPage = d->getPage(ctx->pageIdx);
                            if (const auto* existing = targetPage->findStickyNoteById(ctx->noteId)) {
                                prevNote = *existing;
                            }
                            targetPage->removeStickyNote(ctx->noteId);
                        }
                        d->unlock();
                        if (targetPage && prevNote) {
                            ctx->self->control->getUndoRedoHandler()->addUndoAction(
                                    std::make_unique<StickyNoteUndoAction>(targetPage, prevNote, std::nullopt, "删除页内便签"));
                        }
                        if (ctx->self->control->getWindow() && ctx->self->control->getWindow()->getXournal()) {
                            gtk_widget_queue_draw(ctx->self->control->getWindow()->getXournal()->getWidget());
                        }
                        ctx->self->rebuildList();
                    }),
                    new DeleteCtx{this, i, note.id},
                    [](gpointer p, GClosure*) { delete static_cast<DeleteCtx*>(p); }, GConnectFlags(0));

            gtk_box_pack_start(GTK_BOX(outerRow), jumpBtn, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(outerRow), btnDel, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(this->listBox), outerRow, FALSE, FALSE, 0);
        }

        // 2. Summary row for pages with highlights or handwritten strokes
        size_t hlCount = 0;
        size_t inkCount = 0;
        for (const Layer* layer: page->getLayersView()) {
            for (const auto& elem: layer->getElementsView()) {
                if (elem->getType() == ELEMENT_STROKE) {
                    const auto* s = static_cast<const Stroke*>(elem);
                    if (s->getToolType() == StrokeTool::HIGHLIGHTER) {
                        ++hlCount;
                    } else {
                        ++inkCount;
                    }
                }
            }
        }
        if (hlCount > 0 || inkCount > 0) {
            std::string summary = "第 " + std::to_string(i + 1) + " 页 · ";
            if (hlCount > 0) summary += std::to_string(hlCount) + " 处高亮 ";
            if (inkCount > 0) summary += std::to_string(inkCount) + " 笔手写";
            if (!filter.empty() && lowerAscii(summary).find(filter) == std::string::npos) {
                continue;
            }
            ++totalItems;
            GtkWidget* btn = gtk_button_new_with_label(summary.c_str());
            gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btn, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), "sidebar-annot-summary");
            GtkWidget* child = gtk_bin_get_child(GTK_BIN(btn));
            if (GTK_IS_LABEL(child)) {
                gtk_label_set_xalign(GTK_LABEL(child), 0.0f);
            }
            g_signal_connect_data(
                    btn, "clicked",
                    G_CALLBACK(+[](GtkButton*, gpointer ptr) {
                        auto* ctx = static_cast<JumpCtx*>(ptr);
                        if (auto* nav = ctx->self->control->getNavigationHistory()) {
                            nav->recordNavPoint();
                        }
                        ctx->self->control->getScrollHandler()->scrollToPage(ctx->pageIdx);
                    }),
                    new JumpCtx{this, i, 0.0},
                    [](gpointer p, GClosure*) { delete static_cast<JumpCtx*>(p); }, GConnectFlags(0));
            gtk_box_pack_start(GTK_BOX(this->listBox), btn, FALSE, FALSE, 0);
        }
    }
    doc->unlock_shared();

    if (totalItems == 0) {
        GtkWidget* emptyLbl = gtk_label_new("暂无批注或译注\n阅读模式下划词点「译」并存为便签即可汇总在此");
        gtk_label_set_justify(GTK_LABEL(emptyLbl), GTK_JUSTIFY_CENTER);
        gtk_widget_set_margin_top(emptyLbl, 28);
        gtk_style_context_add_class(gtk_widget_get_style_context(emptyLbl), "sidebar-annot-empty");
        gtk_box_pack_start(GTK_BOX(this->listBox), emptyLbl, FALSE, FALSE, 0);
    }

    std::string cntTxt = std::to_string(totalItems) + " 条";
    gtk_label_set_text(GTK_LABEL(this->countLabel), cntTxt.c_str());
    gtk_widget_show_all(this->listBox);
}
