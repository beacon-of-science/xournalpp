/*
 * Xournal++
 *
 * Modern single-stroke geometric shape recognizer
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <memory>
#include <vector>

#include "model/Point.h"

class Stroke;

class ShapeRecognizer {
public:
    enum class Kind { None, Line, Arrow, Circle, Ellipse, Rectangle, Triangle, Polygon, Polyline };

    struct Result {
        Kind kind = Kind::None;
        std::unique_ptr<Stroke> stroke;
        Point anchorStart{};
        Point anchorEnd{};
        std::vector<Point> canonicalPoints;
    };

    ShapeRecognizer() = default;
    ~ShapeRecognizer() = default;

    auto recognizeFull(const Stroke* raw, double strokeMinSize) const -> Result;
    auto recognizePatterns(Stroke* stroke, double strokeMinSize) -> std::unique_ptr<Stroke>;
    void resetRecognizer() {}

    static auto buildArrowPoints(const Point& start, const Point& tip, double wingLenOverride = -1.0)
            -> std::vector<Point>;
};
