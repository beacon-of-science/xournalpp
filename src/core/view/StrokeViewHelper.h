/*
 * Xournal++
 *
 * Draw stroke
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <vector>

#include <cairo.h>

class LineStyle;
class Point;

namespace xoj::view::StrokeViewHelper {

/**
 * @brief Simply adds the points to a cairo context, as a single path
 */
void pathToCairo(cairo_t* cr, const std::vector<Point>& pts);

/**
 * @brief Regularizes flat-capped (BUTT) highlighter points so single-line highlights
 * stay crisp axis-aligned rectangles and curved strokes have stabilized end leads
 * (>= 0.65 * width) free of wrist-jitter diagonal cuts or round-join bulges.
 */
std::vector<Point> regularizeFlatHighlighterPoints(const std::vector<Point>& raw, double strokeWidth, bool isFinal);

/**
 * @brief Adds an upright fixed-angle chisel-nib Minkowski ribbon (convex hexagon per segment)
 * so flat-tip highlighters produce wide horizontal bands and thin vertical strokes without spinning.
 */
void addFlatNibRibbonToCairo(cairo_t* cr, const std::vector<Point>& pts, double strokeWidth);

/**
 * @brief No pressure sensitivity, one line is drawn, with given width and line style (dashes)
 */
void drawNoPressure(cairo_t* cr, const std::vector<Point>& pts, const double strokeWidth, const LineStyle& lineStyle,
                    double dashOffset = 0);

/**
 * @brief Draw a stroke with pressure, for this multiple lines with different widths needs to be drawn.
 * @return New dash offset, if one wants to keep on drawing the same stroke.
 *      Effectively, the return value equals dashOffset + length of the path.
 */
double drawWithPressure(cairo_t* cr, const std::vector<Point>& pts, const LineStyle& lineStyle, double dashOffset = 0);
};  // namespace xoj::view::StrokeViewHelper
