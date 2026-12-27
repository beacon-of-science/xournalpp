#include "PageView.h"

#include <algorithm>  // for max, find_if
#include <cinttypes>  // for int64_t
#include <cstdint>    // for int64_t
#include <cstdlib>    // for size_t
#include <iomanip>    // for operator<<, quoted
#include <memory>     // for unique_ptr, make_...
#include <optional>   // for optional
#include <shared_mutex>
#include <sstream>    // for operator<<, basic...
#include <tuple>      // for tuple, tie
#include <utility>    // for move

#include <gdk/gdk.h>         // for GdkRectangle, Gdk...
#include <gdk/gdkkeysyms.h>  // for GDK_KEY_Escape
#include <glib-object.h>     // for G_CALLBACK, g_sig...
#include <glib.h>            // for gint, g_free, g_g...
#include <gtk/gtk.h>         // for GtkWidget, gtk_co...

#include "control/AudioController.h"                // for AudioController
#include "control/Control.h"                        // for Control
#include "control/LatexController.h"                // for LatexController
#include "control/NavigationHistory.h"
#include "control/ScrollHandler.h"                  // for ScrollHandler
#include "control/SearchControl.h"                  // for SearchControl
#include "control/Tool.h"                           // for Tool
#include "control/ToolEnums.h"                      // for DRAWING_TYPE_SPLINE
#include "control/ToolHandler.h"                    // for ToolHandler
#include "control/jobs/XournalScheduler.h"          // for XournalScheduler
#include "control/layer/LayerController.h"          // for LayerControl
#include "control/settings/Settings.h"              // for Settings
#include "control/tools/ArrowHandler.h"             // for ArrowHandler
#include "control/tools/CoordinateSystemHandler.h"  // for CoordinateSystemH...
#include "control/tools/EditSelection.h"            // for EditSelection
#include "control/tools/EllipseHandler.h"           // for EllipseHandler
#include "control/tools/EraseHandler.h"             // for EraseHandler
#include "control/tools/ImageHandler.h"             // for ImageHandler
#include "control/tools/ImageSizeSelection.h"       // for ImageSizeSelection
#include "control/tools/InputHandler.h"             // for InputHandler
#include "control/tools/LaserPointerHandler.h"      // for LaserPointerHandler
#include "control/tools/LinkHandler.h"              // for LinkHandler
#include "control/tools/PdfElemSelection.h"         // for PdfElemSelection
#include "control/tools/RectangleHandler.h"         // for RectangleHandler
#include "control/tools/RulerHandler.h"             // for RulerHandler
#include "control/tools/Selector.h"                 // for RectangularSelector
#include "control/tools/SplineHandler.h"            // for SplineHandler
#include "control/tools/StrokeHandler.h"            // for StrokeHandler
#include "control/tools/TextEditor.h"               // for TextEditor, TextE...
#include "control/tools/VerticalToolHandler.h"      // for VerticalToolHandler
#include "gui/FloatingToolbox.h"                    // for FloatingToolbox
#include "gui/FloatingHud.h"
#include "gui/MainWindow.h"                         // for MainWindow
#include "gui/PdfFloatingToolbox.h"                 // for PdfFloatingToolbox
#include "gui/SearchBar.h"                          // for SearchBar
#include "gui/translate/AcademicTranslatePopover.h"
#include "translate/TranslationEngine.h"
#include "translate/Win32DpapiSecret.h"
#include "view/DocumentView.h"
#include "view/background/BackgroundFlags.h"
#include "undo/StickyNoteUndoAction.h"
#include "undo/TextMarkupUndoAction.h"
#include "undo/UndoRedoHandler.h"
#include "gui/inputdevices/PositionInputData.h"     // for PositionInputData
#include "gui/scroll/ScrollHandling.h"              // for ScrollHandling
#include "model/Document.h"                         // for Document
#include "model/Element.h"                          // for Element, ELEMENT_...
#include "model/Layer.h"                            // for Layer, Layer::Index
#include "model/LinkDestination.h"                  // for LinkDestination
#include "model/PageRef.h"                          // for PageRef
#include "model/Stroke.h"                           // for Stroke
#include "model/TexImage.h"                         // for TexImage
#include "model/Text.h"                             // for Text
#include "model/XojPage.h"                          // for XojPage
#include "pdf/base/XojPdfAction.h"                  // for XojPdfAction
#include "pdf/base/XojPdfDocument.h"                // for XojPdfDocument
#include "pdf/base/XojPdfPage.h"                    // for XojPdfRectangle
#include "undo/DeleteUndoAction.h"                  // for DeleteUndoAction
#include "undo/InsertUndoAction.h"                  // for InsertUndoAction
#include "undo/MoveUndoAction.h"                    // for MoveUndoAction
#include "undo/TextBoxUndoAction.h"                 // for TextBoxUndoAction
#include "undo/UndoRedoHandler.h"                   // for UndoRedoHandler
#include "util/Assert.h"                            // for xoj_assert
#include "util/Color.h"                             // for rgb_to_GdkRGBA
#include "util/Range.h"                             // for Range
#include "util/Rectangle.h"                         // for Rectangle
#include "util/Util.h"                              // for npos
#include "util/XojMsgBox.h"                         // for XojMsgBox
#include "util/gtk4_helper.h"                       // for gtk_box_append
#include "util/i18n.h"                              // for _F, FC, FS, _
#include "util/raii/CLibrariesSPtr.h"               // for adopt
#include "util/safe_casts.h"                        // for ceil_cast, floor_cast, round_cast
#include "util/serdesstream.h"                      // for serdes_stream
#include "view/DebugShowRepaintBounds.h"            // for IF_DEBUG_REPAINT
#include "view/overlays/OverlayView.h"              // for OverlayView, Tool...
#include "view/overlays/PdfElementSelectionView.h"  // for PdfElementSelecti...
#include "view/overlays/SearchResultView.h"         // for SearchResultView
#include "view/overlays/SelectorView.h"             // for SelectionView
#include "view/overlays/TextEditionView.h"          // for TextEditionView

#include "PageViewFindObjectHelper.h"  // for SelectObject, Pla...
#include "RepaintHandler.h"            // for RepaintHandler
#include "XournalView.h"               // for XournalView
#include "XournalppCursor.h"           // for XournalppCursor
#include "filesystem.h"                // for path

class OverlayBase;

using std::string;
using xoj::util::Rectangle;

XojPageView::XojPageView(XournalView* xournal, const PageRef& page):
        page(page),
        xournal(xournal),
        settings(xournal->getControl()->getSettings()),
        eraser(std::make_unique<EraseHandler>(xournal->getControl()->getUndoRedoHandler(),
                                              xournal->getControl()->getDocument(), this->page,
                                              xournal->getControl()->getToolHandler(), this)),
        oldtext(nullptr) {
    this->registerToHandler(this->page);
}

XojPageView::~XojPageView() {
    this->unregisterFromHandler();

    this->xournal->getControl()->getScheduler()->removePage(this);

    this->overlayViews.clear();
    endText();
    deleteViewBuffer();  // Ensures the mutex is locked during the buffer's destruction
}

void XojPageView::addOverlayView(std::unique_ptr<xoj::view::OverlayView> overlay) {
    this->overlayViews.emplace_back(std::move(overlay));
}

void XojPageView::setIsVisible(bool visible) { this->visible = visible; }

void XojPageView::deleteViewBuffer() {
    std::lock_guard lock(this->drawingMutex);
    this->buffer.reset();
}

auto XojPageView::containsPoint(int x, int y, bool local) const -> bool {
    if (!local) {
        auto p = this->getPixelPosition();
        return p.x <= x && x <= p.x + this->getDisplayWidth() && p.y <= y && y <= p.y + this->getDisplayHeight();
    }


    return x >= 0 && y >= 0 && x <= this->getWidth() && y <= this->getHeight();
}

auto XojPageView::searchTextOnPage(const std::string& text, size_t index, size_t* occurrences,
                                   XojPdfRectangle* matchRect, bool caseSensitive) -> bool {
    if (!this->search) {
        if (text.empty()) {
            return true;
        }

        auto pNr = this->page->getPdfPageNr();
        XojPdfPageSPtr pdf = nullptr;
        if (pNr != npos) {
            Document* doc = xournal->getControl()->getDocument();

            doc->lock_shared();
            pdf = doc->getPdfPage(pNr);
            doc->unlock_shared();
        }
        this->search = std::make_unique<SearchControl>(page, pdf);
        this->overlayViews.emplace_back(std::make_unique<xoj::view::SearchResultView>(
                this->search.get(), this, settings->getSelectionColor(), settings->getActiveSelectionColor()));
    }

    bool found = this->search->search(text, index, occurrences, matchRect, caseSensitive);

    repaintPage();

    return found;
}

void XojPageView::endText() { this->textEditor.reset(); }

void XojPageView::endLink() { this->linkHandler.reset(); }

void XojPageView::startText(double x, double y) {
    this->xournal->endTextAllPages(this);
    this->xournal->getControl()->getSearchBar()->showSearchBar(false);

    if (this->textEditor != nullptr) {
        if (!this->textEditor->isEventInEditor(x, y)) {
            endText();
        } else {
            this->textEditor->mousePressed(x, y);
        }
    }

    if (this->textEditor == nullptr) {
        this->textEditor = std::make_unique<TextEditor>(xournal->getControl(), page, xournal->getWidget(), x, y);
        this->overlayViews.emplace_back(std::make_unique<xoj::view::TextEditionView>(this->textEditor.get(), this));
    }
}

void XojPageView::startLink() {
    this->xournal->endLinkAllPages(this);
    if (this->linkHandler == nullptr) {
        this->linkHandler = std::make_unique<LinkHandler>(xournal);
        this->overlayViews.emplace_back(this->linkHandler->createView(this));
    }
}

#ifndef NDEBUG
// used in xoj_assert()
[[maybe_unused]] static bool hasNoViewOf(const std::vector<std::unique_ptr<xoj::view::OverlayView>>& views,
                                         const OverlayBase* o) {
    return std::find_if(views.begin(), views.end(), [o](auto& v) { return v->isViewOf(o); }) == views.end();
}
#endif

static void eraseViewsOf(std::vector<std::unique_ptr<xoj::view::OverlayView>>& views, const OverlayBase* o) {
    views.erase(std::remove_if(views.begin(), views.end(), [o](auto& v) { return v->isViewOf(o); }), views.end());
    xoj_assert(hasNoViewOf(views, o));
}

auto XojPageView::addsToSelection(const PositionInputData& pos) const -> bool {
    const EditSelection* selection = xournal->getSelection();
    return pos.isShiftDown() && selection && selection->getSourcePage() == this->page;
}

void XojPageView::endSpline() {
    if (SplineHandler* h = dynamic_cast<SplineHandler*>(this->inputHandler.get()); h) {
        h->finalizeSpline();
        xoj_assert(hasNoViewOf(overlayViews, inputHandler.get()));
        this->inputHandler.reset();
    }
}

void XojPageView::deleteLaserPointerHandler() {
    xoj_assert(hasNoViewOf(overlayViews, laserPointer.get()));
    laserPointer.reset();
}

