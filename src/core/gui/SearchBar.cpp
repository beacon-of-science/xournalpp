#include "SearchBar.h"

#include <algorithm>
#include <memory>
#include <shared_mutex>
#include <string>

#include <gdk/gdk.h>         // for GdkEventKey, GDK_SHIFT_MASK
#include <gdk/gdkkeysyms.h>  // for GDK_KEY_Return
#include <glib-object.h>     // for G_CALLBACK, g_signal_connect
#include <glib.h>            // for g_free, g_markup_escape_text

#include "control/Control.h"            // for Control
#include "control/NavigationHistory.h"  // for NavigationHistory
#include "control/ScrollHandler.h"      // for ScrollHandler
#include "control/settings/Settings.h"  // for Settings
#include "gui/FloatingHud.h"            // for FloatingHud
#include "gui/MainWindow.h"             // for MainWindow
#include "gui/XournalView.h"            // for XournalView
#include "gui/translate/AcademicTranslatePopover.h"
#include "model/Document.h"             // for Document
#include "model/Layer.h"
#include "model/Text.h"
#include "model/XojPage.h"
#include "util/StringUtils.h"

namespace {
constexpr size_t SYNC_SCAN_PAGE_THRESHOLD = 32;
constexpr size_t ASYNC_SCAN_PAGES_PER_TICK = 20;
constexpr size_t RESULTS_RENDER_BATCH_SIZE = 80;

std::string normalizeForCase(const std::string& s, bool caseSensitive) {
    if (caseSensitive || s.empty()) {
        return s;
    }
    gchar* folded = g_utf8_casefold(s.c_str(), static_cast<gssize>(s.size()));
    std::string out = folded ? folded : s;
    g_free(folded);
    return out;
}

std::string collapseWhitespace(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool prevSpace = false;
    for (unsigned char c: s) {
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
            if (!prevSpace) {
                out.push_back(' ');
                prevSpace = true;
            }
        } else {
            out.push_back(static_cast<char>(c));
            prevSpace = false;
        }
    }
    return out;
}

bool hasNonWhitespace(const std::string& s) {
    for (unsigned char c: s) {
        if (c > ' ') {
            return true;
        }
    }
    return false;
}

std::string makeMarkupSnippet(const std::string& rawPageText, size_t matchBytePos, size_t matchByteLen,
                              bool darkTheme) {
    const char* spanOpen = darkTheme
                                   ? "<span weight='bold' foreground='#D6E4FF' background='#2B3F66'>"
                                   : "<span weight='bold' foreground='#1956C3' background='#E7EFFF'>";
    const char* begin = rawPageText.c_str();
    const char* end = begin + rawPageText.size();
    const char* mStart = begin + std::min(matchBytePos, rawPageText.size());
    const char* mEnd = begin + std::min(matchBytePos + matchByteLen, rawPageText.size());

    if (!g_utf8_validate(begin, static_cast<gssize>(rawPageText.size()), nullptr)) {
        gchar* esc = g_markup_escape_text(collapseWhitespace(rawPageText.substr(matchBytePos, matchByteLen)).c_str(), -1);
        std::string res = std::string(spanOpen) + (esc ? esc : "") + "</span>";
        g_free(esc);
        return res;
    }

    const char* ctxStart = mStart;
    for (int i = 0; i < 24 && ctxStart > begin; ++i) {
        ctxStart = g_utf8_prev_char(ctxStart);
    }
    const char* ctxEnd = mEnd;
    for (int i = 0; i < 32 && ctxEnd < end; ++i) {
        ctxEnd = g_utf8_next_char(ctxEnd);
    }

    std::string pre = collapseWhitespace(std::string(ctxStart, static_cast<size_t>(mStart - ctxStart)));
    std::string mid = collapseWhitespace(std::string(mStart, static_cast<size_t>(mEnd - mStart)));
    std::string post = collapseWhitespace(std::string(mEnd, static_cast<size_t>(ctxEnd - mEnd)));

    gchar* ePre = g_markup_escape_text(pre.c_str(), -1);
    gchar* eMid = g_markup_escape_text(mid.c_str(), -1);
    gchar* ePost = g_markup_escape_text(post.c_str(), -1);

    std::string markup;
    if (ctxStart > begin) markup += "…";
    if (ePre) markup += ePre;
    markup += spanOpen;
    if (eMid) markup += eMid;
    markup += "</span>";
    if (ePost) markup += ePost;
    if (ctxEnd < end) markup += "…";

    g_free(ePre);
    g_free(eMid);
    g_free(ePost);
    return markup;
}

