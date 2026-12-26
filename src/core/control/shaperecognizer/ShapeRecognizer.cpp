#include "ShapeRecognizer.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <utility>
#include <vector>

#include "model/Stroke.h"

namespace {
constexpr double kPi = 3.14159265358979323846;

double degToRad(double deg) { return deg * (kPi / 180.0); }
double radToDeg(double rad) { return rad * (180.0 / kPi); }

double pointDist(const Point& a, const Point& b) { return std::hypot(b.x - a.x, b.y - a.y); }

double pointLineDist(const Point& p, const Point& a, const Point& b) {
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double len = std::hypot(dx, dy);
    if (len < 1e-6) {
        return pointDist(p, a);
    }
    return std::abs(dx * (p.y - a.y) - dy * (p.x - a.x)) / len;
}

double polylineLength(const std::vector<Point>& pts) {
    double sum = 0.0;
    for (size_t i = 1; i < pts.size(); ++i) {
        sum += pointDist(pts[i - 1], pts[i]);
    }
    return sum;
}

void computeBounds(const std::vector<Point>& pts, double& minX, double& minY, double& maxX, double& maxY) {
    minX = minY = std::numeric_limits<double>::max();
    maxX = maxY = std::numeric_limits<double>::lowest();
    for (const auto& p: pts) {
        minX = std::min(minX, p.x);
        minY = std::min(minY, p.y);
        maxX = std::max(maxX, p.x);
        maxY = std::max(maxY, p.y);
    }
}

double normalizeAngleHalfPi(double a) {
    while (a > kPi * 0.5) a -= kPi;
    while (a < -kPi * 0.5) a += kPi;
    return a;
}

double angleBetweenVecs(double ax, double ay, double bx, double by) {
    const double la = std::hypot(ax, ay);
    const double lb = std::hypot(bx, by);
    if (la < 1e-6 || lb < 1e-6) return 0.0;
    const double c = std::clamp((ax * bx + ay * by) / (la * lb), -1.0, 1.0);
    return std::acos(c);
}

bool segmentsIntersect(const Point& a, const Point& b, const Point& c, const Point& d, Point* outPt = nullptr) {
    const double r_x = b.x - a.x;
    const double r_y = b.y - a.y;
    const double s_x = d.x - c.x;
    const double s_y = d.y - c.y;
    const double denom = r_x * s_y - r_y * s_x;
    if (std::abs(denom) < 1e-8) {
        return false;
    }
    const double qp_x = c.x - a.x;
    const double qp_y = c.y - a.y;
    const double t = (qp_x * s_y - qp_y * s_x) / denom;
    const double u = (qp_x * r_y - qp_y * r_x) / denom;
    if (t >= 0.0 && t <= 1.0 && u >= 0.0 && u <= 1.0) {
        if (outPt) {
            outPt->x = a.x + t * r_x;
            outPt->y = a.y + t * r_y;
            outPt->z = Point::NO_PRESSURE;
        }
        return true;
    }
    return false;
}

std::vector<Point> resampleByArcLength(const std::vector<Point>& raw, double step) {
    std::vector<Point> clean;
    clean.reserve(raw.size());
    for (const auto& p: raw) {
        if (clean.empty() || pointDist(clean.back(), p) >= 0.25) {
            clean.emplace_back(p.x, p.y, Point::NO_PRESSURE);
        }
    }
    if (clean.size() < 2) {
        return clean;
    }
    std::vector<Point> out;
    out.push_back(clean.front());
    double acc = 0.0;
    size_t i = 1;
    Point prev = clean.front();
    while (i < clean.size()) {
        const Point curr = clean[i];
        const double d = pointDist(prev, curr);
        if (d < 1e-6) {
            ++i;
            continue;
        }
        if (acc + d >= step) {
            const double t = (step - acc) / d;
            Point np(prev.x + t * (curr.x - prev.x), prev.y + t * (curr.y - prev.y), Point::NO_PRESSURE);
            out.push_back(np);
            prev = np;
            acc = 0.0;
        } else {
            acc += d;
            prev = curr;
            ++i;
        }
    }
    if (pointDist(out.back(), clean.back()) > 0.35) {
        out.push_back(clean.back());
    }
    return out;
}

int countInteriorSelfIntersections(const std::vector<Point>& pts) {
    if (pts.size() < 12) return 0;
    // Downsample coarsely to avoid micro-jitter false positives and keep O(N^2) tiny
    std::vector<Point> s;
    const size_t stride = std::max<size_t>(1, pts.size() / 48);
    for (size_t i = 0; i < pts.size(); i += stride) {
        s.push_back(pts[i]);
    }
    if (pointDist(s.back(), pts.back()) > 0.5) {
        s.push_back(pts.back());
    }
    const size_t n = s.size();
    if (n < 6) return 0;
    int hits = 0;
    const size_t endGuard = std::max<size_t>(2, n / 7);
    for (size_t i = 0; i + 1 < n; ++i) {
        for (size_t j = i + 3; j + 1 < n; ++j) {
            // Skip start/end closure region (where intentional closed loops meet)
            if (i < endGuard && j + endGuard >= n) continue;
            if (segmentsIntersect(s[i], s[i + 1], s[j], s[j + 1])) {
                ++hits;
                if (hits >= 3) return hits;
            }
        }
    }
    return hits;
}

Point snapLineEndAngle(const Point& start, const Point& end, double hvTolDeg = 4.0, double diagTolDeg = 2.5) {
    const double dx = end.x - start.x;
    const double dy = end.y - start.y;
    const double len = std::hypot(dx, dy);
    if (len < 1e-4) return end;
    const double deg = radToDeg(std::atan2(dy, dx));
    const double absDeg = std::abs(deg);
    if (absDeg <= hvTolDeg || absDeg >= 180.0 - hvTolDeg) {
        return Point(end.x, start.y, Point::NO_PRESSURE);
    }
    if (std::abs(absDeg - 90.0) <= hvTolDeg) {
        return Point(start.x, end.y, Point::NO_PRESSURE);
    }
    const double snaps[4] = {45.0, 135.0, -45.0, -135.0};
    for (double target: snaps) {
        if (std::abs(deg - target) <= diagTolDeg) {
            const double rad = degToRad(target);
            return Point(start.x + len * std::cos(rad), start.y + len * std::sin(rad), Point::NO_PRESSURE);
        }
    }
    return Point(end.x, end.y, Point::NO_PRESSURE);
}

std::unique_ptr<Stroke> makeUniformStroke(const Stroke* raw, const std::vector<Point>& pts) {
    auto s = std::make_unique<Stroke>();
    s->applyStyleFrom(raw);
    const double w = raw->hasPressure() ? raw->getAvgPressure() : raw->getWidth();
    s->setWidth(w);
    for (const auto& p: pts) {
        s->addPoint(Point(p.x, p.y, Point::NO_PRESSURE));
    }
    s->freeUnusedPointItems();
    return s;
}

// Zero-phase cusp-preserving denoiser for open strokes (prevents high-jitter micro-loops from breaking lines/arrows)
std::vector<Point> denoiseOpenStrokePreservingCusps(const std::vector<Point>& pts) {
    if (pts.size() < 6) {
        return pts;
    }
    std::vector<Point> cur = pts;
    std::vector<Point> nxt = pts;
    const size_t n = pts.size();

    for (int pass = 0; pass < 3; ++pass) {
        std::vector<bool> frozen(n, false);
        frozen.front() = true;
        frozen.back() = true;
        // Detect TRUE macro cusps over a wide window (>= 4 samples / ~8px) so high-frequency pen jitter
        // never freezes itself as fake cusps while genuine arrow tips & sqrt corners stay razor sharp.
        const size_t win = std::min<size_t>(5, std::max<size_t>(3, n / 10));
        for (size_t i = win; i + win < n; ++i) {
            const double ax = cur[i].x - cur[i - win].x;
            const double ay = cur[i].y - cur[i - win].y;
            const double bx = cur[i + win].x - cur[i].x;
            const double by = cur[i + win].y - cur[i].y;
            const double la = std::hypot(ax, ay);
            const double lb = std::hypot(bx, by);
            if (la > 6.0 && lb > 6.0) {
                const double cosAng = (ax * bx + ay * by) / (la * lb);
                if (cosAng < 0.20) {  // > ~78 deg macro turn
                    frozen[i] = true;
                    frozen[i - 1] = true;
                    frozen[i + 1] = true;
                }
            }
        }
        nxt[0] = cur[0];
        nxt[n - 1] = cur[n - 1];
        for (size_t i = 1; i + 1 < n; ++i) {
            if (frozen[i]) {
                nxt[i] = cur[i];
            } else {
                nxt[i] = Point(0.25 * cur[i - 1].x + 0.50 * cur[i].x + 0.25 * cur[i + 1].x,
                               0.25 * cur[i - 1].y + 0.50 * cur[i].y + 0.25 * cur[i + 1].y, Point::NO_PRESSURE);
            }
        }
        cur.swap(nxt);
    }

    // Soften pen-down / pen-up endpoint spike by linear extrapolation from nearby smoothed interior points.
    if (n >= 6) {
        const double ex0 = cur[2].x - (cur[4].x - cur[2].x);
        const double ey0 = cur[2].y - (cur[4].y - cur[2].y);
        if (pointDist(cur[0], Point(ex0, ey0)) <= 12.0) {
            cur[0] = Point(0.35 * cur[0].x + 0.65 * ex0, 0.35 * cur[0].y + 0.65 * ey0, Point::NO_PRESSURE);
        }
        const double ex1 = cur[n - 3].x + (cur[n - 3].x - cur[n - 5].x);
        const double ey1 = cur[n - 3].y + (cur[n - 3].y - cur[n - 5].y);
        if (pointDist(cur[n - 1], Point(ex1, ey1)) <= 12.0) {
            cur[n - 1] = Point(0.35 * cur[n - 1].x + 0.65 * ex1, 0.35 * cur[n - 1].y + 0.65 * ey1, Point::NO_PRESSURE);
        }
    }
    return cur;
}

bool computeLinePcaEndpoints(const std::vector<Point>& pts, size_t lo, size_t hiInclusive, Point& outStart,
                             Point& outEnd, double& outUx, double& outUy) {
    if (hiInclusive <= lo) return false;
    const size_t count = hiInclusive - lo + 1;
    double cx = 0.0, cy = 0.0;
    for (size_t i = lo; i <= hiInclusive; ++i) {
        cx += pts[i].x;
        cy += pts[i].y;
    }
    cx /= static_cast<double>(count);
    cy /= static_cast<double>(count);
    double xx = 0.0, yy = 0.0, xy = 0.0;
    for (size_t i = lo; i <= hiInclusive; ++i) {
        const double dx = pts[i].x - cx;
        const double dy = pts[i].y - cy;
        xx += dx * dx;
        yy += dy * dy;
        xy += dx * dy;
    }
    const double theta = 0.5 * std::atan2(2.0 * xy, xx - yy);
    double ux = std::cos(theta);
    double uy = std::sin(theta);
    // Align direction from first point to last point
    const double chordX = pts[hiInclusive].x - pts[lo].x;
    const double chordY = pts[hiInclusive].y - pts[lo].y;
    if (chordX * ux + chordY * uy < 0.0) {
        ux = -ux;
        uy = -uy;
    }
    const double t0 = (pts[lo].x - cx) * ux + (pts[lo].y - cy) * uy;
    const double t1 = (pts[hiInclusive].x - cx) * ux + (pts[hiInclusive].y - cy) * uy;
    outStart = Point(cx + t0 * ux, cy + t0 * uy, Point::NO_PRESSURE);
    outEnd = Point(cx + t1 * ux, cy + t1 * uy, Point::NO_PRESSURE);
    outUx = ux;
    outUy = uy;
    return true;
}

bool isOneSidedArcOrWave(const std::vector<Point>& pts, size_t lo, size_t hiInclusive, const Point& p0, double ux,
                         double uy, double chord) {
    if (hiInclusive <= lo + 3) return false;
    // Measure signed deviations against the TRUE endpoint chord (not the PCA axis, which shifts into an arc's belly).
    const double cdx = pts[hiInclusive].x - pts[lo].x;
    const double cdy = pts[hiInclusive].y - pts[lo].y;
    const double clen = std::hypot(cdx, cdy);
    const double axX = (clen > 1e-4) ? (cdx / clen) : ux;
    const double axY = (clen > 1e-4) ? (cdy / clen) : uy;
    const Point origin = (clen > 1e-4) ? pts[lo] : p0;
    const double nx = -axY;
    const double ny = axX;

    double signedSum = 0.0;
    int posCnt = 0, negCnt = 0;
    double firstHalfSum = 0.0, secondHalfSum = 0.0;
    int firstHalfCnt = 0, secondHalfCnt = 0;
    const size_t mid = lo + (hiInclusive - lo) / 2;
    const size_t interior = (hiInclusive - lo) > 1 ? (hiInclusive - lo - 1) : 1;
    for (size_t i = lo + 1; i < hiInclusive; ++i) {
        const double s = (pts[i].x - origin.x) * nx + (pts[i].y - origin.y) * ny;
        signedSum += s;
        if (s > 0.35) ++posCnt;
        else if (s < -0.35) ++negCnt;
        if (i <= mid) {
            firstHalfSum += s;
            ++firstHalfCnt;
        } else {
            secondHalfSum += s;
            ++secondHalfCnt;
        }
    }
    const double meanSigned = signedSum / static_cast<double>(interior);
    const double sameSideRatio =
            static_cast<double>(std::max(posCnt, negCnt)) / static_cast<double>(std::max(1, posCnt + negCnt));
    // Guard A: deliberate single-sided curve such as '(', 'C', shallow crescent
    if (sameSideRatio >= 0.78 && std::abs(meanSigned) > std::max(2.6, chord * 0.032)) {
        return true;
    }
    // Guard C: deliberate S-wave / tilde '~'
    if (firstHalfCnt >= 2 && secondHalfCnt >= 2) {
        const double m1 = firstHalfSum / static_cast<double>(firstHalfCnt);
        const double m2 = secondHalfSum / static_cast<double>(secondHalfCnt);
        const double waveThr = std::max(2.5, chord * 0.028);
        if ((m1 > waveThr && m2 < -waveThr) || (m1 < -waveThr && m2 > waveThr)) {
            return true;
        }
    }
    return false;
}

bool tryFitStraightLine(const std::vector<Point>& rawPts, const std::vector<Point>& smoothPts, Point& outStart,
                        Point& outEnd, double& outMaxPerp) {
    if (smoothPts.size() < 2 || rawPts.size() < 2) return false;
    Point fitStart{}, fitEnd{};
    double ux = 1.0, uy = 0.0;
    if (!computeLinePcaEndpoints(smoothPts, 0, smoothPts.size() - 1, fitStart, fitEnd, ux, uy)) {
        return false;
    }
    const double chord = pointDist(fitStart, fitEnd);
    if (chord < 16.0) return false;
    const double smoothLen = polylineLength(smoothPts);
    const double rawLen = polylineLength(rawPts);
    if (smoothLen > chord * 1.18 || rawLen > chord * 2.40) return false;

    double smoothMaxPerp = 0.0;
    double smoothSq = 0.0;
    for (const auto& p: smoothPts) {
        const double d = pointLineDist(p, fitStart, fitEnd);
        smoothMaxPerp = std::max(smoothMaxPerp, d);
        smoothSq += d * d;
    }
    const double smoothRms = std::sqrt(smoothSq / static_cast<double>(smoothPts.size()));
    if (smoothMaxPerp > std::max(7.0, chord * 0.085) || smoothRms > std::max(3.8, chord * 0.045)) {
        return false;
    }

    double rawMaxPerp = 0.0;
    for (const auto& p: rawPts) {
        rawMaxPerp = std::max(rawMaxPerp, pointLineDist(p, fitStart, fitEnd));
    }
    if (rawMaxPerp > std::max(11.0, chord * 0.135)) return false;

    // Guard A & C: reject intentional curves / parens / tildes while accepting symmetric hand tremor.
    if (isOneSidedArcOrWave(smoothPts, 0, smoothPts.size() - 1, fitStart, ux, uy, chord)) {
        return false;
    }

    // Guard B: macro-segment turn rejection protects sqrt, checkmark, '1'/'7', 'L'.
    const double macroStep = std::max(10.0, chord * 0.15);
    double prevDx = 0.0, prevDy = 0.0, prevLen = 0.0;
    size_t anchor = 0;
    for (size_t i = 1; i < smoothPts.size(); ++i) {
        const double sdx = smoothPts[i].x - smoothPts[anchor].x;
        const double sdy = smoothPts[i].y - smoothPts[anchor].y;
        const double slen = std::hypot(sdx, sdy);
        if (slen < macroStep && i + 1 < smoothPts.size()) continue;
        if (slen >= 4.0) {
            if (prevLen >= 4.0) {
                const double cosAng = (sdx * prevDx + sdy * prevDy) / (slen * prevLen);
                if (cosAng < 0.38) return false;
            }
            prevDx = sdx;
            prevDy = sdy;
            prevLen = slen;
            anchor = i;
        }
    }
    // Check head and tail sub-segments against main axis (<= 48 deg) to catch small hooks.
    const double endSpan = std::clamp(chord * 0.16, 8.0, 22.0);
    size_t headIdx = 1;
    while (headIdx + 1 < smoothPts.size() && pointDist(smoothPts.front(), smoothPts[headIdx]) < endSpan) {
        ++headIdx;
    }
    size_t tailIdx = smoothPts.size() - 2;
    while (tailIdx > 0 && pointDist(smoothPts.back(), smoothPts[tailIdx]) < endSpan) {
        --tailIdx;
    }
    const double headAng = radToDeg(angleBetweenVecs(smoothPts[headIdx].x - smoothPts.front().x,
                                                     smoothPts[headIdx].y - smoothPts.front().y, ux, uy));
    const double tailAng = radToDeg(angleBetweenVecs(smoothPts.back().x - smoothPts[tailIdx].x,
                                                     smoothPts.back().y - smoothPts[tailIdx].y, ux, uy));
    if (headAng > 48.0 || tailAng > 48.0) {
        return false;
    }

    outStart = fitStart;
    outEnd = snapLineEndAngle(outStart, fitEnd, 4.0, 2.5);
    outMaxPerp = smoothMaxPerp;
    return true;
}

bool tryFitSingleStrokeArrow(const std::vector<Point>& pts, Point& outStart, Point& outTip, double& outWingLen) {
    const double totalLen = polylineLength(pts);
    if (pts.size() < 8 || totalLen < 30.0) return false;

    std::vector<double> arc(pts.size(), 0.0);
    for (size_t i = 1; i < pts.size(); ++i) {
        arc[i] = arc[i - 1] + pointDist(pts[i - 1], pts[i]);
    }

    size_t bestIdx = 0;
    double bestTurnScore = -1.0;
    Point bestStart{};
    for (size_t i = 2; i + 2 < pts.size(); ++i) {
        const double frac = arc[i] / totalLen;
        if (frac < 0.45 || frac > 0.95) continue;
        const double stemLen = pointDist(pts.front(), pts[i]);
        if (stemLen < 22.0) continue;

        Point stemFitStart{}, stemFitEnd{};
        double sux = 1.0, suy = 0.0;
        if (!computeLinePcaEndpoints(pts, 0, i, stemFitStart, stemFitEnd, sux, suy)) continue;

        // Check stem straightness on smoothed points (tolerates strong jitter while keeping bent stems out).
        double stemMaxPerp = 0.0;
        double stemSq = 0.0;
        for (size_t k = 0; k <= i; ++k) {
            const double d = pointLineDist(pts[k], stemFitStart, stemFitEnd);
            stemMaxPerp = std::max(stemMaxPerp, d);
            stemSq += d * d;
        }
        const double stemRms = std::sqrt(stemSq / static_cast<double>(i + 1));
        if (stemMaxPerp > std::max(7.2, stemLen * 0.095) || stemRms > std::max(4.0, stemLen * 0.052)) continue;
        const double stemArc = arc[i];
        if (stemArc > stemLen * 1.18) continue;
        if (isOneSidedArcOrWave(pts, 0, i, stemFitStart, sux, suy, stemLen)) continue;

        const double fdx = pts[i].x - stemFitStart.x;
        const double fdy = pts[i].y - stemFitStart.y;
        const double flen = std::hypot(fdx, fdy);
        if (flen < 20.0) continue;
        const double ux = fdx / flen;
        const double uy = fdy / flen;
        const double tailSpan = totalLen - arc[i];
        if (tailSpan < 5.5 || tailSpan > stemLen * 1.05) continue;

        size_t farIdx = i;
        double maxWingDist = 0.0;
        double maxFwdOvershoot = 0.0;
        for (size_t m = i + 1; m < pts.size(); ++m) {
            const double dxm = pts[m].x - pts[i].x;
            const double dym = pts[m].y - pts[i].y;
            const double d = std::hypot(dxm, dym);
            if (d > maxWingDist) {
                maxWingDist = d;
                farIdx = m;
            }
            const double fwdProj = dxm * ux + dym * uy;
            if (fwdProj > maxFwdOvershoot) {
                maxFwdOvershoot = fwdProj;
            }
        }
        const double maxAllowedWing = std::max(30.0, stemLen * 0.42);
        // Stricter minimum wing length so checkmarks and digits 1/7 are not turned into arrows
        if (maxWingDist < std::max(9.5, stemLen * 0.14) || maxWingDist > maxAllowedWing) continue;
        if (maxFwdOvershoot > std::max(7.0, stemLen * 0.09)) continue;

        const double tdx = pts[farIdx].x - pts[i].x;
        const double tdy = pts[farIdx].y - pts[i].y;
        const double turnDeg = radToDeg(angleBetweenVecs(fdx, fdy, tdx, tdy));
        const double wingPerp = pointLineDist(pts[farIdx], stemFitStart, pts[i]);
        // Allow slightly wider barb angles (102..176 deg) while blocking straight-line micro-backtracking.
        if (turnDeg >= 102.0 && turnDeg <= 176.0 && (turnDeg <= 170.0 || wingPerp >= 3.0)) {
            const double score = maxWingDist - stemMaxPerp * 1.7 - std::max(0.0, maxFwdOvershoot) * 2.5 +
                                 ((pts[i].x - stemFitStart.x) * ux + (pts[i].y - stemFitStart.y) * uy) * 0.14;
            if (score > bestTurnScore) {
                bestTurnScore = score;
                bestIdx = i;
                bestStart = stemFitStart;
            }
        }
    }

    if (bestIdx == 0) return false;
    const Point start = bestStart;
    const Point tip = snapLineEndAngle(start, pts[bestIdx], 4.5, 2.5);
    const double stemLen = pointDist(start, tip);
    if (stemLen < 22.0) return false;
    outStart = start;
    outTip = tip;
    outWingLen = std::clamp(stemLen * 0.18, 9.0, 24.0);
    return true;
}

bool trimClosedLoop(const std::vector<Point>& pts, double totalLen, std::vector<Point>& outClosed) {
    if (pts.size() < 10) return false;
    const size_t n = pts.size();
    const size_t headMax = std::max<size_t>(2, n / 10);
    const size_t tailMin = n - 1 - std::max<size_t>(2, n / 10);
    const double closeTol = std::max(10.0, totalLen * 0.085);

    double bestDist = std::numeric_limits<double>::max();
    size_t bestI = 0, bestJ = n - 1;
    bool foundIsect = false;
    Point isectPt{};

    // First look for actual head-tail crossing (cleanest tail trimming)
    for (size_t i = 0; i < headMax && !foundIsect; ++i) {
        for (size_t j = tailMin; j + 1 < n; ++j) {
            if (j <= i + 4) continue;
            Point ip{};
            if (segmentsIntersect(pts[i], pts[i + 1], pts[j], pts[j + 1], &ip)) {
                bestI = i + 1;
                bestJ = j;
                isectPt = ip;
                foundIsect = true;
                break;
            }
        }
    }

    if (foundIsect) {
        outClosed.clear();
        outClosed.push_back(isectPt);
        for (size_t k = bestI; k <= bestJ; ++k) {
            outClosed.push_back(pts[k]);
        }
        if (polylineLength(outClosed) >= totalLen * 0.65 && outClosed.size() >= 6) {
            return true;
        }
    }

    // Fallback: minimum Euclidean distance between head and tail
    for (size_t i = 0; i <= headMax; ++i) {
        for (size_t j = tailMin; j < n; ++j) {
            if (j <= i + 4) continue;
            const double d = pointDist(pts[i], pts[j]);
            if (d < bestDist) {
                bestDist = d;
                bestI = i;
                bestJ = j;
            }
        }
    }
    if (bestDist <= closeTol) {
        outClosed.clear();
        const Point mid((pts[bestI].x + pts[bestJ].x) * 0.5, (pts[bestI].y + pts[bestJ].y) * 0.5, Point::NO_PRESSURE);
        outClosed.push_back(mid);
        for (size_t k = bestI + 1; k < bestJ; ++k) {
            outClosed.push_back(pts[k]);
        }
        if (polylineLength(outClosed) >= totalLen * 0.62 && outClosed.size() >= 6) {
            return true;
        }
    }
    return false;
}

void rdpRecursive(const std::vector<Point>& pts, size_t lo, size_t hi, double eps, std::vector<bool>& keep) {
    if (hi <= lo + 1) return;
    double maxD = -1.0;
    size_t idx = lo;
    for (size_t i = lo + 1; i < hi; ++i) {
        const double d = pointLineDist(pts[i], pts[lo], pts[hi]);
        if (d > maxD) {
            maxD = d;
            idx = i;
        }
    }
    if (maxD > eps) {
        keep[idx] = true;
        rdpRecursive(pts, lo, idx, eps, keep);
        rdpRecursive(pts, idx, hi, eps, keep);
    }
}

std::vector<size_t> extractCorners(const std::vector<Point>& pts, bool isClosed, double diag, double totalLen) {
    const size_t n = pts.size();
    if (n < 3) return {};
    const double eps = std::clamp(diag * 0.042, 3.0, 14.0);
    std::vector<bool> keep(n, false);

    if (isClosed) {
        // Split loop at the pair of farthest points so RDP never picks an arbitrary seam
        size_t i0 = 0;
        double maxD0 = -1.0;
        for (size_t i = 1; i < n; ++i) {
            const double d = pointDist(pts[0], pts[i]);
            if (d > maxD0) {
                maxD0 = d;
                i0 = i;
            }
        }
        size_t i1 = i0;
        double maxD1 = -1.0;
        for (size_t i = 0; i < n; ++i) {
            const double d = pointDist(pts[i0], pts[i]);
            if (d > maxD1) {
                maxD1 = d;
                i1 = i;
            }
        }
        if (i0 > i1) std::swap(i0, i1);
        keep[i0] = true;
        keep[i1] = true;
        rdpRecursive(pts, i0, i1, eps, keep);
        // Wrap-around branch
        std::vector<Point> wrap;
        std::vector<size_t> wrapMap;
        for (size_t i = i1; i < n; ++i) {
            wrap.push_back(pts[i]);
            wrapMap.push_back(i);
        }
        for (size_t i = 0; i <= i0; ++i) {
            wrap.push_back(pts[i]);
            wrapMap.push_back(i);
        }
        if (wrap.size() >= 3) {
            std::vector<bool> wKeep(wrap.size(), false);
            wKeep.front() = true;
            wKeep.back() = true;
            rdpRecursive(wrap, 0, wrap.size() - 1, eps, wKeep);
            for (size_t k = 0; k < wrap.size(); ++k) {
                if (wKeep[k]) keep[wrapMap[k]] = true;
            }
        }
    } else {
        keep.front() = true;
        keep.back() = true;
        rdpRecursive(pts, 0, n - 1, eps, keep);
    }

    std::vector<size_t> idx;
    for (size_t i = 0; i < n; ++i) {
        if (keep[i]) idx.push_back(i);
    }

    // Refine corner indices to local curvature maximum within +/- 3 samples
    if (n >= 12) {
        for (size_t k = 0; k < idx.size(); ++k) {
            if (!isClosed && (k == 0 || k + 1 == idx.size())) continue;
            const size_t base = idx[k];
            const size_t win = 3;
            double bestTurn = -1.0;
            size_t bestIdx = base;
            for (int off = -static_cast<int>(win); off <= static_cast<int>(win); ++off) {
                const int cand = isClosed ? ((static_cast<int>(base) + off + static_cast<int>(n)) % static_cast<int>(n))
                                          : std::clamp(static_cast<int>(base) + off, 1, static_cast<int>(n) - 2);
                const size_t pIdx = isClosed ? (static_cast<size_t>(cand + static_cast<int>(n) - 4) % n)
                                             : static_cast<size_t>(std::max(0, cand - 4));
                const size_t nIdx = isClosed ? (static_cast<size_t>(cand + 4) % n)
                                             : static_cast<size_t>(std::min<int>(static_cast<int>(n) - 1, cand + 4));
                const double turn = angleBetweenVecs(pts[cand].x - pts[pIdx].x, pts[cand].y - pts[pIdx].y,
                                                     pts[nIdx].x - pts[cand].x, pts[nIdx].y - pts[cand].y);
                if (turn > bestTurn) {
                    bestTurn = turn;
                    bestIdx = static_cast<size_t>(cand);
                }
            }
            idx[k] = bestIdx;
        }
        if (isClosed) {
            std::sort(idx.begin(), idx.end());
            idx.erase(std::unique(idx.begin(), idx.end()), idx.end());
        }
    }

    // Prune tiny spurious edges and merge nearly collinear consecutive edges
    const double minEdgeLen = std::max(8.0, totalLen * 0.07);
    bool changed = true;
    while (changed && idx.size() >= (isClosed ? 4 : 3)) {
        changed = false;
        const size_t m = idx.size();
        // Remove shortest edge if below threshold
        for (size_t k = 0; k < m; ++k) {
            if (!isClosed && (k == 0 || k + 1 == m)) continue;
            const size_t prev = idx[(k + m - 1) % m];
            const size_t cur = idx[k];
            const size_t next = idx[(k + 1) % m];
            const double dPrev = pointDist(pts[prev], pts[cur]);
            const double dNext = pointDist(pts[cur], pts[next]);
            const double turnDeg = radToDeg(angleBetweenVecs(pts[cur].x - pts[prev].x, pts[cur].y - pts[prev].y,
                                                             pts[next].x - pts[cur].x, pts[next].y - pts[cur].y));
            if (turnDeg < 18.0 || std::min(dPrev, dNext) < minEdgeLen) {
                idx.erase(idx.begin() + static_cast<ptrdiff_t>(k));
                changed = true;
                break;
            }
        }
    }
    return idx;
}

void measurePolyErrors(const std::vector<Point>& pts, const std::vector<size_t>& corners, bool isClosed,
                       double& outMaxEdgeDev, double& outRmsErr, bool& outEdgesStraight) {
    outMaxEdgeDev = 0.0;
    double sqSum = 0.0;
    size_t count = 0;
    outEdgesStraight = true;
    const size_t m = corners.size();
    const size_t segCount = isClosed ? m : (m > 0 ? m - 1 : 0);
    const size_t n = pts.size();

    for (size_t s = 0; s < segCount; ++s) {
        const size_t aIdx = corners[s];
        const size_t bIdx = corners[(s + 1) % m];
        const Point A = pts[aIdx];
        const Point B = pts[bIdx];
        const double edgeLen = pointDist(A, B);
        double maxDev = 0.0;

        size_t cur = aIdx;
        size_t steps = 0;
        while (steps++ < n) {
            const double d = pointLineDist(pts[cur], A, B);
            maxDev = std::max(maxDev, d);
            sqSum += d * d;
            ++count;
            if (cur == bIdx) break;
            cur = (cur + 1) % n;
        }
        outMaxEdgeDev = std::max(outMaxEdgeDev, maxDev);
        if (maxDev > std::max(5.5, edgeLen * 0.115)) {
            outEdgesStraight = false;
        }
    }
    outRmsErr = count > 0 ? std::sqrt(sqSum / static_cast<double>(count)) : 999.0;
}

bool intersectInfiniteLines(const Point& p1, double dx1, double dy1, const Point& p2, double dx2, double dy2,
                            Point& out) {
    const double det = dx1 * dy2 - dy1 * dx2;
    if (std::abs(det) < 1e-6) return false;
    const double qpx = p2.x - p1.x;
    const double qpy = p2.y - p1.y;
    const double t = (qpx * dy2 - qpy * dx2) / det;
    out = Point(p1.x + t * dx1, p1.y + t * dy1, Point::NO_PRESSURE);
    return true;
}

std::vector<Point> regularizeClosedPolygon(const std::vector<Point>& rawVerts, ShapeRecognizer::Kind& outKind) {
    const size_t k = rawVerts.size();
    if (k == 4) {
        // Compute corner interior turns and side vectors
        double maxRightAngleErr = 0.0;
        std::array<Point, 4> dirs{};
        std::array<double, 4> lens{};
        for (size_t i = 0; i < 4; ++i) {
            const Point& a = rawVerts[i];
            const Point& b = rawVerts[(i + 1) % 4];
            const double dx = b.x - a.x;
            const double dy = b.y - a.y;
            lens[i] = std::hypot(dx, dy);
            dirs[i] = lens[i] > 1e-6 ? Point(dx / lens[i], dy / lens[i]) : Point(1, 0);
        }
        for (size_t i = 0; i < 4; ++i) {
            const double turn = radToDeg(angleBetweenVecs(dirs[i].x, dirs[i].y, dirs[(i + 1) % 4].x, dirs[(i + 1) % 4].y));
            maxRightAngleErr = std::max(maxRightAngleErr, std::abs(turn - 90.0));
        }

        // Rectangle (with optional square regularization & horizontal/vertical snap)
        if (maxRightAngleErr <= 24.0) {
            // Circular weighted mean of side angles modulo pi/2
            double sumCos = 0.0, sumSin = 0.0;
            for (size_t i = 0; i < 4; ++i) {
                const double ang4 = std::atan2(dirs[i].y, dirs[i].x) * 4.0;
                sumCos += lens[i] * std::cos(ang4);
                sumSin += lens[i] * std::sin(ang4);
            }
            double theta = std::atan2(sumSin, sumCos) * 0.25;
            if (std::abs(radToDeg(theta)) <= 3.5) {
                theta = 0.0;
            }
            const double ux = std::cos(theta), uy = std::sin(theta);
            const double vx = -uy, vy = ux;
            double minU = 1e18, maxU = -1e18, minV = 1e18, maxV = -1e18;
            for (const auto& p: rawVerts) {
                const double u = p.x * ux + p.y * uy;
                const double v = p.x * vx + p.y * vy;
                minU = std::min(minU, u);
                maxU = std::max(maxU, u);
                minV = std::min(minV, v);
                maxV = std::max(maxV, v);
            }
            double wRect = maxU - minU;
            double hRect = maxV - minV;
            const double cu = (minU + maxU) * 0.5;
            const double cv = (minV + maxV) * 0.5;
            const double ratio = std::min(wRect, hRect) > 1e-4 ? std::max(wRect, hRect) / std::min(wRect, hRect) : 9.0;
            if (ratio <= 1.06) {
                const double side = (wRect + hRect) * 0.5;
                wRect = hRect = side;
            }
            const double u0 = cu - wRect * 0.5, u1 = cu + wRect * 0.5;
            const double v0 = cv - hRect * 0.5, v1 = cv + hRect * 0.5;
            auto toWorld = [&](double u, double v) {
                return Point(u * ux + v * vx, u * uy + v * vy, Point::NO_PRESSURE);
            };
            outKind = ShapeRecognizer::Kind::Rectangle;
            return {toWorld(u0, v0), toWorld(u1, v0), toWorld(u1, v1), toWorld(u0, v1), toWorld(u0, v0)};
        }

        // Parallelogram / rhombus check: opposite edges nearly parallel
        auto edgeAngleModPi = [](const Point& d) {
            double a = std::atan2(d.y, d.x);
            if (a < 0) a += kPi;
            return a;
        };
        auto angleDiffModPi = [&](const Point& a, const Point& b) {
            double d = std::abs(edgeAngleModPi(a) - edgeAngleModPi(b));
            if (d > kPi * 0.5) d = kPi - d;
            return radToDeg(d);
        };
        if (angleDiffModPi(dirs[0], dirs[2]) <= 14.0 && angleDiffModPi(dirs[1], dirs[3]) <= 14.0) {
            Point d0(dirs[0].x, dirs[0].y);
            if (d0.x * dirs[2].x + d0.y * dirs[2].y > 0) {
                d0.x += dirs[2].x;
                d0.y += dirs[2].y;
            } else {
                d0.x -= dirs[2].x;
                d0.y -= dirs[2].y;
            }
            Point d1(dirs[1].x, dirs[1].y);
            if (d1.x * dirs[3].x + d1.y * dirs[3].y > 0) {
                d1.x += dirs[3].x;
                d1.y += dirs[3].y;
            } else {
                d1.x -= dirs[3].x;
                d1.y -= dirs[3].y;
            }
            // Snap nearly horizontal/vertical parallelogram sides
            auto snapDir = [](Point& d) {
                const double a = std::abs(radToDeg(std::atan2(d.y, d.x)));
                if (a <= 6.0 || a >= 174.0) d = Point(1, 0);
                else if (std::abs(a - 90.0) <= 6.0) d = Point(0, 1);
            };
            snapDir(d0);
            snapDir(d1);
            const Point m0((rawVerts[0].x + rawVerts[1].x) * 0.5, (rawVerts[0].y + rawVerts[1].y) * 0.5);
            const Point m1((rawVerts[1].x + rawVerts[2].x) * 0.5, (rawVerts[1].y + rawVerts[2].y) * 0.5);
            const Point m2((rawVerts[2].x + rawVerts[3].x) * 0.5, (rawVerts[2].y + rawVerts[3].y) * 0.5);
            const Point m3((rawVerts[3].x + rawVerts[0].x) * 0.5, (rawVerts[3].y + rawVerts[0].y) * 0.5);
            Point c0{}, c1{}, c2{}, c3{};
            if (intersectInfiniteLines(m3, d1.x, d1.y, m0, d0.x, d0.y, c0) &&
                intersectInfiniteLines(m0, d0.x, d0.y, m1, d1.x, d1.y, c1) &&
                intersectInfiniteLines(m1, d1.x, d1.y, m2, d0.x, d0.y, c2) &&
                intersectInfiniteLines(m2, d0.x, d0.y, m3, d1.x, d1.y, c3)) {
                outKind = ShapeRecognizer::Kind::Polygon;
                return {c0, c1, c2, c3, c0};
            }
        }
        outKind = ShapeRecognizer::Kind::Polygon;
        std::vector<Point> out = rawVerts;
        out.push_back(rawVerts.front());
        return out;
    }

    if (k == 3) {
        std::vector<Point> v = rawVerts;
        std::array<int, 3> axisSnap{0, 0, 0};  // 0=free, 1=horizontal, 2=vertical
        // Snap near-horizontal or near-vertical edges cleanly
        for (size_t i = 0; i < 3; ++i) {
            Point& a = v[i];
            Point& b = v[(i + 1) % 3];
            const double ang = std::abs(radToDeg(std::atan2(b.y - a.y, b.x - a.x)));
            if (ang <= 7.0 || ang >= 173.0) {
                const double my = (a.y + b.y) * 0.5;
                a.y = b.y = my;
                axisSnap[i] = 1;
            } else if (std::abs(ang - 90.0) <= 7.0) {
                const double mx = (a.x + b.x) * 0.5;
                a.x = b.x = mx;
                axisSnap[i] = 2;
            }
        }
        // Preserve exact orthogonality when two adjacent edges are snapped to H and V axes
        bool isAxisRightTriangle = false;
        for (int i = 0; i < 3; ++i) {
            const int j = (i + 1) % 3;
            if (axisSnap[i] != 0 && axisSnap[j] != 0 && axisSnap[i] != axisSnap[j]) {
                isAxisRightTriangle = true;
                const int rightIdx = j;
                const int e1Idx = i;
                const int e2Idx = (j + 1) % 3;
                const double l1 = pointDist(v[rightIdx], v[e1Idx]);
                const double l2 = pointDist(v[rightIdx], v[e2Idx]);
                const double mn = std::min(l1, l2);
                const double mx = std::max(l1, l2);
                if (mn > 8.0 && (mx - mn) / mx < 0.09) {
                    const double avg = (l1 + l2) * 0.5;
                    const double d1x = (v[e1Idx].x - v[rightIdx].x) / l1;
                    const double d1y = (v[e1Idx].y - v[rightIdx].y) / l1;
                    const double d2x = (v[e2Idx].x - v[rightIdx].x) / l2;
                    const double d2y = (v[e2Idx].y - v[rightIdx].y) / l2;
                    v[e1Idx] = Point(v[rightIdx].x + d1x * avg, v[rightIdx].y + d1y * avg, Point::NO_PRESSURE);
                    v[e2Idx] = Point(v[rightIdx].x + d2x * avg, v[rightIdx].y + d2y * avg, Point::NO_PRESSURE);
                }
                break;
            }
        }
        // Symmetrize near-isosceles triangles only when neither incident leg is axis-locked
        if (!isAxisRightTriangle) {
            double l[3] = {pointDist(v[0], v[1]), pointDist(v[1], v[2]), pointDist(v[2], v[0])};
            for (int i = 0; i < 3; ++i) {
                const int j = (i + 1) % 3;
                const int opp = (i + 2) % 3;
                if (axisSnap[i] != 0 || axisSnap[j] != 0) {
                    continue;
                }
                const double mn = std::min(l[i], l[j]);
                const double mx = std::max(l[i], l[j]);
                if (mn > 8.0 && (mx - mn) / mx < 0.09) {
                    // Mirror apex onto perpendicular bisector of opposite edge
                    const Point& A = v[opp];
                    const Point& B = v[(opp + 1) % 3];
                    const Point& P = v[(opp + 2) % 3];
                    const double bx = B.x - A.x;
                    const double by = B.y - A.y;
                    const double blen = std::hypot(bx, by);
                    if (blen > 8.0) {
                        const double ux = bx / blen, uy = by / blen;
                        const double nx = -uy, ny = ux;
                        const Point mid((A.x + B.x) * 0.5, (A.y + B.y) * 0.5);
                        const double h = (P.x - mid.x) * nx + (P.y - mid.y) * ny;
                        v[(opp + 2) % 3] = Point(mid.x + h * nx, mid.y + h * ny, Point::NO_PRESSURE);
                        break;
                    }
                }
            }
        }
        outKind = ShapeRecognizer::Kind::Triangle;
        return {v[0], v[1], v[2], v[0]};
    }

    outKind = ShapeRecognizer::Kind::Polygon;
    std::vector<Point> out = rawVerts;
    out.push_back(rawVerts.front());
    return out;
}

bool tryFitEllipseOrCircle(const std::vector<Point>& closedPts, double& outRmsNorm, ShapeRecognizer::Kind& outKind,
                           std::vector<Point>& outPts) {
    if (closedPts.size() < 8) return false;
    // Arc-length weighted centroid & covariance matrix
    double totalW = 0.0, cx = 0.0, cy = 0.0;
    const size_t n = closedPts.size();
    for (size_t i = 0; i < n; ++i) {
        const Point& p = closedPts[i];
        const Point& q = closedPts[(i + 1) % n];
        const double w = pointDist(p, q);
        totalW += w;
        cx += w * (p.x + q.x) * 0.5;
        cy += w * (p.y + q.y) * 0.5;
    }
    if (totalW < 20.0) return false;
    cx /= totalW;
    cy /= totalW;

    double xx = 0.0, yy = 0.0, xy = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const Point& p = closedPts[i];
        const Point& q = closedPts[(i + 1) % n];
        const double w = pointDist(p, q);
        const double dx = (p.x + q.x) * 0.5 - cx;
        const double dy = (p.y + q.y) * 0.5 - cy;
        xx += w * dx * dx;
        yy += w * dy * dy;
        xy += w * dx * dy;
    }
    xx /= totalW;
    yy /= totalW;
    xy /= totalW;

