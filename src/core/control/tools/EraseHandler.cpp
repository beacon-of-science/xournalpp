#include "EraseHandler.h"

#include <algorithm>  // for min, max
#include <cmath>      // for ceil, hypot
#include <memory>     // for make_unique, unique_ptr
#include <utility>    // for move
#include <vector>     // for vector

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

    const double prevX = this->lastErasePos.has_value() ? this->lastErasePos->x : x;
    const double prevY = this->lastErasePos.has_value() ? this->lastErasePos->y : y;
    const double minX = std::min(prevX, x) - this->halfEraserSize;
    const double maxX = std::max(prevX, x) + this->halfEraserSize;
    const double minY = std::min(prevY, y) - this->halfEraserSize;
    const double maxY = std::max(prevY, y) + this->halfEraserSize;
    const xoj::util::Rectangle<double> sweepRect(minX, minY, maxX - minX, maxY - minY);

    const bool isDeleteStroke = (this->handler->getEraserType() == ERASER_TYPE_DELETE_STROKE);
    Layer* l = page->getSelectedLayer();

    for (Element* e: xoj::refElementContainer(l->getElements())) {
        if (e->getType() != ELEMENT_STROKE || !e->getBoundingBox().intersects(sweepRect)) {
            continue;
        }
        auto* s = static_cast<Stroke*>(e);
        if (!isDeleteStroke && !s->isFlatHighlighterNib()) {
            // Exact continuous capsule Euclidean collision (eliminates 41.4% 45-deg box corner overflow and fast-drag gaps)
            eraseStroke(l, s, x, y, rerenderRange, this->lastErasePos);
            continue;
        }

        // Delete-stroke and anisotropic flat-nib highlighters sweep adaptively with exact disk / rounded-rect tests
        bool deleted = false;
        if (this->lastErasePos.has_value()) {
            const Point prev = *this->lastErasePos;
            const double dist = std::hypot(x - prev.x, y - prev.y);
            const double step = std::max(0.5, 0.35 * this->halfEraserSize);
            if (dist > step) {
                const int n = std::min(512, static_cast<int>(std::ceil(dist / step)));
                for (int i = 1; i < n; ++i) {
                    const double t = static_cast<double>(i) / static_cast<double>(n);
                    if (eraseStroke(l, s, prev.x + (x - prev.x) * t, prev.y + (y - prev.y) * t, rerenderRange,
                                    std::nullopt)) {
                        deleted = true;
                        break;
                    }
                }
            }
        }
        if (!deleted) {
            eraseStroke(l, s, x, y, rerenderRange, std::nullopt);
        }
    }

    this->lastErasePos = Point(x, y);

    if (!rerenderRange.empty()) {
        this->view->rerenderRange(rerenderRange);
    }
}

bool EraseHandler::eraseStroke(Layer* l, Stroke* s, double x, double y, Range& range,
                               const std::optional<Point>& segmentStart) {
    if (this->handler && this->handler->getSettings() && this->handler->getSettings()->isEraserHighlighterOnly() &&
        s->getToolType() != StrokeTool::HIGHLIGHTER) {
        return false;
    }
    ErasableStroke* erasable = s->getErasable();
    if (!erasable) {
        if (this->handler->getEraserType() == ERASER_TYPE_DELETE_STROKE) {
            if (!s->intersects(x, y, halfEraserSize)) {
                return false;
            }

            // delete the entire stroke
            this->doc->lock();
            auto [stroke, pos] = l->removeElement(s);
            this->doc->unlock();

            if (pos == -1) {
                return false;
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
            return true;
        } else {  // Default eraser
            auto pos = l->indexOf(s);
            if (pos == -1) {
                return false;
            }

            const double paddingCoeff = PADDING_COEFFICIENT_CAP[s->getStrokeCapStyle()];
            const bool flatNib = s->isFlatHighlighterNib();
            const double thickBoost =
                    (!flatNib && s->getToolType() == StrokeTool::HIGHLIGHTER) ? (0.42 * s->getWidth()) : 0.0;
            const double effHalf = halfEraserSize + thickBoost;
            const double hx = flatNib ? Stroke::flatNibHalfWidth(s->getWidth()) : 0.0;
            const double hy = flatNib ? Stroke::flatNibHalfHeight(s->getWidth()) : 0.0;
            const PaddedBox paddedEraserBox{{x, y}, effHalf, effHalf + paddingCoeff * s->getWidth(), hx, hy,
                                              flatNib ? std::nullopt : segmentStart};
            auto intersectionParameters = s->intersectWithPaddedBox(paddedEraserBox);

            if (intersectionParameters.empty()) {
                return false;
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
            return false;
        }
        const double paddingCoeff = PADDING_COEFFICIENT_CAP[s->getStrokeCapStyle()];
        const bool flatNib = s->isFlatHighlighterNib();
        const double thickBoost =
                (!flatNib && s->getToolType() == StrokeTool::HIGHLIGHTER) ? (0.42 * s->getWidth()) : 0.0;
        const double effHalf = halfEraserSize + thickBoost;
        const double hx = flatNib ? Stroke::flatNibHalfWidth(s->getWidth()) : 0.0;
        const double hy = flatNib ? Stroke::flatNibHalfHeight(s->getWidth()) : 0.0;
        const PaddedBox paddedEraserBox{{x, y}, effHalf, effHalf + paddingCoeff * s->getWidth(), hx, hy,
                                          flatNib ? std::nullopt : segmentStart};
        erasable->erase(paddedEraserBox, range);
    }
    return false;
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