std::string makeFallbackMarkup(const std::string& query, size_t occInPage, bool darkTheme) {
    const char* spanOpen = darkTheme
                                   ? "<span weight='bold' foreground='#D6E4FF' background='#2B3F66'>"
                                   : "<span weight='bold' foreground='#1956C3' background='#E7EFFF'>";
    const char* mutedOpen = darkTheme ? "<span foreground='#94A3B8'>" : "<span foreground='#64748B'>";
    gchar* esc = g_markup_escape_text(query.c_str(), -1);
    std::string out = spanOpen;
    if (esc) {
        out += esc;
    }
    out += "</span>  ";
    out += mutedOpen;
    out += "（页内第 " + std::to_string(occInPage) + " 处）</span>";
    g_free(esc);
    return out;
}

std::vector<size_t> collectMatchPositions(const std::string& rawText, const std::string& query, bool caseSensitive) {
    std::vector<size_t> positions;
    if (rawText.empty() || query.empty()) {
        return positions;
    }
    const std::string hay = normalizeForCase(rawText, caseSensitive);
    const std::string needle = normalizeForCase(query, caseSensitive);
    if (hay.size() != rawText.size() || needle.empty()) {
        return positions;
    }
    size_t pos = 0;
    while ((pos = hay.find(needle, pos)) != std::string::npos) {
        positions.push_back(pos);
        pos += std::max<size_t>(1, needle.size());
    }
    return positions;
}

void onCaseToggled(GtkToggleButton* tb, gpointer d) {
    auto* self = static_cast<SearchBar*>(d);
    self->showSearchBar(true);
    (void)tb;
}
}  // namespace

SearchBar::SearchBar(Control* control): control(control) {
    MainWindow* win = control->getWindow();

    GtkWidget* close = win->get("buttonCloseSearch");
    g_signal_connect(close, "clicked", G_CALLBACK(buttonCloseSearchClicked), this);

    GtkWidget* next = win->get("btSearchForward");
    GtkWidget* previous = win->get("btSearchBack");
    g_signal_connect(next, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer d) { static_cast<SearchBar*>(d)->searchNext(); }), this);
    g_signal_connect(previous, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer d) { static_cast<SearchBar*>(d)->searchPrevious(); }), this);

    GtkWidget* searchBar = win->get("searchBar");
    if (searchBar) {
        this->caseBtn = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(searchBar), "search-case-btn"));
        this->ocrHintBtn = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(searchBar), "search-ocr-hint-btn"));
        this->resultsRevealer =
                static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(searchBar), "search-results-revealer"));
        this->resultsList = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(searchBar), "search-results-list"));
        if (this->resultsList) {
            GtkWidget* parent = gtk_widget_get_parent(this->resultsList);
            if (GTK_IS_VIEWPORT(parent)) {
                parent = gtk_widget_get_parent(parent);
            }
            if (GTK_IS_SCROLLED_WINDOW(parent)) {
                this->resultsScroll = parent;
                if (GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(parent))) {
                    this->resultsVAdj = static_cast<GtkAdjustment*>(g_object_ref(vadj));
                    this->resultsVAdjHandlerId =
                            g_signal_connect(vadj, "value-changed", G_CALLBACK(onResultsVAdjChanged), this);
                }
            }
        }
    }
    (void)onCaseToggled;
    if (this->caseBtn) {
        auto handleCaseToggle = +[](GtkToggleButton* tb, gpointer d) {
            auto* self = static_cast<SearchBar*>(d);
            self->caseSensitive = gtk_toggle_button_get_active(tb) != FALSE;
            self->activeGlobalIdx = -1;
            if (MainWindow* w = self->control->getWindow()) {
                if (GtkWidget* e = w->get("searchTextField")) {
                    self->search(gtk_entry_get_text(GTK_ENTRY(e)));
                }
            }
        };
        g_signal_connect(this->caseBtn, "toggled", G_CALLBACK(handleCaseToggle), this);
    }

    if (this->ocrHintBtn) {
        auto onOcrHintClicked = +[](GtkButton*, gpointer d) {
            auto* self = static_cast<SearchBar*>(d);
            self->showSearchBar(false);
            if (self->control && self->control->getWindow()) {
                self->control->getWindow()->startOcrRegionCaptureMode();
            }
        };
        g_signal_connect(this->ocrHintBtn, "clicked", G_CALLBACK(onOcrHintClicked), this);
    }

    GtkWidget* searchTextField = win->get("searchTextField");
    g_signal_connect(searchTextField, "focus-in-event",
                     G_CALLBACK(+[](GtkWidget* w, GdkEvent*, gpointer d) -> gboolean {
                         if (auto* ctrl = static_cast<SearchBar*>(d)->control; ctrl && ctrl->getWindow()) {
                             ctrl->getWindow()->syncImeForFocus(true, w);
                         }
                         return FALSE;
                     }),
                     this);
    g_signal_connect(searchTextField, "focus-out-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer d) -> gboolean {
                         if (auto* ctrl = static_cast<SearchBar*>(d)->control; ctrl && ctrl->getWindow()) {
                             ctrl->getWindow()->syncImeForFocus(std::nullopt, nullptr);
                         }
                         return FALSE;
                     }),
                     this);
    g_signal_connect(searchTextField, "search-changed", G_CALLBACK(searchTextChangedCallback), this);
    g_signal_connect(searchTextField, "stop-search",
                     G_CALLBACK(+[](GtkSearchEntry*, gpointer d) { static_cast<SearchBar*>(d)->showSearchBar(false); }),
                     this);
    g_signal_connect(searchTextField, "next-match", G_CALLBACK(+[](GtkSearchEntry* e, gpointer d) {
                         static_cast<SearchBar*>(d)->searchNext();
                         gtk_widget_grab_focus(GTK_WIDGET(e));
                     }),
                     this);
    g_signal_connect(searchTextField, "previous-match", G_CALLBACK(+[](GtkSearchEntry* e, gpointer d) {
                         static_cast<SearchBar*>(d)->searchPrevious();
                         gtk_widget_grab_focus(GTK_WIDGET(e));
                     }),
                     this);
