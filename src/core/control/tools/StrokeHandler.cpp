#include "StrokeHandler.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include <gdk/gdk.h>
#include <gdk/gdkkeysyms.h>

#include "control/Control.h"
#include "control/ToolEnums.h"
#include "control/ToolHandler.h"
#include "control/layer/LayerController.h"
#include "control/settings/Settings.h"
#include "control/settings/SettingsEnums.h"
#include "control/shaperecognizer/ShapeRecognizer.h"
#include "control/tools/InputHandler.h"
#include "control/tools/SnapToGridInputHandler.h"
#include "gui/MainWindow.h"
#include "gui/inputdevices/InputEvents.h"
#include "gui/inputdevices/PositionInputData.h"
#include "gui/translate/AcademicTranslatePopover.h"
#include "model/Document.h"
#include "model/Element.h"
#include "model/Layer.h"
#include "model/LineStyle.h"
#include "model/Stroke.h"
#include "model/XojPage.h"
#include "undo/InsertUndoAction.h"
#include "undo/RecognizerUndoAction.h"
#include "undo/UndoRedoHandler.h"
#include "util/Assert.h"
#include "util/DispatchPool.h"
#include "util/Range.h"
#include "util/Rectangle.h"
#include "view/StrokeViewHelper.h"
#include "view/overlays/StrokeToolFilledHighlighterView.h"
#include "view/overlays/StrokeToolFilledView.h"
#include "view/overlays/StrokeToolView.h"

#include "StrokeStabilizer.h"

using xoj::util::Rectangle;

namespace {
Point snapAngleSoft(const Point& start, const Point& raw, bool isHighlighter) {
    const double dx = raw.x - start.x;
    const double dy = raw.y - start.y;
    const double dist = std::hypot(dx, dy);
    if (dist <= 8.0) {
        return Point(raw.x, raw.y, Point::NO_PRESSURE);
    }
    const double deg = std::atan2(dy, dx) * 180.0 / M_PI;
    const double absDeg = std::abs(deg);
    const double nearHorizDeg = isHighlighter ? 4.5 : 4.0;
    if (absDeg <= nearHorizDeg || absDeg >= 180.0 - nearHorizDeg) {
        return Point(raw.x, start.y, Point::NO_PRESSURE);
    }
    if (std::abs(absDeg - 90.0) <= 4.0) {
        return Point(start.x, raw.y, Point::NO_PRESSURE);
    }
    const double diags[4] = {45.0, 135.0, -45.0, -135.0};
    for (double target: diags) {
        if (std::abs(deg - target) <= 2.5) {
            const double rad = target * M_PI / 180.0;
            return Point(start.x + dist * std::cos(rad), start.y + dist * std::sin(rad), Point::NO_PRESSURE);
        }
    }
    return Point(raw.x, raw.y, Point::NO_PRESSURE);
}
}  // namespace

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
    if (!this->control || !this->control->getSettings() || !this->stroke || this->holdSnappedShape) {
        return;
    }
    const auto st = this->stroke->getToolType();
    if (st != StrokeTool::PEN && st != StrokeTool::HIGHLIGHTER) {
        return;
    }
    const bool shapeMode = this->control->getToolHandler()->getDrawingType() == DRAWING_TYPE_SHAPE_RECOGNIZER;
    if (!shapeMode && !this->control->getSettings()->isHoldToStraightenEnabled()) {
        return;
    }
    this->holdTimerId = g_timeout_add(340, onHoldTimerFired, this);
}

gboolean StrokeHandler::onHoldTimerFired(gpointer userData) {
    auto* self = static_cast<StrokeHandler*>(userData);
    self->holdTimerId = 0;
    if (self->stroke && !self->holdSnappedShape) {
        self->trySnapToShape();
    }
    return G_SOURCE_REMOVE;
}