    const double trace = xx + yy;
    const double diff = xx - yy;
    const double root = std::sqrt(std::max(0.0, diff * diff + 4.0 * xy * xy));
    const double l1 = (trace + root) * 0.5;
    const double l2 = (trace - root) * 0.5;
    if (l1 < 16.0 || l2 < 4.0) return false;

    double a = std::sqrt(2.0 * l1);
    double b = std::sqrt(2.0 * l2);
    if (b / a < 0.18) return false;

    double theta = 0.5 * std::atan2(2.0 * xy, diff);
    double ux = std::cos(theta), uy = std::sin(theta);
    double vx = -uy, vy = ux;

    // Median radial scale calibration removes slight hand-drawn density bias
    std::vector<double> rNorms;
    rNorms.reserve(n);
    for (const auto& p: closedPts) {
        const double dx = p.x - cx;
        const double dy = p.y - cy;
        const double px = (dx * ux + dy * uy) / a;
        const double py = (dx * vx + dy * vy) / b;
        rNorms.push_back(std::hypot(px, py));
    }
    std::vector<double> sortedR = rNorms;
    std::nth_element(sortedR.begin(), sortedR.begin() + sortedR.size() / 2, sortedR.end());
    const double medScale = sortedR[sortedR.size() / 2];
    if (medScale > 0.5 && medScale < 1.6) {
        a *= medScale;
        b *= medScale;
    }

