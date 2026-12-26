#include "AcademicTranslatePopover.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <memory>
#include <regex>
#include <set>
#include <sstream>

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gdk/gdkkeysyms.h>

#include "control/Control.h"
#include "control/ScrollHandler.h"
#include "control/settings/Settings.h"
#include "gui/DpiScale.h"
#include "gui/MainWindow.h"
#include "gui/PageView.h"
#include "gui/PdfFloatingToolbox.h"
#include "gui/XournalView.h"
#include "gui/scroll/ScrollHandling.h"
#include "gui/sidebar/Sidebar.h"
#include "model/Document.h"
#include "model/XojPage.h"
#include "pdf/base/XojPdfDocument.h"
#include "translate/DocumentContextExtractor.h"
#include "translate/LocalAcademicStore.h"
#include "translate/Win32DpapiSecret.h"
#include "undo/StickyNoteUndoAction.h"
#include "undo/UndoRedoHandler.h"

namespace {

std::string makeModDateString() {
    std::time_t now = std::time(nullptr);
    auto* tm = std::gmtime(&now);
    char buf[32]{};
    if (tm && std::strftime(buf, sizeof(buf), "D:%Y%m%d%H%M%SZ", tm)) {
        return buf;
    }
    return "D:20261226000000Z";
}

std::string makeStickyNoteId(size_t pageIdx, const XojPdfRectangle& r, const char* prefix = "xopp-note") {
    std::ostringstream oss;
    oss << prefix << "-p" << pageIdx << "-" << static_cast<long long>(std::time(nullptr)) << "-"
        << static_cast<int>(r.x1) << "x" << static_cast<int>(r.y1);
    return oss.str();
}

void clearContainerChildren(GtkWidget* box) {
    if (!box) return;
    GList* kids = gtk_container_get_children(GTK_CONTAINER(box));
    for (GList* it = kids; it != nullptr; it = it->next) {
        gtk_widget_destroy(GTK_WIDGET(it->data));
    }
    g_list_free(kids);
}

void scrollScrolledWindowToBottom(GtkWidget* scroll) {
    if (!scroll || !GTK_IS_SCROLLED_WINDOW(scroll)) return;
    if (GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll))) {
        const double upper = gtk_adjustment_get_upper(vadj);
        const double pageSize = gtk_adjustment_get_page_size(vadj);
        gtk_adjustment_set_value(vadj, std::max(0.0, upper - pageSize));
    }
}

void drawRoundedRectPath(cairo_t* cr, double x, double y, double w, double h, double r) {
    const double rr = std::min(r, std::min(w, h) * 0.5);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rr, y + rr, rr, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - rr, y + h - rr, rr, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + rr, y + h - rr, rr, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + rr, y + rr, rr, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

void insertInlineFormatted(GtkTextBuffer* buf, const std::string& line, const char* baseTag = nullptr) {
    GtkTextIter end;
    auto put = [&](const std::string& seg, const char* extraTag) {
        if (seg.empty()) return;
        const char* p = seg.c_str();
        const char* limit = p + seg.size();
        while (p < limit) {
            const gunichar ch = g_utf8_get_char(p);
            const bool isMathSym = (ch >= 0x2200 && ch <= 0x22FF) || (ch >= 0x2190 && ch <= 0x21FF) ||
                                   (ch >= 0x2010 && ch <= 0x2016 && ch == 0x2016);
            const char* runStart = p;
            while (p < limit) {
                const gunichar c2 = g_utf8_get_char(p);
                const bool m2 = (c2 >= 0x2200 && c2 <= 0x22FF) || (c2 >= 0x2190 && c2 <= 0x21FF) ||
                                (c2 == 0x2016);
                if (m2 != isMathSym) break;
                p = g_utf8_next_char(p);
            }
            const gint runLen = static_cast<gint>(p - runStart);
            gtk_text_buffer_get_end_iter(buf, &end);
            const char* t1 = baseTag;
            const char* t2 = extraTag;
            const char* t3 = isMathSym ? "ai_math_sym" : nullptr;
            if (!t1) { t1 = t2; t2 = t3; t3 = nullptr; }
            if (!t1) { t1 = t2; t2 = nullptr; }
            if (!t2 && t3) { t2 = t3; t3 = nullptr; }
            if (t1 && t2 && t3) {
                gtk_text_buffer_insert_with_tags_by_name(buf, &end, runStart, runLen, t1, t2, t3, nullptr);
            } else if (t1 && t2) {
                gtk_text_buffer_insert_with_tags_by_name(buf, &end, runStart, runLen, t1, t2, nullptr);
            } else if (t1) {
                gtk_text_buffer_insert_with_tags_by_name(buf, &end, runStart, runLen, t1, nullptr);
            } else {
                gtk_text_buffer_insert(buf, &end, runStart, runLen);
            }
        }
    };

    size_t i = 0;
    std::string plain;
    auto flushPlain = [&]() {
        if (!plain.empty()) {
            put(plain, nullptr);
            plain.clear();
        }
    };
    while (i < line.size()) {
        // Inline **bold** (recurse so nested `code`, $math$, and [P.x] render cleanly)
        if (i + 1 < line.size() && line[i] == '*' && line[i + 1] == '*') {
            const size_t close = line.find("**", i + 2);
            if (close != std::string::npos && close > i + 2) {
                flushPlain();
                insertInlineFormatted(buf, line.substr(i + 2, close - (i + 2)), "ai_bold");
                i = close + 2;
                continue;
            }
        }
        // Inline `code/formula`
        if (line[i] == '`') {
            const size_t close = line.find('`', i + 1);
            if (close != std::string::npos && close > i + 1) {
                flushPlain();
                put(line.substr(i + 1, close - (i + 1)), "ai_code");
                i = close + 1;
                continue;
            }
        }
        // Inline $math$
        if (line[i] == '$' && (i + 1 >= line.size() || line[i + 1] != '$')) {
            const size_t close = line.find('$', i + 1);
            if (close != std::string::npos && close > i + 1 && close - i < 80) {
                flushPlain();
                put(line.substr(i + 1, close - (i + 1)), "ai_code");
                i = close + 1;
                continue;
            }
        }
        // Highlight [P.x] anchor tokens softly inline too
        if (line[i] == '[' && i + 3 < line.size() && (line[i + 1] == 'P' || line[i + 1] == 'p')) {
            size_t p = i + 2;
            if (p < line.size() && line[p] == '.') ++p;
            size_t dStart = p;
            while (p < line.size() && std::isdigit(static_cast<unsigned char>(line[p]))) ++p;
            if (p > dStart && p < line.size() && line[p] == ']') {
                flushPlain();
                put(line.substr(i, p - i + 1), "ai_page_ref");
                i = p + 1;
                continue;
            }
        }
        plain.push_back(line[i++]);
    }
    flushPlain();
}

void insertMarkdownBlock(GtkTextBuffer* buf, const std::string& text) {
    GtkTextIter end;
    std::istringstream iss(text);
    std::string line;
    bool inCode = false;
    bool inMath = false;
    bool firstLine = true;

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!firstLine) {
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert(buf, &end, "\n", 1);
        }
        firstLine = false;

        if (line.rfind("```", 0) == 0) {
            inCode = !inCode;
            continue;
        }
        if (line == "$$") {
            inMath = !inMath;
            continue;
        }
        if (line.size() > 4 && line.rfind("$$", 0) == 0 && line.compare(line.size() - 2, 2, "$$") == 0) {
            const std::string formula = line.substr(2, line.size() - 4);
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert_with_tags_by_name(buf, &end, formula.c_str(), static_cast<gint>(formula.size()),
                                                     "ai_code_block", nullptr);
            continue;
        }
        if (inCode || inMath) {
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert_with_tags_by_name(buf, &end, line.c_str(), static_cast<gint>(line.size()),
                                                     "ai_code_block", nullptr);
            continue;
        }

        // Heading ### / ## / #
        if (line.rfind("### ", 0) == 0 || line.rfind("## ", 0) == 0 || line.rfind("# ", 0) == 0) {
            const size_t sp = line.find(' ');
            const std::string h = line.substr(sp + 1);
            insertInlineFormatted(buf, h, "ai_heading");
            continue;
        }
        // Unordered bullet
        if (line.rfind("- ", 0) == 0 || line.rfind("* ", 0) == 0 || line.rfind("• ", 0) == 0) {
            const size_t off = (line.rfind("• ", 0) == 0) ? 4 : 2;
            gtk_text_buffer_get_end_iter(buf, &end);
            gtk_text_buffer_insert_with_tags_by_name(buf, &end, "• ", -1, "ai_bullet", nullptr);
            insertInlineFormatted(buf, line.substr(off), "ai_body");
            continue;
        }
        insertInlineFormatted(buf, line, "ai_body");
    }
}

std::vector<size_t> extractPageAnchors(const std::string& text) {
    std::vector<size_t> out;
    std::set<size_t> seen;
    static const std::regex reP(R"(\[\s*[Pp]\.?\s*(\d{1,4})\s*\]|第\s*(\d{1,4})\s*页)");
    auto it = std::sregex_iterator(text.begin(), text.end(), reP);
    auto end = std::sregex_iterator();
    for (; it != end && out.size() < 6; ++it) {
        std::string numStr = (*it)[1].matched ? (*it)[1].str() : (*it)[2].str();
        try {
            const size_t p = static_cast<size_t>(std::stoul(numStr));
            if (p >= 1 && seen.insert(p).second) {
                out.push_back(p);
            }
        } catch (...) {
        }
    }
    return out;
}

}  // namespace

AcademicTranslatePopover::AcademicTranslatePopover(MainWindow* mainWindow, GtkOverlay* overlay, Control* control):
        mainWindow(mainWindow), overlay(overlay), control(control) {
    buildUi();
}

AcademicTranslatePopover::~AcademicTranslatePopover() {
    *this->aliveToken = false;
    if (this->lookupDebounceId != 0) {
        g_source_remove(this->lookupDebounceId);
        this->lookupDebounceId = 0;
    }
    if (this->aiThumbPixbuf) {
        g_object_unref(this->aiThumbPixbuf);
        this->aiThumbPixbuf = nullptr;
    }
    this->engine.cancel();
    disconnectScrollListeners();
}

void AcademicTranslatePopover::setOnNoteSaved(std::function<void()> cb) { this->onNoteSaved = std::move(cb); }

void AcademicTranslatePopover::ensureAiTextTags(GtkTextBuffer* buffer) {
    if (!buffer) return;
    bool dark = this->mainWindow && this->mainWindow->isDarkTheme();
    if (!dark && this->card) {
        GtkWidget* top = gtk_widget_get_toplevel(this->card);
        if (top && gtk_style_context_has_class(gtk_widget_get_style_context(top), "darkMode")) {
            dark = true;
        }
    }
    GtkWidget* wref = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    GtkTextTagTable* tt = gtk_text_buffer_get_tag_table(buffer);

    GtkTextTag* bodyTag = gtk_text_tag_table_lookup(tt, "ai_body");
    const bool created = (bodyTag == nullptr);
    const int lastDark = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(buffer), "ai-tag-dark"));
    if (!created && lastDark == (dark ? 2 : 1)) {
        return;
    }
    g_object_set_data(G_OBJECT(buffer), "ai-tag-dark", GINT_TO_POINTER(dark ? 2 : 1));

    auto getOrCreate = [&](const char* name) -> GtkTextTag* {
        if (GtkTextTag* existing = gtk_text_tag_table_lookup(tt, name)) {
            return existing;
        }
        return gtk_text_buffer_create_tag(buffer, name, nullptr);
    };

    g_object_set(getOrCreate("ai_body"),
                 "pixels-below-lines", StudioDpi::dp(4, wref),
                 "foreground", dark ? "#E2E8F0" : "#1E293B",
                 "wrap-mode", GTK_WRAP_WORD_CHAR, nullptr);
    g_object_set(getOrCreate("ai_bold"),
                 "weight", PANGO_WEIGHT_BOLD, nullptr);
    g_object_set(getOrCreate("ai_bullet"),
                 "weight", PANGO_WEIGHT_BOLD,
                 "foreground", dark ? "#7AA7FF" : "#295FCF", nullptr);
    g_object_set(getOrCreate("ai_heading"),
                 "weight", PANGO_WEIGHT_BOLD,
                 "scale", 1.06,
                 "pixels-above-lines", StudioDpi::dp(8, wref),
                 "pixels-below-lines", StudioDpi::dp(4, wref),
                 "foreground", dark ? "#F8FAFC" : "#0F172A", nullptr);
    g_object_set(getOrCreate("ai_code"),
                 "family", "Consolas",
                 "scale", 0.93,
                 "background", dark ? "#2C3546" : "#EDF2FA",
                 "foreground", dark ? "#BFD7FF" : "#1E40AF", nullptr);
    g_object_set(getOrCreate("ai_math_sym"),
                 "family", "Cambria Math", nullptr);
    g_object_set(getOrCreate("ai_code_block"),
                 "family", "Consolas",
                 "scale", 0.92,
                 "paragraph-background", dark ? "#262E3D" : "#F1F5FB",
                 "foreground", dark ? "#DBEAFE" : "#1E3A8A",
                 "left-margin", StudioDpi::dp(8, wref),
                 "right-margin", StudioDpi::dp(8, wref),
                 "pixels-above-lines", StudioDpi::dp(3, wref),
                 "pixels-below-lines", StudioDpi::dp(3, wref), nullptr);
    g_object_set(getOrCreate("ai_page_ref"),
                 "weight", PANGO_WEIGHT_BOLD,
                 "scale", 0.90,
                 "foreground", dark ? "#8AB4FF" : "#1D4ED8", nullptr);
    g_object_set(getOrCreate("ai_user_badge"),
                 "weight", PANGO_WEIGHT_BOLD,
                 "scale", 0.88,
                 "foreground", dark ? "#93C5FD" : "#1D4ED8",
                 "pixels-above-lines", StudioDpi::dp(6, wref),
                 "pixels-below-lines", StudioDpi::dp(2, wref), nullptr);
    g_object_set(getOrCreate("ai_user_text"),
                 "paragraph-background", dark ? "#252F42" : "#F1F6FE",
                 "foreground", dark ? "#E2E8F0" : "#1E293B",
                 "left-margin", StudioDpi::dp(8, wref),
                 "right-margin", StudioDpi::dp(8, wref),
                 "pixels-above-lines", StudioDpi::dp(4, wref),
                 "pixels-below-lines", StudioDpi::dp(5, wref), nullptr);
    g_object_set(getOrCreate("ai_assistant_badge"),
                 "weight", PANGO_WEIGHT_BOLD,
                 "scale", 0.86,
                 "foreground", dark ? "#94A3B8" : "#64748B",
                 "pixels-above-lines", StudioDpi::dp(7, wref),
                 "pixels-below-lines", StudioDpi::dp(3, wref), nullptr);
}

void AcademicTranslatePopover::refreshThemeColors() {
    ensureAiTextTags(this->aiTranscriptBuffer);
    ensureAiTextTags(this->dockedAiBuffer);
    if (this->aiTranscriptView) gtk_widget_queue_draw(this->aiTranscriptView);
    if (this->dockedAiView) gtk_widget_queue_draw(this->dockedAiView);
    if (this->aiVisionThumbArea) gtk_widget_queue_draw(this->aiVisionThumbArea);
    if (this->dockedAiVisionThumbArea) gtk_widget_queue_draw(this->dockedAiVisionThumbArea);
    if (this->btnPin) gtk_widget_queue_draw(this->btnPin);
}

