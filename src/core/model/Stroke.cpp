#include "Stroke.h"

#include <algorithm>  // for min, max, copy
#include <cmath>      // for abs, hypot, sqrt
#include <cstdint>    // for uint64_t
#include <iterator>   // for back_insert_iterator
#include <limits>     // for numeric_limits
#include <memory>
#include <numeric>   // for accumulate
#include <optional>  // for optional, nullopt
#include <string>    // for to_string, operator<<

#include <cairo.h>  // for cairo_matrix_translate
#include <glib.h>   // for g_free, g_message

#include "eraser/PaddedBox.h"                     // for PaddedBox
#include "model/AudioContent.h"                   // for AudioContent
#include "model/Element.h"                        // for Element, ELEMENT_ST...
#include "model/LineStyle.h"                      // for LineStyle
#include "model/Point.h"                          // for Point, Point::NO_PR...
#include "util/Assert.h"                          // for xoj_assert
#include "util/BasePointerIterator.h"             // for BasePointerIterator
#include "util/Interval.h"                        // for Interval
#include "util/Matrix.h"                          // for Matrix
#include "util/PairView.h"                        // for PairView<>::BaseIte...
#include "util/PairView.h"                        // for PairView
#include "util/PlaceholderString.h"               // for PlaceholderString
#include "util/Point.h"                           // for xoj::util::Point<>
#include "util/Rectangle.h"                       // for Rectangle
#include "util/SmallVector.h"                     // for SmallVector
#include "util/TinyVector.h"                      // for TinyVector
#include "util/i18n.h"                            // for FC, FORMAT_STR
#include "util/serdesstream.h"                    // for serdes_stream
#include "util/serializing/ObjectInputStream.h"   // for ObjectInputStream
#include "util/serializing/ObjectOutputStream.h"  // for ObjectOutputStream

#include "PathParameter.h"  // for PathParameter
#include "config-debug.h"   // for ENABLE_ERASER_DEBUG

using xoj::util::Rectangle;

#define COMMA ,
// #define ENABLE_ERASER_DEBUG // See config-debug.h.in
#ifdef ENABLE_ERASER_DEBUG
#include <iomanip>  // for operator<<, setw
#include <sstream>  // for operator<<, basic_o...

#define DEBUG_ERASER(f) f
#else
#define DEBUG_ERASER(f)
#endif

template <typename Float>
constexpr void updateBoundingBox(Rectangle<Float>& box, Point const& p, double halfWidthX, double halfWidthY) {
    {
        Float x2 = box.x + box.width;
        Float y2 = box.y + box.height;

        box.x = std::min(box.x, p.x - halfWidthX);
        box.y = std::min(box.y, p.y - halfWidthY);
        x2 = std::max(x2, p.x + halfWidthX);
        y2 = std::max(y2, p.y + halfWidthY);
        box.width = x2 - box.x;
        box.height = y2 - box.y;
    }
}

template <typename Float>
constexpr void updateBoundingBox(Rectangle<Float>& box, Point const& p, double half_width) {
    updateBoundingBox(box, p, half_width, half_width);
}

namespace {
// Exact Euclidean distance from point (px, py) to the Minkowski sum of segment [A, B]
// and upright chisel-nib rectangle [-w, w] x [-h, h].
double pointToFlatNibSegmentDist(double px, double py, const Point& a, const Point& b, double w, double h) {
    auto evalAtT = [&](double t) -> double {
        const double qx = px - (a.x + t * (b.x - a.x));
        const double qy = py - (a.y + t * (b.y - a.y));
        const double dx = std::max(0.0, std::abs(qx) - w);
        const double dy = std::max(0.0, std::abs(qy) - h);
        return std::hypot(dx, dy);
    };

    const double vx = b.x - a.x;
    const double vy = b.y - a.y;
    const double lenSq = vx * vx + vy * vy;
    if (lenSq < 1e-18) {
        return evalAtT(0.0);
    }

    // Check if (px, py) lies inside the swept Minkowski region (exists t in [0, 1] with |qx|<=w && |qy|<=h)
    double tMin = 0.0;
    double tMax = 1.0;
    const double d0x = px - a.x;
    const double d0y = py - a.y;
    if (std::abs(vx) < 1e-18) {
        if (std::abs(d0x) > w) {
            tMin = 1.0;
            tMax = 0.0;
        }
    } else {
        double x1 = (d0x - w) / vx;
        double x2 = (d0x + w) / vx;
        if (x1 > x2) {
            std::swap(x1, x2);
        }
        tMin = std::max(tMin, x1);
        tMax = std::min(tMax, x2);
    }
    if (tMin <= tMax) {
        if (std::abs(vy) < 1e-18) {
            if (std::abs(d0y) > h) {
                tMin = 1.0;
                tMax = 0.0;
            }
        } else {
            double y1 = (d0y - h) / vy;
            double y2 = (d0y + h) / vy;
            if (y1 > y2) {
                std::swap(y1, y2);
            }
            tMin = std::max(tMin, y1);
            tMax = std::min(tMax, y2);
        }
    }
    if (tMin <= tMax) {
        return 0.0;
    }

    // Outside the convex Minkowski hexagon: minimum occurs at an endpoint or corner-shifted projection
    double best = std::min(evalAtT(0.0), evalAtT(1.0));
    constexpr double signs[2] = {-1.0, 1.0};
    for (double sx: signs) {
        for (double sy: signs) {
            const double cx = px - sx * w - a.x;
            const double cy = py - sy * h - a.y;
            const double t = std::clamp((cx * vx + cy * vy) / lenSq, 0.0, 1.0);
            best = std::min(best, evalAtT(t));
        }
    }
    return best;
}

double pointToSegmentDist(double px, double py, const Point& a, const Point& b, double& outT) {
    const double vx = b.x - a.x;
    const double vy = b.y - a.y;
    const double lenSq = vx * vx + vy * vy;
    outT = (lenSq > 1e-18) ? std::clamp(((px - a.x) * vx + (py - a.y) * vy) / lenSq, 0.0, 1.0) : 0.0;
    return std::hypot(px - (a.x + outT * vx), py - (a.y + outT * vy));
}
}  // namespace

