#include "XournalppCursor.h"

#include <cmath>             // for cos, sin, M_PI, NAN, fmod
#include <cstdint>           // for uint32_t
#include <initializer_list>  // for initializer_list

#include <cairo.h>                  // for cairo_move_to, cairo_lin...
#include <gdk-pixbuf/gdk-pixbuf.h>  // for GdkPixbuf
#include <glib-object.h>            // for g_object_unref
#include <gtk/gtk.h>                // for gtk_widget_get_window

#include "control/Control.h"                 // for Control
#include "control/ToolEnums.h"               // for TOOL_HAND, TOOL_PEN, TOO...
#include "control/ToolHandler.h"             // for ToolHandler
#include "control/settings/Settings.h"       // for Settings
#include "control/settings/SettingsEnums.h"  // for STYLUS_CURSOR_BIG, STYLU...
#include "control/zoom/ZoomControl.h"        // for ZoomControl
#include "gui/MainWindow.h"                  // for MainWindow
#include "util/Color.h"                      // for argb_to_GdkRGBA, rgb_to_...
#include "util/safe_casts.h"                 // for ceil_cast

#include "XournalView.h"  // for XournalView

#ifdef _WIN32
#include <algorithm>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifdef DELETE
#undef DELETE
#endif
#ifdef ERROR
#undef ERROR
#endif
#endif

namespace {
double getCursorHardwareScale(GtkWidget* widget) {
#ifdef _WIN32
    UINT dpi = 96;
    if (auto* user32 = GetModuleHandleW(L"user32.dll")) {
        using GetDpiForSystemFn = UINT(WINAPI*)();
        if (auto fn = reinterpret_cast<GetDpiForSystemFn>(GetProcAddress(user32, "GetDpiForSystem"))) {
            dpi = fn();
        }
    }
    const double sysScale = std::max(1.0, static_cast<double>(dpi) / 96.0);
    const int gtkScale = widget ? std::max(1, gtk_widget_get_scale_factor(widget)) : 1;
    // Windows scales HCURSOR bitmaps by sysScale when GTK3 stays at integer scale_factor=1.
    return std::max(1.0, sysScale / static_cast<double>(gtkScale));
#else
    (void)widget;
    return 1.0;
#endif
}
}  // namespace


// NOTE:  Every cursor change must result in the setting of this->currentCursor to the new cursor type even for custom
// cursors.
// Custom cursors can also compare then set this->currentCursorFlavour to notice changes in colour or size etc. The
// flavour calculation is specific to each cursor type and is calculated differently within each type.


//  All the cursors we want to use. WARNING Make sure to set their css names in cssCursors[] below WARNING
enum AVAILABLECURSORS {
    CRSR_nullptr = 0,  // <--- Do Not Modify
    CRSR_BUSY,
    CRSR_MOVE,
    CRSR_MOVING,
    CRSR_GRAB,
    CRSR_GRABBING,
    CRSR_TOP_LEFT_CORNER,
    CRSR_TOP_RIGHT_CORNER,
    CRSR_BOTTOM_LEFT_CORNER,
    CRSR_BOTTOM_RIGHT_CORNER,
    CRSR_SB_H_DOUBLE_ARROW,
    CRSR_EXCHANGE,
    CRSR_PIRATE,
    CRSR_SB_V_DOUBLE_ARROW,
    CRSR_ARROW,
    CRSR_BLANK_CURSOR,
    CRSR_XTERM,
    CRSR_DEFAULT,
    CRSR_HAND2,
    CRSR_TCROSS,
    CRSR_PENORHIGHLIGHTER,
    CRSR_ERASER,
    CRSR_DRAWDIRNONE,       // drawdir* keep these consecutive and in order: none,shift,ctrl,shiftctrl
    CRSR_DRAWDIRSHIFT,      // "
    CRSR_DRAWDIRCTRL,       // "
    CRSR_DRAWDIRSHIFTCTRL,  // "
    CRSR_DRAWLINE,
    CRSR_RESIZE,
    CRSR_ALIAS,

    CRSR_END_OF_CURSORS
};


struct cursorStruct {
    const gchar* cssName;
    const gchar* cssBackupName;
};


//  our enum mapped to css name and a place to store the cursor pointer.
// Note: including enum as error check (for now?)
cursorStruct cssCursors[CRSR_END_OF_CURSORS];


