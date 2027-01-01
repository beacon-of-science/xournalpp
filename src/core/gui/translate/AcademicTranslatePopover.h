#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <gtk/gtk.h>

#include "InkPromptPad.h"
#include "gui/StudioSpring.h"
#include "model/PageRef.h"
#include "pdf/base/XojPdfPage.h"
#include "translate/AcademicTextCleaner.h"
#include "translate/TranslationEngine.h"

class Control;
class MainWindow;
class XojPage;

class AcademicTranslatePopover {
public:
    enum class PanelMode {
        Translate,
        AiAssistant,
    };

    AcademicTranslatePopover(MainWindow* mainWindow, GtkOverlay* overlay, Control* control);
    ~AcademicTranslatePopover();

    AcademicTranslatePopover(const AcademicTranslatePopover&) = delete;
    AcademicTranslatePopover& operator=(const AcademicTranslatePopover&) = delete;

    /// Translates a PDF text selection (clean & minimalist floating card right beside selection).
    void showForSelection(size_t pageIdx, size_t pdfPageNr, const std::string& rawText,
                          const XojPdfRectangle& anchorRect, int widgetX, int widgetY);

    /// Opens AI Assistant directly for a PDF text selection (with auto-context & quick prompt chips).
    void showAiForSelection(size_t pageIdx, size_t pdfPageNr, const std::string& rawText,
                            const XojPdfRectangle& anchorRect, int widgetX, int widgetY,
                            bool autoSendDefault = true);

    /// Handles Alt+drag or single-shot region snapshot (PDF + handwriting overlay) for multimodal AI Q&A / OCR.
    void showVisionSelection(size_t pageIdx, size_t pdfPageNr, const std::string& pngBase64,
                             const std::string& fallbackText, const XojPdfRectangle& anchorRect,
                             int widgetX, int widgetY, bool autoSendDefault = false, bool autoOcr = false);

    /// Opens the compact quick-lookup panel (search box + local/online toggle + auto-translate switch).
    void showSettingsOnly();

    /// Opens the AI Assistant home card (document summary / page explanation / region capture / free chat).
    void showAiHome();

    /// Programmatic helpers (used by shortcuts and offscreen verification harness).
    void triggerAiDocSummary();
    void triggerAiDeepDocSummary();
    void triggerAiSymbolGenealogy();
    void resumeFromMarginAnchor(size_t pageIdx, const std::string& quote, const std::string& noteBody,
                                const XojPdfRectangle& anchorRect);
    void onDocumentChanged();
    void onResponsiveTierChanged(int tierInt);
    void onDockedCloseAnimationFinished();
    void prepareForShutdown();
    void triggerAiPageSummary();

    /// Shared rich-text Markdown & math formatter used by both AI panel and margin AI sparkle anchor popovers.
    static void populateRichTextBuffer(GtkTextBuffer* buffer, const std::string& text, bool dark,
                                       size_t maxDocPages = 0);
    bool sendAiUserPrompt(const std::string& promptText,
                          AcademicTranslate::AiTaskKind taskKind = AcademicTranslate::AiTaskKind::FreeChat,
                          const std::string& imageB64Override = {},
                          const std::string& displayTextOverride = {},
                          bool isInkPromptTurn = false,
                          const std::string& inkTypedSupplement = {});
    void setAiConfigDrawerVisible(bool show);
    void openAiConfigInDrawer();
    void testAiConnectionNow();
    void setDockedModeForTest(bool dock) { setDockedMode(dock, true); }
    void setAiFontScaleTierForTest(int tier);
    GtkWidget* getCardWidget() const { return this->card; }
    GtkWidget* getDockedPanelWidget() const { return this->card; }
    GtkWidget* getAiWelcomeBoxForTest() const { return this->aiWelcomeBox; }
    GtkWidget* getAiConfigBoxForTest() const { return this->aiConfigBox; }
    GtkWidget* getAiTranscriptScrollForTest() const { return this->aiTranscriptScroll; }
    GtkWidget* getAiCoverageStripForTest() const { return this->aiCoverageStripArea; }
    const std::set<size_t>& getAiAnalyzedPagesForTest() const { return this->aiAnalyzedPages1Based; }
    std::string getActiveDocSessionKeyForTest() const { return this->activeDocSessionKey; }
    size_t getAiHistoryCountForTest() const { return this->aiHistory.size(); }
    void injectStreamingDeltaForTest(const std::string& delta);
    void setAiHistoryTurnForTest(const std::string& role, const std::string& text);
    bool isAiMode() const { return this->panelMode == PanelMode::AiAssistant; }
    void syncInkPadEraserMode(bool isEraser);
    bool isInkPadVisible() const;

