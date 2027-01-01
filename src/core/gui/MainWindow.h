/*
 * Xournal++
 *
 * The Main window
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <array>    // for array
#include <atomic>   // for atomic_bool
#include <cstddef>  // for size_t
#include <memory>   // for unique_ptr
#include <optional> // for optional
#include <string>   // for string
#include <vector>   // for vector

#include <gdk/gdk.h>      // for GdkDragContext, GdkEvent
#include <glib-object.h>  // for GClosure
#include <glib.h>         // for gpointer, gboolean, gint
#include <gtk/gtk.h>      // for GtkWidget, GtkCheckMenu...

#include "control/ToolEnums.h"
#include "control/WorkspaceModeTypes.h"
#include "util/Color.h"
#include "util/Point.h"
#include "util/XojMsgBox.h"
#include "util/move_only_function.h"
#include "util/raii/GObjectSPtr.h"

#include "GladeGui.h"            // for GladeGui
#include "StudioSpring.h"        // for StudioSpring
#include "ToolbarDefinitions.h"  // for TOOLBAR_DEFINITIONS_LEN

class Control;
class Layout;
class SpinPageAdapter;
class ScrollHandling;
class ToolMenuHandler;
class ToolbarData;
class ToolbarModel;
class XournalView;
class XojPdfRectangle;
class PdfFloatingToolbox;
class FloatingToolbox;
class FloatingHud;
class ModernToolbarAnimator;
class AcademicTranslatePopover;
class EditSelection;
class GladeSearchpath;
class StatusBar;

class Menubar;

typedef std::array<xoj::util::WidgetSPtr, TOOLBAR_DEFINITIONS_LEN> ToolbarWidgetArray;

class MainWindow: public GladeGui {
public:
    MainWindow(GladeSearchpath* gladeSearchPath, Control* control, GtkApplication* parent);
    ~MainWindow() override;

    void populate(GladeSearchpath* gladeSearchPath);

public:
    GMenuModel* getMenuModel() const;

    void show(GtkWindow* parent) override;

    void toolbarSelected(const std::string& id);
    void toolbarSelected(ToolbarData* d);
    ToolbarData* getSelectedToolbar() const;

private:
    const ToolbarData* clearToolbar();
    void loadToolbar(ToolbarData* d);

public:
    /**
     * reloadToolbars reloads the currently selected toolbar
     *
     * This is especially useful when a change in the SettingsDialog should be reflected right away
     */
    void reloadToolbars();

    void updatePageNumbers(size_t page, size_t pagecount, size_t pdfpage);

    void setMaximized(bool maximized);
    bool isMaximized() const;

    void setFullscreen(bool enabled);

    bool isDarkTheme() const;

    XournalView* getXournal() const;

    void setMenubarVisible(bool visible);
    void setSidebarVisible(bool visible);
    void setToolbarVisible(bool visible);

    Control* getControl() const;

    PdfFloatingToolbox* getPdfToolbox() const;
    FloatingToolbox* getFloatingToolbox() const;
    FloatingHud* getFloatingHud() const;
    AcademicTranslatePopover* getTranslatePopover() const;

    WorkspaceMode getWorkspaceMode() const { return workspaceMode; }
    void setWorkspaceMode(WorkspaceMode mode, bool fromStylusAutoWake = false, bool silentToast = false,
                          bool persistForFile = true);
    InputIntent getInputIntent() const { return currentInputIntent; }
    void setInputIntent(InputIntent intent) { currentInputIntent = intent; }

    ToolType getSmartInkToolType() const { return smartInkToolType; }
    ToolType getLastSmartInkDrawTool() const { return lastSmartInkDrawTool; }
    void setSmartInkToolType(ToolType type);
    void togglePenEraserShortcut();
    static bool isRecentWin32TouchpadWheel() noexcept;
    void setHighlighterFlatCapMode(bool flatCap);
    void revealMiniInkBarBriefly();
    void notifySmartInkStrokeStart();
    void notifySmartInkStrokeEnd();
    void hideMiniInkBar(bool immediate = false);

    void setReaderMode(bool enabled, bool fromStylusAutoWake = false);
    void toggleReaderMode();
    bool isReaderMode() const { return workspaceMode == WorkspaceMode::Reading; }
    void showJumpBackChip(size_t fromPageIdx);
    void flashTargetRect(size_t pageIdx, const XojPdfRectangle& pdfRect);
    void refreshAnnotationsSidebar();
    void refreshModeSegment();
    bool isSpacePanHeld() const { return spacePanHeld; }
    enum class RegionCaptureIntent { None = 0, VisionAsk = 1, Ocr = 2 };

    void startAiRegionCaptureMode();
    void startOcrRegionCaptureMode();
    void cancelAiRegionCaptureMode();
    bool isAiRegionCaptureMode() const { return regionCaptureIntent != RegionCaptureIntent::None; }
    bool isOcrRegionCaptureMode() const { return regionCaptureIntent == RegionCaptureIntent::Ocr; }
    bool isVisionAskCaptureMode() const { return regionCaptureIntent == RegionCaptureIntent::VisionAsk; }
    void markSpacePanDragged() { spacePanUsedDrag = true; }
    void syncLassoAiActionBar();
    std::string captureLassoSelectionWithContextPng(EditSelection* sel, size_t& outPageIdx, size_t& outPdfPageNr,
                                                    XojPdfRectangle& outRect, std::string& outFallbackText,
                                                    bool tightCrop = false);
    bool triggerVisionAskForPdfRect(size_t pageIdx, size_t pdfPageNr, const XojPdfRectangle& rect,
                                    const std::string& fallbackText, int wx, int wy);
    void applyFavoritePenSlot(size_t idx);
    void saveCurrentToFavoritePenSlot(size_t idx);
    void syncFavoritePenSelection();
    int getActiveFavoritePenSlot() const { return activeFavoritePenSlot; }
    GtkWidget* getLassoAiPillForTest() const { return lassoAiPillBox; }

    void toggleStudioMode();
    void toggleDarkTheme();
    void toggleMenubarVisibility();
    void setFocusMode(bool enabled);
    void toggleFocusMode();
    bool isFocusMode() const { return focusMode; }
    void updateFloatingExitFocusVisibility();
    void updateHeaderTitle(const std::string& docTitle, bool modified, bool hasDiskPath = true);
    void syncImeForFocus(std::optional<bool> textEditorOverride = std::nullopt, GtkWidget* explicitFocus = nullptr);
    void armSearchFocusGuard(int durationMs = 360);
    bool isStudioDockMode() const { return studioDockMode; }
    bool isTopPillVisible() const;
    int getTopPillClearance() const;
    int getBottomHudClearance() const;
    void notifyToolColorChanged();
    void syncToolbarForToolState(bool animate = true);
    void showQuickToolToast(const std::string& label, Color accentColor, bool isEraser);
    enum class RightAiLayoutTier {
        SplitDualSidebar,       // >= 1440 dp: left & right sidebars side-by-side
        SplitAutoCollapseLeft,  // 1100 ~ 1439 dp: right split docked, auto-collapse left thumbnails
        OverlayDrawer,          // 640 ~ 1099 dp: overlay drawer over full-width PDF canvas
        FullHeightSheet         // < 640 dp: full-height sheet with back-to-doc button
    };

    void setRightAiDrawerVisible(bool visible, GtkWidget* panelWidget = nullptr);
    bool isRightAiDrawerVisible() const { return rightAiDrawerVisible; }
    RightAiLayoutTier getRightAiLayoutTier() const { return rightAiLayoutTier; }
    RightAiLayoutTier computeAiLayoutTierForWidth(int winW) const;
    void syncRightAiResponsiveLayout(bool immediate = false);
    void clampRightAiPanedPosition();
    void ensureRightAiDrawerHealthyWidth();
    void notifyDocumentChanged();
    GtkWidget* getRightAiOverlayBox() const { return rightAiOverlayBox; }
    GtkWidget* getWinXournal() const { return winXournal; }
    void refreshAiHeaderActiveState();
    void refreshQuickSettingsPopover();
    GtkWidget* getQuickSettingsPopover() const { return quickSettingsPopover; }
    double getThemeGlyphProgress() const { return themeGlyphProgress; }
    double getThemeGlyphScale() const { return themeGlyphScale; }
    double getThemeGlyphExtraRot() const { return themeGlyphExtraRot; }
    bool showModalSheet(const std::string& markupMain, const std::string& secondary,
                        const std::vector<XojMsgBox::Button>& buttons,
                        xoj::util::move_only_function<void(int)>& callback);
    void dismissModalSheet(int response);
    bool isModalSheetActive() const { return modalSheetActive; }
    bool isWin32TrueFullscreen() const;
    bool isWin32MaximizedOrFullSnap() const;
    bool isWin32CaptionDragPoint(int clientX, int clientY) const;
    void applyDynamicCssForDpi(double uiScale);
    void handleDpiChanged();
    GtkWidget* getSearchBarRevealer() const { return searchBarRevealer; }
    void updateSearchCardOffset();
    void toggleWin32MaximizeOrRestore();
