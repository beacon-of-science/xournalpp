#include "CoordinateSystemHandler.h"

#include <algorithm>  // for max
#include <cmath>

#include "control/Control.h"                       // for Control
#include "control/ToolHandler.h"
#include "control/settings/Settings.h"             // for Settings
#include "control/tools/BaseShapeHandler.h"        // for BaseShapeHandler
#include "control/tools/SnapToGridInputHandler.h"  // for SnapToGridInputHan...
#include "gui/XournalView.h"                       // for XournalView
#include "gui/inputdevices/PositionInputData.h"    // for PositionInputData
#include "model/Point.h"                           // for Point
#include "model/Stroke.h"

CoordinateSystemHandler::CoordinateSystemHandler(Control* control, const PageRef& page, bool flipShift,
                                                 bool flipControl):
        BaseShapeHandler(control, page, flipShift, flipControl) {}

CoordinateSystemHandler::~CoordinateSystemHandler() = default;

/**
 * Draw a real Cartesian coordinate system with X/Y positive arrowheads.
 * Default: first-quadrant axes from origin at lower-left; Ctrl/Alt: centered four-quadrant cross axes.
 */
auto CoordinateSystemHandler::createShape(bool isAltDown, bool isShiftDown, bool isControlDown)
        -> std::pair<std::vector<Point>, Range> {
    if (this->stroke) {
        // Coordinate axes must never render as a filled solid triangle even if global fill is toggled on
        this->stroke->setFill(-1);
    }

    Point c = snappingHandler.snapToGrid(this->currPoint, isAltDown);

    double width = c.x - this->startPoint.x;
    double height = c.y - this->startPoint.y;

    this->modShift = isShiftDown;
    this->modControl = isControlDown;

    Settings* settings = control->getSettings();
    if (settings->getDrawDirModsEnabled()) {
        this->modifyModifiersByDrawDir(width, height, this->lastZoom);
    }

    if (this->modShift) {
        int signW = width >= 0 ? 1 : -1;
        int signH = height >= 0 ? 1 : -1;
        width = std::max(std::abs(width), std::abs(height)) * signW;
        height = std::abs(width) * signH;
    }

    const double thickness = control->getToolHandler()->getThickness();
    const double headLen = std::clamp(std::min(std::abs(width), std::abs(height)) * 0.16,
                                      std::max(5.0, thickness * 3.0), 14.0);
    const double headW = headLen * 0.58;

    std::vector<Point> pts;
    if (!this->modControl) {
        const double ox = this->startPoint.x;
        const double oy = this->startPoint.y + height;
        const double xEnd = this->startPoint.x + width;
        const double yTop = this->startPoint.y;
        const double sx = (width >= 0) ? 1.0 : -1.0;
        const double sy = (yTop <= oy) ? -1.0 : 1.0;

        // Y-axis + arrowhead -> back to origin -> X-axis + arrowhead
        pts = {
                Point(ox, oy),
                Point(ox, yTop),
                Point(ox - headW, yTop - sy * headLen),
                Point(ox, yTop),
                Point(ox + headW, yTop - sy * headLen),
                Point(ox, yTop),
                Point(ox, oy),
                Point(xEnd, oy),
                Point(xEnd - sx * headLen, oy - headW),
                Point(xEnd, oy),
                Point(xEnd - sx * headLen, oy + headW),
                Point(xEnd, oy),
        };
    } else {
        // Four-quadrant cross axes centered at startPoint with arrowheads on +X and +Y
        const double ox = this->startPoint.x;
        const double oy = this->startPoint.y;
        const double hw = std::abs(width);
        const double hh = std::abs(height);
        const double yTop = oy - hh;
        const double yBot = oy + hh;
        const double xLeft = ox - hw;
        const double xRight = ox + hw;

        pts = {
                Point(ox, yBot),
                Point(ox, yTop),
                Point(ox - headW, yTop + headLen),
                Point(ox, yTop),
                Point(ox + headW, yTop + headLen),
                Point(ox, yTop),
                Point(ox, oy),
                Point(xLeft, oy),
                Point(xRight, oy),
                Point(xRight - headLen, oy - headW),
                Point(xRight, oy),
                Point(xRight - headLen, oy + headW),
                Point(xRight, oy),
        };
    }

    auto [minX, maxX] = std::minmax_element(pts.begin(), pts.end(), [](const Point& a, const Point& b) { return a.x < b.x; });
    auto [minY, maxY] = std::minmax_element(pts.begin(), pts.end(), [](const Point& a, const Point& b) { return a.y < b.y; });
    return {pts, Range(minX->x, minY->y, maxX->x, maxY->y)};
}
