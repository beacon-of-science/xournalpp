#include "AcademicTranslatePopover.h"

#include <algorithm>
#include <ctime>
#include <memory>
#include <sstream>

#include <gdk/gdkkeysyms.h>

#include "control/Control.h"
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
    return "D:20261225000000Z";
}

std::string makeStickyNoteId(size_t pageIdx, const XojPdfRectangle& r) {
    std::ostringstream oss;
    oss << "xopp-note-p" << pageIdx << "-" << static_cast<long long>(std::time(nullptr)) << "-"
        << static_cast<int>(r.x1) << "x" << static_cast<int>(r.y1);
    return oss.str();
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
    this->engine.cancel();
    disconnectScrollListeners();
}

void AcademicTranslatePopover::setOnNoteSaved(std::function<void()> cb) { this->onNoteSaved = std::move(cb); }

void AcademicTranslatePopover::buildUi() {
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;

    this->card = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(6, refWin));
    gtk_widget_set_name(this->card, "academicTranslateCard");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->card), "translate-popover-card");

    // 1. Minimal single-row header (draggable)
    GtkWidget* dragHandle = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(dragHandle), FALSE);
    gtk_widget_add_events(dragHandle, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
    g_signal_connect(dragHandle, "button-press-event", G_CALLBACK(onDragPress), this);
    g_signal_connect(dragHandle, "motion-notify-event", G_CALLBACK(onDragMotion), this);
    g_signal_connect(dragHandle, "button-release-event", G_CALLBACK(onDragRelease), this);

    GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    this->headerRow = header;

    this->headerTitleLabel = gtk_label_new("学术速查");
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
            self->setHeaderBadge("学术速查", false, false);
            self->setSourceMeta(toOffline ? "当前通道：仅本地（词块释义 / 词库）" : "当前通道：允许联网");
        }
    };
    g_signal_connect(this->btnModeChip, "clicked", G_CALLBACK(onModeChipClick), this);

    this->btnPin = gtk_toggle_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->btnPin), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnPin, FALSE);
    gtk_widget_set_tooltip_text(this->btnPin, "固定面板，跟随选区");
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
                // Matches Studio-Tools-SVG line/pin.svg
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
    auto onPinToggled = +[](GtkToggleButton* tb, gpointer selfPtr) {
        auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
        if (self->syncingUi) return;
        const bool wantDock = gtk_toggle_button_get_active(tb) != FALSE;
        self->setDockedMode(wantDock, true);
    };
    g_signal_connect(this->btnPin, "toggled", G_CALLBACK(onPinToggled), this);

    GtkWidget* btnClose = gtk_button_new_with_label("×");
    gtk_button_set_relief(GTK_BUTTON(btnClose), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(btnClose, FALSE);
    gtk_widget_set_tooltip_text(btnClose, "关闭 (Esc)");
    gtk_style_context_add_class(gtk_widget_get_style_context(btnClose), "translate-close-btn");
    auto onCloseClick = +[](GtkButton*, gpointer selfPtr) {
        static_cast<AcademicTranslatePopover*>(selfPtr)->hide();
    };
    g_signal_connect(btnClose, "clicked", G_CALLBACK(onCloseClick), this);

    gtk_box_pack_start(GTK_BOX(header), this->headerTitleLabel, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnModeChip, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnPin, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), btnClose, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(dragHandle), header);
    gtk_box_pack_start(GTK_BOX(this->card), dragHandle, FALSE, FALSE, 0);

    // 1.5 Subtle actual-source badge line (separated from network permission chip)
    this->sourceMetaLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->sourceMetaLabel), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->sourceMetaLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->sourceMetaLabel), "translate-source-meta");
    gtk_widget_set_no_show_all(this->sourceMetaLabel, TRUE);
    gtk_widget_hide(this->sourceMetaLabel);
    gtk_box_pack_start(GTK_BOX(this->card), this->sourceMetaLabel, FALSE, FALSE, 0);

    // 1.6 Unified quick-markup action strip (replaces separate PdfFloatingToolbox when active)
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
    GtkWidget* hlLbl = gtk_label_new("高亮");
    gtk_box_pack_start(GTK_BOX(hlInner), this->selHlDot, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hlInner), hlLbl, FALSE, FALSE, 0);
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
                             if (self->selHlDot) {
                                 gtk_widget_queue_draw(self->selHlDot);
                             }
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
                         const std::string src = !self->currentRawText.empty() ? self->currentRawText : self->currentCleanedText;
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
    gtk_box_pack_start(GTK_BOX(this->card), this->selectionActionBox, FALSE, FALSE, 0);

    // 2. Quick-lookup box (only shown when opened via top header "译" button)
    this->lookupBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(5, refWin));

    this->lookupEntry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(this->lookupEntry), "输入单词、物理/医学术语或句子回车即译…");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->lookupEntry), "translate-cfg-entry");
    auto onLookupActivate = +[](GtkEntry* entry, gpointer selfPtr) {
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
    };
    g_signal_connect(this->lookupEntry, "activate", G_CALLBACK(onLookupActivate), this);
    auto onLookupKeyPress = +[](GtkWidget* widget, GdkEventKey* ev, gpointer selfPtr) -> gboolean {
        if (ev && (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter)) {
            auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
            if (self->lookupDebounceId != 0) {
                g_source_remove(self->lookupDebounceId);
                self->lookupDebounceId = 0;
            }
            const char* raw = gtk_entry_get_text(GTK_ENTRY(widget));
            if (!raw || !*raw) {
                return TRUE;
            }
            self->currentRawText = raw;
            auto cleaned = AcademicTranslate::cleanAcademicText(raw);
            self->currentCleanedText = cleaned.cleanedText;
            self->currentGranularity = cleaned.granularity;
            self->executeCurrentTranslation();
            return TRUE;
        }
        return FALSE;
    };
    g_signal_connect(this->lookupEntry, "key-press-event", G_CALLBACK(onLookupKeyPress), this);
    auto onLookupChanged = +[](GtkEditable* ed, gpointer selfPtr) {
        auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
        if (self->syncingUi || !self->visible) {
            return;
        }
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
            self->setHeaderBadge("学术速查", false, false);
            self->updateOverlayPlacement();
            return;
        }
        self->lookupDebounceId = g_timeout_add(
                360,
                +[](gpointer sp) -> gboolean {
                    auto* s = static_cast<AcademicTranslatePopover*>(sp);
                    s->lookupDebounceId = 0;
                    if (!s->visible || !s->lookupEntry) {
                        return G_SOURCE_REMOVE;
                    }
                    const char* curRaw = gtk_entry_get_text(GTK_ENTRY(s->lookupEntry));
                    if (!curRaw || !*curRaw) {
                        return G_SOURCE_REMOVE;
                    }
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
    };
    g_signal_connect(this->lookupEntry, "changed", G_CALLBACK(onLookupChanged), this);

    this->chkAutoTranslate = gtk_check_button_new_with_label("阅读模式下划词松手即翻");
    gtk_widget_set_can_focus(this->chkAutoTranslate, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->chkAutoTranslate), "translate-privacy-chk");
    auto onAutoToggled = +[](GtkToggleButton* tb, gpointer selfPtr) {
        auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
        if (self->syncingUi || !self->control || !self->control->getSettings()) return;
        auto cfg = self->control->getSettings()->getTranslateConfig();
        cfg.autoTranslateOnSelect = gtk_toggle_button_get_active(tb) != FALSE;
        self->control->getSettings()->setTranslateConfig(cfg);
    };
    g_signal_connect(this->chkAutoTranslate, "toggled", G_CALLBACK(onAutoToggled), this);

    gtk_box_pack_start(GTK_BOX(this->lookupBox), this->lookupEntry, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->lookupBox), this->chkAutoTranslate, FALSE, FALSE, 0);
    // Must show children BEFORE setting no_show_all=TRUE, otherwise show_all() skips them in GTK3!
    gtk_widget_show_all(this->lookupBox);
    gtk_widget_set_no_show_all(this->lookupBox, TRUE);
    gtk_widget_hide(this->lookupBox);
    gtk_box_pack_start(GTK_BOX(this->card), this->lookupBox, FALSE, FALSE, 0);

    // 3. Clean borderless translation body (blends directly into the card)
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
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(this->resultTextView), StudioDpi::dp(2, refWin));
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(this->resultTextView), StudioDpi::dp(2, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->resultTextView), "translate-result-view");
    this->resultBuffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(this->resultTextView));
    gtk_container_add(GTK_CONTAINER(this->resultScroll), this->resultTextView);
    gtk_box_pack_start(GTK_BOX(this->card), this->resultScroll, TRUE, TRUE, 0);

    // 4. Lightweight action footer
    this->footerBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4, refWin));
    gtk_widget_set_margin_top(this->footerBox, StudioDpi::dp(2, refWin));

    this->btnCopy = gtk_button_new_with_label("复制");
    gtk_button_set_relief(GTK_BUTTON(this->btnCopy), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnCopy, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnCopy), "translate-footer-btn");
    auto onCopyClick = +[](GtkButton*, gpointer selfPtr) {
        auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
        if (!self->currentResultText.empty()) {
            gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), self->currentResultText.c_str(),
                                   static_cast<gint>(self->currentResultText.size()));
            self->setHeaderBadge("已复制", false, true);
        }
    };
    g_signal_connect(this->btnCopy, "clicked", G_CALLBACK(onCopyClick), this);

    this->btnPinTerm = gtk_button_new_with_label("固定术语");
    gtk_button_set_relief(GTK_BUTTON(this->btnPinTerm), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnPinTerm, FALSE);
    gtk_widget_set_tooltip_text(this->btnPinTerm, "将当前词条译名固定到本地个人术语库");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnPinTerm), "translate-footer-btn");
    auto onPinTermClicked = +[](GtkButton* btn, gpointer selfPtr) {
        auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
        if (self->currentCleanedText.empty() || !self->control || !self->control->getSettings()) {
            return;
        }
        const std::string cleanTerm = AcademicTranslate::LocalAcademicStore::stripOuterPunct(self->currentCleanedText);
        if (cleanTerm.empty()) return;

        const std::string dom = "all_science";
        const std::string prefill = AcademicTranslate::LocalAcademicStore::instance().extractCleanTermMeaning(
                cleanTerm, dom, self->currentResultText);

        GtkWidget* wref = self->mainWindow ? self->mainWindow->getWindow() : nullptr;
        GtkWidget* pop = gtk_popover_new(GTK_WIDGET(btn));
        gtk_popover_set_position(GTK_POPOVER(pop), GTK_POS_TOP);
        gtk_style_context_add_class(gtk_widget_get_style_context(pop), "highlighter-opacity-popover");

        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(5, wref));
        gtk_widget_set_size_request(box, StudioDpi::dp(186, wref), -1);
        gtk_widget_set_margin_start(box, StudioDpi::dp(8, wref));
        gtk_widget_set_margin_end(box, StudioDpi::dp(8, wref));
        gtk_widget_set_margin_top(box, StudioDpi::dp(7, wref));
        gtk_widget_set_margin_bottom(box, StudioDpi::dp(7, wref));

        GtkWidget* lbl = gtk_label_new(("固定术语：" + cleanTerm).c_str());
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "hl-opacity-title");

        GtkWidget* entry = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "输入准确译名");
        gtk_entry_set_text(GTK_ENTRY(entry), prefill.c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(entry), "translate-cfg-entry");

        GtkWidget* btnOk = gtk_button_new_with_label("保存");
        gtk_style_context_add_class(gtk_widget_get_style_context(btnOk), "translate-primary-btn");

        struct PinCtx {
            AcademicTranslatePopover* self;
            GtkWidget* pop;
            GtkWidget* entry;
            std::string term;
            std::string dom;
        };
        auto* pctx = new PinCtx{self, pop, entry, cleanTerm, dom};
        auto doSavePin = +[](GtkWidget*, gpointer cp) {
            auto* c = static_cast<PinCtx*>(cp);
            const std::string zh = gtk_entry_get_text(GTK_ENTRY(c->entry));
            if (zh.empty()) return;
            const std::string docKey =
                    AcademicTranslate::DocumentContextExtractor::computeDocKey(c->self->control->getDocument());
            AcademicTranslate::DocumentContextExtractor::instance().pinTerm(docKey, c->term, zh);
            AcademicTranslate::LocalAcademicStore::instance().pinPersistentTerm(c->dom, c->term, zh);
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
    auto onMoreClick = +[](GtkButton*, gpointer selfPtr) {
        auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
        gtk_widget_hide(self->btnMoreOnlineDict);
        self->executeCurrentTranslation(/*bypassCache=*/true, /*fetchOnlineDictExtra=*/true);
    };
    g_signal_connect(this->btnMoreOnlineDict, "clicked", G_CALLBACK(onMoreClick), this);

    this->btnSaveNote = gtk_button_new_with_label("存为便签");
    gtk_widget_set_can_focus(this->btnSaveNote, FALSE);
    gtk_widget_set_tooltip_text(this->btnSaveNote, "保存为标准 PDF 页内便签");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnSaveNote), "translate-primary-btn");
    auto onSaveNoteClick = +[](GtkButton*, gpointer selfPtr) {
        auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
        if (self->currentResultText.empty() || !self->control || !self->control->getDocument()) return;
        Document* doc = self->control->getDocument();
        PageRef targetPage;
        std::optional<PdfStickyNote> prevNote;
        std::optional<PdfStickyNote> newNote;
        doc->lock();
        if (self->currentPageIdx < doc->getPageCount()) {
            targetPage = doc->getPage(self->currentPageIdx);
            PdfStickyNote note;
            note.id = makeStickyNoteId(self->currentPageIdx, self->currentAnchorRect);
            if (const auto* existing = targetPage->findStickyNoteById(note.id)) {
                prevNote = *existing;
            }
            note.anchorX1 = self->currentAnchorRect.x1;
            note.anchorY1 = self->currentAnchorRect.y1;
            note.anchorX2 = self->currentAnchorRect.x2;
            note.anchorY2 = self->currentAnchorRect.y2;
            note.x = std::clamp(std::max(self->currentAnchorRect.x1, self->currentAnchorRect.x2) + 8.0, 10.0,
                                std::max(10.0, targetPage->getWidth() - 28.0));
            note.y = std::clamp(std::min(self->currentAnchorRect.y1, self->currentAnchorRect.y2), 10.0,
                                std::max(10.0, targetPage->getHeight() - 28.0));
            note.quoteText = self->currentCleanedText;
            note.noteText = self->currentResultText;
            note.author = "Xournal++ Studio";
            note.color = Color{0xFFFFDC33U};
            note.modDate = makeModDateString();
            note.isTranslationNote = true;
            note.dirty = true;
            targetPage->addOrUpdateStickyNote(note);
            newNote = note;
        }
        doc->unlock();
        if (targetPage && newNote) {
            self->control->getUndoRedoHandler()->addUndoAction(
                    std::make_unique<StickyNoteUndoAction>(targetPage, prevNote, newNote, "添加译注便签"));
        }
        if (self->control->getWindow() && self->control->getWindow()->getXournal()) {
            gtk_widget_queue_draw(self->control->getWindow()->getXournal()->getWidget());
        }
        if (self->onNoteSaved) {
            self->onNoteSaved();
        }
        self->setHeaderBadge("已存为便签", false, true);
    };
    g_signal_connect(this->btnSaveNote, "clicked", G_CALLBACK(onSaveNoteClick), this);

    gtk_box_pack_start(GTK_BOX(this->footerBox), this->btnCopy, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->footerBox), this->btnPinTerm, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->footerBox), this->btnMoreOnlineDict, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(this->footerBox), this->btnSaveNote, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->card), this->footerBox, FALSE, FALSE, 0);

    gtk_widget_show_all(this->card);
    gtk_widget_set_no_show_all(this->resultScroll, TRUE);
    gtk_widget_set_no_show_all(this->footerBox, TRUE);
    gtk_widget_set_no_show_all(this->card, TRUE);
    gtk_widget_hide(this->card);
    gtk_overlay_add_overlay(this->overlay, this->card);
    gtk_overlay_set_overlay_pass_through(this->overlay, this->card, FALSE);
    g_signal_connect(this->overlay, "get-child-position", G_CALLBACK(onOverlayPosition), this);

    buildDockedPanel();
    syncModeAndTogglesFromSettings();
}