#ifdef _WIN32
    enum class Win32SnapZone { None, Maximize, Left, Right, TopLeft, BottomLeft, TopRight, BottomRight, Custom };
    void syncWin32WindowCornerPreference(void* hwndPtr);
    void syncWin32WindowState(void* hwndPtr);
    void setWin32CurrentSnapZone(Win32SnapZone z) { currentSnapZone = z; }
    void handleWin32SnapHotkey(unsigned long vkCode);
    void hideSnapPreviewOverlay();
    void updateSnapPreviewToRect(const void* targetRectPtr, Win32SnapZone zone);
    void applyWin32SnapToRect(const void* targetRectPtr, Win32SnapZone zone, bool useMaximizeState = false);
    void animateWin32Minimize();
    void showSnapLayoutFlyoutFromMaxButton();
    void hideSnapLayoutFlyout();
    void hideTopSnapBar();
    bool isWin32SnapFlyoutVisible() const;
    void cancelWin32MaxHoverTimer();
    GtkWidget* getWinMaxButton() const { return winMaxBtn; }
    bool isWin32DraggingCaption() const { return win32DraggingCaption; }
    bool isDestroyingWindow() const { return isDestroying; }
#endif

    void updateScrollbarSidebarPosition();

    void setPageOverviewVisible(bool visible);
    bool isPageOverviewVisible() const { return this->pageOverviewVisible; }
    void cycleSidebarAndPageOverview();

    void setUndoDescription(const std::string& description);
    void setRedoDescription(const std::string& description);

    ToolbarModel* getToolbarModel() const;
    ToolMenuHandler* getToolMenuHandler() const;

    void setDynamicallyGeneratedSubmenuDisabled(bool disabled);

    void updateToolbarMenu();
    void updateColorscheme();

    const ToolbarWidgetArray& getToolbarWidgets() const;
    const char* getToolbarName(GtkToolbar* toolbar) const;

    Layout* getLayout() const;

    [[maybe_unused]] Menubar* getMenubar() const;

    /**
     * Disable kinetic scrolling if there is a touchscreen device that was manually mapped to another enabled input
     * device class. This is required so the GtkScrolledWindow does not swallow all the events.
     */
    void setGtkTouchscreenScrollingForDeviceMapping();
    void setGtkTouchscreenScrollingEnabled(bool enabled);

    /// Infer the window's DPI from available monitor info and use it to set the default zoom value.
    void setDPI() const;

    StatusBar* getStatusBar() const { return statusbar.get(); }
    void applyHeaderCompactForWindowWidth(int winWidth);