bool StrokeHandler::trySnapToShape() {
    if (!this->stroke || this->stroke->getPointCount() < 3) {
        return false;
    }
    const bool shapeMode = this->control->getToolHandler()->getDrawingType() == DRAWING_TYPE_SHAPE_RECOGNIZER;
    const double minSize = shapeMode ? std::min(22.0, this->control->getSettings()->getStrokeRecognizerMinSize())
                                     : this->control->getSettings()->getStrokeRecognizerMinSize();

    ShapeRecognizer reco;
    auto result = reco.recognizeFull(this->stroke.get(), minSize);
    if (!result.stroke || result.kind == ShapeRecognizer::Kind::None) {
        return false;
    }

    this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
    this->preSnapPoints = this->stroke->getPointVector();
    this->holdSnappedShape = true;
    this->snappedKind = result.kind;
    this->holdAnchorStart = result.anchorStart;
    this->holdSnapRefEnd = this->holdLastRawPos;
    this->preSnapBaseWidth = this->stroke->getWidth();
    this->holdSnappedWidth = this->hasPressure ? this->stroke->getAvgPressure() : this->preSnapBaseWidth;
    this->snappedBasePoints = result.canonicalPoints;

    // Pick farthest bounding-box corner from the stylus hold point as the fixed scaling anchor for closed shapes
    if (result.kind != ShapeRecognizer::Kind::Line && result.kind != ShapeRecognizer::Kind::Arrow) {
        const auto bb = result.stroke->getBoundingBox();
        const Point corners[4] = {
                Point(bb.x, bb.y),
                Point(bb.x + bb.width, bb.y),
                Point(bb.x, bb.y + bb.height),
                Point(bb.x + bb.width, bb.y + bb.height),
        };
        double bestD = -1.0;
        for (const auto& c: corners) {
            const double d = c.lineLengthTo(this->holdSnapRefEnd);
            if (d > bestD) {
                bestD = d;
                this->holdFixedAnchor = c;
            }
        }
    }

    this->stroke->setWidth(this->holdSnappedWidth);
    this->stroke->deletePointsFrom(0);
    for (const auto& pt: result.canonicalPoints) {
        this->stroke->addPoint(Point(pt.x, pt.y, Point::NO_PRESSURE));
    }
    this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
    this->viewPool->dispatch(xoj::view::StrokeToolView::STROKE_REPLACEMENT_REQUEST, *this->stroke);
    return true;
}

void StrokeHandler::revertToPreSnapStroke() {
    if (!this->stroke || !this->holdSnappedShape) {
        return;
    }
    this->holdSnappedShape = false;
    this->snappedKind = ShapeRecognizer::Kind::None;
    if (this->preSnapBaseWidth > 0.0) {
        this->stroke->setWidth(this->preSnapBaseWidth);
    }
    this->preSnapBaseWidth = 0.0;
    this->stroke->deletePointsFrom(0);
    for (const auto& pt: this->preSnapPoints) {
        this->stroke->addPoint(pt);
    }
    this->preSnapPoints.clear();
    this->snappedBasePoints.clear();
    this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
    this->viewPool->dispatch(xoj::view::StrokeToolView::STROKE_REPLACEMENT_REQUEST, *this->stroke);
}

