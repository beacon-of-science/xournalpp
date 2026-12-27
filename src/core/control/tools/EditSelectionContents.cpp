#include "EditSelectionContents.h"

#include <algorithm>  // for min, max, transform
#include <cmath>      // for abs, isnan, floor, lround, isfinite
#include <cstdint>    // for uint64_t
#include <iterator>   // for back_insert_iterator
#include <limits>     // for numeric_limits
#include <memory>     // for make_unique, __shar...
#include <utility>

#include <glib.h>  // for g_idle_add, g_sourc...

#include "control/Control.h"                      // for Control
#include "control/settings/Settings.h"            // for Settings
#include "control/settings/ViewModes.h"
#include "control/tools/CursorSelectionType.h"    // for CURSOR_SELECTION_TO...
#include "gui/MainWindow.h"                       // for MainWindow
#include "gui/PageView.h"                         // for XojPageView
#include "gui/XournalView.h"                      // for XournalView
#include "model/Element.h"                        // for Element, Element::I...
#include "model/Image.h"                          // for Image
#include "model/Layer.h"                          // for Layer
#include "model/LineStyle.h"                      // for LineStyle
#include "model/Stroke.h"                         // for Stroke, StrokeTool...
#include "model/Text.h"                           // for Text
#include "model/XojPage.h"                        // for XojPage
#include "undo/ColorUndoAction.h"                 // for ColorUndoAction
#include "undo/DeleteUndoAction.h"                // for DeleteUndoAction
#include "undo/FillUndoAction.h"                  // for FillUndoAction
#include "undo/FontUndoAction.h"                  // for FontUndoAction
#include "undo/InsertUndoAction.h"                // for InsertsUndoAction
#include "undo/LineStyleUndoAction.h"             // for LineStyleUndoAction
#include "undo/MoveUndoAction.h"                  // for MoveUndoAction
#include "undo/RotateUndoAction.h"                // for RotateUndoAction
#include "undo/ScaleUndoAction.h"                 // for ScaleUndoAction
#include "undo/SizeUndoAction.h"                  // for SizeUndoAction
#include "undo/UndoRedoHandler.h"                 // for UndoRedoHandler
#include "util/Assert.h"                          // for xoj_assert
#include "util/glib_casts.h"                      // for wrap_v
#include "util/safe_casts.h"                      // for as_signed
#include "util/serializing/ObjectInputStream.h"   // for ObjectInputStream
#include "util/serializing/ObjectOutputStream.h"  // for ObjectOutputStream
#include "view/DocumentView.h"
#include "view/ElementContainerView.h"            // for ElementContainerView
#include "view/View.h"                            // for Context

class XojFont;

using std::vector;
using xoj::util::Rectangle;

EditSelectionContents::EditSelectionContents(Rectangle<double> bounds, Rectangle<double> snappedBounds,
                                             const PageRef& sourcePage, Layer* sourceLayer, XojPageView* sourceView):
        originalBounds(bounds),
        originalSnappedBounds(snappedBounds),
        lastBounds(bounds),
        lastSnappedBounds(snappedBounds),
        sourcePage(sourcePage),
        sourceLayer(sourceLayer),
        sourceView(sourceView) {

    this->restoreLineWidth =
            this->getSourceView()->getXournal()->getControl()->getSettings()->getRestoreLineWidthEnabled();
}

EditSelectionContents::~EditSelectionContents() {
    if (this->rescaleId) {
        g_source_remove(this->rescaleId);
        this->rescaleId = 0;
    }

    deleteViewBuffer();
}

/**
 * Add an element to the this selection
 */
void EditSelectionContents::addElement(ElementPtr e, Element::Index order) {
    xoj_assert(this->selected.size() == this->insertionOrder.size());
    this->selected.emplace_back(e.get());
    this->insertionOrder.emplace(std::upper_bound(this->insertionOrder.begin(), this->insertionOrder.end(), order),  //
                                 std::move(e), order);
}