auto XojPageView::onButtonPressEvent(const PositionInputData& pos) -> bool {
    if (currentSequenceDeviceId) {
        // An input sequence is already under way from another device
        return false;
    }
    currentSequenceDeviceId = pos.deviceId;

    Control* control = xournal->getControl();

    if (!this->selected) {
        control->firePageSelected(this->page);
    }

    ToolHandler* h = control->getToolHandler();

    double x = pos.x;
    double y = pos.y;

    if (x < 0 || y < 0) {
        currentSequenceDeviceId.reset();
        return false;
    }

    double zoom = xournal->getZoom();
    x /= zoom;
    y /= zoom;

    // Tier 0: Alt+Left-Drag (or single-shot AI region capture mode) captures a composite snapshot
    // (PDF + highlights + visible handwriting layers) for multimodal AI Q&A.
    // Never hijack Alt away from explicit shape drawing, active selection transforms, or geometry tools.
    const bool aiCapture = this->xournal && this->xournal->getControl() && this->xournal->getControl()->getWindow() &&
                           this->xournal->getControl()->getWindow()->isAiRegionCaptureMode();
    const DrawingType curDt = h ? h->getDrawingType(SelectedTool::toolbar) : DRAWING_TYPE_DEFAULT;
    const bool isExplicitShapeMode = (curDt == DRAWING_TYPE_LINE || curDt == DRAWING_TYPE_RECTANGLE ||
                                      curDt == DRAWING_TYPE_ELLIPSE || curDt == DRAWING_TYPE_ARROW ||
                                      curDt == DRAWING_TYPE_DOUBLE_ARROW || curDt == DRAWING_TYPE_COORDINATE_SYSTEM ||
                                      curDt == DRAWING_TYPE_SPLINE);
    const bool altReservedForCad = isExplicitShapeMode || (this->xournal && this->xournal->getSelection() != nullptr) ||
                                   (this->xournal && this->xournal->getControl() &&
                                    this->xournal->getControl()->getGeometryTool() != nullptr);
    if (aiCapture || (pos.isAltDown() && !altReservedForCad)) {
        this->altVisionSelecting = true;
        this->altSelX1 = x;
        this->altSelY1 = y;
        this->altSelX2 = x;
        this->altSelY2 = y;
        repaintPage();
        return true;
    }

    // All-mode quick tap on margin AI sparkle anchors or sticky notes (no stray ink dots!)
    if (!pos.isShiftDown() && !hitTestStickyNoteId(x, y).empty()) {
        if (tryOpenStickyNoteAt(x, y)) {
            currentSequenceDeviceId.reset();
            return true;
        }
    }

    // Record press point whenever PDF selection tool is active (Reading mode or Handwriting Ctrl-temp-select).
    if (xoj::tool::isPdfSelectionTool(h->getToolType())) {
        this->readerPressPending = true;
        this->readerPressX = x;
        this->readerPressY = y;
    } else {
        this->readerPressPending = false;
    }

    XournalppCursor* cursor = xournal->getCursor();
    cursor->setMouseDown(true);

    // Notify FloatingHud so it dodges and becomes click-through when writing near bottom-right.
    if (auto* win = this->xournal->getControl() ? this->xournal->getControl()->getWindow() : nullptr) {
        if (auto* hud = win->getFloatingHud()) {
            const bool isDrawPress = (h->getToolType() == TOOL_PEN || h->getToolType() == TOOL_HIGHLIGHTER ||
                                      h->getToolType() == TOOL_ERASER);
            if (isDrawPress) {
                hud->notifyPenDown();
                GtkWidget* hudW = hud->getWidget();
                if (hudW && this->xournal->getWidget()) {
                    GtkWidget* parentOverlay = gtk_widget_get_parent(hudW);
                    if (parentOverlay) {
                        int ox = 0, oy = 0;
                        const auto pp = this->getPixelPosition();
                        const auto scroll = this->xournal->getScrollHandling()
                                                    ? this->xournal->getScrollHandling()->getPosition()
                                                    : xoj::util::Point<double>{0.0, 0.0};
                        const int px = static_cast<int>(pp.x + pos.x - scroll.x);
                        const int py = static_cast<int>(pp.y + pos.y - scroll.y);
                        if (gtk_widget_translate_coordinates(this->xournal->getWidget(), parentOverlay, px, py, &ox,
                                                             &oy)) {
                            hud->notifyPointerAt(ox, oy, true);
                        }
                    }
                }
            }
        }
    }

    // Block blind editing/vertical-spacing on hidden or locked layers
    const Layer* activeLayer = this->page->getSelectedLayer();
    const bool activeLayerBlocked =
            (!this->page->isLayerVisible(this->page->getSelectedLayerId()) || (activeLayer && activeLayer->isLocked()));
    auto notifyActiveLayerBlocked = [&]() {
        if (auto* win = this->xournal->getControl() ? this->xournal->getControl()->getWindow() : nullptr) {
            const bool isLock = activeLayer && activeLayer->isLocked() &&
                                this->page->isLayerVisible(this->page->getSelectedLayerId());
            win->showQuickToolToast(isLock ? "当前图层已锁定，请先解锁或切换图层" : "当前图层已隐藏，请先显示或切换图层",
                                    Color(0xFFF59E0BU), false);
        }
    };
    if ((h->getToolType() == TOOL_PEN || h->getToolType() == TOOL_HIGHLIGHTER || h->getToolType() == TOOL_ERASER ||
         h->getToolType() == TOOL_TEXT || h->getToolType() == TOOL_IMAGE || h->getToolType() == TOOL_LATEX ||
         h->getToolType() == TOOL_VERTICAL_SPACE) &&
        activeLayerBlocked) {
        notifyActiveLayerBlocked();
        currentSequenceDeviceId.reset();
        return true;
    }

    if (((h->getToolType() == TOOL_PEN || h->getToolType() == TOOL_HIGHLIGHTER) &&
         h->getDrawingType() != DRAWING_TYPE_SPLINE) ||
        (h->getToolType() == TOOL_ERASER && h->getEraserType() == ERASER_TYPE_WHITEOUT)) {

        if (this->inputHandler) {
            /**
             * Due to https://github.com/xournalpp/xournalpp/issues/4377
             * some devices under some configurations can start an action while another one has already started
             * This is a workaround to avoid mem leaks and segfaults
             * This `if` statement can probably be replaced by an `assert` once #4377 is fixed
             */
            g_warning("InputHandler already exists upon XojPageView::onButtonPressEvent. Deleting it (and its views)");
            eraseViewsOf(this->overlayViews, this->inputHandler.get());
            this->inputHandler.reset();
        }

        Control* control = this->xournal->getControl();
        if (MainWindow* mw = control->getWindow();
            mw && !mw->isReaderMode() && mw->getPdfToolbox() && !mw->getPdfToolbox()->isHidden()) {
            mw->getPdfToolbox()->userCancelSelection();
        }
        switch (h->getDrawingType()) {
            case DRAWING_TYPE_LINE:
                this->inputHandler = std::make_unique<RulerHandler>(control, getPage());
                break;
            case DRAWING_TYPE_RECTANGLE:
                this->inputHandler = std::make_unique<RectangleHandler>(control, getPage());
                break;
            case DRAWING_TYPE_ELLIPSE:
                this->inputHandler = std::make_unique<EllipseHandler>(control, getPage());
                break;
            case DRAWING_TYPE_ARROW:
                this->inputHandler = std::make_unique<ArrowHandler>(control, getPage(), false);
                break;
            case DRAWING_TYPE_DOUBLE_ARROW:
                this->inputHandler = std::make_unique<ArrowHandler>(control, getPage(), true);
                break;
            case DRAWING_TYPE_COORDINATE_SYSTEM:
                this->inputHandler = std::make_unique<CoordinateSystemHandler>(control, getPage());
                break;
            default:
                this->inputHandler = std::make_unique<StrokeHandler>(control, getPage());
        }
        this->inputHandler->onButtonPressEvent(pos, zoom);
        this->overlayViews.emplace_back(this->inputHandler->createView(this));

    } else if ((h->getToolType() == TOOL_PEN || h->getToolType() == TOOL_HIGHLIGHTER) &&
               h->getDrawingType() == DRAWING_TYPE_SPLINE) {
        if (!this->inputHandler) {
            this->inputHandler = std::make_unique<SplineHandler>(this->xournal->getControl(), getPage());
            this->inputHandler->onButtonPressEvent(pos, zoom);
            this->overlayViews.emplace_back(this->inputHandler->createView(this));
        } else {
            this->inputHandler->onButtonPressEvent(pos, zoom);
        }
    } else if (h->getToolType() == TOOL_ERASER) {
        if (MainWindow* mw = control->getWindow();
            mw && !mw->isReaderMode() && mw->getPdfToolbox() && !mw->getPdfToolbox()->isHidden()) {
            mw->getPdfToolbox()->userCancelSelection();
        }
        this->eraser->erase(x, y);
        this->inEraser = true;
    } else if (h->getToolType() == TOOL_LASER_POINTER_PEN || h->getToolType() == TOOL_LASER_POINTER_HIGHLIGHTER) {
        if (!this->laserPointer) {
            this->laserPointer = std::make_unique<LaserPointerHandler>(this, control, getPage());
            this->laserPointer->onButtonPressEvent(pos, zoom);
            this->overlayViews.emplace_back(this->laserPointer->createView(this));
        } else {
            this->laserPointer->onButtonPressEvent(pos, zoom);
        }
    } else if (h->getToolType() == TOOL_VERTICAL_SPACE) {
        if (this->verticalSpace) {
            control->getUndoRedoHandler()->addUndoAction(this->verticalSpace->finalize());
            this->verticalSpace.reset();
        }
        auto* zoomControl = this->getXournal()->getControl()->getZoomControl();
        this->verticalSpace = std::make_unique<VerticalToolHandler>(this->page, this->getXournal()->getControl(), y,
                                                                    pos.isControlDown());
        this->overlayViews.emplace_back(this->verticalSpace->createView(this, zoomControl, this->settings));
    } else if (h->getToolType() == TOOL_SELECT_RECT || h->getToolType() == TOOL_SELECT_REGION ||
               h->getToolType() == TOOL_SELECT_MULTILAYER_RECT || h->getToolType() == TOOL_SELECT_MULTILAYER_REGION ||
               h->getToolType() == TOOL_PLAY_OBJECT || h->getToolType() == TOOL_SELECT_OBJECT ||
               h->getToolType() == TOOL_SELECT_PDF_TEXT_LINEAR || h->getToolType() == TOOL_SELECT_PDF_TEXT_RECT) {
        if (h->getToolType() == TOOL_SELECT_RECT) {
            if (!selector) {
                this->selector = std::make_unique<RectangularSelector>(x, y);
                this->overlayViews.emplace_back(std::make_unique<xoj::view::SelectorView>(
                        this->selector.get(), this, this->settings->getSelectionColor()));
            } else {
                xoj_assert_message(
                        settings->getInputSystemTPCButtonEnabled(),
                        "the selection has already been created by a stylus button press while the stylus was "
                        "hovering!");
            }
        } else if (h->getToolType() == TOOL_SELECT_REGION) {
            if (!selector) {
                this->selector = std::make_unique<LassoSelector>(x, y);
                this->overlayViews.emplace_back(std::make_unique<xoj::view::SelectorView>(
                        this->selector.get(), this, this->settings->getSelectionColor()));
            } else {
                xoj_assert_message(
                        settings->getInputSystemTPCButtonEnabled(),
                        "the selection has already been created by a stylus button press while the stylus was "
                        "hovering!");
            }
        } else if (h->getToolType() == TOOL_SELECT_MULTILAYER_RECT) {
            if (!selector) {
                this->selector = std::make_unique<RectangularSelector>(x, y, /*multiLayer*/ true);
                this->overlayViews.emplace_back(std::make_unique<xoj::view::SelectorView>(
                        this->selector.get(), this, this->settings->getSelectionColor()));
            } else {
                xoj_assert_message(
                        settings->getInputSystemTPCButtonEnabled(),
                        "the selection has already been created by a stylus button press while the stylus was "
                        "hovering!");
            }
        } else if (h->getToolType() == TOOL_SELECT_MULTILAYER_REGION) {
            if (!selector) {
                this->selector = std::make_unique<LassoSelector>(x, y, /*multiLayer*/ true);
                this->overlayViews.emplace_back(std::make_unique<xoj::view::SelectorView>(
                        this->selector.get(), this, this->settings->getSelectionColor()));
            } else {
                xoj_assert_message(
                        settings->getInputSystemTPCButtonEnabled(),
                        "the selection has already been created by a stylus button press while the stylus was "
                        "hovering!");
            }
        } else if (h->getToolType() == TOOL_SELECT_PDF_TEXT_LINEAR || h->getToolType() == TOOL_SELECT_PDF_TEXT_RECT) {
            // so if we selected something && the pdf selection toolbox is hidden && we hit within the selection
            // we could call the pdf floating toolbox again
            auto* pdfToolbox = control->getWindow()->getPdfToolbox();

            if (pdfToolbox->hasSelection()) {
                bool isPdfToolboxHidden = pdfToolbox->isHidden();
                bool keepOldSelection = isPdfToolboxHidden && pdfToolbox->getSelection()->contains(x, y);
                if (!keepOldSelection) {
                    pdfToolbox->userCancelSelection();
                    repaintPage();
                } else {
                    showPdfToolbox(pos);
                }
            }

            if (this->page->getPdfPageNr() != npos && !pdfToolbox->hasSelection()) {
                pdfToolbox->selectionStyle = PdfElemSelection::selectionStyleForToolType(h->getToolType());
                auto sel = pdfToolbox->newSelection(x, y);
                this->overlayViews.emplace_back(
                        std::make_unique<xoj::view::PdfElementSelectionView>(sel, this, settings->getSelectionColor()));
            }
        } else if (h->getToolType() == TOOL_SELECT_OBJECT) {
            SelectObject select(this);
            if (addsToSelection(pos)) {
                select.atAggregate(x, y);
            } else {
                select.at(x, y);
            }
        } else if (h->getToolType() == TOOL_PLAY_OBJECT) {
            PlayObject play(this);
            play.at(x, y);
            if (play.playbackStatus) {
                auto& status = *play.playbackStatus;
                if (!status.success) {
                    string message = FS(_F("Unable to play audio recording {1}") % status.filename.u8string());
                    XojMsgBox::showErrorToUser(this->xournal->getControl()->getGtkWindow(), message);
                }
            }
        }
    } else if (h->getToolType() == TOOL_TEXT) {
        startText(x, y);
    } else if (h->getToolType() == TOOL_LATEX) {
        /* The latex dialog will be opened only at the onButtonReleaseEvent. */
        this->inLatex = true;
    } else if (h->getToolType() == TOOL_IMAGE) {
        // start selecting the size for the image
        this->imageSizeSelection = std::make_unique<ImageSizeSelection>(x, y);
        this->overlayViews.emplace_back(std::make_unique<xoj::view::ImageSizeSelectionView>(
                this->imageSizeSelection.get(), this, settings->getSelectionColor()));
    }

    this->onButtonClickEvent(pos);

    return true;
}

