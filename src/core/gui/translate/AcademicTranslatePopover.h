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

    /// Translates a PDF text selection (cleans ligatures/hyphens & injects paper overview + surrounding paragraph).
    void showForSelection(size_t pageIdx, size_t pdfPageNr, const std::string& rawText,
                          const XojPdfRectangle& anchorRect, int widgetX, int widgetY);

    /// Translates a cropped PDF formula/figure image captured via Alt+drag (base64 PNG).
    void showVisionSelection(size_t pageIdx, size_t pdfPageNr, const std::string& pngBase64,
                             const std::string& fallbackText, const XojPdfRectangle& anchorRect,
                             int widgetX, int widgetY);

    /// Opens the card directly on the settings pane (e.g. clicking header "译" button).
    void showSettingsOnly();

    void hide();
    bool isVisible() const;

    /// Invoked whenever a user clicks "存为页内便签" so UI/sidebar refreshes immediately.
    void setOnNoteSaved(std::function<void()> cb);

private:
    void buildUi();
    void ensureScrollListeners();
    void disconnectScrollListeners();
    bool computeSelectionOverlayGeometry(GdkRectangle& outSelRect, GdkRectangle& outVpRect) const;
    void updateOverlayPlacement();
    void refreshConfigFieldsFromSettings();
    void updateProviderFieldVisibility();
    void updatePrivacyBar();
    void saveConfigFieldsToSettings();
    void executeCurrentTranslation(bool bypassCache = false);
    void setResultText(const std::string& text);
    void appendResultDelta(const std::string& delta);
    void setStatusBadge(const std::string& text, bool isError = false, bool isOk = false);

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
    GtkWidget* providerCombo = nullptr;
    GtkWidget* domainCombo = nullptr;
    GtkWidget* chkQuickAutoTranslate = nullptr;
    GtkWidget* btnRetranslate = nullptr;
    GtkWidget* privacyBadgeLabel = nullptr;
    GtkWidget* chkIncludeContext = nullptr;
    GtkWidget* statusLabel = nullptr;
    GtkWidget* btnConfigToggle = nullptr;
    GtkWidget* btnPin = nullptr;
    GtkWidget* configRevealer = nullptr;

    // Inline config fields
    GtkWidget* lblKeyA = nullptr;
    GtkWidget* entryKeyA = nullptr;
    GtkWidget* lblKeyB = nullptr;
    GtkWidget* entryKeyB = nullptr;
    GtkWidget* lblModelRow = nullptr;
    GtkWidget* entryBaseUrl = nullptr;
    GtkWidget* entryTextModel = nullptr;
    GtkWidget* entryVisionModel = nullptr;
    GtkWidget* chkAutoTranslate = nullptr;
    GtkWidget* lblConfigHint = nullptr;

    // Content area
    GtkWidget* sourceExpander = nullptr;
    GtkWidget* sourceLabel = nullptr;
    GtkWidget* visionPreviewImage = nullptr;
    GtkWidget* resultTextView = nullptr;
    GtkTextBuffer* resultBuffer = nullptr;

    // Footer actions
    GtkWidget* btnCopy = nullptr;
    GtkWidget* btnPinTerm = nullptr;
    GtkWidget* btnSaveNote = nullptr;

    bool visible = false;
    bool pinnedRight = false;
    bool syncingCombo = false;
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

    // Current active request state
    size_t currentPageIdx = 0;
    size_t currentPdfPageNr = 0;
    XojPdfRectangle currentAnchorRect{};
    std::string currentRawText;
    std::string currentCleanedText;
    std::string currentVisionBase64;
    std::string currentResultText;
    AcademicTranslate::SelectionGranularity currentGranularity = AcademicTranslate::SelectionGranularity::SentenceOrParagraph;
    bool lastWasSettingsOnly = false;
};