void EditSelectionContents::replaceInsertionOrder(InsertionOrder newInsertionOrder) {
    this->selected.clear();
    this->selected.reserve(newInsertionOrder.size());
    std::transform(begin(newInsertionOrder), end(newInsertionOrder), std::back_inserter(this->selected),
                   [](auto const& e) { return e.e.get(); });
    this->insertionOrder = std::move(newInsertionOrder);
}

auto EditSelectionContents::stealInsertionOrder() -> InsertionOrder { return std::move(this->insertionOrder); }

/**
 * Returns all containing elements of this selection
 */
auto EditSelectionContents::getElementsView() const -> xoj::util::PointerContainerView<std::vector<Element*>> {
    return this->selected;
}

auto EditSelectionContents::getMutableElements() -> std::vector<Element*>& { return this->selected; }

void EditSelectionContents::forEachElement(std::function<void(const Element*)> f) const {
    for (auto const& e: this->selected) {
        f(e);
    }
}

/**
 * Returns the insert order of this selection
 */
auto EditSelectionContents::getInsertionOrder() const -> const InsertionOrder& { return this->insertionOrder; }

/**
 * Sets the tool size for pen or eraser, returs an undo action
 * (or nullptr if nothing is done)
 */
auto EditSelectionContents::setSize(double thicknessPen, double thicknessHighlighter, double thicknessEraser)
        -> UndoActionPtr {
    auto undo = std::make_unique<SizeUndoAction>(this->sourcePage, this->sourceLayer);

    bool found = false;

    for (Element* e: this->selected) {
        if (e->getType() == ELEMENT_STROKE) {
            auto* s = dynamic_cast<Stroke*>(e);
            StrokeTool tool = s->getToolType();

            double originalWidth = s->getWidth();

            size_t pointCount = s->getPointCount();
            vector<double> originalPressure = SizeUndoAction::getPressure(s);

            if (tool == StrokeTool::PEN) {
                s->setWidth(thicknessPen);
            } else if (tool == StrokeTool::HIGHLIGHTER) {
                s->setWidth(thicknessHighlighter);
            } else if (tool == StrokeTool::ERASER) {
                s->setWidth(thicknessEraser);
            }

            // scale the stroke
            double factor = s->getWidth() / originalWidth;
            s->scalePressure(factor);

            // save the new pressure
            vector<double> newPressure = SizeUndoAction::getPressure(s);

            undo->addStroke(s, originalWidth, s->getWidth(), originalPressure, newPressure, pointCount);
            found = true;
        }
    }

    if (found) {
        this->deleteViewBuffer();
        this->sourceView->getXournal()->repaintSelection();

        return undo;
    }

    return nullptr;
}

/**
 * Fills the stroke, return an undo action
 * (Or nullptr if nothing done, e.g. because there is only an image)
 */
auto EditSelectionContents::setFill(int alphaPen, int alphaHighligther) -> UndoActionPtr {
    auto undo = std::make_unique<FillUndoAction>(this->sourcePage, this->sourceLayer);

    bool found = false;

    for (Element* e: this->selected) {
        if (e->getType() == ELEMENT_STROKE) {
            auto* s = dynamic_cast<Stroke*>(e);
            StrokeTool tool = s->getToolType();
            int newFill = 128;

            if (tool == StrokeTool::PEN) {
                newFill = alphaPen;
            } else if (tool == StrokeTool::HIGHLIGHTER) {
                newFill = alphaHighligther;
            } else {
                continue;
            }

            if (newFill == s->getFill()) {
                continue;
            }

            bool originalFill = s->getFill();
            s->setFill(newFill);

            undo->addStroke(s, originalFill, newFill);
            found = true;
        }
    }

    if (found) {
        this->deleteViewBuffer();
        this->sourceView->getXournal()->repaintSelection();

        return undo;
    }

    return nullptr;
}

/**
 * Sets the font of all containing text elements, return an undo action
 * (or nullptr if there are no Text elements)
 */