private:
    enum class PillScaleTier { Large, Medium, Compact };

    void initXournalWidget();
    void initModernHeaderControls(GtkOverlay* overlay);
    void initFloatingSearchCard(GtkOverlay* overlay);
    void initQuickSettingsPopover(GtkWidget* relativeBtn);
    void initNewWindowPopover(GtkWidget* relativeBtn);
    void refreshNewWindowPopover();
    void refreshUndoRedoGlyphs();
    void refreshWinMaximizeGlyph();
    void openPathInNewOrCurrentWindow(const fs::path& path);
    void spawnNewXournalWindow(const fs::path& path) const;
    void installWin32BorderlessSubclass();
    void uninstallWin32BorderlessSubclass();
    void updateTrueFullscreenState();
    void updateTopPillVisibility();
    void scheduleTopPillScaleTierForWidth(int vpWidth);
    void applyTopPillScaleTier(PillScaleTier tier);
    bool isReduceMotionEnabled() const;
    void stopSidebarAnimation();
    void finalizeSidebarHide();
    void stopThemeRevealAnimation();
    void stopThemeGlyphAnimation();
    void startThemeGlyphAnimation(bool toDark);
    void stopToolToastAnimation();
    void stopModalSheetAnimation();
    void stopTargetPulse();
    void stopModeSegAnimations();
    void initLassoAiPill(GtkOverlay* overlay);
    void stopLassoAiAnim();
    void triggerLassoAiAction(int mode);
    static gboolean onCanvasOverlayChildPosition(GtkOverlay* overlay, GtkWidget* widget, GdkRectangle* alloc,
                                                gpointer userData);
    void initModalSheetOverlay(GtkOverlay* overlay);

    void createToolbar();

    /**
     * Update the position of the separator in the paned container, adjusting it to the saved sidebar width.
     * @param contentWidth should be the width of the paned container. The caller should retrieve the width
     * of the container before any modifications to it, as that will reset its allocation.
     */
    void updatePanedPosition(int contentWidth);

    /**
     * Window close Button is pressed
     */
    static bool deleteEventCallback(GtkWidget* widget, GdkEvent* event, Control* control);

    /**
     * Window is maximized/minimized
     */
    static void windowMaximizedCallback(GObject* window, GParamSpec*, MainWindow* win);

    /**
     * Callback for drag & drop files
     */
    static void dragDataRecived(GtkWidget* widget, GdkDragContext* dragContext, gint x, gint y, GtkSelectionData* data,
                                guint info, guint time, MainWindow* win);

    static gboolean onCaptionButtonPress(GtkWidget* widget, GdkEventButton* event, gpointer userData);
    static gboolean onCaptionMotion(GtkWidget* widget, GdkEventMotion* event, gpointer userData);
    static gboolean onCaptionButtonRelease(GtkWidget* widget, GdkEventButton* event, gpointer userData);
    static gboolean onDocTabDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onPlusBtnDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onWinCtrlDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onHeaderLeftGlyphDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onSidebarAnimTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData);
    static gboolean onThemeRevealDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onThemeRevealTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData);
    static gboolean onThemeGlyphTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData);
    static gboolean onToolToastTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData);
    static gboolean onToolToastDotDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static bool handleCustomSheetRequest(GtkWindow* targetWin, const std::string& markupMain,
                                         const std::string& secondary, const std::vector<XojMsgBox::Button>& buttons,
                                         xoj::util::move_only_function<void(int)>& callback);
    static gboolean onModalScrimDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onModalCardDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onModalScrimSwallowEvent(GtkWidget* widget, GdkEvent* event, gpointer userData);
    static gboolean onModalSheetTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData);
    static void onModalButtonClicked(GtkButton* btn, gpointer userData);

    /**
     * Load Overall CSS file with custom icons, other styling and potentially, user changes
     */
    static void loadMainCSS(GladeSearchpath* gladeSearchPath, const gchar* cssFilename);
    static void reloadScaledMainCSS(double uiScale);