void AcademicTranslatePopover::buildUi() {
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;

    this->card = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(6, refWin));
    gtk_widget_set_name(this->card, "academicTranslateCard");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->card), "translate-popover-card");

    // 1. Minimal single-row header (draggable) with [译 速查 | ✦ AI 助手] segmented switcher
    GtkWidget* dragHandle = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(dragHandle), FALSE);
    gtk_widget_add_events(dragHandle, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
    g_signal_connect(dragHandle, "button-press-event", G_CALLBACK(onDragPress), this);
    g_signal_connect(dragHandle, "motion-notify-event", G_CALLBACK(onDragMotion), this);
    g_signal_connect(dragHandle, "button-release-event", G_CALLBACK(onDragRelease), this);

    GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    this->headerRow = header;

    this->modeSegBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->modeSegBox), "panel-mode-seg");

    this->btnTabTranslate = gtk_toggle_button_new_with_label("译 速查");
    gtk_button_set_relief(GTK_BUTTON(this->btnTabTranslate), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnTabTranslate, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnTabTranslate), "panel-mode-seg-btn");
    g_signal_connect(this->btnTabTranslate, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->syncingUi) return;
                         if (!gtk_toggle_button_get_active(tb)) {
                             self->syncingUi = true;
                             gtk_toggle_button_set_active(tb, self->panelMode == PanelMode::Translate);
                             self->syncingUi = false;
                             return;
                         }
                         self->panelMode = PanelMode::Translate;
                         self->applyPanelModeUi();
                     }),
                     this);

    this->btnTabAi = gtk_toggle_button_new_with_label("✦ AI 助手");
    gtk_button_set_relief(GTK_BUTTON(this->btnTabAi), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnTabAi, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnTabAi), "panel-mode-seg-btn");
    g_signal_connect(this->btnTabAi, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->syncingUi) return;
                         if (!gtk_toggle_button_get_active(tb)) {
                             self->syncingUi = true;
                             gtk_toggle_button_set_active(tb, self->panelMode == PanelMode::AiAssistant);
                             self->syncingUi = false;
                             return;
                         }
                         self->panelMode = PanelMode::AiAssistant;
                         self->syncAiConfigUiFromSettings();
                         self->updateAiProviderChip();
                         std::string miss;
                         if (!self->hasUsableAiConfig(&miss)) {
                             self->aiConfigOpen = true;
                         }
                         self->applyPanelModeUi();
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(this->modeSegBox), this->btnTabTranslate, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->modeSegBox), this->btnTabAi, FALSE, FALSE, 0);

    this->headerTitleLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->headerTitleLabel), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->headerTitleLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->headerTitleLabel), "translate-head-title");

    this->btnModeChip = gtk_button_new_with_label("允许联网");
    gtk_button_set_relief(GTK_BUTTON(this->btnModeChip), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnModeChip, FALSE);
    gtk_widget_set_tooltip_text(this->btnModeChip, "点击切换：允许联网（保留原通道） ↔ 仅本地（词块释义/词库）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnModeChip), "translate-mode-chip");
    auto onModeChipClick = +[](GtkButton*, gpointer selfPtr) {
        auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
        if (!self->control || !self->control->getSettings()) return;
        Settings* s = self->control->getSettings();
        auto cfg = s->getTranslateConfig();
        const bool toOffline = (cfg.provider != "offline_local");
        if (toOffline) {
            if (!cfg.provider.empty() && cfg.provider != "offline_local") {
                cfg.lastOnlineProvider = cfg.provider;
            }
            cfg.provider = "offline_local";
        } else {
            cfg.provider = (!cfg.lastOnlineProvider.empty() && cfg.lastOnlineProvider != "offline_local")
                                   ? cfg.lastOnlineProvider
                                   : "smart_free";
        }
        if (cfg.domainGlossary.empty()) {
            cfg.domainGlossary = "all_science";
        }
        s->setTranslateConfig(cfg);
        self->syncModeAndTogglesFromSettings();
        if (!self->currentCleanedText.empty()) {
            self->executeCurrentTranslation(/*bypassCache=*/false, /*fetchOnlineDictExtra=*/false);
        } else {
            self->setSourceMeta(toOffline ? "当前通道：仅本地（词块释义 / 词库）" : "当前通道：允许联网");
        }
    };
    g_signal_connect(this->btnModeChip, "clicked", G_CALLBACK(onModeChipClick), this);

    this->btnAiProviderChip = gtk_button_new_with_label("✦ 配置 Key");
    gtk_button_set_relief(GTK_BUTTON(this->btnAiProviderChip), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnAiProviderChip, FALSE);
    gtk_widget_set_tooltip_text(this->btnAiProviderChip, "点击展开/收起 AI 模型与 API Key 配置");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnAiProviderChip), "ai-provider-chip");
    g_signal_connect(this->btnAiProviderChip, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->setAiConfigDrawerVisible(!self->aiConfigOpen);
                     }),
                     this);

    this->btnPin = gtk_toggle_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->btnPin), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnPin, FALSE);
    gtk_widget_set_tooltip_text(this->btnPin, "固定到左侧栏对照阅读");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnPin), "translate-mini-btn");
    GtkWidget* pinIco = gtk_drawing_area_new();
    gtk_widget_set_size_request(pinIco, 16, 16);
    g_signal_connect(
            pinIco, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
                auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                const double sc = std::min(ww, hh) / 24.0;
                const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();
                cairo_save(cr);
                cairo_translate(cr, (ww - 24.0 * sc) * 0.5, (hh - 24.0 * sc) * 0.5);
                cairo_scale(cr, sc, sc);
                if (self->pinnedRight) {
                    cairo_set_source_rgb(cr, dark ? 0x99 / 255.0 : 0x29 / 255.0,
                                         dark ? 0xBC / 255.0 : 0x5F / 255.0, dark ? 1.0 : 0xCF / 255.0);
                } else if (dark) {
                    cairo_set_source_rgb(cr, 0xCC / 255.0, 0xD5 / 255.0, 0xE3 / 255.0);
                } else {
                    cairo_set_source_rgb(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0);
                }
                cairo_set_line_width(cr, 1.8);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                cairo_move_to(cr, 13, 3);
                cairo_line_to(cr, 21, 11);
                cairo_move_to(cr, 14, 4);
                cairo_line_to(cr, 8, 9);
                cairo_line_to(cr, 4, 10);
                cairo_line_to(cr, 14, 20);
                cairo_line_to(cr, 15, 16);
                cairo_line_to(cr, 20, 10);
                cairo_move_to(cr, 9, 15);
                cairo_line_to(cr, 3, 21);
                cairo_stroke(cr);
                cairo_restore(cr);
                return FALSE;
            }),
            this);
    gtk_container_add(GTK_CONTAINER(this->btnPin), pinIco);
    g_signal_connect(this->btnPin, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->syncingUi) return;
                         self->setDockedMode(gtk_toggle_button_get_active(tb) != FALSE, true);
                     }),
                     this);

    GtkWidget* btnClose = gtk_button_new_with_label("×");
    gtk_button_set_relief(GTK_BUTTON(btnClose), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(btnClose, FALSE);
    gtk_widget_set_tooltip_text(btnClose, "关闭 (Esc)");
    gtk_style_context_add_class(gtk_widget_get_style_context(btnClose), "translate-close-btn");
    g_signal_connect(btnClose, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<AcademicTranslatePopover*>(selfPtr)->hide();
                     }),
                     this);

    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(header), this->modeSegBox, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), spacer, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnModeChip, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnAiProviderChip, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnPin, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), btnClose, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(dragHandle), header);
    gtk_box_pack_start(GTK_BOX(this->card), dragHandle, FALSE, FALSE, 0);

    // Subtle word/status title row (only shown when non-empty in Translate mode)
    gtk_widget_set_no_show_all(this->headerTitleLabel, TRUE);
    gtk_widget_hide(this->headerTitleLabel);
    gtk_box_pack_start(GTK_BOX(this->card), this->headerTitleLabel, FALSE, FALSE, 0);

    // =========================================================================
    // TRANSLATE PAGE BODY
    // =========================================================================
    this->translateBodyBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(6, refWin));

    this->sourceMetaLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->sourceMetaLabel), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->sourceMetaLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->sourceMetaLabel), "translate-source-meta");
    gtk_widget_set_no_show_all(this->sourceMetaLabel, TRUE);
    gtk_widget_hide(this->sourceMetaLabel);
    gtk_box_pack_start(GTK_BOX(this->translateBodyBox), this->sourceMetaLabel, FALSE, FALSE, 0);

    this->selectionActionBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->selectionActionBox), "translate-sel-action-bar");

    this->btnSelHighlight = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->btnSelHighlight), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnSelHighlight, FALSE);
    gtk_widget_set_tooltip_text(this->btnSelHighlight, "高亮选中文字（右键更换高亮颜色）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnSelHighlight), "translate-sel-btn");
    GtkWidget* hlInner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    this->selHlDot = gtk_drawing_area_new();
    const int dotSz = StudioDpi::dp(10, refWin);
    gtk_widget_set_size_request(this->selHlDot, dotSz, dotSz);
    gtk_widget_set_valign(this->selHlDot, GTK_ALIGN_CENTER);
    g_signal_connect(
            this->selHlDot, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
                auto* self = static_cast<AcademicTranslatePopover*>(p);
                uint32_t argb = 0xFFFFDC33U;
                if (self && self->control && self->control->getSettings()) {
                    argb = self->control->getSettings()->getPdfTextMarkupColor();
                }
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                cairo_arc(cr, ww * 0.5, hh * 0.5, std::min(ww, hh) * 0.44, 0.0, 2.0 * M_PI);
                cairo_set_source_rgb(cr, ((argb >> 16) & 0xFFU) / 255.0, ((argb >> 8) & 0xFFU) / 255.0,
                                     (argb & 0xFFU) / 255.0);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0.1, 0.14, 0.22, 0.28);
                cairo_set_line_width(cr, 1.0);
                cairo_stroke(cr);
                return FALSE;
            }),
            this);
    gtk_box_pack_start(GTK_BOX(hlInner), this->selHlDot, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hlInner), gtk_label_new("高亮"), FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(this->btnSelHighlight), hlInner);
    g_signal_connect(this->btnSelHighlight, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->mainWindow && self->mainWindow->getPdfToolbox() &&
                             self->mainWindow->getPdfToolbox()->applySelectionMarkup(PdfMarkupKind::Highlight)) {
                             self->setSourceMeta("已添加高亮");
                             gtk_widget_hide(self->selectionActionBox);
                             self->updateOverlayPlacement();
                         }
                     }),
                     this);
    gtk_widget_add_events(this->btnSelHighlight, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(this->btnSelHighlight, "button-press-event",
                     G_CALLBACK(+[](GtkWidget* w, GdkEventButton* ev, gpointer selfPtr) -> gboolean {
                         if (!ev || ev->button != 3) return FALSE;
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->mainWindow && self->mainWindow->getPdfToolbox()) {
                             self->mainWindow->getPdfToolbox()->openHighlightColorMenu(
                                     w, reinterpret_cast<const GdkEvent*>(ev));
                             if (self->selHlDot) gtk_widget_queue_draw(self->selHlDot);
                             return TRUE;
                         }
                         return FALSE;
                     }),
                     this);

    this->btnSelUnderline = gtk_button_new_with_label("下划线");
    gtk_button_set_relief(GTK_BUTTON(this->btnSelUnderline), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnSelUnderline, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnSelUnderline), "translate-sel-btn");
    g_signal_connect(this->btnSelUnderline, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->mainWindow && self->mainWindow->getPdfToolbox() &&
                             self->mainWindow->getPdfToolbox()->applySelectionMarkup(PdfMarkupKind::Underline)) {
                             self->setSourceMeta("已添加下划线");
                             gtk_widget_hide(self->selectionActionBox);
                             self->updateOverlayPlacement();
                         }
                     }),
                     this);

    this->btnSelCopy = gtk_button_new_with_label("复制原文");
    gtk_button_set_relief(GTK_BUTTON(this->btnSelCopy), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnSelCopy, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnSelCopy), "translate-sel-btn");
    g_signal_connect(this->btnSelCopy, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         const std::string src =
                                 !self->currentRawText.empty() ? self->currentRawText : self->currentCleanedText;
                         if (!src.empty()) {
                             gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), src.c_str(),
                                                    static_cast<gint>(src.size()));
                             self->setSourceMeta("已复制原文");
                         }
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(this->selectionActionBox), this->btnSelHighlight, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->selectionActionBox), this->btnSelUnderline, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->selectionActionBox), this->btnSelCopy, FALSE, FALSE, 0);
    gtk_widget_show_all(this->selectionActionBox);
    gtk_widget_set_no_show_all(this->selectionActionBox, TRUE);
    gtk_widget_hide(this->selectionActionBox);
    gtk_box_pack_start(GTK_BOX(this->translateBodyBox), this->selectionActionBox, FALSE, FALSE, 0);

    // Quick lookup box
    this->lookupBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(5, refWin));
    this->lookupEntry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->lookupEntry), "输入单词、物理/医学术语或句子回车即译…");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->lookupEntry), "translate-cfg-entry");
    g_signal_connect(this->lookupEntry, "activate",
                     G_CALLBACK(+[](GtkEntry* entry, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->lookupDebounceId != 0) {
                             g_source_remove(self->lookupDebounceId);
                             self->lookupDebounceId = 0;
                         }
                         const char* raw = gtk_entry_get_text(entry);
                         if (!raw || !*raw) return;
                         self->currentRawText = raw;
                         auto cleaned = AcademicTranslate::cleanAcademicText(raw);
                         self->currentCleanedText = cleaned.cleanedText;
                         self->currentGranularity = cleaned.granularity;
                         self->executeCurrentTranslation();
                     }),
                     this);
    g_signal_connect(this->lookupEntry, "changed",
                     G_CALLBACK(+[](GtkEditable* ed, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->syncingUi || !self->visible) return;
                         if (self->lookupDebounceId != 0) {
                             g_source_remove(self->lookupDebounceId);
                             self->lookupDebounceId = 0;
                         }
                         const char* raw = gtk_entry_get_text(GTK_ENTRY(ed));
                         if (!raw || !*raw) {
                             self->engine.cancel();
                             self->currentCleanedText.clear();
                             self->currentRawText.clear();
                             self->setResultText("");
                             gtk_widget_hide(self->resultScroll);
                             gtk_widget_hide(self->footerBox);
                             self->setHeaderBadge("", false, false);
                             self->updateOverlayPlacement();
                             return;
                         }
                         self->lookupDebounceId = g_timeout_add(
                                 360,
                                 +[](gpointer sp) -> gboolean {
                                     auto* s = static_cast<AcademicTranslatePopover*>(sp);
                                     s->lookupDebounceId = 0;
                                     if (!s->visible || !s->lookupEntry) return G_SOURCE_REMOVE;
                                     const char* curRaw = gtk_entry_get_text(GTK_ENTRY(s->lookupEntry));
                                     if (!curRaw || !*curRaw) return G_SOURCE_REMOVE;
                                     auto cleaned = AcademicTranslate::cleanAcademicText(curRaw);
                                     if (!cleaned.cleanedText.empty()) {
                                         s->currentRawText = curRaw;
                                         s->currentCleanedText = cleaned.cleanedText;
                                         s->currentGranularity = cleaned.granularity;
                                         s->executeCurrentTranslation();
                                     }
                                     return G_SOURCE_REMOVE;
                                 },
                                 self);
                     }),
                     this);

    this->chkAutoTranslate = gtk_check_button_new_with_label("阅读模式下划词松手即翻");
    gtk_widget_set_can_focus(this->chkAutoTranslate, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->chkAutoTranslate), "translate-privacy-chk");
    g_signal_connect(this->chkAutoTranslate, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->syncingUi || !self->control || !self->control->getSettings()) return;
                         auto cfg = self->control->getSettings()->getTranslateConfig();
                         cfg.autoTranslateOnSelect = gtk_toggle_button_get_active(tb) != FALSE;
                         self->control->getSettings()->setTranslateConfig(cfg);
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(this->lookupBox), this->lookupEntry, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->lookupBox), this->chkAutoTranslate, FALSE, FALSE, 0);
    gtk_widget_show_all(this->lookupBox);
    gtk_widget_set_no_show_all(this->lookupBox, TRUE);
    gtk_widget_hide(this->lookupBox);
    gtk_box_pack_start(GTK_BOX(this->translateBodyBox), this->lookupBox, FALSE, FALSE, 0);

    this->resultScroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->resultScroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(this->resultScroll), StudioDpi::dp(220, refWin));
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(this->resultScroll), TRUE);

    this->resultTextView = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(this->resultTextView), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(this->resultTextView), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(this->resultTextView), FALSE);
    gtk_text_view_set_pixels_above_lines(GTK_TEXT_VIEW(this->resultTextView), StudioDpi::dp(2, refWin));
    gtk_text_view_set_pixels_below_lines(GTK_TEXT_VIEW(this->resultTextView), StudioDpi::dp(2, refWin));
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(this->resultTextView), StudioDpi::dp(2, refWin));
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(this->resultTextView), StudioDpi::dp(4, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->resultTextView), "translate-result-view");
    this->resultBuffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(this->resultTextView));
    gtk_container_add(GTK_CONTAINER(this->resultScroll), this->resultTextView);
    gtk_box_pack_start(GTK_BOX(this->translateBodyBox), this->resultScroll, TRUE, TRUE, 0);

    this->footerBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    gtk_widget_set_margin_top(this->footerBox, StudioDpi::dp(2, refWin));

    this->btnCopy = gtk_button_new_with_label("复制");
    gtk_button_set_relief(GTK_BUTTON(this->btnCopy), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnCopy, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnCopy), "translate-footer-btn");
    g_signal_connect(this->btnCopy, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (!self->currentResultText.empty()) {
                             gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                                                    self->currentResultText.c_str(),
                                                    static_cast<gint>(self->currentResultText.size()));
                             self->setHeaderBadge("已复制", false, true);
                         }
                     }),
                     this);

    this->btnPinTerm = gtk_button_new_with_label("固定术语");
    gtk_button_set_relief(GTK_BUTTON(this->btnPinTerm), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnPinTerm, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnPinTerm), "translate-footer-btn");
    auto onPinTermClicked = +[](GtkButton* btn, gpointer selfPtr) {
        auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
        if (self->currentCleanedText.empty() || !self->control || !self->control->getSettings()) return;
        const std::string cleanTerm =
                AcademicTranslate::LocalAcademicStore::stripOuterPunct(self->currentCleanedText);
        if (cleanTerm.empty()) return;
        const std::string prefill =
                AcademicTranslate::LocalAcademicStore::instance().extractCleanTermMeaning(
                        cleanTerm, "all_science", self->currentResultText);
        GtkWidget* wref = self->mainWindow ? self->mainWindow->getWindow() : nullptr;
        GtkWidget* pop = gtk_popover_new(GTK_WIDGET(btn));
        gtk_popover_set_position(GTK_POPOVER(pop), GTK_POS_TOP);
        gtk_style_context_add_class(gtk_widget_get_style_context(pop), "highlighter-opacity-popover");
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(5, wref));
        gtk_widget_set_size_request(box, StudioDpi::dp(186, wref), -1);
        gtk_container_set_border_width(GTK_CONTAINER(box), StudioDpi::dp(8, wref));
        GtkWidget* lbl = gtk_label_new(("固定术语：" + cleanTerm).c_str());
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        GtkWidget* entry = gtk_entry_new();
        gtk_entry_set_text(GTK_ENTRY(entry), prefill.c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(entry), "translate-cfg-entry");
        GtkWidget* btnOk = gtk_button_new_with_label("保存");
        gtk_style_context_add_class(gtk_widget_get_style_context(btnOk), "translate-primary-btn");
        struct PinCtx {
            AcademicTranslatePopover* self;
            GtkWidget* pop;
            GtkWidget* entry;
            std::string term;
        };
        auto* pctx = new PinCtx{self, pop, entry, cleanTerm};
        auto doSavePin = +[](GtkWidget*, gpointer cp) {
            auto* c = static_cast<PinCtx*>(cp);
            const std::string zh = gtk_entry_get_text(GTK_ENTRY(c->entry));
            if (zh.empty()) return;
            const std::string docKey = AcademicTranslate::DocumentContextExtractor::computeDocKey(
                    c->self->control->getDocument());
            AcademicTranslate::DocumentContextExtractor::instance().pinTerm(docKey, c->term, zh);
            AcademicTranslate::LocalAcademicStore::instance().pinPersistentTerm("all_science", c->term, zh);
            c->self->setHeaderBadge("已固定：" + zh, false, true);
            gtk_popover_popdown(GTK_POPOVER(c->pop));
        };
        auto freePinCtx = +[](GtkWidget*, gpointer cp) { delete static_cast<PinCtx*>(cp); };
        g_signal_connect(btnOk, "clicked", G_CALLBACK(doSavePin), pctx);
        g_signal_connect(entry, "activate", G_CALLBACK(doSavePin), pctx);
        g_signal_connect(pop, "destroy", G_CALLBACK(freePinCtx), pctx);
        gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), btnOk, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(pop), box);
        gtk_widget_show_all(pop);
        gtk_popover_popup(GTK_POPOVER(pop));
        gtk_widget_grab_focus(entry);
    };
    g_signal_connect(this->btnPinTerm, "clicked", G_CALLBACK(onPinTermClicked), this);

    this->btnMoreOnlineDict = gtk_button_new_with_label("网络释义");
    gtk_button_set_relief(GTK_BUTTON(this->btnMoreOnlineDict), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnMoreOnlineDict, FALSE);
    gtk_widget_set_no_show_all(this->btnMoreOnlineDict, TRUE);
    gtk_widget_hide(this->btnMoreOnlineDict);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnMoreOnlineDict), "translate-footer-btn");
    g_signal_connect(this->btnMoreOnlineDict, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         gtk_widget_hide(self->btnMoreOnlineDict);
                         self->executeCurrentTranslation(true, true);
                     }),
                     this);

    this->btnAskAiFromTranslate = gtk_button_new_with_label("✦ 深入问 AI");
    gtk_button_set_relief(GTK_BUTTON(this->btnAskAiFromTranslate), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnAskAiFromTranslate, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnAskAiFromTranslate), "ai-link-btn");
    g_signal_connect(this->btnAskAiFromTranslate, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         const std::string text = !self->currentRawText.empty() ? self->currentRawText : self->currentCleanedText;
                         if (!text.empty()) {
                             self->showAiForSelection(self->currentPageIdx, self->currentPdfPageNr, text,
                                                      self->currentAnchorRect, self->anchorWidgetX, self->anchorWidgetY,
                                                      true);
                         } else {
                             self->showAiHome();
                         }
                     }),
                     this);

    this->btnSaveNote = gtk_button_new_with_label("存为便签");
    gtk_widget_set_can_focus(this->btnSaveNote, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnSaveNote), "translate-primary-btn");
    g_signal_connect(this->btnSaveNote, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         self->saveTextToStickyNote(self->currentResultText, self->currentCleanedText, "添加译注便签",
                                                    true);
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(this->footerBox), this->btnCopy, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->footerBox), this->btnPinTerm, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->footerBox), this->btnMoreOnlineDict, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->footerBox), this->btnAskAiFromTranslate, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(this->footerBox), this->btnSaveNote, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->translateBodyBox), this->footerBox, FALSE, FALSE, 0);

    gtk_widget_show_all(this->translateBodyBox);
    gtk_widget_set_no_show_all(this->resultScroll, TRUE);
    gtk_widget_set_no_show_all(this->footerBox, TRUE);
    gtk_box_pack_start(GTK_BOX(this->card), this->translateBodyBox, TRUE, TRUE, 0);

    // =========================================================================
    // AI ASSISTANT PAGE BODY
    // =========================================================================
    buildAiUi(refWin);
    gtk_box_pack_start(GTK_BOX(this->card), this->aiBodyBox, TRUE, TRUE, 0);

    gtk_widget_show_all(this->card);
    gtk_widget_set_no_show_all(this->card, TRUE);
    gtk_widget_hide(this->card);
    gtk_overlay_add_overlay(this->overlay, this->card);
    gtk_overlay_set_overlay_pass_through(this->overlay, this->card, FALSE);
    g_signal_connect(this->overlay, "get-child-position", G_CALLBACK(onOverlayPosition), this);

    buildDockedPanel();
    syncModeAndTogglesFromSettings();
    syncAiConfigUiFromSettings();
    updateAiProviderChip();
    applyPanelModeUi();
}