XournalppCursor::XournalppCursor(Control* control): control(control) {
    // clang-format off
	// NOTE: Go ahead and use a fancy css cursor... but specify a common backup cursor.
	cssCursors[CRSR_nullptr                ] = 	{"",""};
	cssCursors[CRSR_BUSY                ] = 	{"wait", 		""					};
	cssCursors[CRSR_MOVE                ] = 	{"all-scroll", 	""					};
	cssCursors[CRSR_MOVING              ] = 	{"grabbing", 	""					};
	cssCursors[CRSR_GRAB                ] = 	{"grab", 		""					};
	cssCursors[CRSR_GRABBING            ] = 	{"grabbing", 	""					};
	cssCursors[CRSR_TOP_LEFT_CORNER     ] = 	{"nw-resize", 	""					};
	cssCursors[CRSR_TOP_RIGHT_CORNER    ] = 	{"ne-resize", 	""					};
	cssCursors[CRSR_BOTTOM_LEFT_CORNER  ] = 	{"sw-resize", 	""					};
	cssCursors[CRSR_BOTTOM_RIGHT_CORNER ] = 	{"se-resize", 	""					};
	cssCursors[CRSR_SB_H_DOUBLE_ARROW   ] = 	{"ew-resize", 	""					};
	cssCursors[CRSR_EXCHANGE            ] = 	{"exchange", 	"arrow"				};
	cssCursors[CRSR_PIRATE              ] = 	{"pirate", 		"arrow" 			};
	cssCursors[CRSR_SB_V_DOUBLE_ARROW   ] = 	{"ns-resize", 	""					};
	cssCursors[CRSR_ARROW               ] = 	{"default", 	""					};
	cssCursors[CRSR_BLANK_CURSOR        ] = 	{"none", 		""					};
	cssCursors[CRSR_XTERM               ] = 	{"text", 		""					};
	cssCursors[CRSR_DEFAULT             ] = 	{"default", 	""					};
	cssCursors[CRSR_HAND2               ] = 	{"hand2", 		""					};
	cssCursors[CRSR_TCROSS              ] = 	{"crosshair", 	""					};
	cssCursors[CRSR_PENORHIGHLIGHTER    ] = 	{"",""};			// custom cursors - enum used only for check
	cssCursors[CRSR_ERASER              ] = 	{"",""};			// "
	cssCursors[CRSR_DRAWDIRNONE         ] = 	{"",""};			// "
	cssCursors[CRSR_DRAWDIRSHIFT        ] = 	{"",""};			// "
	cssCursors[CRSR_DRAWDIRCTRL         ] = 	{"",""};			// "
	cssCursors[CRSR_DRAWDIRSHIFTCTRL    ] = 	{"",""};			// "
    cssCursors[CRSR_RESIZE              ] =     {"",""};            // "
    cssCursors[CRSR_ALIAS               ] =     {"alias", ""};
};
// clang-format on

constexpr auto RESIZE_CURSOR_SIZE = 16;
constexpr auto DELTA_ANGLE_ARROW_HEAD = M_PI / 6.0;
constexpr auto LENGTH_ARROW_HEAD = 0.7;
constexpr auto RESIZE_CURSOR_HASH_PRECISION = 1000;


XournalppCursor::~XournalppCursor() = default;


void XournalppCursor::setInputDeviceClass(InputDeviceClass device) {
    if (this->inputDevice == device) {
        return;
    }
    this->inputDevice = device;
    updateCursor();
}


// pen or hi-light cursor will be a DrawDir cursor instead
void XournalppCursor::activateDrawDirCursor(bool enable, bool shift, bool ctrl) {
    this->drawDirActive = enable;
    this->drawDirShift = shift;
    this->drawDirCtrl = ctrl;
}


void XournalppCursor::setMouseDown(bool mouseDown) {
    if (this->mouseDown == mouseDown) {
        return;
    }

    this->mouseDown = mouseDown;
    ToolHandler* handler = control->getToolHandler();
    ToolType type = handler->getToolType();

    // Not always an update is needed
    if (type == TOOL_HAND || type == TOOL_VERTICAL_SPACE || type == TOOL_ERASER ||
        (this->inputDevice == INPUT_DEVICE_MOUSE && control->getSettings()->getMousePanStylusWrite() &&
         ToolHandler::isHandwritingOrDrawingTool(type))) {
        updateCursor();
    }
}


void XournalppCursor::setMouseSelectionType(CursorSelectionType selectionType) {
    if (this->selectionType == selectionType) {
        return;
    }
    this->selectionType = selectionType;
    updateCursor();
}

void XournalppCursor::setRotationAngle(double angle) { this->angle = angle; }
void XournalppCursor::setMirror(bool mirror) { this->mirror = mirror; }

/*This handles setting the busy cursor for the main window and calls
 * updateCursor to set the busy cursor for the XournalWidget region.
 */
void XournalppCursor::setCursorBusy(bool busy) {
    MainWindow* win = control->getWindow();
    if (!win) {
        return;
    }

    if (this->busy == busy) {
        return;
    }

    this->busy = busy;

    if (busy) {
        GdkWindow* window = gtk_widget_get_window(win->getWindow());
        xoj::util::GObjectSPtr<GdkCursor> cursor(
                gdk_cursor_new_from_name(gdk_window_get_display(window), cssCursors[CRSR_BUSY].cssName),
                xoj::util::adopt);
        gdk_window_set_cursor(window, cursor.get());
    } else {
        if (gtk_widget_get_window(win->getWindow())) {
            gdk_window_set_cursor(gtk_widget_get_window(win->getWindow()), nullptr);
        }
    }

    updateCursor();
}


