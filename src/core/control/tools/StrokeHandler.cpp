#include "StrokeHandler.h"

#include <algorithm>  // for max, min
#include <cmath>      // for ceil, pow, abs
#include <limits>     // for numeric_limits
#include <memory>     // for unique_ptr, mak...
#include <utility>    // for move
#include <vector>     // for vector

#include <gdk/gdk.h>  // for GdkEventKey

#include "control/Control.h"                          // for Control
#include "control/ToolEnums.h"                        // for DRAWING_TYPE_ST...
#include "control/ToolHandler.h"                      // for ToolHandler
#include "control/layer/LayerController.h"            // for LayerController
#include "control/settings/Settings.h"                // for Settings
#include "control/settings/SettingsEnums.h"           // for EmptyLastPageAppendType
#include "control/shaperecognizer/ShapeRecognizer.h"  // for ShapeRecognizer
#include "control/tools/InputHandler.h"               // for InputHandler::P...
#include "control/tools/SnapToGridInputHandler.h"     // for SnapToGridInput...
#include "gui/inputdevices/PositionInputData.h"       // for PositionInputData
#include "model/Document.h"                           // for Document
#include "model/Element.h"
#include "model/Layer.h"                                    // for Layer
#include "model/LineStyle.h"                                // for LineStyle
#include "model/Stroke.h"                                   // for Stroke, STROKE_...
#include "model/XojPage.h"                                  // for XojPage
#include "undo/InsertUndoAction.h"                          // for InsertUndoAction
#include "undo/RecognizerUndoAction.h"                      // for RecognizerUndoA...
#include "undo/UndoRedoHandler.h"                           // for UndoRedoHandler
#include "util/Assert.h"                                    // for xoj_assert
#include "util/DispatchPool.h"                              // for DispatchPool
#include "util/Range.h"                                     // for Range
#include "util/Rectangle.h"                                 // for Rectangle, util
#include "view/overlays/StrokeToolFilledHighlighterView.h"  // for StrokeToolFilledHighlighterView
#include "view/overlays/StrokeToolFilledView.h"             // for StrokeToolFilledView
#include "view/overlays/StrokeToolView.h"                   // for StrokeToolView

#include "StrokeStabilizer.h"  // for Base, get

using xoj::util::Rectangle;

StrokeHandler::StrokeHandler(Control* control, const PageRef& page):
        InputHandler(control, page),
        snappingHandler(control->getSettings()),
        stabilizer(StrokeStabilizer::get(control->getSettings())),
        viewPool(std::make_shared<xoj::util::DispatchPool<xoj::view::StrokeToolView>>()) {
    snappingHandler.setPageRef(page);
}

StrokeHandler::~StrokeHandler() { cancelHoldTimer(); }

void StrokeHandler::cancelHoldTimer() {
    if (this->holdTimerId != 0) {
        g_source_remove(this->holdTimerId);
        this->holdTimerId = 0;
    }
}

void StrokeHandler::armHoldTimer() {
    cancelHoldTimer();
    if (!this->control || !this->control->getSettings() || !this->control->getSettings()->isHoldToStraightenEnabled()) {
        return;
    }
    if (!this->stroke || this->holdSnappedLine) {
        return;
    }
    const auto st = this->stroke->getToolType();
    if (st != StrokeTool::PEN && st != StrokeTool::HIGHLIGHTER) {
        return;
    }
    this->holdTimerId = g_timeout_add(360, onHoldTimerFired, this);
}

gboolean StrokeHandler::onHoldTimerFired(gpointer userData) {
    auto* self = static_cast<StrokeHandler*>(userData);
    self->holdTimerId = 0;
    if (self->stroke && !self->holdSnappedLine) {
        self->trySnapToStraightLine();
    }
    return G_SOURCE_REMOVE;
}

