#include "EraseHandler.h"

#include <memory>   // for make_unique, unique_ptr
#include <utility>  // for move
#include <vector>   // for vector

#include <gdk/gdk.h>  // for GdkRectangle
#include <glib.h>     // for gint

#include "control/ToolEnums.h"            // for ERASER_TYPE_DELETE_STROKE
#include "control/ToolHandler.h"          // for ToolHandler
#include "control/settings/Settings.h"    // for Settings
#include "gui/LegacyRedrawable.h"         // for Redrawable
#include "model/Document.h"               // for Document
#include "model/Element.h"                // for Element, ELEMENT_STROKE
#include "model/Layer.h"                  // for Layer
#include "model/Stroke.h"                 // for Stroke
#include "model/XojPage.h"                // for XojPage
#include "model/eraser/ErasableStroke.h"  // for ErasableStroke
#include "model/eraser/PaddedBox.h"       // for PaddedBox
#include "undo/DeleteUndoAction.h"        // for DeleteUndoAction
#include "undo/EraseUndoAction.h"         // for EraseUndoAction
#include "undo/UndoRedoHandler.h"         // for UndoRedoHandler
#include "util/Range.h"                   // for Range
#include "util/SmallVector.h"             // for SmallVector

EraseHandler::EraseHandler(UndoRedoHandler* undo, Document* doc, const PageRef& page, ToolHandler* handler,
                           LegacyRedrawable* view):
        page(page),
        handler(handler),
        view(view),
        doc(doc),
        undo(undo),
        eraseDeleteUndoAction(nullptr),
        eraseUndoAction(nullptr),
        halfEraserSize(0) {}

EraseHandler::~EraseHandler() {
    if (this->eraseDeleteUndoAction) {
        this->finalize();
    }
}

/**
 * Handle eraser event: "Delete Stroke" and "Standard", Whiteout is not handled here
 */
void EraseHandler::erase(double x, double y) {
    this->halfEraserSize = this->handler->getThickness();
    Range rerenderRange;

    // Continuous capsule sweep interpolation between frames so fast strokes never leave dashed gaps
    if (this->lastErasePos.has_value()) {
        const Point prev = *this->lastErasePos;
        const double dist = std::hypot(x - prev.x, y - prev.y);
        const double step = std::max(0.6, 0.35 * this->halfEraserSize);
        if (dist > step) {
            const int n = std::min(64, static_cast<int>(std::ceil(dist / step)));
            for (int i = 1; i < n; ++i) {
                const double t = static_cast<double>(i) / static_cast<double>(n);
                eraseSinglePoint(prev.x + (x - prev.x) * t, prev.y + (y - prev.y) * t, rerenderRange);
            }
        }
    }
    eraseSinglePoint(x, y, rerenderRange);
    this->lastErasePos = Point(x, y);

    if (!rerenderRange.empty()) {
        this->view->rerenderRange(rerenderRange);
    }
}

void EraseHandler::eraseSinglePoint(double x, double y, Range& rerenderRange) {
    xoj::util::Rectangle<double> eraserRect(x - halfEraserSize, y - halfEraserSize, 2 * halfEraserSize,
                                            2 * halfEraserSize);

    Layer* l = page->getSelectedLayer();

    for (Element* e: xoj::refElementContainer(l->getElements())) {
        if (e->getType() == ELEMENT_STROKE && e->getBoundingBox().intersects(eraserRect)) {
            eraseStroke(l, dynamic_cast<Stroke*>(e), x, y, rerenderRange);
        }
    }
}

void EraseHandler::eraseStroke(Layer* l, Stroke* s, double x, double y, Range& range) {
    if (this->handler && this->handler->getSettings() && this->handler->getSettings()->isEraserHighlighterOnly() &&
        s->getToolType() != StrokeTool::HIGHLIGHTER) {
        return;
    }
    ErasableStroke* erasable = s->getErasable();
    if (!erasable) {
        if (this->handler->getEraserType() == ERASER_TYPE_DELETE_STROKE) {
            if (!s->intersects(x, y, halfEraserSize)) {
                // The stroke does not intersect the eraser square
                return;
            }

            // delete the entire stroke
            this->doc->lock();
            auto [stroke, pos] = l->removeElement(s);
            this->doc->unlock();

            if (pos == -1) {
                return;
            }
            range = range.unite(Range(s->getBoundingBox()));

            // removed the if statement - this prevents us from putting multiple elements into a
            // stroke erase operation, but it also prevents the crashing and layer issues!
            if (!this->eraseDeleteUndoAction) {
                auto eraseDel = std::make_unique<DeleteUndoAction>(this->page, true);
                // Todo check dangerous: this->eraseDeleteUndoAction could be a dangling reference
                this->eraseDeleteUndoAction = eraseDel.get();
                this->undo->addUndoAction(std::move(eraseDel));
            }

            this->eraseDeleteUndoAction->addElement(l, std::move(stroke), pos);
        } else {  // Default eraser
            auto pos = l->indexOf(s);
            if (pos == -1) {
                return;
            }

            const double paddingCoeff = PADDING_COEFFICIENT_CAP[s->getStrokeCapStyle()];
            // Include part of thick stroke half-width so thick highlighter edges respond to the eraser immediately
            const double thickBoost = (s->getToolType() == StrokeTool::HIGHLIGHTER) ? (0.42 * s->getWidth()) : 0.0;
            const double effHalf = halfEraserSize + thickBoost;
            const PaddedBox paddedEraserBox{{x, y}, effHalf, effHalf + paddingCoeff * s->getWidth()};
            auto intersectionParameters = s->intersectWithPaddedBox(paddedEraserBox);

            if (intersectionParameters.empty()) {
                // The stroke does not intersect the eraser square
                return;
            }

            if (this->eraseUndoAction == nullptr) {
                auto eraseUndo = std::make_unique<EraseUndoAction>(this->page);
                // Todo check dangerous: this->eraseDeleteUndoAction could be a dangling reference
                this->eraseUndoAction = eraseUndo.get();
                this->undo->addUndoAction(std::move(eraseUndo));
            }

            doc->lock();
            erasable = new ErasableStroke(*s);
            s->setErasable(erasable);
            doc->unlock();
            this->eraseUndoAction->addOriginal(l, s, pos);
            erasable->beginErasure(intersectionParameters, range);
        }
    } else {
        /**
         * This stroke has already been touched by the eraser
         * (Necessarily the default eraser)
         */
        auto pos = l->indexOf(s);
        if (pos == -1) {
            return;
        }
        const double paddingCoeff = PADDING_COEFFICIENT_CAP[s->getStrokeCapStyle()];
        const double thickBoost = (s->getToolType() == StrokeTool::HIGHLIGHTER) ? (0.42 * s->getWidth()) : 0.0;
        const double effHalf = halfEraserSize + thickBoost;
        const PaddedBox paddedEraserBox{{x, y}, effHalf, effHalf + paddingCoeff * s->getWidth()};
        erasable->erase(paddedEraserBox, range);
    }
}

void EraseHandler::finalize() {
    this->lastErasePos.reset();
    if (this->eraseUndoAction) {
        this->eraseUndoAction->finalize();
        this->eraseUndoAction = nullptr;
    } else if (this->eraseDeleteUndoAction) {
        this->eraseDeleteUndoAction = nullptr;
    }
}