    void hide();
    void hideIfUnpinned();
    bool isVisible() const;
    bool isPinned() const { return this->pinnedRight; }

    /// Refreshes card spacing and scroll limits after a DPI/monitor change.
    void refreshDpiMetrics();

    /// Refreshes GtkTextTag foreground/background colors after a light/dark theme change.
    void refreshThemeColors();

    /// Invoked whenever a user clicks "存为便签" so UI/sidebar refreshes immediately.
    void setOnNoteSaved(std::function<void()> cb);

private:
    void buildUi();
    void buildAiUi(GtkWidget* refWin);
    void buildDockedPanel();
    void applyPanelModeUi(bool allowTransition = true);
    void syncDockedPanelContent();
    void prepareDockedStyleBeforeOpen();
    void detachDockedCardToOverlay();
    void setDockedMode(bool dock, bool reopenFloating = true);
    void ensureScrollListeners();
    void disconnectScrollListeners();
    bool computeSelectionOverlayGeometry(GdkRectangle& outSelRect, GdkRectangle& outVpRect) const;
    void updateOverlayPlacement();
    void syncModeAndTogglesFromSettings();
    void syncAiConfigUiFromSettings();
    void applyAiProviderConfigUi(const AcademicTranslate::AiProviderPreset& preset);
    void saveAiConfigFromUi();
    void updateAiProviderChip();
    void refreshAiContextUi();
    void refreshAiCoverageStrip();
    void recordAnalyzedPage1(size_t page1Based);
    void recordAnalyzedPages1(const std::vector<size_t>& pages1Based);
    void stopCardRevealAnim();
    void animateFloatingCardShow();
    void animateFloatingCardHide();
    bool isReduceMotionEnabled() const;
    size_t getCurrentDocPageCount() const;
    void updateAiThumbPixbuf(const std::string& pngBase64);
    void renderFormattedAiTranscript(GtkTextBuffer* buffer, bool streaming);
    void beginAiStreamingTranscript(GtkTextBuffer* buffer);
    void appendAiStreamingDelta(GtkTextBuffer* buffer, const std::string& delta, bool forceFormat = false);
    void appendAiReasoningDelta(GtkTextBuffer* buffer, const std::string& reasoningDelta);
    void collapseAiReasoningPreview(GtkTextBuffer* buffer);
    void refreshAiSpeedPresetsForProvider(const std::string& providerId);
    void finalizeAiStreamingTranscript(GtkTextBuffer* buffer, const std::string& finalAssistantText);
    void cancelAiStreamFormatTimer();
    void scheduleAiStreamFormatFlush();
    void scrollTranscriptToEndIfPinned(GtkWidget* scroll, GtkWidget* view, GtkTextBuffer* buffer);
    void refreshAiPageJumpChips(const std::string& latestText);
    void refreshAiStreamingControls();
    bool currentProviderSupportsVision() const;
    void syncAiInkToggleButtonUi();
    void submitAiPromptFromUi();
    std::string getAiPromptText() const;
    void clearAiPromptText();
    void focusAiPromptInput();
    void setAiPromptPlaceholder(const char* text);
    void updateAiPromptHeight();
    void updateAiPromptPlaceholderVisibility();
    bool archiveOrSyncCurrentAiThread();
    void flushPendingArchiveRetries();
    void stagePendingArchiveRetry(uint64_t clientKey, int64_t existingId, const std::string& docKey,
                                  const std::string& docName, int pageNum1Based, const std::string& title,
                                  const std::string& providerBadge,
                                  const std::vector<AcademicTranslate::AiChatTurn>& turns);
    std::string computeActiveDocDisplayName() const;
    std::string deriveActiveThreadTitle() const;
    void buildAiHistoryPage(GtkWidget* refWin);
    void refreshAiHistoryList();
    void openAiHistoryView(bool show);
    void openSavedAiThread(int64_t threadId);
    void dismissPanelForRegionCaptureIfBlocking();
    void refreshOcrCardUi();
    std::string renderOcrRegionPng(const PageRef& targetPage, const XojPdfRectangle& anchorRect) const;
    void startIndependentOcr(size_t pageIdx, size_t pdfPageNr, const std::string& pngBase64,
                             const std::string& fallbackText, const XojPdfRectangle& anchorRect);
    void resetAiConversation(bool keepContext);
    std::string computeActiveDocSessionKey() const;
    void ensureDocumentSessionSynced();
    void connectTranscriptScrollWatcher(GtkWidget* scroll);
    void renderAndPreserveTranscriptScroll(GtkWidget* scroll, GtkWidget* view, GtkTextBuffer* buffer, bool streaming);
    bool hasUsableAiConfig(std::string* outMissingReason = nullptr) const;
    void executeCurrentTranslation(bool bypassCache = false, bool fetchOnlineDictExtra = false);
    void setResultText(const std::string& text);
    void appendResultDelta(const std::string& delta);
    void setHeaderBadge(const std::string& text, bool isError = false, bool isOk = false);
    void setSourceMeta(const std::string& text);
    void schedulePostLayoutRelocate();
    void ensureAiTextTags(GtkTextBuffer* buffer);
    void cycleAiFontScale();
    static gboolean onCardDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    void saveTextToStickyNote(const std::string& noteBody, const std::string& quoteOverride,
                              const std::string& undoLabel, bool isTranslation);
    void insertTextToCanvas(const std::string& bodyText);
    void insertTextToCanvas(const std::string& bodyText, size_t targetPageIdx, const XojPdfRectangle& anchorRect,
                            bool useTargetAnchor, const std::weak_ptr<XojPage>* requiredSourcePage = nullptr);
    void jumpToDocumentPage(size_t page1Based);