void XournalppCursor::setInsidePage(bool insidePage) {
    if (this->insidePage == insidePage) {
        return;
    }

    this->insidePage = insidePage;

    updateCursor();
}

void XournalppCursor::setIsLinkHighlighted(bool highlighted) {
    if (this->linkHighlighted == highlighted) {
        return;
    }
    this->linkHighlighted = highlighted;

    updateCursor();
}

void XournalppCursor::setInvisible(bool invisible) {
    if (this->invisible == invisible) {
        return;
    }

    this->invisible = invisible;

    updateCursor();
}


void XournalppCursor::updateCursor() {
    MainWindow* win = control->getWindow();
    if (!win) {
        return;
    }

    XournalView* xournal = win->getXournal();
    if (!xournal) {
        return;
    }

    GdkCursor* cursor = nullptr;


    if (this->busy) {
        setCursor(CRSR_BUSY);
    } else if (win->isAiRegionCaptureMode()) {
        setCursor(CRSR_TCROSS);
        return;
    } else {
        ToolHandler* handler = control->getToolHandler();
        ToolType type = handler->getToolType();
        if (win->isReaderMode() && !this->mouseDown && type == TOOL_SELECT_PDF_TEXT_LINEAR &&
            (this->inputDevice == INPUT_DEVICE_PEN || this->inputDevice == INPUT_DEVICE_ERASER) &&
            control->getSettings() &&
            control->getSettings()->getReaderPenBehavior() == ReaderPenBehavior::SmartInk) {
            type = (this->inputDevice == INPUT_DEVICE_ERASER) ? TOOL_ERASER : win->getSmartInkToolType();
        }


        if (type == TOOL_HAND) {
            if (this->mouseDown) {
                setCursor(CRSR_GRABBING);
            } else {
                setCursor(CRSR_GRAB);
            }
        } else if (this->selectionType) {
            switch (this->selectionType) {
                case CURSOR_SELECTION_MOVE:
                    if (this->mouseDown) {
                        setCursor(CRSR_MOVING);
                    } else {
                        setCursor(CRSR_MOVE);
                    }
                    break;
                case CURSOR_SELECTION_TOP_LEFT:
                    [[fallthrough]];
                case CURSOR_SELECTION_BOTTOM_RIGHT:
                    cursor = getResizeCursor(45);
                    break;
                case CURSOR_SELECTION_TOP_RIGHT:
                    [[fallthrough]];
                case CURSOR_SELECTION_BOTTOM_LEFT:
                    cursor = getResizeCursor(135);
                    break;
                case CURSOR_SELECTION_LEFT:
                    [[fallthrough]];
                case CURSOR_SELECTION_RIGHT:
                    cursor = getResizeCursor(180);
                    break;
                case CURSOR_SELECTION_TOP:
                    [[fallthrough]];
                case CURSOR_SELECTION_BOTTOM:
                    cursor = getResizeCursor(90);
                    break;
                case CURSOR_SELECTION_ROTATE:
                    setCursor(CRSR_EXCHANGE);
                    break;
                case CURSOR_SELECTION_DELETE:
                    setCursor(CRSR_PIRATE);
                    break;
                default:
                    break;
            }
        } else if (this->inputDevice == INPUT_DEVICE_MOUSE && control->getSettings()->getMousePanStylusWrite() &&
                   ToolHandler::isHandwritingOrDrawingTool(type) &&
                   handler->getDrawingType(SelectedTool::toolbar) != DRAWING_TYPE_LINE) {
            if (this->mouseDown) {
                setCursor(CRSR_GRABBING);
            } else {
                setCursor(CRSR_GRAB);
            }
        } else if (!this->insidePage) {
            setCursor(CRSR_DEFAULT);
        } else if ((type == TOOL_PEN || type == TOOL_HIGHLIGHTER) &&
                   handler->getDrawingType(SelectedTool::toolbar) == DRAWING_TYPE_LINE) {
            cursor = getDrawLineCursor();
        } else if (type == TOOL_PEN || type == TOOL_HIGHLIGHTER || type == TOOL_LASER_POINTER_PEN ||
                   type == TOOL_LASER_POINTER_HIGHLIGHTER) {
            const bool isPenTool = (type == TOOL_PEN || type == TOOL_LASER_POINTER_PEN);
            if (isPenTool && this->inputDevice == INPUT_DEVICE_MOUSE && !this->mouseDown) {
                // Keep crisp OS arrow for pen mouse-hover; show live tip preview for highlighter & stylus
                setCursor(CRSR_ARROW);
            } else if (isPenTool) {
                cursor = getPenCursor();
            } else {
                cursor = getHighlighterCursor();
            }
        } else if (type == TOOL_ERASER) {
            EraserVisibility visibility = control->getSettings()->getEraserVisibility();
            if ((this->inputDevice == INPUT_DEVICE_PEN || this->inputDevice == INPUT_DEVICE_ERASER) &&
                (visibility == ERASER_VISIBILITY_NEVER || (visibility == ERASER_VISIBILITY_HOVER && this->mouseDown) ||
                 (visibility == ERASER_VISIBILITY_TOUCH && !this->mouseDown))) {
                setCursor(CRSR_BLANK_CURSOR);
            } else {
                cursor = getEraserCursor();
            }
        } else if (type == TOOL_TEXT) {
            if (this->invisible) {
                setCursor(CRSR_BLANK_CURSOR);
            } else {
                setCursor(CRSR_XTERM);
            }
        } else if (type == TOOL_LINK) {
            if (this->linkHighlighted) {
                setCursor(CRSR_ALIAS);
            } else {
                setCursor(CRSR_HAND2);
            }
        } else if (type == TOOL_LATEX) {
            setCursor(CRSR_XTERM);
        } else if (type == TOOL_IMAGE) {
            setCursor(CRSR_TCROSS);
        } else if (type == TOOL_FLOATING_TOOLBOX) {
            setCursor(CRSR_DEFAULT);
        } else if (type == TOOL_VERTICAL_SPACE) {
            setCursor(CRSR_SB_V_DOUBLE_ARROW);
        } else if (type == TOOL_SELECT_OBJECT) {
            setCursor(CRSR_DEFAULT);
        } else if (type == TOOL_PLAY_OBJECT) {
            setCursor(CRSR_HAND2);
        } else if (type == TOOL_SELECT_PDF_TEXT_LINEAR) {
            setCursor(CRSR_XTERM);
        } else  // other selections are handled before anyway, because you can move a selection with every tool
        {
            setCursor(CRSR_TCROSS);
        }
    }

    GdkWindow* window = gtk_widget_get_window(xournal->getWidget());
    if (window) {
        if (cursor != nullptr) {
            gdk_window_set_cursor(window, cursor);
        }
        gtk_widget_set_sensitive(xournal->getWidget(), !this->busy);
    }
    // Performance removal!
    // If this line is ever required, make sure this function is never called, when the cursor is not set.
    // gdk_display_sync(gdk_display_get_default());

    if (cursor != nullptr) {
        g_object_unref(cursor);
    }
}

