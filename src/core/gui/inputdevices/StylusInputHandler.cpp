//
// Created by ulrich on 08.04.19.
//

#include "StylusInputHandler.h"

#include <cmath>  // for abs

#include <glib.h>  // for g_message

#include "control/Control.h"
#include "control/ToolHandler.h"                 // for ToolHandler
#include "control/settings/Settings.h"           // for Settings
#include "control/settings/SettingsEnums.h"      // for Button, BUTTON_ERASER
#include "gui/MainWindow.h"
#include "gui/PageView.h"                        // for XojPageView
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

    if (event.type == BUTTON_PRESS_EVENT && event.button == 1 && event.deviceClass == INPUT_DEVICE_PEN) {
        this->readerPressHitInteractive = false;
        this->readerPendingPressureWake = false;
        Settings* settings = this->inputContext->getSettings();
        auto* ctrl = this->inputContext->getXournal()->view->getControl();
        auto* win = ctrl ? ctrl->getWindow() : nullptr;
        if (win && win->isReaderMode() && !this->modifier2 && !this->modifier3 &&
            (!settings || !settings->isLockReaderStylusWake())) {
            if (hitReaderInteractiveTarget(event)) {
                this->readerPressHitInteractive = true;
            } else if (event.pressure > 0.005) {
                win->setReaderMode(false, /*fromStylusAutoWake=*/true);
            } else {
                this->readerPendingPressureWake = true;
                this->deferredWakePressEvent = event;
            }
        }
    } else if (event.type == MOTION_EVENT && this->deviceClassPressed && event.deviceClass == INPUT_DEVICE_PEN &&
               !this->readerPressHitInteractive && this->readerPendingPressureWake && event.pressure > 0.005) {
        this->readerPendingPressureWake = false;
        Settings* settings = this->inputContext->getSettings();
        auto* ctrl = this->inputContext->getXournal()->view->getControl();
        auto* win = ctrl ? ctrl->getWindow() : nullptr;
        if (win && win->isReaderMode() && !this->modifier2 && !this->modifier3 &&
            (!settings || !settings->isLockReaderStylusWake())) {
            if (this->inputRunning) {
                this->actionEnd(this->deferredWakePressEvent);
            }
            win->setReaderMode(false, /*fromStylusAutoWake=*/true);
            this->eventsToIgnore = -1;
            this->actionStart(this->deferredWakePressEvent);
        }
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
        this->readerPressHitInteractive = false;
        this->readerPendingPressureWake = false;
        this->inputContext->getHandRecognition()->unblock();
        this->actionLeaveWindow(event);
        this->modifier2 = false;
        this->modifier3 = false;
    }

    // Trigger end of action if pen tip leaves screen or mouse button is released
    if (event.type == BUTTON_RELEASE_EVENT) {
        if (event.button == 1 || this->inputContext->getSettings()->getInputSystemTPCButtonEnabled()) {
            this->readerPressHitInteractive = false;
            this->readerPendingPressureWake = false;
            if (this->eventsToIgnore < 0) {
                this->actionEnd(event);
            } else {
                this->eventsToIgnore = -1;
            }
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
        this->readerPressHitInteractive = false;
        this->readerPendingPressureWake = false;
        // TODO(fabian): We may need to update pressed state manually here
        this->actionEnd(event);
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
                break;
            case 3:
                this->modifier3 = true;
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
    bool toolChanged = false;

    if (event.deviceClass == INPUT_DEVICE_PEN && this->modifier2)
        toolChanged = InputUtils::applyButton(toolHandler, settings, Button::BUTTON_STYLUS_ONE);
    else if (event.deviceClass == INPUT_DEVICE_PEN && this->modifier3)
        toolChanged = InputUtils::applyButton(toolHandler, settings, Button::BUTTON_STYLUS_TWO);
    else if (event.deviceClass == INPUT_DEVICE_ERASER)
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
