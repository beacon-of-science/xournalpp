#include "StrokeViewHelper.h"

#include <algorithm>
#include <cmath>

#include "model/LineStyle.h"
#include "model/Point.h"
#include "model/StrokeContour.h"
#include "util/Assert.h"
#include "util/LoopUtil.h"
#include "util/PairView.h"
#include "util/Util.h"  // for cairo_set_dash_from_vector

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

void xoj::view::StrokeViewHelper::pathToCairo(cairo_t* cr, const std::vector<Point>& pts) {
    for_first_then_each(
            pts, [cr](auto const& first) { cairo_move_to(cr, first.x, first.y); },
            [cr](auto const& other) { cairo_line_to(cr, other.x, other.y); });
    if (pts.size() >= 4 && std::hypot(pts.front().x - pts.back().x, pts.front().y - pts.back().y) < 1e-3) {
        cairo_close_path(cr);
    }
}

namespace {
// Progressive axis snap weight: 0..2 deg -> 1.0, 2..6 deg -> smoothstep 1..0, >=6 deg -> 0.0
double computeProgressiveAxisSnapWeight(double offAxisDeg) {
    const double d = std::abs(offAxisDeg);
    if (d <= 2.0) {
        return 1.0;
    }
    if (d >= 6.0) {
        return 0.0;
    }
    const double t = (d - 2.0) / 4.0;
    return 1.0 - t * t * (3.0 - 2.0 * t);
}

void snapUnitAxisProgressive(double& ux, double& uy) {
    const double angDeg = std::atan2(uy, ux) * 180.0 / M_PI;
    const double absDeg = std::abs(angDeg);
    const double horizOff = std::min(absDeg, std::abs(180.0 - absDeg));
    const double vertOff = std::abs(absDeg - 90.0);
    if (horizOff < 6.0) {
        const double w = computeProgressiveAxisSnapWeight(horizOff);
        const double targetX = (ux >= 0.0) ? 1.0 : -1.0;
        const double targetY = 0.0;
        ux = ux + w * (targetX - ux);
        uy = uy + w * (targetY - uy);
    } else if (vertOff < 6.0) {
        const double w = computeProgressiveAxisSnapWeight(vertOff);
        const double targetX = 0.0;
        const double targetY = (uy >= 0.0) ? 1.0 : -1.0;
        ux = ux + w * (targetX - ux);
        uy = uy + w * (targetY - uy);
    } else {
        return;
    }
    const double norm = std::hypot(ux, uy);
    if (norm > 1e-6) {
        ux /= norm;
        uy /= norm;
    }
}
}  // namespace