auto XournalppCursor::getResizeCursor(double deltaAngle) -> GdkCursor* {
    if (this->mirror) {
        deltaAngle = -deltaAngle;
    }
    gulong flavour = static_cast<gulong>(RESIZE_CURSOR_HASH_PRECISION * fmod(angle + deltaAngle, 180.0));
    if (CRSR_RESIZE == this->currentCursor && flavour == this->currentCursorFlavour) {
        return nullptr;
    }
    this->currentCursor = CRSR_RESIZE;
    this->currentCursorFlavour = flavour;

    double a = (this->angle + deltaAngle) * M_PI / 180;
    cairo_surface_t* crCursor = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, RESIZE_CURSOR_SIZE, RESIZE_CURSOR_SIZE);
    cairo_t* cr = cairo_create(crCursor);
    cairo_set_source_rgba(cr, 0.1, 0.1, 0.1, 1);
    cairo_translate(cr, RESIZE_CURSOR_SIZE / 2, RESIZE_CURSOR_SIZE / 2);
    cairo_scale(cr, RESIZE_CURSOR_SIZE / 2, RESIZE_CURSOR_SIZE / 2);
    cairo_set_line_width(cr, 0.2);
    // draw double headed arrow rotated accordingly
    cairo_move_to(cr, cos(a), sin(a));
    cairo_line_to(cr, -cos(a), -sin(a));
    cairo_stroke(cr);
    // head and tail
    for (auto s: {-1, 1}) {
        cairo_move_to(cr, s * cos(a), s * sin(a));
        cairo_rel_line_to(cr, s * cos(a + M_PI + DELTA_ANGLE_ARROW_HEAD) * LENGTH_ARROW_HEAD,
                          s * sin(a + M_PI + DELTA_ANGLE_ARROW_HEAD) * LENGTH_ARROW_HEAD);
        cairo_move_to(cr, s * cos(a), s * sin(a));
        cairo_rel_line_to(cr, s * cos(a + M_PI - DELTA_ANGLE_ARROW_HEAD) * LENGTH_ARROW_HEAD,
                          s * sin(a + M_PI - DELTA_ANGLE_ARROW_HEAD) * LENGTH_ARROW_HEAD);
        cairo_stroke(cr);
    }

    cairo_destroy(cr);
    GdkPixbuf* pixbuf = gdk_pixbuf_get_from_surface(crCursor, 0, 0, RESIZE_CURSOR_SIZE, RESIZE_CURSOR_SIZE);
    cairo_surface_destroy(crCursor);
    GdkCursor* cursor =
            gdk_cursor_new_from_pixbuf(gtk_widget_get_display(control->getWindow()->getXournal()->getWidget()), pixbuf,
                                       RESIZE_CURSOR_SIZE / 2, RESIZE_CURSOR_SIZE / 2);
    g_object_unref(pixbuf);
    return cursor;
}