#if GTK_MAJOR_VERSION == 3
    GtkBindingSet* bindingSet = gtk_binding_set_by_class(GTK_SEARCH_ENTRY_GET_CLASS(searchTextField));
    gtk_binding_entry_add_signal(bindingSet, GDK_KEY_Return, GdkModifierType(0), "next-match", 0);
    gtk_binding_entry_add_signal(bindingSet, GDK_KEY_Return, GDK_SHIFT_MASK, "previous-match", 0);
    gtk_binding_entry_add_signal(bindingSet, GDK_KEY_Down, GdkModifierType(0), "next-match", 0);
    gtk_binding_entry_add_signal(bindingSet, GDK_KEY_Up, GdkModifierType(0), "previous-match", 0);
#endif

    cssTextFild = gtk_css_provider_new();
    gtk_style_context_add_provider(gtk_widget_get_style_context(win->get("searchTextField")),
                                   GTK_STYLE_PROVIDER(cssTextFild), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}

SearchBar::~SearchBar() {
    if (this->aliveToken) {
        *this->aliveToken = false;
    }
    for (guint id: this->focusRetrySourceIds) {
        if (id != 0) {
            g_source_remove(id);
        }
    }
    this->focusRetrySourceIds.clear();
    cancelPendingScan();
    if (this->resultsVAdj) {
        if (this->resultsVAdjHandlerId != 0 &&
            g_signal_handler_is_connected(this->resultsVAdj, this->resultsVAdjHandlerId)) {
            g_signal_handler_disconnect(this->resultsVAdj, this->resultsVAdjHandlerId);
        }
        g_object_unref(this->resultsVAdj);
        this->resultsVAdj = nullptr;
        this->resultsVAdjHandlerId = 0;
    }
    this->control = nullptr;
}

void SearchBar::cancelPendingScan() {
    ++this->activeSearchGen;
    if (this->scanIdleId != 0) {
        g_source_remove(this->scanIdleId);
        this->scanIdleId = 0;
    }
    this->scanInProgress = false;
}

void SearchBar::ensurePageCacheForDoc(Document* doc, size_t pageCount) {
    const auto pdfPathU8 = doc->getPdfFilepath().u8string();
    std::string pdfKey(char_cast(pdfPathU8));
    const void* firstPgId = (pageCount > 0) ? static_cast<const void*>(doc->getPage(0).get()) : nullptr;
    if (doc != this->cachedDocPtr || pageCount != this->cachedDocPageCount || pdfKey != this->cachedPdfKey ||
        firstPgId != this->cachedFirstPageIdentity) {
        this->cachedDocPtr = doc;
        this->cachedDocPageCount = pageCount;
        this->cachedPdfKey = std::move(pdfKey);
        this->cachedFirstPageIdentity = firstPgId;
        this->pageTextCache.assign(pageCount, "");
        this->pageTextLoaded.assign(pageCount, false);
        this->docHasAnyPdfText = false;
    }
}

