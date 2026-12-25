/*
 * Xournal++
 *
 * Undo/Redo action for native PDF text markup annotations (/Highlight, /Underline, /StrikeOut).
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <optional>
#include <string>
#include <utility>

#include "control/Control.h"
#include "gui/MainWindow.h"
#include "gui/XournalView.h"
#include "model/Document.h"
#include "model/XojPage.h"
#include "undo/UndoAction.h"

class TextMarkupUndoAction: public UndoAction {
public:
    TextMarkupUndoAction(PageRef page, std::optional<PdfTextMarkup> before, std::optional<PdfTextMarkup> after,
                         std::string desc = "编辑文本标记"):
            UndoAction("TextMarkupUndoAction"),
            before(std::move(before)),
            after(std::move(after)),
            desc(std::move(desc)) {
        this->page = std::move(page);
    }

    bool undo(Control* control) override {
        applyState(control, this->before, this->after);
        this->undone = true;
        return true;
    }

    bool redo(Control* control) override {
        applyState(control, this->after, this->before);
        this->undone = false;
        return true;
    }

    std::string getText() override { return this->desc; }

private:
    void applyState(Control* control, const std::optional<PdfTextMarkup>& target,
                    const std::optional<PdfTextMarkup>& previous) {
        if (!control || !this->page) {
            return;
        }
        Document* doc = control->getDocument();
        if (!doc) {
            return;
        }
        doc->lock();
        if (target.has_value()) {
            this->page->addOrUpdateTextMarkup(*target);
        } else if (previous.has_value()) {
            this->page->removeTextMarkup(previous->id);
        }
        doc->unlock();

        this->page->firePageChanged();
        if (auto* win = control->getWindow()) {
            win->refreshAnnotationsSidebar();
            if (auto* xoj = win->getXournal()) {
                gtk_widget_queue_draw(xoj->getWidget());
            }
        }
    }

    std::optional<PdfTextMarkup> before;
    std::optional<PdfTextMarkup> after;
    std::string desc;
};
