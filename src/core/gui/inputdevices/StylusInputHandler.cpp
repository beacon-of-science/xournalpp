//
// Created by ulrich on 08.04.19.
//

#include "StylusInputHandler.h"

#include <cmath>  // for abs

#include <glib.h>  // for g_message

#include "control/Control.h"
#include "control/ToolHandler.h"                 // for ToolHandler
#include "control/settings/ButtonConfig.h"
#include "control/settings/Settings.h"           // for Settings
#include "control/settings/SettingsEnums.h"      // for Button, BUTTON_ERASER
#include "control/WorkspaceModeTypes.h"
#include "model/Point.h"                         // for Point::NO_PRESSURE
#include "gui/MainWindow.h"
#include "gui/PageView.h"                        // for XojPageView
#include "gui/PdfFloatingToolbox.h"
#include "gui/XournalView.h"                     // for XournalView
#include "gui/XournalppCursor.h"                 // for XournalppCursor
#include "gui/inputdevices/HandRecognition.h"    // for HandRecognition
#include "gui/inputdevices/InputEvents.h"        // for InputEvent, BUTTON_P...
#include "gui/inputdevices/PenInputHandler.h"    // for PenInputHandler
#include "gui/inputdevices/PositionInputData.h"  // for PositionInputData
#include "model/Document.h"
#include "model/XojPage.h"
#include "pdf/base/XojPdfPage.h"
#include "gui/widgets/XournalWidget.h"           // for GtkXournal

#include "InputContext.h"  // for InputContext
#include "InputUtils.h"    // for InputUtils

StylusInputHandler::StylusInputHandler(InputContext* inputContext): PenInputHandler(inputContext) {}

StylusInputHandler::~StylusInputHandler() = default;