void SearchBar::onResultsVAdjChanged(GtkAdjustment* adj, gpointer userData) {
    auto* self = static_cast<SearchBar*>(userData);
    if (!adj || !self || self->renderedCount >= self->allHits.size()) {
        return;
    }
    const double val = gtk_adjustment_get_value(adj);
    const double ps = gtk_adjustment_get_page_size(adj);
    const double up = gtk_adjustment_get_upper(adj);
    if (val + ps >= up - 80.0) {
        self->appendRenderedBatch(RESULTS_RENDER_BATCH_SIZE);
    }
}

auto SearchBar::searchTextOnCurrentPage(const char* text, size_t index, size_t* occ, XojPdfRectangle* matchRect)
        -> bool {
    size_t p = control->getCurrentPageNo();
    this->page = p;
    return control->searchTextOnPage(text, p, index, occ, matchRect, this->caseSensitive);
}

void SearchBar::clearCurrentHighlight() {
    if (this->activeHighlightPage != static_cast<size_t>(-1)) {
        control->searchTextOnPage("", this->activeHighlightPage, 0, nullptr, nullptr, this->caseSensitive);
        this->activeHighlightPage = static_cast<size_t>(-1);
    }
}

void SearchBar::clearAllPageHighlights() {
    Document* doc = control ? control->getDocument() : nullptr;
    if (!doc) {
        return;
    }
    const size_t pageCount = doc->getPageCount();
    for (size_t i = pageCount - 1; i < pageCount; i--) {
        control->searchTextOnPage("", i, 0, nullptr, nullptr, false);
    }
    this->activeHighlightPage = static_cast<size_t>(-1);
}

void SearchBar::clearResultsList() {
    this->allHits.clear();
    this->matchedPageCount = 0;
    this->lastGroupPageRendered = static_cast<size_t>(-1);
    this->renderedCount = 0;
    this->activeGlobalIdx = -1;
    if (this->resultsList) {
        GList* children = gtk_container_get_children(GTK_CONTAINER(this->resultsList));
        for (GList* l = children; l != nullptr; l = l->next) {
            gtk_widget_destroy(GTK_WIDGET(l->data));
        }
        g_list_free(children);
    }
    if (this->resultsRevealer) {
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->resultsRevealer), FALSE);
    }
}

void SearchBar::appendRenderedBatch(size_t maxCount) {
    if (!this->resultsList || this->renderedCount >= this->allHits.size()) {
        return;
    }

    struct HitCtx {
        SearchBar* self;
        size_t globalIdx;
    };

    const size_t limit = std::min(this->allHits.size(), this->renderedCount + maxCount);
    for (size_t gIdx = this->renderedCount; gIdx < limit; ++gIdx) {
        const auto& hit = this->allHits[gIdx];
        if (hit.pageIdx != this->lastGroupPageRendered) {
            this->lastGroupPageRendered = hit.pageIdx;
            std::string grpTxt = "第 " + std::to_string(hit.pageIdx + 1) + " 页";
            GtkWidget* grpLbl = gtk_label_new(grpTxt.c_str());
            gtk_label_set_xalign(GTK_LABEL(grpLbl), 0.0f);
            gtk_style_context_add_class(gtk_widget_get_style_context(grpLbl), "floating-search-group");
            gtk_box_pack_start(GTK_BOX(this->resultsList), grpLbl, FALSE, FALSE, 0);
        }

        GtkWidget* btn = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(btn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "floating-search-hit");
        if (static_cast<int>(gIdx) == this->activeGlobalIdx) {
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), "active");
        }

        GtkWidget* lbl = gtk_label_new(nullptr);
        gtk_label_set_markup(GTK_LABEL(lbl), hit.markupSnippet.c_str());
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(lbl), 42);
        gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "floating-search-snippet");
        gtk_container_add(GTK_CONTAINER(btn), lbl);

        auto onHitClick = +[](GtkButton*, gpointer p) {
            auto* c = static_cast<HitCtx*>(p);
            c->self->jumpToGlobalIndex(c->globalIdx, /*collapseList=*/true);
        };
        g_signal_connect_data(
                btn, "clicked", G_CALLBACK(onHitClick), new HitCtx{this, gIdx},
                [](gpointer p, GClosure*) { delete static_cast<HitCtx*>(p); }, GConnectFlags(0));

        gtk_box_pack_start(GTK_BOX(this->resultsList), btn, FALSE, FALSE, 0);
    }
    this->renderedCount = limit;
    gtk_widget_show_all(this->resultsList);
    if (this->resultsRevealer && !this->allHits.empty()) {
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->resultsRevealer), TRUE);
    }
}

