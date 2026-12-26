#include "StrokeHandler.h"

#include <algorithm>
#include <cmath>
#include <iterator>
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
    this->recognitionRejected = true;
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
    if (this->recentMotionSamples.empty() ||
        pagePt.lineLengthTo(this->recentMotionSamples.back().pt) > 0.1 ||
        pos.timestamp > this->recentMotionSamples.back().timestamp) {
        this->recentMotionSamples.push_back({pagePt, pos.timestamp});
        constexpr size_t MAX_VELOCITY_SAMPLES = 8;
        if (this->recentMotionSamples.size() > MAX_VELOCITY_SAMPLES) {
            this->recentMotionSamples.erase(this->recentMotionSamples.begin());
        }
    }
    if (this->holdSnappedShape) {
        updateSnappedShapeOnMotion(pagePt);
        return true;
    }

    const bool shiftDown = pos.isShiftDown();
    if (shiftDown) {
        // Freehand Shift straight-line constraint quantized to 0/45/90 deg multiples
        if (!this->shiftLineActive) {
            cancelHoldTimer();
            this->shiftLineActive = true;
            this->shiftLineAnchor = this->stroke->getPointCount() > 0 ? this->stroke->getPoint(0) : this->buttonDownPoint;
        }
        const double dx = pagePt.x - this->shiftLineAnchor.x;
        const double dy = pagePt.y - this->shiftLineAnchor.y;
        const double len = std::hypot(dx, dy);
        constexpr double kStep = M_PI / 4.0;
        const double ang = (len > 1e-4) ? (std::round(std::atan2(dy, dx) / kStep) * kStep) : 0.0;
        const double startZ = this->hasPressure ? this->shiftLineAnchor.z : Point::NO_PRESSURE;
        const Point endPt(this->shiftLineAnchor.x + len * std::cos(ang),
                          this->shiftLineAnchor.y + len * std::sin(ang), Point::NO_PRESSURE);
        this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
        this->stroke->deletePointsFrom(0);
        this->stroke->addPoint(Point(this->shiftLineAnchor.x, this->shiftLineAnchor.y, startZ));
        this->stroke->addPoint(endPt);
        this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
        this->viewPool->dispatch(xoj::view::StrokeToolView::STROKE_REPLACEMENT_REQUEST, *this->stroke);
        return true;
    }
    if (this->shiftLineActive) {
        this->shiftLineActive = false;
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
    this->recognitionRejected = false;
    this->shiftLineActive = false;
    this->snappedKind = ShapeRecognizer::Kind::None;
    this->preSnapBaseWidth = 0.0;
    this->strokeStartLayer = nullptr;
    this->preSnapPoints.clear();
    this->snappedBasePoints.clear();
    this->recentMotionSamples.clear();
    if (this->stroke) {
        Range rg = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
        rg.addPadding(this->stroke->getWidth() + 6.0);
        this->viewPool->dispatchAndClear(xoj::view::StrokeToolView::CANCELLATION_REQUEST, rg);
        stroke.reset();
    }
}

double StrokeHandler::computeEndSpeedScreenPxPerMs(guint32 releaseTimestamp, guint32& outIdleMs) const {
    if (this->recentMotionSamples.size() < 2) {
        outIdleMs = 999;
        return 0.0;
    }
    const auto& last = this->recentMotionSamples.back();
    outIdleMs = (releaseTimestamp > last.timestamp) ? (releaseTimestamp - last.timestamp) : 0;

    size_t startIdx = this->recentMotionSamples.size() - 2;
    while (startIdx > 0 && (last.timestamp < this->recentMotionSamples[startIdx].timestamp ||
                            (last.timestamp - this->recentMotionSamples[startIdx].timestamp) < 12U)) {
        --startIdx;
    }
    double arcLenPt = 0.0;
    for (size_t i = startIdx + 1; i < this->recentMotionSamples.size(); ++i) {
        arcLenPt += this->recentMotionSamples[i].pt.lineLengthTo(this->recentMotionSamples[i - 1].pt);
    }
    const guint32 rawDt = (last.timestamp > this->recentMotionSamples[startIdx].timestamp)
                                  ? (last.timestamp - this->recentMotionSamples[startIdx].timestamp)
                                  : 0;
    const double dt = (rawDt > 0) ? static_cast<double>(rawDt) : 4.0;
    // Normalize page-space velocity into zoom-independent screen px/ms
    const double zoom = std::max(0.1, this->currentZoom);
    return (arcLenPt * zoom) / dt;
}

