#pragma once

#include <cstdint>  // for uint8_t
#include <memory>   // for unique_ptr

#include <gdk/gdk.h>  // for GdkRectangle
#include <glib.h>     // for gboolean
#include <gtk/gtk.h>  // for GtkButton, GtkOverlay

#include "gui/StudioSpring.h"
#include "model/XojPage.h"          // for PdfMarkupKind
#include "pdf/base/XojPdfPage.h"    // for XojPdfPageSelectionStyle
#include "util/Color.h"             // for Color
#include "util/raii/GObjectSPtr.h"  // for GObjectSPtr

class MainWindow;
class PdfElemSelection;

enum class PdfMarkerStyle : uint8_t {
    POS_TEXT_BOTTOM = 0,
    POS_TEXT_MIDDLE,
    POS_TEXT_TOP,

    WIDTH_TEXT_LINE,
    WIDTH_TEXT_HEIGHT
};


class PdfFloatingToolbox {
public:
    PdfFloatingToolbox(MainWindow* theMainWindow, GtkOverlay* overlay);
    PdfFloatingToolbox& operator=(const PdfFloatingToolbox&) = delete;
    PdfFloatingToolbox(const PdfFloatingToolbox&) = delete;
    PdfFloatingToolbox& operator=(PdfFloatingToolbox&&) = delete;
    PdfFloatingToolbox(PdfFloatingToolbox&&) = delete;
    ~PdfFloatingToolbox();

public:
    /// Show the toolbox at the provided coordinates (in widget-coordinates).
    /// Must have an active selection.
    void show(int x, int y);

    /// Hide the floating toolbox widget (keeping the current selection).
    void hide();

    /// Returns true if the toolbox is currently hidden.
    bool isHidden() const;

    /// Returns the selection, or nullptr if no PDF element is selected.
    PdfElemSelection* getSelection() const;

    /// Clears the current selection (without any visual effects).
    void clearSelection();

    /// Create a new selection (without any visual effects)
    const PdfElemSelection* newSelection(double x, double y);

    /// Returns true iff a PDF element is selected;
    bool hasSelection() const;

    /// Cancel the selection, rerender the page, and hide the toolbox.
    void userCancelSelection();

    /// Track selection style used for unfinalized selections
    XojPdfPageSelectionStyle selectionStyle = XojPdfPageSelectionStyle::Linear;

    /// Copy Selection to the Clipboard.
    void copyTextToClipboard();

    /// Set the color used for highlighting, e.g. when the user picks a new color while the toolbox is shown.
    void setColor(Color color);

    /// Set the anchor coordinates (in scrolledWindow widget coordinates) without showing the pill.
    void setPosition(int x, int y) { this->position = {x, y}; }

    /// Triggers AcademicTranslatePopover for the current active PDF text selection (returns true if handled).
    bool triggerTranslate(bool hideToolbox = true);

    /// Triggers AI Assistant explanation for the current active PDF text selection (returns true if handled).
    bool triggerAskAi(bool hideToolbox = true);

    /// Applies highlight/underline/strikeout to the active selection and clears it.
    bool applySelectionMarkup(PdfMarkupKind kind);

    /// Copies the active PDF text selection to clipboard and clears it.
    bool copySelectionAndClear();

    /// Opens the highlighter color swatch menu anchored at `anchorWidget`.
    void openHighlightColorMenu(GtkWidget* anchorWidget, const GdkEvent* ev = nullptr);

    /// Refreshes button icon & spacing metrics after a DPI/monitor change.
    void refreshDpiMetrics();

    /// Returns true if the toolbox pill is currently visible and fills `outRect` in overlay coordinates.
    bool getOverlayAllocation(GdkRectangle& outRect) const;

private:
    void show();

    static gboolean getOverlayPosition(GtkOverlay* overlay, GtkWidget* widget, GdkRectangle* allocation,
                                       PdfFloatingToolbox* self);

    static void translateCb(GtkButton* button, PdfFloatingToolbox* pft);
    static void askAiCb(GtkButton* button, PdfFloatingToolbox* pft);
    static void switchSelectTypeCb(GtkButton* button, PdfFloatingToolbox* pft);
    static void strikethroughCb(GtkButton* button, PdfFloatingToolbox* pft);
    static void underlineCb(GtkButton* button, PdfFloatingToolbox* pft);
    static void copyTextCb(GtkButton* button, PdfFloatingToolbox* pft);
    static void highlightCb(GtkButton* button, PdfFloatingToolbox* pft);

    void createStrokes(PdfMarkerStyle position, PdfMarkerStyle width, int markerOpacity);
    void createTextMarkup(PdfMarkupKind kind);
    void applyPillOrder();
    void refreshHighlightColorDot();
    void ensureScrollListeners();
    void disconnectScrollListeners();
    void stopRevealAnim();
    bool isReduceMotionEnabled() const;
    static gboolean onPillDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static void onScrollAdjChanged(GtkAdjustment*, gpointer userData);

private:
    GtkWidget* floatingToolbox;
    MainWindow* theMainWindow;
    Color color;  ///< Used for strokes/highlighting

    /// The overlay that the toolbox should be displayed in.
    xoj::util::GObjectSPtr<GtkOverlay> overlay;

    std::unique_ptr<PdfElemSelection> pdfElemSelection;

    struct {
        int x;
        int y;
    } position;

    // Anti-jump lock & intentional-scroll dismiss tracking
    int lockedPlacementSide = 0;  // 0 = unlocked, +1 = below selection, -1 = above selection
    double openScrollX = 0.0;
    double openScrollY = 0.0;
    bool hasOpenScrollBaseline = false;
    GtkAdjustment* hAdjWatched = nullptr;
    GtkAdjustment* vAdjWatched = nullptr;
    gulong hAdjHandlerId = 0;
    gulong vAdjHandlerId = 0;

    // Smooth micro-overlay reveal/fade animation (Float spring entry / 95ms monotonic exit)
    double revealProgress = 0.0;
    double revealOpacity = 0.0;
    double animFromProgress = 0.0;
    double animFromOpacity = 0.0;
    bool animShowing = false;
    gint64 animStartUs = 0;
    guint animTickId = 0;
    gulong overlayPosHandlerId = 0;

    // Cached static placement so spring animation never re-runs text-rect & obstacle avoidance
    void invalidateBasePlacement() { this->basePlacementValid = false; }
    bool basePlacementValid = false;
    int cachedBaseX = 0;
    int cachedBaseY = 0;
    int cachedBaseW = 0;
    int cachedBaseH = 0;
    int cachedSwW = 0;
    int cachedSwH = 0;
    int lastAppliedOffsetPx = 0;

    GtkWidget* pillBox = nullptr;
    GtkWidget* pillSep = nullptr;
    GtkWidget* btnTranslate = nullptr;
    GtkWidget* btnAskAi = nullptr;
    GtkWidget* btnCopy = nullptr;
    GtkWidget* btnHl = nullptr;
    GtkWidget* btnUl = nullptr;
    GtkWidget* btnSt = nullptr;
    GtkWidget* btnChg = nullptr;
    GtkWidget* hlColorDot = nullptr;
};
