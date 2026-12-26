#include "CompassInputHandler.h"

#include <algorithm>
#include <cmath>
#include <memory>  // for __shared_ptr_access, shar...

#include <cairo.h>

#include "control/CompassController.h"  // for CompassController, HYPOTENUSE
#include "control/Control.h"
#include "control/ToolEnums.h"    // for TOOL_HAND, TOOL_HIGHLIGHTER
#include "control/ToolHandler.h"  // for ToolHandler
#include "control/actions/ActionDatabase.h"
#include "gui/XournalView.h"      // for XournalView
#include "gui/inputdevices/InputEvents.h"
#include "model/Compass.h"
#include "model/GeometryTool.h"

constexpr double MIN_HEIGHT = 0.5;
constexpr double MAX_HEIGHT = 10.0;

namespace {
xoj::util::Point<double> toCompassLocal(GeometryTool* tool, double pageX, double pageY) {
    cairo_matrix_t m = tool->getMatrix();
    cairo_matrix_invert(&m);
    double lx = pageX;
    double ly = pageY;
    cairo_matrix_transform_point(&m, &lx, &ly);
    return {lx, ly};
}
}  // namespace

CompassInputHandler::CompassInputHandler(XournalView* xournal, GeometryToolController* controller):
        GeometryToolInputHandler(xournal, controller) {}

CompassInputHandler::~CompassInputHandler() noexcept = default;

auto CompassInputHandler::handlePointer(InputEvent const& event) -> bool {
    const auto coords = getCoords(event);
    CompassController* compassController = static_cast<CompassController*>(controller);
    GeometryTool* tool = controller->getGeometryTool();
    const auto local = toCompassLocal(tool, coords.x, coords.y);
    const double curL = tool->getHeight();
    const auto p = compassController->posRelToSide(coords.x, coords.y);

    // Shared canvas handles (cm in local compass coords, needle at (0, 0), lead at (L, 0)):
    // Close button at (-0.75, 0.0) r=0.42; Radius resize handle at (L * 0.55, 0.0) r=0.46.
    const bool hitClose = (std::hypot(local.x - (-0.75), local.y - 0.0) <= 0.42);
    const bool hitResize = (std::hypot(local.x - (curL * 0.55), local.y - 0.0) <= 0.46);

    if (event.type == BUTTON_PRESS_EVENT && event.button == 1) {
        if (hitClose) {
            xournal->getControl()->getActionDatabase()->fireChangeActionState(Action::COMPASS, false);
            return true;
        }
        if (hitResize) {
            this->resizingHandle = true;
            return true;
        }
    } else if (event.type == MOTION_EVENT && this->resizingHandle) {
        const double targetL = std::clamp(std::hypot(local.x, local.y) / 0.55, MIN_HEIGHT, MAX_HEIGHT);
        if (curL > 1e-4 && std::abs(targetL - curL) > 1e-4) {
            compassController->scale(targetL / curL);
        }
        return true;
    } else if (event.type == BUTTON_RELEASE_EVENT && this->resizingHandle) {
        this->resizingHandle = false;
        return true;
    }

    const auto toolHandler = xournal->getControl()->getToolHandler();
    switch (toolHandler->getToolType()) {
        case TOOL_HIGHLIGHTER:
        case TOOL_PEN:
            if (event.type == BUTTON_PRESS_EVENT) {
                if (event.button == 3 && controller->isInsideGeometryTool(coords.x, coords.y, 0)) {
                    xournal->getControl()->getActionDatabase()->fireChangeActionState(Action::COMPASS, false);
                    return true;
                }
                if (controller->isInsideGeometryTool(coords.x, coords.y, 0) &&
                    !controller->isInsideGeometryTool(coords.x, coords.y, -0.5)) {
                    // initialize range
                    lastProj = std::atan2(-p.y, p.x);
                    compassController->createOutlineStroke(lastProj);
                    return true;
                } else if (double h = controller->getGeometryTool()->getHeight();
                           controller->isInsideGeometryTool(coords.x, coords.y, 0.) &&
                           std::abs(compassController->posRelToSide(coords.x, coords.y).y) <= 0.5 &&
                           std::abs(compassController->posRelToSide(coords.x, coords.y).x - 0.5 * h) <= 0.5 * h) {
                    compassController->createRadialStroke(std::hypot(p.x, p.y));
                    return true;
                } else if (controller->isInsideGeometryTool(coords.x, coords.y, 0)) {
                    sequenceStart(event);
                    this->handScrolling = true;
                    return true;
                }
                return false;
            } else if (event.type == MOTION_EVENT) {
                if (this->handScrolling) {
                    scrollMotion(event);
                    return true;
                }
                // update range and paint
                if (compassController->existsOutlineStroke()) {
                    auto proj = std::atan2(-p.y, p.x);
                    proj = lastProj + std::remainder(proj - lastProj, 2 * M_PI);
                    compassController->updateOutlineStroke(proj);
                    lastProj = proj;
                    return true;
                } else if (compassController->existsRadialStroke()) {
                    compassController->updateRadialStroke(std::hypot(p.x, p.y));
                }
                return false;
            } else if (event.type == BUTTON_RELEASE_EVENT) {
                if (this->handScrolling) {
                    this->handScrolling = false;
                    return true;
                }
                // add stroke to layer and reset
                if (compassController->existsOutlineStroke()) {
                    compassController->finalizeOutlineStroke();
                    lastProj = NAN;
                    return true;
                } else if (compassController->existsRadialStroke()) {
                    compassController->finalizeRadialStroke();
                    return true;
                }
            }
            return false;
        case TOOL_HAND:
            if (event.type == BUTTON_PRESS_EVENT) {
                if (!controller->isInsideGeometryTool(coords.x, coords.y, 0)) {
                    return false;
                } else {
                    sequenceStart(event);
                    this->handScrolling = true;
                    return true;
                }
            } else if (event.type == MOTION_EVENT && this->handScrolling) {
                scrollMotion(event);
                return true;
            } else if (event.type == BUTTON_RELEASE_EVENT && this->handScrolling) {
                this->handScrolling = false;
            }
        default:
            return false;
    }
}

auto CompassInputHandler::handleScroll(InputEvent const& event, GdkEventScroll* scrollEvent) -> bool {
    if (!scrollEvent) {
        return false;
    }
    const auto coords = getCoords(event);
    if (!controller->isInsideGeometryTool(coords.x, coords.y, 0.30)) {
        return false;
    }
    double dy = 0.0;
    if (scrollEvent->direction == GDK_SCROLL_UP) {
        dy = -1.0;
    } else if (scrollEvent->direction == GDK_SCROLL_DOWN) {
        dy = 1.0;
    } else if (scrollEvent->direction == GDK_SCROLL_SMOOTH) {
        dy = scrollEvent->delta_y;
    }
    if (std::abs(dy) < 1e-4) {
        return false;
    }
    if ((scrollEvent->state & GDK_SHIFT_MASK) != 0) {
        const double curH = controller->getGeometryTool()->getHeight();
        const double factor = (dy < 0.0) ? 1.06 : (1.0 / 1.06);
        const double newH = std::clamp(curH * factor, MIN_HEIGHT, MAX_HEIGHT);
        if (std::abs(newH - curH) > 1e-4) {
            controller->scale(newH / curH);
        }
    } else {
        const double step = (M_PI / 36.0) * (dy > 0.0 ? 1.0 : -1.0);
        controller->rotate(step);
    }
    return true;
}

auto CompassInputHandler::getMinHeight() const -> double { return MIN_HEIGHT; }
auto CompassInputHandler::getMaxHeight() const -> double { return MAX_HEIGHT; }
