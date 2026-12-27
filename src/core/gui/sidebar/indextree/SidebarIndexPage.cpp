#include "SidebarIndexPage.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <glib-object.h>
#include <pango/pango.h>

#include "control/Control.h"
#include "control/ScrollHandler.h"
#include "control/settings/Settings.h"
#include "gui/MainWindow.h"
#include "gui/XournalView.h"
#include "gui/sidebar/Sidebar.h"
#include "model/Document.h"
#include "util/Util.h"
#include "util/gtk4_helper.h"
#include "util/i18n.h"

namespace {
constexpr double ARROW_ANIM_STIFFNESS = 24.0;
constexpr int DEPTH_INDENT_PX = 16;
constexpr int ROW_MARGIN_X = 8;
constexpr int ROW_PAD_LEFT = 8;
constexpr int ARROW_BOX_SIZE = 20;
constexpr int EXPANDER_HIT_SIZE = 32;

void applyTabularNums(GtkLabel* label) {
    if (!label) {
        return;
    }
    PangoAttrList* attrs = pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_font_features_new("tnum=1"));
    gtk_label_set_attributes(label, attrs);
    pango_attr_list_unref(attrs);
}

std::string toCasefolded(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    gchar* norm = g_utf8_normalize(utf8.c_str(), -1, G_NORMALIZE_DEFAULT);
    if (!norm) {
        return {};
    }
    gchar* folded = g_utf8_casefold(norm, -1);
    g_free(norm);
    std::string out = folded ? folded : "";
    g_free(folded);
    return out;
}

std::string stripMarkup(const char* markup) {
    if (!markup) {
        return {};
    }
    gchar* plain = nullptr;
    if (pango_parse_markup(markup, -1, 0, nullptr, &plain, nullptr, nullptr) && plain) {
        std::string res(plain);
        g_free(plain);
        return res;
    }
    return std::string(markup);
}

std::string buildHighlightedSearchMarkup(const std::string& plainTitle, const std::string& foldedQuery,
                                         bool isDark) {
    if (plainTitle.empty() || foldedQuery.empty()) {
        gchar* esc = g_markup_escape_text(plainTitle.c_str(), -1);
        std::string out = esc ? esc : "";
        g_free(esc);
        return out;
    }

    // Locate match using UTF-8 safe character-by-character casefold matching
    const char* p = plainTitle.c_str();
    const char* end = p + plainTitle.size();
    std::vector<const char*> charStarts;
    std::string foldedTitle;
    std::vector<size_t> foldedOffsets;
    while (p < end) {
        const char* next = g_utf8_next_char(p);
        charStarts.push_back(p);
        foldedOffsets.push_back(foldedTitle.size());
        gchar* norm = g_utf8_normalize(p, static_cast<gssize>(next - p), G_NORMALIZE_DEFAULT);
        if (norm) {
            gchar* fc = g_utf8_casefold(norm, -1);
            if (fc) {
                foldedTitle += fc;
                g_free(fc);
            }
            g_free(norm);
        }
        p = next;
    }
    charStarts.push_back(end);
    foldedOffsets.push_back(foldedTitle.size());

    const size_t matchFoldedPos = foldedTitle.find(foldedQuery);
    if (matchFoldedPos == std::string::npos) {
        gchar* esc = g_markup_escape_text(plainTitle.c_str(), -1);
        std::string out = esc ? esc : "";
        g_free(esc);
        return out;
    }

    const size_t totalChars = charStarts.size() - 1;
    size_t matchStartChar = 0;
    while (matchStartChar < totalChars && foldedOffsets[matchStartChar + 1] <= matchFoldedPos) {
        matchStartChar++;
    }
    const size_t matchFoldedEnd = matchFoldedPos + foldedQuery.size();
    size_t matchEndChar = matchStartChar;
    while (matchEndChar < totalChars && foldedOffsets[matchEndChar] < matchFoldedEnd) {
        matchEndChar++;
    }

    // When match sits deep in the title, window around it keeping ~6 chars of leading context
    size_t winStartChar = 0;
    std::string prefixEllipsis;
    if (matchStartChar > 14) {
        winStartChar = matchStartChar > 6 ? matchStartChar - 6 : 0;
        prefixEllipsis = "…";
    }

    auto escapeSpan = [](const char* a, const char* b) -> std::string {
        if (b <= a) {
            return {};
        }
        gchar* esc = g_markup_escape_text(a, static_cast<gssize>(b - a));
        std::string res = esc ? esc : "";
        g_free(esc);
        return res;
    };

    std::string before = prefixEllipsis + escapeSpan(charStarts[winStartChar], charStarts[matchStartChar]);
    std::string hit = escapeSpan(charStarts[matchStartChar], charStarts[matchEndChar]);
    std::string after = escapeSpan(charStarts[matchEndChar], end);
    const char* hitColor = isDark ? "#93B8FF" : "#1D4ED8";
    return before + "<b foreground=\"" + hitColor + "\">" + hit + "</b>" + after;
}

bool isPointInsideExpander(GtkWidget* expanderBtn, GtkWidget* refWidget, double x, double y,
                           GdkWindow* eventWindow) {
    if (!expanderBtn || !gtk_widget_get_visible(expanderBtn) || !gtk_widget_get_mapped(expanderBtn)) {
        return false;
    }
    if (eventWindow) {
        GdkWindow* btnWin = gtk_widget_get_window(expanderBtn);
        if (btnWin && eventWindow == btnWin) {
            return true;
        }
    }
    if (!refWidget) {
        return false;
    }
    int bx = 0;
    int by = 0;
    if (!gtk_widget_translate_coordinates(expanderBtn, refWidget, 0, 0, &bx, &by)) {
        return false;
    }
    GtkAllocation alloc{};
    gtk_widget_get_allocation(expanderBtn, &alloc);
    constexpr double HIT_PAD = 3.0;
    return x >= bx - HIT_PAD && x <= bx + alloc.width + HIT_PAD && y >= by - HIT_PAD &&
           y <= by + alloc.height + HIT_PAD;
}
}  // namespace

