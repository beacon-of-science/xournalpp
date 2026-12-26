#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gtk/gtk.h>

#include "pdf/base/XojPdfPage.h"
#include "translate/AcademicTextCleaner.h"
#include "translate/TranslationEngine.h"

class Control;
class MainWindow;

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

    /// Handles Alt+drag or single-shot region snapshot (PDF + handwriting overlay) for multimodal AI Q&A.
    void showVisionSelection(size_t pageIdx, size_t pdfPageNr, const std::string& pngBase64,
                             const std::string& fallbackText, const XojPdfRectangle& anchorRect,
                             int widgetX, int widgetY, bool autoSendDefault = false);

    /// Opens the compact quick-lookup panel (search box + local/online toggle + auto-translate switch).
    void showSettingsOnly();

    /// Opens the AI Assistant home card (document summary / page explanation / region capture / free chat).
    void showAiHome();

    /// Programmatic helpers (used by shortcuts and offscreen verification harness).
    void triggerAiDocSummary();
    void triggerAiPageSummary();
    void sendAiUserPrompt(const std::string& promptText,
                          AcademicTranslate::AiTaskKind taskKind = AcademicTranslate::AiTaskKind::FreeChat,
                          const std::string& imageB64Override = {},
                          const std::string& displayTextOverride = {});
    void setAiConfigDrawerVisible(bool show);
    void testAiConnectionNow();
    void setDockedModeForTest(bool dock) { setDockedMode(dock, true); }
    GtkWidget* getCardWidget() const { return this->card; }
    GtkWidget* getDockedPanelWidget() const { return this->dockedPanel; }
    bool isAiMode() const { return this->panelMode == PanelMode::AiAssistant; }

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
    void applyPanelModeUi();
    void syncDockedPanelContent();
    void setDockedMode(bool dock, bool reopenFloating = true);
    void ensureScrollListeners();
    void disconnectScrollListeners();
    bool computeSelectionOverlayGeometry(GdkRectangle& outSelRect, GdkRectangle& outVpRect) const;
    void updateOverlayPlacement();
    void syncModeAndTogglesFromSettings();
    void syncAiConfigUiFromSettings();
    void saveAiConfigFromUi();
    void updateAiProviderChip();
    void refreshAiContextUi();
    void updateAiThumbPixbuf(const std::string& pngBase64);
    void renderFormattedAiTranscript(GtkTextBuffer* buffer, bool streaming);
    void refreshAiPageJumpChips(const std::string& latestText);
    void refreshAiStreamingControls();
    void resetAiConversation(bool keepContext);
    bool hasUsableAiConfig(std::string* outMissingReason = nullptr) const;
    void executeCurrentTranslation(bool bypassCache = false, bool fetchOnlineDictExtra = false);
    void setResultText(const std::string& text);
    void appendResultDelta(const std::string& delta);
    void setHeaderBadge(const std::string& text, bool isError = false, bool isOk = false);
    void setSourceMeta(const std::string& text);
    void schedulePostLayoutRelocate();
    void ensureAiTextTags(GtkTextBuffer* buffer);
    void saveTextToStickyNote(const std::string& noteBody, const std::string& quoteOverride,
                              const std::string& undoLabel, bool isTranslation);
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
    std::function<void()> onNoteSaved;

    PanelMode panelMode = PanelMode::Translate;
    bool aiStreaming = false;
    bool aiConfigOpen = false;
    bool aiAdvancedOpen = false;
    bool aiKeyVisible = false;
    bool aiHasActiveContextCard = false;
    std::string aiStatusText;
    std::string aiSourceBadge;
    std::string aiContextOverview;
    std::string aiContextSnippet;
    std::string aiPendingImageB64;
    std::string aiLastResponseText;
    std::string aiStreamingDraft;
    std::vector<AcademicTranslate::AiChatTurn> aiHistory;
    GdkPixbuf* aiThumbPixbuf = nullptr;

    GtkWidget* card = nullptr;
    GtkWidget* headerRow = nullptr;
    GtkWidget* modeSegBox = nullptr;
    GtkWidget* btnTabTranslate = nullptr;
    GtkWidget* btnTabAi = nullptr;
    GtkWidget* headerTitleLabel = nullptr;
    GtkWidget* sourceMetaLabel = nullptr;
    GtkWidget* btnModeChip = nullptr;
    GtkWidget* btnAiProviderChip = nullptr;
    GtkWidget* btnPin = nullptr;

    // --- Translate page widgets ---
    GtkWidget* translateBodyBox = nullptr;
    GtkWidget* selectionActionBox = nullptr;
    GtkWidget* btnSelHighlight = nullptr;
    GtkWidget* selHlDot = nullptr;
    GtkWidget* btnSelUnderline = nullptr;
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
    GtkWidget* aiConfigBox = nullptr;
    GtkWidget* aiProviderCombo = nullptr;
    GtkWidget* aiKeyEntry = nullptr;
    GtkWidget* aiKeyToggleBtn = nullptr;
    GtkWidget* aiKeyRow = nullptr;
    GtkWidget* aiKeyHintLabel = nullptr;
    GtkWidget* aiAdvancedToggleBtn = nullptr;
    GtkWidget* aiAdvancedBox = nullptr;
    GtkWidget* aiBaseEntry = nullptr;
    GtkWidget* aiTextModelEntry = nullptr;
    GtkWidget* aiVisionModelEntry = nullptr;
    GtkWidget* aiTestBtn = nullptr;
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
    GtkWidget* aiTranscriptScroll = nullptr;
    GtkWidget* aiTranscriptView = nullptr;
    GtkTextBuffer* aiTranscriptBuffer = nullptr;
    GtkWidget* aiPageJumpBox = nullptr;

    GtkWidget* aiInputRow = nullptr;
    GtkWidget* aiPromptEntry = nullptr;
    GtkWidget* aiSendStopBtn = nullptr;

    GtkWidget* aiFooterBox = nullptr;
    GtkWidget* aiCopyBtn = nullptr;
    GtkWidget* aiClearBtn = nullptr;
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