template <typename Float>
constexpr void updateSnappedBounds(Rectangle<Float>& snap, Point const& p) {
    {
        Float snapx2 = snap.x + snap.width;
        Float snapy2 = snap.y + snap.height;

        snap.x = std::min(snap.x, p.x);
        snap.y = std::min(snap.y, p.y);
        snapx2 = std::max(snapx2, p.x);
        snapy2 = std::max(snapy2, p.y);
        snap.width = snapx2 - snap.x;
        snap.height = snapy2 - snap.y;
    }
}


Stroke::Stroke(): Element(ELEMENT_STROKE) {}

Stroke::~Stroke() = default;

/**
 * Clone style attributes, but not the data (position, pressure etc.)
 */
void Stroke::applyStyleFrom(const Stroke* other) {
    setColor(other->getColor());
    setToolType(other->getToolType());
    setWidth(other->getWidth());
    setFill(other->getFill());
    setStrokeCapStyle(other->getStrokeCapStyle());
    setLineStyle(other->getLineStyle());

    static_cast<AudioContent&>(*this) = *other;
}

auto Stroke::cloneStroke() const -> std::unique_ptr<Stroke> {
    auto s = std::make_unique<Stroke>();
    s->applyStyleFrom(this);
    s->points = this->points;
    s->boundingBox = this->boundingBox;
    s->snappedBounds = this->snappedBounds;
    s->sizeCalculated = this->sizeCalculated;
    return s;
}

auto Stroke::clone() const -> ElementPtr { return this->cloneStroke(); }

std::unique_ptr<Stroke> Stroke::cloneSection(const PathParameter& lowerBound, const PathParameter& upperBound) const {
    xoj_assert(lowerBound.isValid() && upperBound.isValid());
    xoj_assert(lowerBound <= upperBound);
    xoj_assert(upperBound.index < this->points.size() - 1);

    auto s = std::make_unique<Stroke>();
    s->applyStyleFrom(this);

    s->points.reserve(upperBound.index - lowerBound.index + 2);

    s->points.emplace_back(this->getPoint(lowerBound));

    auto beginIt = std::next(this->points.cbegin(), (std::ptrdiff_t)lowerBound.index + 1);
    auto endIt = std::next(this->points.cbegin(), (std::ptrdiff_t)upperBound.index + 1);
    std::copy(beginIt, endIt, std::back_inserter(s->points));

    s->points.emplace_back(this->getPoint(upperBound));

    // Remove unused pressure value
    s->points.back().z = Point::NO_PRESSURE;

    return s;
}

std::unique_ptr<Stroke> Stroke::cloneCircularSectionOfClosedStroke(const PathParameter& startParam,
                                                                   const PathParameter& endParam) const {
    xoj_assert(startParam.isValid() && endParam.isValid());
    xoj_assert(endParam < startParam);
    xoj_assert(startParam.index < this->points.size() - 1);

    auto s = std::make_unique<Stroke>();
    s->applyStyleFrom(this);

    s->points.reserve(this->points.size() - startParam.index + endParam.index + 1);

    s->points.emplace_back(this->getPoint(startParam));

    auto startIt = std::next(this->points.cbegin(), (std::ptrdiff_t)startParam.index + 1);
    // Skip the last point: points.back().equalPos(points.front()) == true and we want this point only once
    xoj_assert(startIt != this->points.cend());
    std::copy(startIt, std::prev(this->points.cend()), std::back_inserter(s->points));

    auto endIt = std::next(this->points.cbegin(), (std::ptrdiff_t)endParam.index + 1);
    std::copy(this->points.cbegin(), endIt, std::back_inserter(s->points));

    s->points.emplace_back(this->getPoint(endParam));

    // Remove unused pressure value
    s->points.back().z = Point::NO_PRESSURE;

    return s;
}