    static gboolean onOverlayPosition(GtkOverlay* overlay, GtkWidget* widget, GdkRectangle* alloc, gpointer userData);
    static void onScrollAdjChanged(GtkAdjustment*, gpointer userData);
    static gboolean onDragPress(GtkWidget* w, GdkEventButton* ev, gpointer userData);
    static gboolean onDragMotion(GtkWidget* w, GdkEventMotion* ev, gpointer userData);
    static gboolean onDragRelease(GtkWidget* w, GdkEventButton* ev, gpointer userData);

private:
    MainWindow* mainWindow = nullptr;
    GtkOverlay* overlay = nullptr;
    Control* control = nullptr;
    AcademicTranslate::TranslationEngine engine;
    AcademicTranslate::TranslationEngine ocrEngine;
    std::function<void()> onNoteSaved;

    struct PerDocAiSession {
        std::vector<AcademicTranslate::AiChatTurn> history;
        std::string lastResponseText;
        std::string sourceBadge;
        std::string contextOverview;
        std::set<size_t> analyzedPages1Based;
    };

    struct PendingArchiveRetry {
        uint64_t clientKey = 0;
        int64_t existingId = 0;
        std::string docKey;
        std::string docName;
        int pageNum1Based = 0;
        std::string title;
        std::string providerBadge;
        std::vector<AcademicTranslate::AiChatTurn> turns;
    };