void AcademicTranslatePopover::buildAiUi(GtkWidget* refWin) {
    this->aiBodyBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(7, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiBodyBox), "ai-body-box");

    // 1. Inline collapsible API configuration drawer
    this->aiConfigBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(6, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiConfigBox), "ai-config-drawer");

    GtkWidget* cfgTitle = gtk_label_new("云端大模型 API 配置（纯 HTTP，轻薄本零负担）");
    gtk_label_set_xalign(GTK_LABEL(cfgTitle), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(cfgTitle), "ai-cfg-title");
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), cfgTitle, FALSE, FALSE, 0);

    GtkWidget* provRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6, refWin));
    GtkWidget* provLbl = gtk_label_new("服务商");
    gtk_style_context_add_class(gtk_widget_get_style_context(provLbl), "ai-cfg-lbl");
    this->aiProviderCombo = gtk_combo_box_text_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiProviderCombo), "ai-provider-combo");
    for (const auto& p: AcademicTranslate::getAiProviderPresets()) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(this->aiProviderCombo), p.id, p.displayName);
    }
    g_signal_connect(this->aiProviderCombo, "changed",
                     G_CALLBACK(+[](GtkComboBox* cb, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->syncingUi) return;
                         const char* id = gtk_combo_box_get_active_id(cb);
                         if (!id) return;
                         const auto& p = AcademicTranslate::findAiProviderPreset(id);
                         gtk_entry_set_placeholder_text(GTK_ENTRY(self->aiBaseEntry), p.defaultBaseUrl);
                         gtk_entry_set_placeholder_text(GTK_ENTRY(self->aiTextModelEntry), p.defaultTextModel);
                         gtk_entry_set_placeholder_text(
                                 GTK_ENTRY(self->aiVisionModelEntry),
                                 p.supportsVision ? p.defaultVisionModel : "此预设仅支持纯文本");
                         gtk_widget_set_sensitive(self->aiKeyEntry, p.requiresKey || std::string(p.id) == "custom_openai");
                         gtk_widget_set_sensitive(self->aiKeyToggleBtn,
                                                  p.requiresKey || std::string(p.id) == "custom_openai");
                         if (!p.requiresKey && std::string(p.id) == "ollama") {
                             gtk_label_set_text(GTK_LABEL(self->aiKeyHintLabel),
                                                "本地 Ollama 端口免填 Key，需本机已启动 Ollama 服务。");
                             gtk_widget_show(self->aiKeyHintLabel);
                         } else if (!p.supportsVision) {
                             gtk_label_set_text(GTK_LABEL(self->aiKeyHintLabel),
                                                "提示：DeepSeek 官方接口暂不支持看图；框选公式建议选硅基流动。");
                             gtk_widget_show(self->aiKeyHintLabel);
                         } else {
                             gtk_label_set_text(GTK_LABEL(self->aiKeyHintLabel),
                                                "密钥采用 Windows DPAPI 本机加密保存，绝不明文落盘。");
                             gtk_widget_show(self->aiKeyHintLabel);
                         }
                         if (std::string(p.id) == "custom_openai") {
                             self->aiAdvancedOpen = true;
                             gtk_widget_show(self->aiAdvancedBox);
                         }
                         if (self->aiTestStatusLabel) {
                             gtk_label_set_text(GTK_LABEL(self->aiTestStatusLabel), "");
                             gtk_widget_hide(self->aiTestStatusLabel);
                         }
                         self->updateOverlayPlacement();
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(provRow), provLbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(provRow), this->aiProviderCombo, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), provRow, FALSE, FALSE, 0);

    this->aiKeyRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    GtkWidget* keyLbl = gtk_label_new("API Key");
    gtk_style_context_add_class(gtk_widget_get_style_context(keyLbl), "ai-cfg-lbl");
    this->aiKeyEntry = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(this->aiKeyEntry), FALSE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->aiKeyEntry), "粘贴 sk-... 密钥");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiKeyEntry), "translate-cfg-entry");
    g_signal_connect(this->aiKeyEntry, "changed",
                     G_CALLBACK(+[](GtkEditable*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->syncingUi) return;
                         if (self->aiTestStatusLabel) {
                             gtk_label_set_text(GTK_LABEL(self->aiTestStatusLabel), "");
                             gtk_widget_hide(self->aiTestStatusLabel);
                         }
                     }),
                     this);
    this->aiKeyToggleBtn = gtk_button_new_with_label("显示");
    gtk_button_set_relief(GTK_BUTTON(this->aiKeyToggleBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiKeyToggleBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiKeyToggleBtn), "ai-chip-btn");
    g_signal_connect(this->aiKeyToggleBtn, "clicked",
                     G_CALLBACK(+[](GtkButton* b, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->aiKeyVisible = !self->aiKeyVisible;
                         gtk_entry_set_visibility(GTK_ENTRY(self->aiKeyEntry), self->aiKeyVisible);
                         gtk_button_set_label(b, self->aiKeyVisible ? "隐藏" : "显示");
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(this->aiKeyRow), keyLbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiKeyRow), this->aiKeyEntry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiKeyRow), this->aiKeyToggleBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), this->aiKeyRow, FALSE, FALSE, 0);

    this->aiKeyHintLabel = gtk_label_new("密钥采用 Windows DPAPI 本机加密保存，绝不明文落盘。");
    gtk_label_set_xalign(GTK_LABEL(this->aiKeyHintLabel), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->aiKeyHintLabel), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiKeyHintLabel), "ai-cfg-hint");
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), this->aiKeyHintLabel, FALSE, FALSE, 0);

    this->aiAdvancedToggleBtn = gtk_button_new_with_label("高级参数（地址 / 双模型覆盖）▾");
    gtk_button_set_relief(GTK_BUTTON(this->aiAdvancedToggleBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiAdvancedToggleBtn, FALSE);
    gtk_widget_set_halign(this->aiAdvancedToggleBtn, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiAdvancedToggleBtn), "ai-adv-toggle");
    g_signal_connect(this->aiAdvancedToggleBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->aiAdvancedOpen = !self->aiAdvancedOpen;
                         gtk_widget_set_visible(self->aiAdvancedBox, self->aiAdvancedOpen);
                         self->updateOverlayPlacement();
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), this->aiAdvancedToggleBtn, FALSE, FALSE, 0);

    this->aiAdvancedBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(4, refWin));
    auto makeAdvRow = [&](const char* lblText, GtkWidget*& entryOut, const char* placeholder) {
        GtkWidget* r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
        GtkWidget* l = gtk_label_new(lblText);
        gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
        gtk_widget_set_size_request(l, StudioDpi::dp(58, refWin), -1);
        gtk_style_context_add_class(gtk_widget_get_style_context(l), "ai-cfg-lbl");
        entryOut = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(entryOut), placeholder);
        gtk_style_context_add_class(gtk_widget_get_style_context(entryOut), "translate-cfg-entry");
        gtk_box_pack_start(GTK_BOX(r), l, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(r), entryOut, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(this->aiAdvancedBox), r, FALSE, FALSE, 0);
    };
    makeAdvRow("API 地址", this->aiBaseEntry, "留空使用预设默认地址");
    makeAdvRow("文本模型", this->aiTextModelEntry, "留空使用预设默认文本模型");
    makeAdvRow("视觉模型", this->aiVisionModelEntry, "留空使用预设默认视觉模型");
    gtk_widget_show_all(this->aiAdvancedBox);
    gtk_widget_set_no_show_all(this->aiAdvancedBox, TRUE);
    gtk_widget_hide(this->aiAdvancedBox);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), this->aiAdvancedBox, FALSE, FALSE, 0);

    GtkWidget* cfgActRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6, refWin));
    this->aiTestBtn = gtk_button_new_with_label("测试连接");
    gtk_button_set_relief(GTK_BUTTON(this->aiTestBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiTestBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiTestBtn), "ai-chip-btn");
    g_signal_connect(this->aiTestBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->testAiConnectionNow();
                     }),
                     this);

    this->aiTestStatusLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->aiTestStatusLabel), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->aiTestStatusLabel), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(this->aiTestStatusLabel), PANGO_WRAP_WORD_CHAR);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiTestStatusLabel), "ai-test-status");

    this->aiSaveCfgBtn = gtk_button_new_with_label("保存配置");
    gtk_widget_set_can_focus(this->aiSaveCfgBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiSaveCfgBtn), "translate-primary-btn");
    g_signal_connect(this->aiSaveCfgBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->saveAiConfigFromUi();
                         std::string miss;
                         if (self->hasUsableAiConfig(&miss)) {
                             self->setAiConfigDrawerVisible(false);
                             self->aiStatusText = "配置已加密保存";
                             if (self->aiStatusLabel) {
                                 gtk_label_set_text(GTK_LABEL(self->aiStatusLabel), self->aiStatusText.c_str());
                                 gtk_widget_show(self->aiStatusLabel);
                             }
                         } else if (self->aiTestStatusLabel) {
                             gtk_label_set_text(GTK_LABEL(self->aiTestStatusLabel), miss.c_str());
                             gtk_widget_show(self->aiTestStatusLabel);
                         }
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(cfgActRow), this->aiTestBtn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(cfgActRow), this->aiSaveCfgBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), cfgActRow, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiConfigBox), this->aiTestStatusLabel, FALSE, FALSE, 0);

    gtk_widget_show_all(this->aiConfigBox);
    gtk_widget_set_no_show_all(this->aiTestStatusLabel, TRUE);
    gtk_widget_hide(this->aiTestStatusLabel);
    gtk_widget_set_no_show_all(this->aiConfigBox, TRUE);
    gtk_widget_hide(this->aiConfigBox);
    gtk_box_pack_start(GTK_BOX(this->aiBodyBox), this->aiConfigBox, FALSE, FALSE, 0);

    // 2. Context card (home action chips / selection quote + chips / vision thumbnail + chips)
    this->aiContextBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(5, refWin));

    auto makeChip = [&](const char* label, bool primary, GCallback cb, gpointer data) -> GtkWidget* {
        GtkWidget* b = gtk_button_new_with_label(label);
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), primary ? "ai-chip-primary" : "ai-chip-btn");
        g_signal_connect(b, "clicked", cb, data);
        return b;
    };

    // 2a. Home chips
    this->aiHomeChipsBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    gtk_box_pack_start(
            GTK_BOX(this->aiHomeChipsBox),
            makeChip("全文导读", true,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->triggerAiDocSummary();
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiHomeChipsBox),
            makeChip("本页精讲", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->triggerAiPageSummary();
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiHomeChipsBox),
            makeChip("框选提问", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->mainWindow) {
                             self->hide();
                             self->mainWindow->startAiRegionCaptureMode();
                         }
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_widget_show_all(this->aiHomeChipsBox);
    gtk_widget_set_no_show_all(this->aiHomeChipsBox, TRUE);
    gtk_box_pack_start(GTK_BOX(this->aiContextBox), this->aiHomeChipsBox, FALSE, FALSE, 0);

    // 2b. Selection quote strip + quick chips
    this->aiSelQuoteBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(4, refWin));
    this->aiSelQuoteLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->aiSelQuoteLabel), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->aiSelQuoteLabel), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(this->aiSelQuoteLabel), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_lines(GTK_LABEL(this->aiSelQuoteLabel), 2);
    gtk_label_set_ellipsize(GTK_LABEL(this->aiSelQuoteLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiSelQuoteLabel), "ai-quote-strip");
    gtk_box_pack_start(GTK_BOX(this->aiSelQuoteBox), this->aiSelQuoteLabel, FALSE, FALSE, 0);

    this->aiSelChipsBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    gtk_box_pack_start(
            GTK_BOX(this->aiSelChipsBox),
            makeChip("讲通俗点", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->sendAiUserPrompt("请用通俗直白的大白话解释这段话的核心意思，去掉晦涩表述。",
                                                AcademicTranslate::AiTaskKind::SelectionExplain);
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiSelChipsBox),
            makeChip("∑ 推导逻辑", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->sendAiUserPrompt("请补充这段内容省略的推导步骤或内在逻辑链条。",
                                                AcademicTranslate::AiTaskKind::SelectionExplain);
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiSelChipsBox),
            makeChip("举个例子", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->sendAiUserPrompt("请举一个具体好懂的实例来说明这个概念或结论。",
                                                AcademicTranslate::AiTaskKind::SelectionExplain);
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiSelQuoteBox), this->aiSelChipsBox, FALSE, FALSE, 0);
    gtk_widget_show_all(this->aiSelQuoteBox);
    gtk_widget_set_no_show_all(this->aiSelQuoteBox, TRUE);
    gtk_widget_hide(this->aiSelQuoteBox);
    gtk_box_pack_start(GTK_BOX(this->aiContextBox), this->aiSelQuoteBox, FALSE, FALSE, 0);

    // 2c. Vision thumbnail preview + action chips
    this->aiVisionPreviewBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(5, refWin));
    GtkWidget* thumbOverlay = gtk_overlay_new();
    GtkWidget* thumbWrap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(thumbWrap), "ai-thumb-card");
    this->aiVisionThumbArea = gtk_drawing_area_new();
    gtk_widget_set_size_request(this->aiVisionThumbArea, StudioDpi::dp(150, refWin), StudioDpi::dp(88, refWin));
    gtk_widget_set_hexpand(this->aiVisionThumbArea, TRUE);
    g_signal_connect(
            this->aiVisionThumbArea, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer sp) -> gboolean {
                auto* self = static_cast<AcademicTranslatePopover*>(sp);
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                if (!self->aiThumbPixbuf) return FALSE;
                const int pw = gdk_pixbuf_get_width(self->aiThumbPixbuf);
                const int ph = gdk_pixbuf_get_height(self->aiThumbPixbuf);
                if (pw <= 0 || ph <= 0) return FALSE;
                const double sc = std::min((ww - 6.0) / pw, (hh - 6.0) / ph);
                const double dw = pw * sc;
                const double dh = ph * sc;
                const double dx = (ww - dw) * 0.5;
                const double dy = (hh - dh) * 0.5;
                cairo_save(cr);
                drawRoundedRectPath(cr, dx, dy, dw, dh, 6.0);
                cairo_clip(cr);
                cairo_translate(cr, dx, dy);
                cairo_scale(cr, sc, sc);
                gdk_cairo_set_source_pixbuf(cr, self->aiThumbPixbuf, 0.0, 0.0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                cairo_paint(cr);
                cairo_restore(cr);
                drawRoundedRectPath(cr, dx, dy, dw, dh, 6.0);
                cairo_set_source_rgba(cr, 0.16, 0.27, 0.45, 0.16);
                cairo_set_line_width(cr, 1.0);
                cairo_stroke(cr);
                return FALSE;
            }),
            this);
    gtk_box_pack_start(GTK_BOX(thumbWrap), this->aiVisionThumbArea, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(thumbOverlay), thumbWrap);
    GtkWidget* recaptureBtn = makeChip("↻ 重框", false,
                                       G_CALLBACK(+[](GtkButton*, gpointer sp) {
                                           auto* self = static_cast<AcademicTranslatePopover*>(sp);
                                           if (self->mainWindow) {
                                               self->hide();
                                               self->mainWindow->startAiRegionCaptureMode();
                                           }
                                       }),
                                       this);
    gtk_widget_set_halign(recaptureBtn, GTK_ALIGN_END);
    gtk_widget_set_valign(recaptureBtn, GTK_ALIGN_START);
    gtk_widget_set_margin_top(recaptureBtn, StudioDpi::dp(6, refWin));
    gtk_widget_set_margin_end(recaptureBtn, StudioDpi::dp(6, refWin));
    gtk_overlay_add_overlay(GTK_OVERLAY(thumbOverlay), recaptureBtn);
    gtk_box_pack_start(GTK_BOX(this->aiVisionPreviewBox), thumbOverlay, FALSE, FALSE, 0);

    this->aiVisionChipsBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    gtk_box_pack_start(
            GTK_BOX(this->aiVisionChipsBox),
            makeChip("∑ 解析公式", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->sendAiUserPrompt("请清晰解析截图中的公式或图表，说明各项含义与核心结论。",
                                                AcademicTranslate::AiTaskKind::VisionAsk, self->aiPendingImageB64,
                                                "解析截图中的公式与图表");
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiVisionChipsBox),
            makeChip("检查手写", true,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->sendAiUserPrompt(
                                 "请结合原题检查截图中的手写演算步骤：如果有错请直接指出哪一行出错、原因以及正确解法；若全对请给出肯定与简要复核。",
                                 AcademicTranslate::AiTaskKind::VisionAsk, self->aiPendingImageB64,
                                 "结合原题检查手写演算步骤");
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(
            GTK_BOX(this->aiVisionChipsBox),
            makeChip("提取 LaTeX", false,
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->sendAiUserPrompt("请把截图里的公式或文字准确识别并输出为干净的 LaTeX 源码（用 $$ 包裹公式块）。",
                                                AcademicTranslate::AiTaskKind::VisionAsk, self->aiPendingImageB64,
                                                "识别并提取 LaTeX 源码");
                     }),
                     this),
            TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiVisionPreviewBox), this->aiVisionChipsBox, FALSE, FALSE, 0);
    gtk_widget_show_all(this->aiVisionPreviewBox);
    gtk_widget_set_no_show_all(this->aiVisionPreviewBox, TRUE);
    gtk_widget_hide(this->aiVisionPreviewBox);
    gtk_box_pack_start(GTK_BOX(this->aiContextBox), this->aiVisionPreviewBox, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(this->aiBodyBox), this->aiContextBox, FALSE, FALSE, 0);

    // 3. Status line (model / streaming state)
    this->aiStatusLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->aiStatusLabel), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->aiStatusLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiStatusLabel), "translate-source-meta");
    gtk_widget_set_no_show_all(this->aiStatusLabel, TRUE);
    gtk_widget_hide(this->aiStatusLabel);
    gtk_box_pack_start(GTK_BOX(this->aiBodyBox), this->aiStatusLabel, FALSE, FALSE, 0);

    // 4. Rich formatted multi-turn transcript
    this->aiTranscriptScroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll),
                                               StudioDpi::dp(400, refWin));
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(this->aiTranscriptScroll), TRUE);

    this->aiTranscriptView = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(this->aiTranscriptView), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(this->aiTranscriptView), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(this->aiTranscriptView), FALSE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(this->aiTranscriptView), StudioDpi::dp(2, refWin));
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(this->aiTranscriptView), StudioDpi::dp(4, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiTranscriptView), "ai-transcript-view");
    this->aiTranscriptBuffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(this->aiTranscriptView));
    ensureAiTextTags(this->aiTranscriptBuffer);
    gtk_container_add(GTK_CONTAINER(this->aiTranscriptScroll), this->aiTranscriptView);
    gtk_box_pack_start(GTK_BOX(this->aiBodyBox), this->aiTranscriptScroll, TRUE, TRUE, 0);

    // 5. Clickable [↗ P.x] jump chip row
    this->aiPageJumpBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiPageJumpBox), "ai-page-jump-row");
    gtk_widget_set_no_show_all(this->aiPageJumpBox, TRUE);
    gtk_widget_hide(this->aiPageJumpBox);
    gtk_box_pack_start(GTK_BOX(this->aiBodyBox), this->aiPageJumpBox, FALSE, FALSE, 0);

    // 6. Follow-up input bar + Send / Stop button
    this->aiInputRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    this->aiPromptEntry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->aiPromptEntry), "输入追问，回车发送");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiPromptEntry), "ai-prompt-entry");
    g_signal_connect(this->aiPromptEntry, "activate",
                     G_CALLBACK(+[](GtkEntry* e, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->aiStreaming) return;
                         const char* raw = gtk_entry_get_text(e);
                         if (!raw || !*raw) return;
                         const std::string q = raw;
                         gtk_entry_set_text(e, "");
                         self->sendAiUserPrompt(q, !self->aiPendingImageB64.empty()
                                                           ? AcademicTranslate::AiTaskKind::VisionAsk
                                                           : AcademicTranslate::AiTaskKind::FreeChat,
                                                self->aiPendingImageB64);
                     }),
                     this);

    this->aiSendStopBtn = gtk_button_new_with_label("发送");
    gtk_widget_set_can_focus(this->aiSendStopBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiSendStopBtn), "translate-primary-btn");
    g_signal_connect(this->aiSendStopBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->aiStreaming) {
                             self->engine.cancel();
                             self->aiStreaming = false;
                             if (!self->aiStreamingDraft.empty()) {
                                 self->aiHistory.push_back(
                                         {"assistant", self->aiStreamingDraft + "\n（已停止）", {}, {}});
                                 self->aiLastResponseText = self->aiStreamingDraft;
                                 self->aiStreamingDraft.clear();
                             }
                             self->aiStatusText = "已停止生成";
                             self->refreshAiStreamingControls();
                             self->renderFormattedAiTranscript(self->aiTranscriptBuffer, false);
                             if (self->dockedAiBuffer) {
                                 self->renderFormattedAiTranscript(self->dockedAiBuffer, false);
                             }
                             return;
                         }
                         const char* raw = gtk_entry_get_text(GTK_ENTRY(self->aiPromptEntry));
                         if (!raw || !*raw) return;
                         const std::string q = raw;
                         gtk_entry_set_text(GTK_ENTRY(self->aiPromptEntry), "");
                         self->sendAiUserPrompt(q, !self->aiPendingImageB64.empty()
                                                           ? AcademicTranslate::AiTaskKind::VisionAsk
                                                           : AcademicTranslate::AiTaskKind::FreeChat,
                                                self->aiPendingImageB64);
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(this->aiInputRow), this->aiPromptEntry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiInputRow), this->aiSendStopBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiBodyBox), this->aiInputRow, FALSE, FALSE, 0);

    // 7. Action footer
    this->aiFooterBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    this->aiCopyBtn = gtk_button_new_with_label("复制");
    gtk_button_set_relief(GTK_BUTTON(this->aiCopyBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiCopyBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiCopyBtn), "translate-footer-btn");
    g_signal_connect(this->aiCopyBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (!self->aiLastResponseText.empty()) {
                             gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                                                    self->aiLastResponseText.c_str(),
                                                    static_cast<gint>(self->aiLastResponseText.size()));
                             if (self->aiStatusLabel) {
                                 gtk_label_set_text(GTK_LABEL(self->aiStatusLabel), "已复制最新回答");
                                 gtk_widget_show(self->aiStatusLabel);
                             }
                         }
                     }),
                     this);

    this->aiClearBtn = gtk_button_new_with_label("清空对话");
    gtk_button_set_relief(GTK_BUTTON(this->aiClearBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->aiClearBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiClearBtn), "translate-footer-btn");
    g_signal_connect(this->aiClearBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->resetAiConversation(true);
                     }),
                     this);

    this->aiSaveNoteBtn = gtk_button_new_with_label("存为本页便签");
    gtk_widget_set_can_focus(this->aiSaveNoteBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->aiSaveNoteBtn), "translate-primary-btn");
    g_signal_connect(this->aiSaveNoteBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (!self->aiLastResponseText.empty()) {
                             self->saveTextToStickyNote(self->aiLastResponseText, self->currentCleanedText,
                                                        "添加 AI 笔记便签", false);
                             if (self->aiStatusLabel) {
                                 gtk_label_set_text(GTK_LABEL(self->aiStatusLabel), "已存为本页 PDF 便签");
                                 gtk_widget_show(self->aiStatusLabel);
                             }
                         }
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(this->aiFooterBox), this->aiCopyBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiFooterBox), this->aiClearBtn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(this->aiFooterBox), this->aiSaveNoteBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->aiBodyBox), this->aiFooterBox, FALSE, FALSE, 0);

    gtk_widget_show_all(this->aiBodyBox);
    gtk_widget_set_no_show_all(this->aiBodyBox, TRUE);
    gtk_widget_hide(this->aiBodyBox);
}

