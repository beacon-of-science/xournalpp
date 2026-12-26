/**
 * Xournal++
 *
 * @brief Small structure for a square with a padding
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

#include "model/Point.h"
#include "util/Interval.h"
#include "util/Range.h"
#include "util/Rectangle.h"

struct PaddedBox {
    Point center;
    double halfSize;
    double halfSizeWithPadding;
    // Optional anisotropic flat-nib half-extents (0, 0 for circular eraser)
    double halfExtendX = 0.0;
    double halfExtendY = 0.0;
    // Optional sweep start center for continuous capsule collision
    std::optional<Point> segmentStart = std::nullopt;

    xoj::util::Rectangle<double> getInnerRectangle() const {
        return makeBoundingRect(halfSize);
    }
    xoj::util::Rectangle<double> getOuterRectangle() const {
        return makeBoundingRect(halfSizeWithPadding);
    }

    void addToRange(Range& range) const {
        const double ex = halfSizeWithPadding + halfExtendX;
        const double ey = halfSizeWithPadding + halfExtendY;
        range.addPoint(center.x - ex, center.y - ey);
        range.addPoint(center.x + ex, center.y + ey);
        if (segmentStart.has_value()) {
            range.addPoint(segmentStart->x - ex, segmentStart->y - ey);
            range.addPoint(segmentStart->x + ex, segmentStart->y + ey);
        }
    }

    bool isInsideInner(const Point& p) const { return isInsideRadius(p, halfSize); }
    bool isInsideOuter(const Point& p) const { return isInsideRadius(p, halfSizeWithPadding); }

    std::optional<Interval<double>> intersectLineWithInner(const Point& p, const Point& q) const {
        return intersectLineWithRadius(p, q, halfSize);
    }
    std::optional<Interval<double>> intersectLineWithOuter(const Point& p, const Point& q) const {
        return intersectLineWithRadius(p, q, halfSizeWithPadding);
    }

private:
    xoj::util::Rectangle<double> makeBoundingRect(double radius) const {
        const double ex = radius + halfExtendX;
        const double ey = radius + halfExtendY;
        double minX = center.x - ex;
        double maxX = center.x + ex;
        double minY = center.y - ey;
        double maxY = center.y + ey;
        if (segmentStart.has_value()) {
            minX = std::min(minX, segmentStart->x - ex);
            maxX = std::max(maxX, segmentStart->x + ex);
            minY = std::min(minY, segmentStart->y - ey);
            maxY = std::max(maxY, segmentStart->y + ey);
        }
        return {minX, minY, maxX - minX, maxY - minY};
    }

    static bool isInsideRoundedRect(const Point& p, const Point& c, double r, double hx, double hy) {
        const double dx = std::max(0.0, std::abs(p.x - c.x) - hx);
        const double dy = std::max(0.0, std::abs(p.y - c.y) - hy);
        return (dx * dx + dy * dy) <= r * r;
    }

    static bool isInsideCapsule(const Point& p, const Point& a, const Point& b, double r) {
        const double abx = b.x - a.x;
        const double aby = b.y - a.y;
        const double lenSq = abx * abx + aby * aby;
        const double t = (lenSq > 1e-18) ? std::clamp(((p.x - a.x) * abx + (p.y - a.y) * aby) / lenSq, 0.0, 1.0) : 0.0;
        const double dx = p.x - (a.x + t * abx);
        const double dy = p.y - (a.y + t * aby);
        return (dx * dx + dy * dy) <= r * r;
    }

    bool isInsideRadius(const Point& p, double r) const {
        if (segmentStart.has_value() && halfExtendX <= 0.0 && halfExtendY <= 0.0) {
            return isInsideCapsule(p, *segmentStart, center, r);
        }
        return isInsideRoundedRect(p, center, r, halfExtendX, halfExtendY);
    }

    static void mergeInterval(std::optional<Interval<double>>& dst, const std::optional<Interval<double>>& src) {
        if (!src.has_value()) {
            return;
        }
        if (!dst.has_value()) {
            dst = src;
        } else {
            dst->min = std::min(dst->min, src->min);
            dst->max = std::max(dst->max, src->max);
        }
    }

    static std::optional<Interval<double>> intersectLineWithCircle(const Point& p, const Point& q, const Point& c,
                                                                   double r) {
        const double dx = q.x - p.x;
        const double dy = q.y - p.y;
        const double a = dx * dx + dy * dy;
        if (a < 1e-18) {
            return std::nullopt;
        }
        const double fx = p.x - c.x;
        const double fy = p.y - c.y;
        const double b = 2.0 * (fx * dx + fy * dy);
        const double cc = fx * fx + fy * fy - r * r;
        const double disc = b * b - 4.0 * a * cc;
        if (disc < 0.0) {
            return std::nullopt;
        }
        const double s = std::sqrt(std::max(0.0, disc));
        const double inv2a = 0.5 / a;
        return Interval<double>::getInterval((-b - s) * inv2a, (-b + s) * inv2a);
    }

    static std::optional<Interval<double>> intersectLineWithStrip(double a1, double a2, double stripMin,
                                                                  double stripMax) {
        const double da = a2 - a1;
        if (std::abs(da) < 1e-18) {
            if (a1 >= stripMin && a1 <= stripMax) {
                return Interval<double>{-1e300, 1e300};
            }
            return std::nullopt;
        }
        const double inv = 1.0 / da;
        return Interval<double>::getInterval((stripMin - a1) * inv, (stripMax - a1) * inv);
    }

    static std::optional<Interval<double>> intersectLineWithAxisRect(const Point& p, const Point& q, double minX,
                                                                     double maxX, double minY, double maxY) {
        const double dx = q.x - p.x;
        const double dy = q.y - p.y;
        if (dx * dx + dy * dy < 1e-18) {
            return std::nullopt;
        }
        auto ix = intersectLineWithStrip(p.x, q.x, minX, maxX);
        if (!ix.has_value()) {
            return std::nullopt;
        }
        auto iy = intersectLineWithStrip(p.y, q.y, minY, maxY);
        if (!iy.has_value()) {
            return std::nullopt;
        }
        return ix->intersect(*iy);
    }

    static std::optional<Interval<double>> intersectLineWithRoundedRect(const Point& p, const Point& q, const Point& c,
                                                                        double r, double hx, double hy) {
        if (hx <= 0.0 && hy <= 0.0) {
            return intersectLineWithCircle(p, q, c, r);
        }
        // Minkowski sum of [-hx, hx] x [-hy, hy] and disk B(0, r) is the convex union
        // of two overlapping axis-aligned rectangles and four corner disks.
        std::optional<Interval<double>> res;
        mergeInterval(res, intersectLineWithAxisRect(p, q, c.x - (hx + r), c.x + (hx + r), c.y - hy, c.y + hy));
        mergeInterval(res, intersectLineWithAxisRect(p, q, c.x - hx, c.x + hx, c.y - (hy + r), c.y + (hy + r)));
        mergeInterval(res, intersectLineWithCircle(p, q, Point(c.x - hx, c.y - hy), r));
        mergeInterval(res, intersectLineWithCircle(p, q, Point(c.x + hx, c.y - hy), r));
        mergeInterval(res, intersectLineWithCircle(p, q, Point(c.x - hx, c.y + hy), r));
        mergeInterval(res, intersectLineWithCircle(p, q, Point(c.x + hx, c.y + hy), r));
        return res;
    }

    static std::optional<Interval<double>> intersectLineWithRotatedRect(const Point& p, const Point& q,
                                                                        const Point& a, const Point& b, double r) {
        const double abx = b.x - a.x;
        const double aby = b.y - a.y;
        const double len = std::hypot(abx, aby);
        if (len < 1e-12) {
            return std::nullopt;
        }
        const double ux = abx / len;
        const double uy = aby / len;
        const double nx = -uy;
        const double ny = ux;

        const double pu = (p.x - a.x) * ux + (p.y - a.y) * uy;
        const double qu = (q.x - a.x) * ux + (q.y - a.y) * uy;
        auto iu = intersectLineWithStrip(pu, qu, 0.0, len);
        if (!iu.has_value()) {
            return std::nullopt;
        }
        const double pn = (p.x - a.x) * nx + (p.y - a.y) * ny;
        const double qn = (q.x - a.x) * nx + (q.y - a.y) * ny;
        auto in = intersectLineWithStrip(pn, qn, -r, r);
        if (!in.has_value()) {
            return std::nullopt;
        }
        return iu->intersect(*in);
    }

    std::optional<Interval<double>> intersectLineWithRadius(const Point& p, const Point& q, double r) const {
        if (segmentStart.has_value() && halfExtendX <= 0.0 && halfExtendY <= 0.0) {
            std::optional<Interval<double>> res;
            mergeInterval(res, intersectLineWithCircle(p, q, *segmentStart, r));
            mergeInterval(res, intersectLineWithCircle(p, q, center, r));
            mergeInterval(res, intersectLineWithRotatedRect(p, q, *segmentStart, center, r));
            return res;
        }
        return intersectLineWithRoundedRect(p, q, center, r, halfExtendX, halfExtendY);
    }
};