void Stroke::serialize(ObjectOutputStream& out) const {
    out.writeObject("Stroke");

    this->Element::serialize(out);
    this->AudioContent::serialize(out);

    out.writeDouble(this->width);

    out.writeInt(this->toolType);

    out.writeInt(fill);

    out.writeInt(this->capStyle);

    out.writeData(this->points.data(), this->points.size(), sizeof(Point));

    this->lineStyle.serialize(out);

    out.endObject();
}

void Stroke::readSerialized(ObjectInputStream& in) {
    in.readObject("Stroke");

    this->Element::readSerialized(in);
    this->AudioContent::readSerialized(in);

    this->width = in.readDouble();

    this->toolType = static_cast<StrokeTool::Value>(in.readInt());

    this->fill = in.readInt();

    this->capStyle = static_cast<StrokeCapStyle::Value>(in.readInt());

    in.readData(this->points);
    this->lineStyle.readSerialized(in);

    in.endObject();
}

/**
 * Option to fill the shape:
 *  -1: The shape is not filled
 * 255: The shape is fully opaque filled
 * ...
 *   1: The shape is nearly fully transparent filled
 */
auto Stroke::getFill() const -> int { return fill; }

/**
 * Option to fill the shape:
 *  -1: The shape is not filled
 * 255: The shape is fully opaque filled
 * ...
 *   1: The shape is nearly fully transparent filled
 */
void Stroke::setFill(int fill) { this->fill = fill; }

void Stroke::setWidth(double width) {
    this->width = width;
    this->sizeCalculated = false;
}

auto Stroke::getWidth() const -> double { return this->width; }

auto Stroke::isInSelection(ShapeContainer* container) const -> bool {
    if (this->points.empty()) {
        return false;
    }
    size_t inside = 0;
    for (const auto& p: this->points) {
        if (container->contains(p.x, p.y)) {
            ++inside;
        }
    }
    // Accept strokes when >= 60% of sample points are inside the lasso, or midpoint of a 2-point straight segment
    if (inside * 5 >= this->points.size() * 3) {
        return true;
    }
    if (this->points.size() == 2) {
        const double mx = 0.5 * (this->points[0].x + this->points[1].x);
        const double my = 0.5 * (this->points[0].y + this->points[1].y);
        return container->contains(mx, my);
    }
    return false;
}

void Stroke::addPoint(const Point& p) {
    this->points.emplace_back(p);
    if (!sizeCalculated) {
        return;
    }

    if (hasPressure()) {
        updateBoundsLastTwoPressures();
    } else if (isFlatHighlighterNib()) {
        updateBoundingBox(Element::boundingBox, p, flatNibHalfWidth(this->width), flatNibHalfHeight(this->width));
        updateSnappedBounds(Element::snappedBounds, p);
    } else {
        updateBoundingBox(Element::boundingBox, p, 0.5 * this->width);
        updateSnappedBounds(Element::snappedBounds, p);
    }
}

auto Stroke::getPointCount() const -> size_t { return this->points.size(); }

auto Stroke::getPointVector() const -> std::vector<Point> const& { return points; }

void Stroke::deletePointsFrom(size_t index) {
    points.resize(std::min(index, points.size()));
    this->sizeCalculated = false;
}

auto Stroke::getPoint(size_t index) const -> Point {
    if (index < 0 || index >= this->points.size()) {
        g_warning("Stroke::getPoint(%zu) out of bounds!", index);
        return Point(0., 0., Point::NO_PRESSURE);
    }
    return points.at(index);
}

Point Stroke::getPoint(PathParameter parameter) const {
    xoj_assert(parameter.isValid() && parameter.index < this->points.size() - 1);

    const Point& p = this->points[parameter.index];
    const Point& q = this->points[parameter.index + 1];
    Point res = p.relativeLineTo(q, parameter.t);
    if (hasPressure() && p.z > 0.0 && q.z > 0.0) {
        res.z = p.z + parameter.t * (q.z - p.z);
    } else {
        res.z = p.z;
    }
    return res;
}

auto Stroke::getPoints() const -> const Point* { return this->points.data(); }

