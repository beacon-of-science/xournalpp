#include "SidebarAnnotationsPage.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include "control/Control.h"
#include "control/NavigationHistory.h"
#include "control/ScrollHandler.h"
#include "gui/MainWindow.h"
#include "gui/PageView.h"
#include "gui/XournalView.h"
#include "model/Document.h"
#include "model/Layer.h"
#include "model/PageRef.h"
#include "model/Stroke.h"
#include "model/XojPage.h"
#include "undo/StickyNoteUndoAction.h"
#include "undo/TextMarkupUndoAction.h"
#include "undo/UndoRedoHandler.h"

namespace {
std::string pathToUtf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string lowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

uint32_t rgbOf(Color c) { return static_cast<uint32_t>(c) & 0x00FFFFFFU; }

std::string colorHex(uint32_t rgb) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "#%06X", rgb & 0x00FFFFFFU);
    return buf;
}

const char* markupKindLabel(PdfMarkupKind k) {
    switch (k) {
        case PdfMarkupKind::Highlight:
            return "高亮";
        case PdfMarkupKind::Underline:
            return "下划线";
        case PdfMarkupKind::StrikeOut:
            return "删除线";
    }
    return "标记";
}

std::string formatLocalNow() {
    std::time_t now = std::time(nullptr);
    auto* tm = std::localtime(&now);
    char buf[32]{};
    if (tm && std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", tm)) {
        return buf;
    }
    return "";
}

GtkWidget* makeColorDot(uint32_t rgb, int px) {
    GtkWidget* da = gtk_drawing_area_new();
    gtk_widget_set_size_request(da, px, px);
    gtk_widget_set_valign(da, GTK_ALIGN_CENTER);
    g_object_set_data(G_OBJECT(da), "dot-rgb", GUINT_TO_POINTER(rgb & 0x00FFFFFFU));
    g_signal_connect(da, "draw",
                     G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer) -> gboolean {
                         const uint32_t c = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(w), "dot-rgb"));
                         const double r = ((c >> 16) & 0xFFU) / 255.0;
                         const double g = ((c >> 8) & 0xFFU) / 255.0;
                         const double b = (c & 0xFFU) / 255.0;
                         const double ww = gtk_widget_get_allocated_width(w);
                         const double hh = gtk_widget_get_allocated_height(w);
                         const double rad = std::min(ww, hh) * 0.42;
                         cairo_arc(cr, ww * 0.5, hh * 0.5, rad, 0.0, 2.0 * M_PI);
                         cairo_set_source_rgb(cr, r, g, b);
                         cairo_fill_preserve(cr);
                         cairo_set_source_rgba(cr, 0.1, 0.15, 0.25, 0.24);
                         cairo_set_line_width(cr, 1.0);
                         cairo_stroke(cr);
                         return FALSE;
                     }),
                     nullptr);
    return da;
}

struct SnapMarkup {
    size_t pageIdx = 0;
    PdfTextMarkup data;
};
struct SnapNote {
    size_t pageIdx = 0;
    PdfStickyNote data;
};
struct SnapInkSummary {
    size_t pageIdx = 0;
    size_t hlCount = 0;
    size_t inkCount = 0;
};
}  // namespace

