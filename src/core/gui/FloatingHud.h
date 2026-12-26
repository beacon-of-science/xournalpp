/*
 * Xournal++
 *
 * Auto-hiding bottom-right floating HUD capsule (page nav + zoom + interactive
 * PDF open-zoom popover + mode toggle)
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
    FloatingHud(MainWindow* mainWindow, GtkOverlay* overlay, Control* control, std::function<void()> onToggleMode);
    ~FloatingHud() override;

    FloatingHud(const FloatingHud&) = delete;
    FloatingHud& operator=(const FloatingHud&) = delete;

    void updatePageInfo(size_t currentPage, size_t pageCount);
    void notifyActivity();
    void notifyPenDown();
    void notifyPenUp();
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
    void notifySaveState(bool isSaved, bool hasDiskPath, bool animateCheck = false);
    void syncPaperThemeVisuals();
    GtkWidget* getWidget() const { return this->container; }

    void zoomChanged() override;

private:
    void fadeTo(double targetOpacity, int durationMs);
    void updateBottomMargin();
    bool isReduceMotionEnabled() const;
    void scheduleAutoHide();
    void stopFade();
    void stopAutoHideTimer();
    void updateZoomLabel();
    void buildZoomPopover(GtkWidget* relativeBtn);
    void refreshZoomPopoverState();

    static gboolean onFadeTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData);
    static gboolean onAutoHideTimeout(gpointer userData);
    static gboolean onHoverEnter(GtkWidget* widget, GdkEventCrossing* event, gpointer userData);
    static gboolean onHoverLeave(GtkWidget* widget, GdkEventCrossing* event, gpointer userData);
    static void onAdjustmentChanged(GtkAdjustment*, gpointer userData);

private:
    MainWindow* mainWindow = nullptr;
    GtkOverlay* overlay = nullptr;
    Control* control = nullptr;
    std::function<void()> onToggleMode;

    GtkWidget* container = nullptr;
    GtkWidget* innerBox = nullptr;
    GtkWidget* btnPrev = nullptr;
    GtkWidget* btnNext = nullptr;
    GtkWidget* btnZoomOut = nullptr;
    GtkWidget* btnZoomIn = nullptr;
    GtkWidget* prevArea = nullptr;
    GtkWidget* nextArea = nullptr;
    GtkWidget* zoomOutArea = nullptr;
    GtkWidget* zoomInArea = nullptr;
    GtkWidget* sepNavZoom = nullptr;
    GtkWidget* sepZoomFit = nullptr;
    GtkWidget* jumpBackBtn = nullptr;
    GtkWidget* jumpBackSep = nullptr;
    GtkWidget* fitWidthBtn = nullptr;
    GtkWidget* zoom100Btn = nullptr;
    int lastViewportWidth = -1;
    bool syncingFitWidth = false;
    bool syncingZoom100 = false;
    guint jumpBackTimerId = 0;
    size_t jumpBackTargetPage = 0;
    GtkWidget* pageStack = nullptr;
    GtkWidget* pageJumpBtn = nullptr;
    GtkWidget* pageJumpEntry = nullptr;
    GtkWidget* pageLabel = nullptr;
    GtkWidget* zoomLabel = nullptr;
    GtkWidget* zoomPopover = nullptr;
    GtkWidget* customPctLabel = nullptr;
    GtkWidget* layoutSingleBtn = nullptr;
    GtkWidget* layoutPairedBtn = nullptr;
    GtkWidget* saveBtn = nullptr;
    GtkWidget* saveIconArea = nullptr;
    GtkWidget* saveLabel = nullptr;
    GtkWidget* paperSwatchStrip = nullptr;
    GtkWidget* paperPrefixLabel = nullptr;
    GtkWidget* paperLabel = nullptr;
    std::array<GtkWidget*, 4> paperChoiceBtns{};
    std::array<GtkWidget*, 4> paperChoiceAreas{};
    GtkWidget* barLayoutSeg = nullptr;
    GtkWidget* barSingleBtn = nullptr;
    GtkWidget* barPairedBtn = nullptr;
    GtkWidget* barSingleArea = nullptr;
    GtkWidget* barPairedArea = nullptr;
    bool docIsSaved = true;
    bool docHasDisk = false;
    double saveCheckProgress = 1.0;
    gint64 saveCheckStartUs = 0;
    guint saveCheckTickId = 0;
    std::array<GtkWidget*, 4> modeChipButtons{};
    size_t cachedPage = 1;
    size_t cachedPageCount = 1;
    GtkWidget* modeIconArea = nullptr;

    GtkAdjustment* hadj = nullptr;
    GtkAdjustment* vadj = nullptr;
    gulong hadjHandlerId = 0;
    gulong vadjHandlerId = 0;

    bool pointerInside = false;
    bool popoverOpen = false;
    bool suppressed = false;
    bool modeIsDock = false;
    bool searchBarVisible = false;
    bool searchNavigating = false;
    bool hiddenForPenOrSearch = false;
    int searchBarHeight = 0;
    GtkWidget* searchBarWidget = nullptr;
    gulong searchAllocHandlerId = 0;
    gulong searchShowHandlerId = 0;
    gulong searchHideHandlerId = 0;

    double currOpacity = 0.94;
    double fadeFrom = 0.94;
    double fadeTarget = 0.94;
    gint64 fadeStartTimeUs = 0;
    gint64 fadeDurationUs = 140000;
    guint fadeTickId = 0;
    guint hideTimerId = 0;
    guint modeFadeInDelayTimerId = 0;
};