std::vector<Point> xoj::view::StrokeViewHelper::regularizeFlatHighlighterPoints(const std::vector<Point>& raw,
                                                                                double strokeWidth, bool isFinal) {
    if (raw.empty()) {
        return {};
    }

    double arcLen = 0.0;
    for (size_t i = 1; i < raw.size(); ++i) {
        arcLen += std::hypot(raw[i].x - raw[i - 1].x, raw[i].y - raw[i - 1].y);
    }

    const double halfTap = std::max(1.5, strokeWidth * 0.35);
    if (raw.size() < 2 || arcLen < 2.2) {
        if (!isFinal && raw.size() >= 2 && arcLen >= 0.4) {
            return {Point(raw.front().x, raw.front().y, Point::NO_PRESSURE),
                    Point(raw.back().x, raw.back().y, Point::NO_PRESSURE)};
        }
        const Point& p0 = raw.front();
        return {Point(p0.x - halfTap, p0.y, Point::NO_PRESSURE),
                Point(p0.x + halfTap, p0.y, Point::NO_PRESSURE)};
    }

    // Preserve already closed contours verbatim
    if (raw.size() >= 4 && std::hypot(raw.front().x - raw.back().x, raw.front().y - raw.back().y) < 1e-3) {
        return raw;
    }

    const Point& S = raw.front();
    const Point& E = raw.back();
    const double dx = E.x - S.x;
    const double dy = E.y - S.y;
    const double chord = std::hypot(dx, dy);

    // 1. Straight / single-line band detection: snap near-H/near-V into a crisp rectangle strip
    if (chord >= 3.5 && arcLen <= chord * 1.18 + 6.0) {
        double maxPerpDev = 0.0;
        double sumLen = 0.0;
        double sumWx = 0.0;
        double sumWy = 0.0;
        for (size_t i = 0; i < raw.size(); ++i) {
            const double perp = std::abs((raw[i].x - S.x) * dy - (raw[i].y - S.y) * dx) / chord;
            maxPerpDev = std::max(maxPerpDev, perp);
            if (i > 0) {
                const double segL = std::hypot(raw[i].x - raw[i - 1].x, raw[i].y - raw[i - 1].y);
                sumLen += segL;
                sumWx += segL * 0.5 * (raw[i].x + raw[i - 1].x);
                sumWy += segL * 0.5 * (raw[i].y + raw[i - 1].y);
            }
        }
        const double weightedX = (sumLen > 1e-6) ? (sumWx / sumLen) : (0.5 * (S.x + E.x));
        const double weightedY = (sumLen > 1e-6) ? (sumWy / sumLen) : (0.5 * (S.y + E.y));
        const double absAng = std::abs(std::atan2(dy, dx) * 180.0 / M_PI);
        const double horizOffDeg = std::min(absAng, std::abs(180.0 - absAng));
        const double vertOffDeg = std::abs(absAng - 90.0);
        const double axisDevTol = std::max(4.5, strokeWidth * 0.42);

        if (maxPerpDev <= axisDevTol) {
            if (horizOffDeg < 6.0) {
                const double w = computeProgressiveAxisSnapWeight(horizOffDeg);
                const double y0 = S.y + w * (weightedY - S.y);
                const double y1 = E.y + w * (weightedY - E.y);
                return {Point(S.x, y0, Point::NO_PRESSURE), Point(E.x, y1, Point::NO_PRESSURE)};
            }
            if (vertOffDeg < 6.0) {
                const double w = computeProgressiveAxisSnapWeight(vertOffDeg);
                const double x0 = S.x + w * (weightedX - S.x);
                const double x1 = E.x + w * (weightedX - E.x);
                return {Point(x0, S.y, Point::NO_PRESSURE), Point(x1, E.y, Point::NO_PRESSURE)};
            }
        }
        if (maxPerpDev <= std::max(3.6, strokeWidth * 0.34)) {
            return {Point(S.x, S.y, Point::NO_PRESSURE), Point(E.x, E.y, Point::NO_PRESSURE)};
        }
    }

    // 2. Curved / multi-turn flat stroke: stabilize head and tail leads (>= 0.65 * width)
    // so CAIRO_LINE_CAP_BUTT never suffers wrist-jitter diagonal cuts or round-join bulge poke-through
    const double leadLen = std::max(6.0, strokeWidth * 0.65);

    if (arcLen <= leadLen * 1.8) {
        if (chord >= 2.2) {
            const double absDeg = std::abs(std::atan2(dy, dx) * 180.0 / M_PI);
            const double horizOffDeg = std::min(absDeg, std::abs(180.0 - absDeg));
            const double vertOffDeg = std::abs(absDeg - 90.0);
            if (horizOffDeg < 6.0) {
                const double w = computeProgressiveAxisSnapWeight(horizOffDeg);
                const double my = 0.5 * (S.y + E.y);
                return {Point(S.x, S.y + w * (my - S.y), Point::NO_PRESSURE),
                        Point(E.x, E.y + w * (my - E.y), Point::NO_PRESSURE)};
            }
            if (vertOffDeg < 6.0) {
                const double w = computeProgressiveAxisSnapWeight(vertOffDeg);
                const double mx = 0.5 * (S.x + E.x);
                return {Point(S.x + w * (mx - S.x), S.y, Point::NO_PRESSURE),
                        Point(E.x + w * (mx - E.x), E.y, Point::NO_PRESSURE)};
            }
            return {Point(S.x, S.y, Point::NO_PRESSURE), Point(E.x, E.y, Point::NO_PRESSURE)};
        }
        const Point& p0 = raw.front();
        return {Point(p0.x - halfTap, p0.y, Point::NO_PRESSURE),
                Point(p0.x + halfTap, p0.y, Point::NO_PRESSURE)};
    }

    // Interpolate head anchor exactly `leadLen` from start
    Point anchorHead = raw.front();
    size_t headSegIdx = 0;
    double accum = 0.0;
    for (size_t i = 0; i + 1 < raw.size(); ++i) {
        const double segL = std::hypot(raw[i + 1].x - raw[i].x, raw[i + 1].y - raw[i].y);
        if (accum + segL >= leadLen && segL > 1e-6) {
            const double t = std::clamp((leadLen - accum) / segL, 0.0, 1.0);
            anchorHead = Point(raw[i].x + (raw[i + 1].x - raw[i].x) * t,
                               raw[i].y + (raw[i + 1].y - raw[i].y) * t, Point::NO_PRESSURE);
            headSegIdx = i;
            break;
        }
        accum += segL;
    }

    double uhx = S.x - anchorHead.x;
    double uhy = S.y - anchorHead.y;
    const double hLen = std::hypot(uhx, uhy);
    if (hLen > 1e-5) {
        uhx /= hLen;
        uhy /= hLen;
    } else if (chord > 1e-5) {
        uhx = -dx / chord;
        uhy = -dy / chord;
    } else {
        uhx = -1.0;
        uhy = 0.0;
    }
    snapUnitAxisProgressive(uhx, uhy);
    const double projH = std::max(leadLen, (S.x - anchorHead.x) * uhx + (S.y - anchorHead.y) * uhy);
    const Point cleanStart(anchorHead.x + uhx * projH, anchorHead.y + uhy * projH, Point::NO_PRESSURE);

    // Interpolate tail anchor exactly `leadLen` from end
    Point anchorTail = raw.back();
    size_t tailSegIdx = raw.size() - 2;
    accum = 0.0;
    for (size_t i = raw.size() - 1; i > 0; --i) {
        const double segL = std::hypot(raw[i].x - raw[i - 1].x, raw[i].y - raw[i - 1].y);
        if (accum + segL >= leadLen && segL > 1e-6) {
            const double t = std::clamp((leadLen - accum) / segL, 0.0, 1.0);
            anchorTail = Point(raw[i].x + (raw[i - 1].x - raw[i].x) * t,
                               raw[i].y + (raw[i - 1].y - raw[i].y) * t, Point::NO_PRESSURE);
            tailSegIdx = i - 1;
            break;
        }
        accum += segL;
    }

    double utx = E.x - anchorTail.x;
    double uty = E.y - anchorTail.y;
    const double tLen = std::hypot(utx, uty);
    if (tLen > 1e-5) {
        utx /= tLen;
        uty /= tLen;
    } else if (chord > 1e-5) {
        utx = dx / chord;
        uty = dy / chord;
    } else {
        utx = 1.0;
        uty = 0.0;
    }
    snapUnitAxisProgressive(utx, uty);
    const double projT = std::max(leadLen, (E.x - anchorTail.x) * utx + (E.y - anchorTail.y) * uty);
    const Point cleanEnd(anchorTail.x + utx * projT, anchorTail.y + uty * projT, Point::NO_PRESSURE);

    std::vector<Point> out;
    out.reserve(raw.size() + 2);
    out.push_back(cleanStart);
    out.push_back(anchorHead);
    if (headSegIdx < tailSegIdx) {
        for (size_t i = headSegIdx + 1; i <= tailSegIdx; ++i) {
            const Point& pt = raw[i];
            if (std::hypot(pt.x - out.back().x, pt.y - out.back().y) >= 1.0) {
                out.emplace_back(pt.x, pt.y, Point::NO_PRESSURE);
            }
        }
    }
    if (std::hypot(anchorTail.x - out.back().x, anchorTail.y - out.back().y) >= 1.0) {
        out.push_back(anchorTail);
    }
    out.push_back(cleanEnd);
    return out;
}