    PanelMode panelMode = PanelMode::Translate;
    bool aiStreaming = false;
    bool aiConfigOpen = false;
    bool aiHistoryOpen = false;
    bool aiHistoryAllDocs = false;
    bool aiHistoryDirtyForArchive = false;
    bool aiEditingConfig = false;
    bool aiAdvancedOpen = false;
    bool aiKeyVisible = false;
    int64_t activeAiThreadId = 0;
    uint64_t nextAiThreadClientKey = 1;
    uint64_t activeAiThreadClientKey = 1;
    std::string activeDocDisplayName;
    std::string lastShownAiProvider;
    std::string draftHttpBase;
    std::string draftHttpTextModel;
    std::string draftHttpVisionModel;
    std::string draftCliCommand;
    std::string draftCliTextModel;
    std::string draftCliVisionModel;
    bool aiHasActiveContextCard = false;
    bool aiAutoScrollPinned = true;
    bool suppressTranscriptScrollSignal = false;
    bool dockedClosing = false;
    int responsiveTierInt = 0;
    uint64_t docSwitchEpoch = 0;
    uint64_t aiSessionEpoch = 0;
    uint64_t untitledDocSeq = 1;
    std::vector<PendingArchiveRetry> pendingArchiveRetries;
    std::string activeDocSessionKey;
    std::unordered_map<std::string, PerDocAiSession> savedDocSessions;
    std::vector<std::string> savedDocOrder;
    std::string aiStatusText;
    std::string aiSourceBadge;
    std::string aiContextOverview;
    std::string aiContextSnippet;
    std::string aiPendingImageB64;
    std::string aiLastResponseText;
    std::string aiStreamingDraft;
    std::string aiStreamingReasoning;
    gint64 aiRequestStartUs = 0;
    bool aiReasoningCollapsed = false;
    size_t aiStreamCommittedOffset = 0;
    gint64 lastAiReasoningFormatUs = 0;
    gint64 lastAiOverlayRelayoutUs = 0;
    gint64 lastAiStreamFormatUs = 0;
    guint aiStreamFormatTimerId = 0;
    bool aiStreamBufferPrimed = false;
    std::string lastTracedSymbol;
    std::set<size_t> aiAnalyzedPages1Based;
    std::vector<AcademicTranslate::AiChatTurn> aiHistory;
    GdkPixbuf* aiThumbPixbuf = nullptr;

    // Independent OCR state (isolated from active multi-turn AI conversation & privacy context).
    bool ocrActive = false;
    bool ocrRunning = false;
    bool ocrShowingCleaned = false;
    uint64_t ocrRequestEpoch = 0;
    std::string ocrRawText;
    std::string ocrResultText;
    std::string ocrStreamingDraft;
    std::string ocrStatusText;
    std::string ocrPendingImageB64;
    std::weak_ptr<XojPage> ocrSourcePage;
    size_t ocrPageIdx = 0;
    size_t ocrPdfPageNr = 0;
    XojPdfRectangle ocrAnchorRect{0, 0, 0, 0};

    // Tracks consecutive canvas insertions to stair-step offset identical target positions.
    size_t lastInsertedCanvasPageIdx = static_cast<size_t>(-1);
    double lastInsertedCanvasX = -1.0;
    double lastInsertedCanvasY = -1.0;
    int consecutiveInsertCount = 0;

    // Floating card reveal/fade micro-animation (Float spring entry / 100ms monotonic exit)
    double cardRevealProgress = 0.0;
    double cardRevealOpacity = 0.0;
    double cardAnimFromProgress = 0.0;
    double cardAnimFromOpacity = 0.0;
    bool cardAnimShowing = false;
    int cardLastOffsetPx = 0;
    gint64 cardAnimStartUs = 0;
    guint cardAnimTickId = 0;
    gulong overlayPosHandlerId = 0;

    // Fluid spring sliding thumb for [译 速查 | ✦ AI 助手]
    StudioSpring::State tabSegCenterX{};
    StudioSpring::State tabSegCenterY{};
    StudioSpring::State tabSegW{};
    StudioSpring::State tabSegH{};
    bool tabSegInitialized = false;
    guint tabSegTickId = 0;
    gint64 tabSegLastUs = 0;

    GtkWidget* card = nullptr;
    GtkWidget* bodyModeStack = nullptr;
    GtkWidget* aiSubViewStack = nullptr;
    GtkWidget* aiMainChatBox = nullptr;
    GtkWidget* aiCoverageStripBox = nullptr;
    GtkWidget* aiCoverageStripArea = nullptr;
    GtkWidget* aiCoverageSummaryLbl = nullptr;
    GtkWidget* headerRow = nullptr;
    GtkWidget* btnBackToDoc = nullptr;
    GtkWidget* modeSegBox = nullptr;
    GtkWidget* btnTabTranslate = nullptr;
    GtkWidget* btnTabAi = nullptr;
    GtkWidget* headerTitleLabel = nullptr;
    GtkWidget* sourceMetaLabel = nullptr;
    GtkWidget* btnModeChip = nullptr;
    GtkWidget* btnAiProviderChip = nullptr;
    GtkWidget* btnAiHistory = nullptr;
    GtkWidget* aiProviderChipLabel = nullptr;
    GtkWidget* aiProviderChipIcon = nullptr;
    GtkWidget* btnFontScale = nullptr;
    GtkWidget* btnPin = nullptr;
    int aiFontScaleTier = 0;  // 0=1.0 (16.5px), 1=1.12 (18.5px), 2=1.24 (20.5px)
    bool userPrefersFloatingAi = false;
    bool configOpenedFromTranslate = false;
    int lockedPlacementSide = 0;  // 0=unlocked, +1=below, -1=above
    double openScrollX = 0.0;
    double openScrollY = 0.0;
    bool hasOpenScrollBaseline = false;