bool StrokeHandler::trySnapToStraightLine() {
    if (!this->stroke) {
        return false;
    }
    const auto& pts = this->stroke->getPointVector();
    if (pts.size() < 4) {
        return false;
    }
    const Point p0 = pts.front();
    const Point p1 = pts.back();
    const double dx = p1.x - p0.x;
    const double dy = p1.y - p0.y;
    const double chord = std::hypot(dx, dy);
    if (chord < 22.0) {
        return false;
    }
    double pathLen = 0.0;
    double maxPerp = 0.0;
    for (size_t i = 1; i < pts.size(); ++i) {
        pathLen += pts[i].lineLengthTo(pts[i - 1]);
        const double perp = std::abs(dx * (pts[i].y - p0.y) - dy * (pts[i].x - p0.x)) / chord;
        maxPerp = std::max(maxPerp, perp);
    }

    // Reject sharp turns / corners so math symbols like square roots & hooks are never flattened
    int lastSegIdx = -1;
    double lastDx = 0.0;
    double lastDy = 0.0;
    double lastLen = 0.0;
    for (size_t i = 1; i < pts.size(); ++i) {
        const double sdx = pts[i].x - pts[lastSegIdx < 0 ? 0 : static_cast<size_t>(lastSegIdx)].x;
        const double sdy = pts[i].y - pts[lastSegIdx < 0 ? 0 : static_cast<size_t>(lastSegIdx)].y;
        const double slen = std::hypot(sdx, sdy);
        if (slen < 4.5) {
            continue;
        }
        if (lastLen >= 4.5) {
            const double cosAng = (sdx * lastDx + sdy * lastDy) / (slen * lastLen);
            if (cosAng < 0.15) {
                return false;
            }
        }
        lastDx = sdx;
        lastDy = sdy;
        lastLen = slen;
        lastSegIdx = static_cast<int>(i);
    }

    const bool isHighlighter = (this->stroke->getToolType() == StrokeTool::HIGHLIGHTER);
    const double rawAngleDeg = std::abs(std::atan2(dy, dx) * 180.0 / M_PI);
    const double nearHorizDeg = isHighlighter ? 4.5 : 3.5;
    const bool isNearHoriz = (rawAngleDeg <= nearHorizDeg || rawAngleDeg >= 180.0 - nearHorizDeg);
    const double perpTol = (isHighlighter && isNearHoriz) ? std::max(7.5, chord * 0.105) : std::max(5.5, chord * 0.085);
    const double lenTol = (isHighlighter && isNearHoriz) ? 1.26 : 1.22;
    if (pathLen > chord * lenTol || maxPerp > perpTol) {
        return false;
    }

    // Apply gentle horizontal / vertical snap
    Point endPt = p1;
    if (isNearHoriz) {
        endPt.y = p0.y;
    } else if (std::abs(rawAngleDeg - 90.0) <= 3.5) {
        endPt.x = p0.x;
    }

    this->preSnapPoints = pts;
    this->holdSnappedLine = true;
    this->holdAnchorStart = p0;
    this->holdSnappedWidth = this->hasPressure ? this->stroke->getAvgPressure() : Point::NO_PRESSURE;

    this->stroke->deletePointsFrom(0);
    const double w = this->hasPressure ? this->holdSnappedWidth : Point::NO_PRESSURE;
    this->stroke->addPoint(Point(this->holdAnchorStart.x, this->holdAnchorStart.y, w));
    this->stroke->addPoint(Point(endPt.x, endPt.y, w));

    this->viewPool->dispatch(xoj::view::StrokeToolView::STROKE_REPLACEMENT_REQUEST, *this->stroke);
    return true;
}

