/*
 * Xournal++
 *
 * Modern Studio PDF Outline / Table of Contents Sidebar Page
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstddef>  // for size_t
#include <memory>   // for unique_ptr
#include <string>   // for string
#include <vector>   // for vector

#include <glib.h>     // for gboolean, guint
#include <gtk/gtk.h>  // for GtkWidget, GtkTreeModel

#include "gui/IconNameHelper.h"               // for IconNameHelper
#include "gui/sidebar/AbstractSidebarPage.h"  // for AbstractSidebarPage
#include "model/DocumentChangeType.h"         // for DocumentChangeType
#include "model/LinkDestination.h"            // for XojLinkDest

class Control;

class SidebarIndexPage: public AbstractSidebarPage {
public:
    explicit SidebarIndexPage(Control* control);
    ~SidebarIndexPage() override;

public:
    void enableSidebar() override;
    void disableSidebar() override;
    void layout() override;

    std::string getName() override;
    std::string getIconName() override;
    bool hasData() override;
    GtkWidget* getWidget() override;

    void selectPageNr(size_t page, size_t pdfPage) override;
    void documentChanged(DocumentChangeType type) override;
    void pageInserted(size_t page) override;
    void pageDeleted(size_t page) override;

private:
    struct TocNode {
        SidebarIndexPage* owner = nullptr;
        TocNode* parent = nullptr;
        XojLinkDest* link = nullptr;
        size_t pdfPage = 0;
        int depth = 0;
        std::string titleMarkup;
        std::string plainTitle;
        std::string foldedTitle;
        std::string pageText;

        bool expanded = false;
        bool hasVisibleMatch = true;
        bool selfMatchedSearch = false;
        bool pressedInContent = false;
        double arrowProgress = 0.0;  // 0.0 = collapsed (>), 1.0 = expanded (v)
        gint64 arrowLastUs = 0;
        guint arrowTickId = 0;

        GtkWidget* wrapper = nullptr;
        GtkWidget* eventBox = nullptr;
        GtkWidget* rowCard = nullptr;
        GtkWidget* expanderBtn = nullptr;
        GtkWidget* expanderArea = nullptr;
        GtkWidget* titleLabel = nullptr;
        GtkWidget* pageBadge = nullptr;
        GtkWidget* childRevealer = nullptr;
        GtkWidget* childBox = nullptr;

        std::vector<std::unique_ptr<TocNode>> children;

        ~TocNode();
    };

    struct RawNode {
        XojLinkDest* link = nullptr;
        size_t pdfPage = 0;
        std::string titleMarkup;
        std::string plainTitle;
        std::string pageText;
        bool expand = false;
        std::vector<std::unique_ptr<RawNode>> children;

        ~RawNode();
    };

    void clearTree();
    void rebuildFromModel();
    void copyModelRecursive(GtkTreeModel* model, GtkTreeIter* parent, std::vector<std::unique_ptr<RawNode>>& out);
    std::unique_ptr<TocNode> buildNodeWidget(RawNode& raw, TocNode* parent, int depth);
    void setActiveNode(TocNode* node, bool ensureVisible);
    void setNodeExpanded(TocNode* node, bool expanded, bool animate);
    void expandAncestors(TocNode* node);
    void applySearchFilter();
    bool filterNodeRecursive(TocNode* node, const std::string& foldedQuery);
    TocNode* findFirstSearchMatch(const std::vector<std::unique_ptr<TocNode>>& nodes) const;
    bool isReduceMotionEnabled() const;
    void refreshPageBadges();
    void updatePageBadgesRecursive(GtkTreeModel* model, GtkTreeIter* parent,
                                   std::vector<std::unique_ptr<TocNode>>& nodes);
    void updateExpandAllState();
    bool anyParentExpanded(const std::vector<std::unique_ptr<TocNode>>& nodes) const;
    void setAllExpandedRecursive(std::vector<std::unique_ptr<TocNode>>& nodes, bool expanded);
    TocNode* findBestNodeForPdfPage(size_t pdfPage) const;
    void findBestNodeRecursive(const std::vector<std::unique_ptr<TocNode>>& nodes, size_t pdfPage,
                               TocNode*& exactMatch, TocNode*& fallbackMatch) const;
    void scrollNodeIntoView(TocNode* node);
    void syncImeState(bool forceSearchFocus);

    static void onSearchChanged(GtkSearchEntry* entry, gpointer userData);
    static void onSearchActivate(GtkEntry* entry, gpointer userData);
    static gboolean onSearchKeyPress(GtkWidget* widget, GdkEventKey* event, gpointer userData);
    static void onExpandToggleClicked(GtkButton* button, gpointer userData);
    static gboolean onRowButtonPress(GtkWidget* widget, GdkEventButton* event, gpointer userData);
    static gboolean onRowButtonRelease(GtkWidget* widget, GdkEventButton* event, gpointer userData);
    static gboolean onRowHoverEnter(GtkWidget* widget, GdkEventCrossing* event, gpointer userData);
    static gboolean onRowHoverLeave(GtkWidget* widget, GdkEventCrossing* event, gpointer userData);
    static gboolean onChildBoxDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onExpanderButtonPress(GtkWidget* widget, GdkEventButton* event, gpointer userData);
    static gboolean onExpanderButtonRelease(GtkWidget* widget, GdkEventButton* event, gpointer userData);
    static gboolean onExpanderArrowDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onExpanderArrowTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData);
    static gboolean onExpandAllIconDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onSearchFocusIn(GtkWidget* widget, GdkEventFocus* event, gpointer userData);
    static gboolean onSearchFocusOut(GtkWidget* widget, GdkEventFocus* event, gpointer userData);

private:
    GtkWidget* rootBox = nullptr;
    GtkWidget* searchEntry = nullptr;
    GtkWidget* btnExpandToggle = nullptr;
    GtkWidget* expandToggleIcon = nullptr;
    GtkWidget* scrollBookmarks = nullptr;
    GtkWidget* treeListBox = nullptr;
    GtkWidget* emptySearchLabel = nullptr;

    std::vector<std::unique_ptr<TocNode>> rootNodes;
    TocNode* activeNode = nullptr;
    size_t pendingPdfPage = static_cast<size_t>(-1);
    bool hasContents = false;
    bool allExpanded = false;
    bool searchActive = false;

    IconNameHelper iconNameHelper;
};