auto XournalppCursor::getEraserCursor() -> GdkCursor* {
    GtkWidget* xournalWidget = control->getWindow()->getXournal()->getWidget();
    const double hwScale = getCursorHardwareScale(xournalWidget);
    const bool dark = control->getWindow()->isDarkTheme();

    // Match 1:1 physical eraser diameter on screen (undo Windows HCURSOR DPI magnification).
    const Tool& erTool = control->getToolHandler()->getTool(TOOL_ERASER);
    const double erThick = erTool.getThickness(erTool.getSize());
    const double realDiameterPx = erThick * 2.0 * control->getZoomControl()->getZoom();
    const double bmpDiameter = std::clamp(realDiameterPx / hwScale, 8.0, 360.0);
    const int surfSize = ceil_cast<int>(bmpDiameter) + 4;
    const gulong flavour = (static_cast<gulong>(64 * bmpDiameter) << 1U) | (dark ? 1UL : 0UL);

    if (CRSR_ERASER == this->currentCursor && flavour == this->currentCursorFlavour) {
        return nullptr;  // cursor already set
    }
    this->currentCursor = CRSR_ERASER;
    this->currentCursorFlavour = flavour;

    const double center = surfSize * 0.5;
    const double radius = bmpDiameter * 0.5;
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, surfSize, surfSize);
    cairo_t* cr = cairo_create(surface);

    // Subtle translucent interior so text/formulas beneath stay readable
    cairo_arc(cr, center, center, radius, 0.0, 2.0 * M_PI);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.16);
    cairo_fill(cr);

    // Crisp dual-contrast circular ring visible on both light PDFs and dark backgrounds
    cairo_arc(cr, center, center, std::max(1.0, radius - 0.6), 0.0, 2.0 * M_PI);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.90);
    cairo_set_line_width(cr, 1.2);
    cairo_stroke(cr);

    cairo_arc(cr, center, center, radius, 0.0, 2.0 * M_PI);
    cairo_set_source_rgba(cr, 0.141, 0.204, 0.290, 0.85);  // #24344A
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);

    cairo_destroy(cr);
    GdkPixbuf* pixbuf = gdk_pixbuf_get_from_surface(surface, 0, 0, surfSize, surfSize);
    cairo_surface_destroy(surface);
    GdkCursor* cursor = gdk_cursor_new_from_pixbuf(gtk_widget_get_display(xournalWidget), pixbuf, surfSize / 2,
                                                   surfSize / 2);
    g_object_unref(pixbuf);
    return cursor;
}


auto XournalppCursor::getHighlighterCursor() -> GdkCursor* {
    if (this->drawDirActive) {
        return createCustomDrawDirCursor(48, this->drawDirShift, this->drawDirCtrl);
    }

    return createHighlighterOrPenCursor(120 / 255.0);
}


auto XournalppCursor::getPenCursor() -> GdkCursor* {
    if ((control->getSettings()->getStylusCursorType() == STYLUS_CURSOR_NONE) &&
        !control->getSettings()->isHighlightPosition()) {
        setCursor(CRSR_BLANK_CURSOR);
        return nullptr;
    }
    if (control->getSettings()->getStylusCursorType() == STYLUS_CURSOR_ARROW) {
        setCursor(CRSR_ARROW);
        return nullptr;
    }
    if ((control->getSettings()->getStylusCursorType() != STYLUS_CURSOR_NONE) && this->drawDirActive) {
        return createCustomDrawDirCursor(48, this->drawDirShift, this->drawDirCtrl);
    }

    return createHighlighterOrPenCursor(1.0);
}

