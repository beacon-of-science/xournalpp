#include "SetsquareInputHandler.h"

#include <algorithm>
#include <cmath>
#include <memory>  // for __shared_ptr_access, shar...

#include <cairo.h>

#include "control/Control.h"               // for Control
#include "control/SetsquareController.h"   // for SetsquareController, HYPOTENUSE
#include "control/ToolEnums.h"             // for TOOL_HAND, TOOL_HIGHLIGHTER
#include "control/ToolHandler.h"           // for ToolHandler
#include "control/actions/ActionDatabase.h"
#include "gui/XournalView.h"               // for XournalView
#include "gui/inputdevices/InputEvents.h"  // for InputEvent
#include "model/GeometryTool.h"
#include "model/Setsquare.h"               // for Setsquare::INITIAL_HEIGHT,...

constexpr double MIN_HEIGHT = 4.5;
constexpr double MAX_HEIGHT = 15.0;

namespace {
xoj::util::Point<double> toSetsquareLocal(GeometryTool* tool, double pageX, double pageY) {
    cairo_matrix_t m = tool->getMatrix();
    cairo_matrix_invert(&m);
    double lx = pageX;
    double ly = pageY;
    cairo_matrix_transform_point(&m, &lx, &ly);
    return {lx, ly};
}
}  // namespace

SetsquareInputHandler::SetsquareInputHandler(XournalView* xournal, GeometryToolController* controller):
        GeometryToolInputHandler(xournal, controller) {}

SetsquareInputHandler::~SetsquareInputHandler() noexcept = default;

auto SetsquareInputHandler::handlePointer(InputEvent const& event) -> bool {
    const auto coords = getCoords(event);
    SetsquareController* setsquareController = static_cast<SetsquareController*>(controller);
    GeometryTool* tool = controller->getGeometryTool();
    const auto local = toSetsquareLocal(tool, coords.x, coords.y);
    const double h = tool->getHeight();

    // Shared canvas handles (cm in local setsquare coords, origin at hypotenuse midpoint, right-angle vertex at (0, h)):
    // Close button at (0.0, 1.35) r=0.42; Rotate handle at (0.0, h - 0.85) r=0.48.
    const bool hitClose = (std::hypot(local.x - 0.0, local.y - 1.35) <= 0.42);
    const bool hitRotate = (std::hypot(local.x - 0.0, local.y - (h - 0.85)) <= 0.48);

    if (event.type == BUTTON_PRESS_EVENT && event.button == 1) {
        if (hitClose) {
            xournal->getControl()->getActionDatabase()->fireChangeActionState(Action::SETSQUARE, false);
            return true;
        }
        if (hitRotate) {
            const auto origin = tool->getOrigin();
            this->rotatingHandle = true;
            this->rotateLastAngle = std::atan2(coords.y - origin.y, coords.x - origin.x);
            return true;
        }
    } else if (event.type == MOTION_EVENT && this->rotatingHandle) {
        const auto origin = tool->getOrigin();
        const double ang = std::atan2(coords.y - origin.y, coords.x - origin.x);
        const double da = std::remainder(ang - this->rotateLastAngle, 2.0 * M_PI);
        this->rotateLastAngle = ang;
        setsquareController->rotate(da);
        return true;
    } else if (event.type == BUTTON_RELEASE_EVENT && this->rotatingHandle) {
        this->rotatingHandle = false;
        return true;
    }

    const auto toolHandler = xournal->getControl()->getToolHandler();
    switch (toolHandler->getToolType()) {
        case TOOL_HIGHLIGHTER:
        case TOOL_PEN:
            if (event.type == BUTTON_PRESS_EVENT) {
                if (event.button == 3 && controller->isInsideGeometryTool(coords.x, coords.y, 0)) {
                    xournal->getControl()->getActionDatabase()->fireChangeActionState(Action::SETSQUARE, false);
                    return true;
                }
                if (controller->isInsideGeometryTool(coords.x, coords.y, 0)) {
                    const auto relHyp = setsquareController->posRelToSide(HYPOTENUSE, coords.x, coords.y);
                    const auto relL = setsquareController->posRelToSide(LEFT_LEG, coords.x, coords.y);
                    const auto relR = setsquareController->posRelToSide(RIGHT_LEG, coords.x, coords.y);
                    const bool ctrlDown = (event.state & GDK_CONTROL_MASK) != 0;

                    // Pick the closest edge by perpendicular distance inside the 0.5 cm band to fix corner overlap.
                    constexpr double EDGE_BAND = 0.5;
                    int bestEdge = -1;
                    double bestDist = EDGE_BAND + 1.0;
                    auto tryEdge = [&](int edge, double relY) {
                        if (relY >= -EDGE_BAND) {
                            const double dist = std::abs(relY);
                            if (dist < bestDist) {
                                bestDist = dist;
                                bestEdge = edge;
                            }
                        }
                    };
                    tryEdge(HYPOTENUSE, relHyp.y);
                    tryEdge(LEFT_LEG, relL.y);
                    tryEdge(RIGHT_LEG, relR.y);

                    if (bestEdge == HYPOTENUSE) {
                        setsquareController->createEdgeStroke(relHyp.x, HYPOTENUSE);
                        return true;
                    } else if (bestEdge == LEFT_LEG) {
                        if (ctrlDown) {
                            setsquareController->createRadialStroke(coords.x, coords.y);
                        } else {
                            setsquareController->createEdgeStroke(relL.x, LEFT_LEG);
                        }
                        return true;
                    } else if (bestEdge == RIGHT_LEG) {
                        if (ctrlDown) {
                            setsquareController->createRadialStroke(coords.x, coords.y);
                        } else {
                            setsquareController->createEdgeStroke(relR.x, RIGHT_LEG);
                        }
                        return true;
                    } else {
                        // Direct drag-to-move from interior without switching to Hand tool
                        sequenceStart(event);
                        this->handScrolling = true;
                        return true;
                    }
                }
                return false;

            } else if (event.type == MOTION_EVENT) {
                if (this->handScrolling) {
                    scrollMotion(event);
                    return true;
                }
                // update range and paint
                if (setsquareController->existsEdgeStroke()) {
                    const auto proj = setsquareController->posRelToSide(setsquareController->getActiveEdgeLeg(),
                                                                        coords.x, coords.y)
                                              .x;
                    setsquareController->updateEdgeStroke(proj);
                    return true;
                } else if (setsquareController->existsRadialStroke()) {
                    setsquareController->updateRadialStroke(coords.x, coords.y);
                    return true;
                }
                return false;
            } else if (event.type == BUTTON_RELEASE_EVENT) {
                if (this->handScrolling) {
                    this->handScrolling = false;
                    return true;
                }
                // add stroke to layer and reset
                if (setsquareController->existsEdgeStroke()) {
                    setsquareController->finalizeEdgeStroke();
                    return true;
                } else if (setsquareController->existsRadialStroke()) {
                    setsquareController->finalizeRadialStroke();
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

auto SetsquareInputHandler::handleScroll(InputEvent const& event, GdkEventScroll* scrollEvent) -> bool {
    if (!scrollEvent) {
        return false;
    }
    const auto coords = getCoords(event);
    if (!controller->isInsideGeometryTool(coords.x, coords.y, 0.25)) {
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

auto SetsquareInputHandler::getMinHeight() const -> double { return MIN_HEIGHT; }
auto SetsquareInputHandler::getMaxHeight() const -> double { return MAX_HEIGHT; }