    // --- Translate page widgets ---
    GtkWidget* translateBodyBox = nullptr;
    GtkWidget* selectionActionBox = nullptr;
    GtkWidget* btnSelHighlight = nullptr;
    GtkWidget* selHlDot = nullptr;
    GtkWidget* btnSelUnderline = nullptr;
    GtkWidget* btnSelStrikeout = nullptr;
    GtkWidget* btnSelCopy = nullptr;
    GtkWidget* lookupBox = nullptr;
    GtkWidget* lookupEntry = nullptr;
    GtkWidget* chkAutoTranslate = nullptr;
    GtkWidget* resultScroll = nullptr;
    GtkWidget* resultTextView = nullptr;
    GtkTextBuffer* resultBuffer = nullptr;
    GtkWidget* footerBox = nullptr;
    GtkWidget* btnCopy = nullptr;
    GtkWidget* btnPinTerm = nullptr;
    GtkWidget* btnMoreOnlineDict = nullptr;
    GtkWidget* btnAskAiFromTranslate = nullptr;
    GtkWidget* btnSaveNote = nullptr;

    // --- AI Assistant page widgets ---
    GtkWidget* aiBodyBox = nullptr;
    GtkWidget* aiWelcomeBox = nullptr;
    GtkWidget* aiConfigBox = nullptr;
    GtkWidget* aiProviderCombo = nullptr;
    GtkWidget* aiKeyEntry = nullptr;
    GtkWidget* aiKeyToggleBtn = nullptr;
    GtkWidget* aiKeyRow = nullptr;
    GtkWidget* aiKeyHintLabel = nullptr;
    GtkWidget* aiSpeedPresetBox = nullptr;
    GtkWidget* aiAdvancedToggleBtn = nullptr;
    GtkWidget* aiAdvancedBox = nullptr;
    GtkWidget* aiBaseRowLabel = nullptr;
    GtkWidget* aiBaseEntry = nullptr;
    GtkWidget* aiTextModelEntry = nullptr;
    GtkWidget* aiVisionModelEntry = nullptr;
    GtkWidget* aiTestBtn = nullptr;
    GtkWidget* aiCliLoginBtn = nullptr;
    GtkWidget* aiTestStatusLabel = nullptr;
    GtkWidget* aiSaveCfgBtn = nullptr;

    GtkWidget* aiContextBox = nullptr;
    GtkWidget* aiHomeChipsBox = nullptr;
    GtkWidget* aiSelQuoteBox = nullptr;
    GtkWidget* aiSelQuoteLabel = nullptr;
    GtkWidget* aiSelChipsBox = nullptr;
    GtkWidget* aiVisionPreviewBox = nullptr;
    GtkWidget* aiVisionThumbArea = nullptr;
    GtkWidget* aiVisionChipsBox = nullptr;

    GtkWidget* aiStatusLabel = nullptr;
    GtkWidget* ocrCardBox = nullptr;
    GtkWidget* ocrStatusLabel = nullptr;
    GtkWidget* ocrResultView = nullptr;
    GtkTextBuffer* ocrResultBuffer = nullptr;
    GtkWidget* ocrReflowBtn = nullptr;
    GtkWidget* ocrCloudBtn = nullptr;
    GtkWidget* ocrCopyBtn = nullptr;
    GtkWidget* ocrInsertBtn = nullptr;
    GtkWidget* ocrSendToAiBtn = nullptr;
    std::string ocrStatusTooltip;
    GtkWidget* aiTranscriptScroll = nullptr;
    GtkWidget* aiTranscriptView = nullptr;
    GtkTextBuffer* aiTranscriptBuffer = nullptr;
    GtkWidget* aiPageJumpBox = nullptr;