private:
    Control* control;

    std::unique_ptr<XournalView> xournal;
    GtkWidget* winXournal = nullptr;
    std::unique_ptr<ScrollHandling> scrollHandling;

    std::atomic_bool gtkTouchscreenScrollingEnabled{true};

    std::unique_ptr<PdfFloatingToolbox> pdfFloatingToolBox;
    std::unique_ptr<FloatingToolbox> floatingToolbox;
    std::unique_ptr<FloatingHud> floatingHud;
    std::vector<std::unique_ptr<ModernToolbarAnimator>> toolbarAnimators;

    GtkWidget* headerBarRevealer = nullptr;
    GtkWidget* appMenubarRevealer = nullptr;
    GtkWidget* headerBarOverlay = nullptr;
    GtkWidget* headerLeftCluster = nullptr;
    GtkWidget* docTabStripBox = nullptr;
    GtkWidget* docTabCard = nullptr;
    GtkWidget* docTabIconArea = nullptr;
    GtkWidget* captionDragBox = nullptr;
    GtkWidget* btnNewWindowPlus = nullptr;
    GtkWidget* newWindowPopover = nullptr;
    GtkWidget* newWindowRecentBox = nullptr;
    GtkWidget* brandIconArea = nullptr;
    GtkWidget* sidebarToggleIconArea = nullptr;
    GtkWidget* saveStatusIconArea = nullptr;
    GtkWidget* undoIconArea = nullptr;
    GtkWidget* redoIconArea = nullptr;
    GtkWidget* searchIconArea = nullptr;
    GtkWidget* winMinBtn = nullptr;
    GtkWidget* winMaxBtn = nullptr;
    GtkWidget* winCloseBtn = nullptr;
    GtkWidget* winMaxIconArea = nullptr;
    GtkWidget* lbHeaderDocTitle = nullptr;
    GtkWidget* btnHeaderSave = nullptr;
    GtkWidget* btnHeaderMode = nullptr;
    GtkWidget* btnHeaderTheme = nullptr;
    GtkWidget* btnHeaderSettings = nullptr;
    GtkWidget* settingsIconArea = nullptr;
    GtkWidget* quickSettingsPopover = nullptr;
    GtkWidget* qsChkMousePan = nullptr;
    GtkWidget* qsChkEraserAutoBack = nullptr;
    GtkWidget* qsChkHoldStraight = nullptr;
    GtkWidget* qsChkAutoTrans = nullptr;
    GtkWidget* qsChkMenubar = nullptr;
    GtkWidget* qsChkDarkAutoPaper = nullptr;
    GtkWidget* qsThemeBtns[2]{};
    GtkWidget* qsPenBehBtns[3]{};
    GtkWidget* qsLayoutBtns[2]{};
    GtkWidget* qsPaperDots[4]{};
    bool qsSyncing = false;
    GtkWidget* insertToolsToolItem = nullptr;
    GtkWidget* insertToolsBtn = nullptr;
    GtkWidget* insertToolsPopover = nullptr;
    GtkWidget* insertToolsIconArea = nullptr;
    void ensureModernToolbarInsertMenu();
    void syncInsertToolsButtonState();
    GtkWidget* rightAiPaned = nullptr;
    GtkWidget* rightAiDrawerBox = nullptr;
    GtkWidget* rightAiOverlayBox = nullptr;
    GtkWidget* rightAiPanelWidget = nullptr;
    bool rightAiDrawerVisible = false;
    bool rightAiPanedInitDone = false;
    bool clampingRightAiPaned = false;
    RightAiLayoutTier rightAiLayoutTier = RightAiLayoutTier::SplitDualSidebar;
    bool preAiSidebarSaved = false;
    bool preAiSidebarWasVisible = false;
    bool internalAiSidebarToggle = false;
    guint rightAiRelayoutIdleId = 0;
    int lastRightAiRelayoutWinW = 0;
    int hudDefaultMarginEnd = 16;
    // Right AI drawer animation state (shared quartic ease-out curve with left sidebar)
    bool rightAiAnimating = false;
    bool rightAiClosingAnim = false;
    int rightAiAnimFromW = 0;
    int rightAiAnimToW = 0;
    int rightAiAnimTargetPanW = 0;
    int rightAiSplitCurVisW = 0;
    int rightAiSplitTargetW = 0;
    int rightAiOverlayCurVisW = 0;
    int rightAiOverlayTargetW = 0;
    bool pendingRightAiRelayout = false;
    double rightAiSheetSlideProgress = 1.0;
    bool rightAiAnimOverlayMode = false;
    bool rightAiAnimSheetMode = false;
    bool hudSuppressedBySheet = false;
    gint64 rightAiAnimStartUs = 0;
    gint64 rightAiAnimDurationUs = 210000;
    guint rightAiAnimTickId = 0;
    gint64 lastSharedAnimFrameCounter = -1;
    gint64 lastSharedAnimTimestampUs = 0;
    int queryPanedHandleSize(GtkWidget* paned) const;
    int computeExpectedRightAiPanedAvailWidth(gint64 frameTimeUs) const;
    gint64 resolveSharedAnimNowUs(GdkFrameClock* clock);
    void refreshCanvasChromeAfterDrawerSettle();
    void stopRightAiAnimation();
    void finalizeRightAiHide();
    void applyRightAiOverlayWidth(int width);
    void startRightAiWidthAnim(int fromW, int toW, int panW, bool overlayMode, bool sheetMode, gint64 durationUs,
                               gint64 sharedStartUs = 0);
    static gboolean onRightAiAnimTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData);

    // Floating Lasso-to-AI action capsule over active EditSelection
    GtkWidget* lassoAiPillBox = nullptr;
    bool lassoAiVisible = false;
    bool lassoAiShowing = false;
    double lassoAiOpacity = 0.0;
    double lassoAiFromOpacity = 0.0;
    double lassoAiSlideProgress = 1.0;
    int lassoAiLastOffsetPx = 0;
    gint64 lassoAiAnimStartUs = 0;
    guint lassoAiAnimTickId = 0;
    int lassoAiAnchorX = 0;
    int lassoAiAnchorY = 0;
    int lassoAiAnchorBottomY = 0;
    int lassoAiLockedSide = 0;  // +1 below, -1 above
    gulong lassoHAdjId = 0;
    gulong lassoVAdjId = 0;
    GtkAdjustment* lassoHAdj = nullptr;
    GtkAdjustment* lassoVAdj = nullptr;
    GtkWidget* floatingExitFocusBtn = nullptr;
    GtkWidget* searchBarRevealer = nullptr;
    GtkWidget* searchBarWidget = nullptr;
    gint64 searchFocusGuardUntilUs = 0;
    GtkWidget* headerRightControls = nullptr;
    bool gtkFullscreenRequested = false;