auto XojPageView::onButtonClickEvent(const PositionInputData& pos) -> bool {
    Control* control = xournal->getControl();
    double x = pos.x;
    double y = pos.y;

    if (x < 0 || y < 0) {
        currentSequenceDeviceId.reset();
        return false;
    }

    ToolHandler* h = control->getToolHandler();

    if (h->getToolType() == TOOL_FLOATING_TOOLBOX) {
        this->showFloatingToolbox(pos);
    }

    return true;
}

auto XojPageView::onButtonDoublePressEvent(const PositionInputData& pos) -> bool {
    // This method assumes that it is called after onButtonPressEvent but before
    // onButtonReleaseEvent
    double zoom = this->xournal->getZoom();
    double x = pos.x / zoom;
    double y = pos.y / zoom;
    if (x < 0 || y < 0) {
        currentSequenceDeviceId.reset();
        return false;
    }

    ToolHandler* toolHandler = this->xournal->getControl()->getToolHandler();
    ToolType toolType = toolHandler->getToolType();
    DrawingType drawingType = toolHandler->getDrawingType();

    EditSelection* selection = xournal->getSelection();
    bool hasNoModifiers = !pos.isShiftDown() && !pos.isControlDown();

    if (hasNoModifiers && selection != nullptr) {
        // Find a selected object under the cursor, if possible. The selection doesn't change the
        // element coordinates until it is finalized, so we need to use position relative to the
        // original coordinates of the selection.
        double origx = x - (selection->getXOnView() - selection->getOriginalXOnView());
        double origy = y - (selection->getYOnView() - selection->getOriginalYOnView());
        auto elems = selection->getElementsView();
        auto it = std::find_if(elems.begin(), elems.end(), [&](const Element* elem) {
            return elem->intersectsArea(origx - 5, origy - 5, 5, 5) && elem->distanceTo(x, y) < 5;
        });
        if (it != elems.end()) {
            // Enter editing mode on the selected object
            const Element* object = *it;
            ElementType elemType = object->getType();
            if (elemType == ELEMENT_TEXT) {
                this->xournal->clearSelection();
                toolHandler->selectTool(TOOL_TEXT);
                toolHandler->fireToolChanged();
                // Simulate a button press; there's too many things that we
                // could forget to do if we manually call startText
                this->onButtonPressEvent(pos);
            } else if (elemType == ELEMENT_TEXIMAGE) {
                // Open latex dialog... but only after the buttonReleaseEvent
                this->inLatexDoubleClick = true;
                // Make sure the buttonReleaseEvent corresponding to this device gets processed
                currentSequenceDeviceId = pos.deviceId;
            } else if (elemType == ELEMENT_LINK) {
                this->startEditingOnButtonRelease = true;
            }
        }
    } else if (toolType == TOOL_TEXT) {
        const Layer* activeLayer = this->page->getSelectedLayer();
        if (!this->page->isLayerVisible(this->page->getSelectedLayerId()) || (activeLayer && activeLayer->isLocked())) {
            if (auto* win = this->xournal->getControl() ? this->xournal->getControl()->getWindow() : nullptr) {
                const bool isLock = activeLayer && activeLayer->isLocked() &&
                                    this->page->isLayerVisible(this->page->getSelectedLayerId());
                win->showQuickToolToast(
                        isLock ? "当前图层已锁定，请先解锁或切换图层" : "当前图层已隐藏，请先显示或切换图层",
                        Color(0xFFF59E0BU), false);
            }
            return true;
        }
        this->startText(x, y);
        this->textEditor->selectAtCursor(TextEditor::SelectType::WORD);
    } else if (toolType == TOOL_SELECT_PDF_TEXT_LINEAR || toolType == TOOL_SELECT_PDF_TEXT_RECT) {
        auto* pdfToolbox = this->xournal->getControl()->getWindow()->getPdfToolbox();
        if (auto* selection = pdfToolbox->getSelection()) {
            pdfToolbox->selectionStyle = XojPdfPageSelectionStyle::Word;
            selection->currentPos(x, y, pdfToolbox->selectionStyle);
        }
    } else if (drawingType == DRAWING_TYPE_SPLINE) {
        if (this->inputHandler) {
            this->inputHandler->onButtonDoublePressEvent(pos, zoom);
            xoj_assert(hasNoViewOf(overlayViews, inputHandler.get()));
            this->inputHandler.reset();
        }
    } else if (toolType == TOOL_LINK) {
        this->startEditingOnButtonRelease = true;
    }

    return true;
}

auto XojPageView::onButtonTriplePressEvent(const PositionInputData& pos) -> bool {
    // This method assumes that it is called after onButtonDoubleEvent but before
    // onButtonReleaseEvent
    double zoom = this->xournal->getZoom();
    double x = pos.x / zoom;
    double y = pos.y / zoom;
    if (x < 0 || y < 0) {
        currentSequenceDeviceId.reset();
        return false;
    }

    ToolHandler* toolHandler = this->xournal->getControl()->getToolHandler();
    ToolType toolType = toolHandler->getToolType();

    if (toolType == TOOL_TEXT) {
        const Layer* activeLayer = this->page->getSelectedLayer();
        if (!this->page->isLayerVisible(this->page->getSelectedLayerId()) || (activeLayer && activeLayer->isLocked())) {
            if (auto* win = this->xournal->getControl() ? this->xournal->getControl()->getWindow() : nullptr) {
                const bool isLock = activeLayer && activeLayer->isLocked() &&
                                    this->page->isLayerVisible(this->page->getSelectedLayerId());
                win->showQuickToolToast(
                        isLock ? "当前图层已锁定，请先解锁或切换图层" : "当前图层已隐藏，请先显示或切换图层",
                        Color(0xFFF59E0BU), false);
            }
            return true;
        }
        this->startText(x, y);
        this->textEditor->selectAtCursor(TextEditor::SelectType::PARAGRAPH);
    } else if (toolType == TOOL_SELECT_PDF_TEXT_LINEAR || toolType == TOOL_SELECT_PDF_TEXT_RECT) {
        auto* pdfToolbox = this->xournal->getControl()->getWindow()->getPdfToolbox();
        if (auto* selection = pdfToolbox->getSelection()) {
            pdfToolbox->selectionStyle = XojPdfPageSelectionStyle::Line;
            selection->currentPos(x, y, pdfToolbox->selectionStyle);
        }
    }
    return true;
}

auto XojPageView::onMotionNotifyEvent(const PositionInputData& pos) -> bool {
    if (currentSequenceDeviceId && currentSequenceDeviceId != pos.deviceId) {
        // This motion event is not from the device which started the sequence: reject it
        return false;
    }

    double zoom = xournal->getZoom();
    double x = pos.x / zoom;
    double y = pos.y / zoom;

    if (this->altVisionSelecting) {
        this->altSelX2 = x;
        this->altSelY2 = y;
        repaintPage();
        return true;
    }

    // Track hover over margin AI sparkle anchors / sticky notes to reveal soft guide box + Bezier link
    if (!this->inputHandler && !this->selector && !this->inEraser) {
        const std::string hovId = hitTestStickyNoteId(x, y);
        if (hovId != this->hoveredStickyNoteId) {
            this->hoveredStickyNoteId = hovId;
            repaintPage();
        }
    }

    ToolHandler* h = xournal->getControl()->getToolHandler();
    auto* pdfToolbox = this->xournal->getControl()->getWindow()->getPdfToolbox();

    if (this->inputHandler || this->inEraser) {
        if (auto* win = this->xournal->getControl() ? this->xournal->getControl()->getWindow() : nullptr) {
            if (auto* hud = win->getFloatingHud()) {
                GtkWidget* hudW = hud->getWidget();
                if (hudW && this->xournal->getWidget()) {
                    GtkWidget* parentOverlay = gtk_widget_get_parent(hudW);
                    if (parentOverlay) {
                        int ox = 0, oy = 0;
                        const auto pp = this->getPixelPosition();
                        const auto scroll = this->xournal->getScrollHandling()
                                                    ? this->xournal->getScrollHandling()->getPosition()
                                                    : xoj::util::Point<double>{0.0, 0.0};
                        const int px = static_cast<int>(pp.x + pos.x - scroll.x);
                        const int py = static_cast<int>(pp.y + pos.y - scroll.y);
                        if (gtk_widget_translate_coordinates(this->xournal->getWidget(), parentOverlay, px, py, &ox,
                                                             &oy)) {
                            hud->notifyPointerAt(ox, oy, true);
                        }
                    }
                }
            }
        }
    }

    if (this->inputHandler && this->inputHandler->onMotionNotifyEvent(pos, zoom)) {
        // input handler used this event
    } else if (this->imageSizeSelection) {
        this->imageSizeSelection->updatePosition(x, y);
    } else if (this->selector) {
        this->selector->currentPos(x, y);
    } else if (auto* selection = pdfToolbox->getSelection(); selection && !selection->isFinalized()) {
        selection->currentPos(x, y, pdfToolbox->selectionStyle);
    } else if (this->verticalSpace) {
        this->verticalSpace->currentPos(x, y);
    } else if (this->textEditor) {
        XournalppCursor* cursor = getXournal()->getCursor();
        cursor->setInvisible(false);

        this->textEditor->mouseMoved(x, y);
    } else if (this->laserPointer && this->laserPointer->onMotionNotifyEvent(pos, zoom)) {
        // used this event
    } else if (h->getToolType() == TOOL_ERASER && h->getEraserType() != ERASER_TYPE_WHITEOUT && this->inEraser) {
        this->eraser->erase(x, y);
    } else if (h->getActiveTool()->getToolType() == TOOL_LINK) {
        startLink();
        this->linkHandler->highlight(this->getPage(), round_cast<int>(x), round_cast<int>(y), this);
    }

    return false;
}

void XojPageView::onSequenceCancelEvent(DeviceId deviceId) {
    if (currentSequenceDeviceId != deviceId) {
        // This motion event is not from the device which started the sequence: reject it
        return;
    }
    currentSequenceDeviceId.reset();

    if (this->inputHandler) {
        this->inputHandler->onSequenceCancelEvent();

        if (auto* h = dynamic_cast<SplineHandler*>(this->inputHandler.get()); h) {
            // SplineHandler can survive a sequence cancellation
            if (!h->getStroke()) {
                xoj_assert(hasNoViewOf(overlayViews, inputHandler.get()));
                this->inputHandler.reset();
            }
        } else {
            xoj_assert(hasNoViewOf(overlayViews, inputHandler.get()));
            this->inputHandler.reset();
        }
    } else if (this->laserPointer) {
        this->laserPointer->onSequenceCancelEvent();
    }
}

