#include "SetsquareInputHandler.h"

#include <memory>  // for __shared_ptr_access, shar...

#include "control/Control.h"               // for Control
#include "control/SetsquareController.h"   // for SetsquareController, HYPOTENUSE
#include "control/ToolEnums.h"             // for TOOL_HAND, TOOL_HIGHLIGHTER
#include "control/ToolHandler.h"           // for ToolHandler
#include "control/actions/ActionDatabase.h"
#include "gui/XournalView.h"               // for XournalView
#include "gui/inputdevices/InputEvents.h"  // for InputEvent
#include "model/Setsquare.h"               // for Setsquare::INITIAL_HEIGHT,...

constexpr double MIN_HEIGHT = 4.5;
constexpr double MAX_HEIGHT = 15.0;

SetsquareInputHandler::SetsquareInputHandler(XournalView* xournal, GeometryToolController* controller):
        GeometryToolInputHandler(xournal, controller) {}

SetsquareInputHandler::~SetsquareInputHandler() noexcept = default;

auto SetsquareInputHandler::handlePointer(InputEvent const& event) -> bool {
    const auto coords = getCoords(event);
    SetsquareController* setsquareController = static_cast<SetsquareController*>(controller);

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
                    if (relHyp.y >= -0.5) {
                        setsquareController->createEdgeStroke(relHyp.x, HYPOTENUSE);
                        return true;
                    } else if (relL.y >= -0.5) {
                        if (ctrlDown) {
                            setsquareController->createRadialStroke(coords.x, coords.y);
                        } else {
                            setsquareController->createEdgeStroke(relL.x, LEFT_LEG);
                        }
                        return true;
                    } else if (relR.y >= -0.5) {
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

auto SetsquareInputHandler::getMinHeight() const -> double { return MIN_HEIGHT; }
auto SetsquareInputHandler::getMaxHeight() const -> double { return MAX_HEIGHT; }