auto XournalppCursor::createHighlighterOrPenCursor(double alpha) -> GdkCursor* {
    const bool isHl = (alpha < 0.99);
    const bool flatHlCap = isHl && control->getSettings() && control->getSettings()->isHighlighterFlatCap();
    const Tool& activeOrHlTool = control->getToolHandler()->getTool(TOOL_HIGHLIGHTER);
    auto irgb = isHl ? activeOrHlTool.getColor() : control->getToolHandler()->getColor();
    const double rawThickness =
            isHl ? activeOrHlTool.getThickness(activeOrHlTool.getSize()) : control->getToolHandler()->getThickness();
    if (const auto& params = control->getSettings()->getRecolorParameters(); params.recolorizeMainView) {
        irgb = params.recolor.convertColor(irgb);
    }
    auto drgb = Util::rgb_to_GdkRGBA(irgb);
    auto cursorType = control->getSettings()->getStylusCursorType();
    auto cursor = (cursorType == STYLUS_CURSOR_NONE) ? CRSR_BLANK_CURSOR : CRSR_PENORHIGHLIGHTER;
    bool bright = control->getSettings()->isHighlightPosition();
    GtkWidget* xournalWidget = control->getWindow()->getXournal()->getWidget();
    const double hwScale = getCursorHardwareScale(xournalWidget);
    const double zoom = control->getZoomControl()->getZoom();
    double cursorSize = std::clamp((rawThickness * zoom) / hwScale, isHl ? 6.0 : 3.0, isHl ? 360.0 : 96.0);
    int height = ceil_cast<int>(cursorSize) + 6;
    int width = height;

    // Mix cursor fields without bit-range overlap on 32-bit unsigned long (Windows LLP64)
    gulong flavour = (cursorType == STYLUS_CURSOR_DOT ? 1UL : 0UL) | (cursorType == STYLUS_CURSOR_BIG ? 2UL : 0UL) |
                     (bright ? 4UL : 0UL) | (flatHlCap ? 8UL : 0UL);
    flavour ^= static_cast<gulong>(64 * alpha) * 0x9E3779B1UL;
    flavour ^= static_cast<gulong>(cursorSize * 4.0) * 0x85EBCA6BUL;
    flavour ^= static_cast<gulong>(uint32_t(irgb)) * 0xC2B2AE35UL;

    if ((cursor == this->currentCursor) && (flavour == this->currentCursorFlavour)) {
        return nullptr;
    }
    this->currentCursor = cursor;
    this->currentCursorFlavour = flavour;

    if ((cursorType == STYLUS_CURSOR_BIG) || bright) {
        height = width = std::max(90, height);
    }

    // Center the active tip shape on the bitmap hotspot
    int centerX = width / 2;
    int centerY = height / 2;
    const double cx = width * 0.5;
    const double cy = height * 0.5;
    cairo_surface_t* crCursor = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    cairo_t* cr = cairo_create(crCursor);

    if (cursorType == STYLUS_CURSOR_BIG) {
        // When using highlighter, paint the icon with the current color
        if (alpha != 1.0) {
            gdk_cairo_set_source_rgba(cr, &drgb);
        } else {
            cairo_set_source_rgb(cr, 1, 1, 1);
        }
        cairo_set_line_width(cr, 1.2);

        // Starting point
        cairo_move_to(cr, centerX + 2, centerY);
        // Pencil cursor
        cairo_line_to(cr, centerX + 2, centerY - 4);
        cairo_line_to(cr, centerX + 15, centerY - 17.5);
        cairo_line_to(cr, centerX + 19, centerY - 14);
        cairo_line_to(cr, centerX + 6, centerY);

        cairo_close_path(cr);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0, 0, 0);
        cairo_stroke(cr);

        cairo_fill_preserve(cr);
    }

    if (bright) {
        // Highlight cursor: vertical rectangle for flat highlighter, circle otherwise
        auto&& color = Util::argb_to_GdkRGBA(control->getSettings()->getCursorHighlightColor());
        gdk_cairo_set_source_rgba(cr, &color);
        const double hr = control->getSettings()->getCursorHighlightRadius();
        if (flatHlCap) {
            cairo_rectangle(cr, cx - hr * 0.55, cy - hr, hr * 1.1, hr * 2.0);
        } else {
            cairo_arc(cr, cx, cy, hr, 0, 2 * M_PI);
        }
        cairo_fill_preserve(cr);
        auto&& borderColor = Util::argb_to_GdkRGBA(control->getSettings()->getCursorHighlightBorderColor());
        gdk_cairo_set_source_rgba(cr, &borderColor);
        cairo_set_line_width(cr, control->getSettings()->getCursorHighlightBorderWidth());
        cairo_stroke(cr);
    }

    if (cursorType != STYLUS_CURSOR_NONE) {
        if (isHl && flatHlCap) {
            const double rh = cursorSize;
            // Match Stroke::flatNibHalfWidth 1:1 (full width = clamp(0.28 * H, 1.6, 8.0) in page units)
            const double realNibW = std::clamp(rawThickness * 0.28, 1.6, 8.0) * zoom / hwScale;
            const double rw = std::clamp(realNibW, 2.0, 360.0);
            const double rx = cx - rw * 0.5;
            const double ry = cy - rh * 0.5;
            auto drgbCopy = drgb;
            drgbCopy.alpha = 0.42;
            gdk_cairo_set_source_rgba(cr, &drgbCopy);
            cairo_rectangle(cr, rx, ry, rw, rh);
            cairo_fill(cr);

            // Dual-contrast crisp vertical rectangle border (readable on white & dark pages)
            if (rw > 2.4 && rh > 2.4) {
                cairo_rectangle(cr, rx + 0.6, ry + 0.6, rw - 1.2, rh - 1.2);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.80);
                cairo_set_line_width(cr, 0.9);
                cairo_stroke(cr);
            }
            cairo_rectangle(cr, rx, ry, rw, rh);
            cairo_set_source_rgba(cr, 0.141, 0.204, 0.290, 0.86);
            cairo_set_line_width(cr, 1.2);
            cairo_stroke(cr);
        } else if (isHl) {
            const double rad = cursorSize * 0.5;
            auto drgbCopy = drgb;
            drgbCopy.alpha = 0.42;
            gdk_cairo_set_source_rgba(cr, &drgbCopy);
            cairo_arc(cr, cx, cy, rad, 0.0, 2.0 * M_PI);
            cairo_fill(cr);

            if (rad > 1.5) {
                cairo_arc(cr, cx, cy, rad - 0.6, 0.0, 2.0 * M_PI);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.80);
                cairo_set_line_width(cr, 0.9);
                cairo_stroke(cr);
            }
            cairo_arc(cr, cx, cy, rad, 0.0, 2.0 * M_PI);
            cairo_set_source_rgba(cr, 0.141, 0.204, 0.290, 0.86);
            cairo_set_line_width(cr, 1.2);
            cairo_stroke(cr);
        } else {
            auto drgbCopy = drgb;
            drgbCopy.alpha = alpha;
            gdk_cairo_set_source_rgba(cr, &drgbCopy);
            cairo_arc(cr, cx, cy, cursorSize * 0.5, 0.0, 2.0 * M_PI);
            cairo_fill(cr);
        }
    }

    cairo_destroy(cr);
    GdkPixbuf* pixbuf = gdk_pixbuf_get_from_surface(crCursor, 0, 0, width, height);
    cairo_surface_destroy(crCursor);
    GdkCursor* gdkCursor = gdk_cursor_new_from_pixbuf(
            gtk_widget_get_display(control->getWindow()->getXournal()->getWidget()), pixbuf, centerX, centerY);
    g_object_unref(pixbuf);
    return gdkCursor;
}