    GtkWidget* aiInputRow = nullptr;
    GtkWidget* aiInkToggleBtn = nullptr;
    GtkWidget* aiPromptWrap = nullptr;
    GtkWidget* aiPromptScroll = nullptr;
    GtkWidget* aiPromptView = nullptr;
    GtkTextBuffer* aiPromptBuffer = nullptr;
    GtkWidget* aiPromptPlaceholderLbl = nullptr;
    bool aiPromptImePreeditActive = false;
    bool updatingAiPromptHeight = false;
    int lastAiPromptReqH = 0;
    int lastAiPromptAllocW = 0;
    GtkWidget* aiSendStopBtn = nullptr;
    std::unique_ptr<AcademicTranslate::InkPromptPad> inkPromptPad;

    // --- AI History page widgets ---
    GtkWidget* aiHistoryBox = nullptr;
    GtkWidget* aiHistoryScopeDocBtn = nullptr;
    GtkWidget* aiHistoryScopeAllBtn = nullptr;
    GtkWidget* aiHistoryClearBtn = nullptr;
    GtkWidget* aiHistoryScroll = nullptr;
    GtkWidget* aiHistoryListBox = nullptr;
    GtkWidget* aiHistoryEmptyLabel = nullptr;

    GtkWidget* aiFooterBox = nullptr;
    GtkWidget* aiCopyBtn = nullptr;
    GtkWidget* aiClearBtn = nullptr;
    GtkWidget* aiInsertCanvasBtn = nullptr;
    GtkWidget* aiSaveNoteBtn = nullptr;

    // --- Docked left-sidebar panel (supports both Translate & AI modes) ---
    GtkWidget* dockedPanel = nullptr;
    GtkWidget* dockedTabTranslate = nullptr;
    GtkWidget* dockedTabAi = nullptr;
    GtkWidget* dockedModeChip = nullptr;
    GtkWidget* dockedAiChip = nullptr;
    GtkWidget* dockedTranslateBox = nullptr;
    GtkWidget* dockedPageLabel = nullptr;
    GtkWidget* dockedSourceLabel = nullptr;
    GtkWidget* dockedSourceMeta = nullptr;
    GtkWidget* dockedResultView = nullptr;
    GtkTextBuffer* dockedResultBuffer = nullptr;

    GtkWidget* dockedAiBox = nullptr;
    GtkWidget* dockedAiStatusLabel = nullptr;
    GtkWidget* dockedAiChipsBox = nullptr;
    GtkWidget* dockedAiQuoteLabel = nullptr;
    GtkWidget* dockedAiVisionWrap = nullptr;
    GtkWidget* dockedAiVisionThumbArea = nullptr;
    GtkWidget* dockedAiScroll = nullptr;
    GtkWidget* dockedAiView = nullptr;
    GtkTextBuffer* dockedAiBuffer = nullptr;
    GtkWidget* dockedAiPageJumpBox = nullptr;
    GtkWidget* dockedAiEntry = nullptr;
    GtkWidget* dockedAiSendStopBtn = nullptr;
    bool preDockSidebarVisible = true;

    guint lookupDebounceId = 0;
    std::shared_ptr<bool> aliveToken = std::make_shared<bool>(true);

    bool visible = false;
    bool pinnedRight = false;
    bool syncingUi = false;
    bool hasManualPos = false;
    int manualX = 0;
    int manualY = 0;
    bool dragging = false;
    double dragStartRootX = 0.0;
    double dragStartRootY = 0.0;
    int dragStartCardX = 0;
    int dragStartCardY = 0;
    int anchorWidgetX = 120;
    int anchorWidgetY = 180;

    GtkAdjustment* hAdjWatched = nullptr;
    GtkAdjustment* vAdjWatched = nullptr;
    gulong hAdjHandlerId = 0;
    gulong vAdjHandlerId = 0;

    size_t currentPageIdx = 0;
    size_t currentPdfPageNr = 0;
    XojPdfRectangle currentAnchorRect{0, 0, 0, 0};
    std::string currentRawText;
    std::string currentCleanedText;
    std::string currentResultText;
    AcademicTranslate::SelectionGranularity currentGranularity =
            AcademicTranslate::SelectionGranularity::SentenceOrParagraph;
    bool lastWasLookupOnly = false;
};