SidebarAnnotationsPage::SidebarAnnotationsPage(Control* control): AbstractSidebarPage(control) {
    this->rootBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_start(this->rootBox, 8);
    gtk_widget_set_margin_end(this->rootBox, 8);
    gtk_widget_set_margin_top(this->rootBox, 8);
    gtk_widget_set_margin_bottom(this->rootBox, 8);

    // Row 1: Search + count + Export MD
    GtkWidget* topRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    this->searchEntry = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->searchEntry), "搜原文 / 备注 / 作者 / 页码…");
    gtk_widget_set_hexpand(this->searchEntry, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->searchEntry), "modern-toc-search");
    g_signal_connect(this->searchEntry, "search-changed",
                     G_CALLBACK(+[](GtkSearchEntry*, gpointer selfPtr) {
                         static_cast<SidebarAnnotationsPage*>(selfPtr)->rebuildList();
                     }),
                     this);

    this->countLabel = gtk_label_new("0");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->countLabel), "sidebar-annot-count");

    this->exportBtn = gtk_button_new_with_label("导出 MD");
    gtk_button_set_relief(GTK_BUTTON(this->exportBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->exportBtn, FALSE);
    gtk_widget_set_tooltip_text(this->exportBtn, "导出批注摘要为 Markdown 文件并复制至剪贴板");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->exportBtn), "sidebar-annot-export");
    g_signal_connect(this->exportBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<SidebarAnnotationsPage*>(selfPtr)->exportMarkdownSummary();
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(topRow), this->searchEntry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(topRow), this->countLabel, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(topRow), this->exportBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->rootBox), topRow, FALSE, FALSE, 0);

    // Row 2: Type filter chips (wrapped flow box so it stays clean on narrow sidebars)
    this->typeRow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(this->typeRow), GTK_SELECTION_NONE);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(this->typeRow), 4);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(this->typeRow), 4);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(this->typeRow), 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->typeRow), "sidebar-annot-filter-bar");

    static const char* kTypeLabels[6] = {"全部", "高亮", "下划线", "便签", "译注", "手写"};
    struct TypeCtx {
        SidebarAnnotationsPage* self;
        FilterKind kind;
    };
    for (int i = 0; i < 6; ++i) {
        GtkWidget* btn = gtk_button_new_with_label(kTypeLabels[i]);
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(btn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "sidebar-annot-chip");
        g_signal_connect_data(
                btn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer p) {
                    auto* ctx = static_cast<TypeCtx*>(p);
                    ctx->self->activeFilter = ctx->kind;
                    ctx->self->updateTypeChipStyles();
                    ctx->self->rebuildList();
                }),
                new TypeCtx{this, static_cast<FilterKind>(i)},
                [](gpointer p, GClosure*) { delete static_cast<TypeCtx*>(p); }, GConnectFlags(0));
        gtk_flow_box_insert(GTK_FLOW_BOX(this->typeRow), btn, -1);
        this->typeBtns[i] = btn;
    }
    gtk_box_pack_start(GTK_BOX(this->rootBox), this->typeRow, FALSE, FALSE, 0);
    updateTypeChipStyles();

    // Row 3: Dynamic color filter row
    this->colorRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_widget_set_margin_bottom(this->colorRow, 2);
    gtk_box_pack_start(GTK_BOX(this->rootBox), this->colorRow, FALSE, FALSE, 0);

    // Scrollable annotation cards
    this->scrollWin = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->scrollWin), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(this->scrollWin, TRUE);

    this->listBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_add(GTK_CONTAINER(this->scrollWin), this->listBox);
    gtk_box_pack_start(GTK_BOX(this->rootBox), this->scrollWin, TRUE, TRUE, 0);
    gtk_widget_show_all(this->rootBox);
}

SidebarAnnotationsPage::~SidebarAnnotationsPage() = default;

void SidebarAnnotationsPage::enableSidebar() {
    this->enabled = true;
    rebuildList();
}

void SidebarAnnotationsPage::disableSidebar() { this->enabled = false; }

void SidebarAnnotationsPage::layout() {}

std::string SidebarAnnotationsPage::getName() { return "批注管理"; }

std::string SidebarAnnotationsPage::getIconName() { return "xopp-sidebar-index"; }

bool SidebarAnnotationsPage::hasData() { return true; }

GtkWidget* SidebarAnnotationsPage::getWidget() { return this->rootBox; }

void SidebarAnnotationsPage::documentChanged(DocumentChangeType) {
    if (this->enabled) {
        rebuildList();
    }
}

void SidebarAnnotationsPage::selectPageNr(size_t, size_t) {}

void SidebarAnnotationsPage::updateTypeChipStyles() {
    for (int i = 0; i < 6; ++i) {
        if (!this->typeBtns[i]) {
            continue;
        }
        GtkStyleContext* sc = gtk_widget_get_style_context(this->typeBtns[i]);
        if (static_cast<int>(this->activeFilter) == i) {
            gtk_style_context_add_class(sc, "active");
        } else {
            gtk_style_context_remove_class(sc, "active");
        }
    }
}

