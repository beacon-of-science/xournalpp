//
// Created by ulrich on 08.04.19.
//

#include "MouseInputHandler.h"

#include "control/Control.h"
#include "control/zoom/ZoomControl.h"
#include "control/ToolHandler.h"               // for ToolHandler
#include "control/WorkspaceModeTypes.h"
#include "control/settings/ButtonConfig.h"     // for ButtonConfig
#include "control/settings/Settings.h"         // for Settings
#include "control/settings/SettingsEnums.h"    // for Button, BUTTON_MOUSE_M...
#include "control/tools/CursorSelectionType.h" // for CURSOR_SELECTION_NONE
#include "control/tools/EditSelection.h"       // for EditSelection
#include "gui/Layout.h"                        // for Layout
#include "gui/MainWindow.h"
#include "gui/XournalView.h"                   // for XournalView
#include "gui/XournalppCursor.h"               // for XournalppCursor
#include "gui/inputdevices/InputEvents.h"      // for InputEvent, BUTTON_PRE...
#include "gui/inputdevices/PenInputHandler.h"  // for PenInputHandler
#include "gui/inputdevices/PositionInputData.h"
#include "gui/widgets/XournalWidget.h"         // for GtkXournal

#include "InputContext.h"  // for InputContext
#include "InputUtils.h"    // for InputUtils

class XojPageView;

MouseInputHandler::MouseInputHandler(InputContext* inputContext): PenInputHandler(inputContext) {}

MouseInputHandler::~MouseInputHandler() = default;

auto MouseInputHandler::handleImpl(InputEvent const& event) -> bool {
    // Only handle events when there is no active gesture
    GtkXournal* xournal = inputContext->getXournal();

    // Determine the pressed states of devices and associate them to the current event
    setPressedState(event);

    /*
     * Trigger start action
     */
    // Trigger start of action when pen/mouse is pressed
    if (event.type == BUTTON_PRESS_EVENT) {
        if (event.button == 1 && xournal && xournal->view && xournal->view->getControl()) {
            if (MainWindow* win = xournal->view->getControl()->getWindow(); win && win->isReaderMode()) {
                win->hideMiniInkBar(false);
                win->setInputIntent(InputIntent::TextSelection);
            }
        }
        if (event.button == 1 && shouldSmartPanLeftDrag(event)) {
            this->inputContext->focusWidget();
            this->pressedButton = 1;
            this->smartPanning = true;
            this->smartPanMoved = false;
            this->smartPanStartAbs = event.absolute;
            this->smartPanLastAbs = event.absolute;
            XournalppCursor* cursor = xournal->view->getCursor();
            cursor->setInputDeviceClass(INPUT_DEVICE_MOUSE);
            cursor->setMouseDown(true);
            cursor->updateCursor();
            return true;
        }
        if (pressedButton == BUTTON_NONE || !inputRunning) {
            pressedButton = event.button;
            this->actionStart(event);
        } else if (event.button == pressedButton) {
            g_warning("MouseInputHandler: Double BUTTON_PRESS_EVENT on button %u", event.button);
        }
        return true;
    }

    if (event.type == BUTTON_2_PRESS_EVENT || event.type == BUTTON_3_PRESS_EVENT) {
        if (event.type == BUTTON_2_PRESS_EVENT && event.button == 1 && xournal && xournal->view &&
            xournal->view->getControl()) {
            const auto mods = event.state & (GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SHIFT_MASK | GDK_SUPER_MASK);
            MainWindow* win = xournal->view->getControl()->getWindow();
            if (mods == 0 && win && win->isReaderMode() && getPageAtCurrentPosition(event) == nullptr) {
                if (ZoomControl* zc = xournal->view->getControl()->getZoomControl()) {
                    if (zc->isZoomFitMode()) {
                        zc->setZoomFitMode(false);
                        zc->zoom100();
                    } else {
                        zc->setZoomFitMode(true);
                    }
                    return true;
                }
            }
        }
        this->actionPerform(event);
        return true;
    }

    /*
     * Trigger motion actions
     */
    // Trigger motion action when pen/mouse is pressed and moved
    if (event.type == MOTION_EVENT)  // mouse or pen moved
    {
        if (this->smartPanning) {
            if ((event.state & GDK_BUTTON1_MASK) == 0) {
                cancelSmartPan();
                return true;
            }
            const auto delta = this->smartPanLastAbs - event.absolute;
            this->smartPanLastAbs = event.absolute;
            if (!this->smartPanMoved && event.absolute.distance(this->smartPanStartAbs) > 2.5) {
                this->smartPanMoved = true;
                if (MainWindow* win = xournal->view->getControl() ? xournal->view->getControl()->getWindow() : nullptr;
                    win && win->isSpacePanHeld()) {
                    win->markSpacePanDragged();
                }
            }
            if (xournal->layout && (std::abs(delta.x) > 0.05 || std::abs(delta.y) > 0.05)) {
                xournal->layout->scrollRelative(delta.x, delta.y);
            }
            XournalppCursor* cursor = xournal->view->getCursor();
            cursor->setInvisible(false);
            cursor->updateCursor();
            return true;
        }
        this->actionMotion(event);
        XournalppCursor* cursor = xournal->view->getCursor();
        cursor->setInvisible(false);
        cursor->updateCursor();
    }

    // Notify if mouse enters/leaves widget
    if (event.type == ENTER_EVENT) {
        this->actionEnterWindow(event);
    }
    if (event.type == LEAVE_EVENT) {
        // this->inputContext->unblockDevice(InputContext::TOUCHSCREEN);
        // this->inputContext->getHandRecognition()->unblock();
        this->actionLeaveWindow(event);
    }

    // Trigger end of action if mouse button is released
    if (event.type == BUTTON_RELEASE_EVENT) {
        if (this->smartPanning && event.button == 1) {
            if (!this->smartPanMoved && xournal->selection != nullptr) {
                xournal->view->clearSelection();
            }
            cancelSmartPan();
            return true;
        }
        if (event.button == pressedButton) {
            pressedButton = BUTTON_NONE;
            this->actionEnd(event);
        }
        return true;
    }

    // If we loose our Grab on the device end the current action
    if (event.type == GRAB_BROKEN_EVENT && this->smartPanning) {
        cancelSmartPan();
        return true;
    }
    if (event.type == GRAB_BROKEN_EVENT && this->deviceClassPressed) {
        // TODO(fabian): We may need to update pressed state manually here
        pressedButton = BUTTON_NONE;
        this->actionEnd(event);
        return true;
    }

    return false;
}