void AcademicTranslatePopover::buildDockedPanel() {
    if (this->dockedPanel) {
        return;
    }
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    this->dockedPanel = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(8, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedPanel), "docked-translate-panel");

    // Header: 划词翻译 + [已固定] + mode chip + unpin + close
    GtkWidget* hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5, refWin));
    GtkWidget* title = gtk_label_new("划词翻译");
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "docked-translate-title");
    GtkWidget* pill = gtk_label_new("已固定");
    gtk_style_context_add_class(gtk_widget_get_style_context(pill), "docked-pin-badge");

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

    GtkWidget* unpinBtn = gtk_button_new_with_label("取消固定");
    gtk_button_set_relief(GTK_BUTTON(unpinBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(unpinBtn, FALSE);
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

    gtk_box_pack_start(GTK_BOX(hdr), title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), pill, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(hdr), closeBtn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(hdr), unpinBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->dockedPanel), hdr, FALSE, FALSE, 0);

    // Sub-row: page label + mode chip
    GtkWidget* metaRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6, refWin));
    this->dockedPageLabel = gtk_label_new("原文");
    gtk_label_set_xalign(GTK_LABEL(this->dockedPageLabel), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedPageLabel), "docked-section-label");
    gtk_box_pack_start(GTK_BOX(metaRow), this->dockedPageLabel, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(metaRow), this->dockedModeChip, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->dockedPanel), metaRow, FALSE, FALSE, 0);

    // Georgia serif quoted original text box
    GtkWidget* srcCard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(srcCard), "docked-source-card");
    this->dockedSourceLabel = gtk_label_new("在文档中划选英文或中文即可在此实时对照翻译。");
    gtk_label_set_xalign(GTK_LABEL(this->dockedSourceLabel), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->dockedSourceLabel), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(this->dockedSourceLabel), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(this->dockedSourceLabel), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedSourceLabel), "docked-source-quote");
    gtk_box_pack_start(GTK_BOX(srcCard), this->dockedSourceLabel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->dockedPanel), srcCard, FALSE, FALSE, 0);

    // Quick markup strip inside docked panel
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
    gtk_box_pack_start(GTK_BOX(this->dockedPanel), actStrip, FALSE, FALSE, 0);

    // Translation section header + source meta
    GtkWidget* trHdr = gtk_label_new("译文");
    gtk_label_set_xalign(GTK_LABEL(trHdr), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(trHdr), "docked-section-label");
    gtk_box_pack_start(GTK_BOX(this->dockedPanel), trHdr, FALSE, FALSE, 0);

    this->dockedSourceMeta = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->dockedSourceMeta), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->dockedSourceMeta), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->dockedSourceMeta), "translate-source-meta");
    gtk_box_pack_start(GTK_BOX(this->dockedPanel), this->dockedSourceMeta, FALSE, FALSE, 0);

    // Scrollable translation result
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
    gtk_box_pack_start(GTK_BOX(this->dockedPanel), dScroll, TRUE, TRUE, 0);

    // Footer: 复制译文 / 存为便签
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
    gtk_box_pack_end(GTK_BOX(this->dockedPanel), foot, FALSE, FALSE, 0);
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
        gtk_widget_set_tooltip_text(this->btnPin, dock ? "取消固定，恢复浮动卡片" : "固定面板，跟随选区");
        gtk_widget_queue_draw(this->btnPin);
    }
    this->syncingUi = false;

    if (dock) {
        this->preDockSidebarVisible = this->control->getSettings() && this->control->getSettings()->isSidebarVisible();
        if (!this->preDockSidebarVisible) {
            this->mainWindow->setSidebarVisible(true);
        }
        if (this->card) {
            gtk_widget_hide(this->card);
        }
        buildDockedPanel();
        syncDockedPanelContent();
        this->control->getSidebar()->showDockedTranslation(this->dockedPanel);
        this->visible = true;
    } else {
        this->control->getSidebar()->hideDockedTranslation();
        if (!this->preDockSidebarVisible) {
            this->mainWindow->setSidebarVisible(false);
        }
        if (reopenFloating && this->visible && this->card) {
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

    GtkRequisition nat{};
    gtk_widget_get_preferred_size(widget, nullptr, &nat);

    const bool isWord = (self->currentGranularity == AcademicTranslate::SelectionGranularity::WordOrTerm) &&
                        !self->lastWasLookupOnly;
    const int pad = StudioDpi::dp(12.0, wref);
    const int gap = StudioDpi::dp(12.0, wref);
    const int hudH = StudioDpi::dp(56.0, wref);

    // Dynamically clamp scroll height so card + footer actions stay fully inside low-res / short viewports
    if (self->resultScroll) {
        const int dynMaxScrollH = std::clamp(vp.height - StudioDpi::dp(148.0, wref),
                                             StudioDpi::dp(84.0, wref), StudioDpi::dp(260.0, wref));
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(self->resultScroll), dynMaxScrollH);
        gtk_widget_get_preferred_size(widget, nullptr, &nat);
    }

    const int targetW = StudioDpi::dp(isWord ? 300.0 : 372.0, wref);
    const int minAllowedW = std::min(StudioDpi::dp(236.0, wref), std::max(180, vp.width - 2 * pad));
    const int maxAllowedW = std::max(minAllowedW, std::min(vp.width - 2 * pad, static_cast<int>(vp.width * 0.62)));
    const int w = std::clamp(targetW, minAllowedW, maxAllowedW);
    const bool hasResult = self->resultScroll && gtk_widget_get_visible(self->resultScroll);
    const int minH = StudioDpi::dp(hasResult ? 96.0 : 56.0, wref);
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

    if (self->pinnedRight) {
        alloc->x = std::max(minX, vp.x + vp.width - w - StudioDpi::dp(14.0, wref));
        alloc->y = minY;
        return TRUE;
    }
    if (self->hasManualPos) {
        alloc->x = std::clamp(self->manualX, minX, maxX);
        alloc->y = std::clamp(self->manualY, minY, maxY);
        return TRUE;
    }
    if (self->lastWasLookupOnly) {
        alloc->x = std::max(minX, vp.x + vp.width - w - StudioDpi::dp(14.0, wref));
        alloc->y = minY;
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
        // If full height doesn't fit without covering `sel`, shrink result scroll height to fit below or above cleanly
        const int bestVertSpace = std::max(spaceBelow, spaceAbove);
        if (self->resultScroll && bestVertSpace > StudioDpi::dp(64.0, wref)) {
            const int chromeH = std::max(0, h - gtk_widget_get_allocated_height(self->resultScroll));
            const int shrunkScroll =
                    std::clamp(bestVertSpace - chromeH - StudioDpi::dp(8.0, wref), StudioDpi::dp(64.0, wref),
                               StudioDpi::dp(240.0, wref));
            gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(self->resultScroll), shrunkScroll);
            GtkRequisition nat2{};
            gtk_widget_get_preferred_size(widget, nullptr, &nat2);
            const int h2 = std::min(nat2.height, bestVertSpace);
            alloc->height = std::max(StudioDpi::dp(56.0, wref), h2);
            alloc->x = std::clamp(sel.x, minX, maxX);
            if (spaceBelow >= spaceAbove) {
                alloc->y = std::clamp(sel.y + sel.height + gap, minY, std::max(minY, vp.y + vp.height - alloc->height - pad));
            } else {
                alloc->y = std::clamp(sel.y - gap - alloc->height, minY, maxY);
            }
            return TRUE;
        }
        if (spaceBelow >= spaceAbove) {
            alloc->x = std::clamp(sel.x, minX, maxX);
            alloc->y = std::clamp(sel.y + sel.height + gap, minY, maxY);
            return TRUE;
        }
        alloc->x = std::clamp(sel.x, minX, maxX);
        alloc->y = std::clamp(sel.y - gap - h, minY, maxY);
        return TRUE;
    }
    alloc->x = std::clamp(self->anchorWidgetX + gap, minX, maxX);
    alloc->y = std::clamp(self->anchorWidgetY + gap, minY, maxY);
    return TRUE;
}