void StrokeHandler::updateSnappedShapeOnMotion(const Point& rawPagePt) {
    if (!this->stroke || !this->holdSnappedShape) {
        return;
    }
    const bool isHighlighter = (this->stroke->getToolType() == StrokeTool::HIGHLIGHTER);

    if (this->snappedKind == ShapeRecognizer::Kind::Line || this->snappedKind == ShapeRecognizer::Kind::Arrow) {
        const double dist = rawPagePt.lineLengthTo(this->holdAnchorStart);
        if (dist < 8.0 && this->preSnapPoints.size() >= 2) {
            revertToPreSnapStroke();
            return;
        }
        const Point endPt = snapAngleSoft(this->holdAnchorStart, rawPagePt, isHighlighter);
        this->stroke->setWidth(this->holdSnappedWidth);
        this->stroke->deletePointsFrom(0);
        if (this->snappedKind == ShapeRecognizer::Kind::Arrow) {
            const auto arrowPts = ShapeRecognizer::buildArrowPoints(this->holdAnchorStart, endPt);
            for (const auto& p: arrowPts) {
                this->stroke->addPoint(Point(p.x, p.y, Point::NO_PRESSURE));
            }
        } else {
            this->stroke->addPoint(Point(this->holdAnchorStart.x, this->holdAnchorStart.y, Point::NO_PRESSURE));
            this->stroke->addPoint(Point(endPt.x, endPt.y, Point::NO_PRESSURE));
        }
        this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
        this->viewPool->dispatch(xoj::view::StrokeToolView::STROKE_REPLACEMENT_REQUEST, *this->stroke);
        return;
    }

    // Closed shapes / polylines: scale smoothly relative to farthest opposite corner anchor
    const double baseDx = this->holdSnapRefEnd.x - this->holdFixedAnchor.x;
    const double baseDy = this->holdSnapRefEnd.y - this->holdFixedAnchor.y;
    const double curDx = rawPagePt.x - this->holdFixedAnchor.x;
    const double curDy = rawPagePt.y - this->holdFixedAnchor.y;
    if (std::hypot(baseDx, baseDy) < 6.0 || this->snappedBasePoints.empty()) {
        return;
    }

    double minBX = this->snappedBasePoints[0].x, maxBX = minBX;
    double minBY = this->snappedBasePoints[0].y, maxBY = minBY;
    for (const auto& bp: this->snappedBasePoints) {
        minBX = std::min(minBX, bp.x);
        maxBX = std::max(maxBX, bp.x);
        minBY = std::min(minBY, bp.y);
        maxBY = std::max(maxBY, bp.y);
    }
    const double spanX = std::max(16.0, maxBX - minBX);
    const double spanY = std::max(16.0, maxBY - minBY);

    double sx = 1.0;
    double sy = 1.0;
    if (this->snappedKind == ShapeRecognizer::Kind::Circle) {
        const double uni = std::clamp(std::hypot(curDx, curDy) / std::hypot(baseDx, baseDy), 0.2, 5.0);
        this->stroke->setWidth(this->holdSnappedWidth);
        this->stroke->deletePointsFrom(0);
        for (const auto& bp: this->snappedBasePoints) {
            const double nx = this->holdFixedAnchor.x + (bp.x - this->holdFixedAnchor.x) * uni;
            const double ny = this->holdFixedAnchor.y + (bp.y - this->holdFixedAnchor.y) * uni;
            this->stroke->addPoint(Point(nx, ny, Point::NO_PRESSURE));
        }
        this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
        this->viewPool->dispatch(xoj::view::StrokeToolView::STROKE_REPLACEMENT_REQUEST, *this->stroke);
        return;
    }
    if (this->snappedKind == ShapeRecognizer::Kind::Rectangle && this->snappedBasePoints.size() >= 3) {
        // Scale along the rectangle's own orthogonal local axes (u, v) so tilted boxes never shear
        const double ex = this->snappedBasePoints[1].x - this->snappedBasePoints[0].x;
        const double ey = this->snappedBasePoints[1].y - this->snappedBasePoints[0].y;
        const double elen = std::hypot(ex, ey);
        if (elen > 1e-4) {
            const double ux = ex / elen, uy = ey / elen;
            const double vx = -uy, vy = ux;
            const double bu = baseDx * ux + baseDy * uy;
            const double bv = baseDx * vx + baseDy * vy;
            const double cu = curDx * ux + curDy * uy;
            const double cv = curDx * vx + curDy * vy;
            const double su = (std::abs(bu) > 6.0) ? std::clamp(cu / bu, 0.2, 5.0) : 1.0;
            const double sv = (std::abs(bv) > 6.0) ? std::clamp(cv / bv, 0.2, 5.0) : 1.0;
            this->stroke->setWidth(this->holdSnappedWidth);
            this->stroke->deletePointsFrom(0);
            for (const auto& bp: this->snappedBasePoints) {
                const double du = (bp.x - this->holdFixedAnchor.x) * ux + (bp.y - this->holdFixedAnchor.y) * uy;
                const double dv = (bp.x - this->holdFixedAnchor.x) * vx + (bp.y - this->holdFixedAnchor.y) * vy;
                const double nx = this->holdFixedAnchor.x + (du * su) * ux + (dv * sv) * vx;
                const double ny = this->holdFixedAnchor.y + (du * su) * uy + (dv * sv) * vy;
                this->stroke->addPoint(Point(nx, ny, Point::NO_PRESSURE));
            }
            this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
            this->viewPool->dispatch(xoj::view::StrokeToolView::STROKE_REPLACEMENT_REQUEST, *this->stroke);
            return;
        }
    }
    if (std::abs(baseDx) > 8.0) {
        sx = std::clamp(curDx / baseDx, 0.2, 5.0);
    } else {
        const double dirX = (this->holdSnapRefEnd.x >= this->holdFixedAnchor.x) ? 1.0 : -1.0;
        sx = std::clamp(1.0 + (rawPagePt.x - this->holdSnapRefEnd.x) * dirX / spanX, 0.2, 5.0);
    }
    if (std::abs(baseDy) > 8.0) {
        sy = std::clamp(curDy / baseDy, 0.2, 5.0);
    } else {
        const double dirY = (this->holdSnapRefEnd.y >= this->holdFixedAnchor.y) ? 1.0 : -1.0;
        sy = std::clamp(1.0 + (rawPagePt.y - this->holdSnapRefEnd.y) * dirY / spanY, 0.2, 5.0);
    }

    this->stroke->setWidth(this->holdSnappedWidth);
    this->stroke->deletePointsFrom(0);
    for (const auto& bp: this->snappedBasePoints) {
        const double nx = this->holdFixedAnchor.x + (bp.x - this->holdFixedAnchor.x) * sx;
        const double ny = this->holdFixedAnchor.y + (bp.y - this->holdFixedAnchor.y) * sy;
        this->stroke->addPoint(Point(nx, ny, Point::NO_PRESSURE));
    }
    this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
    this->viewPool->dispatch(xoj::view::StrokeToolView::STROKE_REPLACEMENT_REQUEST, *this->stroke);
}