void MouseInputHandler::setPressedState(InputEvent const& event) {
    XojPageView* currentPage = getPageAtCurrentPosition(event);

    this->inputContext->getXournal()->view->getCursor()->setInsidePage(currentPage != nullptr);

    if (event.type == BUTTON_PRESS_EVENT)  // mouse button pressed or pen touching surface
    {
        this->deviceClassPressed = true;

        // GDK backend button numbering differs by platform for side buttons:
        // Linux backends commonly report 8/9, while Win32/macOS report 4/5.
        // See GTK backend sources in gdk/wayland, gdk/win32, and gdk/macos.
        switch (event.button) {
            case 2:
                this->modifier2 = true;
                break;
            case 3:
                this->modifier3 = true;
                break;
#if defined(_WIN32) || defined(__APPLE__)
            case 4:
                this->modifier4 = true;
                break;
            case 5:
                this->modifier5 = true;
                break;
#else
            case 8:
                this->modifier4 = true;
                break;
            case 9:
                this->modifier5 = true;
                break;
#endif
            default:
                break;
        }
    }
    if (event.type == BUTTON_RELEASE_EVENT)  // mouse button released or pen not touching surface anymore
    {
        this->deviceClassPressed = false;

        switch (event.button) {
            case 2:
                this->modifier2 = false;
                break;
            case 3:
                this->modifier3 = false;
                break;
#if defined(_WIN32) || defined(__APPLE__)
            case 4:
                this->modifier4 = false;
                break;
            case 5:
                this->modifier5 = false;
                break;
#else
            case 8:
                this->modifier4 = false;
                break;
            case 9:
                this->modifier5 = false;
                break;
#endif
            default:
                break;
        }
    }
}