auto EditSelectionContents::setFont(const XojFont& font) -> UndoActionPtr {
    auto undo = std::make_unique<FontUndoAction>(this->sourcePage, this->sourceLayer);
    bool foundOne = false;

    for (Element* e: this->selected) {
        if (e->getType() == ELEMENT_TEXT) {
            Text* t = dynamic_cast<Text*>(e);
            undo->addStroke(t, t->getFont(), font);
            t->setFont(font);
            foundOne = true;
        }
    }

    if (foundOne) {
        this->deleteViewBuffer();
        this->sourceView->getXournal()->repaintSelection();
        return undo;
    }

    return nullptr;
}

/**
 * Set the line style of all strokes, return an undo action
 * (Or nullptr if nothing done)
 */
auto EditSelectionContents::setLineStyle(LineStyle style) -> UndoActionPtr {
    auto undo = std::make_unique<LineStyleUndoAction>(this->sourcePage, this->sourceLayer);

    bool found = false;

    for (Element* e: this->selected) {
        if (e->getType() == ELEMENT_STROKE) {
            auto s = static_cast<Stroke*>(e);
            auto lastLineStyle = s->getLineStyle();
            s->setLineStyle(style);
            undo->addStroke(s, lastLineStyle, s->getLineStyle());

            found = true;
        }
    }

    if (found) {
        this->deleteViewBuffer();
        this->sourceView->getXournal()->repaintSelection();

        return undo;
    }

    return nullptr;
}

/**
 * Set the color of all elements, return an undo action
 * (Or nullptr if nothing done, e.g. because there is only an image)
 */
auto EditSelectionContents::setColor(Color color) -> UndoActionPtr {
    auto undo = std::make_unique<ColorUndoAction>(this->sourcePage, this->sourceLayer);

    bool found = false;

    for (Element* e: this->selected) {
        if (e->getType() == ELEMENT_TEXT || e->getType() == ELEMENT_STROKE) {
            auto lastColor = e->getColor();
            e->setColor(color);
            undo->addStroke(e, lastColor, e->getColor());

            found = true;
        }
    }

    if (found) {
        this->deleteViewBuffer();
        this->sourceView->getXournal()->repaintSelection();

        return undo;
    }

    return nullptr;
}

bool EditSelectionContents::setImageOpacity(double opacity) {
    bool changed = false;
    for (Element* e: this->selected) {
        if (e && e->getType() == ELEMENT_IMAGE) {
            static_cast<Image*>(e)->setOpacity(opacity);
            changed = true;
        }
    }
    if (changed) {
        this->deleteViewBuffer();
    }
    return changed;
}

auto EditSelectionContents::scaleStrokeWidthsRelative(double factor) -> UndoActionPtr {
    if (!std::isfinite(factor) || factor <= 0.05) {
        return nullptr;
    }
    auto undo = std::make_unique<SizeUndoAction>(this->sourcePage, this->sourceLayer);
    bool found = false;
    for (Element* e: this->selected) {
        if (e && e->getType() == ELEMENT_STROKE) {
            auto* s = static_cast<Stroke*>(e);
            const double origWidth = s->getWidth();
            const size_t pointCount = s->getPointCount();
            auto origPressure = SizeUndoAction::getPressure(s);
            const double nextWidth = std::clamp(origWidth * factor, 0.25, 120.0);
            s->setWidth(nextWidth);
            if (origWidth > 1e-6) {
                s->scalePressure(nextWidth / origWidth);
            }
            auto newPressure = SizeUndoAction::getPressure(s);
            undo->addStroke(s, origWidth, nextWidth, origPressure, newPressure, pointCount);
            found = true;
        }
    }
    if (found) {
        this->deleteViewBuffer();
        this->sourceView->getXournal()->repaintSelection();
        return undo;
    }
    return nullptr;
}

std::vector<std::pair<Image*, double>> EditSelectionContents::getImageOpacities() const {
    std::vector<std::pair<Image*, double>> out;
    for (Element* e: this->selected) {
        if (e && e->getType() == ELEMENT_IMAGE) {
            auto* img = static_cast<Image*>(e);
            out.emplace_back(img, img->getOpacity());
        }
    }
    return out;
}