void AcademicTranslatePopover::buildDockedPanel() {
    if (this->dockedPanel) {
        return;
    }
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    this->dockedPanel = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(8, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedPanel), "docked-translate-panel");

    // Top row: [译 速查 | ✦ AI 助手] + unpin + close
    GtkWidget* hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    GtkWidget* seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(seg), "panel-mode-seg");
    this->dockedTabTranslate = gtk_toggle_button_new_with_label("译 速查");
    gtk_button_set_relief(GTK_BUTTON(this->dockedTabTranslate), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->dockedTabTranslate, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedTabTranslate), "panel-mode-seg-btn");
    g_signal_connect(this->dockedTabTranslate, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->syncingUi) return;
                         if (gtk_toggle_button_get_active(tb)) {
                             self->panelMode = PanelMode::Translate;
                             self->applyPanelModeUi();
                         }
                     }),
                     this);

    this->dockedTabAi = gtk_toggle_button_new_with_label("✦ AI 助手");
    gtk_button_set_relief(GTK_BUTTON(this->dockedTabAi), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->dockedTabAi, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedTabAi), "panel-mode-seg-btn");
    g_signal_connect(this->dockedTabAi, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->syncingUi) return;
                         if (gtk_toggle_button_get_active(tb)) {
                             self->panelMode = PanelMode::AiAssistant;
                             self->applyPanelModeUi();
                         }
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(seg), this->dockedTabTranslate, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(seg), this->dockedTabAi, FALSE, FALSE, 0);

    GtkWidget* unpinBtn = gtk_button_new_with_label("浮动");
    gtk_button_set_relief(GTK_BUTTON(unpinBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(unpinBtn, FALSE);
    gtk_widget_set_tooltip_text(unpinBtn, "取消停靠，恢复浮动卡片");
    gtk_style_context_add_class(gtk_widget_get_style_context(unpinBtn), "translate-mini-btn");
    g_signal_connect(unpinBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<AcademicTranslatePopover*>(selfPtr)->setDockedMode(false, true);
                     }),
                     this);

    GtkWidget* closeBtn = gtk_button_new_with_label("×");
    gtk_button_set_relief(GTK_BUTTON(closeBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(closeBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(closeBtn), "translate-close-btn");
    g_signal_connect(closeBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<AcademicTranslatePopover*>(selfPtr)->hide();
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(hdr), seg, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(hdr), closeBtn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(hdr), unpinBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->dockedPanel), hdr, FALSE, FALSE, 0);

    // --- Docked Translate sub-box ---
    this->dockedTranslateBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(7, refWin));
    GtkWidget* metaRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6, refWin));
    this->dockedPageLabel = gtk_label_new("原文");
    gtk_label_set_xalign(GTK_LABEL(this->dockedPageLabel), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedPageLabel), "docked-section-label");
    this->dockedModeChip = gtk_button_new_with_label("允许联网");
    gtk_button_set_relief(GTK_BUTTON(this->dockedModeChip), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->dockedModeChip, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedModeChip), "translate-mode-chip");
    g_signal_connect(this->dockedModeChip, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->btnModeChip) gtk_button_clicked(GTK_BUTTON(self->btnModeChip));
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(metaRow), this->dockedPageLabel, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(metaRow), this->dockedModeChip, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->dockedTranslateBox), metaRow, FALSE, FALSE, 0);

    GtkWidget* srcCard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(srcCard), "docked-source-card");
    this->dockedSourceLabel = gtk_label_new("在文档中划选英文或中文即可在此实时对照翻译。");
    gtk_label_set_xalign(GTK_LABEL(this->dockedSourceLabel), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->dockedSourceLabel), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(this->dockedSourceLabel), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(this->dockedSourceLabel), FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedSourceLabel), "docked-source-quote");
    gtk_box_pack_start(GTK_BOX(srcCard), this->dockedSourceLabel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->dockedTranslateBox), srcCard, FALSE, FALSE, 0);

    GtkWidget* actStrip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    auto makeDockAct = [&](const char* lbl, GtkWidget* proxyBtn) {
        GtkWidget* b = gtk_button_new_with_label(lbl);
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), "translate-sel-btn");
        g_signal_connect(b, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer targetPtr) {
                             if (targetPtr) gtk_button_clicked(GTK_BUTTON(targetPtr));
                         }),
                         proxyBtn);
        gtk_box_pack_start(GTK_BOX(actStrip), b, FALSE, FALSE, 0);
    };
    makeDockAct("高亮", this->btnSelHighlight);
    makeDockAct("下划线", this->btnSelUnderline);
    makeDockAct("复制原文", this->btnSelCopy);
    gtk_box_pack_start(GTK_BOX(this->dockedTranslateBox), actStrip, FALSE, FALSE, 0);

    this->dockedSourceMeta = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->dockedSourceMeta), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->dockedSourceMeta), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedSourceMeta), "translate-source-meta");
    gtk_box_pack_start(GTK_BOX(this->dockedTranslateBox), this->dockedSourceMeta, FALSE, FALSE, 0);

    GtkWidget* dScroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(dScroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(dScroll, TRUE);
    this->dockedResultView = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(this->dockedResultView), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(this->dockedResultView), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(this->dockedResultView), FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedResultView), "translate-result-view");
    this->dockedResultBuffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(this->dockedResultView));
    gtk_container_add(GTK_CONTAINER(dScroll), this->dockedResultView);
    gtk_box_pack_start(GTK_BOX(this->dockedTranslateBox), dScroll, TRUE, TRUE, 0);

    GtkWidget* foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* btnCopyTr = gtk_button_new_with_label("复制译文");
    gtk_button_set_relief(GTK_BUTTON(btnCopyTr), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(btnCopyTr, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(btnCopyTr), "translate-footer-btn");
    g_signal_connect(btnCopyTr, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->btnCopy) gtk_button_clicked(GTK_BUTTON(self->btnCopy));
                     }),
                     this);
    GtkWidget* btnSaveTr = gtk_button_new_with_label("存为便签");
    gtk_widget_set_can_focus(btnSaveTr, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(btnSaveTr), "translate-primary-btn");
    g_signal_connect(btnSaveTr, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->btnSaveNote) gtk_button_clicked(GTK_BUTTON(self->btnSaveNote));
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(foot), btnCopyTr, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(foot), btnSaveTr, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(this->dockedTranslateBox), foot, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->dockedPanel), this->dockedTranslateBox, TRUE, TRUE, 0);

    // --- Docked AI Assistant sub-box ---
    this->dockedAiBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(6, refWin));
    GtkWidget* aiMetaRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    this->dockedAiStatusLabel = gtk_label_new("学术 AI 助手");
    gtk_label_set_xalign(GTK_LABEL(this->dockedAiStatusLabel), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->dockedAiStatusLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedAiStatusLabel), "translate-source-meta");
    this->dockedAiChip = gtk_button_new_with_label("硅基流动");
    gtk_button_set_relief(GTK_BUTTON(this->dockedAiChip), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->dockedAiChip, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedAiChip), "ai-provider-chip");
    g_signal_connect(this->dockedAiChip, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         self->setDockedMode(false, true);
                         self->setAiConfigDrawerVisible(true);
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(aiMetaRow), this->dockedAiStatusLabel, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(aiMetaRow), this->dockedAiChip, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->dockedAiBox), aiMetaRow, FALSE, FALSE, 0);

    this->dockedAiChipsBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    auto makeDockChip = [&](const char* lbl, bool primary, GCallback cb) {
        GtkWidget* b = gtk_button_new_with_label(lbl);
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), primary ? "ai-chip-primary" : "ai-chip-btn");
        g_signal_connect(b, "clicked", cb, this);
        gtk_box_pack_start(GTK_BOX(this->dockedAiChipsBox), b, TRUE, TRUE, 0);
    };
    makeDockChip("导读", true,
                 G_CALLBACK(+[](GtkButton*, gpointer sp) {
                     static_cast<AcademicTranslatePopover*>(sp)->triggerAiDocSummary();
                 }));
    makeDockChip("本页", false,
                 G_CALLBACK(+[](GtkButton*, gpointer sp) {
                     static_cast<AcademicTranslatePopover*>(sp)->triggerAiPageSummary();
                 }));
    makeDockChip("框选", false,
                 G_CALLBACK(+[](GtkButton*, gpointer sp) {
                     auto* self = static_cast<AcademicTranslatePopover*>(sp);
                     if (self->mainWindow) {
                         self->hide();
                         self->mainWindow->startAiRegionCaptureMode();
                     }
                 }));
    gtk_box_pack_start(GTK_BOX(this->dockedAiBox), this->dockedAiChipsBox, FALSE, FALSE, 0);

    // Compact Dock context quote / thumbnail preview (keeps float & dock feature parity)
    this->dockedAiQuoteLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->dockedAiQuoteLabel), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->dockedAiQuoteLabel), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(this->dockedAiQuoteLabel), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_lines(GTK_LABEL(this->dockedAiQuoteLabel), 2);
    gtk_label_set_ellipsize(GTK_LABEL(this->dockedAiQuoteLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedAiQuoteLabel), "ai-quote-strip");
    gtk_box_pack_start(GTK_BOX(this->dockedAiBox), this->dockedAiQuoteLabel, FALSE, FALSE, 0);

    this->dockedAiVisionWrap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedAiVisionWrap), "ai-thumb-card");
    this->dockedAiVisionThumbArea = gtk_drawing_area_new();
    gtk_widget_set_size_request(this->dockedAiVisionThumbArea, StudioDpi::dp(120, refWin), StudioDpi::dp(68, refWin));
    gtk_widget_set_hexpand(this->dockedAiVisionThumbArea, TRUE);
    g_signal_connect(
            this->dockedAiVisionThumbArea, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer sp) -> gboolean {
                auto* self = static_cast<AcademicTranslatePopover*>(sp);
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                if (!self->aiThumbPixbuf) return FALSE;
                const int pw = gdk_pixbuf_get_width(self->aiThumbPixbuf);
                const int ph = gdk_pixbuf_get_height(self->aiThumbPixbuf);
                if (pw <= 0 || ph <= 0) return FALSE;
                const double sc = std::min((ww - 4.0) / pw, (hh - 4.0) / ph);
                const double dw = pw * sc;
                const double dh = ph * sc;
                const double dx = (ww - dw) * 0.5;
                const double dy = (hh - dh) * 0.5;
                cairo_save(cr);
                drawRoundedRectPath(cr, dx, dy, dw, dh, 5.0);
                cairo_clip(cr);
                cairo_translate(cr, dx, dy);
                cairo_scale(cr, sc, sc);
                gdk_cairo_set_source_pixbuf(cr, self->aiThumbPixbuf, 0.0, 0.0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                cairo_paint(cr);
                cairo_restore(cr);
                return FALSE;
            }),
            this);
    gtk_box_pack_start(GTK_BOX(this->dockedAiVisionWrap), this->dockedAiVisionThumbArea, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(this->dockedAiBox), this->dockedAiVisionWrap, FALSE, FALSE, 0);

    this->dockedAiScroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(this->dockedAiScroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(this->dockedAiScroll),
                                               StudioDpi::dp(260, refWin));
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(this->dockedAiScroll),
                                               StudioDpi::dp(440, refWin));
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(this->dockedAiScroll), TRUE);
    gtk_widget_set_vexpand(this->dockedAiScroll, TRUE);
    this->dockedAiView = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(this->dockedAiView), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(this->dockedAiView), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(this->dockedAiView), FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedAiView), "ai-transcript-view");
    this->dockedAiBuffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(this->dockedAiView));
    ensureAiTextTags(this->dockedAiBuffer);
    gtk_container_add(GTK_CONTAINER(this->dockedAiScroll), this->dockedAiView);
    gtk_box_pack_start(GTK_BOX(this->dockedAiBox), this->dockedAiScroll, TRUE, TRUE, 0);

    this->dockedAiPageJumpBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedAiPageJumpBox), "ai-page-jump-row");
    gtk_widget_set_no_show_all(this->dockedAiPageJumpBox, TRUE);
    gtk_widget_hide(this->dockedAiPageJumpBox);
    gtk_box_pack_start(GTK_BOX(this->dockedAiBox), this->dockedAiPageJumpBox, FALSE, FALSE, 0);

    GtkWidget* dInRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    this->dockedAiEntry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->dockedAiEntry), "输入追问，回车发送");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedAiEntry), "ai-prompt-entry");
    g_signal_connect(this->dockedAiEntry, "activate",
                     G_CALLBACK(+[](GtkEntry* e, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->aiStreaming) return;
                         const char* raw = gtk_entry_get_text(e);
                         if (!raw || !*raw) return;
                         const std::string q = raw;
                         gtk_entry_set_text(e, "");
                         self->sendAiUserPrompt(q, AcademicTranslate::AiTaskKind::FreeChat);
                     }),
                     this);
    this->dockedAiSendStopBtn = gtk_button_new_with_label("发送");
    gtk_widget_set_can_focus(this->dockedAiSendStopBtn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedAiSendStopBtn), "translate-primary-btn");
    g_signal_connect(this->dockedAiSendStopBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->aiStreaming) {
                             gtk_button_clicked(GTK_BUTTON(self->aiSendStopBtn));
                             return;
                         }
                         const char* raw = gtk_entry_get_text(GTK_ENTRY(self->dockedAiEntry));
                         if (!raw || !*raw) return;
                         const std::string q = raw;
                         gtk_entry_set_text(GTK_ENTRY(self->dockedAiEntry), "");
                         self->sendAiUserPrompt(q, AcademicTranslate::AiTaskKind::FreeChat);
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(dInRow), this->dockedAiEntry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(dInRow), this->dockedAiSendStopBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->dockedAiBox), dInRow, FALSE, FALSE, 0);

    GtkWidget* dAiFoot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    GtkWidget* dCopy = gtk_button_new_with_label("复制");
    gtk_button_set_relief(GTK_BUTTON(dCopy), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(dCopy, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(dCopy), "translate-footer-btn");
    g_signal_connect(dCopy, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->aiCopyBtn) gtk_button_clicked(GTK_BUTTON(self->aiCopyBtn));
                     }),
                     this);
    GtkWidget* dClear = gtk_button_new_with_label("清空");
    gtk_button_set_relief(GTK_BUTTON(dClear), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(dClear, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(dClear), "translate-footer-btn");
    g_signal_connect(dClear, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         static_cast<AcademicTranslatePopover*>(sp)->resetAiConversation(true);
                     }),
                     this);
    GtkWidget* dSave = gtk_button_new_with_label("存为便签");
    gtk_widget_set_can_focus(dSave, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(dSave), "translate-primary-btn");
    g_signal_connect(dSave, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer sp) {
                         auto* self = static_cast<AcademicTranslatePopover*>(sp);
                         if (self->aiSaveNoteBtn) gtk_button_clicked(GTK_BUTTON(self->aiSaveNoteBtn));
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(dAiFoot), dCopy, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(dAiFoot), dClear, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(dAiFoot), dSave, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->dockedAiBox), dAiFoot, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->dockedPanel), this->dockedAiBox, TRUE, TRUE, 0);

    // Realize children visibility cleanly while locking mutually exclusive panels against show_all()
    gtk_widget_show_all(this->dockedTranslateBox);
    gtk_widget_show_all(this->dockedAiBox);
    gtk_widget_show_all(hdr);
    gtk_widget_set_no_show_all(this->dockedTranslateBox, TRUE);
    gtk_widget_set_no_show_all(this->dockedAiBox, TRUE);
    gtk_widget_set_no_show_all(this->dockedAiQuoteLabel, TRUE);
    gtk_widget_set_no_show_all(this->dockedAiVisionWrap, TRUE);
    gtk_widget_set_no_show_all(this->dockedAiPageJumpBox, TRUE);
    gtk_widget_hide(this->dockedAiQuoteLabel);
    gtk_widget_hide(this->dockedAiVisionWrap);
    gtk_widget_hide(this->dockedAiPageJumpBox);
    gtk_widget_hide(this->dockedTranslateBox);
    gtk_widget_hide(this->dockedAiBox);
}