auto StylusInputHandler::handleImpl(InputEvent const& event) -> bool {
    // Only handle events when there is no active gesture
    GtkXournal* xournal = inputContext->getXournal();

    // Determine the pressed states of devices and associate them to the current event
    setPressedState(event);

    auto hitReaderInteractiveTarget = [&](InputEvent const& ev) -> bool {
        auto* ctrl = this->inputContext->getXournal()->view->getControl();
        if (!ctrl) {
            return false;
        }
        XojPageView* pv = getPageAtCurrentPosition(ev);
        if (!pv) {
            return false;
        }
        PositionInputData pos = this->getInputDataRelativeToCurrentPage(pv, ev);
        const double zoom = this->inputContext->getXournal()->view->getZoom();
        if (zoom <= 0.01) {
            return false;
        }
        const double px = pos.x / zoom;
        const double py = pos.y / zoom;
        PageRef pg = pv->getPage();
        for (const auto& note: pg->getStickyNotes()) {
            if (px >= note.x - 4.0 && px <= note.x + 26.0 && py >= note.y - 4.0 && py <= note.y + 26.0) {
                return true;
            }
        }
        for (const auto& mk: pg->getTextMarkups()) {
            for (const auto& q: mk.quads) {
                if (px >= q.x1 - 2.0 && px <= q.x2 + 2.0 && py >= q.y1 - 2.0 && py <= q.y2 + 2.0) {
                    return true;
                }
            }
        }
        if (auto pdfNr = pg->getPdfPageNr(); pdfNr != npos && ctrl->getDocument()) {
            bool hitLink = false;
            ctrl->getDocument()->lock_shared();
            if (auto pdfPg = ctrl->getDocument()->getPdfPage(pdfNr)) {
                for (const auto& lk: pdfPg->getLinks()) {
                    if (px >= std::min(lk.bounds.x1, lk.bounds.x2) && px <= std::max(lk.bounds.x1, lk.bounds.x2) &&
                        py >= std::min(lk.bounds.y1, lk.bounds.y2) && py <= std::max(lk.bounds.y1, lk.bounds.y2)) {
                        hitLink = true;
                        break;
                    }
                }
            }
            ctrl->getDocument()->unlock_shared();
            if (hitLink) {
                return true;
            }
        }
        return false;
    };

    auto isValidPenContact = [](InputEvent const& ev) -> bool {
        return (ev.pressure == Point::NO_PRESSURE) || (ev.pressure > 0.005);
    };

    auto finishLockedSmartRole = [&]() {
        auto* ctrl = this->inputContext->getXournal()->view->getControl();
        auto* win = ctrl ? ctrl->getWindow() : nullptr;
        auto* th = this->inputContext->getToolHandler();
        if (this->lockedRole == LockedStylusRole::SmartInkWrite ||
            this->lockedRole == LockedStylusRole::SmartInkErase) {
            if (th) {
                th->pointActiveToolToToolbarTool();
            }
            if (win) {
                win->notifySmartInkStrokeEnd();
                win->setInputIntent(InputIntent::Idle);
            }
        } else if (this->lockedRole == LockedStylusRole::HandwritingCtrlSelect) {
            if (th) {
                th->pointActiveToolToToolbarTool();
            }
            if (win) {
                win->setInputIntent(InputIntent::Idle);
            }
        } else if (win && this->lockedRole != LockedStylusRole::None) {
            win->setInputIntent(InputIntent::Idle);
        }
        this->lockedRole = LockedStylusRole::None;
        this->readerPressHitInteractive = false;
        this->readerPendingPressureWake = false;
    };

    if (event.type == BUTTON_PRESS_EVENT &&
        (event.deviceClass == INPUT_DEVICE_PEN || event.deviceClass == INPUT_DEVICE_ERASER)) {
        this->lockedRole = LockedStylusRole::None;
        this->readerPressHitInteractive = false;
        this->readerPendingPressureWake = false;
        Settings* settings = this->inputContext->getSettings();
        auto* ctrl = this->inputContext->getXournal()->view->getControl();
        auto* win = ctrl ? ctrl->getWindow() : nullptr;
        const bool aiCaptureMode = win && win->isAiRegionCaptureMode();
        const bool spacePanHeld = win && win->isSpacePanHeld();
        if (!aiCaptureMode && !spacePanHeld && win && win->isReaderMode()) {
            const ReaderPenBehavior behavior =
                    settings ? settings->getReaderPenBehavior() : ReaderPenBehavior::SmartInk;
            const bool isPhysEraser = (event.deviceClass == INPUT_DEVICE_ERASER);
            ButtonConfig* b1 = settings ? settings->getButtonConfig(Button::BUTTON_STYLUS_ONE) : nullptr;
            ButtonConfig* b2 = settings ? settings->getButtonConfig(Button::BUTTON_STYLUS_TWO) : nullptr;
            const auto act1 = b1 ? b1->getAction() : TOOL_NONE;
            const auto act2 = b2 ? b2->getAction() : TOOL_NONE;
            const bool sideSelect =
                    ((this->modifier2 || event.button == 2) &&
                     (act1 == TOOL_SELECT_PDF_TEXT_LINEAR || act1 == TOOL_SELECT_PDF_TEXT_RECT)) ||
                    ((this->modifier3 || event.button == 3) &&
                     (act2 == TOOL_SELECT_PDF_TEXT_LINEAR || act2 == TOOL_SELECT_PDF_TEXT_RECT)) ||
                    ((event.state & GDK_CONTROL_MASK) != 0);
            const bool sideErase =
                    ((this->modifier2 || event.button == 2) && act1 == TOOL_ERASER) ||
                    ((this->modifier3 || event.button == 3) && act2 == TOOL_ERASER);

            if (sideSelect || behavior == ReaderPenBehavior::ReadOnly) {
                this->lockedRole = LockedStylusRole::ReaderTextSelect;
                win->setInputIntent(InputIntent::TextSelection);
                win->hideMiniInkBar(false);
            } else if (isPhysEraser || sideErase) {
                if (behavior == ReaderPenBehavior::SwitchToHandwriting) {
                    win->setWorkspaceMode(WorkspaceMode::Handwriting, /*fromStylusAutoWake=*/true);
                } else {
                    if (win->getPdfToolbox()) {
                        win->getPdfToolbox()->userCancelSelection();
                    }
                    this->lockedRole = LockedStylusRole::SmartInkErase;
                    win->setInputIntent(InputIntent::Erasing);
                    win->notifySmartInkStrokeStart();
                }
            } else if (event.button == 1 && event.deviceClass == INPUT_DEVICE_PEN) {
                const bool smartEraserSelected = (win->getSmartInkToolType() == TOOL_ERASER);
                if (!smartEraserSelected && hitReaderInteractiveTarget(event)) {
                    // Do not kill ink on press: let short tap trigger link/markup on release while drag writes normally
                    this->readerPressHitInteractive = true;
                    this->lockedRole = LockedStylusRole::InteractiveTarget;
                    win->setInputIntent(InputIntent::LinkInteraction);
                } else if (!isValidPenContact(event)) {
                    this->readerPendingPressureWake = true;
                    this->lockedRole = LockedStylusRole::PendingPressureWake;
                    this->deferredWakePressEvent = event;
                } else if (behavior == ReaderPenBehavior::SwitchToHandwriting) {
                    win->setWorkspaceMode(WorkspaceMode::Handwriting, /*fromStylusAutoWake=*/true);
                } else {
                    // SmartInk: stay in Reading UI, write/erase immediately with mini floating bar
                    if (win->getPdfToolbox()) {
                        win->getPdfToolbox()->userCancelSelection();
                    }
                    this->lockedRole = smartEraserSelected ? LockedStylusRole::SmartInkErase
                                                           : LockedStylusRole::SmartInkWrite;
                    win->setInputIntent(smartEraserSelected ? InputIntent::Erasing : InputIntent::Writing);
                    win->notifySmartInkStrokeStart();
                }
            }
        } else if (!aiCaptureMode && !spacePanHeld && win && !win->isReaderMode()) {
            const DrawingType dt = this->inputContext->getToolHandler()->getDrawingType(SelectedTool::toolbar);
            const bool isExplicitShape = (dt == DRAWING_TYPE_LINE || dt == DRAWING_TYPE_RECTANGLE ||
                                          dt == DRAWING_TYPE_ELLIPSE || dt == DRAWING_TYPE_ARROW ||
                                          dt == DRAWING_TYPE_DOUBLE_ARROW || dt == DRAWING_TYPE_COORDINATE_SYSTEM ||
                                          dt == DRAWING_TYPE_SPLINE);
            if ((event.state & GDK_CONTROL_MASK) != 0 && !xournal->selection && event.button == 1 && !isExplicitShape) {
                this->lockedRole = LockedStylusRole::HandwritingCtrlSelect;
                win->setInputIntent(InputIntent::TextSelection);
            } else {
                this->lockedRole = LockedStylusRole::None;
                win->setInputIntent(InputIntent::Writing);
            }
        }
    } else if (event.type == MOTION_EVENT && this->deviceClassPressed && event.deviceClass == INPUT_DEVICE_PEN &&
               this->lockedRole == LockedStylusRole::PendingPressureWake && isValidPenContact(event)) {
        this->readerPendingPressureWake = false;
        Settings* settings = this->inputContext->getSettings();
        auto* ctrl = this->inputContext->getXournal()->view->getControl();
        auto* win = ctrl ? ctrl->getWindow() : nullptr;
        const bool aiCaptureMode = win && win->isAiRegionCaptureMode();
        const bool spacePanHeld = win && win->isSpacePanHeld();
        if (!aiCaptureMode && !spacePanHeld && win && win->isReaderMode()) {
            const ReaderPenBehavior behavior =
                    settings ? settings->getReaderPenBehavior() : ReaderPenBehavior::SmartInk;
            if (behavior == ReaderPenBehavior::ReadOnly) {
                this->lockedRole = LockedStylusRole::ReaderTextSelect;
            } else {
                if (this->inputRunning) {
                    this->actionEnd(this->deferredWakePressEvent);
                }
                if (behavior == ReaderPenBehavior::SwitchToHandwriting) {
                    this->lockedRole = LockedStylusRole::None;
                    win->setWorkspaceMode(WorkspaceMode::Handwriting, /*fromStylusAutoWake=*/true);
                } else {
                    if (win->getPdfToolbox()) {
                        win->getPdfToolbox()->userCancelSelection();
                    }
                    const bool isEr = (win->getSmartInkToolType() == TOOL_ERASER);
                    this->lockedRole = isEr ? LockedStylusRole::SmartInkErase : LockedStylusRole::SmartInkWrite;
                    win->setInputIntent(isEr ? InputIntent::Erasing : InputIntent::Writing);
                    win->notifySmartInkStrokeStart();
                }
                this->eventsToIgnore = -1;
                this->actionStart(this->deferredWakePressEvent);
            }
        }
    }

    // Hold zero-pressure hover-press until valid contact confirms intent (prevents accidental selection flash)
    if (event.type == BUTTON_PRESS_EVENT && this->lockedRole == LockedStylusRole::PendingPressureWake) {
        return true;
    }

    if ((event.type == PROXIMITY_IN_EVENT || event.type == BUTTON_PRESS_EVENT) &&
        event.deviceClass == INPUT_DEVICE_PEN && !this->modifier2 && !this->modifier3) {
        Settings* settings = this->inputContext->getSettings();
        ToolHandler* toolHandler = this->inputContext->getToolHandler();
        if (settings && settings->getMousePanStylusWrite() && toolHandler &&
            toolHandler->getToolbarToolType() == TOOL_HAND) {
            if (auto* ctrl = this->inputContext->getXournal()->view->getControl();
                !ctrl || !ctrl->getWindow() || !ctrl->getWindow()->isReaderMode()) {
                toolHandler->selectTool(toolHandler->getLastWritingToolType());
                toolHandler->fireToolChanged();
            }
        }
    }

    // Trigger start of action when pen/mouse is pressed
    if (event.type == BUTTON_PRESS_EVENT) {

        if (event.button == 1 || this->inputContext->getSettings()->getInputSystemTPCButtonEnabled()) {
            this->eventsToIgnore = this->inputContext->getSettings()->getIgnoredStylusEvents();
            if (this->eventsToIgnore > 0) {
                this->eventsToIgnore--;  // This is already the first ignored event
            } else {
                this->eventsToIgnore = -1;
                this->actionStart(event);
            }
            return true;
        }
        if (this->inputRunning) {
            // TPCButton is disabled and modifier button was pressed
            this->actionEnd(event);
            this->actionStart(event);
        } else {
            // No input running but modifier key was pressed
            // Change the tool depending on the key
            changeTool(event);

            XojPageView* currentPage = getPageAtCurrentPosition(event);
            if (currentPage) {
                PositionInputData pos = this->getInputDataRelativeToCurrentPage(currentPage, event);
                currentPage->onButtonClickEvent(pos);
            }
        }
    }

    // Trigger discrete action on double tap
    if (event.type == BUTTON_2_PRESS_EVENT || event.type == BUTTON_3_PRESS_EVENT) {
        this->actionPerform(event);
        return true;
    }

    // Trigger motion action when pen/mouse is pressed and moved
    if (event.type == MOTION_EVENT)  // mouse or pen moved
    {
        if (this->eventsToIgnore > 0) {
            this->eventsToIgnore--;
        } else if (this->eventsToIgnore == 0) {
            this->eventsToIgnore = -1;
            this->actionStart(event);
        } else {
            this->actionMotion(event);
        }
        XournalppCursor* cursor = xournal->view->getCursor();
        cursor->setInvisible(false);
        cursor->updateCursor();
    }


    // Check if enter/leave events occur in possible locations. This is a bug of the hardware (there are such devices!)
    if ((event.type == ENTER_EVENT || event.type == LEAVE_EVENT) && this->deviceClassPressed && this->lastEvent) {
        if (std::abs(event.absolute.x - lastEvent.absolute.x) > 100 ||
            std::abs(event.absolute.y - lastEvent.absolute.y) > 100) {
            g_message("Discard impossible event - this is a sign of bugged hardware or drivers");
            return true;
        }
    }

    // Notify if pen enters/leaves widget
    if (event.type == ENTER_EVENT && !this->inputRunning) {
        this->actionEnterWindow(event);
    }
    if (event.type == LEAVE_EVENT) {
        this->inputContext->getHandRecognition()->unblock();
        this->actionLeaveWindow(event);
        finishLockedSmartRole();
        this->modifier2 = false;
        this->modifier3 = false;
    }

    // Trigger end of action if pen tip leaves screen or mouse button is released
    if (event.type == BUTTON_RELEASE_EVENT) {
        if (event.button == 1 || this->inputContext->getSettings()->getInputSystemTPCButtonEnabled()) {
            if (this->eventsToIgnore < 0) {
                this->actionEnd(event);
            } else {
                this->eventsToIgnore = -1;
            }
            finishLockedSmartRole();
            return true;
        }
        if (this->inputRunning) {
            // TPCButton is disabled and modifier button was released
            this->actionEnd(event);
            this->actionStart(event);
        } else {
            // No input running but modifier key was pressed
            // Change the tool depending on the key
            changeTool(event);
        }
    }

    // If we loose our Grab on the device end the current action
    if (event.type == GRAB_BROKEN_EVENT && this->deviceClassPressed) {
        // TODO(fabian): We may need to update pressed state manually here
        this->actionEnd(event);
        finishLockedSmartRole();
        return true;
    }

    return false;
}

