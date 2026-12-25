#include "SearchBar.h"

#include <algorithm>
#include <string>

#include <gdk/gdk.h>         // for GdkEventKey, GDK_SHIFT_MASK
#include <gdk/gdkkeysyms.h>  // for GDK_KEY_Return
#include <glib-object.h>     // for G_CALLBACK, g_signal_connect
#include <glib.h>            // for g_free, g_markup_escape_text

#include "control/Control.h"            // for Control
#include "control/NavigationHistory.h"  // for NavigationHistory
#include "control/ScrollHandler.h"      // for ScrollHandler
#include "control/settings/Settings.h"  // for Settings
#include "control/zoom/ZoomControl.h"   // for ZoomControl
#include "gui/FloatingHud.h"            // for FloatingHud
#include "gui/MainWindow.h"             // for MainWindow
#include "gui/XournalView.h"            // for XournalView
#include "model/Document.h"            // for Document
#include "model/Layer.h"
#include "model/Text.h"
#include "model/XojPage.h"
#include "pdf/base/XojPdfPage.h"

namespace {
constexpr size_t MAX_SEARCH_RESULTS = 120;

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

std::string makeMarkupSnippet(const std::string& rawPageText, const std::string& matchStartPtrSrc,
                              size_t matchBytePos, size_t matchByteLen) {
    (void)matchStartPtrSrc;
    const char* begin = rawPageText.c_str();
    const char* end = begin + rawPageText.size();
    const char* mStart = begin + std::min(matchBytePos, rawPageText.size());
    const char* mEnd = begin + std::min(matchBytePos + matchByteLen, rawPageText.size());

    // Snap safely to valid UTF-8 boundaries
    if (!g_utf8_validate(begin, static_cast<gssize>(rawPageText.size()), nullptr)) {
        gchar* esc = g_markup_escape_text(collapseWhitespace(rawPageText.substr(matchBytePos, matchByteLen)).c_str(), -1);
        std::string res = std::string("<b>") + (esc ? esc : "") + "</b>";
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
    markup += "<span weight='bold' foreground='#295FCF' background='#E7EFFF'>";
    if (eMid) markup += eMid;
    markup += "</span>";
    if (ePost) markup += ePost;
    if (ctxEnd < end) markup += "…";

    g_free(ePre);
    g_free(eMid);
    g_free(ePost);
    return markup;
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
        this->resultsRevealer =
                static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(searchBar), "search-results-revealer"));
        this->resultsList = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(searchBar), "search-results-list"));
    }
    if (this->caseBtn) {
        g_signal_connect(this->caseBtn, "toggled",
                         G_CALLBACK(+[](GtkToggleButton* tb, gpointer d) {
                             auto* self = static_cast<SearchBar*>(d);
                             self->caseSensitive = gtk_toggle_button_get_active(tb) != FALSE;
                             if (MainWindow* w = self->control->getWindow()) {
                                 if (GtkWidget* e = w->get("searchTextField")) {
                                     self->search(gtk_entry_get_text(GTK_ENTRY(e)));
                                 }
                             }
                         }),
                         this);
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

SearchBar::~SearchBar() { this->control = nullptr; }

auto SearchBar::searchTextOnCurrentPage(const char* text, size_t index, size_t* occurrences, XojPdfRectangle* matchRect)
        -> bool {
    size_t p = control->getCurrentPageNo();
    this->page = p;
    return control->searchTextOnPage(text, p, index, occurrences, matchRect);
}

void SearchBar::clearResultsList() {
    this->hits.clear();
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

void SearchBar::jumpToHit(size_t pageIdx, size_t occInPage) {
    MainWindow* win = control->getWindow();
    GtkWidget* searchTextField = win->get("searchTextField");
    const char* text = searchTextField ? gtk_entry_get_text(GTK_ENTRY(searchTextField)) : "";
    if (!text || *text == 0) {
        return;
    }
    GtkWidget* lbSearchState = win->get("lbSearchState");
    this->page = pageIdx;
    this->indexInPage = occInPage;

    XojPdfRectangle matchRect{};
    size_t occ = 0;
    const bool found = control->searchTextOnPage(text, pageIdx, occInPage, &occ, &matchRect);
    this->occurrences = occ;
    if (found) {
        if (auto* nav = control->getNavigationHistory()) {
            nav->recordNavPoint();
        }
        this->searchActive = true;
        win->armSearchFocusGuard(360);
        if (FloatingHud* hud = win->getFloatingHud()) {
            hud->setSearchNavigating(true);
        }
        control->getScrollHandler()->scrollToPage(pageIdx, matchRect);
        if (FloatingHud* hud = win->getFloatingHud()) {
            hud->setSearchNavigating(false);
        }
        const std::string msg = "第 " + std::to_string(pageIdx + 1) + " 页 · " + std::to_string(occInPage) + "/" +
                                std::to_string(std::max<size_t>(1, occ));
        if (lbSearchState) {
            gtk_label_set_text(GTK_LABEL(lbSearchState), msg.c_str());
        }
    }
    if (searchTextField) {
        gtk_widget_grab_focus(searchTextField);
        gtk_editable_set_position(GTK_EDITABLE(searchTextField), -1);
    }
}

void SearchBar::rebuildResultsList(const std::string& query) {
    clearResultsList();
    MainWindow* win = control->getWindow();
    GtkWidget* lbSearchState = win->get("lbSearchState");
    GtkStyleContext* stateCtx = lbSearchState ? gtk_widget_get_style_context(lbSearchState) : nullptr;
    GtkWidget* searchTextField = win->get("searchTextField");
    GtkStyleContext* entryCtx = searchTextField ? gtk_widget_get_style_context(searchTextField) : nullptr;

    if (query.empty()) {
        if (stateCtx) gtk_style_context_remove_class(stateCtx, "search-no-match");
        if (entryCtx) gtk_style_context_remove_class(entryCtx, "search-no-match");
        if (lbSearchState) gtk_label_set_text(GTK_LABEL(lbSearchState), "");
        return;
    }

    Document* doc = control->getDocument();
    if (!doc) {
        return;
    }

    const std::string needle = normalizeForCase(query, this->caseSensitive);
    size_t totalMatches = 0;
    size_t matchedPages = 0;

    doc->lock_shared();
    const size_t nPages = doc->getPageCount();
    for (size_t i = 0; i < nPages; ++i) {
        PageRef pg = doc->getPage(i);
        std::string pageText;
        if (pg->getPdfPageNr() != npos) {
            if (auto pdfPg = doc->getPdfPage(pg->getPdfPageNr())) {
                pageText = pdfPg->getFullPageText();
            }
        }
        // Append editable Xournal text elements on this page
        for (const Layer* layer: pg->getLayersView()) {
            for (const auto& el: layer->getElementsView()) {
                if (el->getType() == ELEMENT_TEXT) {
                    if (!pageText.empty()) pageText.push_back('\n');
                    pageText += static_cast<const Text*>(el)->getText();
                }
            }
        }
        if (pageText.empty()) {
            continue;
        }
        const std::string hay = normalizeForCase(pageText, this->caseSensitive);
        // If byte length differs under Unicode casefold, fall back to direct substring check on raw text
        const bool sameMap = (hay.size() == pageText.size());
        size_t pos = 0;
        size_t occInPage = 0;
        while ((pos = hay.find(needle, pos)) != std::string::npos) {
            ++occInPage;
            ++totalMatches;
            if (this->hits.size() < MAX_SEARCH_RESULTS) {
                std::string snippet;
                if (sameMap) {
                    snippet = makeMarkupSnippet(pageText, pageText, pos, needle.size());
                } else {
                    gchar* esc = g_markup_escape_text(query.c_str(), -1);
                    snippet = std::string("<span weight='bold' foreground='#295FCF' background='#E7EFFF'>") +
                              (esc ? esc : "") + "</span>";
                    g_free(esc);
                }
                this->hits.push_back({i, occInPage, std::move(snippet)});
            }
            pos += std::max<size_t>(1, needle.size());
        }
        if (occInPage > 0) {
            ++matchedPages;
        }
    }
    doc->unlock_shared();

    if (totalMatches == 0) {
        if (stateCtx) gtk_style_context_add_class(stateCtx, "search-no-match");
        if (entryCtx) gtk_style_context_add_class(entryCtx, "search-no-match");
        if (lbSearchState) gtk_label_set_text(GTK_LABEL(lbSearchState), "未找到匹配");
        return;
    }

    if (stateCtx) gtk_style_context_remove_class(stateCtx, "search-no-match");
    if (entryCtx) gtk_style_context_remove_class(entryCtx, "search-no-match");
    std::string summary = "共 " + std::to_string(totalMatches) + " 处（" + std::to_string(matchedPages) + " 页）";
    if (totalMatches > MAX_SEARCH_RESULTS) {
        summary += " · 显示前 " + std::to_string(MAX_SEARCH_RESULTS);
    }
    if (lbSearchState) gtk_label_set_text(GTK_LABEL(lbSearchState), summary.c_str());

    if (!this->resultsList) {
        return;
    }

    struct HitCtx {
        SearchBar* self;
        size_t pageIdx;
        size_t occInPage;
    };

    size_t lastGroupPage = npos;
    for (const auto& hit: this->hits) {
        if (hit.pageIdx != lastGroupPage) {
            lastGroupPage = hit.pageIdx;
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

        GtkWidget* lbl = gtk_label_new(nullptr);
        gtk_label_set_markup(GTK_LABEL(lbl), hit.markupSnippet.c_str());
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(lbl), 42);
        gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "floating-search-snippet");
        gtk_container_add(GTK_CONTAINER(btn), lbl);

        g_signal_connect_data(
                btn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer p) {
                    auto* c = static_cast<HitCtx*>(p);
                    c->self->jumpToHit(c->pageIdx, c->occInPage);
                }),
                new HitCtx{this, hit.pageIdx, hit.occInPage},
                [](gpointer p, GClosure*) { delete static_cast<HitCtx*>(p); }, GConnectFlags(0));

        gtk_box_pack_start(GTK_BOX(this->resultsList), btn, FALSE, FALSE, 0);
    }

    gtk_widget_show_all(this->resultsList);
    if (this->resultsRevealer) {
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->resultsRevealer), TRUE);
    }
}