void AcademicTranslatePopover::refreshDpiMetrics() {
    GtkWidget* wref = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    if (this->card) {
        gtk_box_set_spacing(GTK_BOX(this->card), StudioDpi::dp(6.0, wref));
    }
    if (this->headerRow) {
        gtk_box_set_spacing(GTK_BOX(this->headerRow), StudioDpi::dp(4.0, wref));
    }
    if (this->lookupBox) {
        gtk_box_set_spacing(GTK_BOX(this->lookupBox), StudioDpi::dp(5.0, wref));
    }
    if (this->footerBox) {
        gtk_box_set_spacing(GTK_BOX(this->footerBox), StudioDpi::dp(4.0, wref));
        gtk_widget_set_margin_top(this->footerBox, StudioDpi::dp(2.0, wref));
    }
    if (this->resultTextView) {
        const int p2 = StudioDpi::dp(2.0, wref);
        gtk_text_view_set_pixels_above_lines(GTK_TEXT_VIEW(this->resultTextView), p2);
        gtk_text_view_set_pixels_below_lines(GTK_TEXT_VIEW(this->resultTextView), p2);
        gtk_text_view_set_left_margin(GTK_TEXT_VIEW(this->resultTextView), p2);
        gtk_text_view_set_right_margin(GTK_TEXT_VIEW(this->resultTextView), StudioDpi::dp(4.0, wref));
        gtk_text_view_set_top_margin(GTK_TEXT_VIEW(this->resultTextView), p2);
        gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(this->resultTextView), p2);
    }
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
        if (isOffline) {
            gtk_style_context_add_class(sc, "local-offline");
        } else {
            gtk_style_context_remove_class(sc, "local-offline");
        }
    }
    if (this->btnPin) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->btnPin), this->pinnedRight);
        gtk_widget_set_tooltip_text(this->btnPin,
                                    this->pinnedRight ? "取消固定，恢复浮动卡片" : "固定面板，跟随选区");
        gtk_widget_queue_draw(this->btnPin);
    }
    syncDockedPanelContent();
    if (this->selHlDot) {
        gtk_widget_queue_draw(this->selHlDot);
    }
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
    gtk_label_set_text(GTK_LABEL(this->headerTitleLabel), text.c_str());
    GtkStyleContext* sc = gtk_widget_get_style_context(this->headerTitleLabel);
    gtk_style_context_remove_class(sc, "status-err");
    gtk_style_context_remove_class(sc, "status-ok");
    if (isError) {
        gtk_style_context_add_class(sc, "status-err");
    } else if (isOk) {
        gtk_style_context_add_class(sc, "status-ok");
    }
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
    if (cfg.provider.empty()) {
        cfg.provider = "smart_free";
    }
    if (cfg.domainGlossary.empty()) {
        cfg.domainGlossary = "all_science";
    }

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
                              : (cfg.provider == "offline_local" ? "离线词块释义" : "译文"));
    setSourceMeta(cfg.provider == "offline_local" ? "来源：离线词块释义" : "正在翻译…");
    gtk_widget_set_visible(this->btnPinTerm, isWordTerm && hasAsciiLetter);
    gtk_widget_set_visible(this->btnCopy, true);
    gtk_widget_set_visible(this->btnSaveNote, !this->lastWasLookupOnly);
    if (this->btnMoreOnlineDict) {
        gtk_widget_hide(this->btnMoreOnlineDict);
    }
    updateOverlayPlacement();

    auto sourceTagHolder = std::make_shared<std::string>("");
    AcademicTranslate::TranslationCallbackBundle cbs;
    cbs.onSourceInfo = [sourceTagHolder](const std::string& badge) {
        if (!badge.empty()) {
            *sourceTagHolder = badge;
        }
    };
    cbs.onDelta = [this](const std::string& delta) { appendResultDelta(delta); };
    cbs.onDone = [this, sourceTagHolder, isWordTerm, fetchOnlineDictExtra, prov = cfg.provider](
                         const std::string& full, bool) {
        if (this->currentResultText != full) {
            setResultText(full);
        }
        const std::string srcLabel = sourceTagHolder->empty()
                                             ? (prov == "offline_local" ? "离线词块释义" : "在线翻译")
                                             : *sourceTagHolder;
        setHeaderBadge(isWordTerm ? this->currentCleanedText : (prov == "offline_local" ? "离线词块释义" : "译文"),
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
    if (this->pinnedRight && this->dockedPanel) {
        syncDockedPanelContent();
        if (this->control && this->control->getSidebar() &&
            !this->control->getSidebar()->isDockedTranslationActive()) {
            this->control->getSidebar()->showDockedTranslation(this->dockedPanel);
        }
        if (this->card) gtk_widget_hide(this->card);
    } else {
        gtk_widget_show(this->card);
        updateOverlayPlacement();
    }
    executeCurrentTranslation();
}

void AcademicTranslatePopover::showVisionSelection(size_t pageIdx, size_t pdfPageNr, const std::string&,
                                                   const std::string& fallbackText, const XojPdfRectangle& anchorRect,
                                                   int widgetX, int widgetY) {
    if (!fallbackText.empty()) {
        showForSelection(pageIdx, pdfPageNr, fallbackText, anchorRect, widgetX, widgetY);
        return;
    }
    ensureScrollListeners();
    this->lastWasLookupOnly = false;
    this->hasManualPos = false;
    this->currentPageIdx = pageIdx;
    this->currentPdfPageNr = pdfPageNr;
    this->currentAnchorRect = anchorRect;
    this->anchorWidgetX = widgetX;
    this->anchorWidgetY = widgetY;
    gtk_widget_hide(this->lookupBox);
    if (this->selectionActionBox) {
        gtk_widget_hide(this->selectionActionBox);
    }
    setSourceMeta("");
    gtk_widget_show(this->resultScroll);
    gtk_widget_hide(this->footerBox);
    setHeaderBadge("纯图像选区", false, false);
    setResultText("当前免 Key 模式仅支持文字划选与词库查询；请直接划选公式周围的文字。");
    this->visible = true;
    gtk_widget_show(this->card);
    updateOverlayPlacement();
}

void AcademicTranslatePopover::showSettingsOnly() {
    ensureScrollListeners();
    if (this->lookupDebounceId != 0) {
        g_source_remove(this->lookupDebounceId);
        this->lookupDebounceId = 0;
    }
    this->lastWasLookupOnly = true;
    this->hasManualPos = false;
    this->currentCleanedText.clear();
    this->currentResultText.clear();
    syncModeAndTogglesFromSettings();
    this->syncingUi = true;
    gtk_entry_set_text(GTK_ENTRY(this->lookupEntry), "");
    this->syncingUi = false;
    setHeaderBadge("学术速查", false, false);
    setSourceMeta("");
    setResultText("");
    if (this->selectionActionBox) {
        gtk_widget_hide(this->selectionActionBox);
    }
    gtk_widget_show(this->lookupBox);
    gtk_widget_hide(this->resultScroll);
    gtk_widget_hide(this->footerBox);
    gtk_widget_hide(this->btnPinTerm);
    gtk_widget_hide(this->btnMoreOnlineDict);
    gtk_widget_hide(this->btnSaveNote);
    this->visible = true;
    gtk_widget_show(this->card);
    updateOverlayPlacement();
    gtk_widget_grab_focus(this->lookupEntry);
}

void AcademicTranslatePopover::hide() {
    if (this->lookupDebounceId != 0) {
        g_source_remove(this->lookupDebounceId);
        this->lookupDebounceId = 0;
    }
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