void StylusInputHandler::setPressedState(InputEvent const& event) {
    XojPageView* currentPage = getPageAtCurrentPosition(event);

    this->inputContext->getXournal()->view->getCursor()->setInsidePage(currentPage != nullptr);

    if (event.type == BUTTON_PRESS_EVENT)  // mouse button pressed or pen touching surface
    {
        switch (event.button) {
            case 1:
                if (this->inputContext->getSettings()->getIgnoredStylusEvents() <= 0) {
                    this->deviceClassPressed = true;
                }
                break;
            case 2:
                this->modifier2 = true;
                if (this->inputContext->getSettings()->getInputSystemTPCButtonEnabled()) {
                    this->deviceClassPressed = true;
                }
                break;
            case 3:
                this->modifier3 = true;
                if (this->inputContext->getSettings()->getInputSystemTPCButtonEnabled()) {
                    this->deviceClassPressed = true;
                }
                break;
            default:
                break;
        }
    } else if (event.type == MOTION_EVENT) {
        if (this->eventsToIgnore == 0) {
            this->deviceClassPressed = true;
        }
    } else if (event.type == BUTTON_RELEASE_EVENT)  // mouse button released or pen not touching surface anymore
    {
        switch (event.button) {
            case 1:
                this->deviceClassPressed = false;
                break;
            case 2:
                this->modifier2 = false;
                if (this->inputContext->getSettings()->getInputSystemTPCButtonEnabled()) {
                    this->deviceClassPressed = false;
                }
                break;
            case 3:
                this->modifier3 = false;
                if (this->inputContext->getSettings()->getInputSystemTPCButtonEnabled()) {
                    this->deviceClassPressed = false;
                }
            default:
                break;
        }
    }
}