void XojPageView::onTapEvent(const PositionInputData& pos) {
    if (this->inputHandler) {
        /*
         * We only want tap events to trigger special actions if no tool is currently under use
         * (e.g. a spline is currently under edition)
         * Feed the event to the InputHandler as a click
         */
        const double zoom = getZoom();
        this->inputHandler->onButtonPressEvent(pos, zoom);
        this->inputHandler->onButtonReleaseEvent(pos, zoom);
        if (!this->inputHandler->getStroke()) {
            // The InputHandler finalized its edition
            xoj_assert(hasNoViewOf(overlayViews, inputHandler.get()));
            this->inputHandler.reset();
        }
        return;
    }

    auto* settings = xournal->getControl()->getSettings();
    bool doAction = settings->getDoActionOnStrokeFiltered();
    if (settings->getTrySelectOnStrokeFiltered()) {
        double zoom = xournal->getZoom();
        SelectObject select(this);
        if (addsToSelection(pos)) {
            if (select.atAggregate(pos.x / zoom, pos.y / zoom)) {
                doAction = false;  // selection made.. no action.
            }
        } else {
            if (select.at(pos.x / zoom, pos.y / zoom)) {
                doAction = false;  // selection made.. no action.
            }
        }
    }

    if (doAction)  // pop up a menu
    {
        this->showFloatingToolbox(pos);
    }
}

auto XojPageView::showPdfToolbox(const PositionInputData& pos) -> void {
    // Convert to the widget-coordinate system
    auto p = xoj::util::Point{pos.x, pos.y} - this->xournal->getScrollHandling()->getPosition();
    auto q = xoj::util::Point{round_cast<int>(p.x), round_cast<int>(p.y)} + this->getPixelPosition();

    this->getXournal()->getControl()->getWindow()->getPdfToolbox()->show(q.x, q.y);
}

void XojPageView::deleteView(xoj::view::OverlayView* view) {
    auto it = std::find_if(this->overlayViews.begin(), this->overlayViews.end(),
                           [view](const auto& v) { return view == v.get(); });
    if (it != this->overlayViews.end()) {
        this->overlayViews.erase(it);
    }
}

auto XojPageView::onButtonReleaseEvent(const PositionInputData& pos) -> bool {
    double zoom = xournal->getZoom();
    auto x = round_cast<int>(pos.x / zoom);
    auto y = round_cast<int>(pos.y / zoom);

    if (this->startEditingOnButtonRelease) {
        this->startEditingOnButtonRelease = false;
        if (this->xournal->getSelection()) {
            this->xournal->clearSelection();
            ToolHandler* h = this->xournal->getControl()->getToolHandler();
            h->selectTool(TOOL_LINK);
            h->fireToolChanged();
        }
        startLink();
        this->linkHandler->startEditing(this->getPage(), x, y);
    }

    if (currentSequenceDeviceId != pos.deviceId) {
        // This event is not from the device which started the sequence: reject it
        return false;
    }
    currentSequenceDeviceId.reset();

    Control* control = xournal->getControl();
    if (control && control->getWindow() && control->getWindow()->getFloatingHud()) {
        control->getWindow()->getFloatingHud()->notifyPenUp();
    }

    // Finish Alt+Drag vision capture (2.5x Cairo PNG rasterization -> VLM translation popover)
    if (this->altVisionSelecting) {
        this->altVisionSelecting = false;
        const double rx1 = std::min(this->altSelX1, this->altSelX2);
        const double ry1 = std::min(this->altSelY1, this->altSelY2);
        const double rx2 = std::max(this->altSelX1, this->altSelX2);
        const double ry2 = std::max(this->altSelY1, this->altSelY2);
        repaintPage();
        bool wantAutoOcr = false;
        MainWindow* mwCapture = control->getWindow();
        if ((rx2 - rx1) < 12.0 || (ry2 - ry1) < 12.0) {
            if (mwCapture && mwCapture->isAiRegionCaptureMode()) {
                mwCapture->showQuickToolToast("框选区域过小，请重新拖动", Color{0xFFF59E0BU}, false);
            }
            return true;
        }
        if (mwCapture && mwCapture->isAiRegionCaptureMode()) {
            wantAutoOcr = mwCapture->isOcrRegionCaptureMode();
            mwCapture->cancelAiRegionCaptureMode();
        }
        Document* doc = control->getDocument();
        const size_t pdfPageNr = this->page->getPdfPageNr();
        const XojPdfRectangle rect{rx1, ry1, rx2, ry2};
        const double selW = rx2 - rx1;
        const double selH = ry2 - ry1;
        size_t pageIdx = 0;
        std::string fallbackText;
        std::string b64;
        {
            std::shared_lock<Document> docLock(*doc);
            auto pdfPg = (pdfPageNr != npos) ? doc->getPdfPage(pdfPageNr) : nullptr;
            pageIdx = doc->indexOf(this->page);
            fallbackText = pdfPg ? pdfPg->selectText(rect, XojPdfPageSelectionStyle::Area) : std::string();

            bool hasOverlappingAnnotations = false;
            if (wantAutoOcr) {
                for (const Layer* layer: this->page->getLayersView()) {
                    if (!layer || !layer->isVisible()) continue;
                    for (const auto& el: layer->getElementsView()) {
                        if (el && el->intersectsArea(rx1, ry1, selW, selH)) {
                            hasOverlappingAnnotations = true;
                            break;
                        }
                    }
                    if (hasOverlappingAnnotations) break;
                }
            }

            auto hasNonWs = [](const std::string& str) {
                for (unsigned char ch: str) {
                    if (ch > ' ') return true;
                }
                return false;
            };
            // Pure PDF text selection with zero overlapping handwriting/images extracts instantly locally (0 ms);
            // user can still click "云端重识" inside the OCR card if embedded math text is garbled.
            const bool skipImageCapture = wantAutoOcr && hasNonWs(fallbackText) && !hasOverlappingAnnotations;

            if (!skipImageCapture) {
                const double maxDim = std::max({selW, selH, 1.0});
                const double maxPx = wantAutoOcr ? 1280.0 : 1600.0;
                const double effScale = std::min(wantAutoOcr ? 2.0 : 2.5, maxPx / maxDim);
                const int imgW = std::clamp(static_cast<int>(std::ceil(selW * effScale)), 24, static_cast<int>(maxPx));
                const int imgH = std::clamp(static_cast<int>(std::ceil(selH * effScale)), 24, static_cast<int>(maxPx));
                cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, imgW, imgH);
                std::string pngBytes;
                if (cairo_surface_status(surf) == CAIRO_STATUS_SUCCESS) {
                    cairo_t* cr = cairo_create(surf);
                    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
                    cairo_paint(cr);
                    cairo_save(cr);
                    cairo_scale(cr, effScale, effScale);
                    cairo_translate(cr, -rx1, -ry1);
                    cairo_rectangle(cr, rx1, ry1, selW, selH);
                    cairo_clip(cr);
                    if (pdfPg) {
                        pdfPg->render(cr);
                    }
                    DocumentView localView;
                    xoj::view::BackgroundFlags noPdf = {xoj::view::HIDE_PDF_BACKGROUND,
                                                        xoj::view::SHOW_IMAGE_BACKGROUND,
                                                        xoj::view::SHOW_RULING_BACKGROUND,
                                                        xoj::view::DONT_FORCE_BACKGROUND_COLOR,
                                                        xoj::view::USE_DOCUMENT_VISIBILITY};
                    localView.drawPage(this->page, cr, true, noPdf);
                    cairo_restore(cr);
                    cairo_destroy(cr);

                    cairo_surface_write_to_png_stream(
                            surf,
                            +[](void* closure, const unsigned char* data, unsigned int length) -> cairo_status_t {
                                static_cast<std::string*>(closure)->append(reinterpret_cast<const char*>(data), length);
                                return CAIRO_STATUS_SUCCESS;
                            },
                            &pngBytes);
                }
                cairo_surface_destroy(surf);
                if (!pngBytes.empty()) {
                    b64 = TranslateCrypto::base64Encode(pngBytes);
                }
            }
        }

        if (auto* mw = control->getWindow()) {
            if (auto* pop = mw->getTranslatePopover()) {
                auto p = xoj::util::Point{pos.x, pos.y} - this->xournal->getScrollHandling()->getPosition();
                auto q = xoj::util::Point{round_cast<int>(p.x), round_cast<int>(p.y)} + this->getPixelPosition();
                pop->showVisionSelection(pageIdx, pdfPageNr, b64, fallbackText, rect, q.x, q.y, false, wantAutoOcr);
            }
        }
        return true;
    }

    if (this->inputHandler) {
        double zoom = xournal->getZoom();
        this->inputHandler->onButtonReleaseEvent(pos, zoom);

        ToolHandler* h = control->getToolHandler();
        bool isDrawingTypeSpline = h->getDrawingType() == DRAWING_TYPE_SPLINE;
        if (!isDrawingTypeSpline || !this->inputHandler->getStroke()) {  // The Spline Tool finalizes drawing manually
            xoj_assert(hasNoViewOf(overlayViews, inputHandler.get()));
            this->inputHandler.reset();
        }
    } else if (auto tt = control->getToolHandler()->getToolType();
               this->laserPointer && (tt == TOOL_LASER_POINTER_PEN || tt == TOOL_LASER_POINTER_HIGHLIGHTER)) {
        this->laserPointer->onButtonReleaseEvent(pos, xournal->getZoom());
    } else if (control->getToolHandler()->getToolType() == TOOL_LINK) {
        startLink();
        this->linkHandler->select(this->getPage(), x, y, pos.isControlDown(), this);
    }

    if (this->inEraser) {
        this->inEraser = false;
        Document* doc = this->xournal->getControl()->getDocument();
        doc->lock();
        this->eraser->finalize();
        doc->unlock();
        MainWindow* win = this->xournal->getControl()->getWindow();
        if (this->settings && this->settings->isEraserAutoSwitchBack()) {
            if (win && win->isReaderMode()) {
                if (win->getSmartInkToolType() == TOOL_ERASER) {
                    ToolType back = win->getLastSmartInkDrawTool();
                    if (back != TOOL_PEN && back != TOOL_HIGHLIGHTER) {
                        back = TOOL_PEN;
                    }
                    win->setSmartInkToolType(back);
                }
            } else {
                ToolHandler* th = this->xournal->getControl()->getToolHandler();
                if (th && th->getToolbarToolType() == TOOL_ERASER) {
                    ToolType back = th->getLastWritingToolType();
                    if (!ToolHandler::isHandwritingOrDrawingTool(back) || back == TOOL_ERASER) {
                        back = TOOL_PEN;
                    }
                    th->selectTool(back);
                    th->fireToolChanged();
                    if (win) {
                        win->syncToolbarForToolState(true);
                    }
                    if (this->xournal->getCursor()) {
                        this->xournal->getCursor()->updateCursor();
                    }
                }
            }
        }
    }
    if (this->inLatex) {
        this->inLatex = false;
        const double zoom = xournal->getZoom();
        LatexController::insertLatex(this->page, control, pos.x / zoom, pos.y / zoom);
    }
    if (this->inLatexDoubleClick) {
        this->inLatexDoubleClick = false;
        this->xournal->clearSelection();
        const double zoom = xournal->getZoom();
        ToolHandler* toolHandler = this->xournal->getControl()->getToolHandler();
        toolHandler->selectTool(TOOL_LATEX);
        toolHandler->fireToolChanged();
        LatexController::insertLatex(this->page, this->xournal->getControl(), pos.x / zoom, pos.y / zoom);
    }

    if (this->verticalSpace) {
        control->getUndoRedoHandler()->addUndoAction(this->verticalSpace->finalize());
        this->verticalSpace.reset();
    }

    auto* pdfToolbox = control->getWindow()->getPdfToolbox();
    bool madeTextSelection = false;
    if (auto* selection = pdfToolbox->getSelection()) {
        if (!selection->isFinalized() && selection->finalizeSelectionAndRepaint(pdfToolbox->selectionStyle)) {
            madeTextSelection = !selection->getSelectedText().empty();
            if (madeTextSelection) {
                const auto& tcfg = control->getSettings()->getTranslateConfig();
                // Suppress automatic translation on selection for local_acp to avoid bursting CLI account rate limits.
                const bool suppressAutoCli = (tcfg.provider == "local_acp");
                if (!suppressAutoCli && tcfg.autoTranslateOnSelect && control->getWindow()->isReaderMode()) {
                    pdfToolbox->hide();
                    auto p = xoj::util::Point{pos.x, pos.y} - this->xournal->getScrollHandling()->getPosition();
                    auto q = xoj::util::Point{round_cast<int>(p.x), round_cast<int>(p.y)} + this->getPixelPosition();
                    pdfToolbox->setPosition(q.x, q.y);
                    pdfToolbox->triggerTranslate(/*hideToolbox=*/true);
                } else {
                    showPdfToolbox(pos);
                }
            }
        }
    }

    const bool wasReaderClick = this->readerPressPending &&
                                std::hypot((pos.x / xournal->getZoom()) - this->readerPressX,
                                           (pos.y / xournal->getZoom()) - this->readerPressY) < 6.0;
    this->readerPressPending = false;

    if (wasReaderClick && !madeTextSelection) {
        const double px = pos.x / xournal->getZoom();
        const double py = pos.y / xournal->getZoom();
        if (control->getWindow()->isReaderMode()) {
            if (tryOpenStickyNoteAt(px, py)) {
                pdfToolbox->userCancelSelection();
                return true;
            }
            if (tryDirectJumpLinkAt(px, py)) {
                pdfToolbox->userCancelSelection();
                return true;
            }
            if (tryOpenTextMarkupAt(px, py)) {
                pdfToolbox->userCancelSelection();
                return true;
            }
        } else if (pos.isControlDown()) {
            if (tryDirectJumpLinkAt(px, py) || tryOpenStickyNoteAt(px, py)) {
                pdfToolbox->userCancelSelection();
                return true;
            }
        }
    }

    ToolType toolType = control->getToolHandler()->getActiveTool()->getToolType();
    if (xoj::tool::isPdfSelectionTool(toolType) && !madeTextSelection) {
        const double zoom = xournal->getZoom();
        if (this->getPage()->getPdfPageNr() != npos) {
            if (control->getWindow()->isReaderMode() || pos.isControlDown()) {
                tryDirectJumpLinkAt(pos.x / zoom, pos.y / zoom);
            }
        }
    }

    if (this->selector) {
        const bool aggregate = addsToSelection(pos);
        size_t layerOfFinalizedSel = this->selector->finalize(this->page, aggregate, control->getDocument());

        if (layerOfFinalizedSel) {
            xournal->setSelection([&]() {
                if (aggregate) {
                    // Aggregate selection
                    auto sel = selector->releaseElements();
                    return SelectionFactory::addElementsFromActiveLayer(control, xournal->getSelection(), sel);
                } else {
                    // if selection->multiLayer == true, the selected objects might be on another layer
                    xournal->getControl()->getLayerController()->switchToLay(layerOfFinalizedSel);
                    return SelectionFactory::createFromElementsOnActiveLayer(control, page, this,
                                                                             selector->releaseElements());
                }
            }()
                                          .release());
        } else if (const double zoom = xournal->getZoom(); selector->userTapped(zoom)) {
            if (aggregate) {
                SelectObject(this).atAggregate(pos.x / zoom, pos.y / zoom);
            } else {
                SelectObject(this).at(pos.x / zoom, pos.y / zoom, this->selector->isMultiLayerSelection());
            }
        }
        this->selector.reset();
    } else if (this->textEditor) {
        this->textEditor->mouseReleased();
    }

    if (this->imageSizeSelection) {
        // size for image has been selected, now the image can be added
        auto spaceForImage = this->imageSizeSelection->getSelectedSpace();
        ImageHandler imgHandler(control);
        imgHandler.insertImageWithSize(this->page, spaceForImage);

        imageSizeSelection->finalize();
        this->imageSizeSelection.reset();
    }

    return false;
}