void AcademicTranslatePopover::applyPanelModeUi() {
    const bool isAi = (this->panelMode == PanelMode::AiAssistant);
    this->syncingUi = true;
    if (this->btnTabTranslate) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->btnTabTranslate), !isAi);
    if (this->btnTabAi) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->btnTabAi), isAi);
    if (this->dockedTabTranslate) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->dockedTabTranslate), !isAi);
    if (this->dockedTabAi) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->dockedTabAi), isAi);
    this->syncingUi = false;

    if (this->btnModeChip) gtk_widget_set_visible(this->btnModeChip, !isAi);
    if (this->btnAiProviderChip) gtk_widget_set_visible(this->btnAiProviderChip, isAi);
    if (this->headerTitleLabel) {
        const char* cur = gtk_label_get_text(GTK_LABEL(this->headerTitleLabel));
        gtk_widget_set_visible(this->headerTitleLabel, !isAi && cur && *cur);
    }
    if (this->translateBodyBox) gtk_widget_set_visible(this->translateBodyBox, !isAi);
    if (this->aiBodyBox) gtk_widget_set_visible(this->aiBodyBox, isAi);
    if (isAi) {
        if (this->aiConfigBox) gtk_widget_set_visible(this->aiConfigBox, this->aiConfigOpen);
        const bool hideBodyForConfig = this->aiConfigOpen;
        if (this->aiContextBox) gtk_widget_set_visible(this->aiContextBox, !hideBodyForConfig);
        if (this->aiTranscriptScroll) gtk_widget_set_visible(this->aiTranscriptScroll, !hideBodyForConfig);
        if (this->aiPageJumpBox) {
            gtk_widget_set_visible(this->aiPageJumpBox, !hideBodyForConfig && !this->aiLastResponseText.empty() &&
                                                                !extractPageAnchors(this->aiLastResponseText).empty());
        }
        if (this->aiInputRow) gtk_widget_set_visible(this->aiInputRow, !hideBodyForConfig);
        if (this->aiFooterBox) gtk_widget_set_visible(this->aiFooterBox, !hideBodyForConfig);
        if (this->aiStatusLabel) {
            gtk_widget_set_visible(this->aiStatusLabel, !hideBodyForConfig && !this->aiStatusText.empty());
        }
        refreshAiContextUi();
        renderFormattedAiTranscript(this->aiTranscriptBuffer, this->aiStreaming);
    }
    if (this->dockedTranslateBox) gtk_widget_set_visible(this->dockedTranslateBox, !isAi);
    if (this->dockedAiBox) gtk_widget_set_visible(this->dockedAiBox, isAi);
    if (isAi) {
        refreshAiContextUi();
        if (this->dockedAiBuffer) {
            renderFormattedAiTranscript(this->dockedAiBuffer, this->aiStreaming);
        }
    }
    updateAiProviderChip();
    refreshAiStreamingControls();
    updateOverlayPlacement();
}

void AcademicTranslatePopover::syncAiConfigUiFromSettings() {
    if (!this->control || !this->control->getSettings()) return;
    const auto& cfg = this->control->getSettings()->getTranslateConfig();
    const auto& preset = AcademicTranslate::findAiProviderPreset(cfg.aiProvider);

    this->syncingUi = true;
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(this->aiProviderCombo), preset.id);
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->aiBaseEntry), preset.defaultBaseUrl);
    gtk_entry_set_text(GTK_ENTRY(this->aiBaseEntry), cfg.aiApiBase.c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->aiTextModelEntry), preset.defaultTextModel);
    gtk_entry_set_text(GTK_ENTRY(this->aiTextModelEntry), cfg.aiTextModel.c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->aiVisionModelEntry),
                                   preset.supportsVision ? preset.defaultVisionModel : "此预设仅支持纯文本");
    gtk_entry_set_text(GTK_ENTRY(this->aiVisionModelEntry), cfg.aiVisionModel.c_str());

    std::string plainKey;
    if (!cfg.aiApiKeyEnc.empty() && TranslateCrypto::decryptSecret(cfg.aiApiKeyEnc, plainKey)) {
        gtk_entry_set_text(GTK_ENTRY(this->aiKeyEntry), plainKey.c_str());
        TranslateCrypto::secureZero(plainKey);
    } else {
        gtk_entry_set_text(GTK_ENTRY(this->aiKeyEntry), "");
        if (this->aiTestStatusLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), "");
            gtk_widget_hide(this->aiTestStatusLabel);
        }
    }
    const bool keySens = preset.requiresKey || std::string(preset.id) == "custom_openai";
    gtk_widget_set_sensitive(this->aiKeyEntry, keySens);
    gtk_widget_set_sensitive(this->aiKeyToggleBtn, keySens);
    if (!preset.requiresKey && std::string(preset.id) == "ollama") {
        gtk_label_set_text(GTK_LABEL(this->aiKeyHintLabel), "本地 Ollama 端口免填 Key，需本机已启动 Ollama 服务。");
    } else if (!preset.supportsVision) {
        gtk_label_set_text(GTK_LABEL(this->aiKeyHintLabel), "提示：DeepSeek 官方接口暂不支持看图；框选公式建议选硅基流动。");
    } else {
        gtk_label_set_text(GTK_LABEL(this->aiKeyHintLabel), "密钥采用 Windows DPAPI 本机加密保存，绝不明文落盘。");
    }
    if (std::string(preset.id) == "custom_openai") {
        this->aiAdvancedOpen = true;
    }
    gtk_widget_set_visible(this->aiAdvancedBox, this->aiAdvancedOpen);
    this->syncingUi = false;
}

void AcademicTranslatePopover::saveAiConfigFromUi() {
    if (!this->control || !this->control->getSettings()) return;
    Settings* s = this->control->getSettings();
    auto cfg = s->getTranslateConfig();
    if (const char* pid = gtk_combo_box_get_active_id(GTK_COMBO_BOX(this->aiProviderCombo))) {
        cfg.aiProvider = pid;
    }
    cfg.aiApiBase = gtk_entry_get_text(GTK_ENTRY(this->aiBaseEntry));
    cfg.aiTextModel = gtk_entry_get_text(GTK_ENTRY(this->aiTextModelEntry));
    cfg.aiVisionModel = gtk_entry_get_text(GTK_ENTRY(this->aiVisionModelEntry));
    const std::string rawKey = gtk_entry_get_text(GTK_ENTRY(this->aiKeyEntry));
    if (rawKey.empty()) {
        cfg.aiApiKeyEnc.clear();
    } else {
        const std::string enc = TranslateCrypto::encryptSecret(rawKey);
        if (!enc.empty()) {
            cfg.aiApiKeyEnc = enc;
        }
    }
    s->setTranslateConfig(cfg);
    updateAiProviderChip();
}

bool AcademicTranslatePopover::hasUsableAiConfig(std::string* outMissingReason) const {
    if (!this->control || !this->control->getSettings()) {
        if (outMissingReason) *outMissingReason = "设置未就绪";
        return false;
    }
    const auto& cfg = this->control->getSettings()->getTranslateConfig();
    const auto& preset = AcademicTranslate::findAiProviderPreset(cfg.aiProvider);
    if (!preset.requiresKey) {
        return true;
    }
    std::string key;
    const bool ok = (!cfg.aiApiKeyEnc.empty() && TranslateCrypto::decryptSecret(cfg.aiApiKeyEnc, key) && !key.empty()) ||
                    (!cfg.llmApiKeyEnc.empty() && cfg.aiProvider == cfg.provider &&
                     TranslateCrypto::decryptSecret(cfg.llmApiKeyEnc, key) && !key.empty());
    TranslateCrypto::secureZero(key);
    if (!ok && outMissingReason) {
        *outMissingReason = std::string("请先填写 ") + preset.shortLabel + " 的 API Key";
    }
    return ok;
}

void AcademicTranslatePopover::updateAiProviderChip() {
    if (!this->control || !this->control->getSettings()) return;
    const auto& cfg = this->control->getSettings()->getTranslateConfig();
    const auto& preset = AcademicTranslate::findAiProviderPreset(cfg.aiProvider);
    const bool ready = hasUsableAiConfig(nullptr);
    const std::string label = ready ? std::string(preset.shortLabel) : "✦ 配置 Key";
    for (GtkWidget* w: {this->btnAiProviderChip, this->dockedAiChip}) {
        if (!w) continue;
        gtk_button_set_label(GTK_BUTTON(w), label.c_str());
        GtkStyleContext* sc = gtk_widget_get_style_context(w);
        if (ready) {
            gtk_style_context_remove_class(sc, "needs-key");
        } else {
            gtk_style_context_add_class(sc, "needs-key");
        }
    }
}

void AcademicTranslatePopover::setAiConfigDrawerVisible(bool show) {
    this->aiConfigOpen = show;
    if (show) {
        syncAiConfigUiFromSettings();
        if (this->aiTestStatusLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), "");
            gtk_widget_hide(this->aiTestStatusLabel);
        }
    }
    applyPanelModeUi();
}

void AcademicTranslatePopover::testAiConnectionNow() {
    saveAiConfigFromUi();
    if (!this->control || !this->control->getSettings()) return;
    if (this->aiTestStatusLabel) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->aiTestStatusLabel);
        gtk_style_context_remove_class(sc, "status-ok");
        gtk_style_context_remove_class(sc, "status-err");
        gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), "正在测试连接…");
        gtk_widget_show(this->aiTestStatusLabel);
    }
    AcademicTranslate::AiChatRequest req;
    req.config = this->control->getSettings()->getTranslateConfig();
    req.taskKind = AcademicTranslate::AiTaskKind::ConnectionTest;

    std::weak_ptr<bool> weakAlive = this->aliveToken;
    AcademicTranslate::TranslationCallbackBundle cbs;
    cbs.onDone = [this, weakAlive](const std::string& full, bool) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        if (this->aiTestStatusLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), full.c_str());
            gtk_widget_set_tooltip_text(this->aiTestStatusLabel, full.c_str());
            GtkStyleContext* sc = gtk_widget_get_style_context(this->aiTestStatusLabel);
            gtk_style_context_remove_class(sc, "status-err");
            gtk_style_context_add_class(sc, "status-ok");
            gtk_widget_show(this->aiTestStatusLabel);
        }
        updateOverlayPlacement();
    };
    cbs.onError = [this, weakAlive](const std::string& err, bool) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        std::string firstLine = err;
        if (size_t nl = firstLine.find('\n'); nl != std::string::npos) {
            firstLine = firstLine.substr(0, nl);
        }
        if (this->aiTestStatusLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), firstLine.c_str());
            gtk_widget_set_tooltip_text(this->aiTestStatusLabel, err.c_str());
            GtkStyleContext* sc = gtk_widget_get_style_context(this->aiTestStatusLabel);
            gtk_style_context_remove_class(sc, "status-ok");
            gtk_style_context_add_class(sc, "status-err");
            gtk_widget_show(this->aiTestStatusLabel);
        }
        updateOverlayPlacement();
    };
    this->engine.startAiChat(std::move(req), std::move(cbs));
}

