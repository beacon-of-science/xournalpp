/*
 * Xournal++
 *
 * Three-state bottom-right floating navigation capsule:
 *   - Compact (default): expand circle, page indicator, paper swatch icon, - % +, fit-width icon, collapse chevron
 *   - Expanded: collapse circle, save status, jump back, prev/page/next, - % + fit-width, paper dropdown, hide chevron
 *   - Collapsed: small right-edge chevron button
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <array>
#include <cstddef>
#include <functional>

#include <gtk/gtk.h>

#include "control/zoom/ZoomListener.h"

class Control;
class MainWindow;

class FloatingHud: public ZoomListener {
public:
    enum class DisplayState { Compact = 0, Expanded = 1, Collapsed = 2 };

    FloatingHud(MainWindow* mainWindow, GtkOverlay* overlay, Control* control, std::function<void()> onToggleMode);
    ~FloatingHud() override;

    FloatingHud(const FloatingHud&) = delete;
    FloatingHud& operator=(const FloatingHud&) = delete;

    void updatePageInfo(size_t currentPage, size_t pageCount);
    void notifyActivity();
    void notifyPenDown();
    void notifyPenUp();
    void notifyPointerAt(double overlayX, double overlayY, bool isPenDown);
    void collapseTemporarilyForTarget();
    int getBottomClearancePx() const;
    void setSuppressed(bool suppressed);
    void transitionForWorkspaceMode(bool toReading);
    void showJumpBack(size_t fromPageIdx);
    void hideJumpBack();
    void setSearchBarVisible(bool visible, int barHeight = 0);
    void setSearchNavigating(bool navigating);
    void setModeIsDock(bool isDock);
    void connectScrollAdjustments(GtkAdjustment* hadj, GtkAdjustment* vadj);
    void refreshForDpiAndWidth(int viewportWidth = -1);
    void updateResponsiveWidthOnly(int viewportWidth);
    void setRightOverlayInsetPx(int insetPx);
    void notifySaveState(bool isSaved, bool hasDiskPath, bool animateCheck = false);
    void syncPaperThemeVisuals();
    void setDisplayState(DisplayState state);
    DisplayState getDisplayState() const { return this->displayState; }
    GtkWidget* getWidget() const { return this->container; }

    void zoomChanged() override;

private:
    void buildZoomPopover(GtkWidget* relativeBtn);
    void buildPaperPopover(GtkWidget* relativeBtn);
    void releasePopoversAndTicks();
    void refreshZoomPopoverState();
    void updateZoomLabel();
    void updatePageLabels();
    void setDisplayStateInternal(DisplayState state);
    void syncDisplayStateUi();
    bool isReduceMotionEnabled() const;

    static void onAdjustmentChanged(GtkAdjustment*, gpointer userData);

private:
    MainWindow* mainWindow = nullptr;
    GtkOverlay* overlay = nullptr;
    Control* control = nullptr;
    std::function<void()> onToggleMode;

    DisplayState displayState = DisplayState::Compact;

    GtkWidget* container = nullptr;
    GtkWidget* stateStack = nullptr;

    // Compact state widgets
    GtkWidget* compactBox = nullptr;
    GtkWidget* compactExpandBtn = nullptr;
    GtkWidget* compactJumpBackRevealer = nullptr;
    GtkWidget* compactJumpBackBtn = nullptr;
    GtkWidget* compactPrevBtn = nullptr;
    GtkWidget* compactNextBtn = nullptr;
    GtkWidget* compactPageBtn = nullptr;
    GtkWidget* compactPageStack = nullptr;
    GtkWidget* compactPageLabel = nullptr;
    GtkWidget* compactPageEntry = nullptr;
    GtkWidget* compactPaperBtn = nullptr;
    GtkWidget* compactPaperArea = nullptr;
    GtkWidget* compactZoomOutBtn = nullptr;
    GtkWidget* compactZoomBtn = nullptr;
    GtkWidget* compactZoomLabel = nullptr;
    GtkWidget* compactZoomInBtn = nullptr;
    GtkWidget* compactFitBtn = nullptr;
    GtkWidget* compactFitArea = nullptr;
    GtkWidget* compactCollapseBtn = nullptr;

    // Expanded state widgets
    GtkWidget* expandedBox = nullptr;
    GtkWidget* expShrinkBtn = nullptr;
    GtkWidget* saveBtn = nullptr;
    GtkWidget* saveIconArea = nullptr;
    GtkWidget* saveLabel = nullptr;
    GtkWidget* jumpBackRevealer = nullptr;
    GtkWidget* jumpBackBtn = nullptr;
    GtkWidget* btnPrev = nullptr;
    GtkWidget* btnNext = nullptr;
    GtkWidget* prevArea = nullptr;
    GtkWidget* nextArea = nullptr;
    GtkWidget* pageStack = nullptr;
    GtkWidget* pageJumpBtn = nullptr;
    GtkWidget* pageJumpEntry = nullptr;
    GtkWidget* pageLabel = nullptr;
    GtkWidget* btnZoomOut = nullptr;
    GtkWidget* btnZoomIn = nullptr;
    GtkWidget* zoomOutArea = nullptr;
    GtkWidget* zoomInArea = nullptr;
    GtkWidget* zoomMenuBtn = nullptr;
    GtkWidget* zoomLabel = nullptr;
    GtkWidget* fitWidthBtn = nullptr;
    GtkWidget* expPaperBtn = nullptr;
    GtkWidget* expPaperArea = nullptr;
    GtkWidget* expPaperLabel = nullptr;
    GtkWidget* expHideBtn = nullptr;

    // Collapsed state widget
    GtkWidget* collapsedBtn = nullptr;
    GtkWidget* collapsedArea = nullptr;

    // Shared popovers
    GtkWidget* zoomPopover = nullptr;
    GtkWidget* customPctLabel = nullptr;
    GtkWidget* layoutSingleBtn = nullptr;
    GtkWidget* layoutPairedBtn = nullptr;
    std::array<GtkWidget*, 4> modeChipButtons{};

    GtkWidget* paperPopover = nullptr;
    std::array<GtkWidget*, 4> paperCheckAreas{};
    std::array<GtkWidget*, 4> paperRowBtns{};

    int lastViewportWidth = -1;
    int externalRightInsetPx = -1;
    bool syncingFitWidth = false;
    guint jumpBackTimerId = 0;
    size_t jumpBackTargetPage = 0;
    bool docIsSaved = true;
    bool docHasDisk = false;
    double saveCheckProgress = 1.0;
    double saveCheckScale = 1.0;
    gint64 saveCheckStartUs = 0;
    guint saveCheckTickId = 0;
    guint jumpBackPulseTickId = 0;
    gint64 jumpBackPulseStartUs = 0;
    size_t cachedPage = 1;
    size_t cachedPageCount = 1;

    GtkAdjustment* hadj = nullptr;
    GtkAdjustment* vadj = nullptr;
    gulong hadjHandlerId = 0;
    gulong vadjHandlerId = 0;

    bool suppressed = false;
    bool autoCollapsedForNarrow = false;
    bool modeIsDock = false;
    bool searchBarVisible = false;
    bool searchNavigating = false;
    int searchBarHeight = 0;
    bool penDodgeActive = false;
    bool penDownActive = false;
    guint penRestoreTimerId = 0;
    DisplayState stateBeforeTempCollapse = DisplayState::Compact;
    bool tempCollapsed = false;
};