/**
 * Fills the undo item if the selection is deleted
 * the selection is cleared after
 */
void EditSelectionContents::fillUndoItem(DeleteUndoAction* undo) {
    Layer* layer = this->sourceLayer;

    for (auto& [e, pos]: this->insertionOrder) {
        undo->addElement(layer, std::move(e), pos);
    }

    this->selected.clear();
    this->insertionOrder.clear();
}

/**
 * Callback to redrawing the buffer asynchron
 */
auto EditSelectionContents::repaintSelection(EditSelectionContents* selection) -> bool {
    // delete the selection buffer, force a redraw
    selection->deleteViewBuffer();
    selection->sourceView->getXournal()->repaintSelection();
    selection->rescaleId = 0;

    return false;
}

/**
 * Delete our internal View buffer,
 * it will be recreated when the selection is painted next time
 */
void EditSelectionContents::deleteViewBuffer() {
    if (this->crBuffer) {
        cairo_surface_destroy(this->crBuffer);
        this->crBuffer = nullptr;
    }
    this->bufferFlipX = false;
    this->bufferFlipY = false;
    this->inkEffects.clear();
}

InsertionOrder EditSelectionContents::makeMoveEffective(const xoj::util::Rectangle<double>& bounds,
                                                        const xoj::util::Rectangle<double>& snappedBounds) {
    // Prefer snappedBounds for scale ratio so the 12pt padding does not skew flips or small selections.
    const bool useSnappedScale = (snappedBounds.width != 0.0 && snappedBounds.height != 0.0 &&
                                  this->originalSnappedBounds.width > 1e-6 && this->originalSnappedBounds.height > 1e-6);
    double fx = useSnappedScale ? (snappedBounds.width / this->originalSnappedBounds.width)
                                : (bounds.width / this->originalBounds.width);
    double fy = useSnappedScale ? (snappedBounds.height / this->originalSnappedBounds.height)
                                : (bounds.height / this->originalBounds.height);

    bool scale = (std::abs(fx - 1.0) > 1e-9 || std::abs(fy - 1.0) > 1e-9);
    bool rotate = (std::abs(this->rotation) > std::numeric_limits<double>::epsilon());

    double mx = useSnappedScale ? (snappedBounds.x - this->originalSnappedBounds.x) : (bounds.x - this->originalBounds.x);
    double my = useSnappedScale ? (snappedBounds.y - this->originalSnappedBounds.y) : (bounds.y - this->originalBounds.y);
    double sx0 = useSnappedScale ? snappedBounds.x : bounds.x;
    double sy0 = useSnappedScale ? snappedBounds.y : bounds.y;

    bool move = mx != 0 || my != 0;

    for (auto&& [e, _]: this->insertionOrder) {
        if (move) {
            e->move(mx, my);
        }
        if (scale) {
            e->scale(sx0, sy0, fx, fy, 0, this->restoreLineWidth);
        }
        if (rotate) {
            e->rotate(snappedBounds.x + this->lastSnappedBounds.width / 2,
                      snappedBounds.y + this->lastSnappedBounds.height / 2, this->rotation);
        }
    }
    this->selected.clear();
    return std::move(this->insertionOrder);
}

auto EditSelectionContents::getOriginalX() const -> double { return this->originalBounds.x; }

auto EditSelectionContents::getOriginalY() const -> double { return this->originalBounds.y; }

auto EditSelectionContents::getOriginalBounds() const -> Rectangle<double> {
    return Rectangle<double>{this->originalBounds};
}

auto EditSelectionContents::getOriginalSnappedBounds() const -> Rectangle<double> {
    return Rectangle<double>{this->originalSnappedBounds};
}

void EditSelectionContents::negateLastRotation() {
    this->lastRotation = -this->lastRotation;
    this->rotation = -this->rotation;
}

auto EditSelectionContents::getSourceView() -> XojPageView* { return this->sourceView; }