void AcademicTranslatePopover::updateAiThumbPixbuf(const std::string& pngBase64) {
    if (this->aiThumbPixbuf) {
        g_object_unref(this->aiThumbPixbuf);
        this->aiThumbPixbuf = nullptr;
    }
    if (pngBase64.empty()) {
        if (this->aiVisionThumbArea) gtk_widget_queue_draw(this->aiVisionThumbArea);
        if (this->dockedAiVisionThumbArea) gtk_widget_queue_draw(this->dockedAiVisionThumbArea);
        return;
    }
    gsize rawLen = 0;
    guchar* rawBytes = g_base64_decode(pngBase64.c_str(), &rawLen);
    if (rawBytes && rawLen > 0) {
        GdkPixbufLoader* loader = gdk_pixbuf_loader_new();
        if (gdk_pixbuf_loader_write(loader, rawBytes, rawLen, nullptr) &&
            gdk_pixbuf_loader_close(loader, nullptr)) {
            if (GdkPixbuf* pb = gdk_pixbuf_loader_get_pixbuf(loader)) {
                this->aiThumbPixbuf = static_cast<GdkPixbuf*>(g_object_ref(pb));
            }
        }
        g_object_unref(loader);
    }
    g_free(rawBytes);
    if (this->aiVisionThumbArea) gtk_widget_queue_draw(this->aiVisionThumbArea);
    if (this->dockedAiVisionThumbArea) gtk_widget_queue_draw(this->dockedAiVisionThumbArea);
}

void AcademicTranslatePopover::refreshAiContextUi() {
    const bool hasVision = !this->aiPendingImageB64.empty();
    const bool hasSel = !hasVision && !this->currentCleanedText.empty() && !this->lastWasLookupOnly;
    if (this->aiHomeChipsBox) gtk_widget_set_visible(this->aiHomeChipsBox, !hasVision && !hasSel);
    if (this->aiSelQuoteBox) {
        gtk_widget_set_visible(this->aiSelQuoteBox, hasSel);
        if (hasSel && this->aiSelQuoteLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiSelQuoteLabel), this->currentCleanedText.c_str());
        }
    }
    if (this->aiVisionPreviewBox) gtk_widget_set_visible(this->aiVisionPreviewBox, hasVision);
    if (this->dockedAiQuoteLabel) {
        gtk_widget_set_visible(this->dockedAiQuoteLabel, hasSel);
        if (hasSel) {
            gtk_label_set_text(GTK_LABEL(this->dockedAiQuoteLabel), this->currentCleanedText.c_str());
        }
    }
    if (this->dockedAiVisionWrap) {
        gtk_widget_set_visible(this->dockedAiVisionWrap, hasVision);
    }
}

void AcademicTranslatePopover::renderFormattedAiTranscript(GtkTextBuffer* buffer, bool streaming) {
    if (!buffer) return;
    ensureAiTextTags(buffer);
    gtk_text_buffer_set_text(buffer, "", 0);

    GtkTextIter end;
    if (this->aiHistory.empty() && !streaming) {
        const std::string emptyHint =
                !this->aiPendingImageB64.empty()
                        ? "已截取选区（含 PDF 与手写笔迹）。点击上方芯片或直接输入你的问题。"
                        : (!this->currentCleanedText.empty() && !this->lastWasLookupOnly
                                   ? "已附上原文与上下文，点击上方芯片或直接追问。"
                                   : "点击「全文导读」生成带页码跳转的摘要，或「本页精讲」/「框选提问」解析难题与公式。");
        gtk_text_buffer_get_end_iter(buffer, &end);
        gtk_text_buffer_insert_with_tags_by_name(buffer, &end, emptyHint.c_str(), static_cast<gint>(emptyHint.size()),
                                                 "ai_assistant_badge", nullptr);
        return;
    }

    for (size_t i = 0; i < this->aiHistory.size(); ++i) {
        const auto& turn = this->aiHistory[i];
        if (i > 0) {
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert(buffer, &end, "\n", 1);
        }
        if (turn.role == "user") {
            const std::string hdr = turn.imagePngBase64.empty() ? "提问" : "提问（附选区截图）";
            const std::string& shown = turn.displayText.empty() ? turn.text : turn.displayText;
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert_with_tags_by_name(buffer, &end, hdr.c_str(), static_cast<gint>(hdr.size()),
                                                     "ai_user_badge", nullptr);
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert(buffer, &end, "\n", 1);
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert_with_tags_by_name(buffer, &end, shown.c_str(),
                                                     static_cast<gint>(shown.size()), "ai_user_text", nullptr);
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert(buffer, &end, "\n", 1);
        } else {
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert_with_tags_by_name(buffer, &end, "✦ 回答", -1, "ai_assistant_badge", nullptr);
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert(buffer, &end, "\n", 1);
            insertMarkdownBlock(buffer, turn.text);
            gtk_text_buffer_get_end_iter(buffer, &end);
            gtk_text_buffer_insert(buffer, &end, "\n", 1);
        }
    }

    if (streaming) {
        gtk_text_buffer_get_end_iter(buffer, &end);
        gtk_text_buffer_insert_with_tags_by_name(buffer, &end, "✦ 生成中…", -1, "ai_assistant_badge", nullptr);
        gtk_text_buffer_get_end_iter(buffer, &end);
        gtk_text_buffer_insert(buffer, &end, "\n", 1);
        if (!this->aiStreamingDraft.empty()) {
            insertMarkdownBlock(buffer, this->aiStreamingDraft);
        }
    }
}

void AcademicTranslatePopover::refreshAiPageJumpChips(const std::string& latestText) {
    const auto pages = extractPageAnchors(latestText);
    for (GtkWidget* box: {this->aiPageJumpBox, this->dockedAiPageJumpBox}) {
        if (!box) continue;
        clearContainerChildren(box);
        if (pages.empty()) {
            gtk_widget_hide(box);
            continue;
        }
        GtkWidget* lbl = gtk_label_new("跳转");
        gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "ai-jump-lbl");
        gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);
        gtk_widget_show(lbl);
        for (size_t p1: pages) {
            GtkWidget* btn = gtk_button_new_with_label(("↗ P." + std::to_string(p1)).c_str());
            gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btn, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), "ai-page-jump-chip");
            struct JumpCtx {
                AcademicTranslatePopover* self;
                size_t p1;
            };
            auto* jctx = new JumpCtx{this, p1};
            g_signal_connect(btn, "clicked",
                             G_CALLBACK(+[](GtkButton*, gpointer cp) {
                                 auto* c = static_cast<JumpCtx*>(cp);
                                 c->self->jumpToDocumentPage(c->p1);
                             }),
                             jctx);
            g_signal_connect(btn, "destroy",
                             G_CALLBACK(+[](GtkWidget*, gpointer cp) { delete static_cast<JumpCtx*>(cp); }), jctx);
            gtk_box_pack_start(GTK_BOX(box), btn, FALSE, FALSE, 0);
            gtk_widget_show(btn);
        }
        // Explicitly show container because no_show_all=TRUE suppresses gtk_widget_show_all()
        if (box != this->aiPageJumpBox || !this->aiConfigOpen) {
            gtk_widget_show(box);
        }
    }
}

void AcademicTranslatePopover::jumpToDocumentPage(size_t page1Based) {
    if (page1Based == 0 || !this->control || !this->control->getDocument()) return;
    const size_t targetIdx = page1Based - 1;
    const size_t prevIdx = this->mainWindow && this->mainWindow->getXournal()
                                   ? this->mainWindow->getXournal()->getCurrentPage()
                                   : this->currentPageIdx;
    this->control->getDocument()->lock_shared();
    const size_t total = this->control->getDocument()->getPageCount();
    this->control->getDocument()->unlock_shared();
    if (targetIdx >= total) return;
    if (auto* sh = this->control->getScrollHandler()) {
        sh->scrollToPage(targetIdx);
        if (this->mainWindow && prevIdx != targetIdx) {
            this->mainWindow->showJumpBackChip(prevIdx);
        }
    }
}

void AcademicTranslatePopover::refreshAiStreamingControls() {
    auto updateBtn = [&](GtkWidget* btn) {
        if (!btn) return;
        gtk_button_set_label(GTK_BUTTON(btn), this->aiStreaming ? "■ 停止" : "发送");
        GtkStyleContext* sc = gtk_widget_get_style_context(btn);
        if (this->aiStreaming) {
            gtk_style_context_add_class(sc, "ai-stop-btn");
        } else {
            gtk_style_context_remove_class(sc, "ai-stop-btn");
        }
    };
    updateBtn(this->aiSendStopBtn);
    updateBtn(this->dockedAiSendStopBtn);
    if (this->aiStatusLabel) {
        if (this->aiStatusText.empty() || this->aiConfigOpen) {
            gtk_widget_hide(this->aiStatusLabel);
        } else {
            gtk_label_set_text(GTK_LABEL(this->aiStatusLabel), this->aiStatusText.c_str());
            gtk_widget_set_tooltip_text(this->aiStatusLabel, this->aiSourceBadge.c_str());
            gtk_widget_show(this->aiStatusLabel);
        }
    }
    if (this->dockedAiStatusLabel) {
        std::string dockShort = this->aiStatusText.empty() ? "学术 AI 助手" : this->aiStatusText;
        if (size_t mid = dockShort.find(" · "); mid != std::string::npos) {
            std::string modelPart = dockShort.substr(mid + std::string(" · ").size());
            if (size_t slash = modelPart.rfind('/'); slash != std::string::npos && slash + 1 < modelPart.size()) {
                modelPart = modelPart.substr(slash + 1);
            }
            dockShort = modelPart;
        }
        gtk_label_set_text(GTK_LABEL(this->dockedAiStatusLabel), dockShort.c_str());
        gtk_widget_set_tooltip_text(this->dockedAiStatusLabel, this->aiSourceBadge.c_str());
    }
    const bool hasResp = !this->aiLastResponseText.empty();
    if (this->aiCopyBtn) gtk_widget_set_sensitive(this->aiCopyBtn, hasResp);
    if (this->aiSaveNoteBtn) gtk_widget_set_sensitive(this->aiSaveNoteBtn, hasResp);
    if (this->aiClearBtn) gtk_widget_set_sensitive(this->aiClearBtn, !this->aiHistory.empty() || this->aiStreaming);
}

void AcademicTranslatePopover::resetAiConversation(bool keepContext) {
    this->engine.cancel();
    this->aiStreaming = false;
    this->aiHistory.clear();
    this->aiStreamingDraft.clear();
    this->aiLastResponseText.clear();
    this->aiStatusText.clear();
    if (this->aiTestStatusLabel) {
        gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), "");
        gtk_widget_hide(this->aiTestStatusLabel);
    }
    if (!keepContext) {
        this->aiPendingImageB64.clear();
        updateAiThumbPixbuf("");
        this->aiContextOverview.clear();
        this->aiContextSnippet.clear();
    }
    refreshAiPageJumpChips("");
    refreshAiStreamingControls();
    renderFormattedAiTranscript(this->aiTranscriptBuffer, false);
    if (this->dockedAiBuffer) {
        renderFormattedAiTranscript(this->dockedAiBuffer, false);
    }
    updateOverlayPlacement();
}

void AcademicTranslatePopover::sendAiUserPrompt(const std::string& promptText,
                                                AcademicTranslate::AiTaskKind taskKind,
                                                const std::string& imageB64Override,
                                                const std::string& displayTextOverride) {
    if (promptText.empty() || !this->control || !this->control->getSettings()) return;
    std::string missReason;
    if (!hasUsableAiConfig(&missReason)) {
        this->aiStatusText = missReason;
        this->aiConfigOpen = true;
        applyPanelModeUi();
        if (this->aiTestStatusLabel) {
            gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), missReason.c_str());
            gtk_widget_show(this->aiTestStatusLabel);
        }
        updateOverlayPlacement();
        return;
    }

    const std::string img = !imageB64Override.empty() ? imageB64Override : std::string();
    this->aiHistory.push_back({"user", promptText, displayTextOverride, img});
    this->aiStreamingDraft.clear();
    this->aiStreaming = true;
    this->aiStatusText = "正在连接模型…";
    refreshAiStreamingControls();
    renderFormattedAiTranscript(this->aiTranscriptBuffer, true);
    if (this->dockedAiBuffer) renderFormattedAiTranscript(this->dockedAiBuffer, true);
    scrollScrolledWindowToBottom(this->aiTranscriptScroll);
    scrollScrolledWindowToBottom(this->dockedAiScroll);
    updateOverlayPlacement();

    AcademicTranslate::AiChatRequest req;
    req.config = this->control->getSettings()->getTranslateConfig();
    req.taskKind = taskKind;
    req.paperOverview = this->aiContextOverview;
    req.contextSnippet = this->aiContextSnippet;
    req.history = this->aiHistory;

    std::weak_ptr<bool> weakAlive = this->aliveToken;
    AcademicTranslate::TranslationCallbackBundle cbs;
    cbs.onSourceInfo = [this, weakAlive](const std::string& badge) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive || badge.empty()) return;
        this->aiSourceBadge = badge;
        this->aiStatusText = badge;
        refreshAiStreamingControls();
    };
    cbs.onDelta = [this, weakAlive](const std::string& delta) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        this->aiStreamingDraft.append(delta);
        if (this->aiStatusText == "正在连接模型…" || this->aiStatusText == "思考推理中…") {
            this->aiStatusText = "正在流式回复…";
            refreshAiStreamingControls();
        }
        renderFormattedAiTranscript(this->aiTranscriptBuffer, true);
        if (this->dockedAiBuffer) renderFormattedAiTranscript(this->dockedAiBuffer, true);
        if (this->aiHistory.size() > 2) {
            scrollScrolledWindowToBottom(this->aiTranscriptScroll);
            scrollScrolledWindowToBottom(this->dockedAiScroll);
        }
        updateOverlayPlacement();
    };
    cbs.onDone = [this, weakAlive](const std::string& full, bool) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        this->aiStreaming = false;
        this->aiStreamingDraft.clear();
        this->aiLastResponseText = full;
        this->aiHistory.push_back({"assistant", full, {}, {}});
        this->aiStatusText = this->aiSourceBadge.empty() ? "完成" : ("来源：" + this->aiSourceBadge);
        refreshAiStreamingControls();
        renderFormattedAiTranscript(this->aiTranscriptBuffer, false);
        if (this->dockedAiBuffer) renderFormattedAiTranscript(this->dockedAiBuffer, false);
        refreshAiPageJumpChips(full);
        if (this->aiHistory.size() > 2) {
            scrollScrolledWindowToBottom(this->aiTranscriptScroll);
            scrollScrolledWindowToBottom(this->dockedAiScroll);
        }
        updateOverlayPlacement();
        schedulePostLayoutRelocate();
    };
    cbs.onError = [this, weakAlive](const std::string& err, bool needsCfg) {
        auto alive = weakAlive.lock();
        if (!alive || !*alive) return;
        this->aiStreaming = false;
        this->aiStreamingDraft.clear();
        this->aiHistory.push_back({"assistant", "提示：" + err, {}, {}});
        this->aiStatusText = "请求未完成";
        if (needsCfg && !this->pinnedRight) {
            this->aiConfigOpen = true;
            applyPanelModeUi();
            if (this->aiTestStatusLabel) {
                std::string firstLine = err;
                if (size_t nl = firstLine.find('\n'); nl != std::string::npos) {
                    firstLine = firstLine.substr(0, nl);
                }
                GtkStyleContext* sc = gtk_widget_get_style_context(this->aiTestStatusLabel);
                gtk_style_context_remove_class(sc, "status-ok");
                gtk_style_context_add_class(sc, "status-err");
                gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), firstLine.c_str());
                gtk_widget_set_tooltip_text(this->aiTestStatusLabel, err.c_str());
                gtk_widget_show(this->aiTestStatusLabel);
            }
        }
        refreshAiStreamingControls();
        renderFormattedAiTranscript(this->aiTranscriptBuffer, false);
        if (this->dockedAiBuffer) renderFormattedAiTranscript(this->dockedAiBuffer, false);
        updateOverlayPlacement();
        schedulePostLayoutRelocate();
    };

    this->engine.startAiChat(std::move(req), std::move(cbs));
}

void AcademicTranslatePopover::triggerAiDocSummary() {
    if (!this->control || !this->control->getDocument()) return;
    resetAiConversation(false);
    size_t totalPages = 0;
    const std::string digest =
            AcademicTranslate::DocumentContextExtractor::instance().buildDocumentSummaryDigest(
                    this->control->getDocument(), &totalPages);
    this->aiContextOverview = digest;
    const std::string displayPrompt =
            totalPages > 0 ? ("生成全文导读（共 " + std::to_string(totalPages) + " 页）") : "生成全文导读";
    const std::string payloadPrompt = "请为当前文档（共 " + std::to_string(totalPages) +
                                      " 页）生成精炼的「全文导读」，并标注关键页码 `[P.x]`：\n\n" + digest;
    sendAiUserPrompt(payloadPrompt, AcademicTranslate::AiTaskKind::DocSummary, {}, displayPrompt);
}

void AcademicTranslatePopover::triggerAiPageSummary() {
    if (!this->control || !this->control->getDocument()) return;
    const size_t pageIdx = (this->mainWindow && this->mainWindow->getXournal())
                                   ? this->mainWindow->getXournal()->getCurrentPage()
                                   : this->currentPageIdx;
    this->currentPageIdx = pageIdx;
    resetAiConversation(false);
    std::string renderedB64;
    const std::string pageTxt =
            AcademicTranslate::DocumentContextExtractor::instance().extractPageDigest(
                    this->control->getDocument(), pageIdx, &renderedB64);
    const std::string p1 = std::to_string(pageIdx + 1);
    if (!renderedB64.empty()) {
        this->aiPendingImageB64 = renderedB64;
        updateAiThumbPixbuf(renderedB64);
        refreshAiContextUi();
        sendAiUserPrompt("这是第 " + p1 + " 页的完整页面渲染（含印刷与手写笔迹），请用清晰的要点讲透本页内容。",
                         AcademicTranslate::AiTaskKind::PageSummary, renderedB64,
                         "精讲第 " + p1 + " 页（含手写渲染）");
    } else {
        sendAiUserPrompt("请精讲当前第 " + p1 + " 页的核心概念、推导主线与易错点：\n\n" + pageTxt,
                         AcademicTranslate::AiTaskKind::PageSummary, {}, "精讲第 " + p1 + " 页核心内容");
    }
}