void SidebarAnnotationsPage::rebuildColorFilterRow(const std::vector<uint32_t>& colors) {
    if (!this->colorRow) {
        return;
    }
    GList* children = gtk_container_get_children(GTK_CONTAINER(this->colorRow));
    for (GList* l = children; l != nullptr; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    if (colors.empty()) {
        gtk_widget_hide(this->colorRow);
        return;
    }
    if (this->activeColorRgb.has_value() &&
        std::find(colors.begin(), colors.end(), *this->activeColorRgb) == colors.end()) {
        this->activeColorRgb.reset();
    }

    struct ColorCtx {
        SidebarAnnotationsPage* self;
        std::optional<uint32_t> rgb;
    };

    GtkWidget* allBtn = gtk_button_new_with_label("全部色");
    gtk_button_set_relief(GTK_BUTTON(allBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(allBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(allBtn), "sidebar-annot-color-all");
    if (!this->activeColorRgb.has_value()) {
        gtk_style_context_add_class(gtk_widget_get_style_context(allBtn), "active");
    }
    g_signal_connect_data(
            allBtn, "clicked",
            G_CALLBACK(+[](GtkButton*, gpointer p) {
                auto* ctx = static_cast<ColorCtx*>(p);
                ctx->self->activeColorRgb.reset();
                ctx->self->rebuildList();
            }),
            new ColorCtx{this, std::nullopt},
            [](gpointer p, GClosure*) { delete static_cast<ColorCtx*>(p); }, GConnectFlags(0));
    gtk_box_pack_start(GTK_BOX(this->colorRow), allBtn, FALSE, FALSE, 0);

    for (uint32_t rgb: colors) {
        GtkWidget* cBtn = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(cBtn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(cBtn, FALSE);
        gtk_widget_set_tooltip_text(cBtn, colorHex(rgb).c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(cBtn), "sidebar-annot-color-dot");
        if (this->activeColorRgb.has_value() && *this->activeColorRgb == rgb) {
            gtk_style_context_add_class(gtk_widget_get_style_context(cBtn), "active");
        }
        gtk_container_add(GTK_CONTAINER(cBtn), makeColorDot(rgb, 16));
        g_signal_connect_data(
                cBtn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer p) {
                    auto* ctx = static_cast<ColorCtx*>(p);
                    if (ctx->self->activeColorRgb == ctx->rgb) {
                        ctx->self->activeColorRgb.reset();
                    } else {
                        ctx->self->activeColorRgb = ctx->rgb;
                    }
                    ctx->self->rebuildList();
                }),
                new ColorCtx{this, rgb},
                [](gpointer p, GClosure*) { delete static_cast<ColorCtx*>(p); }, GConnectFlags(0));
        gtk_box_pack_start(GTK_BOX(this->colorRow), cBtn, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(this->colorRow);
}

void SidebarAnnotationsPage::exportMarkdownSummary() {
    if (!this->control || !this->control->getDocument()) {
        return;
    }
    Document* doc = this->control->getDocument();
    std::filesystem::path srcPath;
    std::string docTitle;
    std::vector<SnapMarkup> markups;
    std::vector<SnapNote> notes;
    std::vector<SnapInkSummary> inks;

    doc->lock_shared();
    srcPath = doc->getEvMetadataFilename();
    if (srcPath.empty()) {
        srcPath = doc->getPdfFilepath();
    }
    if (srcPath.empty()) {
        srcPath = doc->getFilepath();
    }
    docTitle = srcPath.empty() ? "未命名文档" : pathToUtf8(srcPath.filename());
    if (docTitle.empty()) {
        docTitle = "未命名文档";
    }
    const size_t nPages = doc->getPageCount();
    for (size_t i = 0; i < nPages; ++i) {
        PageRef pg = doc->getPage(i);
        for (const auto& m: pg->getTextMarkups()) {
            markups.push_back({i, m});
        }
        for (const auto& n: pg->getStickyNotes()) {
            notes.push_back({i, n});
        }
        size_t hl = 0, ink = 0;
        for (const Layer* layer: pg->getLayersView()) {
            for (const auto& elem: layer->getElementsView()) {
                if (elem->getType() == ELEMENT_STROKE) {
                    const auto* s = static_cast<const Stroke*>(elem);
                    if (s->getToolType() == StrokeTool::HIGHLIGHTER) ++hl;
                    else ++ink;
                }
            }
        }
        if (hl > 0 || ink > 0) {
            inks.push_back({i, hl, ink});
        }
    }
    doc->unlock_shared();

    std::ostringstream md;
    md << "# " << docTitle << " · 批注摘要\n\n";
    md << "- 导出时间：" << formatLocalNow() << "\n";
    md << "- 统计：文本标记 " << markups.size() << " 条 · 便签/译注 " << notes.size() << " 条\n\n";

    for (size_t i = 0; i < nPages; ++i) {
        bool hasAny = false;
        for (const auto& m: markups) if (m.pageIdx == i) hasAny = true;
        for (const auto& n: notes) if (n.pageIdx == i) hasAny = true;
        for (const auto& k: inks) if (k.pageIdx == i) hasAny = true;
        if (!hasAny) continue;

        md << "## 第 " << (i + 1) << " 页\n\n";
        for (const auto& m: markups) {
            if (m.pageIdx != i) continue;
            md << "- **[" << markupKindLabel(m.data.kind) << "]** (" << colorHex(rgbOf(m.data.color)) << ")";
            if (!m.data.author.empty()) md << " · " << m.data.author;
            md << "\n";
            if (!m.data.quoteText.empty()) md << "  > " << m.data.quoteText << "\n";
            if (!m.data.noteText.empty()) md << "  - 备注：" << m.data.noteText << "\n";
        }
        for (const auto& n: notes) {
            if (n.pageIdx != i) continue;
            md << "- **[" << (n.data.isTranslationNote ? "译注" : "便签") << "]**";
            if (!n.data.author.empty()) md << " · " << n.data.author;
            md << "\n";
            if (!n.data.quoteText.empty()) md << "  > " << n.data.quoteText << "\n";
            if (!n.data.noteText.empty()) md << "  " << n.data.noteText << "\n";
        }
        for (const auto& k: inks) {
            if (k.pageIdx != i) continue;
            md << "- **[手绘]** ";
            if (k.hlCount > 0) md << k.hlCount << " 处荧光笔 ";
            if (k.inkCount > 0) md << k.inkCount << " 笔手写";
            md << "\n";
        }
        md << "\n";
    }

    const std::string outText = md.str();
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), outText.c_str(),
                           static_cast<gint>(outText.size()));

    std::filesystem::path outPath;
    if (!srcPath.empty() && srcPath.has_parent_path()) {
        outPath = srcPath.parent_path() / std::filesystem::u8path(pathToUtf8(srcPath.stem()) + "-批注摘要.md");
    } else if (const char* home = g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP)) {
        outPath = std::filesystem::u8path(home) / std::filesystem::u8path("批注摘要.md");
    }

    bool wrote = false;
    if (!outPath.empty()) {
        std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
        if (ofs) {
            ofs.write(outText.data(), static_cast<std::streamsize>(outText.size()));
            wrote = ofs.good();
        }
    }

    if (auto* win = this->control->getWindow()) {
        win->showQuickToolToast(wrote ? ("已导出 " + pathToUtf8(outPath.filename()) + " 并复制") : "批注摘要已复制到剪贴板",
                                Color{0xFF295FCFU}, false);
    }
}

void SidebarAnnotationsPage::rebuildList() {
    if (!this->listBox || !this->control || !this->control->getDocument()) {
        return;
    }

    // 1. Snapshot document data under shared lock so GTK widget ops run cleanly unlocked.
    std::vector<SnapMarkup> markups;
    std::vector<SnapNote> notes;
    std::vector<SnapInkSummary> inks;
    std::vector<uint32_t> uniqueColors;
    auto pushColor = [&](Color c) {
        const uint32_t rgb = rgbOf(c);
        if (std::find(uniqueColors.begin(), uniqueColors.end(), rgb) == uniqueColors.end()) {
            uniqueColors.push_back(rgb);
        }
    };

    Document* doc = this->control->getDocument();
    doc->lock_shared();
    const size_t nPages = doc->getPageCount();
    for (size_t i = 0; i < nPages; ++i) {
        PageRef page = doc->getPage(i);
        for (const auto& m: page->getTextMarkups()) {
            pushColor(m.color);
            markups.push_back({i, m});
        }
        for (const auto& n: page->getStickyNotes()) {
            pushColor(n.color);
            notes.push_back({i, n});
        }
        size_t hlCount = 0;
        size_t inkCount = 0;
        for (const Layer* layer: page->getLayersView()) {
            for (const auto& elem: layer->getElementsView()) {
                if (elem->getType() == ELEMENT_STROKE) {
                    const auto* s = static_cast<const Stroke*>(elem);
                    if (s->getToolType() == StrokeTool::HIGHLIGHTER) {
                        ++hlCount;
                    } else {
                        ++inkCount;
                    }
                }
            }
        }
        if (hlCount > 0 || inkCount > 0) {
            inks.push_back({i, hlCount, inkCount});
        }
    }
    doc->unlock_shared();

    rebuildColorFilterRow(uniqueColors);

    GList* children = gtk_container_get_children(GTK_CONTAINER(this->listBox));
    for (GList* l = children; l != nullptr; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    const std::string filter = lowerAscii(gtk_entry_get_text(GTK_ENTRY(this->searchEntry)));
    size_t shownItems = 0;
    const size_t totalAllItems = markups.size() + notes.size() + inks.size();

    struct JumpCtx {
        SidebarAnnotationsPage* self;
        size_t pageIdx;
        double targetX;
        double targetY;
        bool openMarkup;
        bool openNote;
    };
    struct DeleteNoteCtx {
        SidebarAnnotationsPage* self;
        size_t pageIdx;
        std::string id;
    };
    struct DeleteMarkupCtx {
        SidebarAnnotationsPage* self;
        size_t pageIdx;
        std::string id;
    };

    auto connectJump = [](GtkWidget* btn, JumpCtx* ctx) {
        auto onJump = +[](GtkButton*, gpointer ptr) {
            auto* c = static_cast<JumpCtx*>(ptr);
            if (auto* nav = c->self->control->getNavigationHistory()) {
                nav->recordNavPoint();
            }
            c->self->control->getScrollHandler()->scrollToPage(
                    c->pageIdx,
                    XojPdfRectangle{0.0, std::max(0.0, c->targetY - 36.0), -1.0, c->targetY + 18.0});
            if ((c->openMarkup || c->openNote) && c->self->control->getWindow() &&
                c->self->control->getWindow()->getXournal()) {
                struct OpenPopCtx {
                    XournalView* xoj;
                    size_t pageIdx;
                    double x;
                    double y;
                    bool openMarkup;
                };
                auto* oc = new OpenPopCtx{c->self->control->getWindow()->getXournal(), c->pageIdx,
                                          c->targetX, c->targetY, c->openMarkup};
                auto openIdle = +[](gpointer data) -> gboolean {
                    auto* o = static_cast<OpenPopCtx*>(data);
                    if (XojPageView* pv = o->xoj->getViewFor(o->pageIdx)) {
                        if (o->openMarkup) {
                            pv->tryOpenTextMarkupAt(o->x, o->y);
                        } else {
                            pv->tryOpenStickyNoteAt(o->x, o->y);
                        }
                    }
                    delete o;
                    return G_SOURCE_REMOVE;
                };
                g_idle_add(openIdle, oc);
            }
        };
        g_signal_connect_data(
                btn, "clicked", G_CALLBACK(onJump),
                ctx, [](gpointer p, GClosure*) { delete static_cast<JumpCtx*>(p); }, GConnectFlags(0));
    };

    for (size_t i = 0; i < nPages; ++i) {
        // 1. Native PDF Text Markups (/Highlight, /Underline, /StrikeOut)
        for (const auto& sm: markups) {
            if (sm.pageIdx != i) continue;
            const auto& m = sm.data;
            if (this->activeFilter == FilterKind::Highlight && m.kind != PdfMarkupKind::Highlight) continue;
            if (this->activeFilter == FilterKind::Underline &&
                m.kind != PdfMarkupKind::Underline && m.kind != PdfMarkupKind::StrikeOut) continue;
            if (this->activeFilter == FilterKind::Note || this->activeFilter == FilterKind::TransNote ||
                this->activeFilter == FilterKind::Ink) continue;
            if (this->activeColorRgb.has_value() && rgbOf(m.color) != *this->activeColorRgb) continue;

            const char* kLbl = markupKindLabel(m.kind);
            const std::string hay =
                    lowerAscii(std::string(kLbl) + " " + m.author + " " + m.quoteText + " " + m.noteText + " " +
                               std::to_string(i + 1));
            if (!filter.empty() && hay.find(filter) == std::string::npos) continue;
            ++shownItems;

            double ax = 24.0, ay = 24.0;
            if (!m.quads.empty()) {
                ax = (m.quads.front().x1 + m.quads.front().x2) * 0.5;
                ay = (m.quads.front().y1 + m.quads.front().y2) * 0.5;
            }

            GtkWidget* outerRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
            gtk_style_context_add_class(gtk_widget_get_style_context(outerRow), "sidebar-annot-card");

            GtkWidget* cardBody = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            gtk_widget_set_hexpand(cardBody, TRUE);

            GtkWidget* hdrRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
            gtk_box_pack_start(GTK_BOX(hdrRow), makeColorDot(rgbOf(m.color), 12), FALSE, FALSE, 0);
            std::string badgeTxt = "第 " + std::to_string(i + 1) + " 页 · " + kLbl;
            if (!m.author.empty()) {
                badgeTxt += " · " + m.author;
            }
            GtkWidget* lblPage = gtk_label_new(badgeTxt.c_str());
            gtk_label_set_xalign(GTK_LABEL(lblPage), 0.0f);
            gtk_label_set_ellipsize(GTK_LABEL(lblPage), PANGO_ELLIPSIZE_END);
            gtk_style_context_add_class(gtk_widget_get_style_context(lblPage), "sidebar-annot-badge");
            gtk_box_pack_start(GTK_BOX(hdrRow), lblPage, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(cardBody), hdrRow, FALSE, FALSE, 0);

            if (!m.quoteText.empty()) {
                GtkWidget* qLbl = gtk_label_new(m.quoteText.c_str());
                gtk_label_set_xalign(GTK_LABEL(qLbl), 0.0f);
                gtk_label_set_ellipsize(GTK_LABEL(qLbl), PANGO_ELLIPSIZE_END);
                gtk_label_set_lines(GTK_LABEL(qLbl), 2);
                gtk_label_set_line_wrap(GTK_LABEL(qLbl), TRUE);
                gtk_style_context_add_class(gtk_widget_get_style_context(qLbl), "sidebar-annot-quote");
                gtk_box_pack_start(GTK_BOX(cardBody), qLbl, FALSE, FALSE, 0);
            }
            if (!m.noteText.empty()) {
                GtkWidget* nLbl = gtk_label_new(m.noteText.c_str());
                gtk_label_set_xalign(GTK_LABEL(nLbl), 0.0f);
                gtk_label_set_ellipsize(GTK_LABEL(nLbl), PANGO_ELLIPSIZE_END);
                gtk_label_set_lines(GTK_LABEL(nLbl), 3);
                gtk_label_set_line_wrap(GTK_LABEL(nLbl), TRUE);
                gtk_style_context_add_class(gtk_widget_get_style_context(nLbl), "sidebar-annot-body");
                gtk_box_pack_start(GTK_BOX(cardBody), nLbl, FALSE, FALSE, 0);
            }

            GtkWidget* jumpBtn = gtk_button_new();
            gtk_button_set_relief(GTK_BUTTON(jumpBtn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(jumpBtn, FALSE);
            gtk_widget_set_hexpand(jumpBtn, TRUE);
            gtk_style_context_add_class(gtk_widget_get_style_context(jumpBtn), "sidebar-annot-jump");
            gtk_container_add(GTK_CONTAINER(jumpBtn), cardBody);
            connectJump(jumpBtn, new JumpCtx{this, i, ax, ay, false, false});

            GtkWidget* actCol = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
            GtkWidget* btnEdit = gtk_button_new_with_label("✎");
            gtk_button_set_relief(GTK_BUTTON(btnEdit), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btnEdit, FALSE);
            gtk_widget_set_tooltip_text(btnEdit, "定位并编辑标记");
            gtk_style_context_add_class(gtk_widget_get_style_context(btnEdit), "sidebar-annot-del");
            connectJump(btnEdit, new JumpCtx{this, i, ax, ay, true, false});

            GtkWidget* btnDel = gtk_button_new_with_label("×");
            gtk_button_set_relief(GTK_BUTTON(btnDel), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btnDel, FALSE);
            gtk_widget_set_tooltip_text(btnDel, "删除标记");
            gtk_style_context_add_class(gtk_widget_get_style_context(btnDel), "sidebar-annot-del");
            g_signal_connect_data(
                    btnDel, "clicked",
                    G_CALLBACK(+[](GtkButton*, gpointer ptr) {
                        auto* ctx = static_cast<DeleteMarkupCtx*>(ptr);
                        Document* d = ctx->self->control->getDocument();
                        PageRef targetPage;
                        std::optional<PdfTextMarkup> prev;
                        d->lock();
                        if (ctx->pageIdx < d->getPageCount()) {
                            targetPage = d->getPage(ctx->pageIdx);
                            if (const auto* existing = targetPage->findTextMarkupById(ctx->id)) {
                                prev = *existing;
                            }
                            targetPage->removeTextMarkup(ctx->id);
                        }
                        d->unlock();
                        if (targetPage && prev) {
                            ctx->self->control->getUndoRedoHandler()->addUndoAction(
                                    std::make_unique<TextMarkupUndoAction>(targetPage, prev, std::nullopt, "删除文本标记"));
                            targetPage->firePageChanged();
                        }
                        ctx->self->rebuildList();
                    }),
                    new DeleteMarkupCtx{this, i, m.id},
                    [](gpointer p, GClosure*) { delete static_cast<DeleteMarkupCtx*>(p); }, GConnectFlags(0));

            gtk_box_pack_start(GTK_BOX(actCol), btnEdit, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(actCol), btnDel, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(outerRow), jumpBtn, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(outerRow), actCol, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(this->listBox), outerRow, FALSE, FALSE, 0);
        }

        // 2. Sticky notes & Translation notes
        for (const auto& sn: notes) {
            if (sn.pageIdx != i) continue;
            const auto& note = sn.data;
            if (this->activeFilter == FilterKind::Highlight || this->activeFilter == FilterKind::Underline ||
                this->activeFilter == FilterKind::Ink) continue;
            if (this->activeFilter == FilterKind::Note && note.isTranslationNote) continue;
            if (this->activeFilter == FilterKind::TransNote && !note.isTranslationNote) continue;
            if (this->activeColorRgb.has_value() && rgbOf(note.color) != *this->activeColorRgb) continue;

            const char* roleLbl = note.isTranslationNote ? "译注" : "便签";
            const std::string hay =
                    lowerAscii(std::string(roleLbl) + " " + note.author + " " + note.quoteText + " " + note.noteText +
                               " " + std::to_string(i + 1));
            if (!filter.empty() && hay.find(filter) == std::string::npos) continue;
            ++shownItems;

            GtkWidget* outerRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
            gtk_style_context_add_class(gtk_widget_get_style_context(outerRow), "sidebar-annot-card");

            GtkWidget* cardBody = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            gtk_widget_set_hexpand(cardBody, TRUE);

            GtkWidget* hdrRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
            gtk_box_pack_start(GTK_BOX(hdrRow), makeColorDot(rgbOf(note.color), 12), FALSE, FALSE, 0);
            std::string badgeTxt = "第 " + std::to_string(i + 1) + " 页 · " + roleLbl;
            if (!note.author.empty()) {
                badgeTxt += " · " + note.author;
            }
            GtkWidget* lblPage = gtk_label_new(badgeTxt.c_str());
            gtk_label_set_xalign(GTK_LABEL(lblPage), 0.0f);
            gtk_label_set_ellipsize(GTK_LABEL(lblPage), PANGO_ELLIPSIZE_END);
            gtk_style_context_add_class(gtk_widget_get_style_context(lblPage),
                                        note.isTranslationNote ? "sidebar-annot-badge-trans" : "sidebar-annot-badge");
            gtk_box_pack_start(GTK_BOX(hdrRow), lblPage, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(cardBody), hdrRow, FALSE, FALSE, 0);

            if (!note.quoteText.empty()) {
                GtkWidget* qLbl = gtk_label_new(note.quoteText.c_str());
                gtk_label_set_xalign(GTK_LABEL(qLbl), 0.0f);
                gtk_label_set_ellipsize(GTK_LABEL(qLbl), PANGO_ELLIPSIZE_END);
                gtk_label_set_lines(GTK_LABEL(qLbl), 2);
                gtk_label_set_line_wrap(GTK_LABEL(qLbl), TRUE);
                gtk_style_context_add_class(gtk_widget_get_style_context(qLbl), "sidebar-annot-quote");
                gtk_box_pack_start(GTK_BOX(cardBody), qLbl, FALSE, FALSE, 0);
            }

            GtkWidget* nLbl = gtk_label_new(note.noteText.empty() ? "（空便签）" : note.noteText.c_str());
            gtk_label_set_xalign(GTK_LABEL(nLbl), 0.0f);
            gtk_label_set_ellipsize(GTK_LABEL(nLbl), PANGO_ELLIPSIZE_END);
            gtk_label_set_lines(GTK_LABEL(nLbl), 3);
            gtk_label_set_line_wrap(GTK_LABEL(nLbl), TRUE);
            gtk_style_context_add_class(gtk_widget_get_style_context(nLbl), "sidebar-annot-body");
            gtk_box_pack_start(GTK_BOX(cardBody), nLbl, FALSE, FALSE, 0);

            GtkWidget* jumpBtn = gtk_button_new();
            gtk_button_set_relief(GTK_BUTTON(jumpBtn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(jumpBtn, FALSE);
            gtk_widget_set_hexpand(jumpBtn, TRUE);
            gtk_style_context_add_class(gtk_widget_get_style_context(jumpBtn), "sidebar-annot-jump");
            gtk_container_add(GTK_CONTAINER(jumpBtn), cardBody);
            connectJump(jumpBtn, new JumpCtx{this, i, note.x + 8.0, note.y + 8.0, false, false});

            GtkWidget* actCol = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
            GtkWidget* btnEdit = gtk_button_new_with_label("✎");
            gtk_button_set_relief(GTK_BUTTON(btnEdit), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btnEdit, FALSE);
            gtk_widget_set_tooltip_text(btnEdit, "定位并编辑便签");
            gtk_style_context_add_class(gtk_widget_get_style_context(btnEdit), "sidebar-annot-del");
            connectJump(btnEdit, new JumpCtx{this, i, note.x + 8.0, note.y + 8.0, false, true});

            GtkWidget* btnDel = gtk_button_new_with_label("×");
            gtk_button_set_relief(GTK_BUTTON(btnDel), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btnDel, FALSE);
            gtk_widget_set_tooltip_text(btnDel, "删除便签");
            gtk_style_context_add_class(gtk_widget_get_style_context(btnDel), "sidebar-annot-del");
            g_signal_connect_data(
                    btnDel, "clicked",
                    G_CALLBACK(+[](GtkButton*, gpointer ptr) {
                        auto* ctx = static_cast<DeleteNoteCtx*>(ptr);
                        Document* d = ctx->self->control->getDocument();
                        PageRef targetPage;
                        std::optional<PdfStickyNote> prevNote;
                        d->lock();
                        if (ctx->pageIdx < d->getPageCount()) {
                            targetPage = d->getPage(ctx->pageIdx);
                            if (const auto* existing = targetPage->findStickyNoteById(ctx->id)) {
                                prevNote = *existing;
                            }
                            targetPage->removeStickyNote(ctx->id);
                        }
                        d->unlock();
                        if (targetPage && prevNote) {
                            ctx->self->control->getUndoRedoHandler()->addUndoAction(
                                    std::make_unique<StickyNoteUndoAction>(targetPage, prevNote, std::nullopt, "删除页内便签"));
                        }
                        if (ctx->self->control->getWindow() && ctx->self->control->getWindow()->getXournal()) {
                            gtk_widget_queue_draw(ctx->self->control->getWindow()->getXournal()->getWidget());
                        }
                        ctx->self->rebuildList();
                    }),
                    new DeleteNoteCtx{this, i, note.id},
                    [](gpointer p, GClosure*) { delete static_cast<DeleteNoteCtx*>(p); }, GConnectFlags(0));

            gtk_box_pack_start(GTK_BOX(actCol), btnEdit, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(actCol), btnDel, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(outerRow), jumpBtn, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(outerRow), actCol, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(this->listBox), outerRow, FALSE, FALSE, 0);
        }

        // 3. Summary row for pages with freehand strokes / highlighter ink
        for (const auto& ik: inks) {
            if (ik.pageIdx != i) continue;
            if (this->activeFilter != FilterKind::All && this->activeFilter != FilterKind::Ink) continue;
            if (this->activeColorRgb.has_value()) continue;

            std::string summary = "第 " + std::to_string(i + 1) + " 页 · ";
            if (ik.hlCount > 0) summary += std::to_string(ik.hlCount) + " 处手绘荧光 ";
            if (ik.inkCount > 0) summary += std::to_string(ik.inkCount) + " 笔手写";
            if (!filter.empty() && lowerAscii(summary).find(filter) == std::string::npos) continue;
            ++shownItems;

            GtkWidget* btn = gtk_button_new_with_label(summary.c_str());
            gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btn, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), "sidebar-annot-summary");
            GtkWidget* child = gtk_bin_get_child(GTK_BIN(btn));
            if (GTK_IS_LABEL(child)) {
                gtk_label_set_xalign(GTK_LABEL(child), 0.0f);
            }
            connectJump(btn, new JumpCtx{this, i, 0.0, 0.0, false, false});
            gtk_box_pack_start(GTK_BOX(this->listBox), btn, FALSE, FALSE, 0);
        }
    }

    if (shownItems == 0) {
        GtkWidget* emptyLbl = gtk_label_new(
                totalAllItems == 0 ? "暂无批注或译注\n阅读模式下划词高亮、下划线或存译注即可汇总"
                                   : "当前筛选条件下暂无匹配批注");
        gtk_label_set_justify(GTK_LABEL(emptyLbl), GTK_JUSTIFY_CENTER);
        gtk_widget_set_margin_top(emptyLbl, 28);
        gtk_style_context_add_class(gtk_widget_get_style_context(emptyLbl), "sidebar-annot-empty");
        gtk_box_pack_start(GTK_BOX(this->listBox), emptyLbl, FALSE, FALSE, 0);
    }

    std::string cntTxt = (shownItems == totalAllItems)
                                 ? (std::to_string(totalAllItems) + " 条")
                                 : (std::to_string(shownItems) + "/" + std::to_string(totalAllItems));
    gtk_label_set_text(GTK_LABEL(this->countLabel), cntTxt.c_str());
    gtk_widget_show_all(this->listBox);
}