void EditSelectionContents::updateContent(Rectangle<double> bounds, Rectangle<double> snappedBounds, double rotation,
                                          Layer* layer, const PageRef& targetPage, UndoRedoHandler* undo,
                                          CursorSelectionType type) {
    double mx = snappedBounds.x - this->lastSnappedBounds.x;
    double my = snappedBounds.y - this->lastSnappedBounds.y;
    bool move = mx != 0 || my != 0;

    this->rotation = rotation;

    double fx = snappedBounds.width / this->lastSnappedBounds.width;
    double fy = snappedBounds.height / this->lastSnappedBounds.height;

    bool rotate = (std::abs(this->rotation - this->lastRotation) > std::numeric_limits<double>::epsilon());
    bool scale = (snappedBounds.width != this->lastSnappedBounds.width ||
                  snappedBounds.height != this->lastSnappedBounds.height);

    if (type == CURSOR_SELECTION_MOVE && move) {
        undo->addUndoAction(std::make_unique<MoveUndoAction>(this->sourceLayer, this->sourcePage, this->selected, mx,
                                                             my, layer, targetPage));
    } else if (type == CURSOR_SELECTION_ROTATE && rotate) {
        undo->addUndoAction(std::make_unique<RotateUndoAction>(
                this->sourcePage, &this->selected, snappedBounds.x + snappedBounds.width / 2,
                snappedBounds.y + snappedBounds.height / 2, rotation - this->lastRotation));
        this->rotation = 0;             // reset rotation for next usage
        this->lastRotation = rotation;  // undo one rotation at a time.
    }
    if (scale) {
        // The coordinates of the center of the scaling operation. They depend on the scaling operation performed
        double px = this->lastSnappedBounds.x;
        double py = this->lastSnappedBounds.y;

        switch (type) {
            case CURSOR_SELECTION_TOP_LEFT:
                [[fallthrough]];
            case CURSOR_SELECTION_BOTTOM_LEFT:
                [[fallthrough]];
            case CURSOR_SELECTION_LEFT:
                px += this->lastSnappedBounds.width;
                break;
            default:
                break;
        }

        switch (type) {
            case CURSOR_SELECTION_TOP_LEFT:
                [[fallthrough]];
            case CURSOR_SELECTION_TOP_RIGHT:
                [[fallthrough]];
            case CURSOR_SELECTION_TOP:
                py += this->lastSnappedBounds.height;
                break;
            default:
                break;
        }
        // now px and py are the center of the scaling in the rotated coordinate system. We need to rotate them
        double cx = this->lastSnappedBounds.x + this->lastSnappedBounds.width / 2;
        double cy = this->lastSnappedBounds.y + this->lastSnappedBounds.height / 2;
        cairo_matrix_t rotMatrix;
        cairo_matrix_init_identity(&rotMatrix);
        cairo_matrix_translate(&rotMatrix, cx, cy);
        cairo_matrix_rotate(&rotMatrix, this->lastRotation);
        cairo_matrix_translate(&rotMatrix, -cx, -cy);
        cairo_matrix_transform_point(&rotMatrix, &px, &py);

        undo->addUndoAction(std::make_unique<ScaleUndoAction>(this->sourcePage, &this->selected, px, py, fx, fy,
                                                              this->lastRotation, restoreLineWidth));
    }

    this->lastBounds = bounds;
    this->lastSnappedBounds = snappedBounds;

    this->sourceLayer = layer;
    this->sourcePage = targetPage;
}

/**
 * paints the selection
 */