    // Evaluate normalized radial residuals
    double sqSum = 0.0;
    std::vector<double> errs;
    errs.reserve(n);
    for (const auto& p: closedPts) {
        const double dx = p.x - cx;
        const double dy = p.y - cy;
        const double px = (dx * ux + dy * uy) / a;
        const double py = (dx * vx + dy * vy) / b;
        const double e = std::abs(std::hypot(px, py) - 1.0);
        sqSum += e * e;
        errs.push_back(e);
    }
    const double rms = std::sqrt(sqSum / static_cast<double>(n));
    std::sort(errs.begin(), errs.end());
    const double p95 = errs[std::min(errs.size() - 1, (errs.size() * 95) / 100)];
    if (rms > 0.135 || p95 > 0.24) {
        return false;
    }

    outRmsNorm = rms;
    const bool isCircle = (a / b) <= 1.06;
    if (isCircle) {
        const double r = (a + b) * 0.5;
        a = b = r;
        theta = 0.0;
        outKind = ShapeRecognizer::Kind::Circle;
    } else {
        const double deg = std::abs(radToDeg(normalizeAngleHalfPi(theta)));
        if (deg <= 3.5) {
            theta = 0.0;
        } else if (std::abs(deg - 90.0) <= 3.5) {
            theta = kPi * 0.5;
        }
        outKind = ShapeRecognizer::Kind::Ellipse;
    }
    ux = std::cos(theta);
    uy = std::sin(theta);
    vx = -uy;
    vy = ux;