void StrokeHandler::updateSnappedLineEndpoint(const Point& rawPagePt) {
    if (!this->stroke || !this->holdSnappedLine) {
        return;
    }
    const double dx = rawPagePt.x - this->holdAnchorStart.x;
    const double dy = rawPagePt.y - this->holdAnchorStart.y;
    const double dist = std::hypot(dx, dy);

    // Pull stylus back near start anchor without lifting to revert to the original freehand stroke
    if (dist < 9.0 && this->preSnapPoints.size() >= 2) {
        this->holdSnappedLine = false;
        this->stroke->deletePointsFrom(0);
        for (const auto& pt: this->preSnapPoints) {
            this->stroke->addPoint(pt);
        }
        this->preSnapPoints.clear();
        this->viewPool->dispatch(xoj::view::StrokeToolView::STROKE_REPLACEMENT_REQUEST, *this->stroke);
        return;
    }

    Point endPt = rawPagePt;
    if (dist > 8.0) {
        const bool isHighlighter = (this->stroke->getToolType() == StrokeTool::HIGHLIGHTER);
        const double nearHorizDeg = isHighlighter ? 4.5 : 3.5;
        const double angleDeg = std::abs(std::atan2(dy, dx) * 180.0 / M_PI);
        if (angleDeg <= nearHorizDeg || angleDeg >= 180.0 - nearHorizDeg) {
            endPt.y = this->holdAnchorStart.y;
        } else if (std::abs(angleDeg - 90.0) <= 3.5) {
            endPt.x = this->holdAnchorStart.x;
        }
    }
    const double w = this->hasPressure ? this->holdSnappedWidth : Point::NO_PRESSURE;
    this->stroke->deletePointsFrom(0);
    this->stroke->addPoint(Point(this->holdAnchorStart.x, this->holdAnchorStart.y, w));
    this->stroke->addPoint(Point(endPt.x, endPt.y, w));
    this->viewPool->dispatch(xoj::view::StrokeToolView::STROKE_REPLACEMENT_REQUEST, *this->stroke);
}

auto StrokeHandler::onKeyPressEvent(const KeyEvent&) -> bool { return false; }
auto StrokeHandler::onKeyReleaseEvent(const KeyEvent&) -> bool { return false; }

auto StrokeHandler::onMotionNotifyEvent(const PositionInputData& pos, double zoom) -> bool {
    if (!stroke) {
        return false;
    }

    if (pos.pressure == 0) {
        /**
         * Some devices emit a move event with pressure 0 when lifting the stylus tip
         * Ignore those events
         */
        return true;
    }

    this->currentZoom = zoom;
    const Point pagePt(pos.x / zoom, pos.y / zoom);
    if (this->holdSnappedLine) {
        updateSnappedLineEndpoint(pagePt);
        return true;
    }

    const double moved = pagePt.lineLengthTo(this->holdLastRawPos);
    if (moved > 3.5) {
        this->holdLastRawPos = pagePt;
        armHoldTimer();
    }

    stabilizer->processEvent(pos);
    return true;
}

void StrokeHandler::paintTo(Point point) {
    if (this->hasPressure && point.z > 0.0) {
        point.z *= this->stroke->getWidth();
    }

    size_t pointCount = stroke->getPointCount();

    if (pointCount > 0) {
        Point endPoint = stroke->getPoint(pointCount - 1);
        double distance = point.lineLengthTo(endPoint);
        if (distance < PIXEL_MOTION_THRESHOLD) {  //(!validMotion(point, endPoint)) {
            if (pointCount == 1 && this->hasPressure && endPoint.z < point.z) {
                // Record the possible increase in pressure for the first point
                this->stroke->setLastPressure(point.z);
                this->viewPool->dispatch(xoj::view::StrokeToolView::THICKEN_FIRST_POINT_REQUEST, point.z);
            }
            return;
        }
        if (this->hasPressure) {
            /**
             * Both device and tool are pressure sensitive
             */
            if (const double widthDelta = point.z - endPoint.z;
                -widthDelta > MAX_WIDTH_VARIATION || widthDelta > MAX_WIDTH_VARIATION) {
                /**
                 * If the width variation is to big, decompose into shorter segments.
                 * Those segments can not be shorter than PIXEL_MOTION_THRESHOLD
                 */
                double nbSteps = std::min(std::ceil(std::abs(widthDelta) / MAX_WIDTH_VARIATION),
                                          std::floor(distance / PIXEL_MOTION_THRESHOLD));
                double stepLength = 1.0 / nbSteps;
                Point increment((point.x - endPoint.x) * stepLength, (point.y - endPoint.y) * stepLength,
                                widthDelta * stepLength);
                endPoint.z += increment.z;

                for (int i = 1; i < static_cast<int>(nbSteps); i++) {  // The last step is done below
                    endPoint.x += increment.x;
                    endPoint.y += increment.y;
                    endPoint.z += increment.z;
                    drawSegmentTo(endPoint);
                }
            }
        }
    }
    drawSegmentTo(point);
}