void EditSelectionContents::paintCleanUnrecolored(cairo_t* cr, double x, double y, double width, double height,
                                                  double zoom) {
    if (!cr || std::abs(this->originalBounds.width) < 1e-9 || std::abs(this->originalBounds.height) < 1e-9 ||
        std::abs(width) < 1e-9 || std::abs(height) < 1e-9 || zoom <= 0.0 || !std::isfinite(zoom)) {
        return;
    }
    const double tw = std::abs(width) * zoom;
    const double th = std::abs(height) * zoom;
    const double fx = width / this->originalBounds.width;
    const double fy = height / this->originalBounds.height;
    if (!std::isfinite(tw) || !std::isfinite(th) || !std::isfinite(fx) || !std::isfinite(fy) ||
        std::abs(fx) < 1e-9 || std::abs(fy) < 1e-9) {
        return;
    }
    const double relX = (this->relativeX == -9999999999) ? x : this->relativeX;
    const double relY = (this->relativeX == -9999999999) ? y : this->relativeY;
    const double drawX = std::floor(std::min(x, x + width) * zoom);
    const double drawY = std::floor(std::min(y, y + height) * zoom);
    const double dxRel = std::floor(relX * zoom);
    const double dyRel = std::floor(relY * zoom);

    cairo_save(cr);
    cairo_translate(cr, drawX, drawY);
    cairo_translate(cr, fx < 0.0 ? -width * zoom : 0.0, fy < 0.0 ? -height * zoom : 0.0);
    cairo_scale(cr, fx, fy);
    cairo_translate(cr, -dxRel, -dyRel);
    cairo_scale(cr, zoom, zoom);

    xoj::view::ElementContainerView view(this);
    auto drawCtx = xoj::view::Context::createDefault(cr);
    if (this->sourcePage) {
        drawCtx.highlighterOperator = this->sourcePage->getHighlighterOperator();
    }
    drawCtx.screenRecolor = std::nullopt;
    view.draw(drawCtx);
    cairo_restore(cr);
}