void AcademicTranslatePopover::saveTextToStickyNote(const std::string& noteBody, const std::string& quoteOverride,
                                                    const std::string& undoLabel, bool isTranslation) {
    if (noteBody.empty() || !this->control || !this->control->getDocument()) return;
    Document* doc = this->control->getDocument();
    PageRef targetPage;
    std::optional<PdfStickyNote> prevNote;
    std::optional<PdfStickyNote> newNote;
    doc->lock();
    if (this->currentPageIdx < doc->getPageCount()) {
        targetPage = doc->getPage(this->currentPageIdx);
        PdfStickyNote note;
        note.id = makeStickyNoteId(this->currentPageIdx, this->currentAnchorRect,
                                   isTranslation ? "xopp-note" : "xopp-ai");
        if (const auto* existing = targetPage->findStickyNoteById(note.id)) {
            prevNote = *existing;
        }
        note.anchorX1 = this->currentAnchorRect.x1;
        note.anchorY1 = this->currentAnchorRect.y1;
        note.anchorX2 = this->currentAnchorRect.x2;
        note.anchorY2 = this->currentAnchorRect.y2;
        note.x = std::clamp(std::max(this->currentAnchorRect.x1, this->currentAnchorRect.x2) + 8.0, 10.0,
                            std::max(10.0, targetPage->getWidth() - 28.0));
        note.y = std::clamp(std::min(this->currentAnchorRect.y1, this->currentAnchorRect.y2), 10.0,
                            std::max(10.0, targetPage->getHeight() - 28.0));
        note.quoteText = quoteOverride;
        note.noteText = noteBody;
        note.author = isTranslation ? "Xournal++ Studio" : "Xournal++ Studio AI";
        note.color = Color{isTranslation ? 0xFFFFDC33U : 0xFF8AB4FFU};
        note.modDate = makeModDateString();
        note.isTranslationNote = isTranslation;
        note.dirty = true;
        targetPage->addOrUpdateStickyNote(note);
        newNote = note;
    }
    doc->unlock();
    if (targetPage && newNote) {
        this->control->getUndoRedoHandler()->addUndoAction(
                std::make_unique<StickyNoteUndoAction>(targetPage, prevNote, newNote, undoLabel));
    }
    if (this->control->getWindow() && this->control->getWindow()->getXournal()) {
        gtk_widget_queue_draw(this->control->getWindow()->getXournal()->getWidget());
    }
    if (this->onNoteSaved) {
        this->onNoteSaved();
    }
    if (isTranslation) {
        setHeaderBadge("已存为便签", false, true);
    }
}

void AcademicTranslatePopover::showAiHome() {
    ensureScrollListeners();
    this->panelMode = PanelMode::AiAssistant;
    this->lastWasLookupOnly = true;
    this->hasManualPos = false;
    this->currentCleanedText.clear();
    this->currentRawText.clear();
    this->aiPendingImageB64.clear();
    updateAiThumbPixbuf("");
    if (this->control && this->control->getDocument()) {
        this->currentPageIdx = (this->mainWindow && this->mainWindow->getXournal())
                                       ? this->mainWindow->getXournal()->getCurrentPage()
                                       : 0;
        this->aiContextOverview =
                AcademicTranslate::DocumentContextExtractor::instance().getOrExtractOverview(
                        this->control->getDocument());
    }
    syncAiConfigUiFromSettings();
    updateAiProviderChip();
    std::string miss;
    this->aiConfigOpen = !hasUsableAiConfig(&miss);
    if (this->aiConfigOpen && this->aiTestStatusLabel) {
        gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), "");
        gtk_widget_hide(this->aiTestStatusLabel);
    }
    this->visible = true;
    applyPanelModeUi();
    if (this->pinnedRight && this->dockedPanel) {
        if (this->control && this->control->getSidebar() &&
            !this->control->getSidebar()->isDockedTranslationActive()) {
            this->control->getSidebar()->showDockedTranslation(this->dockedPanel);
        }
        applyPanelModeUi();
        if (this->card) gtk_widget_hide(this->card);
    } else if (this->card) {
        gtk_widget_show(this->card);
        updateOverlayPlacement();
    }
    if (this->aiConfigOpen && this->aiKeyEntry) {
        gtk_widget_grab_focus(this->aiKeyEntry);
    } else if (this->aiPromptEntry) {
        gtk_widget_grab_focus(this->aiPromptEntry);
    }
}

void AcademicTranslatePopover::showAiForSelection(size_t pageIdx, size_t pdfPageNr, const std::string& rawText,
                                                  const XojPdfRectangle& anchorRect, int widgetX, int widgetY,
                                                  bool autoSendDefault) {
    ensureScrollListeners();
    this->panelMode = PanelMode::AiAssistant;
    this->lastWasLookupOnly = false;
    this->hasManualPos = false;
    this->currentPageIdx = pageIdx;
    this->currentPdfPageNr = pdfPageNr;
    this->currentAnchorRect = anchorRect;
    this->currentRawText = rawText;
    this->anchorWidgetX = widgetX;
    this->anchorWidgetY = widgetY;
    this->aiPendingImageB64.clear();
    updateAiThumbPixbuf("");

    std::vector<XojPdfPage::GlyphLayoutItem> layout;
    if (this->control && this->control->getDocument() && pdfPageNr != npos) {
        Document* doc = this->control->getDocument();
        doc->lock_shared();
        if (auto pg = doc->getPdfPage(pdfPageNr)) {
            layout = pg->getTextLayout();
        }
        doc->unlock_shared();
    }
    auto cleaned = AcademicTranslate::cleanAcademicText(rawText, layout, &anchorRect);
    this->currentCleanedText = cleaned.cleanedText;
    this->currentGranularity = cleaned.granularity;

    if (this->control && this->control->getDocument()) {
        auto snap = AcademicTranslate::DocumentContextExtractor::instance().buildSnapshot(
                this->control->getDocument(), pdfPageNr, this->currentCleanedText);
        this->aiContextOverview = snap.paperOverview;
        this->aiContextSnippet = snap.surroundingParagraph;
    }

    resetAiConversation(true);
    syncAiConfigUiFromSettings();
    updateAiProviderChip();
    std::string miss;
    this->aiConfigOpen = !hasUsableAiConfig(&miss);
    if (this->aiConfigOpen && this->aiTestStatusLabel) {
        gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), "");
        gtk_widget_hide(this->aiTestStatusLabel);
    }
    this->visible = true;
    applyPanelModeUi();

    if (this->pinnedRight && this->dockedPanel) {
        if (this->control && this->control->getSidebar() &&
            !this->control->getSidebar()->isDockedTranslationActive()) {
            this->control->getSidebar()->showDockedTranslation(this->dockedPanel);
        }
        applyPanelModeUi();
        if (this->card) gtk_widget_hide(this->card);
    } else if (this->card) {
        gtk_widget_show(this->card);
        updateOverlayPlacement();
    }

    if (autoSendDefault && !this->aiConfigOpen && !this->currentCleanedText.empty()) {
        sendAiUserPrompt("请结合上下文简要解释这段内容的核心意思与关键点：\n> " + this->currentCleanedText,
                         AcademicTranslate::AiTaskKind::SelectionExplain, {},
                         "解释选中内容的核心意思与关键点");
    }
}

void AcademicTranslatePopover::showVisionSelection(size_t pageIdx, size_t pdfPageNr, const std::string& pngBase64,
                                                   const std::string& fallbackText, const XojPdfRectangle& anchorRect,
                                                   int widgetX, int widgetY, bool autoSendDefault) {
    ensureScrollListeners();
    this->panelMode = PanelMode::AiAssistant;
    this->lastWasLookupOnly = false;
    this->hasManualPos = false;
    this->currentPageIdx = pageIdx;
    this->currentPdfPageNr = pdfPageNr;
    this->currentAnchorRect = anchorRect;
    this->currentRawText = fallbackText;
    this->currentCleanedText = AcademicTranslate::cleanAcademicText(fallbackText).cleanedText;
    this->anchorWidgetX = widgetX;
    this->anchorWidgetY = widgetY;
    this->aiPendingImageB64 = pngBase64;
    updateAiThumbPixbuf(pngBase64);
    if (this->control && this->control->getDocument()) {
        this->aiContextOverview = AcademicTranslate::DocumentContextExtractor::instance().getOrExtractOverview(
                this->control->getDocument());
    }
    resetAiConversation(true);
    syncAiConfigUiFromSettings();
    updateAiProviderChip();
    std::string miss;
    this->aiConfigOpen = !hasUsableAiConfig(&miss);
    if (this->aiConfigOpen && this->aiTestStatusLabel) {
        gtk_label_set_text(GTK_LABEL(this->aiTestStatusLabel), "");
        gtk_widget_hide(this->aiTestStatusLabel);
    }
    this->visible = true;
    applyPanelModeUi();

    if (this->pinnedRight && this->dockedPanel) {
        if (this->control && this->control->getSidebar() &&
            !this->control->getSidebar()->isDockedTranslationActive()) {
            this->control->getSidebar()->showDockedTranslation(this->dockedPanel);
        }
        applyPanelModeUi();
        if (this->card) gtk_widget_hide(this->card);
    } else if (this->card) {
        gtk_widget_show(this->card);
        updateOverlayPlacement();
    }

    if (autoSendDefault && !this->aiConfigOpen && !pngBase64.empty()) {
        sendAiUserPrompt("请识别并解析截图中的公式、图表或手写演算内容。", AcademicTranslate::AiTaskKind::VisionAsk,
                         pngBase64);
    } else if (!this->aiConfigOpen && this->aiPromptEntry) {
        gtk_widget_grab_focus(this->aiPromptEntry);
    }
}

void AcademicTranslatePopover::syncDockedPanelContent() {
    if (!this->dockedPanel) return;
    if (this->dockedPageLabel) {
        std::string pgTxt = this->lastWasLookupOnly
                                    ? "速查输入"
                                    : ("第 " + std::to_string(this->currentPageIdx + 1) + " 页 · 原文");
        gtk_label_set_text(GTK_LABEL(this->dockedPageLabel), pgTxt.c_str());
    }
    if (this->dockedSourceLabel) {
        const std::string src = !this->currentRawText.empty() ? this->currentRawText : this->currentCleanedText;
        gtk_label_set_text(GTK_LABEL(this->dockedSourceLabel),
                           src.empty() ? "在文档中划选英文或中文即可在此实时对照翻译。" : src.c_str());
        gtk_label_set_selectable(GTK_LABEL(this->dockedSourceLabel), !src.empty());
        if (!src.empty()) {
            gtk_label_select_region(GTK_LABEL(this->dockedSourceLabel), 0, 0);
        }
    }
    if (this->dockedSourceMeta && this->sourceMetaLabel) {
        gtk_label_set_text(GTK_LABEL(this->dockedSourceMeta),
                           gtk_label_get_text(GTK_LABEL(this->sourceMetaLabel)));
    }
    if (this->dockedResultBuffer) {
        gtk_text_buffer_set_text(this->dockedResultBuffer, this->currentResultText.c_str(),
                                 static_cast<gint>(this->currentResultText.size()));
    }
    if (this->dockedModeChip && this->control && this->control->getSettings()) {
        const bool isOffline = (this->control->getSettings()->getTranslateConfig().provider == "offline_local");
        gtk_button_set_label(GTK_BUTTON(this->dockedModeChip), isOffline ? "仅本地" : "允许联网");
        GtkStyleContext* sc = gtk_widget_get_style_context(this->dockedModeChip);
        if (isOffline) gtk_style_context_add_class(sc, "local-offline");
        else gtk_style_context_remove_class(sc, "local-offline");
    }
    updateAiProviderChip();
}

void AcademicTranslatePopover::setDockedMode(bool dock, bool reopenFloating) {
    if (!this->control || !this->control->getSidebar() || !this->mainWindow) {
        this->pinnedRight = dock;
        return;
    }
    if (dock == this->pinnedRight) {
        return;
    }
    this->pinnedRight = dock;
    this->syncingUi = true;
    if (this->btnPin) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->btnPin), dock);
        gtk_widget_set_tooltip_text(this->btnPin, dock ? "取消停靠，恢复浮动卡片" : "固定到左侧栏对照阅读");
        gtk_widget_queue_draw(this->btnPin);
    }
    this->syncingUi = false;

    if (dock) {
        this->preDockSidebarVisible = this->control->getSettings() && this->control->getSettings()->isSidebarVisible();
        if (!this->preDockSidebarVisible) {
            this->mainWindow->setSidebarVisible(true);
        }
        if (this->card) gtk_widget_hide(this->card);
        buildDockedPanel();
        syncDockedPanelContent();
        this->control->getSidebar()->showDockedTranslation(this->dockedPanel);
        applyPanelModeUi();
        this->visible = true;
    } else {
        this->control->getSidebar()->hideDockedTranslation();
        if (!this->preDockSidebarVisible) {
            this->mainWindow->setSidebarVisible(false);
        }
        if (reopenFloating && this->visible && this->card) {
            applyPanelModeUi();
            gtk_widget_show(this->card);
            updateOverlayPlacement();
        }
    }
}

void AcademicTranslatePopover::ensureScrollListeners() {
    if (this->hAdjWatched || this->vAdjWatched || !this->mainWindow) return;
    XournalView* xoj = this->mainWindow->getXournal();
    if (!xoj || !xoj->getWidget()) return;
    GtkWidget* sw = gtk_widget_get_ancestor(xoj->getWidget(), GTK_TYPE_SCROLLED_WINDOW);
    if (!sw) return;
    if (GtkAdjustment* hadj = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(sw))) {
        this->hAdjWatched = static_cast<GtkAdjustment*>(g_object_ref(hadj));
        this->hAdjHandlerId = g_signal_connect(hadj, "value-changed", G_CALLBACK(onScrollAdjChanged), this);
    }
    if (GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(sw))) {
        this->vAdjWatched = static_cast<GtkAdjustment*>(g_object_ref(vadj));
        this->vAdjHandlerId = g_signal_connect(vadj, "value-changed", G_CALLBACK(onScrollAdjChanged), this);
    }
}

void AcademicTranslatePopover::disconnectScrollListeners() {
    if (this->hAdjWatched) {
        if (this->hAdjHandlerId != 0 && g_signal_handler_is_connected(this->hAdjWatched, this->hAdjHandlerId)) {
            g_signal_handler_disconnect(this->hAdjWatched, this->hAdjHandlerId);
        }
        g_object_unref(this->hAdjWatched);
        this->hAdjWatched = nullptr;
        this->hAdjHandlerId = 0;
    }
    if (this->vAdjWatched) {
        if (this->vAdjHandlerId != 0 && g_signal_handler_is_connected(this->vAdjWatched, this->vAdjHandlerId)) {
            g_signal_handler_disconnect(this->vAdjWatched, this->vAdjHandlerId);
        }
        g_object_unref(this->vAdjWatched);
        this->vAdjWatched = nullptr;
        this->vAdjHandlerId = 0;
    }
}

void AcademicTranslatePopover::onScrollAdjChanged(GtkAdjustment*, gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (self->visible && !self->pinnedRight && !self->hasManualPos && !self->lastWasLookupOnly) {
        self->updateOverlayPlacement();
    }
}

gboolean AcademicTranslatePopover::onDragPress(GtkWidget*, GdkEventButton* ev, gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (!ev || ev->button != 1) return FALSE;
    GtkAllocation alloc{};
    gtk_widget_get_allocation(self->card, &alloc);
    self->dragging = true;
    self->dragStartRootX = ev->x_root;
    self->dragStartRootY = ev->y_root;
    self->dragStartCardX = alloc.x;
    self->dragStartCardY = alloc.y;
    return TRUE;
}

gboolean AcademicTranslatePopover::onDragMotion(GtkWidget*, GdkEventMotion* ev, gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (!self->dragging || !ev) return FALSE;
    self->hasManualPos = true;
    self->manualX = self->dragStartCardX + static_cast<int>(std::lround(ev->x_root - self->dragStartRootX));
    self->manualY = self->dragStartCardY + static_cast<int>(std::lround(ev->y_root - self->dragStartRootY));
    self->updateOverlayPlacement();
    return TRUE;
}

gboolean AcademicTranslatePopover::onDragRelease(GtkWidget*, GdkEventButton* ev, gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (ev && ev->button == 1 && self->dragging) {
        self->dragging = false;
        return TRUE;
    }
    return FALSE;
}

bool AcademicTranslatePopover::computeSelectionOverlayGeometry(GdkRectangle& outSelRect,
                                                               GdkRectangle& outVpRect) const {
    const int ow = this->overlay ? gtk_widget_get_allocated_width(GTK_WIDGET(this->overlay)) : 0;
    const int oh = this->overlay ? gtk_widget_get_allocated_height(GTK_WIDGET(this->overlay)) : 0;
    outVpRect = {0, 48, std::max(240, ow), std::max(180, oh - 48)};
    outSelRect = {this->anchorWidgetX, this->anchorWidgetY, 12, 18};

    if (!this->mainWindow || !this->overlay) return false;
    XournalView* xoj = this->mainWindow->getXournal();
    if (!xoj || !xoj->getWidget()) return false;
    GtkWidget* sw = gtk_widget_get_ancestor(xoj->getWidget(), GTK_TYPE_SCROLLED_WINDOW);
    if (!sw) return false;

    int vpX = 0, vpY = 0;
    if (gtk_widget_translate_coordinates(sw, GTK_WIDGET(this->overlay), 0, 0, &vpX, &vpY)) {
        const int vpW = gtk_widget_get_allocated_width(sw);
        const int vpH = gtk_widget_get_allocated_height(sw);
        if (vpW > 80 && vpH > 80) {
            outVpRect = {vpX, vpY, vpW, vpH};
        }
    }
    if (this->lastWasLookupOnly) return false;

    XojPageView* pv = xoj->getViewFor(this->currentPageIdx);
    ScrollHandling* sh = xoj->getScrollHandling();
    if (!pv || !sh) return false;

    const double zoom = xoj->getZoom();
    const auto scroll = sh->getPosition();
    const auto pagePix = pv->getPixelPosition();
    const double rx1 = std::min(this->currentAnchorRect.x1, this->currentAnchorRect.x2) * zoom;
    const double ry1 = std::min(this->currentAnchorRect.y1, this->currentAnchorRect.y2) * zoom;
    const double rx2 = std::max(this->currentAnchorRect.x1, this->currentAnchorRect.x2) * zoom;
    const double ry2 = std::max(this->currentAnchorRect.y1, this->currentAnchorRect.y2) * zoom;

    const int sx = pagePix.x - static_cast<int>(std::lround(scroll.x)) + static_cast<int>(std::lround(rx1));
    const int sy = pagePix.y - static_cast<int>(std::lround(scroll.y)) + static_cast<int>(std::lround(ry1));
    const int selW = std::max(12, static_cast<int>(std::lround(rx2 - rx1)));
    const int selH = std::max(16, static_cast<int>(std::lround(ry2 - ry1)));

    int ox = sx, oy = sy;
    if (gtk_widget_translate_coordinates(sw, GTK_WIDGET(this->overlay), sx, sy, &ox, &oy)) {
        outSelRect = {ox, oy, selW, selH};
        return true;
    }
    return false;
}