void XournalppCursor::setCursor(guint cursorID) {
    if (cursorID == this->currentCursor) {
        return;
    }

    MainWindow* win = control->getWindow();
    if (!win) {
        return;
    }

    XournalView* xournal = win->getXournal();
    if (!xournal) {
        return;
    }

    GdkWindow* window = gtk_widget_get_window(xournal->getWidget());
    if (!window) {
        return;
    }

    GdkCursor* cursor = gdk_cursor_new_from_name(gdk_window_get_display(window), cssCursors[cursorID].cssName);
    if (cursor == nullptr)  // failed to get a cursor, try backup cursor.
    {
        if (cursorID != CRSR_nullptr) {
            cursor = gdk_cursor_new_from_name(gdk_window_get_display(window), cssCursors[cursorID].cssBackupName);

            // Null cursor is ok but not wanted ... warn user
            if (cursor == nullptr) {
                if (CRSR_nullptr == this->currentCursor) {
                    return;  // We've already been here
                }
                g_warning("CSS Cursor and backup not valid '%s', '%s'", cssCursors[cursorID].cssName,
                          cssCursors[cursorID].cssBackupName);
            }
        }
        cursorID = cursor == nullptr ? CRSR_nullptr : cursorID;
    }

    this->currentCursor = cursorID;
    gdk_window_set_cursor(gtk_widget_get_window(xournal->getWidget()), cursor);
    gdk_window_set_cursor(window, cursor);
    if (cursor) {
        g_object_unref(cursor);
    }
}