void EditSelectionContents::paint(cairo_t* cr, double x, double y, double rotation, double width, double height,
                                  double zoom, bool withSelectionEffects) {
    if (!cr || std::abs(this->originalBounds.width) < 1e-9 || std::abs(this->originalBounds.height) < 1e-9 ||
        std::abs(width) < 1e-9 || std::abs(height) < 1e-9 || zoom <= 0.0 || !std::isfinite(zoom)) {
        return;
    }

    const double tw = std::abs(width) * zoom;
    const double th = std::abs(height) * zoom;
    if (!std::isfinite(tw) || !std::isfinite(th)) {
        return;
    }

    const double fx = width / this->originalBounds.width;
    const double fy = height / this->originalBounds.height;
    if (!std::isfinite(fx) || !std::isfinite(fy) || std::abs(fx) < 1e-9 || std::abs(fy) < 1e-9) {
        return;
    }
    const bool wantFlipX = fx < 0.0;
    const bool wantFlipY = fy < 0.0;

    if (this->relativeX == -9999999999) {
        this->relativeX = x;
        this->relativeY = y;
    }

    if (std::abs(rotation) > std::numeric_limits<double>::epsilon()) {
        this->rotation = rotation;
    }

    // Validate float bounds before std::lround to prevent UB/overflow into int.
    const bool oversized = tw > 8192.0 || th > 8192.0 || (tw * th) > 16777216.0;

    const double drawX = std::floor(std::min(x, x + width) * zoom);
    const double drawY = std::floor(std::min(y, y + height) * zoom);

    auto makeDrawContext = [this](cairo_t* targetCr) {
        auto drawCtx = xoj::view::Context::createDefault(targetCr);
        if (this->sourcePage) {
            drawCtx.highlighterOperator = this->sourcePage->getHighlighterOperator();
        }
        if (this->sourceView && this->sourceView->getXournal() && this->sourceView->getXournal()->getControl()) {
            if (Settings* settings = this->sourceView->getXournal()->getControl()->getSettings()) {
                if (settings->getRecolorParameters().recolorizeMainView) {
                    drawCtx.screenRecolor = settings->getRecolorParameters().recolor;
                }
            }
        }
        return drawCtx;
    };

    auto fallbackVectorDraw = [&]() {
        cairo_save(cr);
        const double dxRel = std::floor(this->relativeX * zoom);
        const double dyRel = std::floor(this->relativeY * zoom);
        cairo_translate(cr, drawX, drawY);
        cairo_translate(cr, wantFlipX ? -width * zoom : 0.0, wantFlipY ? -height * zoom : 0.0);
        cairo_scale(cr, fx, fy);
        cairo_translate(cr, -dxRel, -dyRel);
        cairo_scale(cr, zoom, zoom);
        xoj::view::ElementContainerView view(this);
        auto drawCtx = makeDrawContext(cr);
        view.draw(drawCtx);
        cairo_restore(cr);
    };

    if (oversized) {
        if (this->rescaleId) {
            g_source_remove(this->rescaleId);
            this->rescaleId = 0;
        }
        this->deleteViewBuffer();
        fallbackVectorDraw();
        return;
    }

    const int wTarget = std::clamp(static_cast<int>(std::lround(tw)), 1, 8192);
    const int hTarget = std::clamp(static_cast<int>(std::lround(th)), 1, 8192);

    // Flip-sign changes must rebuild synchronously so the very first frame never flashes mirrored backwards.
    if (this->crBuffer != nullptr && (wantFlipX != this->bufferFlipX || wantFlipY != this->bufferFlipY)) {
        if (this->rescaleId) {
            g_source_remove(this->rescaleId);
            this->rescaleId = 0;
        }
        this->deleteViewBuffer();
    }

    if (this->crBuffer == nullptr) {
        this->crBuffer = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, wTarget, hTarget);
        if (!this->crBuffer || cairo_surface_status(this->crBuffer) != CAIRO_STATUS_SUCCESS) {
            this->deleteViewBuffer();
            fallbackVectorDraw();
            return;
        }
        this->bufferFlipX = wantFlipX;
        this->bufferFlipY = wantFlipY;

        cairo_t* cr2 = cairo_create(this->crBuffer);
        if (!cr2 || cairo_status(cr2) != CAIRO_STATUS_SUCCESS) {
            if (cr2) {
                cairo_destroy(cr2);
            }
            this->deleteViewBuffer();
            fallbackVectorDraw();
            return;
        }
        const double dxRel = std::floor(this->relativeX * zoom);
        const double dyRel = std::floor(this->relativeY * zoom);

        cairo_translate(cr2, wantFlipX ? -width * zoom : 0.0, wantFlipY ? -height * zoom : 0.0);
        cairo_scale(cr2, fx, fy);
        cairo_translate(cr2, -dxRel, -dyRel);
        cairo_scale(cr2, zoom, zoom);

        xoj::view::ElementContainerView view(this);
        auto drawCtx = makeDrawContext(cr2);
        view.draw(drawCtx);

        const cairo_status_t cr2Status = cairo_status(cr2);
        cairo_destroy(cr2);
        if (cr2Status != CAIRO_STATUS_SUCCESS || cairo_surface_status(this->crBuffer) != CAIRO_STATUS_SUCCESS) {
            this->deleteViewBuffer();
            fallbackVectorDraw();
            return;
        }
        ++this->bufferContentRevision;
    }

    const int wImg = std::max(1, cairo_image_surface_get_width(this->crBuffer));
    const int hImg = std::max(1, cairo_image_surface_get_height(this->crBuffer));

    const double sx = static_cast<double>(wTarget) / static_cast<double>(wImg);
    const double sy = static_cast<double>(hTarget) / static_cast<double>(hImg);

    // Rotation is applied by cr's transform matrix; scheduling buffer rebuilds on rotation causes an idle-loop storm.
    if (wTarget != wImg || hTarget != hImg) {
        if (!this->rescaleId) {
            this->rescaleId = g_idle_add(xoj::util::wrap_v<repaintSelection>, this);
        }
    }

    if (withSelectionEffects) {
        bool singleOpaqueImage = false;
        if (this->selected.size() == 1 && this->selected[0] && this->selected[0]->getType() == ELEMENT_IMAGE) {
            singleOpaqueImage = static_cast<const Image*>(this->selected[0])->getOpacity() >= 0.99;
        }

        GdkRGBA selectionColor{0.16, 0.37, 0.81, 1.0};
        bool darkUiActive = false;
        Color effectiveBgColor = Colors::white;
        if (this->sourcePage) {
            effectiveBgColor = this->sourcePage->getBackgroundColor();
        }
        if (this->sourceView) {
            selectionColor = this->sourceView->getSelectionColor();
            if (XournalView* xv = this->sourceView->getXournal()) {
                if (Control* ctrl = xv->getControl()) {
                    if (MainWindow* win = ctrl->getWindow()) {
                        darkUiActive = win->isDarkTheme();
                    }
                    if (Settings* settings = ctrl->getSettings()) {
                        const auto& recParams = settings->getRecolorParameters();
                        if (this->sourcePage && this->sourcePage->getBackgroundType().isPdfPage() &&
                            !recParams.recolorizeMainView) {
                            static constexpr Color kPaperColors[4] = {
                                    Color{0xFFFFFFFFU},
                                    Color{0xFFFFFEFAU},
                                    Color{0xFFF8F3E8U},
                                    Color{0xFFF1F3F5U},
                            };
                            const int themeIdx = std::clamp(settings->getReadingPaperTheme(), 0, 3);
                            if (themeIdx > 0 && effectiveBgColor.red > 245 && effectiveBgColor.green > 245 &&
                                effectiveBgColor.blue > 245) {
                                effectiveBgColor = kPaperColors[themeIdx];
                            }
                        }
                        if (recParams.recolorizeMainView) {
                            effectiveBgColor = recParams.recolor.convertColor(effectiveBgColor);
                        }
                    }
                }
            }
        }

        xoj::view::SelectionEffectInput effectIn;
        effectIn.contentWidthPx = wImg;
        effectIn.contentHeightPx = hImg;
        effectIn.flipX = this->bufferFlipX;
        effectIn.flipY = this->bufferFlipY;
        effectIn.singleOpaqueImage = singleOpaqueImage;
        effectIn.contentRevision = this->bufferContentRevision;
        effectIn.backdrop = xoj::view::SelectionInkEffects::classifyBackdrop(effectiveBgColor, darkUiActive);
        effectIn.selectionColor = selectionColor;

        if (this->inkEffects.ensureBuilt(this->crBuffer, effectIn)) {
            this->inkEffects.paintUnderlay(cr, drawX, drawY, sx, sy, rotation, effectIn);
        }
    }

    cairo_save(cr);
    cairo_translate(cr, drawX, drawY);
    cairo_scale(cr, sx, sy);
    cairo_set_source_surface(cr, this->crBuffer, 0.0, 0.0);
    cairo_paint(cr);
    cairo_restore(cr);
}