void SearchBar::search(const char* text) {
    this->indexInPage = 0;
    this->page = control->getCurrentPageNo();

    if (*text != 0) {
        // Highlight matches on the current page without stealing viewport scroll during live typing
        searchTextOnCurrentPage(text, 1, &this->occurrences, nullptr);
        rebuildResultsList(text);
    } else {
        searchTextOnCurrentPage("", 1, nullptr, nullptr);
        clearResultsList();
        MainWindow* win = control->getWindow();
        if (GtkWidget* lbSearchState = win->get("lbSearchState")) {
            gtk_style_context_remove_class(gtk_widget_get_style_context(lbSearchState), "search-no-match");
            gtk_label_set_text(GTK_LABEL(lbSearchState), "");
        }
        if (GtkWidget* searchTextField = win->get("searchTextField")) {
            gtk_style_context_remove_class(gtk_widget_get_style_context(searchTextField), "search-no-match");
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

template <class Fun>
void SearchBar::search(Fun next) {
    MainWindow* win = control->getWindow();
    GtkWidget* searchTextField = win->get("searchTextField");
    const char* text = gtk_entry_get_text(GTK_ENTRY(searchTextField));
    GtkWidget* lbSearchState = win->get("lbSearchState");
    if (*text == 0) {
        return;
    }
    const size_t originalPage = page;

    XojPdfRectangle matchRect = XojPdfRectangle();
    for (;;) {
        next(text);
        const bool found = control->searchTextOnPage(text, page, indexInPage, &occurrences, &matchRect);

        if (found) {
            if (!searchActive) {
                control->getNavigationHistory()->recordNavPoint();
                searchActive = true;
            }
            win->armSearchFocusGuard(360);
            if (FloatingHud* hud = win->getFloatingHud()) {
                hud->setSearchNavigating(true);
            }
            control->getScrollHandler()->scrollToPage(page, matchRect);
            if (FloatingHud* hud = win->getFloatingHud()) {
                hud->setSearchNavigating(false);
            }
            if (searchTextField) {
                gtk_widget_grab_focus(searchTextField);
                gtk_editable_set_position(GTK_EDITABLE(searchTextField), -1);
            }
            if (GtkStyleContext* stateCtx = lbSearchState ? gtk_widget_get_style_context(lbSearchState) : nullptr) {
                gtk_style_context_remove_class(stateCtx, "search-no-match");
            }
            const std::string msg = "第 " + std::to_string(page + 1) + " 页 · " + std::to_string(indexInPage) + "/" +
                                    std::to_string(occurrences);
            gtk_label_set_text(GTK_LABEL(lbSearchState), msg.c_str());
            return;
        }
        if (page == originalPage) {
            if (GtkStyleContext* stateCtx = lbSearchState ? gtk_widget_get_style_context(lbSearchState) : nullptr) {
                gtk_style_context_add_class(stateCtx, "search-no-match");
            }
            gtk_label_set_text(GTK_LABEL(lbSearchState), "未找到匹配");
            return;
        }
    }
}

void SearchBar::searchNext() {
    size_t pageCount = control->getDocument()->getPageCount();
    search([&](const char* text) {
        indexInPage++;
        if (indexInPage > occurrences) {
            control->searchTextOnPage(text, page, 1, &occurrences, nullptr);
            page++;
            if (page >= pageCount) {
                page = 0;
            }
            indexInPage = 1;
        }
    });
}

void SearchBar::searchPrevious() {
    size_t pageCount = control->getDocument()->getPageCount();
    search([&](const char* text) {
        indexInPage--;
        if (indexInPage == 0 || indexInPage >= occurrences) {
            control->searchTextOnPage(text, page, 1, &occurrences, nullptr);
            page--;
            if (page > pageCount) {
                page = pageCount - 1;
            }
            control->searchTextOnPage(text, page, 1, &occurrences, nullptr);
            indexInPage = occurrences;
        }
    });
}

void SearchBar::showSearchBar(bool show) {
    MainWindow* win = control->getWindow();
    GtkWidget* revealer = win->getSearchBarRevealer();
    GtkWidget* searchBar = win->get("searchBar");

    if (show) {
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
                rebuildResultsList(existing);
            } else if (this->resultsRevealer) {
                gtk_revealer_set_reveal_child(GTK_REVEALER(this->resultsRevealer), FALSE);
            }
            gtk_widget_grab_focus(searchTextField);
            gtk_editable_set_position(GTK_EDITABLE(searchTextField), -1);
            struct FocusRetryCtx {
                MainWindow* win;
                GtkWidget* revealer;
                GtkWidget* entry;
            };
            auto scheduleRetry = [&](guint delayMs) {
                auto* ctx = new FocusRetryCtx{win, revealer, searchTextField};
                if (ctx->revealer) {
                    g_object_ref(ctx->revealer);
                }
                g_object_ref(ctx->entry);
                auto cb = +[](gpointer p) -> gboolean {
                    auto* c = static_cast<FocusRetryCtx*>(p);
                    const bool stillOpen =
                            !c->revealer || gtk_revealer_get_reveal_child(GTK_REVEALER(c->revealer));
                    if (stillOpen && gtk_widget_get_mapped(c->entry) && gtk_widget_get_visible(c->entry)) {
                        c->win->syncImeForFocus(true, c->entry);
                        if (!gtk_widget_has_focus(c->entry)) {
                            gtk_widget_grab_focus(c->entry);
                            gtk_editable_set_position(GTK_EDITABLE(c->entry), -1);
                        }
                    }
                    if (c->revealer) {
                        g_object_unref(c->revealer);
                    }
                    g_object_unref(c->entry);
                    delete c;
                    return G_SOURCE_REMOVE;
                };
                if (delayMs == 0) {
                    g_idle_add(cb, ctx);
                } else {
                    g_timeout_add(delayMs, cb, ctx);
                }
            };
            scheduleRetry(0);
            scheduleRetry(35);
        }
        this->indexInPage = 0;
    } else {
        searchActive = false;
        clearResultsList();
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
        const size_t pageCount = control->getDocument()->getPageCount();
        for (size_t i = pageCount - 1; i < pageCount; i--) {
            control->searchTextOnPage("", i, 0, nullptr, nullptr);
        }
    }
}