void Stroke::setPointVectorInternal(const Range* const snappingBox) {
    if (!snappingBox || this->points.empty() || this->points.front().z != Point::NO_PRESSURE) {
        // We cannot deduce the bounding box from the snapping box if the stroke has pressure values
        this->sizeCalculated = false;
    } else {
        xoj_assert(snappingBox->isValid());
        this->snappedBounds = xoj::util::Rectangle<double>(*snappingBox);

        const double hx = isFlatHighlighterNib() ? flatNibHalfWidth(this->width) : 0.5 * this->width;
        const double hy = isFlatHighlighterNib() ? flatNibHalfHeight(this->width) : 0.5 * this->width;
        this->boundingBox.x = snappingBox->minX - hx;
        this->boundingBox.y = snappingBox->minY - hy;
        this->boundingBox.width = snappingBox->getWidth() + 2.0 * hx;
        this->boundingBox.height = snappingBox->getHeight() + 2.0 * hy;
        this->sizeCalculated = true;
    }
}

void Stroke::setPointVector(const std::vector<Point>& other, const Range* const snappingBox) {
    this->points = other;
    this->setPointVectorInternal(snappingBox);
}

void Stroke::setPointVector(std::vector<Point>&& other, const Range* const snappingBox) {
    this->points = std::move(other);
    this->setPointVectorInternal(snappingBox);
}


void Stroke::freeUnusedPointItems() { this->points = {begin(this->points), end(this->points)}; }

void Stroke::setToolType(StrokeTool type) {
    this->toolType = type;
    this->sizeCalculated = false;
}

auto Stroke::getToolType() const -> StrokeTool { return this->toolType; }

void Stroke::setLineStyle(const LineStyle& style) {
    this->lineStyle = style;
    this->sizeCalculated = false;
}

auto Stroke::getLineStyle() const -> const LineStyle& { return this->lineStyle; }

void Stroke::move(double dx, double dy) {
    for (auto&& point: points) {
        point.x += dx;
        point.y += dy;
    }
    this->boundingBox = this->boundingBox.translated(dx, dy);
    Element::snappedBounds = Element::snappedBounds.translated(dx, dy);
}

auto Stroke::getOrigin() const -> const xoj::util::Point<double>& {
    xoj_assert(!this->points.empty());
    return points.front().getPosition();
}

void Stroke::rotate(double x0, double y0, double th) {
    auto matrix = xoj::util::Matrix::TRANSLATION(x0, y0);
    matrix = matrix.rotate(th);
    matrix = matrix.translate(-x0, -y0);

    for (auto&& p: points) {
        auto coords = matrix * p.getPosition();
        p.x = coords.x;
        p.y = coords.y;
    }
    this->sizeCalculated = false;
    // Width and Height will likely be changed after this operation
}

void Stroke::scale(double x0, double y0, double fx, double fy, double rotation, bool restoreLineWidth) {
    double fz = (restoreLineWidth) ? 1 : sqrt(std::abs(fx * fy));

    auto matrix = xoj::util::Matrix::TRANSLATION(x0, y0);
    matrix = matrix.rotate(rotation);
    matrix = matrix.scale(fx, fy);
    matrix = matrix.rotate(-rotation);
    matrix = matrix.translate(-x0, -y0);

    for (auto&& p: points) {
        auto coords = matrix * p.getPosition();
        p.x = coords.x;
        p.y = coords.y;
        if (p.z != Point::NO_PRESSURE) {
            p.z *= fz;
        }
    }
    this->width *= fz;

    this->sizeCalculated = false;
}

auto Stroke::hasPressure() const -> bool {
    if (!this->points.empty()) {
        return this->points[0].z != Point::NO_PRESSURE;
    }
    return false;
}

auto Stroke::getAvgPressure() const -> double {
    return std::accumulate(begin(this->points), end(this->points), 0.0,
                           [](double l, Point const& p) { return l + p.z; }) /
           static_cast<double>(this->points.size());
}

void Stroke::updateBoundsLastTwoPressures() {
    if (!sizeCalculated || this->points.empty()) {
        return;
    }

    auto const pointCount = this->getPointCount();
    xoj_assert(pointCount >= 2);

    Point& p = this->points.back();
    Point& p2 = this->points[pointCount - 2];
    double pressure = std::max(p.z, p2.z);

    updateSnappedBounds(snappedBounds, p);
    updateBoundingBox(boundingBox, p, 0.5 * pressure);
    updateBoundingBox(boundingBox, p2, 0.5 * pressure);
}

void Stroke::scalePressure(double factor) {
    if (!hasPressure()) {
        return;
    }
    for (auto&& p: this->points) {
        p.z *= factor;
    }
    this->sizeCalculated = false;
}

