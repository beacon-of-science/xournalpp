/*
 * Xournal++
 *
 * Handles the searchbar and search events
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtk/gtk.h>             // for GtkButton, GtkEntry
#include <gtk/gtkcssprovider.h>  // for GtkCssProvider

#include "pdf/base/XojPdfPage.h"

class Control;
class Document;

class SearchBar {
public:
    SearchBar(Control* control);
    virtual ~SearchBar();

    void showSearchBar(bool show);

private:
    struct HitItem {
        size_t pageIdx = 0;
        size_t occInPage = 1;  // 1-based index matching SearchControl::results
        std::string markupSnippet;
        XojPdfRectangle rect{};
    };

    static void buttonCloseSearchClicked(GtkButton* button, SearchBar* searchBar);
    static void searchTextChangedCallback(GtkSearchEntry* entry, SearchBar* searchBar);
    static void onResultsVAdjChanged(GtkAdjustment* adj, gpointer userData);
    static gboolean onBatchScanIdle(gpointer userData);

    void searchNext();
    void searchPrevious();
    void search(const char* text);
    void ensurePageCacheForDoc(Document* doc, size_t pageCount);
    void cancelPendingScan();
    void scanPageRange(size_t startPage, size_t endPage, uint64_t gen);
    void finalizeScanUi(uint64_t gen);
    void appendRenderedBatch(size_t maxCount);
    void clearResultsList();
    void jumpToGlobalIndex(size_t globalIdx, bool collapseList);
    void clearAllPageHighlights();
    void clearCurrentHighlight();
    void updateMatchSummaryLabel();
    bool searchTextOnCurrentPage(const char* text, size_t index, size_t* occurrences, XojPdfRectangle* matchRect);

private:
    Control* control = nullptr;
    GtkCssProvider* cssTextFild = nullptr;
    GtkWidget* caseBtn = nullptr;
    GtkWidget* ocrHintBtn = nullptr;
    GtkWidget* resultsRevealer = nullptr;
    GtkWidget* resultsScroll = nullptr;
    GtkWidget* resultsList = nullptr;
    GtkAdjustment* resultsVAdj = nullptr;
    gulong resultsVAdjHandlerId = 0;

    // Cached page text per document
    Document* cachedDocPtr = nullptr;
    size_t cachedDocPageCount = 0;
    std::string cachedPdfKey;
    const void* cachedFirstPageIdentity = nullptr;
    std::vector<std::string> pageTextCache;
    std::vector<bool> pageTextLoaded;
    bool docHasAnyPdfText = false;

    // Unified single-source-of-truth search results
    std::string activeQuery;
    std::vector<HitItem> allHits;
    size_t matchedPageCount = 0;
    size_t lastGroupPageRendered = static_cast<size_t>(-1);
    size_t renderedCount = 0;
    int activeGlobalIdx = -1;
    size_t activeHighlightPage = static_cast<size_t>(-1);

    // Non-blocking chunked scan state
    uint64_t activeSearchGen = 0;
    size_t scanCursorPage = 0;
    size_t scanTotalPages = 0;
    guint scanIdleId = 0;
    bool scanInProgress = false;

    size_t page = 0;
    size_t indexInPage = 0;
    size_t occurrences = 0;
    bool caseSensitive = false;
    bool searchActive = false;

    std::shared_ptr<bool> aliveToken = std::make_shared<bool>(true);
    std::vector<guint> focusRetrySourceIds;
};