    constexpr int kSegs = 72;
    outPts.clear();
    outPts.reserve(kSegs + 1);
    for (int i = 0; i <= kSegs; ++i) {
        const double t = (2.0 * kPi * static_cast<double>(i)) / static_cast<double>(kSegs);
        const double lx = a * std::cos(t);
        const double ly = b * std::sin(t);
        outPts.emplace_back(cx + lx * ux + ly * vx, cy + lx * uy + ly * vy, Point::NO_PRESSURE);
    }
    return true;
}

std::vector<Point> regularizeOpenPolyline(const std::vector<Point>& rawVerts) {
    if (rawVerts.size() < 2) return rawVerts;
    std::vector<Point> dirs;
    std::vector<Point> mids;
    for (size_t i = 0; i + 1 < rawVerts.size(); ++i) {
        const Point& a = rawVerts[i];
        const Point& b = rawVerts[i + 1];
        double dx = b.x - a.x;
        double dy = b.y - a.y;
        const double len = std::hypot(dx, dy);
        if (len < 1e-4) continue;
        dx /= len;
        dy /= len;
        const double ang = std::abs(radToDeg(std::atan2(dy, dx)));
        if (ang <= 4.5 || ang >= 175.5) {
            dy = 0.0;
            dx = dx >= 0 ? 1.0 : -1.0;
        } else if (std::abs(ang - 90.0) <= 4.5) {
            dx = 0.0;
            dy = dy >= 0 ? 1.0 : -1.0;
        }
        dirs.emplace_back(dx, dy);
        mids.emplace_back((a.x + b.x) * 0.5, (a.y + b.y) * 0.5);
    }
    if (dirs.size() < 2) return rawVerts;
    std::vector<Point> out;
    out.push_back(Point(rawVerts.front().x, rawVerts.front().y, Point::NO_PRESSURE));
    for (size_t i = 0; i + 1 < dirs.size(); ++i) {
        Point ip{};
        if (intersectInfiniteLines(mids[i], dirs[i].x, dirs[i].y, mids[i + 1], dirs[i + 1].x, dirs[i + 1].y, ip)) {
            out.push_back(ip);
        } else {
            out.push_back(Point(rawVerts[i + 1].x, rawVerts[i + 1].y, Point::NO_PRESSURE));
        }
    }
    out.push_back(Point(rawVerts.back().x, rawVerts.back().y, Point::NO_PRESSURE));
    return out;
}
}  // namespace