void Stroke::setLastPressure(double pressure) {
    if (!this->points.empty()) {
        xoj_assert(pressure != Point::NO_PRESSURE);
        Point& back = this->points.back();
        back.z = pressure;
    }
}

void Stroke::setSecondToLastPressure(double pressure) {
    auto const pointCount = this->getPointCount();
    if (pointCount >= 2) {
        Point& p = this->points[pointCount - 2];
        p.z = pressure;
        updateBoundsLastTwoPressures();
    }
}

void Stroke::setPressure(const std::vector<double>& pressure) {
    // The last pressure is not used - as there is no line drawn from this point
    if (this->points.size() - 1 != pressure.size()) {
        g_warning("invalid pressure point count: %s, expected %s", std::to_string(pressure.size()).data(),
                  std::to_string(this->points.size() - 1).data());
    }

    auto max_size = std::min(pressure.size(), this->points.size() - 1);
    for (size_t i = 0U; i != max_size; ++i) {
        this->points[i].z = pressure[i];
    }
}

/**
 * checks if the stroke is intersected by the eraser rectangle
 */
auto Stroke::intersects(double x, double y, double halfEraserSize) const -> bool {
    if (this->points.empty()) {
        return false;
    }

    if (isFlatHighlighterNib()) {
        const double nibHalfW = flatNibHalfWidth(this->width);
        const double nibHalfH = flatNibHalfHeight(this->width);
        if (this->points.size() == 1) {
            return pointToFlatNibSegmentDist(x, y, points[0], points[0], nibHalfW, nibHalfH) <= halfEraserSize;
        }
        for (auto&& [p1, p2]: PairView(this->points)) {
            if (pointToFlatNibSegmentDist(x, y, p1, p2, nibHalfW, nibHalfH) <= halfEraserSize) {
                return true;
            }
        }
        return false;
    }

    if (this->points.size() == 1) {
        const double w = (points[0].z == Point::NO_PRESSURE) ? this->width : points[0].z;
        return std::hypot(points[0].x - x, points[0].y - y) <= halfEraserSize + 0.5 * w;
    }

    for (auto&& [p1, p2]: PairView(this->points)) {
        double ratio = 0.0;
        const double segDist = pointToSegmentDist(x, y, p1, p2, ratio);
        const double segW = (p1.z == Point::NO_PRESSURE)
                                    ? this->width
                                    : (p2.z == Point::NO_PRESSURE ? p1.z : (p1.z + ratio * (p2.z - p1.z)));
        if (segDist <= halfEraserSize + 0.5 * segW) {
            return true;
        }
    }

    return false;
}

double Stroke::distanceTo(double x, double y) const {
    if (this->points.empty()) {
        return std::numeric_limits<double>::max();
    }

    if (isFlatHighlighterNib()) {
        const double nibHalfW = flatNibHalfWidth(this->width);
        const double nibHalfH = flatNibHalfHeight(this->width);
        if (this->points.size() == 1) {
            return pointToFlatNibSegmentDist(x, y, points[0], points[0], nibHalfW, nibHalfH);
        }
        double distance = std::numeric_limits<double>::max();
        for (auto&& [p1, p2]: PairView(this->points)) {
            distance = std::min(distance, pointToFlatNibSegmentDist(x, y, p1, p2, nibHalfW, nibHalfH));
            if (distance <= 0.0) {
                return 0.0;
            }
        }
        return distance;
    }

    if (this->points.size() == 1) {
        const double w = (points[0].z == Point::NO_PRESSURE) ? this->width : points[0].z;
        return std::max(0.0, std::hypot(x - points[0].x, y - points[0].y) - 0.5 * w);
    }

    double distance = std::numeric_limits<double>::max();
    for (auto&& [p1, p2]: PairView(this->points)) {
        double ratio = 0.0;
        const double segDist = pointToSegmentDist(x, y, p1, p2, ratio);
        const double width = (p1.z == Point::NO_PRESSURE)
                                     ? this->width
                                     : (p2.z == Point::NO_PRESSURE ? p1.z : (p1.z + ratio * (p2.z - p1.z)));
        distance = std::clamp(segDist - 0.5 * width, 0.0, distance);
    }
    return distance;
}

static TinyVector<double, 2> clampIntersectionIntervalToSegment(const std::optional<Interval<double>>& intersections) {
    if (intersections) {
        TinyVector<double, 2> result;
        if (intersections->min > 0.0 && intersections->min <= 1.0) {
            result.emplace_back(intersections->min);
        }
        if (intersections->max > 0.0 && intersections->max <= 1.0) {
            result.emplace_back(intersections->max);
        }
        return result;
    }

    return {};
}