auto MouseInputHandler::changeTool(InputEvent const& event) -> bool {
    Settings* settings = this->inputContext->getSettings();
    ToolHandler* toolHandler = this->inputContext->getToolHandler();
    bool isClickOnSelection = this->inputContext->getXournal()->selection;
    bool toolChanged = false;

    if (!isClickOnSelection) {
        auto* xoj = this->inputContext->getXournal();
        MainWindow* win = (xoj && xoj->view && xoj->view->getControl()) ? xoj->view->getControl()->getWindow() : nullptr;
        if (win && win->isAiRegionCaptureMode()) {
            return true;
        }
        if (win && !win->isReaderMode() && !modifier2 && !modifier3 && !modifier4 && !modifier5 &&
            xoj::tool::isPdfSelectionTool(toolHandler->getToolbarToolType())) {
            return true;
        }
        if (win && !win->isReaderMode() && (event.state & GDK_CONTROL_MASK) != 0 && !modifier2 && !modifier3 &&
            !modifier4 && !modifier5) {
            const DrawingType dt = toolHandler->getDrawingType(SelectedTool::toolbar);
            const bool isExplicitShape = (dt == DRAWING_TYPE_LINE || dt == DRAWING_TYPE_RECTANGLE ||
                                          dt == DRAWING_TYPE_ELLIPSE || dt == DRAWING_TYPE_ARROW ||
                                          dt == DRAWING_TYPE_DOUBLE_ARROW || dt == DRAWING_TYPE_COORDINATE_SYSTEM ||
                                          dt == DRAWING_TYPE_SPLINE);
            if (!isExplicitShape) {
                win->setInputIntent(InputIntent::TextSelection);
                toolHandler->pointActiveToolToToolType(TOOL_SELECT_PDF_TEXT_LINEAR);
                return true;
            }
        }
        if (modifier2) {
            toolChanged = InputUtils::applyButton(toolHandler, settings, Button::BUTTON_MOUSE_MIDDLE);
        } else if (modifier3) {
            toolChanged = InputUtils::applyButton(toolHandler, settings, Button::BUTTON_MOUSE_RIGHT);
        } else if (modifier4) {
            toolChanged = InputUtils::applyButton(toolHandler, settings, Button::BUTTON_MOUSE_4);
        } else if (modifier5) {
            toolChanged = InputUtils::applyButton(toolHandler, settings, Button::BUTTON_MOUSE_5);
        } else {
            toolChanged = InputUtils::applyButton(toolHandler, settings, Button::BUTTON_MOUSE_LEFT);
        }
    } else {
        toolChanged = toolHandler->pointActiveToolToToolbarTool();
    }

    if (toolChanged) {
        ToolType toolType = toolHandler->getToolType();
        if (toolType == TOOL_TEXT) {
            toolHandler->selectTool(toolType);
        }
        toolHandler->fireToolChanged();
    }

    return true;
}

bool MouseInputHandler::shouldSmartPanLeftDrag(InputEvent const& event) const {
    GtkXournal* xournal = this->inputContext->getXournal();
    if (!xournal || !xournal->view) {
        return false;
    }
    // Tier 0: Alt+Left-Drag is strictly reserved for VLM formula/figure vision capture.
    if ((event.state & GDK_MOD1_MASK) != 0) {
        return false;
    }
    // Ctrl+Left-Drag temporarily selects PDF text / clicks links in Handwriting mode.
    if ((event.state & GDK_CONTROL_MASK) != 0) {
        return false;
    }
    // Space+Drag pans the viewport globally in both modes.
    MainWindow* win = xournal->view->getControl() ? xournal->view->getControl()->getWindow() : nullptr;
    if (win && win->isAiRegionCaptureMode()) {
        return false;
    }
    if (win && win->isSpacePanHeld()) {
        return true;
    }
    ToolHandler* toolHandler = this->inputContext->getToolHandler();
    if (toolHandler && (xoj::tool::isPdfSelectionTool(toolHandler->getToolType()) ||
                        xoj::tool::isPdfSelectionTool(toolHandler->getToolbarToolType()))) {
        return false;
    }
    // In Reader mode, left-drag selects text / clicks links / views notes (never hijacked by smart-pan).
    if (win && win->isReaderMode()) {
        return false;
    }
    Settings* settings = this->inputContext->getSettings();
    if (!settings || !settings->getMousePanStylusWrite()) {
        return false;
    }
    if (this->modifier2 || this->modifier3 || this->modifier4 || this->modifier5) {
        return false;
    }
    if (ButtonConfig* leftCfg = settings->getButtonConfig(Button::BUTTON_MOUSE_LEFT);
        leftCfg && leftCfg->getAction() != TOOL_NONE) {
        return false;
    }
    if (EditSelection* selection = xournal->selection) {
        XojPageView* selView = selection->getView();
        PositionInputData selPos = this->getInputDataRelativeToCurrentPage(selView, event);
        if (selection->getSelectionTypeForPos(selPos.x, selPos.y, xournal->view->getZoom()) !=
            CURSOR_SELECTION_NONE) {
            return false;
        }
    }
    if (!toolHandler) {
        return false;
    }
    const ToolType tbType = toolHandler->getToolbarToolType();
    if ((tbType == TOOL_PEN || tbType == TOOL_HIGHLIGHTER) &&
        toolHandler->getDrawingType(SelectedTool::toolbar) != DRAWING_TYPE_DEFAULT) {
        // Explicit Draw Line / shape mode lets mouse left-drag draw precise geometry
        return false;
    }
    return ToolHandler::isHandwritingOrDrawingTool(tbType) || tbType == TOOL_HAND;
}

void MouseInputHandler::cancelSmartPan() {
    if (!this->smartPanning) {
        return;
    }
    this->smartPanning = false;
    this->smartPanMoved = false;
    this->pressedButton = BUTTON_NONE;
    this->deviceClassPressed = false;
    if (GtkXournal* xournal = this->inputContext->getXournal(); xournal && xournal->view) {
        XournalppCursor* cursor = xournal->view->getCursor();
        cursor->setMouseDown(false);
        cursor->updateCursor();
    }
}

void MouseInputHandler::onBlock() { cancelSmartPan(); }