void SearchBar::updateMatchSummaryLabel() {
    MainWindow* win = control ? control->getWindow() : nullptr;
    if (!win) {
        return;
    }
    GtkWidget* lbSearchState = win->get("lbSearchState");
    GtkStyleContext* stateCtx = lbSearchState ? gtk_widget_get_style_context(lbSearchState) : nullptr;
    GtkWidget* searchTextField = win->get("searchTextField");
    GtkStyleContext* entryCtx = searchTextField ? gtk_widget_get_style_context(searchTextField) : nullptr;

    if (this->activeQuery.empty()) {
        if (stateCtx) gtk_style_context_remove_class(stateCtx, "search-no-match");
        if (entryCtx) gtk_style_context_remove_class(entryCtx, "search-no-match");
        if (lbSearchState) gtk_label_set_text(GTK_LABEL(lbSearchState), "");
        if (this->ocrHintBtn) gtk_widget_hide(this->ocrHintBtn);
        return;
    }

    if (this->scanInProgress) {
        if (stateCtx) gtk_style_context_remove_class(stateCtx, "search-no-match");
        if (entryCtx) gtk_style_context_remove_class(entryCtx, "search-no-match");
        std::string msg = "检索中 " + std::to_string(this->scanCursorPage) + "/" +
                          std::to_string(this->scanTotalPages) + " 页";
        if (!this->allHits.empty()) {
            msg += " · " + std::to_string(this->allHits.size()) + " 处";
        }
        if (lbSearchState) gtk_label_set_text(GTK_LABEL(lbSearchState), msg.c_str());
        if (this->ocrHintBtn) gtk_widget_hide(this->ocrHintBtn);
        return;
    }

    if (this->allHits.empty()) {
        if (stateCtx) gtk_style_context_add_class(stateCtx, "search-no-match");
        if (entryCtx) gtk_style_context_add_class(entryCtx, "search-no-match");
        bool currentPageNoText = false;
        if (this->control && this->control->getDocument()) {
            const size_t curIdx = this->control->getCurrentPageNo();
            Document* doc = this->control->getDocument();
            std::shared_lock<Document> docLock(*doc);
            if (curIdx < doc->getPageCount()) {
                PageRef pg = doc->getPage(curIdx);
                bool hasText = false;
                if (pg) {
                    if (curIdx < this->pageTextLoaded.size() && this->pageTextLoaded[curIdx]) {
                        hasText = hasNonWhitespace(this->pageTextCache[curIdx]);
                    } else if (pg->getPdfPageNr() != npos) {
                        if (auto pdfPg = doc->getPdfPage(pg->getPdfPageNr())) {
                            hasText = hasNonWhitespace(pdfPg->getFullPageText());
                        }
                    }
                    if (!hasText) {
                        for (const Layer* layer: pg->getLayersView()) {
                            if (!layer->isVisible()) continue;
                            for (const auto& el: layer->getElementsView()) {
                                if (el->getType() == ELEMENT_TEXT &&
                                    hasNonWhitespace(static_cast<const Text*>(el)->getText())) {
                                    hasText = true;
                                    break;
                                }
                            }
                            if (hasText) break;
                        }
                    }
                }
                currentPageNoText = !hasText;
            }
        }
        const bool isScannedNoText =
                (this->scanTotalPages > 0 && !this->docHasAnyPdfText) || currentPageNoText;
        const char* emptyMsg = isScannedNoText ? "当前页/文档无文字层（扫描件）" : "未找到匹配";
        if (lbSearchState) gtk_label_set_text(GTK_LABEL(lbSearchState), emptyMsg);
        if (this->ocrHintBtn) gtk_widget_set_visible(this->ocrHintBtn, isScannedNoText);
        return;
    }

    if (stateCtx) gtk_style_context_remove_class(stateCtx, "search-no-match");
    if (entryCtx) gtk_style_context_remove_class(entryCtx, "search-no-match");
    if (this->ocrHintBtn) gtk_widget_hide(this->ocrHintBtn);

    std::string msg;
    if (this->activeGlobalIdx >= 0 && static_cast<size_t>(this->activeGlobalIdx) < this->allHits.size()) {
        const auto& hit = this->allHits[static_cast<size_t>(this->activeGlobalIdx)];
        msg = std::to_string(this->activeGlobalIdx + 1) + " / " + std::to_string(this->allHits.size()) + " · 第 " +
              std::to_string(hit.pageIdx + 1) + " 页";
    } else {
        msg = "共 " + std::to_string(this->allHits.size()) + " 处（" + std::to_string(this->matchedPageCount) + " 页）";
    }
    if (lbSearchState) gtk_label_set_text(GTK_LABEL(lbSearchState), msg.c_str());
}