SidebarIndexPage::TocNode::~TocNode() {
    if (this->arrowTickId != 0 && this->expanderArea && GTK_IS_WIDGET(this->expanderArea) &&
        !gtk_widget_in_destruction(this->expanderArea)) {
        gtk_widget_remove_tick_callback(this->expanderArea, this->arrowTickId);
    }
    this->arrowTickId = 0;
    if (this->expanderArea && G_IS_OBJECT(this->expanderArea)) {
        g_signal_handlers_disconnect_by_data(this->expanderArea, this);
    }
    this->expanderArea = nullptr;
    if (this->link) {
        g_object_unref(this->link);
        this->link = nullptr;
    }
}

SidebarIndexPage::RawNode::~RawNode() {
    if (this->link) {
        g_object_unref(this->link);
        this->link = nullptr;
    }
}

SidebarIndexPage::SidebarIndexPage(Control* control):
        AbstractSidebarPage(control), iconNameHelper(control->getSettings()) {
    this->rootBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g_object_ref_sink(this->rootBox);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->rootBox), "modern-toc-root");

    // Top search & expand/collapse toolbar
    GtkWidget* tocToolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(tocToolbar), "modern-toc-toolbar");

    this->searchEntry = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->searchEntry), "搜索目录…");
    gtk_widget_set_hexpand(this->searchEntry, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->searchEntry), "modern-toc-search");
    g_signal_connect(this->searchEntry, "search-changed", G_CALLBACK(onSearchChanged), this);
    g_signal_connect(this->searchEntry, "activate", G_CALLBACK(onSearchActivate), this);
    g_signal_connect(this->searchEntry, "key-press-event", G_CALLBACK(onSearchKeyPress), this);
    g_signal_connect(this->searchEntry, "focus-in-event", G_CALLBACK(onSearchFocusIn), this);
    g_signal_connect(this->searchEntry, "focus-out-event", G_CALLBACK(onSearchFocusOut), this);

    this->btnExpandToggle = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->btnExpandToggle), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnExpandToggle, FALSE);
    gtk_widget_set_tooltip_text(this->btnExpandToggle, "全部展开 / 全部收起");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnExpandToggle), "modern-toc-action-btn");

    this->expandToggleIcon = gtk_drawing_area_new();
    gtk_widget_set_size_request(this->expandToggleIcon, 26, 26);
    g_signal_connect(this->expandToggleIcon, "draw", G_CALLBACK(onExpandAllIconDraw), this);
    gtk_container_add(GTK_CONTAINER(this->btnExpandToggle), this->expandToggleIcon);
    g_signal_connect(this->btnExpandToggle, "clicked", G_CALLBACK(onExpandToggleClicked), this);

    gtk_box_pack_start(GTK_BOX(tocToolbar), this->searchEntry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(tocToolbar), this->btnExpandToggle, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->rootBox), tocToolbar, FALSE, FALSE, 0);

    // Scrollable outline body
    this->scrollBookmarks = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->scrollBookmarks), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(this->scrollBookmarks, TRUE);
    gtk_widget_set_hexpand(this->scrollBookmarks, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->scrollBookmarks), "modern-toc-scroll");

    GtkWidget* scrollInner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(scrollInner), "modern-toc-list");

    this->treeListBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g_signal_connect(this->treeListBox, "destroy",
                     G_CALLBACK(+[](GtkWidget*, gpointer sp) {
                         static_cast<SidebarIndexPage*>(sp)->treeListBox = nullptr;
                     }),
                     this);
    g_signal_connect(this->rootBox, "destroy",
                     G_CALLBACK(+[](GtkWidget*, gpointer sp) {
                         auto* self = static_cast<SidebarIndexPage*>(sp);
                         self->treeListBox = nullptr;
                         self->searchEntry = nullptr;
                         self->btnExpandToggle = nullptr;
                         self->expandToggleIcon = nullptr;
                         self->scrollBookmarks = nullptr;
                         self->emptySearchLabel = nullptr;
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(scrollInner), this->treeListBox, FALSE, FALSE, 0);

    this->emptySearchLabel = gtk_label_new("未找到匹配的章节");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->emptySearchLabel), "modern-toc-empty");
    gtk_widget_set_no_show_all(this->emptySearchLabel, TRUE);
    gtk_widget_hide(this->emptySearchLabel);
    gtk_box_pack_start(GTK_BOX(scrollInner), this->emptySearchLabel, FALSE, FALSE, 24);

    gtk_container_add(GTK_CONTAINER(this->scrollBookmarks), scrollInner);
    gtk_box_pack_start(GTK_BOX(this->rootBox), this->scrollBookmarks, TRUE, TRUE, 0);

    gtk_widget_show_all(this->rootBox);
    registerListener(control);
}

SidebarIndexPage::~SidebarIndexPage() {
    clearTree();
    if (this->rootBox) {
        g_object_unref(this->rootBox);
        this->rootBox = nullptr;
    }
}

void SidebarIndexPage::enableSidebar() {
    if (this->activeNode) {
        scrollNodeIntoView(this->activeNode);
    }
}

void SidebarIndexPage::disableSidebar() {}

void SidebarIndexPage::layout() {}

auto SidebarIndexPage::getName() -> std::string { return _("Contents"); }

auto SidebarIndexPage::getIconName() -> std::string { return this->iconNameHelper.iconName("sidebar-index"); }