void StrokeHandler::drawSegmentTo(const Point& point) {

    this->stroke->addPoint(this->hasPressure ? point : Point(point.x, point.y));
    this->viewPool->dispatch(xoj::view::StrokeToolView::ADD_POINT_REQUEST, this->stroke->getPointVector().back());
    return;
}

void StrokeHandler::onSequenceCancelEvent() {
    cancelHoldTimer();
    this->holdSnappedLine = false;
    this->preSnapPoints.clear();
    if (this->stroke) {
        this->viewPool->dispatchAndClear(xoj::view::StrokeToolView::CANCELLATION_REQUEST,
                                         Range(this->stroke->getBoundingBox()));
        stroke.reset();
    }
}

void StrokeHandler::finalizeStroke(double pressure) {
    if (!stroke) {
        return;
    }

    /**
     * The stabilizer may have added a gap between the end of the stroke and the input device
     * Fill this gap.
     */
    stabilizer->finalizeStroke();

    // Backward compatibility and also easier to handle for me;-)
    // I cannot draw a line with one point, to draw a visible line I need two points,
    // twice the same Point is also OK
    if (auto const& pv = stroke->getPointVector(); pv.size() == 1) {
        const Point pt = pv.front();  // Make a copy, otherwise stroke->addPoint(pt); in UB
        if (this->hasPressure) {
            // Pressure inference provides a pressure value to the last event. Most devices set this value to 0.
            const double newPressure = std::max(pt.z, pressure * this->stroke->getWidth());
            this->stroke->setLastPressure(newPressure);
            this->viewPool->dispatch(xoj::view::StrokeToolView::THICKEN_FIRST_POINT_REQUEST, newPressure);
        }
        stroke->addPoint(pt);
    }

    stroke->freeUnusedPointItems();
}

void StrokeHandler::onButtonReleaseEvent(const PositionInputData& pos, double zoom) {
    cancelHoldTimer();
    if (!stroke) {
        return;
    }
    const bool wasSnapped = this->holdSnappedLine;
    this->holdSnappedLine = false;
    this->preSnapPoints.clear();
    if (!wasSnapped) {
        finalizeStroke(pos.pressure);
    } else {
        stroke->freeUnusedPointItems();
    }

    Layer* layer = page->getSelectedLayer();

    UndoRedoHandler* undo = control->getUndoRedoHandler();
    undo->addUndoAction(std::make_unique<InsertUndoAction>(page, layer, stroke.get()));

    Settings* settings = control->getSettings();
    if (settings->getEmptyLastPageAppend() == EmptyLastPageAppendType::OnDrawOfLastPage) {
        auto* doc = control->getDocument();
        doc->lock_shared();
        auto pdfPageCount = doc->getPdfPageCount();
        auto lastPage = doc->getPageCount() - 1;
        doc->unlock_shared();
        if (pdfPageCount == 0) {
            auto currentPage = control->getCurrentPageNo();
            if (currentPage == lastPage) {
                control->insertNewPage(currentPage + 1, true);
            }
        }
    }

    ToolHandler* h = control->getToolHandler();
    if (h->getDrawingType() == DRAWING_TYPE_SHAPE_RECOGNIZER) {
        ShapeRecognizer reco;

        auto recognized = reco.recognizePatterns(stroke.get(), control->getSettings()->getStrokeRecognizerMinSize());

        if (recognized) {
            // strokeRecognizerDetected handles the repainting and the deletion of the views.
            strokeRecognizerDetected(std::move(recognized), layer);
            return;
        }
    }

    auto ptr = stroke.get();
    Document* doc = control->getDocument();
    doc->lock();
    layer->addElement(std::move(stroke));
    doc->unlock();

    // Blitt the stroke to the page's buffer and delete all views.
    // Passing the empty Range() as no actual redrawing is necessary at this point
    this->viewPool->dispatchAndClear(xoj::view::StrokeToolView::FINALIZATION_REQUEST, Range());

    page->fireElementChanged(ptr);
}