auto XojPageView::onKeyPressEvent(const KeyEvent& event) -> bool {
    if (this->textEditor) {
        if (this->textEditor->onKeyPressEvent(event)) {
            return true;
        }
    } else if (this->inputHandler) {
        if (this->inputHandler->onKeyPressEvent(event)) {
            return true;
        }
    } else if (this->verticalSpace) {
        if (this->verticalSpace->onKeyPressEvent(event)) {
            return true;
        }
    }

    // Esc leaves text edition
    if (event.keyval == GDK_KEY_Escape) {
        if (this->textEditor) {
            endText();
            return true;
        }

        return false;
    }

    return false;
}

auto XojPageView::onKeyReleaseEvent(const KeyEvent& event) -> bool {
    if (this->textEditor && this->textEditor->onKeyReleaseEvent(event)) {
        return true;
    }

    if (this->inputHandler && this->inputHandler->onKeyReleaseEvent(event)) {
        DrawingType drawingType = this->xournal->getControl()->getToolHandler()->getDrawingType();
        if (drawingType == DRAWING_TYPE_SPLINE) {  // Spline drawing has been finalized
            if (this->inputHandler) {
                xoj_assert(hasNoViewOf(overlayViews, inputHandler.get()));
                this->inputHandler.reset();
            }
        }

        return true;
    }

    if (this->verticalSpace && this->verticalSpace->onKeyReleaseEvent(event)) {
        return true;
    }

    return false;
}

void XojPageView::rerenderPage(bool sizeChanged) {
    this->rerenderComplete = true;
    this->sizeChanged = sizeChanged;
    this->xournal->getControl()->getScheduler()->addRerenderPage(this, JOB_PRIORITY_URGENT);
}

void XojPageView::requestPreloadRender() {
    this->rerenderComplete = true;
    this->xournal->getControl()->getScheduler()->addRerenderPage(this, JOB_PRIORITY_LOW);
}

void XojPageView::repaintPage() const { xournal->getRepaintHandler()->repaintPage(this); }

void XojPageView::repaintArea(double x1, double y1, double x2, double y2) const {
    double zoom = xournal->getZoom();
    xournal->getRepaintHandler()->repaintPageArea(this, floor_cast<int>(x1 * zoom), floor_cast<int>(y1 * zoom),
                                                  ceil_cast<int>(x2 * zoom), ceil_cast<int>(y2 * zoom));
}

void XojPageView::flagDirtyRegion(const Range& rg) const { repaintArea(rg.minX, rg.minY, rg.maxX, rg.maxY); }

void XojPageView::drawAndDeleteToolView(xoj::view::ToolView* v, const Range& rg) {
    const Layer::Index selLayerId = this->page->getSelectedLayerId();
    const Layer* selLayer = this->page->getSelectedLayer();
    const bool activeLayerOpaque = !selLayer || selLayer->getOpacity() >= 0.999;
    const bool activeLayerVisible = this->page->isLayerVisible(selLayerId);
    if (activeLayerVisible && activeLayerOpaque &&
        (v->isViewOf(this->inputHandler.get()) || v->isViewOf(this->verticalSpace.get()) ||
         v->isViewOf(this->textEditor.get()))) {
        // Draw the inputHandler's view onto the page buffer only when the active layer is visible.
        std::lock_guard lock(this->drawingMutex);
        if (auto cr = buffer.get(); cr) {
            v->drawWithoutDrawingAids(cr);
        } else {
            rerenderPage();
        }
    }
    this->deleteOverlayView(v, rg);
}

void XojPageView::deleteOverlayView(xoj::view::OverlayView* v, const Range& rg) {
    this->deleteView(v);
    if (!rg.empty()) {
        xoj_assert(rg.isValid());
        this->flagDirtyRegion(rg);
    }
}

double XojPageView::getZoom() const { return xournal->getZoom(); }

ZoomControl* XojPageView::getZoomControl() const { return this->getXournal()->getControl()->getZoomControl(); }

Range XojPageView::getVisiblePart() const {
    std::unique_ptr<xoj::util::Rectangle<double>> rect(xournal->getVisibleRect(this));
    if (rect) {
        return Range(*rect);
    }
    return Range();  // empty range
}

double XojPageView::getWidth() const { return page->getWidth(); }

double XojPageView::getHeight() const { return page->getHeight(); }

cairo_operator_t XojPageView::getHighlighterOperator() const { return page->getHighlighterOperator(); }

auto XojPageView::toWidgetCoordinates(const xoj::util::Point<double>& q) const -> xoj::util::Point<double> {
    double zoom = this->getZoom();
    auto p = this->getPixelPosition();
    auto scrollDelta = this->getXournal()->getScrollHandling()->getPosition();
    return {q.x * zoom + p.x - scrollDelta.x, q.y * zoom + p.y - scrollDelta.y};
}
auto XojPageView::toWidgetCoordinates(const xoj::util::Rectangle<double>& r) const -> xoj::util::Rectangle<double> {
    double zoom = this->getZoom();
    auto p = this->getPixelPosition();
    auto scrollDelta = this->getXournal()->getScrollHandling()->getPosition();
    return {r.x * zoom + p.x - scrollDelta.x, r.y * zoom + p.y - scrollDelta.y, r.width * zoom, r.height * zoom};
}

void XojPageView::rerenderRect(double x, double y, double width, double height) {
    if (this->rerenderComplete) {
        return;
    }

    auto rect = Rectangle<double>{x, y, width, height};

    this->repaintRectMutex.lock();

    for (auto&& r: this->rerenderRects) {
        // its faster to redraw only one rect than repaint twice the same area
        // so loop through the rectangles to be redrawn, if new rectangle
        // intersects any of them, replace it by the union with the new one
        if (r.intersects(rect)) {
            r.unite(rect);
            this->repaintRectMutex.unlock();
            return;
        }
    }

    this->rerenderRects.push_back(rect);
    this->repaintRectMutex.unlock();

    this->xournal->getControl()->getScheduler()->addRerenderPage(this);
}

void XojPageView::setSelected(bool selected) {
    this->selected = selected;

    if (selected) {
        this->xournal->requestFocus();
        this->xournal->getRepaintHandler()->repaintPageBorder(this);
    } else {
        this->endSpline();
    }
}

auto XojPageView::cut() -> bool {
    if (this->textEditor) {
        this->textEditor->cutToClipboard();
        return true;
    }
    return false;
}

auto XojPageView::copy() -> bool {
    if (this->textEditor) {
        this->textEditor->copyToClipboard();
        return true;
    }
    return false;
}

auto XojPageView::paste() -> bool {
    if (this->textEditor) {
        this->textEditor->pasteFromClipboard();
        return true;
    }
    return false;
}

auto XojPageView::actionDelete() -> bool {
    if (this->textEditor) {
        this->textEditor->deleteFromCursor(GTK_DELETE_CHARS, 1);
        return true;
    }
    return false;
}

void XojPageView::drawLoadingPage(cairo_t* cr) {
    static const string txtLoading = _("Loading...");

    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_rectangle(cr, 0, 0, page->getWidth(), page->getHeight());
    cairo_fill(cr);

    cairo_set_source_rgb(cr, 0.5, 0.5, 0.5);
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 32.0);
    cairo_text_extents_t ex;
    cairo_text_extents(cr, txtLoading.c_str(), &ex);
    cairo_move_to(cr, (page->getWidth() - ex.width) / 2 - ex.x_bearing,
                  (page->getHeight() - ex.height) / 2 - ex.y_bearing);
    cairo_text_path(cr, txtLoading.c_str());

    rerenderPage();
}