auto SidebarIndexPage::hasData() -> bool { return this->hasContents; }

auto SidebarIndexPage::getWidget() -> GtkWidget* { return this->rootBox; }

void SidebarIndexPage::clearTree() {
    this->activeNode = nullptr;
    this->rootNodes.clear();
    if (this->treeListBox && GTK_IS_CONTAINER(this->treeListBox) && !gtk_widget_in_destruction(this->treeListBox)) {
        GList* children = gtk_container_get_children(GTK_CONTAINER(this->treeListBox));
        for (GList* it = children; it != nullptr; it = it->next) {
            gtk_widget_destroy(GTK_WIDGET(it->data));
        }
        g_list_free(children);
    }
    this->hasContents = false;
    this->allExpanded = false;
}

void SidebarIndexPage::copyModelRecursive(GtkTreeModel* model, GtkTreeIter* parent,
                                          std::vector<std::unique_ptr<RawNode>>& out) {
    if (!model) {
        return;
    }
    GtkTreeIter iter{};
    if (!gtk_tree_model_iter_children(model, &iter, parent)) {
        return;
    }
    do {
        XojLinkDest* link = nullptr;
        gchar* markup = nullptr;
        gchar* pageStr = nullptr;
        gtk_tree_model_get(model, &iter, DOCUMENT_LINKS_COLUMN_NAME, &markup, DOCUMENT_LINKS_COLUMN_LINK, &link,
                           DOCUMENT_LINKS_COLUMN_PAGE_NUMBER, &pageStr, -1);

        auto raw = std::make_unique<RawNode>();
        raw->link = link;  // takes ownership of ref from gtk_tree_model_get
        raw->pdfPage = (link && link->dest) ? link->dest->getPdfPage() : npos;
        raw->expand = (link && link->dest) ? link->dest->getExpand() : false;
        raw->titleMarkup = markup ? markup : "";
        raw->plainTitle = stripMarkup(markup);
        raw->pageText = pageStr ? pageStr : "";

        g_free(markup);
        g_free(pageStr);

        copyModelRecursive(model, &iter, raw->children);
        out.push_back(std::move(raw));
    } while (gtk_tree_model_iter_next(model, &iter));
}