auto ShapeRecognizer::buildArrowPoints(const Point& start, const Point& tip, double wingLenOverride)
        -> std::vector<Point> {
    const double dx = tip.x - start.x;
    const double dy = tip.y - start.y;
    const double len = std::hypot(dx, dy);
    if (len < 1e-4) {
        return {start, tip};
    }
    const double wingLen = wingLenOverride > 0.0 ? wingLenOverride : std::clamp(len * 0.18, 9.0, 24.0);
    const double baseAng = std::atan2(dy, dx);
    constexpr double kHalfSpread = 27.0 * (kPi / 180.0);
    const Point w1(tip.x - wingLen * std::cos(baseAng - kHalfSpread),
                   tip.y - wingLen * std::sin(baseAng - kHalfSpread), Point::NO_PRESSURE);
    const Point w2(tip.x - wingLen * std::cos(baseAng + kHalfSpread),
                   tip.y - wingLen * std::sin(baseAng + kHalfSpread), Point::NO_PRESSURE);
    // Single continuous polyline: start -> tip -> wing1 -> tip -> wing2
    return {Point(start.x, start.y, Point::NO_PRESSURE), Point(tip.x, tip.y, Point::NO_PRESSURE), w1,
            Point(tip.x, tip.y, Point::NO_PRESSURE), w2};
}

