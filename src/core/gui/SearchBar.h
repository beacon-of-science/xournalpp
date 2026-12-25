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
#include <string>
#include <vector>

#include <gtk/gtk.h>             // for GtkButton, GtkEntry
#include <gtk/gtkcssprovider.h>  // for GtkCssProvider

class Control;
class XojPdfRectangle;

class SearchBar {
public:
    SearchBar(Control* control);
    virtual ~SearchBar();

    void showSearchBar(bool show);

private:
    struct HitItem {
        size_t pageIdx = 0;
        size_t occInPage = 1;  // 1-based match index inside page
        std::string markupSnippet;
    };

    static void buttonCloseSearchClicked(GtkButton* button, SearchBar* searchBar);
    static void searchTextChangedCallback(GtkSearchEntry* entry, SearchBar* searchBar);

    static void buttonNextSearchClicked(GtkButton* button, SearchBar* searchBar);
    static void buttonPreviousSearchClicked(GtkButton* button, SearchBar* searchBar);

    template <class Fun>
    void search(Fun next);

    void searchNext();
    void searchPrevious();

    void search(const char* text);
    void rebuildResultsList(const std::string& query);
    void clearResultsList();
    void jumpToHit(size_t pageIdx, size_t occInPage);
    bool searchTextOnCurrentPage(const char* text, size_t index, size_t* occurrences, XojPdfRectangle* matchRect);

private:
    Control* control;
    GtkCssProvider* cssTextFild;
    GtkWidget* caseBtn = nullptr;
    GtkWidget* resultsRevealer = nullptr;
    GtkWidget* resultsList = nullptr;
    std::vector<HitItem> hits;
    size_t page = 0;
    size_t indexInPage = 0;
    size_t occurrences = 0;
    bool caseSensitive = false;
    bool searchActive = false;
};