std::unique_ptr<SidebarIndexPage::TocNode> SidebarIndexPage::buildNodeWidget(RawNode& raw, TocNode* parent, int depth) {
    auto node = std::make_unique<TocNode>();
    node->owner = this;
    node->parent = parent;
    node->link = raw.link;
    if (node->link) {
        g_object_ref(node->link);
    }
    node->pdfPage = raw.pdfPage;
    node->depth = depth;
    node->titleMarkup = raw.titleMarkup;
    node->plainTitle = raw.plainTitle;
    node->foldedTitle = toCasefolded(raw.plainTitle);
    node->pageText = raw.pageText;

    const bool hasChildren = !raw.children.empty();
    node->expanded = hasChildren && raw.expand;
    node->arrowProgress = node->expanded ? 1.0 : 0.0;

    node->wrapper = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    // EventBox wraps rowCard so we receive hover & click cleanly alongside nested expanderBtn
    node->eventBox = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(node->eventBox), FALSE);
    gtk_widget_add_events(node->eventBox,
                          GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
    if (!node->plainTitle.empty()) {
        gtk_widget_set_tooltip_text(node->eventBox, node->plainTitle.c_str());
    }

    node->rowCard = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(node->rowCard), "modern-toc-row");
    if (depth == 0) {
        gtk_style_context_add_class(gtk_widget_get_style_context(node->rowCard), "toc-row-root");
    }
    const int indent = std::min(depth, 5) * DEPTH_INDENT_PX;
    gtk_widget_set_margin_start(node->rowCard, ROW_MARGIN_X);
    gtk_widget_set_margin_end(node->rowCard, ROW_MARGIN_X);
    gtk_widget_set_margin_top(node->rowCard, depth == 0 ? 4 : 1);
    gtk_widget_set_margin_bottom(node->rowCard, 1);

    // Spacer for depth indentation (keeps rounded row aligned while indenting text & guide line)
    if (indent > 0) {
        GtkWidget* indentSpacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_size_request(indentSpacer, indent, -1);
        gtk_box_pack_start(GTK_BOX(node->rowCard), indentSpacer, FALSE, FALSE, 0);
    }

    if (hasChildren) {
        node->expanderBtn = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(node->expanderBtn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(node->expanderBtn, FALSE);
        gtk_widget_set_size_request(node->expanderBtn, EXPANDER_HIT_SIZE, EXPANDER_HIT_SIZE);
        gtk_widget_set_valign(node->expanderBtn, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(node->expanderBtn, "展开 / 收起章节");
        gtk_widget_add_events(node->expanderBtn, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK);
        gtk_style_context_add_class(gtk_widget_get_style_context(node->expanderBtn), "modern-toc-expander");
        node->expanderArea = gtk_drawing_area_new();
        gtk_widget_set_size_request(node->expanderArea, ARROW_BOX_SIZE, ARROW_BOX_SIZE);
        gtk_widget_set_halign(node->expanderArea, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(node->expanderArea, GTK_ALIGN_CENTER);
        g_signal_connect(node->expanderArea, "draw", G_CALLBACK(onExpanderArrowDraw), node.get());
        g_signal_connect(node->expanderArea, "destroy",
                         G_CALLBACK(+[](GtkWidget*, gpointer np) {
                             auto* n = static_cast<TocNode*>(np);
                             n->expanderArea = nullptr;
                             n->arrowTickId = 0;
                         }),
                         node.get());
        gtk_container_add(GTK_CONTAINER(node->expanderBtn), node->expanderArea);
        g_signal_connect(node->expanderBtn, "button-press-event", G_CALLBACK(onExpanderButtonPress), node.get());
        g_signal_connect(node->expanderBtn, "button-release-event", G_CALLBACK(onExpanderButtonRelease), node.get());
        gtk_box_pack_start(GTK_BOX(node->rowCard), node->expanderBtn, FALSE, FALSE, 0);
    } else {
        GtkWidget* leafSpacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_size_request(leafSpacer, EXPANDER_HIT_SIZE, -1);
        gtk_box_pack_start(GTK_BOX(node->rowCard), leafSpacer, FALSE, FALSE, 0);
    }

    node->titleLabel = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(node->titleLabel), node->titleMarkup.c_str());
    gtk_label_set_xalign(GTK_LABEL(node->titleLabel), 0.0f);
    gtk_label_set_lines(GTK_LABEL(node->titleLabel), 1);
    gtk_label_set_line_wrap(GTK_LABEL(node->titleLabel), FALSE);
    gtk_label_set_ellipsize(GTK_LABEL(node->titleLabel), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(node->titleLabel, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(node->titleLabel),
                                depth == 0 ? "toc-title-root" : "toc-title-child");
    gtk_box_pack_start(GTK_BOX(node->rowCard), node->titleLabel, TRUE, TRUE, 0);

    node->pageBadge = gtk_label_new(node->pageText.c_str());
    applyTabularNums(GTK_LABEL(node->pageBadge));
    gtk_label_set_xalign(GTK_LABEL(node->pageBadge), 1.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(node->pageBadge), "modern-toc-badge");
    gtk_widget_set_valign(node->pageBadge, GTK_ALIGN_CENTER);
    gtk_widget_set_no_show_all(node->pageBadge, TRUE);
    gtk_widget_set_visible(node->pageBadge, !node->pageText.empty());
    gtk_box_pack_end(GTK_BOX(node->rowCard), node->pageBadge, FALSE, FALSE, 0);

    gtk_container_add(GTK_CONTAINER(node->eventBox), node->rowCard);
    g_signal_connect(node->eventBox, "button-press-event", G_CALLBACK(onRowButtonPress), node.get());
    g_signal_connect(node->eventBox, "button-release-event", G_CALLBACK(onRowButtonRelease), node.get());
    g_signal_connect(node->eventBox, "enter-notify-event", G_CALLBACK(onRowHoverEnter), node.get());
    g_signal_connect(node->eventBox, "leave-notify-event", G_CALLBACK(onRowHoverLeave), node.get());

    gtk_box_pack_start(GTK_BOX(node->wrapper), node->eventBox, FALSE, FALSE, 0);

    if (hasChildren) {
        node->childRevealer = gtk_revealer_new();
        gtk_revealer_set_transition_type(GTK_REVEALER(node->childRevealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
        gtk_revealer_set_transition_duration(GTK_REVEALER(node->childRevealer), 160);
        gtk_revealer_set_reveal_child(GTK_REVEALER(node->childRevealer), node->expanded);

        node->childBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        g_signal_connect(node->childBox, "draw", G_CALLBACK(onChildBoxDraw), node.get());
        for (auto& childRaw: raw.children) {
            auto childNode = buildNodeWidget(*childRaw, node.get(), depth + 1);
            gtk_box_pack_start(GTK_BOX(node->childBox), childNode->wrapper, FALSE, FALSE, 0);
            node->children.push_back(std::move(childNode));
        }
        gtk_container_add(GTK_CONTAINER(node->childRevealer), node->childBox);
        gtk_box_pack_start(GTK_BOX(node->wrapper), node->childRevealer, FALSE, FALSE, 0);
    }

    gtk_widget_show_all(node->wrapper);
    return node;
}

void SidebarIndexPage::rebuildFromModel() {
    clearTree();

    std::vector<std::unique_ptr<RawNode>> rawRoots;
    Document* doc = this->control->getDocument();
    doc->lock_shared();
    GtkTreeModel* model = doc->getContentsModel();
    if (model) {
        copyModelRecursive(model, nullptr, rawRoots);
    }
    doc->unlock_shared();

    if (rawRoots.empty()) {
        this->hasContents = false;
        if (this->btnExpandToggle) {
            gtk_widget_set_sensitive(this->btnExpandToggle, FALSE);
        }
        return;
    }

    for (auto& raw: rawRoots) {
        auto node = buildNodeWidget(*raw, nullptr, 0);
        gtk_box_pack_start(GTK_BOX(this->treeListBox), node->wrapper, FALSE, FALSE, 0);
        this->rootNodes.push_back(std::move(node));
    }

    this->hasContents = !this->rootNodes.empty();
    if (this->btnExpandToggle) {
        gtk_widget_set_sensitive(this->btnExpandToggle, TRUE);
    }
    updateExpandAllState();

    // Clear stale search filter when switching documents
    if (this->searchEntry && std::strlen(gtk_entry_get_text(GTK_ENTRY(this->searchEntry))) > 0) {
        gtk_entry_set_text(GTK_ENTRY(this->searchEntry), "");
    }

    if (this->pendingPdfPage != npos) {
        if (TocNode* match = findBestNodeForPdfPage(this->pendingPdfPage)) {
            setActiveNode(match, false);
        }
    } else if (!this->rootNodes.empty()) {
        setActiveNode(this->rootNodes.front().get(), false);
    }
}

void SidebarIndexPage::documentChanged(DocumentChangeType type) {
    if (type == DOCUMENT_CHANGE_CLEARED) {
        clearTree();
    } else if (type == DOCUMENT_CHANGE_PDF_BOOKMARKS || type == DOCUMENT_CHANGE_COMPLETE) {
        rebuildFromModel();
    }
}

void SidebarIndexPage::pageInserted(size_t) { refreshPageBadges(); }

void SidebarIndexPage::pageDeleted(size_t) { refreshPageBadges(); }

void SidebarIndexPage::refreshPageBadges() {
    if (this->rootNodes.empty()) {
        return;
    }
    Document* doc = this->control->getDocument();
    doc->lock_shared();
    GtkTreeModel* model = doc->getContentsModel();
    if (model) {
        updatePageBadgesRecursive(model, nullptr, this->rootNodes);
    }
    doc->unlock_shared();
}

void SidebarIndexPage::updatePageBadgesRecursive(GtkTreeModel* model, GtkTreeIter* parent,
                                                 std::vector<std::unique_ptr<TocNode>>& nodes) {
    GtkTreeIter iter{};
    if (!gtk_tree_model_iter_children(model, &iter, parent)) {
        return;
    }
    size_t idx = 0;
    do {
        if (idx >= nodes.size()) {
            break;
        }
        gchar* pageStr = nullptr;
        gtk_tree_model_get(model, &iter, DOCUMENT_LINKS_COLUMN_PAGE_NUMBER, &pageStr, -1);
        std::string txt = pageStr ? pageStr : "";
        g_free(pageStr);

        TocNode* node = nodes[idx].get();
        if (node->pageText != txt) {
            node->pageText = txt;
            if (node->pageBadge) {
                gtk_label_set_text(GTK_LABEL(node->pageBadge), txt.c_str());
                gtk_widget_set_visible(node->pageBadge, !txt.empty());
            }
        }
        updatePageBadgesRecursive(model, &iter, node->children);
        idx++;
    } while (gtk_tree_model_iter_next(model, &iter));
}

void SidebarIndexPage::setActiveNode(TocNode* node, bool ensureVisible) {
    if (this->activeNode == node) {
        if (ensureVisible && node) {
            scrollNodeIntoView(node);
        }
        return;
    }
    if (this->activeNode && this->activeNode->rowCard) {
        gtk_style_context_remove_class(gtk_widget_get_style_context(this->activeNode->rowCard), "active");
        gtk_widget_queue_draw(this->activeNode->rowCard);
    }
    this->activeNode = node;
    if (this->activeNode && this->activeNode->rowCard) {
        gtk_style_context_add_class(gtk_widget_get_style_context(this->activeNode->rowCard), "active");
        gtk_widget_queue_draw(this->activeNode->rowCard);
        if (ensureVisible) {
            scrollNodeIntoView(this->activeNode);
        }
    }
}

bool SidebarIndexPage::isReduceMotionEnabled() const {
    return this->control && this->control->getSettings() && this->control->getSettings()->isReduceMotionEnabled();
}

void SidebarIndexPage::setNodeExpanded(TocNode* node, bool expanded, bool animate) {
    if (!node || !node->childRevealer) {
        return;
    }
    if (isReduceMotionEnabled()) {
        animate = false;
    }
    if (node->expanded == expanded && animate) {
        return;
    }
    node->expanded = expanded;
    gtk_revealer_set_transition_duration(GTK_REVEALER(node->childRevealer), animate ? 150 : 0);
    gtk_revealer_set_reveal_child(GTK_REVEALER(node->childRevealer), expanded);

    if (node->expanderArea) {
        if (animate) {
            if (node->arrowTickId == 0) {
                node->arrowLastUs = g_get_monotonic_time();
                node->arrowTickId =
                        gtk_widget_add_tick_callback(node->expanderArea, onExpanderArrowTick, node, nullptr);
            }
        } else {
            if (node->arrowTickId != 0) {
                gtk_widget_remove_tick_callback(node->expanderArea, node->arrowTickId);
                node->arrowTickId = 0;
            }
            node->arrowProgress = expanded ? 1.0 : 0.0;
            gtk_widget_queue_draw(node->expanderArea);
        }
    }
}

void SidebarIndexPage::expandAncestors(TocNode* node) {
    if (!node || this->searchActive) {
        return;
    }
    for (TocNode* p = node->parent; p != nullptr; p = p->parent) {
        if (!p->expanded) {
            setNodeExpanded(p, true, true);
        }
    }
}

void SidebarIndexPage::selectPageNr(size_t, size_t pdfPage) {
    this->pendingPdfPage = pdfPage;
    if (this->rootNodes.empty()) {
        return;
    }
    // Keep user's explicit selection when multiple outline entries share the same page
    if (this->activeNode && this->activeNode->pdfPage == pdfPage) {
        return;
    }
    if (TocNode* target = findBestNodeForPdfPage(pdfPage)) {
        expandAncestors(target);
        setActiveNode(target, true);
    }
}

SidebarIndexPage::TocNode* SidebarIndexPage::findBestNodeForPdfPage(size_t pdfPage) const {
    TocNode* exactMatch = nullptr;
    TocNode* fallbackMatch = nullptr;
    findBestNodeRecursive(this->rootNodes, pdfPage, exactMatch, fallbackMatch);
    return exactMatch ? exactMatch : fallbackMatch;
}

void SidebarIndexPage::findBestNodeRecursive(const std::vector<std::unique_ptr<TocNode>>& nodes, size_t pdfPage,
                                             TocNode*& exactMatch, TocNode*& fallbackMatch) const {
    for (const auto& u: nodes) {
        TocNode* node = u.get();
        if (node->pdfPage == pdfPage && !exactMatch) {
            exactMatch = node;
            return;
        }
        if (node->pdfPage != npos && node->pdfPage <= pdfPage) {
            if (!fallbackMatch || node->pdfPage >= fallbackMatch->pdfPage) {
                fallbackMatch = node;
            }
        }
        findBestNodeRecursive(node->children, pdfPage, exactMatch, fallbackMatch);
        if (exactMatch) {
            return;
        }
    }
}

void SidebarIndexPage::scrollNodeIntoView(TocNode* node) {
    if (!node || !node->rowCard || !this->scrollBookmarks || !gtk_widget_get_mapped(node->rowCard)) {
        return;
    }
    GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(this->scrollBookmarks));
    if (!vadj) {
        return;
    }
    int tx = 0;
    int ty = 0;
    if (!gtk_widget_translate_coordinates(node->rowCard, this->treeListBox, 0, 0, &tx, &ty)) {
        return;
    }
    GtkAllocation rowAlloc{};
    gtk_widget_get_allocation(node->rowCard, &rowAlloc);
    const double viewTop = gtk_adjustment_get_value(vadj);
    const double viewH = gtk_adjustment_get_page_size(vadj);
    const double pad = 16.0;
    if (ty - pad < viewTop) {
        gtk_adjustment_set_value(vadj, std::max(0.0, ty - pad));
    } else if (ty + rowAlloc.height + pad > viewTop + viewH) {
        const double maxVal = std::max(0.0, gtk_adjustment_get_upper(vadj) - viewH);
        gtk_adjustment_set_value(vadj, std::min(maxVal, ty + rowAlloc.height + pad - viewH));
    }
}

bool SidebarIndexPage::filterNodeRecursive(TocNode* node, const std::string& foldedQuery) {
    const bool selfMatch = foldedQuery.empty() || node->foldedTitle.find(foldedQuery) != std::string::npos ||
                           node->pageText == foldedQuery;
    node->selfMatchedSearch = !foldedQuery.empty() && selfMatch;

    bool childMatch = false;
    for (auto& child: node->children) {
        if (filterNodeRecursive(child.get(), foldedQuery)) {
            childMatch = true;
        }
    }
    const bool visible = selfMatch || childMatch;
    node->hasVisibleMatch = visible;
    gtk_widget_set_visible(node->wrapper, visible);

    if (node->titleLabel) {
        if (!foldedQuery.empty() && selfMatch) {
            GtkWidget* toplevel = gtk_widget_get_toplevel(node->titleLabel);
            const bool dark =
                    toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");
            gtk_label_set_line_wrap(GTK_LABEL(node->titleLabel), TRUE);
            gtk_label_set_line_wrap_mode(GTK_LABEL(node->titleLabel), PANGO_WRAP_WORD_CHAR);
            gtk_label_set_lines(GTK_LABEL(node->titleLabel), 2);
            gtk_label_set_ellipsize(GTK_LABEL(node->titleLabel), PANGO_ELLIPSIZE_END);
            std::string hl = buildHighlightedSearchMarkup(node->plainTitle, foldedQuery, dark);
            gtk_label_set_markup(GTK_LABEL(node->titleLabel), hl.c_str());
        } else {
            gtk_label_set_line_wrap(GTK_LABEL(node->titleLabel), FALSE);
            gtk_label_set_lines(GTK_LABEL(node->titleLabel), 1);
            gtk_label_set_ellipsize(GTK_LABEL(node->titleLabel), PANGO_ELLIPSIZE_END);
            gtk_label_set_markup(GTK_LABEL(node->titleLabel), node->titleMarkup.c_str());
        }
    }

    if (node->childRevealer) {
        if (!foldedQuery.empty() && childMatch) {
            gtk_revealer_set_transition_duration(GTK_REVEALER(node->childRevealer), 0);
            gtk_revealer_set_reveal_child(GTK_REVEALER(node->childRevealer), TRUE);
        } else if (foldedQuery.empty()) {
            gtk_revealer_set_transition_duration(GTK_REVEALER(node->childRevealer), 0);
            gtk_revealer_set_reveal_child(GTK_REVEALER(node->childRevealer), node->expanded);
        }
    }
    return visible;
}

SidebarIndexPage::TocNode* SidebarIndexPage::findFirstSearchMatch(
        const std::vector<std::unique_ptr<TocNode>>& nodes) const {
    for (const auto& u: nodes) {
        if (u->selfMatchedSearch) {
            return u.get();
        }
        if (TocNode* hit = findFirstSearchMatch(u->children)) {
            return hit;
        }
    }
    return nullptr;
}

void SidebarIndexPage::applySearchFilter() {
    const char* text = this->searchEntry ? gtk_entry_get_text(GTK_ENTRY(this->searchEntry)) : "";
    const std::string folded = toCasefolded(text ? text : "");
    this->searchActive = !folded.empty();

    bool anyVisible = false;
    for (auto& root: this->rootNodes) {
        if (filterNodeRecursive(root.get(), folded)) {
            anyVisible = true;
        }
    }
    if (this->emptySearchLabel) {
        gtk_widget_set_visible(this->emptySearchLabel, this->searchActive && !anyVisible);
    }
}

bool SidebarIndexPage::anyParentExpanded(const std::vector<std::unique_ptr<TocNode>>& nodes) const {
    for (const auto& u: nodes) {
        if (!u->children.empty() && u->expanded) {
            return true;
        }
        if (anyParentExpanded(u->children)) {
            return true;
        }
    }
    return false;
}

void SidebarIndexPage::setAllExpandedRecursive(std::vector<std::unique_ptr<TocNode>>& nodes, bool expanded) {
    for (auto& u: nodes) {
        if (!u->children.empty()) {
            setNodeExpanded(u.get(), expanded, true);
            setAllExpandedRecursive(u->children, expanded);
        }
    }
}

void SidebarIndexPage::updateExpandAllState() {
    this->allExpanded = anyParentExpanded(this->rootNodes);
    if (this->expandToggleIcon) {
        gtk_widget_queue_draw(this->expandToggleIcon);
    }
}

void SidebarIndexPage::syncImeState(bool forceSearchFocus) {
    if (MainWindow* win = this->control->getWindow()) {
        if (forceSearchFocus) {
            win->syncImeForFocus(true);
        } else {
            win->syncImeForFocus();
        }
    }
}

void SidebarIndexPage::onSearchChanged(GtkSearchEntry*, gpointer userData) {
    static_cast<SidebarIndexPage*>(userData)->applySearchFilter();
}

void SidebarIndexPage::onSearchActivate(GtkEntry*, gpointer userData) {
    auto* self = static_cast<SidebarIndexPage*>(userData);
    if (!self->searchActive) {
        return;
    }
    if (TocNode* hit = self->findFirstSearchMatch(self->rootNodes)) {
        self->setActiveNode(hit, true);
        if (hit->link && hit->link->dest) {
            self->control->getScrollHandler()->scrollToLinkDest(*hit->link->dest);
        }
    }
}

gboolean SidebarIndexPage::onSearchKeyPress(GtkWidget* widget, GdkEventKey* event, gpointer userData) {
    auto* self = static_cast<SidebarIndexPage*>(userData);
    if (!event) {
        return FALSE;
    }
    if (event->keyval == GDK_KEY_Escape) {
        const char* txt = gtk_entry_get_text(GTK_ENTRY(widget));
        if (txt && txt[0] != '\0') {
            gtk_entry_set_text(GTK_ENTRY(widget), "");
            return TRUE;
        }
        if (MainWindow* win = self->control->getWindow(); win && win->getXournal()) {
            win->getXournal()->requestFocus();
            return TRUE;
        }
    } else if (event->keyval == GDK_KEY_Return || event->keyval == GDK_KEY_KP_Enter) {
        onSearchActivate(GTK_ENTRY(widget), userData);
        return TRUE;
    }
    return FALSE;
}

void SidebarIndexPage::onExpandToggleClicked(GtkButton*, gpointer userData) {
    auto* self = static_cast<SidebarIndexPage*>(userData);
    const bool nextExpand = !self->allExpanded;
    self->setAllExpandedRecursive(self->rootNodes, nextExpand);
    self->updateExpandAllState();
}

gboolean SidebarIndexPage::onRowButtonPress(GtkWidget* widget, GdkEventButton* event, gpointer userData) {
    auto* node = static_cast<TocNode*>(userData);
    if (!event || event->button != 1 || !node) {
        return FALSE;
    }
    if (isPointInsideExpander(node->expanderBtn, widget, event->x, event->y, event->window)) {
        node->pressedInContent = false;
        return TRUE;
    }
    node->pressedInContent = true;
    return TRUE;
}

gboolean SidebarIndexPage::onRowButtonRelease(GtkWidget* widget, GdkEventButton* event, gpointer userData) {
    auto* node = static_cast<TocNode*>(userData);
    if (!event || event->button != 1 || !node || !node->owner) {
        return FALSE;
    }
    const bool startedInContent = node->pressedInContent;
    node->pressedInContent = false;
    if (!startedInContent || isPointInsideExpander(node->expanderBtn, widget, event->x, event->y, event->window)) {
        return TRUE;
    }
    node->owner->setActiveNode(node, false);
    if (node->link && node->link->dest) {
        node->owner->control->getScrollHandler()->scrollToLinkDest(*node->link->dest);
    }
    if (MainWindow* win = node->owner->control->getWindow()) {
        if (win->getWindow() && node->owner->control->getSidebar() &&
            !node->owner->control->getSidebar()->isDockedTranslationActive()) {
            const int winW = gtk_widget_get_allocated_width(win->getWindow());
            const int sbW = node->owner->control->getSettings()
                                    ? node->owner->control->getSettings()->getSidebarWidth()
                                    : 266;
            if (winW > 100 && (winW - sbW) < 600) {
                win->setSidebarVisible(false);
            }
        }
    }
    return TRUE;
}

gboolean SidebarIndexPage::onRowHoverEnter(GtkWidget*, GdkEventCrossing*, gpointer userData) {
    auto* node = static_cast<TocNode*>(userData);
    if (node && node->rowCard) {
        gtk_style_context_add_class(gtk_widget_get_style_context(node->rowCard), "hovered");
    }
    return FALSE;
}

gboolean SidebarIndexPage::onRowHoverLeave(GtkWidget*, GdkEventCrossing*, gpointer userData) {
    auto* node = static_cast<TocNode*>(userData);
    if (node && node->rowCard) {
        gtk_style_context_remove_class(gtk_widget_get_style_context(node->rowCard), "hovered");
    }
    return FALSE;
}

gboolean SidebarIndexPage::onChildBoxDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* node = static_cast<TocNode*>(userData);
    if (!node) {
        return FALSE;
    }
    const int h = gtk_widget_get_allocated_height(widget);
    if (h < 10) {
        return FALSE;
    }
    GtkWidget* toplevel = gtk_widget_get_toplevel(widget);
    const bool dark = toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");

    // Draw a subtle 1px vertical hierarchy guide line aligned under the parent chevron center
    const int effDepth = std::min(node->depth, 5);
    const double spacerOffset = effDepth > 0 ? (effDepth * DEPTH_INDENT_PX + 6.0) : 0.0;
    const double lineX = std::floor(ROW_MARGIN_X + ROW_PAD_LEFT + spacerOffset + EXPANDER_HIT_SIZE * 0.5) + 0.5;

    cairo_save(cr);
    if (dark) {
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.08);
    } else {
        cairo_set_source_rgba(cr, 0.141, 0.204, 0.290, 0.11);
    }
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, lineX, 3.0);
    cairo_line_to(cr, lineX, h - 5.0);
    cairo_stroke(cr);
    cairo_restore(cr);
    return FALSE;
}