void StrokeHandler::strokeRecognizerDetected(std::unique_ptr<Stroke> recognized, Layer* layer) {
    recognized->setWidth(stroke->hasPressure() ? stroke->getAvgPressure() : stroke->getWidth());

    // snapping
    if (control->getSettings()->getSnapRecognizedShapesEnabled()) {
        Rectangle<double> oldSnappedBounds = recognized->getSnappedBounds();
        Point topLeft = Point(oldSnappedBounds.x, oldSnappedBounds.y);
        Point topLeftSnapped = snappingHandler.snapToGrid(topLeft, false);

        recognized->move(topLeftSnapped.x - topLeft.x, topLeftSnapped.y - topLeft.y);
        Rectangle<double> snappedBounds = recognized->getSnappedBounds();
        Point belowRight = Point(snappedBounds.x + snappedBounds.width, snappedBounds.y + snappedBounds.height);
        Point belowRightSnapped = snappingHandler.snapToGrid(belowRight, false);

        double fx = (std::abs(snappedBounds.width) > std::numeric_limits<double>::epsilon()) ?
                            (belowRightSnapped.x - topLeftSnapped.x) / snappedBounds.width :
                            1;
        double fy = (std::abs(snappedBounds.height) > std::numeric_limits<double>::epsilon()) ?
                            (belowRightSnapped.y - topLeftSnapped.y) / snappedBounds.height :
                            1;
        recognized->scale(topLeftSnapped.x, topLeftSnapped.y, fx, fy, 0, false);
    }

    UndoRedoHandler* undo = control->getUndoRedoHandler();
    auto recognizedPtr = recognized.get();
    auto strokePtr = stroke.get();
    undo->addUndoAction(std::make_unique<RecognizerUndoAction>(page, layer, std::move(stroke), recognizedPtr));

    Document* doc = control->getDocument();
    doc->lock();
    layer->addElement(std::move(recognized));
    doc->unlock();

    Range range = Range(recognizedPtr->getBoundingBox()).unite(Range(strokePtr->getBoundingBox()));

    this->viewPool->dispatch(xoj::view::StrokeToolView::STROKE_REPLACEMENT_REQUEST, *recognizedPtr);

    // Blitt the new stroke to the page's buffer, delete all the views and refresh the area (so the recognized stroke
    // gets displayed instead of the old one).
    this->viewPool->dispatchAndClear(xoj::view::StrokeToolView::FINALIZATION_REQUEST, range);
    page->fireElementChanged(recognizedPtr);
}

void StrokeHandler::onButtonPressEvent(const PositionInputData& pos, double zoom) {
    xoj_assert(!stroke);

    this->buttonDownPoint.x = pos.x / zoom;
    this->buttonDownPoint.y = pos.y / zoom;
    this->currentZoom = zoom;
    this->holdSnappedLine = false;
    this->preSnapPoints.clear();
    this->holdLastRawPos = this->buttonDownPoint;
    cancelHoldTimer();

    stroke = createStroke(this->control);

    this->hasPressure = this->stroke->getToolType().isPressureSensitive() && pos.pressure != Point::NO_PRESSURE;

    const double width = this->hasPressure ? pos.pressure * stroke->getWidth() : Point::NO_PRESSURE;
    stroke->addPoint(Point(this->buttonDownPoint.x, this->buttonDownPoint.y, width));

    stabilizer->initialize(this, zoom, pos);
}

void StrokeHandler::onButtonDoublePressEvent(const PositionInputData&, double) {
    // nothing to do
}

auto StrokeHandler::createView(xoj::view::Repaintable* parent) const -> std::unique_ptr<xoj::view::OverlayView> {
    xoj_assert(this->stroke);
    const Stroke& s = *this->stroke;
    if (s.getFill() != -1) {
        if (s.getToolType() == StrokeTool::HIGHLIGHTER) {
            // Filled highlighter requires to wipe the mask entirely at every iteration
            // It has a dedicated view class.
            return std::make_unique<xoj::view::StrokeToolFilledHighlighterView>(this, s, parent);
        } else {
            return std::make_unique<xoj::view::StrokeToolFilledView>(this, s, parent);
        }
    } else {
        return std::make_unique<xoj::view::StrokeToolView>(this, s, parent);
    }
}

auto StrokeHandler::getViewPool() const -> const std::shared_ptr<xoj::util::DispatchPool<xoj::view::StrokeToolView>>& {
    return viewPool;
}