bool StrokeHandler::finalizeStroke(double pressure, guint32 releaseTimestamp) {
    if (!stroke) {
        return false;
    }

    bool resampled = false;
    stabilizer->finalizeStroke();

    if (auto const& pv = stroke->getPointVector(); pv.size() == 1) {
        const Point pt = pv.front();
        if (this->hasPressure) {
            const double newPressure = std::max(pt.z, pressure * this->stroke->getWidth());
            this->stroke->setLastPressure(newPressure);
            this->viewPool->dispatch(xoj::view::StrokeToolView::THICKEN_FIRST_POINT_REQUEST, newPressure);
        }
        stroke->addPoint(Point(pt.x, pt.y, Point::NO_PRESSURE));
    } else if (auto const& pv2 = stroke->getPointVector(); pv2.size() >= 2 && this->hasPressure) {
        guint32 idleMs = 999;
        const double endSpeedPx = computeEndSpeedScreenPxPerMs(releaseTimestamp, idleMs);

        std::vector<Point> pts = pv2;
        const size_t n = pts.size();
        // Enforce Xournal++ N-1 pressure storage contract: pts.back().z is always Point::NO_PRESSURE.
        pts.back().z = Point::NO_PRESSURE;

        std::vector<double> cumArc(n, 0.0);
        for (size_t i = 1; i < n; ++i) {
            cumArc[i] = cumArc[i - 1] + std::hypot(pts[i].x - pts[i - 1].x, pts[i].y - pts[i - 1].y);
        }
        const double totalLen = cumArc.back();
        const double lastValidZ = (pts[n - 2].z > 0.0) ? pts[n - 2].z : stroke->getWidth();

        const bool isFineliner =
                this->control && this->control->getSettings() &&
                this->control->getSettings()->getPenPressureCurve() == Settings::PenPressureCurve::Fineliner;
        // Only taper on genuine fast flicks (and never on Fineliner); resample strictly INSIDE existing trailing arc.
        if (!isFineliner && idleMs <= 45U && endSpeedPx >= 0.65 && totalLen > 2.5 && lastValidZ > 0.35) {
            const double tNorm = std::clamp((endSpeedPx - 0.65) / 2.20, 0.0, 1.0);
            const double zoomFactor = 1.0 / std::clamp(this->currentZoom, 0.5, 2.5);
            const double widthScaledLen = std::max(2.2, stroke->getWidth() * (3.2 + 2.6 * tNorm));
            const double taperLen =
                    std::min(totalLen * 0.38, std::clamp(widthScaledLen * zoomFactor, 2.2, 16.0));
            const double taperStartArc = totalLen - taperLen;
            const double endRatio = 0.38 - 0.24 * tNorm;

            auto sampleAtArc = [&](double s) -> Point {
                const auto it = std::lower_bound(cumArc.begin(), cumArc.end(), s);
                if (it == cumArc.begin()) {
                    return pts.front();
                }
                if (it == cumArc.end()) {
                    return pts.back();
                }
                const size_t idx = static_cast<size_t>(std::distance(cumArc.begin(), it));
                const double segL = cumArc[idx] - cumArc[idx - 1];
                const double frac = (segL > 1e-9) ? std::clamp((s - cumArc[idx - 1]) / segL, 0.0, 1.0) : 0.0;
                const Point& a = pts[idx - 1];
                const Point& b = pts[idx];
                const double az = (a.z > 0.0) ? a.z : lastValidZ;
                const double bz = (b.z > 0.0) ? b.z : az;
                return Point(a.x + (b.x - a.x) * frac, a.y + (b.y - a.y) * frac, az + (bz - az) * frac);
            };

            std::vector<Point> out;
            out.reserve(n + 6);
            for (size_t i = 0; i < n && cumArc[i] < taperStartArc - 1e-6; ++i) {
                out.push_back(pts[i]);
            }
            const Point startPt = sampleAtArc(taperStartArc);
            const double baseZ = (startPt.z > 0.0) ? startPt.z : lastValidZ;
            out.push_back(Point(startPt.x, startPt.y, baseZ));

            // Push penultimate knot to 0.94 of trailing arc so the N-1 NO_PRESSURE final knot inherits a sharp tip.
            static constexpr double kFracs[4] = {0.25, 0.50, 0.75, 0.94};
            for (double frac: kFracs) {
                const Point sp = sampleAtArc(taperStartArc + frac * taperLen);
                const double ease = 1.0 - frac * frac;
                const double targetZ = baseZ * (endRatio + (1.0 - endRatio) * ease);
                const double origZ = (sp.z > 0.0) ? sp.z : baseZ;
                out.push_back(Point(sp.x, sp.y, std::max(0.08, std::min(origZ, targetZ))));
            }
            // Final knot strictly keeps original stop position and NO_PRESSURE per N-1 contract
            out.push_back(Point(pts.back().x, pts.back().y, Point::NO_PRESSURE));

            this->maxDirtyExtent = this->maxDirtyExtent.unite(Range(stroke->getBoundingBox()));
            stroke->setPointVector(std::move(out));
            resampled = true;
        } else if (!isFineliner) {
            if (pressure > 0.0 && pressure * stroke->getWidth() < lastValidZ) {
                pts[n - 2].z = std::max(0.08, 0.5 * (lastValidZ + pressure * stroke->getWidth()));
                resampled = true;
            }
            stroke->setPointVector(std::move(pts));
        } else {
            stroke->setPointVector(std::move(pts));
        }
    }

    this->recentMotionSamples.clear();
    stroke->freeUnusedPointItems();
    return resampled;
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
    const bool wasRejected = this->recognitionRejected;
    const bool wasShiftLine = this->shiftLineActive;
    const ShapeRecognizer::Kind prevSnappedKind = this->snappedKind;
    const std::vector<Point> savedPreSnapPts = this->preSnapPoints;
    const double savedPreSnapW = this->preSnapBaseWidth;
    this->holdSnappedShape = false;
    this->recognitionRejected = false;
    this->shiftLineActive = false;
    this->snappedKind = ShapeRecognizer::Kind::None;
    this->preSnapBaseWidth = 0.0;
    this->preSnapPoints.clear();
    this->snappedBasePoints.clear();

    // Re-check original target layer validity, lock & visibility before committing;
    // never silently reroute a half-drawn stroke to another layer if its start layer was deleted.
    Layer* layer = nullptr;
    if (this->strokeStartLayer) {
        const auto& layers = page->getLayers();
        if (std::find(layers.begin(), layers.end(), this->strokeStartLayer) != layers.end()) {
            layer = this->strokeStartLayer;
        }
    }
    this->strokeStartLayer = nullptr;
    if (!layer || layer->isLocked() || !layer->isVisible()) {
        Range rg = this->maxDirtyExtent.unite(Range(this->stroke->getBoundingBox()));
        rg.addPadding(this->stroke->getWidth() + 6.0);
        this->recentMotionSamples.clear();
        this->viewPool->dispatchAndClear(xoj::view::StrokeToolView::CANCELLATION_REQUEST, rg);
        this->stroke.reset();
        return;
    }

    bool resampledOnFinalize = false;
    if (!wasSnapped && !wasShiftLine) {
        resampledOnFinalize = finalizeStroke(pos.pressure, pos.timestamp);
    } else {
        this->recentMotionSamples.clear();
        if (this->hasPressure && this->stroke->getPointCount() >= 2) {
            this->stroke->setLastPressure(Point::NO_PRESSURE);
        }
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
    if (!wasSnapped && !wasRejected && !wasShiftLine && h->getDrawingType() == DRAWING_TYPE_SHAPE_RECOGNIZER) {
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

    UndoRedoHandler* undo = control->getUndoRedoHandler();

    if (wasSnapped || recognizedOnRelease || resampledOnFinalize || wasShiftLine) {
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
    if (!layer || layer->isLocked() || !layer->isVisible()) {
        Range rg = this->maxDirtyExtent.unite(Range(stroke->getBoundingBox()));
        rg.addPadding(stroke->getWidth() + 6.0);
        this->viewPool->dispatchAndClear(xoj::view::StrokeToolView::CANCELLATION_REQUEST, rg);
        this->stroke.reset();
        return;
    }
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
    this->recognitionRejected = false;
    this->shiftLineActive = false;
    this->snappedKind = ShapeRecognizer::Kind::None;
    this->preSnapBaseWidth = 0.0;
    this->strokeStartLayer = page ? page->getSelectedLayer() : nullptr;
    this->preSnapPoints.clear();
    this->snappedBasePoints.clear();
    this->holdLastRawPos = this->buttonDownPoint;
    this->recentMotionSamples.clear();
    this->recentMotionSamples.push_back({this->buttonDownPoint, pos.timestamp});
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
    std::unique_ptr<xoj::view::StrokeToolView> view;
    if (s.getFill() != -1) {
        if (s.getToolType() == StrokeTool::HIGHLIGHTER) {
            view = std::make_unique<xoj::view::StrokeToolFilledHighlighterView>(this, s, parent);
        } else {
            view = std::make_unique<xoj::view::StrokeToolFilledView>(this, s, parent);
        }
    } else {
        view = std::make_unique<xoj::view::StrokeToolView>(this, s, parent);
    }
    if (auto* settings = this->control ? this->control->getSettings() : nullptr) {
        if (const auto& rp = settings->getRecolorParameters(); rp.recolorizeMainView) {
            view->applyScreenRecolor(rp.recolor);
        }
    }
    return view;
}

auto StrokeHandler::getViewPool() const -> const std::shared_ptr<xoj::util::DispatchPool<xoj::view::StrokeToolView>>& {
    return viewPool;
}