auto XournalppCursor::getDrawLineCursor() -> GdkCursor* {
    ToolHandler* handler = control->getToolHandler();
    const Color col = handler->getColorMaskAlpha();
    const bool flatHlLine = (handler->getToolType() == TOOL_HIGHLIGHTER) && control->getSettings() &&
                            control->getSettings()->isHighlighterFlatCap();
    const double hwScale = getCursorHardwareScale(control->getWindow()->getXournal()->getWidget());
    const gulong flavour = static_cast<gulong>(uint32_t(col)) ^ (static_cast<gulong>(hwScale * 100.0) << 24) ^
                           (flatHlLine ? (1UL << 31) : 0UL);
    if (this->currentCursor == CRSR_DRAWLINE && this->currentCursorFlavour == flavour) {
        return nullptr;
    }
    this->currentCursor = CRSR_DRAWLINE;
    this->currentCursorFlavour = flavour;

    const int size = std::max(28, static_cast<int>(std::lround(30.0 / hwScale)));
    const double c = size * 0.5;
    const double arm = c - 3.0;
    const double gap = 3.2;

    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
    cairo_t* cr = cairo_create(surf);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);

    auto drawCross = [&]() {
        cairo_move_to(cr, c - arm, c);
        cairo_line_to(cr, c - gap, c);
        cairo_move_to(cr, c + gap, c);
        cairo_line_to(cr, c + arm, c);
        cairo_move_to(cr, c, c - arm);
        cairo_line_to(cr, c, c - gap);
        cairo_move_to(cr, c, c + gap);
        cairo_line_to(cr, c, c + arm);
    };

    // High-contrast white halo + dark crisp crosshair
    drawCross();
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.92);
    cairo_set_line_width(cr, 3.2);
    cairo_stroke(cr);

    drawCross();
    cairo_set_source_rgba(cr, 0.141, 0.204, 0.290, 0.96);
    cairo_set_line_width(cr, 1.4);
    cairo_stroke(cr);

    // Center shape showing active pen/highlighter color (vertical rect for flat highlighter, dot otherwise)
    if (flatHlLine) {
        cairo_rectangle(cr, c - 1.6, c - 3.2, 3.2, 6.4);
    } else {
        cairo_arc(cr, c, c, 2.5, 0.0, 2.0 * M_PI);
    }
    cairo_set_source_rgb(cr, col.red / 255.0, col.green / 255.0, col.blue / 255.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.08, 0.12, 0.18, 0.55);
    cairo_set_line_width(cr, 0.7);
    cairo_stroke(cr);

    cairo_destroy(cr);
    GdkPixbuf* pixbuf = gdk_pixbuf_get_from_surface(surf, 0, 0, size, size);
    cairo_surface_destroy(surf);
    const int hot = size / 2;
    GdkCursor* cursor = gdk_cursor_new_from_pixbuf(
            gtk_widget_get_display(control->getWindow()->getXournal()->getWidget()), pixbuf, hot, hot);
    g_object_unref(pixbuf);
    return cursor;
}

auto XournalppCursor::createCustomDrawDirCursor(int size, bool shift, bool ctrl) -> GdkCursor* {
    bool big = control->getSettings()->getStylusCursorType() == STYLUS_CURSOR_BIG;
    bool bright = control->getSettings()->isHighlightPosition();

    guint newCursorID = CRSR_DRAWDIRNONE + (shift ? 1 : 0) + (ctrl ? 2 : 0);
    gulong flavour =
            (big ? 1 : 0) | (bright ? 2 : 0) | static_cast<gulong>(size) << 2;  // hash of variables for comparison only

    if (newCursorID == this->currentCursor && flavour == this->currentCursorFlavour) {
        return nullptr;
    }
    this->currentCursor = newCursorID;
    this->currentCursorFlavour = flavour;

    int height = size;
    int width = size;
    int fontSize = 8;
    if (big || bright) {
        height = width = 60;
        fontSize = 12;
    }
    int centerX = width - width / 4;
    int centerY = height - height / 4;


    cairo_surface_t* crCursor = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    cairo_t* cr = cairo_create(crCursor);
    cairo_set_line_width(cr, 1.2);

    // Starting point
    cairo_move_to(cr, centerX, height / 2);
    cairo_line_to(cr, centerX, height);
    cairo_stroke(cr);

    cairo_move_to(cr, width / 2, centerY);
    cairo_line_to(cr, width, centerY);
    cairo_stroke(cr);

    if (ctrl) {
        cairo_text_extents_t extents;
        const char* utf8 = "CONTROL";
        double x = NAN, y = NAN;
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, fontSize);
        cairo_text_extents(cr, utf8, &extents);
        x = 0;
        y = extents.height;
        cairo_move_to(cr, x, y);
        cairo_show_text(cr, utf8);
    }

    if (shift) {
        cairo_text_extents_t extents;
        const char* utf8 = "SHIFT";
        double x = NAN, y = NAN;
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, fontSize);
        cairo_text_extents(cr, utf8, &extents);
        x = 0;
        y = extents.height * 2.5;
        cairo_move_to(cr, x, y);
        cairo_show_text(cr, utf8);
    }

    cairo_destroy(cr);
    GdkPixbuf* pixbuf = gdk_pixbuf_get_from_surface(crCursor, 0, 0, width, height);
    cairo_surface_destroy(crCursor);
    GdkCursor* cursor = gdk_cursor_new_from_pixbuf(
            gtk_widget_get_display(control->getWindow()->getXournal()->getWidget()), pixbuf, centerX, centerY);
    g_object_unref(pixbuf);

    return cursor;
}