gboolean AcademicTranslatePopover::onOverlayPosition(GtkOverlay*, GtkWidget* widget, GdkRectangle* alloc,
                                                     gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (widget != self->card || !self->visible) return FALSE;

    GtkWidget* wref = self->mainWindow ? self->mainWindow->getWindow() : nullptr;
    GdkRectangle sel{}, vp{};
    const bool hasSelRect = self->computeSelectionOverlayGeometry(sel, vp);

    const bool isAi = (self->panelMode == PanelMode::AiAssistant);
    const bool isWord = !isAi && (self->currentGranularity == AcademicTranslate::SelectionGranularity::WordOrTerm) &&
                        !self->lastWasLookupOnly;
    const int pad = StudioDpi::dp(12.0, wref);
    const int gap = StudioDpi::dp(12.0, wref);
    const int hudH = StudioDpi::dp(56.0, wref);

    if (isAi && self->aiTranscriptScroll) {
        const int dynMaxAiH = std::clamp(vp.height - StudioDpi::dp(220.0, wref),
                                         StudioDpi::dp(140.0, wref), StudioDpi::dp(400.0, wref));
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(self->aiTranscriptScroll), dynMaxAiH);
    } else if (!isAi && self->resultScroll) {
        const int dynMaxScrollH = std::clamp(vp.height - StudioDpi::dp(148.0, wref),
                                             StudioDpi::dp(84.0, wref), StudioDpi::dp(260.0, wref));
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(self->resultScroll), dynMaxScrollH);
    }

    GtkRequisition nat{};
    gtk_widget_get_preferred_size(widget, nullptr, &nat);

    const int targetW = StudioDpi::dp(isAi ? 416.0 : (isWord ? 316.0 : 380.0), wref);
    const int minAllowedW = std::min(StudioDpi::dp(260.0, wref), std::max(200, vp.width - 2 * pad));
    const int maxAllowedW = std::max(minAllowedW, std::min(vp.width - 2 * pad, static_cast<int>(vp.width * 0.68)));
    const int w = std::clamp(targetW, minAllowedW, maxAllowedW);
    const bool hasResult = !isAi && self->resultScroll && gtk_widget_get_visible(self->resultScroll);
    const int minH = StudioDpi::dp(isAi ? 160.0 : (hasResult ? 96.0 : 56.0), wref);
    const int h = std::max(minH, std::min(nat.height, std::max(minH + 20, vp.height - StudioDpi::dp(28.0, wref))));

    const int minX = vp.x + pad;
    const int maxX = std::max(minX, vp.x + vp.width - w - pad);
    int topClear = 0;
    if (self->mainWindow && self->mainWindow->isTopPillVisible()) {
        topClear = self->mainWindow->getTopPillClearance() + StudioDpi::dp(8.0, wref);
    }
    const int minY = vp.y + std::max(pad, topClear);
    const int maxY = std::max(minY, vp.y + vp.height - h - pad);
    const int maxYSafeHud = std::max(minY, vp.y + vp.height - hudH - h);

    alloc->width = w;
    alloc->height = h;

    if (self->pinnedRight || self->lastWasLookupOnly) {
        alloc->x = std::max(minX, vp.x + vp.width - w - StudioDpi::dp(14.0, wref));
        alloc->y = minY;
        return TRUE;
    }
    if (self->hasManualPos) {
        alloc->x = std::clamp(self->manualX, minX, maxX);
        alloc->y = std::clamp(self->manualY, minY, maxY);
        return TRUE;
    }
    if (hasSelRect) {
        GdkRectangle tbRect{};
        const bool hasTb = self->mainWindow && self->mainWindow->getPdfToolbox() &&
                           self->mainWindow->getPdfToolbox()->getOverlayAllocation(tbRect);
        auto overlapsRect = [](int x, int y, int rw, int rh, const GdkRectangle& o) {
            return x < o.x + o.width && x + rw > o.x && y < o.y + o.height && y + rh > o.y;
        };
        const int spaceRight = (vp.x + vp.width - pad) - (sel.x + sel.width + gap);
        const int spaceLeft = (sel.x - gap) - (vp.x + pad);
        const int spaceBelow = (vp.y + vp.height - pad) - (sel.y + sel.height + gap);
        const int spaceAbove = (sel.y - gap) - (vp.y + pad);
        struct Cand {
            int x;
            int y;
            bool fits;
        };
        const Cand cands[4] = {
                {std::clamp(sel.x, minX, maxX), sel.y + sel.height + gap, spaceBelow >= h},
                {std::clamp(sel.x, minX, maxX), sel.y - gap - h, spaceAbove >= h},
                {sel.x + sel.width + gap, std::clamp(sel.y - StudioDpi::dp(4.0, wref), minY, maxYSafeHud),
                 spaceRight >= w},
                {sel.x - gap - w, std::clamp(sel.y - StudioDpi::dp(4.0, wref), minY, maxYSafeHud), spaceLeft >= w},
        };
        for (const auto& c: cands) {
            if (c.fits && !overlapsRect(c.x, c.y, w, h, sel) && (!hasTb || !overlapsRect(c.x, c.y, w, h, tbRect))) {
                alloc->x = std::clamp(c.x, minX, maxX);
                alloc->y = std::clamp(c.y, minY, maxY);
                return TRUE;
            }
        }
        for (const auto& c: cands) {
            if (c.fits && !overlapsRect(c.x, c.y, w, h, sel)) {
                alloc->x = std::clamp(c.x, minX, maxX);
                alloc->y = std::clamp(c.y, minY, maxY);
                return TRUE;
            }
        }
        alloc->x = std::clamp(sel.x, minX, maxX);
        alloc->y = (spaceBelow >= spaceAbove) ? std::clamp(sel.y + sel.height + gap, minY, maxY)
                                              : std::clamp(sel.y - gap - h, minY, maxY);
        return TRUE;
    }
    alloc->x = std::clamp(self->anchorWidgetX + gap, minX, maxX);
    alloc->y = std::clamp(self->anchorWidgetY + gap, minY, maxY);
    return TRUE;
}

void AcademicTranslatePopover::refreshDpiMetrics() {
    updateOverlayPlacement();
}

void AcademicTranslatePopover::updateOverlayPlacement() {
    if (this->overlay && this->visible) {
        gtk_widget_queue_allocate(GTK_WIDGET(this->overlay));
    }
}

void AcademicTranslatePopover::syncModeAndTogglesFromSettings() {
    if (!this->control || !this->control->getSettings()) return;
    const auto& cfg = this->control->getSettings()->getTranslateConfig();
    const bool isOffline = (cfg.provider == "offline_local");

    this->syncingUi = true;
    if (this->btnModeChip) {
        gtk_button_set_label(GTK_BUTTON(this->btnModeChip), isOffline ? "仅本地" : "允许联网");
        GtkStyleContext* sc = gtk_widget_get_style_context(this->btnModeChip);
        if (isOffline) gtk_style_context_add_class(sc, "local-offline");
        else gtk_style_context_remove_class(sc, "local-offline");
    }
    if (this->btnPin) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->btnPin), this->pinnedRight);
        gtk_widget_queue_draw(this->btnPin);
    }
    syncDockedPanelContent();
    if (this->selHlDot) gtk_widget_queue_draw(this->selHlDot);
    if (this->chkAutoTranslate) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->chkAutoTranslate), cfg.autoTranslateOnSelect);
    }
    this->syncingUi = false;
}

void AcademicTranslatePopover::setSourceMeta(const std::string& text) {
    if (!this->sourceMetaLabel) return;
    if (text.empty()) {
        gtk_widget_hide(this->sourceMetaLabel);
    } else {
        gtk_label_set_text(GTK_LABEL(this->sourceMetaLabel), text.c_str());
        gtk_widget_show(this->sourceMetaLabel);
    }
    if (this->dockedSourceMeta) {
        gtk_label_set_text(GTK_LABEL(this->dockedSourceMeta), text.c_str());
    }
}

void AcademicTranslatePopover::schedulePostLayoutRelocate() {
    struct RelocCtx {
        AcademicTranslatePopover* self;
        std::weak_ptr<bool> weakAlive;
    };
    auto* ctx = new RelocCtx{this, this->aliveToken};
    g_idle_add_full(
            G_PRIORITY_DEFAULT_IDLE,
            +[](gpointer ptr) -> gboolean {
                auto* c = static_cast<RelocCtx*>(ptr);
                auto alive = c->weakAlive.lock();
                if (alive && *alive && c->self->visible) {
                    c->self->updateOverlayPlacement();
                }
                return G_SOURCE_REMOVE;
            },
            ctx, [](gpointer ptr) { delete static_cast<RelocCtx*>(ptr); });
}

void AcademicTranslatePopover::setHeaderBadge(const std::string& text, bool isError, bool isOk) {
    if (!this->headerTitleLabel) return;
    gtk_label_set_text(GTK_LABEL(this->headerTitleLabel), text.c_str());
    GtkStyleContext* sc = gtk_widget_get_style_context(this->headerTitleLabel);
    gtk_style_context_remove_class(sc, "status-err");
    gtk_style_context_remove_class(sc, "status-ok");
    if (isError) gtk_style_context_add_class(sc, "status-err");
    else if (isOk) gtk_style_context_add_class(sc, "status-ok");
    gtk_widget_set_visible(this->headerTitleLabel, this->panelMode == PanelMode::Translate && !text.empty());
}

void AcademicTranslatePopover::setResultText(const std::string& text) {
    this->currentResultText = text;
    gtk_text_buffer_set_text(this->resultBuffer, text.c_str(), static_cast<gint>(text.size()));
    if (this->dockedResultBuffer) {
        gtk_text_buffer_set_text(this->dockedResultBuffer, text.c_str(), static_cast<gint>(text.size()));
    }
}

void AcademicTranslatePopover::appendResultDelta(const std::string& delta) {
    this->currentResultText.append(delta);
    GtkTextIter endIter;
    gtk_text_buffer_get_end_iter(this->resultBuffer, &endIter);
    gtk_text_buffer_insert(this->resultBuffer, &endIter, delta.c_str(), static_cast<gint>(delta.size()));
    if (this->dockedResultBuffer) {
        GtkTextIter dEnd;
        gtk_text_buffer_get_end_iter(this->dockedResultBuffer, &dEnd);
        gtk_text_buffer_insert(this->dockedResultBuffer, &dEnd, delta.c_str(), static_cast<gint>(delta.size()));
    }
}

void AcademicTranslatePopover::executeCurrentTranslation(bool bypassCache, bool fetchOnlineDictExtra) {
    if (!this->control || !this->control->getSettings()) return;
    auto cfg = this->control->getSettings()->getTranslateConfig();
    if (cfg.provider.empty()) cfg.provider = "smart_free";
    if (cfg.domainGlossary.empty()) cfg.domainGlossary = "all_science";

    AcademicTranslate::TranslationRequest req;
    req.config = cfg;
    req.text = this->currentCleanedText;
    req.rawText = this->currentRawText;
    req.granularity = this->currentGranularity;
    req.bypassCache = bypassCache;
    req.fetchOnlineDictExtra = fetchOnlineDictExtra;

    const bool isWordTerm = (this->currentGranularity == AcademicTranslate::SelectionGranularity::WordOrTerm &&
                             !this->currentCleanedText.empty());
    bool hasAsciiLetter = false;
    for (unsigned char ch: this->currentCleanedText) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
            hasAsciiLetter = true;
            break;
        }
    }
    gtk_widget_show(this->resultScroll);
    gtk_widget_show(this->footerBox);
    setResultText("");
    setHeaderBadge(isWordTerm ? this->currentCleanedText
                              : (cfg.provider == "offline_local" ? "离线词块释义" : ""));
    setSourceMeta(cfg.provider == "offline_local" ? "来源：离线词块释义" : "正在翻译…");
    gtk_widget_set_visible(this->btnPinTerm, isWordTerm && hasAsciiLetter);
    gtk_widget_set_visible(this->btnCopy, true);
    gtk_widget_set_visible(this->btnAskAiFromTranslate, true);
    gtk_widget_set_visible(this->btnSaveNote, !this->lastWasLookupOnly);
    if (this->btnMoreOnlineDict) gtk_widget_hide(this->btnMoreOnlineDict);
    updateOverlayPlacement();

    auto sourceTagHolder = std::make_shared<std::string>("");
    AcademicTranslate::TranslationCallbackBundle cbs;
    cbs.onSourceInfo = [sourceTagHolder](const std::string& badge) {
        if (!badge.empty()) *sourceTagHolder = badge;
    };
    cbs.onDelta = [this](const std::string& delta) { appendResultDelta(delta); };
    cbs.onDone = [this, sourceTagHolder, isWordTerm, fetchOnlineDictExtra, prov = cfg.provider](
                         const std::string& full, bool) {
        if (this->currentResultText != full) setResultText(full);
        const std::string srcLabel = sourceTagHolder->empty()
                                             ? (prov == "offline_local" ? "离线词块释义" : "在线翻译")
                                             : *sourceTagHolder;
        setHeaderBadge(isWordTerm ? this->currentCleanedText : (prov == "offline_local" ? "离线词块释义" : ""),
                       false, false);
        setSourceMeta("来源：" + srcLabel);
        if (this->btnMoreOnlineDict && isWordTerm && !fetchOnlineDictExtra && prov != "offline_local") {
            const bool pureLocal = (sourceTagHolder->find("本地") != std::string::npos) &&
                                   (sourceTagHolder->find("网络") == std::string::npos);
            gtk_widget_set_visible(this->btnMoreOnlineDict, pureLocal);
        }
        updateOverlayPlacement();
        schedulePostLayoutRelocate();
    };
    cbs.onError = [this](const std::string& err, bool) {
        setHeaderBadge("未能完成翻译", true, false);
        setSourceMeta("来源：请求未完成");
        setResultText(err);
        updateOverlayPlacement();
        schedulePostLayoutRelocate();
    };
    this->engine.start(std::move(req), std::move(cbs));
}

void AcademicTranslatePopover::showForSelection(size_t pageIdx, size_t pdfPageNr, const std::string& rawText,
                                                const XojPdfRectangle& anchorRect, int widgetX, int widgetY) {
    ensureScrollListeners();
    this->panelMode = PanelMode::Translate;
    this->lastWasLookupOnly = false;
    this->hasManualPos = false;
    this->currentPageIdx = pageIdx;
    this->currentPdfPageNr = pdfPageNr;
    this->currentAnchorRect = anchorRect;
    this->currentRawText = rawText;
    this->anchorWidgetX = widgetX;
    this->anchorWidgetY = widgetY;

    std::vector<XojPdfPage::GlyphLayoutItem> layout;
    if (this->control && this->control->getDocument() && pdfPageNr != npos) {
        Document* doc = this->control->getDocument();
        doc->lock_shared();
        if (auto pg = doc->getPdfPage(pdfPageNr)) {
            layout = pg->getTextLayout();
        }
        doc->unlock_shared();
    }
    auto cleaned = AcademicTranslate::cleanAcademicText(rawText, layout, &anchorRect);
    this->currentCleanedText = cleaned.cleanedText;
    this->currentGranularity = cleaned.granularity;

    gtk_widget_hide(this->lookupBox);
    gtk_widget_show(this->resultScroll);
    const bool hasSel = this->mainWindow && this->mainWindow->getPdfToolbox() &&
                        this->mainWindow->getPdfToolbox()->hasSelection();
    if (this->selectionActionBox) {
        gtk_widget_set_visible(this->selectionActionBox, hasSel);
    }
    syncModeAndTogglesFromSettings();
    this->visible = true;
    applyPanelModeUi();
    if (this->pinnedRight && this->dockedPanel) {
        syncDockedPanelContent();
        if (this->control && this->control->getSidebar() &&
            !this->control->getSidebar()->isDockedTranslationActive()) {
            this->control->getSidebar()->showDockedTranslation(this->dockedPanel);
        }
        applyPanelModeUi();
        if (this->card) gtk_widget_hide(this->card);
    } else if (this->card) {
        gtk_widget_show(this->card);
        updateOverlayPlacement();
    }
    executeCurrentTranslation();
}

void AcademicTranslatePopover::showSettingsOnly() {
    ensureScrollListeners();
    if (this->lookupDebounceId != 0) {
        g_source_remove(this->lookupDebounceId);
        this->lookupDebounceId = 0;
    }
    this->panelMode = PanelMode::Translate;
    this->lastWasLookupOnly = true;
    this->hasManualPos = false;
    this->currentCleanedText.clear();
    this->currentResultText.clear();
    syncModeAndTogglesFromSettings();
    this->syncingUi = true;
    gtk_entry_set_text(GTK_ENTRY(this->lookupEntry), "");
    this->syncingUi = false;
    setHeaderBadge("", false, false);
    setSourceMeta("");
    setResultText("");
    if (this->selectionActionBox) gtk_widget_hide(this->selectionActionBox);
    gtk_widget_show(this->lookupBox);
    gtk_widget_hide(this->resultScroll);
    gtk_widget_hide(this->footerBox);
    gtk_widget_hide(this->btnPinTerm);
    gtk_widget_hide(this->btnMoreOnlineDict);
    gtk_widget_hide(this->btnSaveNote);
    this->visible = true;
    applyPanelModeUi();
    if (this->card) {
        gtk_widget_show(this->card);
        updateOverlayPlacement();
    }
    gtk_widget_grab_focus(this->lookupEntry);
}

void AcademicTranslatePopover::hide() {
    if (this->lookupDebounceId != 0) {
        g_source_remove(this->lookupDebounceId);
        this->lookupDebounceId = 0;
    }
    this->aiStreaming = false;
    this->engine.cancel();
    if (this->pinnedRight) {
        setDockedMode(false, false);
    }
    this->visible = false;
    if (this->card) {
        gtk_widget_hide(this->card);
    }
}

void AcademicTranslatePopover::hideIfUnpinned() {
    if (this->visible && !this->pinnedRight) {
        hide();
    }
}

bool AcademicTranslatePopover::isVisible() const { return this->visible; }
