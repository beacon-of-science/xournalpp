#include "RulerHandler.h"

#include <cmath>

#include "control/tools/BaseShapeHandler.h"        // for BaseShapeHandler
#include "control/tools/SnapToGridInputHandler.h"  // for SnapToGridInputHan...
#include "model/Point.h"                           // for Point

class XournalView;

RulerHandler::RulerHandler(Control* control, const PageRef& page): BaseShapeHandler(control, page) {}

RulerHandler::~RulerHandler() = default;

auto RulerHandler::createShape(bool isAltDown, bool isShiftDown, bool isControlDown)
        -> std::pair<std::vector<Point>, Range> {
    Point secondPoint = snappingHandler.snap(this->currPoint, this->startPoint, isAltDown);
    if (isShiftDown) {
        // Explicit 15-degree angle lock (covers 0/15/30/45/60/75/90 deg)
        const double dx = secondPoint.x - this->startPoint.x;
        const double dy = secondPoint.y - this->startPoint.y;
        const double len = std::hypot(dx, dy);
        if (len > 1e-4) {
            constexpr double kStep = M_PI / 12.0;
            const double ang = std::round(std::atan2(dy, dx) / kStep) * kStep;
            secondPoint = Point(this->startPoint.x + len * std::cos(ang),
                                this->startPoint.y + len * std::sin(ang));
        }
    }
    Point firstPoint = this->startPoint;
    if (isControlDown) {
        firstPoint = Point(2.0 * this->startPoint.x - secondPoint.x,
                           2.0 * this->startPoint.y - secondPoint.y);
    }
    Range rg(firstPoint.x, firstPoint.y);
    rg.addPoint(secondPoint.x, secondPoint.y);
    return {{firstPoint, secondPoint}, rg};
}
