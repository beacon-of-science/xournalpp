#include "SearchBar.h"

#include <string>  // for allocator, string

#include <gdk/gdk.h>         // for GdkEventKey, GDK_SHIFT_MASK
#include <gdk/gdkkeysyms.h>  // for GDK_KEY_Return
#include <glib-object.h>     // for G_CALLBACK, g_signal_connect
#include <glib.h>            // for g_free, g_strdup_printf

#include "control/Control.h"            // for Control
#include "control/NavigationHistory.h"  // for NavigationHistory
#include "control/ScrollHandler.h"      // for ScrollHandler
#include "control/settings/Settings.h"  // for Settings
#include "control/zoom/ZoomControl.h"   // for ZoomControl
#include "gui/FloatingHud.h"            // for FloatingHud
#include "gui/MainWindow.h"             // for MainWindow
#include "gui/XournalView.h"            // for XournalView
#include "model/Document.h"            // for Document
#include "util/PlaceholderString.h"    // for PlaceholderString
#include "util/i18n.h"                 // for _, FC, _F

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
                         // Grab focus again since searching will take away focus
                         gtk_widget_grab_focus(GTK_WIDGET(e));
                     }),
                     this);
    g_signal_connect(searchTextField, "previous-match", G_CALLBACK(+[](GtkSearchEntry* e, gpointer d) {
                         static_cast<SearchBar*>(d)->searchPrevious();
                         // Grab focus again since searching will take away focus
                         gtk_widget_grab_focus(GTK_WIDGET(e));
                     }),
                     this);
#if GTK_MAJOR_VERSION == 3
    GtkBindingSet* bindingSet = gtk_binding_set_by_class(GTK_SEARCH_ENTRY_GET_CLASS(searchTextField));
    gtk_binding_entry_add_signal(bindingSet, GDK_KEY_Return, GdkModifierType(0), "next-match", 0);
    gtk_binding_entry_add_signal(bindingSet, GDK_KEY_Return, GDK_SHIFT_MASK, "previous-match", 0);
#else
    GtkEventController* ctrl = gtk_shortcut_controller_new();
    gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(ctrl),
                                         gtk_shortcut_new(gtk_keyval_trigger_new(GDK_KEY_Return, GdkModifierType(0)),
                                                          gtk_signal_action_new("next-match")));
    gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(ctrl),
                                         gtk_shortcut_new(gtk_keyval_trigger_new(GDK_KEY_Return, GDK_SHIFT_MASK),
                                                          gtk_signal_action_new("previous-match")));
    gtk_widget_add_controller(searchTextField, ctrl);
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

void SearchBar::search(const char* text) {
    MainWindow* win = control->getWindow();
    GtkWidget* lbSearchState = win->get("lbSearchState");
    GtkWidget* searchTextField = win->get("searchTextField");
    GtkStyleContext* stateCtx = lbSearchState ? gtk_widget_get_style_context(lbSearchState) : nullptr;

    bool found = true;
    this->indexInPage = 0;

    if (*text != 0) {
        found = searchTextOnCurrentPage(text, 1, &this->occurrences, nullptr);
        if (found) {
            if (stateCtx) {
                gtk_style_context_remove_class(stateCtx, "search-no-match");
            }
            const std::string msg = "本页 " + std::to_string(occurrences) + " 处";
            gtk_label_set_text(GTK_LABEL(lbSearchState), msg.c_str());
        } else {
            // Check other pages so users immediately see cross-page matches instead of a scary red "not found"
            const size_t pageCount = control->getDocument()->getPageCount();
            size_t firstOtherPage = pageCount;
            size_t firstOtherCount = 0;
            for (size_t i = 0; i < pageCount; ++i) {
                if (i == this->page) {
                    continue;
                }
                size_t cnt = 0;
                if (control->searchTextOnPage(text, i, 1, &cnt, nullptr) && cnt > 0) {
                    firstOtherPage = i;
                    firstOtherCount = cnt;
                    break;
                }
            }
            if (firstOtherPage < pageCount) {
                if (stateCtx) {
                    gtk_style_context_remove_class(stateCtx, "search-no-match");
                }
                // Clear current empty state and jump smoothly to first matching page
                this->page = firstOtherPage;
                this->indexInPage = 1;
                XojPdfRectangle matchRect{};
                if (control->searchTextOnPage(text, firstOtherPage, 1, &this->occurrences, &matchRect)) {
                    win->armSearchFocusGuard(360);
                    if (FloatingHud* hud = win->getFloatingHud()) {
                        hud->setSearchNavigating(true);
                    }
                    control->getScrollHandler()->scrollToPage(firstOtherPage, matchRect);
                    if (FloatingHud* hud = win->getFloatingHud()) {
                        hud->setSearchNavigating(false);
                    }
                    const std::string msg = "第 " + std::to_string(firstOtherPage + 1) + " 页 · 1/" +
                                            std::to_string(this->occurrences);
                    gtk_label_set_text(GTK_LABEL(lbSearchState), msg.c_str());
                    if (searchTextField) {
                        gtk_widget_grab_focus(searchTextField);
                        gtk_editable_set_position(GTK_EDITABLE(searchTextField), -1);
                    }
                } else {
                    const std::string msg = "第 " + std::to_string(firstOtherPage + 1) + " 页有 " +
                                            std::to_string(firstOtherCount) + " 处匹配";
                    gtk_label_set_text(GTK_LABEL(lbSearchState), msg.c_str());
                }
                found = true;
            } else {
                if (stateCtx) {
                    gtk_style_context_add_class(stateCtx, "search-no-match");
                }
                gtk_label_set_text(GTK_LABEL(lbSearchState), "未找到匹配");
            }
        }
    } else {
        searchTextOnCurrentPage("", 1, nullptr, nullptr);
        if (stateCtx) {
            gtk_style_context_remove_class(stateCtx, "search-no-match");
        }
        gtk_label_set_text(GTK_LABEL(lbSearchState), "");
    }

    if (searchTextField) {
        GtkStyleContext* entryCtx = gtk_widget_get_style_context(searchTextField);
        if (found) {
            gtk_style_context_remove_class(entryCtx, "search-no-match");
        } else {
            gtk_style_context_add_class(entryCtx, "search-no-match");
        }
    }
    gtk_css_provider_load_from_data(cssTextFild, "", -1, nullptr);
}

void SearchBar::searchTextChangedCallback(GtkSearchEntry* entry, SearchBar* searchBar) {
    searchBar->searchActive = false;
    const char* text = gtk_entry_get_text(GTK_ENTRY(entry));
    searchBar->search(text);
}

void SearchBar::buttonCloseSearchClicked(GtkButton* button, SearchBar* searchBar) { searchBar->showSearchBar(false); }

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
    // Search backwards through the pages, wrapping around if needed.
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
            control->searchTextOnPage(text, page, 1, &occurrences, nullptr);  // clear the active marker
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
            control->searchTextOnPage(text, page, 1, &occurrences, nullptr);  // clear the active marker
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
            gtk_widget_grab_focus(searchTextField);
            gtk_editable_set_position(GTK_EDITABLE(searchTextField), -1);
            // Re-assert focus & IME once GtkRevealer maps the entry on screen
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