gboolean SidebarIndexPage::onExpanderButtonPress(GtkWidget*, GdkEventButton* event, gpointer userData) {
    if (!event || event->button != 1) {
        return FALSE;
    }
    auto* node = static_cast<TocNode*>(userData);
    if (node) {
        node->pressedInContent = false;
    }
    // Consume full press event so row EventBox never treats it as a page jump
    return TRUE;
}

gboolean SidebarIndexPage::onExpanderButtonRelease(GtkWidget* widget, GdkEventButton* event, gpointer userData) {
    if (!event || event->button != 1) {
        return FALSE;
    }
    auto* node = static_cast<TocNode*>(userData);
    if (!node || !node->owner) {
        return TRUE;
    }
    GtkAllocation alloc{};
    gtk_widget_get_allocation(widget, &alloc);
    if (event->x >= -4.0 && event->x <= alloc.width + 4.0 && event->y >= -4.0 && event->y <= alloc.height + 4.0) {
        node->owner->setNodeExpanded(node, !node->expanded, true);
        node->owner->updateExpandAllState();
    }
    return TRUE;
}

gboolean SidebarIndexPage::onExpanderArrowDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* node = static_cast<TocNode*>(userData);
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);
    const double cx = w * 0.5;
    const double cy = h * 0.5;

    GtkWidget* toplevel = gtk_widget_get_toplevel(widget);
    const bool dark = toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");
    const bool isActive = node && node->owner && node->owner->activeNode == node;

    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, (node ? node->arrowProgress : 0.0) * (M_PI * 0.5));

    if (isActive) {
        if (dark) {
            cairo_set_source_rgba(cr, 0.945, 0.961, 0.976, 0.92);
        } else {
            cairo_set_source_rgba(cr, 0.137, 0.314, 0.698, 0.92);  // #2350B2
        }
    } else if (dark) {
        cairo_set_source_rgba(cr, 0.557, 0.608, 0.682, 0.82);
    } else {
        cairo_set_source_rgba(cr, 0.45, 0.51, 0.59, 0.82);
    }

    cairo_set_line_width(cr, 1.95);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, -2.6, -4.6);
    cairo_line_to(cr, 2.6, 0.0);
    cairo_line_to(cr, -2.6, 4.6);
    cairo_stroke(cr);
    cairo_restore(cr);
    return FALSE;
}