bool XojPageView::displayLinkPopover(std::shared_ptr<XojPdfPage> page, double pageX, double pageY) {
    // Search for selected link
    const auto links = page->getLinks();

    for (auto&& [rect, action]: links) {
        std::shared_ptr<const LinkDestination> dest = action->getDestination();

        if (!(rect.x1 <= pageX && pageX <= rect.x2 && rect.y1 <= pageY && pageY <= rect.y2)) {
            continue;
        }

        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        GtkWidget* popover = makePopover(rect, box);

        if (auto uriOpt = dest->getURI()) {
            const std::string& uri = uriOpt.value();
            char* uriLabel = g_markup_escape_text(uri.c_str(), -1);

            auto labelMarkup = serdes_stream<std::stringstream>();
            labelMarkup << "<a href=" << std::quoted(uri) << ">" << uriLabel << "</a>";

            std::string linkMarkup = labelMarkup.str();

            g_free(uriLabel);

            GtkWidget* label = gtk_label_new(nullptr);
            gtk_label_set_markup(GTK_LABEL(label), linkMarkup.c_str());
            gtk_box_append(GTK_BOX(box), label);
        } else {
            size_t pdfPage = dest->getPdfPage();

            Document* doc = xournal->getControl()->getDocument();
            doc->lock_shared();
            const size_t pageId = doc->findPdfPage(pdfPage);
            doc->unlock_shared();

            GtkWidget* button{};
            if (pageId != npos) {
                const auto pageNo = static_cast<int64_t>(pageId + 1);
                button = gtk_button_new_with_label(FC(_F("Scroll to page {1}") % pageNo));
            } else {
                button = gtk_button_new_with_label(FC(_F("Add missing page")));
            }
            gtk_box_append(GTK_BOX(box), button);

            using State = std::tuple<XojPageView*, std::shared_ptr<const LinkDestination>, GtkWidget*>;
            g_signal_connect_data(GTK_BUTTON(button), "clicked", G_CALLBACK(+[](GtkButton* bt, gpointer state) {
                                      XojPageView* self;
                                      std::shared_ptr<const LinkDestination> dest;
                                      GtkWidget* popover;
                                      std::tie(self, dest, popover) = *static_cast<State*>(state);

                                      self->getXournal()->getControl()->getScrollHandler()->scrollToLinkDest(*dest);
                                      gtk_popover_popdown(GTK_POPOVER(popover));
                                  }),
                                  new State(this, dest, popover), xoj::util::closure_notify_cb<State>,
                                  (GConnectFlags)0);
        }

        gtk_widget_show_all(popover);
        gtk_popover_popup(GTK_POPOVER(popover));
        return true;
    }

    return false;
}

GtkWidget* XojPageView::makePopover(const XojPdfRectangle& rect, GtkWidget* child) {
    double zoom = xournal->getZoom();

    GtkWidget* popover = gtk_popover_new(this->getXournal()->getWidget());
    gtk_popover_set_child(GTK_POPOVER(popover), child);

    auto p = getPixelPosition();
    auto q = this->getXournal()->getScrollHandling()->getPosition();
    auto x = floor_cast<int>(p.x - q.x + rect.x1 * zoom);
    auto y = floor_cast<int>(p.y - q.y + rect.y1 * zoom);
    auto w = ceil_cast<int>((rect.x2 - rect.x1) * zoom);
    auto h = ceil_cast<int>((rect.y2 - rect.y1) * zoom);

    GdkRectangle canvasRect{x, y, w, h};
    gtk_popover_set_pointing_to(GTK_POPOVER(popover), &canvasRect);
    gtk_popover_set_constrain_to(GTK_POPOVER(popover), GTK_POPOVER_CONSTRAINT_WINDOW);

    return popover;
}

auto XojPageView::paintPage(cairo_t* cr, GdkRectangle* rect) -> bool {

    double zoom = xournal->getZoom();
    xoj::util::CairoSaveGuard saveGuard(cr);
    cairo_scale(cr, zoom, zoom);

    {
        std::lock_guard lock(this->drawingMutex);  // Lock the mutex first
        xoj::util::CairoSaveGuard saveGuard(cr);   // see comment at the end of the scope
        if (!this->hasBuffer()) {
            drawLoadingPage(cr);
            return true;
        }

        if (this->buffer.getZoom() != zoom) {
            rerenderPage();
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_FAST);
        }
        this->buffer.paintTo(cr);
    }  // Restore the state of cr and then release the mutex
       // restoring the state of cr ensures this->buffer.surface is not longer referenced as the source in cr.

    /**
     * All the overlay painters below follow the assumption:
     *  * The given cairo context is in page coordinates: no further scaling/offset is ever required.
     *
     * To anyone adding another painter here: please keep this assumption true
     */
    for (const auto& v: this->overlayViews) {
        v->draw(cr);
    }

    paintStickyNotesAndAltOverlay(cr);

    return true;
}

namespace {
bool isAiSparkleNote(const PdfStickyNote& n) {
    return !n.isTranslationNote && n.author.find("AI") != std::string::npos;
}

void drawRoundedBoxHelper(cairo_t* cr, double x, double y, double w, double h, double r) {
    const double rad = std::min({r, w * 0.5, h * 0.5});
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rad, y + rad, rad, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - rad, y + h - rad, rad, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + rad, y + h - rad, rad, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + rad, y + rad, rad, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

void drawFourPointSparkle(cairo_t* cr, double cx, double cy, double outerR) {
    const double innerR = outerR * 0.34;
    cairo_new_path(cr);
    for (int i = 0; i < 8; ++i) {
        const double ang = -M_PI * 0.5 + i * (M_PI * 0.25);
        const double rad = (i % 2 == 0) ? outerR : innerR;
        const double px = cx + std::cos(ang) * rad;
        const double py = cy + std::sin(ang) * rad;
        if (i == 0) cairo_move_to(cr, px, py);
        else cairo_line_to(cr, px, py);
    }
    cairo_close_path(cr);
}
}  // namespace

std::string XojPageView::hitTestStickyNoteId(double pageX, double pageY) const {
    if (!this->page) {
        return {};
    }
    for (const auto& n: this->page->getStickyNotes()) {
        if (pageX >= n.x - 4.0 && pageX <= n.x + 24.0 && pageY >= n.y - 4.0 && pageY <= n.y + 24.0) {
            return n.id;
        }
    }
    return {};
}

void XojPageView::paintStickyNotesAndAltOverlay(cairo_t* cr) const {
    // 1. Sticky / translation notes & Margin AI sparkle anchors
    const auto& notes = this->page->getStickyNotes();
    for (const auto& n: notes) {
        const bool isAi = isAiSparkleNote(n);
        const bool active = (!n.id.empty() && (n.id == this->hoveredStickyNoteId || n.id == this->openStickyNoteId));
        const double x = n.x;
        const double y = n.y;
        const double sz = isAi ? 20.0 : 18.0;
        const double r = isAi ? 6.5 : 4.2;

        // Draw soft dashed anchor rectangle & Bezier leader line when hovering/opening an anchored note
        if (active && std::abs(n.anchorX2 - n.anchorX1) > 4.0 && std::abs(n.anchorY2 - n.anchorY1) > 4.0) {
            const double ax1 = std::min(n.anchorX1, n.anchorX2) - 3.0;
            const double ay1 = std::min(n.anchorY1, n.anchorY2) - 3.0;
            const double ax2 = std::max(n.anchorX1, n.anchorX2) + 3.0;
            const double ay2 = std::max(n.anchorY1, n.anchorY2) + 3.0;
            cairo_save(cr);
            drawRoundedBoxHelper(cr, ax1, ay1, ax2 - ax1, ay2 - ay1, 5.0);
            if (isAi) {
                cairo_set_source_rgba(cr, 0.161, 0.373, 0.812, 0.08);
            } else {
                cairo_set_source_rgba(cr, 0.961, 0.620, 0.043, 0.10);
            }
            cairo_fill_preserve(cr);
            if (isAi) {
                cairo_set_source_rgba(cr, 0.161, 0.373, 0.812, 0.68);
            } else {
                cairo_set_source_rgba(cr, 0.851, 0.467, 0.024, 0.68);
            }
            cairo_set_line_width(cr, 1.25);
            const double dash[] = {4.5, 3.0};
            cairo_set_dash(cr, dash, 2, 0.0);
            cairo_stroke(cr);

            // Subtle cubic Bezier guide connecting anchor right edge to margin badge
            const double startX = ax2;
            const double startY = std::clamp(y + sz * 0.5, ay1 + 4.0, ay2 - 4.0);
            const double endX = x;
            const double endY = y + sz * 0.5;
            if (endX > startX + 2.0) {
                const double midX = (startX + endX) * 0.5;
                cairo_set_dash(cr, nullptr, 0, 0.0);
                cairo_set_line_width(cr, 1.15);
                cairo_move_to(cr, startX, startY);
                cairo_curve_to(cr, midX, startY, midX, endY, endX, endY);
                cairo_stroke(cr);
            }
            cairo_restore(cr);
        }

        cairo_save(cr);
        // Ambient drop shadow
        drawRoundedBoxHelper(cr, x + 0.8, y + 1.4, sz, sz, r);
        cairo_set_source_rgba(cr, 0.06, 0.10, 0.18, active ? 0.26 : 0.18);
        cairo_fill(cr);

        if (isAi) {
            cairo_pattern_t* grad = cairo_pattern_create_linear(x, y, x + sz, y + sz);
            cairo_pattern_add_color_stop_rgb(grad, 0.0, active ? 0x1D / 255.0 : 0x29 / 255.0,
                                             active ? 0x4E / 255.0 : 0x5F / 255.0,
                                             active ? 0xD8 / 255.0 : 0xCF / 255.0);
            cairo_pattern_add_color_stop_rgb(grad, 1.0, 0x3B / 255.0, 0x82 / 255.0, 0xF6 / 255.0);
            drawRoundedBoxHelper(cr, x, y, sz, sz, r);
            cairo_set_source(cr, grad);
            cairo_fill_preserve(cr);
            cairo_pattern_destroy(grad);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, active ? 0.72 : 0.42);
            cairo_set_line_width(cr, active ? 1.1 : 0.8);
            cairo_stroke(cr);

            // Pure white 4-point sparkle icon
            drawFourPointSparkle(cr, x + sz * 0.5, y + sz * 0.5, 6.2);
            cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
            cairo_fill(cr);
        } else {
            drawRoundedBoxHelper(cr, x, y, sz, sz, r);
            cairo_set_source_rgba(cr, n.color.red / 255.0, n.color.green / 255.0, n.color.blue / 255.0, 0.96);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 0.65, 0.45, 0.06, 0.55);
            cairo_set_line_width(cr, 0.85);
            cairo_stroke(cr);

            cairo_set_source_rgba(cr, 0.25, 0.19, 0.05, 0.85);
            cairo_set_line_width(cr, 1.2);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_move_to(cr, x + 4.5, y + 6.0);
            cairo_line_to(cr, x + sz - 4.5, y + 6.0);
            cairo_move_to(cr, x + 4.5, y + 9.4);
            cairo_line_to(cr, x + sz - 4.5, y + 9.4);
            cairo_move_to(cr, x + 4.5, y + 12.8);
            cairo_line_to(cr, x + sz - 7.5, y + 12.8);
            cairo_stroke(cr);
        }
        cairo_restore(cr);
    }

    // 2. Alt+Drag vision capture marquee
    if (this->altVisionSelecting) {
        const double rx = std::min(this->altSelX1, this->altSelX2);
        const double ry = std::min(this->altSelY1, this->altSelY2);
        const double rw = std::abs(this->altSelX2 - this->altSelX1);
        const double rh = std::abs(this->altSelY2 - this->altSelY1);
        cairo_save(cr);
        cairo_rectangle(cr, rx, ry, rw, rh);
        cairo_set_source_rgba(cr, 0.16, 0.37, 0.81, 0.12);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.16, 0.37, 0.81, 0.88);
        cairo_set_line_width(cr, 1.5);
        const double dash[] = {5.0, 3.0};
        cairo_set_dash(cr, dash, 2, 0.0);
        cairo_stroke(cr);
        cairo_restore(cr);
    }
}