void SearchBar::scanPageRange(size_t startPage, size_t endPage, uint64_t gen) {
    if (gen != this->activeSearchGen || !this->control) {
        return;
    }
    Document* doc = this->control->getDocument();
    if (!doc) {
        return;
    }

    doc->lock_shared();
    const size_t nPages = doc->getPageCount();
    ensurePageCacheForDoc(doc, nPages);
    const size_t clampedEnd = std::min(endPage, nPages);
    for (size_t i = startPage; i < clampedEnd; ++i) {
        PageRef pg = doc->getPage(i);
        std::vector<XojPdfRectangle> pageRects;
        if (pg->getPdfPageNr() != npos) {
            if (auto pdfPg = doc->getPdfPage(pg->getPdfPageNr())) {
                pageRects = pdfPg->findTextCase(this->activeQuery, this->caseSensitive);
                if (!this->pageTextLoaded[i]) {
                    this->pageTextCache[i] = pdfPg->getFullPageText();
                    this->pageTextLoaded[i] = true;
                    if (!this->docHasAnyPdfText && hasNonWhitespace(this->pageTextCache[i])) {
                        this->docHasAnyPdfText = true;
                    }
                }
            }
        }
        std::string layerText;
        for (const Layer* layer: pg->getLayersView()) {
            if (!layer->isVisible()) {
                continue;
            }
            for (const auto& el: layer->getElementsView()) {
                if (el->getType() == ELEMENT_TEXT) {
                    const auto* t = static_cast<const Text*>(el);
                    auto tr = t->findText(this->activeQuery, this->caseSensitive);
                    pageRects.insert(pageRects.end(), tr.begin(), tr.end());
                    if (!layerText.empty()) layerText.push_back('\n');
                    layerText += t->getText();
                    if (!this->docHasAnyPdfText && hasNonWhitespace(t->getText())) {
                        this->docHasAnyPdfText = true;
                    }
                }
            }
        }

        if (!pageRects.empty()) {
            ++this->matchedPageCount;
            std::string combined = this->pageTextCache[i];
            if (!layerText.empty()) {
                if (!combined.empty()) combined.push_back('\n');
                combined += layerText;
            }
            const auto textPositions = collectMatchPositions(combined, this->activeQuery, this->caseSensitive);
            const bool darkTheme = this->control->getWindow() && this->control->getWindow()->isDarkTheme();
            for (size_t k = 0; k < pageRects.size(); ++k) {
                std::string snippet;
                if (k < textPositions.size()) {
                    snippet = makeMarkupSnippet(combined, textPositions[k], this->activeQuery.size(), darkTheme);
                } else {
                    snippet = makeFallbackMarkup(this->activeQuery, k + 1, darkTheme);
                }
                this->allHits.push_back({i, k + 1, std::move(snippet), pageRects[k]});
            }
        }
    }
    doc->unlock_shared();
    this->scanCursorPage = clampedEnd;
}

void SearchBar::finalizeScanUi(uint64_t gen) {
    if (gen != this->activeSearchGen) {
        return;
    }
    this->scanInProgress = false;
    if (this->renderedCount < RESULTS_RENDER_BATCH_SIZE) {
        appendRenderedBatch(RESULTS_RENDER_BATCH_SIZE - this->renderedCount);
    }
    updateMatchSummaryLabel();
}

gboolean SearchBar::onBatchScanIdle(gpointer userData) {
    auto* self = static_cast<SearchBar*>(userData);
    if (!self || !self->scanInProgress) {
        return G_SOURCE_REMOVE;
    }
    const uint64_t gen = self->activeSearchGen;
    const size_t nextEnd = std::min(self->scanTotalPages, self->scanCursorPage + ASYNC_SCAN_PAGES_PER_TICK);
    self->scanPageRange(self->scanCursorPage, nextEnd, gen);
    if (self->renderedCount < RESULTS_RENDER_BATCH_SIZE && !self->allHits.empty()) {
        self->appendRenderedBatch(RESULTS_RENDER_BATCH_SIZE - self->renderedCount);
    }
    if (self->scanCursorPage >= self->scanTotalPages) {
        self->scanIdleId = 0;
        self->finalizeScanUi(gen);
        return G_SOURCE_REMOVE;
    }
    self->updateMatchSummaryLabel();
    return G_SOURCE_CONTINUE;
}