auto Stroke::intersectWithPaddedBox(const PaddedBox& box) const -> IntersectionParametersContainer {
    auto pointCount = this->points.size();
    if (pointCount < 2) {
        if (pointCount == 1 && box.isInsideInner(this->points.back())) {
            IntersectionParametersContainer result;
            result.emplace_back(0U, 0.0);
            result.emplace_back(0U, 0.0);
            return result;
        }
        return IntersectionParametersContainer();
    }
    return this->intersectWithPaddedBox(box, 0, pointCount - 2);
}

auto Stroke::intersectWithPaddedBox(const PaddedBox& box, size_t firstIndex, size_t lastIndex) const
        -> IntersectionParametersContainer {
    xoj_assert(firstIndex <= lastIndex && lastIndex < this->points.size() - 1);

    struct Flags {
        bool isInsideOuter;
        bool wentInsideInner;
        bool lastSegmentEndedOnBoundary;
    };

    auto initializeFlagsFromHalfTangentAtFirstKnot = [&box](const Point& firstKnot,
                                                            const Point& halfTangentControlPoint) -> Flags {
        if (box.isInsideInner(firstKnot)) {
            return {true, true, false};
        } else if (box.isInsideOuter(firstKnot)) {
            std::optional<Interval<double>> innerLineIntersections =
                    box.intersectLineWithInner(firstKnot, halfTangentControlPoint);
            // If the half tangent goes towards to inner shape, say we've been inside the inner shape
            return {true, innerLineIntersections && innerLineIntersections.value().max <= 0.0, false};
        }
        return {false, false, false};
    };

    size_t index = firstIndex;

    const PairView segments(this->points);
    auto segmentIt = std::next(segments.begin(), (std::ptrdiff_t)index);

    Flags flags = initializeFlagsFromHalfTangentAtFirstKnot(segmentIt.first(), segmentIt.second());

    DEBUG_ERASER(auto debugstream = serdes_stream<std::stringstream>();
                 debugstream << "Stroke::intersectWithPaddedBox debug:\n"; debugstream << std::boolalpha;
                 debugstream << "| * flags.isInsideOuter              = " << flags.isInsideOuter << std::endl;
                 debugstream << "| * flags.wentInsideInner            = " << flags.wentInsideInner << std::endl;
                 debugstream << "| * flags.lastSegmentEndedOnBoundary = " << flags.lastSegmentEndedOnBoundary
                             << std::endl;
                 debugstream << std::fixed;)

    IntersectionParametersContainer result;
    if (flags.isInsideOuter) {
        // We start inside the padded shape. Add a fake intersection parameter
        result.emplace_back(firstIndex, 0.0);
    }

    auto processSegment = [&flags, &box, &result DEBUG_ERASER(COMMA & debugstream)](
                                  const Point& firstKnot, const Point& secondKnot, size_t index) {
        DEBUG_ERASER(debugstream << "| * Segment " << std::setw(3) << index << std::setprecision(5);
                     debugstream << ": (" << std::setw(9) << firstKnot.x;
                     debugstream << " ; " << std::setw(9) << firstKnot.y;
                     debugstream << ") -- (" << std::setw(9) << secondKnot.x;
                     debugstream << " ; " << std::setw(9) << secondKnot.y;
                     debugstream << ")\n"
                                 << std::setprecision(17);  // High precision to detect numerical inaccuracy
        )

        auto outerIntersections = clampIntersectionIntervalToSegment(box.intersectLineWithOuter(firstKnot, secondKnot));
        if (!outerIntersections.empty() || box.isInsideOuter(firstKnot) || box.isInsideOuter(secondKnot)) {
            // Some part of the segment lies inside the padded shape
            auto innerIntersections =
                    clampIntersectionIntervalToSegment(box.intersectLineWithInner(firstKnot, secondKnot));
            auto itInner = innerIntersections.begin();
            auto itInnerEnd = innerIntersections.end();

            auto skipInnerIntersectionsBelowValue = [&itInner, itInnerEnd](double upToValue) -> bool {
                bool skipSome = false;
                while (itInner != itInnerEnd && *itInner < upToValue) {
                    skipSome = true;
                    ++itInner;
                }
                return skipSome;
            };

            if (flags.lastSegmentEndedOnBoundary) {
                flags.lastSegmentEndedOnBoundary = false;
                Point p = secondKnot;
                if (!outerIntersections.empty()) {
                    double t = 0.5 * outerIntersections.front();
                    p = firstKnot.relativeLineTo(secondKnot, t);
                }
                if (box.isInsideOuter(p) != (result.size() % 2 != 0)) {
                    // The stroke bounced back on the border and never got in or out
                    // Remove the last intersection point
                    xoj_assert(!result.empty());
                    result.pop_back();
                }
            }

            for (auto outerIntersection: outerIntersections) {
                flags.wentInsideInner |= skipInnerIntersectionsBelowValue(outerIntersection);

                DEBUG_ERASER(debugstream << "|  |  ** "
                                         << "wentInsideInner = " << flags.wentInsideInner << std::endl;)

                if (!flags.isInsideOuter || flags.wentInsideInner) {
                    result.emplace_back(index, outerIntersection);
                    if (outerIntersection == 1.0) {
                        flags.lastSegmentEndedOnBoundary = true;
                    }

                    DEBUG_ERASER(
                            if (!flags.isInsideOuter) {
                                debugstream << "|  |  ** going-in  (" << std::setw(3) << index << "," << std::setw(20)
                                            << outerIntersection << ")" << std::endl;
                            } if (flags.wentInsideInner) {
                                debugstream << "|  |  ** going-out (" << std::setw(3) << index << "," << std::setw(20)
                                            << outerIntersection << ")" << std::endl;
                            })
                } else {
                    xoj_assert(!result.empty());
                    DEBUG_ERASER(debugstream << "|  |  ** popping   (" << std::setw(3) << result.back().index << ","
                                             << std::setw(20) << result.back().t << ")" << std::endl;)
                    result.pop_back();
                }
                flags.wentInsideInner = false;
                flags.isInsideOuter = !flags.isInsideOuter;
            }
            if (itInner != itInnerEnd) {
                flags.wentInsideInner = true;
            }
        }
        DEBUG_ERASER(debugstream << "|  |__** result.size() = " << std::setw(3) << result.size() << std::endl;)
    };

    auto endSegmentIt = std::next(segments.begin(), (std::ptrdiff_t)(lastIndex + 1));
    for (; segmentIt != endSegmentIt; segmentIt++, index++) {
        processSegment(segmentIt.first(), segmentIt.second(), index);
    }

    auto isHalfTangentAtLastKnotGoingTowardInnerBox = [&box](const Point& lastKnot,
                                                             const Point& halfTangentControlPoint) -> bool {
        xoj_assert(box.isInsideOuter(lastKnot));
        std::optional<Interval<double>> innerLineIntersections =
                box.intersectLineWithInner(lastKnot, halfTangentControlPoint);
        return innerLineIntersections && innerLineIntersections.value().max < 0.0;
    };

    /**
     * Due to numerical imprecision, we could get inconsistent results
     * (typically when a stroke's point lies on outer boundary).
     * We try and detect those cases, and simply drop them
     */
    bool inconsistentResults = false;
    if (result.size() % 2) {
        // Not necessarily inconsistent: could be the stroke ends in outer shape
        --segmentIt;
        const Point& lastPoint = segmentIt.second();

        DEBUG_ERASER(debugstream << "|  |  Odd number of intersection points" << std::endl;)

        if (box.isInsideOuter(lastPoint)) {
            if (flags.wentInsideInner || isHalfTangentAtLastKnotGoingTowardInnerBox(lastPoint, segmentIt.first())) {
                result.emplace_back(index - 1, 1.0);
                DEBUG_ERASER(debugstream << "|  |  ** pushing   (" << std::setw(3) << result.back().index << ","
                                         << std::setw(20) << result.back().t << ")" << std::endl;)
            } else {
                DEBUG_ERASER(debugstream << "|  |  ** popping   (" << std::setw(3) << result.back().index << ","
                                         << std::setw(20) << result.back().t << ")" << std::endl;)
                result.pop_back();
            }
        } else {
            inconsistentResults = true;
        }
    }

    // Returns true if the result is inconsistent
    auto checkSanity = [&box, this DEBUG_ERASER(COMMA & debugstream)](
                               const IntersectionParametersContainer& res) -> bool {
        for (auto it1 = res.begin(), it2 = std::next(it1), end = res.end(); it1 != end; it1 += 2, it2 += 2) {
            const auto& paramStart = *it1;
            const auto& paramLast = *it2;
            DEBUG_ERASER(debugstream << "| SanityCheck on parameters (" << paramStart.index << " ; " << paramStart.t
                                     << ") -- (" << paramLast.index << " ; " << paramLast.t << ")" << std::endl;)
            Point testPoint;
            // Get a point on the stroke within the interval of parameters
            if (paramStart.index == paramLast.index) {
                testPoint = this->getPoint(PathParameter(paramStart.index, 0.5 * (paramStart.t + paramLast.t)));
                DEBUG_ERASER(debugstream << "| -------- getting point (" << paramStart.index << " ; "
                                         << 0.5 * (paramStart.t + paramLast.t) << ")" << std::endl;)
            } else {
                testPoint = this->getPoint((paramStart.index + paramLast.index + 1) / 2);
                DEBUG_ERASER(debugstream << "| -------- getting point (" << (paramStart.index + paramLast.index + 1) / 2
                                         << " ; 0.0)" << std::endl;)
            }
            if (!box.isInsideOuter(testPoint)) {
                DEBUG_ERASER(debugstream << "| --------- It is not in !!" << std::endl;)
                return true;
            }
            DEBUG_ERASER(debugstream << "| --------- It is in." << std::endl;)
        }
        return false;
    };

    inconsistentResults = inconsistentResults || checkSanity(result);

    if (inconsistentResults) {
        DEBUG_ERASER(const auto innerBox = box.getInnerRectangle(); const auto outerBox = box.getOuterRectangle();
                     debugstream << "| Inconsistent results!\n"; debugstream << "| * innerBox = (";
                     debugstream << std::setprecision(5); debugstream << std::setw(9) << innerBox.x << " ; ";
                     debugstream << std::setw(9) << innerBox.x + innerBox.width << ") -- (";
                     debugstream << std::setw(9) << innerBox.y << " ; ";
                     debugstream << std::setw(9) << innerBox.y + innerBox.height << ")\n";
                     debugstream << "| * outerBox = ("; debugstream << std::setw(9) << outerBox.x << " ; ";
                     debugstream << std::setw(9) << outerBox.x + outerBox.width << ") -- (";
                     debugstream << std::setw(9) << outerBox.y << " ; ";
                     debugstream << std::setw(9) << outerBox.y + outerBox.height << ")\n";
                     std::cout << debugstream.str();)
        return {};
    }

    return result;
}