auto ShapeRecognizer::recognizeFull(const Stroke* raw, double strokeMinSize) const -> Result {
    Result res;
    if (!raw || raw->getPointCount() < 3) {
        return res;
    }

    const auto& orig = raw->getPointVector();
    double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
    computeBounds(orig, minX, minY, maxX, maxY);
    const double diag = std::hypot(maxX - minX, maxY - minY);
    const double minReq = std::max(18.0, strokeMinSize);
    if (diag < minReq) {
        return res;
    }

    const std::vector<Point> pts = resampleByArcLength(orig, 2.0);
    if (pts.size() < 4) {
        return res;
    }
    const double totalLen = polylineLength(pts);
    if (totalLen < minReq) {
        return res;
    }

    const std::vector<Point> smoothPts = denoiseOpenStrokePreservingCusps(pts);

    // 1. Single-stroke directional arrow on cusp-preserved denoised stroke
    {
        Point s{}, tip{};
        double wingLen = 0.0;
        if (tryFitSingleStrokeArrow(smoothPts, s, tip, wingLen)) {
            res.kind = Kind::Arrow;
            res.anchorStart = s;
            res.anchorEnd = tip;
            res.canonicalPoints = buildArrowPoints(s, tip, wingLen);
            res.stroke = makeUniformStroke(raw, res.canonicalPoints);
            return res;
        }
    }

    // 2. Reject complex handwriting / scribbles using denoised points so micro-jitter loops never trigger false rejects
    if (countInteriorSelfIntersections(smoothPts) >= 2) {
        return res;
    }

    // 3. Straight line (PCA-fitted with curve/wave/hook protection)
    {
        Point s{}, e{};
        double maxPerp = 0.0;
        if (tryFitStraightLine(pts, smoothPts, s, e, maxPerp)) {
            res.kind = Kind::Line;
            res.anchorStart = s;
            res.anchorEnd = e;
            res.canonicalPoints = {s, e};
            res.stroke = makeUniformStroke(raw, res.canonicalPoints);
            return res;
        }
    }

    // 4. Tail trimming & closed-loop detection
    std::vector<Point> closedPts;
    const bool isClosed = trimClosedLoop(pts, totalLen, closedPts);

    if (isClosed) {
        double cMinX = 0.0, cMinY = 0.0, cMaxX = 0.0, cMaxY = 0.0;
        computeBounds(closedPts, cMinX, cMinY, cMaxX, cMaxY);
        const double cDiag = std::hypot(cMaxX - cMinX, cMaxY - cMinY);
        const double cLen = polylineLength(closedPts);

        // Candidate A: Polygon (3..6 sides)
        const std::vector<size_t> corners = extractCorners(closedPts, true, cDiag, cLen);
        bool polyValid = false;
        double polyRmsNorm = 999.0;
        Kind polyKind = Kind::None;
        std::vector<Point> polyPts;

        if (corners.size() >= 3 && corners.size() <= 6) {
            double maxEdgeDev = 0.0;
            double polyRms = 0.0;
            bool edgesStraight = false;
            measurePolyErrors(closedPts, corners, true, maxEdgeDev, polyRms, edgesStraight);
            if (edgesStraight && polyRms / std::max(1.0, cDiag) <= 0.055) {
                std::vector<Point> verts;
                verts.reserve(corners.size());
                for (size_t idx: corners) {
                    verts.push_back(closedPts[idx]);
                }
                polyPts = regularizeClosedPolygon(verts, polyKind);
                polyRmsNorm = polyRms / std::max(1.0, cDiag * 0.5);
                polyValid = (polyPts.size() >= 4);
            }
        }

        // Candidate B: Circle / Ellipse
        double ellRmsNorm = 999.0;
        Kind ellKind = Kind::None;
        std::vector<Point> ellPts;
        const bool ellValid = tryFitEllipseOrCircle(closedPts, ellRmsNorm, ellKind, ellPts);

        // Prefer crisp straight-edge polygons (especially 3/4 corners) unless ellipse fits markedly cleaner
        const bool preferEllipse = ellValid && (!polyValid || (ellRmsNorm < polyRmsNorm * 0.72 && corners.size() >= 4) ||
                                                (corners.size() >= 5 && ellRmsNorm <= 0.105));
        if (preferEllipse) {
            res.kind = ellKind;
            res.canonicalPoints = std::move(ellPts);
            res.anchorStart = closedPts.front();
            res.anchorEnd = orig.back();
            res.stroke = makeUniformStroke(raw, res.canonicalPoints);
            return res;
        }
        if (polyValid) {
            res.kind = polyKind;
            res.canonicalPoints = std::move(polyPts);
            res.anchorStart = closedPts.front();
            res.anchorEnd = orig.back();
            res.stroke = makeUniformStroke(raw, res.canonicalPoints);
            return res;
        }
        return res;
    }

    // 5. Open Polyline (2..5 crisp straight segments)
    {
        const std::vector<size_t> corners = extractCorners(pts, false, diag, totalLen);
        if (corners.size() >= 3 && corners.size() <= 6) {
            double maxEdgeDev = 0.0;
            double polyRms = 0.0;
            bool edgesStraight = true;
            measurePolyErrors(pts, corners, false, maxEdgeDev, polyRms, edgesStraight);

            bool segsOk = true;
            for (size_t i = 0; i + 1 < corners.size(); ++i) {
                const double slen = pointDist(pts[corners[i]], pts[corners[i + 1]]);
                if (slen < 14.0) {
                    segsOk = false;
                    break;
                }
            }
            bool turnsOk = true;
            for (size_t i = 1; i + 1 < corners.size(); ++i) {
                const double deg = radToDeg(angleBetweenVecs(pts[corners[i]].x - pts[corners[i - 1]].x,
                                                             pts[corners[i]].y - pts[corners[i - 1]].y,
                                                             pts[corners[i + 1]].x - pts[corners[i]].x,
                                                             pts[corners[i + 1]].y - pts[corners[i]].y));
                if (deg < 26.0) {
                    turnsOk = false;
                    break;
                }
            }
            if (edgesStraight && segsOk && turnsOk && maxEdgeDev <= std::max(5.5, diag * 0.09)) {
                std::vector<Point> rawVerts;
                rawVerts.reserve(corners.size());
                for (size_t idx: corners) rawVerts.push_back(pts[idx]);
                res.kind = Kind::Polyline;
                res.canonicalPoints = regularizeOpenPolyline(rawVerts);
                res.anchorStart = res.canonicalPoints.front();
                res.anchorEnd = res.canonicalPoints.back();
                res.stroke = makeUniformStroke(raw, res.canonicalPoints);
                return res;
            }
        }
    }

    return res;
}

auto ShapeRecognizer::recognizePatterns(Stroke* stroke, double strokeMinSize) -> std::unique_ptr<Stroke> {
    return recognizeFull(stroke, strokeMinSize).stroke;
}