auto StrokeHandler::onKeyPressEvent(const KeyEvent& event) -> bool {
    if (this->holdSnappedShape && event.keyval == GDK_KEY_Escape) {
        revertToPreSnapStroke();
        return true;
    }
    return false;
}

auto StrokeHandler::onKeyReleaseEvent(const KeyEvent&) -> bool { return false; }

auto StrokeHandler::onMotionNotifyEvent(const PositionInputData& pos, double zoom) -> bool {
    if (!stroke) {
        return false;
    }

    if (this->hasPressure && pos.pressure <= 0.0) {
        // Ignore zero-pressure trailing lift events emitted by some stylus drivers
        return true;
    }

    this->currentZoom = zoom;
    const Point pagePt(pos.x / zoom, pos.y / zoom);
    if (this->holdSnappedShape) {
        updateSnappedShapeOnMotion(pagePt);
        return true;
    }

    const double moved = pagePt.lineLengthTo(this->holdLastRawPos);
    const double holdThreshold = 3.5 / std::max(0.25, this->currentZoom);
    if (moved > holdThreshold) {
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
        if (distance < PIXEL_MOTION_THRESHOLD) {
            if (pointCount == 1 && this->hasPressure && endPoint.z < point.z) {
                this->stroke->setLastPressure(point.z);
                this->viewPool->dispatch(xoj::view::StrokeToolView::THICKEN_FIRST_POINT_REQUEST, point.z);
            }
            return;
        }
        if (this->hasPressure) {
            if (const double widthDelta = point.z - endPoint.z;
                -widthDelta > MAX_WIDTH_VARIATION || widthDelta > MAX_WIDTH_VARIATION) {
                double nbSteps = std::min(std::ceil(std::abs(widthDelta) / MAX_WIDTH_VARIATION),
                                          std::floor(distance / PIXEL_MOTION_THRESHOLD));
                double stepLength = 1.0 / nbSteps;
                Point increment((point.x - endPoint.x) * stepLength, (point.y - endPoint.y) * stepLength,
                                widthDelta * stepLength);
                endPoint.z += increment.z;

                for (int i = 1; i < static_cast<int>(nbSteps); i++) {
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
    const Point& back = this->stroke->getPointVector().back();
    Range segRg(back.x, back.y);
    segRg.addPadding(0.5 * (this->hasPressure ? back.z : this->stroke->getWidth()) + 3.0);
    this->maxDirtyExtent = this->maxDirtyExtent.unite(segRg);
    this->viewPool->dispatch(xoj::view::StrokeToolView::ADD_POINT_REQUEST, back);
}

void StrokeHandler::onSequenceCancelEvent() {
    cancelHoldTimer();
    this->holdSnappedShape = false;
    this->snappedKind = ShapeRecognizer::Kind::None;
    this->preSnapBaseWidth = 0.0;
    this->preSnapPoints.clear();
    this->snappedBasePoints.clear();
    if (this->stroke) {
        Range rg = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
        rg.addPadding(this->stroke->getWidth() + 6.0);
        this->viewPool->dispatchAndClear(xoj::view::StrokeToolView::CANCELLATION_REQUEST, rg);
        stroke.reset();
    }
}

void StrokeHandler::finalizeStroke(double pressure) {
    if (!stroke) {
        return;
    }

    stabilizer->finalizeStroke();

    if (auto const& pv = stroke->getPointVector(); pv.size() == 1) {
        const Point pt = pv.front();
        if (this->hasPressure) {
            const double newPressure = std::max(pt.z, pressure * this->stroke->getWidth());
            this->stroke->setLastPressure(newPressure);
            this->viewPool->dispatch(xoj::view::StrokeToolView::THICKEN_FIRST_POINT_REQUEST, newPressure);
        }
        stroke->addPoint(pt);
    } else if (auto const& pv2 = stroke->getPointVector(); pv2.size() >= 2 && this->hasPressure) {
        // Taper final 2 micro-steps so StrokeContour's end cap (using path[n-2].z) finishes with a crisp nib point
        const Point pPrev = pv2[pv2.size() - 2];
        const Point pLast = pv2.back();
        const double dx = pLast.x - pPrev.x;
        const double dy = pLast.y - pPrev.y;
        const double len = std::hypot(dx, dy);
        const double lastZ = (pLast.z > 0.0) ? pLast.z : (pPrev.z > 0.0 ? pPrev.z : stroke->getWidth());
        if (len > 0.4 && lastZ > 0.35) {
            const double ux = dx / len;
            const double uy = dy / len;
            const double step = std::min(1.6, len * 0.4);
            stroke->addPoint(Point(pLast.x + ux * step * 0.55, pLast.y + uy * step * 0.55, std::max(0.12, lastZ * 0.45)));
            stroke->addPoint(Point(pLast.x + ux * step, pLast.y + uy * step, std::max(0.08, lastZ * 0.16)));
        }
    }

    stroke->freeUnusedPointItems();
}

void StrokeHandler::applySnapToGridOnStroke(Stroke& target) {
    if (!control->getSettings()->getSnapRecognizedShapesEnabled()) {
        return;
    }
    Rectangle<double> oldSnappedBounds = target.getSnappedBounds();
    Point topLeft(oldSnappedBounds.x, oldSnappedBounds.y);
    Point topLeftSnapped = snappingHandler.snapToGrid(topLeft, false);

    target.move(topLeftSnapped.x - topLeft.x, topLeftSnapped.y - topLeft.y);
    Rectangle<double> snappedBounds = target.getSnappedBounds();
    Point belowRight(snappedBounds.x + snappedBounds.width, snappedBounds.y + snappedBounds.height);
    Point belowRightSnapped = snappingHandler.snapToGrid(belowRight, false);

    double fx = (std::abs(snappedBounds.width) > std::numeric_limits<double>::epsilon())
                        ? (belowRightSnapped.x - topLeftSnapped.x) / snappedBounds.width
                        : 1.0;
    double fy = (std::abs(snappedBounds.height) > std::numeric_limits<double>::epsilon())
                        ? (belowRightSnapped.y - topLeftSnapped.y) / snappedBounds.height
                        : 1.0;
    target.scale(topLeftSnapped.x, topLeftSnapped.y, fx, fy, 0, false);
}

void StrokeHandler::onButtonReleaseEvent(const PositionInputData& pos, double) {
    cancelHoldTimer();
    if (!stroke) {
        return;
    }
    const bool wasSnapped = this->holdSnappedShape;
    const ShapeRecognizer::Kind prevSnappedKind = this->snappedKind;
    const std::vector<Point> savedPreSnapPts = this->preSnapPoints;
    const double savedPreSnapW = this->preSnapBaseWidth;
    this->holdSnappedShape = false;
    this->snappedKind = ShapeRecognizer::Kind::None;
    this->preSnapBaseWidth = 0.0;
    this->preSnapPoints.clear();
    this->snappedBasePoints.clear();

    if (!wasSnapped) {
        finalizeStroke(pos.pressure);
    } else {
        stroke->freeUnusedPointItems();
    }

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

    bool recognizedOnRelease = false;
    std::unique_ptr<Stroke> rawBeforeRecognize;
    ToolHandler* h = control->getToolHandler();
    if (!wasSnapped && h->getDrawingType() == DRAWING_TYPE_SHAPE_RECOGNIZER) {
        ShapeRecognizer reco;
        auto res = reco.recognizeFull(stroke.get(), control->getSettings()->getStrokeRecognizerMinSize());
        if (res.stroke) {
            rawBeforeRecognize = stroke->cloneStroke();
            this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(stroke->getBoundingBox()));
            if (res.kind != ShapeRecognizer::Kind::Circle && res.kind != ShapeRecognizer::Kind::Arrow) {
                applySnapToGridOnStroke(*res.stroke);
            }
            this->stroke = std::move(res.stroke);
            recognizedOnRelease = true;
        }
    } else if (wasSnapped) {
        if (prevSnappedKind != ShapeRecognizer::Kind::Circle && prevSnappedKind != ShapeRecognizer::Kind::Arrow) {
            applySnapToGridOnStroke(*this->stroke);
        }
        if (savedPreSnapPts.size() >= 2) {
            rawBeforeRecognize = this->stroke->cloneStroke();
            rawBeforeRecognize->deletePointsFrom(0);
            rawBeforeRecognize->setWidth(savedPreSnapW > 0.0 ? savedPreSnapW : this->stroke->getWidth());
            for (const auto& p: savedPreSnapPts) {
                rawBeforeRecognize->addPoint(p);
            }
        }
    }

    bool flatHlRegularized = false;
    if (!wasSnapped && !recognizedOnRelease && this->stroke &&
        this->stroke->getToolType() == StrokeTool::HIGHLIGHTER &&
        this->stroke->getStrokeCapStyle() == StrokeCapStyle::BUTT && this->stroke->getFill() == -1) {
        this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
        const auto cleanPts = xoj::view::StrokeViewHelper::regularizeFlatHighlighterPoints(
                this->stroke->getPointVector(), this->stroke->getWidth(), true);
        if (cleanPts.size() >= 2) {
            this->stroke->deletePointsFrom(0);
            for (const auto& pt: cleanPts) {
                this->stroke->addPoint(pt);
            }
            flatHlRegularized = true;
        }
    }

    // Add natural velocity-based tapering for non-pressure freehand pen strokes (mouse / passive stylus)
    bool velocityTapered = false;
    if (!wasSnapped && !recognizedOnRelease && this->stroke &&
        this->stroke->getToolType() == StrokeTool::PEN && !this->stroke->hasPressure() &&
        this->stroke->getFill() == -1 && this->stroke->getPointCount() >= 4) {
        const auto origPts = this->stroke->getPointVector();
        const size_t n = origPts.size();
        std::vector<double> arc(n, 0.0);
        for (size_t i = 1; i < n; ++i) {
            arc[i] = arc[i - 1] + std::hypot(origPts[i].x - origPts[i - 1].x, origPts[i].y - origPts[i - 1].y);
        }
        const double totalLen = arc.back();
        if (totalLen >= 6.0) {
            const double baseW = this->stroke->getWidth();
            const double entryLen = std::min(4.5, totalLen * 0.10);
            const double exitLen = std::min(11.0, totalLen * 0.18);
            std::vector<Point> tapered;
            tapered.reserve(n);
            for (size_t i = 0; i < n; ++i) {
                // Keep stroke body at 1.0x baseW so release never shrinks visibly; add subtle entry & crisp exit taper.
                double factor = 1.0;
                if (entryLen > 1e-4 && arc[i] < entryLen) {
                    const double t = arc[i] / entryLen;
                    const double ease = t * (2.0 - t);
                    factor *= (0.82 + 0.18 * ease);
                }
                const double distEnd = totalLen - arc[i];
                if (exitLen > 1e-4 && distEnd < exitLen) {
                    const double t = distEnd / exitLen;
                    const double ease = t * (2.0 - t);
                    factor *= (0.26 + 0.74 * ease);
                }
                tapered.emplace_back(origPts[i].x, origPts[i].y, std::max(0.18, baseW * factor));
            }
            this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
            this->stroke->deletePointsFrom(0);
            for (const auto& pt: tapered) {
                this->stroke->addPoint(pt);
            }
            velocityTapered = true;
        }
    }

    Layer* layer = page->getSelectedLayer();
    UndoRedoHandler* undo = control->getUndoRedoHandler();

    if (wasSnapped || recognizedOnRelease || flatHlRegularized || velocityTapered) {
        Range fullDirty = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
        fullDirty.addPadding(this->stroke->getWidth() + 6.0);

        // Discard live overlay mask without blitting any leftover raw ink pixels into the page buffer.
        this->viewPool->dispatchAndClear(xoj::view::StrokeToolView::CANCELLATION_REQUEST, fullDirty);

        auto* ptr = this->stroke.get();
        Document* doc = control->getDocument();
        doc->lock();
        layer->addElement(std::move(this->stroke));
        doc->unlock();

        // Two-step undo for shape recognition: Ctrl+Z #1 restores raw hand-drawn stroke, Ctrl+Z #2 deletes it.
        if (rawBeforeRecognize) {
            undo->addUndoAction(std::make_unique<InsertUndoAction>(page, layer, rawBeforeRecognize.get()));
            undo->addUndoAction(std::make_unique<RecognizerUndoAction>(page, layer, std::move(rawBeforeRecognize), ptr));
        } else {
            undo->addUndoAction(std::make_unique<InsertUndoAction>(page, layer, ptr));
        }
        page->fireRangeChanged(fullDirty);
        return;
    }

    auto* ptr = stroke.get();
    undo->addUndoAction(std::make_unique<InsertUndoAction>(page, layer, ptr));

    Document* doc = control->getDocument();
    doc->lock();
    layer->addElement(std::move(stroke));
    doc->unlock();

    this->viewPool->dispatchAndClear(xoj::view::StrokeToolView::FINALIZATION_REQUEST, Range());
    page->fireElementChanged(ptr);
}

void StrokeHandler::strokeRecognizerDetected(std::unique_ptr<Stroke> recognized, Layer* layer) {
    this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(stroke->getBoundingBox()));
    recognized->setWidth(stroke->hasPressure() ? stroke->getAvgPressure() : stroke->getWidth());
    applySnapToGridOnStroke(*recognized);

    Range fullDirty = this->maxDirtyExtent.unite(Range(recognized->getBoundingBox()));
    fullDirty.addPadding(recognized->getWidth() + 6.0);

    this->viewPool->dispatchAndClear(xoj::view::StrokeToolView::CANCELLATION_REQUEST, fullDirty);

    auto* recognizedPtr = recognized.get();
    Document* doc = control->getDocument();
    doc->lock();
    layer->addElement(std::move(recognized));
    doc->unlock();

    this->stroke.reset();
    control->getUndoRedoHandler()->addUndoAction(std::make_unique<InsertUndoAction>(page, layer, recognizedPtr));
    page->fireRangeChanged(fullDirty);
}

void StrokeHandler::onButtonPressEvent(const PositionInputData& pos, double zoom) {
    xoj_assert(!stroke);

    if (auto* w = this->control->getWindow(); w && w->getTranslatePopover()) {
        w->getTranslatePopover()->hideIfUnpinned();
    }

    this->buttonDownPoint.x = pos.x / zoom;
    this->buttonDownPoint.y = pos.y / zoom;
    this->currentZoom = zoom;
    this->holdSnappedShape = false;
    this->snappedKind = ShapeRecognizer::Kind::None;
    this->preSnapBaseWidth = 0.0;
    this->preSnapPoints.clear();
    this->snappedBasePoints.clear();
    this->holdLastRawPos = this->buttonDownPoint;
    cancelHoldTimer();

    // Keep user's configured stabilizer active even during shape recognition so non-shape handwriting stays smooth
    this->stabilizer = StrokeStabilizer::get(this->control->getSettings());

    stroke = createStroke(this->control);
    this->hasPressure = this->stroke->getToolType().isPressureSensitive() && pos.pressure != Point::NO_PRESSURE;

    const double width = this->hasPressure ? pos.pressure * stroke->getWidth() : Point::NO_PRESSURE;
    stroke->addPoint(Point(this->buttonDownPoint.x, this->buttonDownPoint.y, width));
    this->maxDirtyExtent = Range(stroke->getBoundingBox());
    this->maxDirtyExtent.addPadding(stroke->getWidth() + 4.0);

    stabilizer->initialize(this, zoom, pos);
}

void StrokeHandler::onButtonDoublePressEvent(const PositionInputData&, double) {}

auto StrokeHandler::createView(xoj::view::Repaintable* parent) const -> std::unique_ptr<xoj::view::OverlayView> {
    xoj_assert(this->stroke);
    const Stroke& s = *this->stroke;
    if (s.getFill() != -1) {
        if (s.getToolType() == StrokeTool::HIGHLIGHTER) {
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