gboolean SidebarIndexPage::onExpanderArrowTick(GtkWidget* widget, GdkFrameClock*, gpointer userData) {
    auto* node = static_cast<TocNode*>(userData);
    const gint64 now = g_get_monotonic_time();
    double dt = static_cast<double>(now - node->arrowLastUs) / 1000000.0;
    node->arrowLastUs = now;
    dt = std::clamp(dt, 0.001, 0.05);

    const double target = node->expanded ? 1.0 : 0.0;
    const double factor = 1.0 - std::exp(-dt * ARROW_ANIM_STIFFNESS);
    node->arrowProgress += (target - node->arrowProgress) * factor;
    gtk_widget_queue_draw(widget);

    if (std::abs(target - node->arrowProgress) < 0.015) {
        node->arrowProgress = target;
        node->arrowTickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean SidebarIndexPage::onExpandAllIconDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<SidebarIndexPage*>(userData);
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);
    const double cx = w * 0.5;
    const double cy = h * 0.5;

    GtkWidget* toplevel = gtk_widget_get_toplevel(widget);
    const bool dark = toplevel && gtk_style_context_has_class(gtk_widget_get_style_context(toplevel), "darkMode");
    if (dark) {
        cairo_set_source_rgba(cr, 0.62, 0.68, 0.76, 0.88);
    } else {
        cairo_set_source_rgba(cr, 0.38, 0.45, 0.54, 0.88);
    }
    cairo_set_line_width(cr, 1.95);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    if (self && self->allExpanded) {
        // Collapse-all: horizontal divider rule with clearly separated inward arrows (144 DPI scaled)
        cairo_move_to(cr, cx - 7.8, cy);
        cairo_line_to(cr, cx + 7.8, cy);
        cairo_move_to(cr, cx - 4.6, cy - 8.4);
        cairo_line_to(cr, cx, cy - 4.0);
        cairo_line_to(cr, cx + 4.6, cy - 8.4);
        cairo_move_to(cr, cx - 4.6, cy + 8.4);
        cairo_line_to(cr, cx, cy + 4.0);
        cairo_line_to(cr, cx + 4.6, cy + 8.4);
    } else {
        // Expand-all: horizontal divider rule with clearly separated outward arrows (144 DPI scaled)
        cairo_move_to(cr, cx - 7.8, cy);
        cairo_line_to(cr, cx + 7.8, cy);
        cairo_move_to(cr, cx - 4.6, cy - 4.0);
        cairo_line_to(cr, cx, cy - 8.4);
        cairo_line_to(cr, cx + 4.6, cy - 4.0);
        cairo_move_to(cr, cx - 4.6, cy + 4.0);
        cairo_line_to(cr, cx, cy + 8.4);
        cairo_line_to(cr, cx + 4.6, cy + 4.0);
    }
    cairo_stroke(cr);
    return FALSE;
}

gboolean SidebarIndexPage::onSearchFocusIn(GtkWidget*, GdkEventFocus*, gpointer userData) {
    static_cast<SidebarIndexPage*>(userData)->syncImeState(true);
    return FALSE;
}

gboolean SidebarIndexPage::onSearchFocusOut(GtkWidget*, GdkEventFocus*, gpointer userData) {
    static_cast<SidebarIndexPage*>(userData)->syncImeState(false);
    return FALSE;
}