void SearchBar::jumpToGlobalIndex(size_t globalIdx, bool collapseList) {
    if (globalIdx >= this->allHits.size() || !this->control) {
        return;
    }
    MainWindow* win = this->control->getWindow();
    GtkWidget* searchTextField = win ? win->get("searchTextField") : nullptr;
    if (this->activeQuery.empty()) {
        return;
    }

    const HitItem& hit = this->allHits[globalIdx];
    this->activeGlobalIdx = static_cast<int>(globalIdx);
    this->page = hit.pageIdx;
    this->indexInPage = hit.occInPage;

    if (this->activeHighlightPage != static_cast<size_t>(-1) && this->activeHighlightPage != hit.pageIdx) {
        control->searchTextOnPage("", this->activeHighlightPage, 0, nullptr, nullptr, this->caseSensitive);
    }

    XojPdfRectangle matchRect = hit.rect;
    size_t occ = 0;
    const bool found = control->searchTextOnPage(this->activeQuery, hit.pageIdx, hit.occInPage, &occ, &matchRect,
                                                 this->caseSensitive);
    this->occurrences = occ;
    this->activeHighlightPage = hit.pageIdx;

    if (found) {
        if (auto* nav = control->getNavigationHistory()) {
            nav->recordNavPoint();
        }
        this->searchActive = true;
        if (win) {
            win->armSearchFocusGuard(360);
            if (FloatingHud* hud = win->getFloatingHud()) {
                hud->setSearchNavigating(true);
            }
        }
        control->getScrollHandler()->scrollToPage(hit.pageIdx, matchRect);
        if (win) {
            if (FloatingHud* hud = win->getFloatingHud()) {
                hud->setSearchNavigating(false);
            }
            win->flashTargetRect(hit.pageIdx, matchRect);
        }
    }

    if (collapseList && this->resultsRevealer) {
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->resultsRevealer), FALSE);
    }
    updateMatchSummaryLabel();
    if (searchTextField) {
        gtk_widget_grab_focus(searchTextField);
        gtk_editable_set_position(GTK_EDITABLE(searchTextField), -1);
    }
}

void SearchBar::search(const char* text) {
    cancelPendingScan();
    clearResultsList();
    this->indexInPage = 0;
    this->page = control->getCurrentPageNo();
    this->activeQuery = text ? text : "";

    if (this->activeQuery.empty()) {
        clearAllPageHighlights();
        updateMatchSummaryLabel();
        gtk_css_provider_load_from_data(cssTextFild, "", -1, nullptr);
        return;
    }

    // Highlight exact-case matches on the current page immediately without jumping viewport
    this->activeHighlightPage = this->page;
    searchTextOnCurrentPage(this->activeQuery.c_str(), 1, &this->occurrences, nullptr);

    Document* doc = control->getDocument();
    if (!doc) {
        return;
    }
    doc->lock_shared();
    const size_t nPages = doc->getPageCount();
    ensurePageCacheForDoc(doc, nPages);
    doc->unlock_shared();

    this->scanCursorPage = 0;
    this->scanTotalPages = nPages;
    const uint64_t gen = this->activeSearchGen;

    if (nPages <= SYNC_SCAN_PAGE_THRESHOLD) {
        scanPageRange(0, nPages, gen);
        finalizeScanUi(gen);
    } else {
        this->scanInProgress = true;
        const size_t firstEnd = std::min(nPages, ASYNC_SCAN_PAGES_PER_TICK);
        scanPageRange(0, firstEnd, gen);
        appendRenderedBatch(RESULTS_RENDER_BATCH_SIZE);
        if (this->scanCursorPage >= nPages) {
            finalizeScanUi(gen);
        } else {
            updateMatchSummaryLabel();
            this->scanIdleId = g_idle_add(onBatchScanIdle, this);
        }
    }
    gtk_css_provider_load_from_data(cssTextFild, "", -1, nullptr);
}

void SearchBar::searchTextChangedCallback(GtkSearchEntry* entry, SearchBar* searchBar) {
    searchBar->searchActive = false;
    const char* text = gtk_entry_get_text(GTK_ENTRY(entry));
    searchBar->search(text);
}

void SearchBar::buttonCloseSearchClicked(GtkButton*, SearchBar* searchBar) { searchBar->showSearchBar(false); }

void SearchBar::searchNext() {
    if (this->allHits.empty()) {
        return;
    }
    const size_t nextIdx =
            (this->activeGlobalIdx < 0) ? 0 : ((static_cast<size_t>(this->activeGlobalIdx) + 1) % this->allHits.size());
    jumpToGlobalIndex(nextIdx, /*collapseList=*/false);
}