#ifdef _WIN32
    bool win32TrueFullscreen = false;
    bool savedBeforeFsZoomed = false;
    int savedBeforeFsLeft = 100;
    int savedBeforeFsTop = 80;
    int savedBeforeFsWidth = 1520;
    int savedBeforeFsHeight = 980;
    Win32SnapZone currentSnapZone = Win32SnapZone::None;
    Win32SnapZone previewSnapZone = Win32SnapZone::None;
    bool win32DraggingCaption = false;
    int dragGrabOffsetX = 0;
    int dragGrabOffsetY = 0;
    int savedFloatingLeft = 160;
    int savedFloatingTop = 90;
    int savedFloatingWidth = 1520;
    int savedFloatingHeight = 980;
    void* snapPreviewHwnd = nullptr;
    void* snapFlyoutHwnd = nullptr;
    void* windowAnimHwnd = nullptr;
    guint maxHoverTimerId = 0;
    unsigned long lastWin32CornerPref = 0;
#endif
    bool docModified = false;
    bool docHasDiskPath = false;
    std::string docFileExt = ".pdf";
    std::string currentRawDocTitle = "未命名笔记.pdf";
    void refreshHeaderDocTitleLabel();
    int headerCompactTier = -1;
    bool canUndoCached = false;
    bool canRedoCached = false;
    bool captionDragPending = false;
    double captionDragStartX = 0.0;
    double captionDragStartY = 0.0;
    std::string currentDocTooltip;
    GtkWidget* lbSidebarPageCount = nullptr;
    GtkWidget* topPillShelf = nullptr;
    GtkWidget* topPillRevealer = nullptr;
    GtkWidget* topPillContainer = nullptr;
    GtkWidget* pillExitFocusRevealer = nullptr;
    GtkWidget* pillExitFocusBox = nullptr;
    PillScaleTier pillScaleTier = PillScaleTier::Large;
    guint pillResizeIdleId = 0;
    GtkWidget* modeToggleIconArea = nullptr;
    GtkWidget* themeToggleIconArea = nullptr;
    GtkWidget* menuToggleIconArea = nullptr;
    GtkWidget* focusToggleIconArea = nullptr;
    GtkOverlay* mainOverlayWidget = nullptr;
    GtkOverlay* workspaceOverlayWidget = nullptr;
    GtkOverlay* canvasOverlayWidget = nullptr;
    std::unique_ptr<class PageGridOverview> pageGridOverview;
    bool pageOverviewVisible = false;
    void updateSidebarToggleButtonVisual();

    // Circular theme reveal overlay animation state
    GtkWidget* themeRevealArea = nullptr;
    cairo_surface_t* themeSnapshotSurface = nullptr;
    double themeRevealOriginX = 0.0;
    double themeRevealOriginY = 0.0;
    double themeRevealMaxRadius = 0.0;
    double themeRevealProgress = 1.0;
    bool themeRevealToDark = false;
    gint64 themeRevealStartUs = 0;
    gint64 themeRevealDurationUs = 360000;
    guint themeRevealTickId = 0;

    // Sun <-> Moon rotational morph state (0.0 = moon, 1.0 = sun)
    bool themeGlyphInitialized = false;
    double themeGlyphProgress = 0.0;
    double themeGlyphFrom = 0.0;
    double themeGlyphTarget = 0.0;
    double themeGlyphScale = 1.0;
    double themeGlyphExtraRot = 0.0;
    gint64 themeGlyphStartUs = 0;
    guint themeGlyphTickId = 0;

    // Quick tool-switch micro-toast state
    GtkWidget* toolToastWidget = nullptr;
    GtkWidget* toolToastDot = nullptr;
    GtkWidget* toolToastLabel = nullptr;
    Color toolToastColor{0xFF295FCFU};
    bool toolToastIsEraser = false;
    int toolToastBaseMarginTop = 0;
    int toolToastLastMarginTop = -1;
    StudioSpring::State toolToastDotScale{1.0, 0.0, 1.0};
    gint64 toolToastLastUs = 0;
    gint64 toolToastStartUs = 0;
    gint64 toolToastPulseLastUs = 0;
    guint toolToastTickId = 0;

    // Persistent interactive Draw Line mode badge at canvas top-center
    GtkWidget* drawModeBadgeBtn = nullptr;
    GtkWidget* drawModeBadgeIcon = nullptr;
    GtkWidget* drawModeBadgeLabel = nullptr;
    Color drawModeBadgeColor{0xFF222F40U};
    bool drawModeBadgeIsHl = false;
    int lastSyncedPaletteMode = -1;  // -1=unset, 0=pen, 1=highlighter
    int lastSyncedHideSizes = -1;    // -1=unset, 0=shown, 1=hidden

    // Dual mode (WorkspaceMode separated from transient InputIntent) & SmartInk mini bar
    WorkspaceMode workspaceMode = WorkspaceMode::Handwriting;
    InputIntent currentInputIntent = InputIntent::Idle;
    ToolType smartInkToolType = TOOL_PEN;
    ToolType lastSmartInkDrawTool = TOOL_PEN;
    bool spacePanHeld = false;
    void releaseSpacePan();
    int toolBeforeReaderMode = 0;
    int penDrawingTypeBeforeReader = 0;
    int hlDrawingTypeBeforeReader = 0;

    // Scheme A sliding segmented control state (0.0 = Reading/left, 1.0 = Handwriting/right)
    GtkWidget* modeSegmentEventBox = nullptr;
    GtkWidget* modeSegmentArea = nullptr;
    GtkWidget* headerModeSep = nullptr;
    int modeSegHoverSide = -1;
    int modeSegTier = 0;
    double appliedUiDpiScale = -1.0;
    double modeSegProgress = 1.0;
    StudioSpring::State modeSegSpring{1.0, 0.0, 1.0};
    gint64 modeSegLastFrameUs = 0;
    double modeSegAnimFrom = 1.0;
    double modeSegAnimTarget = 1.0;
    gint64 modeSegAnimStartUs = 0;
    guint modeSegAnimTickId = 0;
    StudioSpring::State modeSegTempInkPop{1.0, 0.0, 1.0};
    gint64 modeSegTempInkLastUs = 0;
    double modeSegTempInkGlow = 0.0;
    double modeSegTempInkGlowFrom = 0.0;
    double modeSegTempInkPulse = 0.0;
    gint64 modeSegTempInkPulseStartUs = 0;
    gint64 modeSegTempInkStartUs = 0;
    guint modeSegTempInkHoldTimerId = 0;
    guint modeSegTempInkTickId = 0;

    // Top floating pill island coordinated slide animation (Float spring drop-in / 125ms monotonic hide)
    double topPillAnimOpacity = 1.0;
    double topPillAnimMargin = 10.0;
    double topPillSlideOffsetPx = 0.0;
    int lastAllocatedTopPillOffset = 0;
    double topPillFromOpacity = 1.0;
    double topPillTargetOpacity = 1.0;
    double topPillFromMargin = 10.0;
    double topPillTargetMargin = 10.0;
    double topPillAnimDelayMs = 0.0;
    double topPillAnimDurationMs = 160.0;
    gint64 topPillAnimStartUs = 0;
    guint topPillAnimTickId = 0;
    bool topPillTargetVisible = true;

    void startModeSegSliderAnim(double target, bool immediate);
    void startTopPillSlideAnim(bool show, bool immediate);
    void stopTopPillSlideAnim();
    void applyHeaderModeSegLayoutForTier(int tier);
    void setModeSegTempInkActive(bool active);
    static gboolean onModeSegmentDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);

    // Pure-overlay mini floating ink bar for SmartInk in Reading mode (zero canvas reflow)
    GtkWidget* miniInkEventBox = nullptr;
    GtkWidget* miniInkBarBox = nullptr;
    GtkWidget* miniBtnPen = nullptr;
    GtkWidget* miniBtnHl = nullptr;
    GtkWidget* miniBtnEraser = nullptr;
    GtkWidget* miniToolAreas[3]{};
    GtkWidget* miniHlCapRevealer = nullptr;
    GtkWidget* miniHlCapBox = nullptr;
    GtkWidget* miniBtnHlRect = nullptr;
    GtkWidget* miniBtnHlRound = nullptr;
    GtkWidget* miniHlRectArea = nullptr;
    GtkWidget* miniHlRoundArea = nullptr;
    GtkWidget* miniColorBtns[3]{};
    GtkWidget* miniColorAreas[3]{};
    bool miniInkVisible = false;
    bool miniInkStrokeActive = false;
    bool miniInkHovered = false;
    double miniInkOpacity = 0.0;
    double miniInkStartOpacity = 0.0;
    double miniInkTargetOpacity = 0.0;
    double miniInkHideFromOffset = 0.0;
    double miniInkHideTargetOffset = 0.0;
    StudioSpring::State miniInkSlideSpring{};
    int lastAllocatedMiniInkOffset = 0;
    gint64 miniInkLastFrameUs = 0;
    gint64 miniInkAnimStartUs = 0;
    double miniInkAnimDurationMs = 150.0;
    guint miniInkAnimTickId = 0;
    guint miniInkAutoHideTimerId = 0;

    // Liquid sliding capsule & StudioSpring::Pop tactile animations inside miniInkBarBox
    StudioSpring::State miniPillCenterX{};
    StudioSpring::State miniPillWidth{};
    bool miniPillPrimed = false;
    StudioSpring::State miniToolLift[3]{};
    StudioSpring::State miniToolScale[3]{{1.0, 0.0, 1.0}, {1.0, 0.0, 1.0}, {1.0, 0.0, 1.0}};
    bool miniToolPressed[3]{};
    StudioSpring::State miniCapScale[2]{{1.0, 0.0, 1.0}, {1.0, 0.0, 1.0}};
    StudioSpring::State miniSwatchScale[3]{{1.0, 0.0, 1.0}, {1.0, 0.0, 1.0}, {1.0, 0.0, 1.0}};
    StudioSpring::State miniSwatchMorphSpring{};
    guint miniBarInnerTickId = 0;
    gint64 miniBarInnerLastUs = 0;
    int lastMiniActiveToolIdx = 0;

    void initMiniInkBar(GtkOverlay* overlay);
    void startMiniInkAnim(double targetOpacity, double targetMarginTop, double durationMs);
    void stopMiniInkAnim();
    void stopMiniBarInnerAnim();
    void ensureMiniBarInnerTick();
    void triggerMiniToolPop(int idx, double impulseVel = 3.0);
    void refreshMiniInkBarUi();
    GtkWidget* favPenCluster = nullptr;
    GtkWidget* favPenBtns[4]{};
    GtkWidget* favPenAreas[4]{};
    guint favPenTickIds[4]{};
    int activeFavoritePenSlot = -1;
    void initFavoritePenCluster();
    void swapFavoritePenSlots(size_t a, size_t b);
    void openFavoritePenEditor(size_t idx, GtkWidget* anchorWidget);
    void initTargetPulseOverlay(GtkOverlay* overlay);
    guint favLongPressTimerId = 0;
    size_t favLongPressSlot = 0;
    bool favLongPressTriggered = false;
    GtkWidget* targetPulseArea = nullptr;
    size_t targetPulsePageIdx = 0;
    double targetPulseX1 = 0.0;
    double targetPulseY1 = 0.0;
    double targetPulseX2 = 0.0;
    double targetPulseY2 = 0.0;
    gint64 targetPulseStartUs = 0;
    guint targetPulseTickId = 0;
    GtkWidget* btnHeaderTranslate = nullptr;
    GtkWidget* btnHeaderOcr = nullptr;
    GtkWidget* btnHeaderAi = nullptr;
    RegionCaptureIntent regionCaptureIntent = RegionCaptureIntent::None;
    bool spacePanUsedDrag = false;
    guint btnHeaderAiLongPressTimerId = 0;
    bool btnHeaderAiLongPressFired = false;
    std::shared_ptr<bool> aliveToken = std::make_shared<bool>(true);
    std::unique_ptr<AcademicTranslatePopover> translatePopover;
    GtkWidget* jumpBackChipBtn = nullptr;
    guint jumpBackHideTimerId = 0;
    size_t jumpBackTargetPage = 0;

    // Native borderless in-window modal sheet state
    GtkWidget* modalScrimEventBox = nullptr;
    GtkWidget* modalCardBox = nullptr;
    GtkWidget* modalTitleLabel = nullptr;
    GtkWidget* modalBodyLabel = nullptr;
    GtkWidget* modalButtonRow = nullptr;
    GtkWidget* modalDefaultBtn = nullptr;
    bool modalSheetActive = false;
    bool modalGrabbed = false;
    bool modalHasCancel = false;
    int modalCancelResponse = GTK_RESPONSE_CANCEL;
    bool modalHasDefault = false;
    int modalDefaultResponse = GTK_RESPONSE_OK;
    double modalAnimAlpha = 0.0;
    gint64 modalAnimStartUs = 0;
    guint modalAnimTickId = 0;
    xoj::util::move_only_function<void(int)> modalCallback;

    bool studioDockMode = false;
    bool focusMode = false;
    bool preFocusSidebarVisible = true;
    bool preFocusMenubarVisible = false;

    // Sidebar slide drawer animation state
    bool sidebarAnimating = false;
    bool sidebarTargetVisible = true;
    int sidebarAnimFromW = 0;
    int sidebarAnimToW = 0;
    int sidebarSavedWidth = 250;
    int sidebarAnimContentW = 0;
    gint64 sidebarAnimStartUs = 0;
    gint64 sidebarAnimDurationUs = 240000;
    guint sidebarAnimTickId = 0;

    // Toolbars
    std::unique_ptr<ToolMenuHandler> toolbar;
    ToolbarData* selectedToolbar = nullptr;

    std::unique_ptr<Menubar> menubar;

    bool maximized = false;
    bool darkMode = false;
    bool modifiedGtkSettingsTheme = false;
    GtkCssProvider* darkPopupCssProvider = nullptr;

    ToolbarWidgetArray toolbarWidgets;

    bool sidebarVisible = true;
    bool isDestroying = false;

    /// The last monitor the window has been moved to -- used for setting dpi
    GdkMonitor* lastMonitor = nullptr;

    xoj::util::WidgetSPtr boxContainerWidget;
    xoj::util::WidgetSPtr panedContainerWidget;
    xoj::util::WidgetSPtr mainContentWidget;
    xoj::util::WidgetSPtr sidebarWidget;
    std::unique_ptr<StatusBar> statusbar;
};