bool XojPageView::tryOpenStickyNoteAt(double pageX, double pageY) {
    for (const auto& n: this->page->getStickyNotes()) {
        if (pageX >= n.x - 4.0 && pageX <= n.x + 24.0 && pageY >= n.y - 4.0 && pageY <= n.y + 24.0) {
            const bool isAi = isAiSparkleNote(n);
            this->openStickyNoteId = n.id;
            repaintPage();

            GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
            gtk_widget_set_margin_start(box, 14);
            gtk_widget_set_margin_end(box, 14);
            gtk_widget_set_margin_top(box, 14);
            gtk_widget_set_margin_bottom(box, 14);
            gtk_widget_set_size_request(box, isAi ? 440 : 420, -1);

            if (isAi) {
                GtkWidget* badge = gtk_label_new("✦ AI 页边知识锚点");
                gtk_label_set_xalign(GTK_LABEL(badge), 0.0f);
                gtk_style_context_add_class(gtk_widget_get_style_context(badge), "sidebar-annot-badge");
                gtk_box_pack_start(GTK_BOX(box), badge, FALSE, FALSE, 0);
            }

            if (!n.quoteText.empty()) {
                GtkWidget* q = gtk_label_new(n.quoteText.c_str());
                gtk_label_set_line_wrap(GTK_LABEL(q), TRUE);
                gtk_label_set_lines(GTK_LABEL(q), 3);
                gtk_label_set_ellipsize(GTK_LABEL(q), PANGO_ELLIPSIZE_END);
                gtk_label_set_xalign(GTK_LABEL(q), 0.0f);
                gtk_style_context_add_class(gtk_widget_get_style_context(q), "sidebar-annot-quote");
                gtk_box_pack_start(GTK_BOX(box), q, FALSE, FALSE, 0);
            }

            GtkWidget* tv = gtk_text_view_new();
            gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
            gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), !isAi);
            gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(tv), !isAi);
            gtk_text_view_set_pixels_above_lines(GTK_TEXT_VIEW(tv), 3);
            gtk_text_view_set_pixels_below_lines(GTK_TEXT_VIEW(tv), 3);
            gtk_text_view_set_left_margin(GTK_TEXT_VIEW(tv), 10);
            gtk_text_view_set_right_margin(GTK_TEXT_VIEW(tv), 10);
            gtk_text_view_set_top_margin(GTK_TEXT_VIEW(tv), 10);
            gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(tv), 10);
            gtk_style_context_add_class(gtk_widget_get_style_context(tv),
                                        isAi ? "ai-transcript-view" : "translate-result-view");
            GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv));
            if (isAi) {
                const bool dark = this->xournal->getControl()->getWindow() &&
                                  this->xournal->getControl()->getWindow()->isDarkTheme();
                size_t totalPages = 0;
                if (Document* d = this->xournal->getControl()->getDocument()) {
                    d->lock_shared();
                    totalPages = d->getPageCount();
                    d->unlock_shared();
                }
                AcademicTranslatePopover::populateRichTextBuffer(buf, n.noteText, dark, totalPages);
            } else {
                gtk_text_buffer_set_text(buf, n.noteText.c_str(), static_cast<gint>(n.noteText.size()));
            }
            GtkWidget* sc = gtk_scrolled_window_new(nullptr, nullptr);
            gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
            gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sc), 280);
            gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(sc), TRUE);
            gtk_container_add(GTK_CONTAINER(sc), tv);
            gtk_box_pack_start(GTK_BOX(box), sc, TRUE, TRUE, 0);

            XojPdfRectangle rect{n.x, n.y, n.x + (isAi ? 20.0 : 18.0), n.y + (isAi ? 20.0 : 18.0)};
            GtkWidget* popover = makePopover(rect, box);
            g_signal_connect(popover, "closed",
                             G_CALLBACK(+[](GtkPopover*, gpointer vp) {
                                 auto* self = static_cast<XojPageView*>(vp);
                                 self->openStickyNoteId.clear();
                                 self->repaintPage();
                             }),
                             this);

            GtkWidget* btnRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            GtkWidget* btnDel = gtk_button_new_with_label(isAi ? "移除锚点" : "删除便签");
            gtk_style_context_add_class(gtk_widget_get_style_context(btnDel), "translate-footer-btn");
            GtkWidget* btnEditToggle = isAi ? gtk_button_new_with_label("编辑") : nullptr;
            if (btnEditToggle) {
                gtk_style_context_add_class(gtk_widget_get_style_context(btnEditToggle), "translate-footer-btn");
            }
            GtkWidget* btnSave = gtk_button_new_with_label(isAi ? "✦ 继续追问" : "更新内容");
            gtk_style_context_add_class(gtk_widget_get_style_context(btnSave), "translate-primary-btn");

            struct NoteCtx {
                XojPageView* view;
                std::string noteId;
                std::string quote;
                std::string body;
                XojPdfRectangle anchor;
                bool isAi;
                bool editing;
                GtkWidget* tv;
                GtkTextBuffer* buf;
                GtkWidget* btnSave;
                GtkWidget* popover;
            };
            auto* ctx = new NoteCtx{this,
                                    n.id,
                                    n.quoteText,
                                    n.noteText,
                                    {n.anchorX1, n.anchorY1, n.anchorX2, n.anchorY2},
                                    isAi,
                                    !isAi,
                                    tv,
                                    buf,
                                    btnSave,
                                    popover};
            auto onDelNote = +[](GtkButton*, gpointer p) {
                auto* c = static_cast<NoteCtx*>(p);
                Document* doc = c->view->xournal->getControl()->getDocument();
                std::optional<PdfStickyNote> prevNote;
                doc->lock();
                if (const auto* existing = c->view->page->findStickyNoteById(c->noteId)) {
                    prevNote = *existing;
                }
                c->view->page->removeStickyNote(c->noteId);
                doc->unlock();
                if (prevNote) {
                    c->view->xournal->getControl()->getUndoRedoHandler()->addUndoAction(
                            std::make_unique<StickyNoteUndoAction>(c->view->page, prevNote, std::nullopt,
                                                                   c->isAi ? "移除 AI 页边锚点" : "删除页内便签"));
                }
                if (auto* win = c->view->xournal->getControl()->getWindow()) {
                    win->refreshAnnotationsSidebar();
                }
                c->view->repaintPage();
                gtk_popover_popdown(GTK_POPOVER(c->popover));
            };
            auto onEditToggle = +[](GtkButton* b, gpointer p) {
                auto* c = static_cast<NoteCtx*>(p);
                c->editing = true;
                gtk_text_view_set_editable(GTK_TEXT_VIEW(c->tv), TRUE);
                gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(c->tv), TRUE);
                gtk_text_buffer_set_text(c->buf, c->body.c_str(), static_cast<gint>(c->body.size()));
                gtk_button_set_label(GTK_BUTTON(c->btnSave), "保存修改");
                gtk_widget_hide(GTK_WIDGET(b));
                gtk_widget_grab_focus(c->tv);
            };
            auto onSaveNote = +[](GtkButton*, gpointer p) {
                auto* c = static_cast<NoteCtx*>(p);
                if (c->isAi && !c->editing) {
                    gtk_popover_popdown(GTK_POPOVER(c->popover));
                    if (auto* win = c->view->xournal->getControl()->getWindow()) {
                        if (auto* pop = win->getTranslatePopover()) {
                            Document* doc = c->view->xournal->getControl()->getDocument();
                            doc->lock_shared();
                            const size_t pIdx = doc->indexOf(c->view->page);
                            doc->unlock_shared();
                            pop->resumeFromMarginAnchor(pIdx, c->quote, c->body, c->anchor);
                        }
                    }
                    return;
                }
                GtkTextIter st, en;
                gtk_text_buffer_get_bounds(c->buf, &st, &en);
                gchar* txt = gtk_text_buffer_get_text(c->buf, &st, &en, FALSE);
                Document* doc = c->view->xournal->getControl()->getDocument();
                std::optional<PdfStickyNote> prevNote;
                std::optional<PdfStickyNote> updNote;
                doc->lock();
                if (const auto* old = c->view->page->findStickyNoteById(c->noteId)) {
                    prevNote = *old;
                    PdfStickyNote upd = *old;
                    upd.noteText = txt ? txt : "";
                    upd.dirty = true;
                    c->view->page->addOrUpdateStickyNote(upd);
                    updNote = upd;
                }
                doc->unlock();
                g_free(txt);
                if (prevNote && updNote) {
                    c->view->xournal->getControl()->getUndoRedoHandler()->addUndoAction(
                            std::make_unique<StickyNoteUndoAction>(c->view->page, prevNote, updNote,
                                                                   c->isAi ? "修改 AI 锚点" : "修改页内便签"));
                }
                if (auto* win = c->view->xournal->getControl()->getWindow()) {
                    win->refreshAnnotationsSidebar();
                }
                gtk_popover_popdown(GTK_POPOVER(c->popover));
            };
            g_signal_connect(btnDel, "clicked", G_CALLBACK(onDelNote), ctx);
            if (btnEditToggle) {
                g_signal_connect(btnEditToggle, "clicked", G_CALLBACK(onEditToggle), ctx);
            }
            g_signal_connect_data(btnSave, "clicked", G_CALLBACK(onSaveNote), ctx,
                                  [](gpointer p, GClosure*) { delete static_cast<NoteCtx*>(p); }, GConnectFlags(0));

            gtk_box_pack_start(GTK_BOX(btnRow), btnDel, FALSE, FALSE, 0);
            if (btnEditToggle) {
                gtk_box_pack_start(GTK_BOX(btnRow), btnEditToggle, FALSE, FALSE, 0);
            }
            gtk_box_pack_end(GTK_BOX(btnRow), btnSave, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(box), btnRow, FALSE, FALSE, 0);

            gtk_widget_show_all(popover);
            gtk_popover_popup(GTK_POPOVER(popover));
            return true;
        }
    }
    return false;
}