auto StylusInputHandler::changeTool(InputEvent const& event) -> bool {
    Settings* settings = this->inputContext->getSettings();
    ToolHandler* toolHandler = this->inputContext->getToolHandler();
    auto* ctrl = this->inputContext->getXournal()->view->getControl();
    auto* win = ctrl ? ctrl->getWindow() : nullptr;

    if (this->lockedRole == LockedStylusRole::SmartInkErase) {
        toolHandler->pointActiveToolToToolType(TOOL_ERASER);
        return true;
    }
    if (this->lockedRole == LockedStylusRole::SmartInkWrite && win) {
        toolHandler->pointActiveToolToToolType(win->getSmartInkToolType());
        return true;
    }
    if (this->lockedRole == LockedStylusRole::ReaderTextSelect ||
        this->lockedRole == LockedStylusRole::InteractiveTarget ||
        this->lockedRole == LockedStylusRole::HandwritingCtrlSelect) {
        toolHandler->pointActiveToolToToolType(TOOL_SELECT_PDF_TEXT_LINEAR);
        return true;
    }

    bool toolChanged = false;

    if (event.deviceClass == INPUT_DEVICE_PEN && this->modifier2) {
        ButtonConfig* b1 = settings ? settings->getButtonConfig(Button::BUTTON_STYLUS_ONE) : nullptr;
        if (!b1 || b1->getAction() == TOOL_NONE) {
            toolChanged = toolHandler->pointActiveToolToToolType(TOOL_ERASER);
        } else {
            toolChanged = InputUtils::applyButton(toolHandler, settings, Button::BUTTON_STYLUS_ONE);
        }
    } else if (event.deviceClass == INPUT_DEVICE_PEN && this->modifier3) {
        ButtonConfig* b2 = settings ? settings->getButtonConfig(Button::BUTTON_STYLUS_TWO) : nullptr;
        if (!b2 || b2->getAction() == TOOL_NONE) {
            toolChanged = toolHandler->pointActiveToolToToolType(TOOL_ERASER);
        } else {
            toolChanged = InputUtils::applyButton(toolHandler, settings, Button::BUTTON_STYLUS_TWO);
        }
    } else if (event.deviceClass == INPUT_DEVICE_ERASER)
        toolChanged = InputUtils::applyButton(toolHandler, settings, Button::BUTTON_ERASER);
    else if (settings && settings->getMousePanStylusWrite() && event.deviceClass == INPUT_DEVICE_PEN &&
             toolHandler->getToolbarToolType() == TOOL_HAND) {
        toolHandler->selectTool(toolHandler->getLastWritingToolType());
        toolChanged = true;
    } else
        toolChanged = toolHandler->pointActiveToolToToolbarTool();

    if (toolChanged) {
        ToolType toolType = toolHandler->getToolType();
        if (toolType == TOOL_TEXT)
            toolHandler->selectTool(toolType);
        toolHandler->fireToolChanged();
    }

    return true;
}