void xoj::view::StrokeViewHelper::addFlatNibRibbonToCairo(cairo_t* cr, const std::vector<Point>& pts,
                                                          double strokeWidth) {
    if (pts.empty()) {
        return;
    }
    const double h = std::max(0.5, strokeWidth * 0.5);
    const double w = std::clamp(strokeWidth * 0.14, 0.8, 4.0);  // full chisel width = clamp(0.28 * H, 1.6, 8.0)

    auto addRect = [&](const Point& p) {
        // Strictly clockwise winding so CAIRO_FILL_RULE_WINDING merges all segments with zero gaps
        cairo_move_to(cr, p.x - w, p.y - h);
        cairo_line_to(cr, p.x + w, p.y - h);
        cairo_line_to(cr, p.x + w, p.y + h);
        cairo_line_to(cr, p.x - w, p.y + h);
        cairo_close_path(cr);
    };

    addRect(pts.front());
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        const Point& A = pts[i];
        const Point& B = pts[i + 1];
        const double dx = B.x - A.x;
        const double dy = B.y - A.y;
        if (std::hypot(dx, dy) < 1e-4) {
            continue;
        }
        if (dx >= 0.0 && dy >= 0.0) {
            cairo_move_to(cr, A.x - w, A.y - h);
            cairo_line_to(cr, A.x + w, A.y - h);
            cairo_line_to(cr, B.x + w, B.y - h);
            cairo_line_to(cr, B.x + w, B.y + h);
            cairo_line_to(cr, B.x - w, B.y + h);
            cairo_line_to(cr, A.x - w, A.y + h);
        } else if (dx >= 0.0 && dy < 0.0) {
            cairo_move_to(cr, A.x - w, A.y - h);
            cairo_line_to(cr, B.x - w, B.y - h);
            cairo_line_to(cr, B.x + w, B.y - h);
            cairo_line_to(cr, B.x + w, B.y + h);
            cairo_line_to(cr, A.x + w, A.y + h);
            cairo_line_to(cr, A.x - w, A.y + h);
        } else if (dx < 0.0 && dy >= 0.0) {
            cairo_move_to(cr, B.x - w, B.y - h);
            cairo_line_to(cr, A.x - w, A.y - h);
            cairo_line_to(cr, A.x + w, A.y - h);
            cairo_line_to(cr, A.x + w, A.y + h);
            cairo_line_to(cr, B.x + w, B.y + h);
            cairo_line_to(cr, B.x - w, B.y + h);
        } else {
            cairo_move_to(cr, B.x - w, B.y - h);
            cairo_line_to(cr, B.x + w, B.y - h);
            cairo_line_to(cr, A.x + w, A.y - h);
            cairo_line_to(cr, A.x + w, A.y + h);
            cairo_line_to(cr, A.x - w, A.y + h);
            cairo_line_to(cr, B.x - w, B.y + h);
        }
        cairo_close_path(cr);
    }
}

