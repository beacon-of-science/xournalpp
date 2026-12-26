#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include <gtk/gtk.h>

#include "pdf/base/XojPdfPage.h"
#include "translate/AcademicTextCleaner.h"
#include "translate/TranslationEngine.h"

class Control;
class MainWindow;

class AcademicTranslatePopover {
public:
    AcademicTranslatePopover(MainWindow* mainWindow, GtkOverlay* overlay, Control* control);
    ~AcademicTranslatePopover();

    AcademicTranslatePopover(const AcademicTranslatePopover&) = delete;
    AcademicTranslatePopover& operator=(const AcademicTranslatePopover&) = delete;

    /// Translates a PDF text selection (clean & minimalist floating card right beside selection).
    void showForSelection(size_t pageIdx, size_t pdfPageNr, const std::string& rawText,
                          const XojPdfRectangle& anchorRect, int widgetX, int widgetY);

    /// Handles Alt+drag formula/region snapshot (extracts text fallback cleanly under zero-key mode).
    void showVisionSelection(size_t pageIdx, size_t pdfPageNr, const std::string& pngBase64,
                             const std::string& fallbackText, const XojPdfRectangle& anchorRect,
                             int widgetX, int widgetY);

    /// Opens the compact quick-lookup panel (search box + local/online toggle + auto-translate switch).
    void showSettingsOnly();

    void hide();
    void hideIfUnpinned();
    bool isVisible() const;
    bool isPinned() const { return this->pinnedRight; }

    /// Refreshes card spacing and scroll limits after a DPI/monitor change.
    void refreshDpiMetrics();

    /// Invoked whenever a user clicks "存为便签" so UI/sidebar refreshes immediately.
    void setOnNoteSaved(std::function<void()> cb);

private:
    void buildUi();
    void buildDockedPanel();
    void syncDockedPanelContent();
    void setDockedMode(bool dock, bool reopenFloating = true);
    void ensureScrollListeners();
    void disconnectScrollListeners();
    bool computeSelectionOverlayGeometry(GdkRectangle& outSelRect, GdkRectangle& outVpRect) const;
    void updateOverlayPlacement();
    void syncModeAndTogglesFromSettings();
    void executeCurrentTranslation(bool bypassCache = false, bool fetchOnlineDictExtra = false);
    void setResultText(const std::string& text);
    void appendResultDelta(const std::string& delta);
    void setHeaderBadge(const std::string& text, bool isError = false, bool isOk = false);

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

    GtkWidget* card = nullptr;
    GtkWidget* headerRow = nullptr;
    GtkWidget* headerTitleLabel = nullptr;
    GtkWidget* sourceMetaLabel = nullptr;
    GtkWidget* selectionActionBox = nullptr;
    GtkWidget* btnSelHighlight = nullptr;
    GtkWidget* selHlDot = nullptr;
    GtkWidget* btnSelUnderline = nullptr;
    GtkWidget* btnSelCopy = nullptr;
    GtkWidget* btnModeChip = nullptr;
    GtkWidget* btnPin = nullptr;

    // Quick lookup row (only shown when opened via header "译" button)
    GtkWidget* lookupBox = nullptr;
    GtkWidget* lookupEntry = nullptr;
    GtkWidget* chkAutoTranslate = nullptr;

    // Minimalist result view
    GtkWidget* resultScroll = nullptr;
    GtkWidget* resultTextView = nullptr;
    GtkTextBuffer* resultBuffer = nullptr;

    // Lightweight footer actions
    GtkWidget* footerBox = nullptr;
    GtkWidget* btnCopy = nullptr;
    GtkWidget* btnPinTerm = nullptr;
    GtkWidget* btnMoreOnlineDict = nullptr;
    GtkWidget* btnSaveNote = nullptr;

    // Docked left-sidebar translation panel (keeps right-hand original PDF 100% unobstructed)
    GtkWidget* dockedPanel = nullptr;
    GtkWidget* dockedModeChip = nullptr;
    GtkWidget* dockedPageLabel = nullptr;
    GtkWidget* dockedSourceLabel = nullptr;
    GtkWidget* dockedSourceMeta = nullptr;
    GtkWidget* dockedResultView = nullptr;
    GtkTextBuffer* dockedResultBuffer = nullptr;
    bool preDockSidebarVisible = true;

    guint lookupDebounceId = 0;

    void setSourceMeta(const std::string& text);
    void schedulePostLayoutRelocate();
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
    XojPdfRectangle currentAnchorRect{};
    std::string currentRawText;
    std::string currentCleanedText;
    std::string currentResultText;
    AcademicTranslate::SelectionGranularity currentGranularity =
            AcademicTranslate::SelectionGranularity::SentenceOrParagraph;
    bool lastWasLookupOnly = false;
};