/**
 * Updates the size
 * The size is needed to only redraw the requested part instead of redrawing
 * the whole page (performance reason).
 * Also used for Selected Bounding box.
 */
void Stroke::calcSize() const {
    if (this->points.empty()) {
        Element::boundingBox = Rectangle<double>{};
        Element::snappedBounds = Rectangle<double>{};
        return;
    }

    double minSnapX = std::numeric_limits<double>::max();
    double maxSnapX = std::numeric_limits<double>::lowest();
    double minSnapY = std::numeric_limits<double>::max();
    double maxSnapY = std::numeric_limits<double>::lowest();

    auto halfThick = 0.0;

    // #pragma omp parralel
    for (auto&& p: points) {
        halfThick = std::max(halfThick, p.z);
        minSnapX = std::min(minSnapX, p.x);
        minSnapY = std::min(minSnapY, p.y);
        maxSnapX = std::max(maxSnapX, p.x);
        maxSnapY = std::max(maxSnapY, p.y);
    }

    double hx = 0.0;
    double hy = 0.0;
    if (isFlatHighlighterNib()) {
        hx = flatNibHalfWidth(this->width);
        hy = flatNibHalfHeight(this->width);
    } else {
        halfThick = points[0].z != Point::NO_PRESSURE ? halfThick / 2.0 : this->width / 2.0;
        hx = halfThick;
        hy = halfThick;
    }

    auto minX = minSnapX - hx;
    auto minY = minSnapY - hy;
    auto maxX = maxSnapX + hx;
    auto maxY = maxSnapY + hy;

    Element::boundingBox = Rectangle<double>(minX, minY, maxX - minX, maxY - minY);
    Element::snappedBounds = Rectangle<double>(minSnapX, minSnapY, maxSnapX - minSnapX, maxSnapY - minSnapY);
}

auto Stroke::getErasable() const -> ErasableStroke* { return this->erasable; }

void Stroke::setErasable(ErasableStroke* erasable) { this->erasable = erasable; }

auto Stroke::getStrokeCapStyle() const -> StrokeCapStyle { return this->capStyle; }

void Stroke::setStrokeCapStyle(const StrokeCapStyle capStyle) {
    this->capStyle = capStyle;
    this->sizeCalculated = false;
}

double Stroke::flatNibHalfWidth(double strokeWidth) { return std::clamp(strokeWidth * 0.14, 0.8, 4.0); }

double Stroke::flatNibHalfHeight(double strokeWidth) { return std::max(0.5, strokeWidth * 0.5); }

bool Stroke::isFlatHighlighterNib() const {
    return this->toolType == StrokeTool::HIGHLIGHTER && this->capStyle == StrokeCapStyle::BUTT &&
           !this->lineStyle.hasDashes();
}

void Stroke::debugPrint() const {
    g_message("%s", FC(FORMAT_STR("Stroke {1} / hasPressure() = {2}") % (int64_t)this % this->hasPressure()));

    for (auto&& p: points) {
        g_message("%lf / %lf / %lf", p.x, p.y, p.z);
    }

    g_message("\n");
}