void SearchBar::searchPrevious() {
    if (this->allHits.empty()) {
        return;
    }
    const size_t prevIdx = (this->activeGlobalIdx <= 0) ? (this->allHits.size() - 1)
                                                        : (static_cast<size_t>(this->activeGlobalIdx) - 1);
    jumpToGlobalIndex(prevIdx, /*collapseList=*/false);
}

void SearchBar::showSearchBar(bool show) {
    MainWindow* win = control->getWindow();
    GtkWidget* revealer = win->getSearchBarRevealer();
    GtkWidget* searchBar = win->get("searchBar");

    if (show) {
        if (win->getTranslatePopover()) {
            win->getTranslatePopover()->hideIfUnpinned();
        }
        win->updateSearchCardOffset();
        GtkWidget* searchTextField = win->get("searchTextField");
        if (searchTextField) {
            win->syncImeForFocus(true, searchTextField);
        }
        if (searchBar) {
            gtk_widget_show_all(searchBar);
        }
        if (revealer) {
            gtk_widget_show(revealer);
            gtk_revealer_set_reveal_child(GTK_REVEALER(revealer), TRUE);
        }
        if (searchTextField) {
            const char* existing = gtk_entry_get_text(GTK_ENTRY(searchTextField));
            if (existing && *existing != 0) {
                search(existing);
            } else if (this->resultsRevealer) {
                gtk_revealer_set_reveal_child(GTK_REVEALER(this->resultsRevealer), FALSE);
            }
            gtk_widget_grab_focus(searchTextField);
            gtk_editable_set_position(GTK_EDITABLE(searchTextField), -1);
            struct FocusRetryCtx {
                SearchBar* self;
                std::weak_ptr<bool> alive;
                MainWindow* win;
                GtkWidget* revealer;
                GtkWidget* entry;
                guint sourceId = 0;
            };
            auto scheduleRetry = [&](guint delayMs) {
                auto* ctx = new FocusRetryCtx{this, this->aliveToken, win, revealer, searchTextField, 0};
                if (ctx->revealer) {
                    g_object_ref(ctx->revealer);
                }
                g_object_ref(ctx->entry);
                auto cb = +[](gpointer p) -> gboolean {
                    auto* c = static_cast<FocusRetryCtx*>(p);
                    if (auto alive = c->alive.lock(); alive && *alive && c->self) {
                        auto& ids = c->self->focusRetrySourceIds;
                        ids.erase(std::remove(ids.begin(), ids.end(), c->sourceId), ids.end());
                        const bool stillOpen = !c->revealer || gtk_revealer_get_reveal_child(GTK_REVEALER(c->revealer));
                        if (stillOpen && c->win && !c->win->isDestroyingWindow() &&
                            gtk_widget_get_mapped(c->entry) && gtk_widget_get_visible(c->entry)) {
                            c->win->syncImeForFocus(true, c->entry);
                            if (!gtk_widget_has_focus(c->entry)) {
                                gtk_widget_grab_focus(c->entry);
                                gtk_editable_set_position(GTK_EDITABLE(c->entry), -1);
                            }
                        }
                    }
                    return G_SOURCE_REMOVE;
                };
                auto destroyCb = +[](gpointer p) {
                    auto* c = static_cast<FocusRetryCtx*>(p);
                    if (c->revealer) {
                        g_object_unref(c->revealer);
                    }
                    g_object_unref(c->entry);
                    delete c;
                };
                guint id = (delayMs == 0) ? g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, cb, ctx, destroyCb)
                                          : g_timeout_add_full(G_PRIORITY_DEFAULT, delayMs, cb, ctx, destroyCb);
                ctx->sourceId = id;
                this->focusRetrySourceIds.push_back(id);
            };
            scheduleRetry(0);
            scheduleRetry(35);
        }
        this->indexInPage = 0;
    } else {
        cancelPendingScan();
        searchActive = false;
        clearResultsList();
        this->activeQuery.clear();
        win->armSearchFocusGuard(0);
        GtkWidget* focused = gtk_window_get_focus(GTK_WINDOW(win->getWindow()));
        const bool focusInSearch =
                focused && searchBar && (focused == searchBar || gtk_widget_is_ancestor(focused, searchBar));
        if (revealer) {
            gtk_revealer_set_reveal_child(GTK_REVEALER(revealer), FALSE);
            if (control->getSettings()->isReduceMotionEnabled()) {
                gtk_widget_hide(revealer);
            }
        } else if (searchBar) {
            gtk_widget_hide(searchBar);
        }
        if (focusInSearch) {
            if (XournalView* xv = win->getXournal()) {
                xv->requestFocus();
            }
            win->syncImeForFocus(false, nullptr);
        }
        clearAllPageHighlights();
    }
}