bool XojPageView::tryOpenTextMarkupAt(double pageX, double pageY) {
    for (const auto& m: this->page->getTextMarkups()) {
        bool hit = false;
        XojPdfRectangle anchor{};
        for (const auto& q: m.quads) {
            if (pageX >= q.x1 - 2.0 && pageX <= q.x2 + 2.0 && pageY >= q.y1 - 2.0 && pageY <= q.y2 + 2.0) {
                hit = true;
                anchor = {q.x1, q.y1, q.x2, q.y2};
                break;
            }
        }
        if (!hit) {
            continue;
        }

        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_set_margin_start(box, 14);
        gtk_widget_set_margin_end(box, 14);
        gtk_widget_set_margin_top(box, 14);
        gtk_widget_set_margin_bottom(box, 14);
        gtk_widget_set_size_request(box, 420, -1);

        const char* kindName = (m.kind == PdfMarkupKind::Highlight) ? "文本高亮"
                               : (m.kind == PdfMarkupKind::Underline) ? "文本下划线"
                                                                      : "文本删除线";
        std::string hdr = kindName;
        if (!m.author.empty()) {
            hdr += " · " + m.author;
        }
        GtkWidget* hdrLbl = gtk_label_new(hdr.c_str());
        gtk_label_set_xalign(GTK_LABEL(hdrLbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(hdrLbl), "sidebar-annot-badge");
        gtk_box_pack_start(GTK_BOX(box), hdrLbl, FALSE, FALSE, 0);

        if (!m.quoteText.empty()) {
            GtkWidget* qLbl = gtk_label_new(m.quoteText.c_str());
            gtk_label_set_line_wrap(GTK_LABEL(qLbl), TRUE);
            gtk_label_set_lines(GTK_LABEL(qLbl), 3);
            gtk_label_set_ellipsize(GTK_LABEL(qLbl), PANGO_ELLIPSIZE_END);
            gtk_label_set_xalign(GTK_LABEL(qLbl), 0.0f);
            gtk_style_context_add_class(gtk_widget_get_style_context(qLbl), "sidebar-annot-quote");
            gtk_box_pack_start(GTK_BOX(box), qLbl, FALSE, FALSE, 0);
        }

        // Quick 6-color swatch row
        GtkWidget* colorRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* popover = makePopover(anchor, box);

        struct MarkupColorCtx {
            XojPageView* view;
            std::string id;
            Color color;
            GtkWidget* popover;
        };
        for (const auto& sw: ToolHandler::HIGHLIGHTER_SWATCHES) {
            GtkWidget* cBtn = gtk_button_new();
            gtk_button_set_relief(GTK_BUTTON(cBtn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(cBtn, FALSE);
            gtk_widget_set_size_request(cBtn, 32, 32);
            GtkWidget* dot = gtk_drawing_area_new();
            gtk_widget_set_size_request(dot, 22, 22);
            g_object_set_data(G_OBJECT(dot), "swatch-col", GUINT_TO_POINTER(static_cast<guint>(sw.color)));
            g_signal_connect(dot, "draw",
                             G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer) -> gboolean {
                                 Color c(static_cast<uint32_t>(GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(w), "swatch-col"))));
                                 const double r = std::min(gtk_widget_get_allocated_width(w),
                                                           gtk_widget_get_allocated_height(w)) * 0.42;
                                 cairo_arc(cr, gtk_widget_get_allocated_width(w) * 0.5,
                                           gtk_widget_get_allocated_height(w) * 0.5, r, 0, 2 * M_PI);
                                 cairo_set_source_rgb(cr, c.red / 255.0, c.green / 255.0, c.blue / 255.0);
                                 cairo_fill_preserve(cr);
                                 cairo_set_source_rgba(cr, 0.1, 0.15, 0.25, 0.22);
                                 cairo_set_line_width(cr, 1.0);
                                 cairo_stroke(cr);
                                 return FALSE;
                             }),
                             nullptr);
            gtk_container_add(GTK_CONTAINER(cBtn), dot);
            auto* cctx = new MarkupColorCtx{this, m.id, sw.color, popover};
            auto onColorClick = +[](GtkButton*, gpointer p) {
                auto* c = static_cast<MarkupColorCtx*>(p);
                Document* doc = c->view->xournal->getControl()->getDocument();
                std::optional<PdfTextMarkup> before;
                std::optional<PdfTextMarkup> after;
                doc->lock();
                if (const auto* old = c->view->page->findTextMarkupById(c->id)) {
                    before = *old;
                    PdfTextMarkup upd = *old;
                    upd.color = c->color;
                    upd.color.alpha = 0xFFU;
                    upd.dirty = true;
                    c->view->page->addOrUpdateTextMarkup(upd);
                    after = upd;
                }
                doc->unlock();
                if (before && after) {
                    c->view->xournal->getControl()->getUndoRedoHandler()->addUndoAction(
                            std::make_unique<TextMarkupUndoAction>(c->view->page, before, after, "修改标记颜色"));
                }
                c->view->page->firePageChanged();
                if (auto* win = c->view->xournal->getControl()->getWindow()) {
                    win->refreshAnnotationsSidebar();
                }
                gtk_popover_popdown(GTK_POPOVER(c->popover));
            };
            g_signal_connect_data(
                    cBtn, "clicked", G_CALLBACK(onColorClick),
                    cctx, [](gpointer p, GClosure*) { delete static_cast<MarkupColorCtx*>(p); }, GConnectFlags(0));
            gtk_box_pack_start(GTK_BOX(colorRow), cBtn, FALSE, FALSE, 0);
        }
        gtk_box_pack_start(GTK_BOX(box), colorRow, FALSE, FALSE, 0);

        GtkWidget* tv = gtk_text_view_new();
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
        gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), TRUE);
        gtk_text_view_set_left_margin(GTK_TEXT_VIEW(tv), 10);
        gtk_text_view_set_right_margin(GTK_TEXT_VIEW(tv), 10);
        gtk_text_view_set_top_margin(GTK_TEXT_VIEW(tv), 8);
        gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(tv), 8);
        gtk_style_context_add_class(gtk_widget_get_style_context(tv), "translate-result-view");
        GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv));
        gtk_text_buffer_set_text(buf, m.noteText.c_str(), static_cast<gint>(m.noteText.size()));
        GtkWidget* sc = gtk_scrolled_window_new(nullptr, nullptr);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sc), 160);
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(sc), TRUE);
        gtk_container_add(GTK_CONTAINER(sc), tv);
        gtk_box_pack_start(GTK_BOX(box), sc, TRUE, TRUE, 0);

        GtkWidget* btnRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* btnDel = gtk_button_new_with_label("删除标记");
        gtk_style_context_add_class(gtk_widget_get_style_context(btnDel), "translate-footer-btn");
        GtkWidget* btnSave = gtk_button_new_with_label("保存备注");
        gtk_style_context_add_class(gtk_widget_get_style_context(btnSave), "translate-primary-btn");

        struct MarkupEditCtx {
            XojPageView* view;
            std::string id;
            GtkTextBuffer* buf;
            GtkWidget* popover;
        };
        auto* ectx = new MarkupEditCtx{this, m.id, buf, popover};
        auto onDelMarkup = +[](GtkButton*, gpointer p) {
            auto* c = static_cast<MarkupEditCtx*>(p);
            Document* doc = c->view->xournal->getControl()->getDocument();
            std::optional<PdfTextMarkup> before;
            doc->lock();
            if (const auto* old = c->view->page->findTextMarkupById(c->id)) {
                before = *old;
            }
            c->view->page->removeTextMarkup(c->id);
            doc->unlock();
            if (before) {
                c->view->xournal->getControl()->getUndoRedoHandler()->addUndoAction(
                        std::make_unique<TextMarkupUndoAction>(c->view->page, before, std::nullopt, "删除文本标记"));
            }
            c->view->page->firePageChanged();
            if (auto* win = c->view->xournal->getControl()->getWindow()) {
                win->refreshAnnotationsSidebar();
            }
            gtk_popover_popdown(GTK_POPOVER(c->popover));
        };
        auto onSaveMarkup = +[](GtkButton*, gpointer p) {
            auto* c = static_cast<MarkupEditCtx*>(p);
            GtkTextIter st, en;
            gtk_text_buffer_get_bounds(c->buf, &st, &en);
            gchar* txt = gtk_text_buffer_get_text(c->buf, &st, &en, FALSE);
            Document* doc = c->view->xournal->getControl()->getDocument();
            std::optional<PdfTextMarkup> before, after;
            doc->lock();
            if (const auto* old = c->view->page->findTextMarkupById(c->id)) {
                before = *old;
                PdfTextMarkup upd = *old;
                upd.noteText = txt ? txt : "";
                upd.dirty = true;
                c->view->page->addOrUpdateTextMarkup(upd);
                after = upd;
            }
            doc->unlock();
            g_free(txt);
            if (before && after) {
                c->view->xournal->getControl()->getUndoRedoHandler()->addUndoAction(
                        std::make_unique<TextMarkupUndoAction>(c->view->page, before, after, "修改标记备注"));
            }
            c->view->page->firePageChanged();
            if (auto* win = c->view->xournal->getControl()->getWindow()) {
                win->refreshAnnotationsSidebar();
            }
            gtk_popover_popdown(GTK_POPOVER(c->popover));
        };
        g_signal_connect(btnDel, "clicked", G_CALLBACK(onDelMarkup), ectx);
        g_signal_connect_data(btnSave, "clicked", G_CALLBACK(onSaveMarkup), ectx,
                              [](gpointer p, GClosure*) { delete static_cast<MarkupEditCtx*>(p); }, GConnectFlags(0));

        gtk_box_pack_start(GTK_BOX(btnRow), btnDel, FALSE, FALSE, 0);
        gtk_box_pack_end(GTK_BOX(btnRow), btnSave, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), btnRow, FALSE, FALSE, 0);

        gtk_widget_show_all(popover);
        gtk_popover_popup(GTK_POPOVER(popover));
        return true;
    }
    return false;
}

bool XojPageView::tryDirectJumpLinkAt(double pageX, double pageY) {
    if (this->page->getPdfPageNr() == npos) {
        return false;
    }
    auto& pdfDoc = this->xournal->getDocument()->getPdfDocument();
    auto pdfPg = pdfDoc.getPage(this->page->getPdfPageNr());
    if (!pdfPg) {
        return false;
    }
    const auto links = pdfPg->getLinks();
    for (auto&& [rect, action]: links) {
        if (!(rect.x1 <= pageX && pageX <= rect.x2 && rect.y1 <= pageY && pageY <= rect.y2)) {
            continue;
        }
        std::shared_ptr<const LinkDestination> dest = action->getDestination();
        if (!dest) {
            continue;
        }
        if (auto uriOpt = dest->getURI()) {
            GError* err = nullptr;
            gtk_show_uri_on_window(GTK_WINDOW(this->xournal->getControl()->getGtkWindow()), uriOpt->c_str(),
                                   GDK_CURRENT_TIME, &err);
            if (err) g_error_free(err);
            return true;
        }
        Control* ctrl = this->xournal->getControl();
        size_t fromIdx = 0;
        Document* doc = ctrl->getDocument();
        doc->lock_shared();
        fromIdx = doc->indexOf(this->page);
        const size_t targetId = doc->findPdfPage(dest->getPdfPage());
        doc->unlock_shared();
        if (targetId != npos) {
            if (auto* nav = ctrl->getNavigationHistory()) {
                nav->recordNavPoint();
            }
            ctrl->getScrollHandler()->scrollToLinkDest(*dest);
            if (auto* win = ctrl->getWindow()) {
                win->showJumpBackChip(fromIdx);
                const double tx = dest->getLeft();
                const double ty = dest->getTop();
                if (tx >= 0.0 || ty >= 0.0) {
                    const double rx = std::max(0.0, tx - 10.0);
                    const double ry = std::max(0.0, ty - 10.0);
                    win->flashTargetRect(targetId, XojPdfRectangle{rx, ry, rx + 260.0, ry + 42.0});
                }
            }
            return true;
        }
    }
    return false;
}

/**
 * GETTER / SETTER
 */

auto XojPageView::isSelected() const -> bool { return selected; }

auto XojPageView::hasBuffer() const -> bool { return this->buffer.isInitialized(); }

auto XojPageView::getSelectionColor() -> GdkRGBA { return Util::rgb_to_GdkRGBA(settings->getSelectionColor()); }

auto XojPageView::getTextEditor() -> TextEditor* { return textEditor.get(); }

auto XojPageView::getPixelPosition() const -> xoj::util::Point<int> {
    return this->xournal->getLayout()->getPixelCoordinatesOfEntry(this->gridCoordinates);
}

auto XojPageView::getPage() const -> const PageRef { return page; }

auto XojPageView::getXournal() const -> XournalView* { return this->xournal; }

auto XojPageView::getDisplayWidth() const -> int {
    return round_cast<int>(this->page->getWidth() * this->xournal->getZoom());
}

auto XojPageView::getDisplayHeight() const -> int {
    return round_cast<int>(this->page->getHeight() * this->xournal->getZoom());
}

auto XojPageView::getDisplayWidthDouble() const -> double { return this->page->getWidth() * this->xournal->getZoom(); }

auto XojPageView::getDisplayHeightDouble() const -> double {
    return this->page->getHeight() * this->xournal->getZoom();
}

void XojPageView::rectChanged(Rectangle<double>& rect) { rerenderRect(rect.x, rect.y, rect.width, rect.height); }

void XojPageView::rangeChanged(Range& range) { rerenderRange(range); }

void XojPageView::pageChanged() { rerenderPage(); }

void XojPageView::elementChanged(const Element* elem) {
    /*
     * The input handlers issue an elementChanged event when creating an element.
     * There is however no need to redraw the element in this case: the element was already painted to the buffer via a
     * call to drawAndDeleteToolView
     * There are a couple of exceptions:
     *  * if the added element is not on the top-most layer, a rerendering is required to draw it under the upper layers
     *  * if the added element overflows out of the visible part of the page, the ToolView may not have drawn to the
     *    page buffer the part outside the visible area. Rerendering as well
     */
    const Layer* selLayer = page->getSelectedLayer();
    const bool noRerender = inputHandler && elem == inputHandler->getStroke() &&
                            page->getSelectedLayerId() == page->getLayerCount() &&
                            page->isLayerVisible(page->getSelectedLayerId()) &&
                            (!selLayer || selLayer->getOpacity() >= 0.999) &&
                            getVisiblePart().contains(elem->getBoundingBox());
    if (!noRerender) {
        rerenderElement(elem);
    }
}

void XojPageView::elementsChanged(const std::vector<const Element*>& elements, const Range& range) {
    if (!range.empty()) {
        rerenderRange(range);
    }
}

void XojPageView::showFloatingToolbox(const PositionInputData& pos) {
    // Convert to the widget-coordinate system
    auto p = xoj::util::Point{pos.x, pos.y} - this->xournal->getScrollHandling()->getPosition();
    auto q = xoj::util::Point{round_cast<int>(p.x), round_cast<int>(p.y)} + this->getPixelPosition();

    this->getXournal()->getControl()->getWindow()->getFloatingToolbox()->show(q.x, q.y);
}

void XojPageView::setGridCoordinates(xoj::util::Point<int> coords) { this->gridCoordinates = coords; }
auto XojPageView::getGridCoordinates() const -> xoj::util::Point<int> { return this->gridCoordinates; }