void EditSelectionContents::serialize(ObjectOutputStream& out) const {
    out.writeObject("EditSelectionContents");

    out.writeDouble(this->originalBounds.x);
    out.writeDouble(this->originalBounds.y);
    out.writeDouble(this->originalBounds.width);
    out.writeDouble(this->originalBounds.height);

    out.writeDouble(this->lastSnappedBounds.x);
    out.writeDouble(this->lastSnappedBounds.y);
    out.writeDouble(this->lastSnappedBounds.width);
    out.writeDouble(this->lastSnappedBounds.height);

    out.writeDouble(this->rotation);

    out.writeDouble(this->relativeX);
    out.writeDouble(this->relativeY);

    out.endObject();
}

void EditSelectionContents::readSerialized(ObjectInputStream& in) {
    in.readObject("EditSelectionContents");

    double originalX = in.readDouble();
    double originalY = in.readDouble();
    double originalW = in.readDouble();
    double originalH = in.readDouble();
    this->originalBounds = Rectangle<double>{originalX, originalY, originalW, originalH};

    double snappedX = in.readDouble();
    double snappedY = in.readDouble();
    double snappedW = in.readDouble();
    double snappedH = in.readDouble();
    this->lastSnappedBounds = Rectangle<double>{snappedX, snappedY, snappedW, snappedH};

    this->rotation = in.readDouble();

    this->relativeX = in.readDouble();
    this->relativeY = in.readDouble();

    in.endObject();
}