/**
 * No pressure sensitivity, one line is drawn
 */
void xoj::view::StrokeViewHelper::drawNoPressure(cairo_t* cr, const std::vector<Point>& pts, const double strokeWidth,
                                                 const LineStyle& lineStyle, double dashOffset) {
    cairo_set_line_width(cr, strokeWidth);

    const auto& dashes = lineStyle.getDashes();
    Util::cairo_set_dash_from_vector(cr, dashes, dashOffset);

    pathToCairo(cr, pts);
    cairo_stroke(cr);
}

/**
 * Draw a stroke with pressure, for this multiple lines with different widths needs to be drawn
 */
double xoj::view::StrokeViewHelper::drawWithPressure(cairo_t* cr, const std::vector<Point>& pts,
                                                     const LineStyle& lineStyle, double dashOffset) {
    const auto& dashes = lineStyle.getDashes();
    if (pts.size() == 2 && pts.front().equalsPos(pts.back())) {
        // Single dot
        cairo_arc(cr, pts.front().x, pts.front().y, .5 * pts.front().z, 0, 2. * M_PI);
    } else if (!dashes.empty()) {
        dashOffset = StrokeContourDashes(pts, dashes).addToCairo(cr, dashOffset);
    } else {
        StrokeContour(pts).addToCairo(cr);
    }
    cairo_fill(cr);
    return dashOffset;
}
