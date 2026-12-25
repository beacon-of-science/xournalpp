#include "AcademicTranslatePopover.h"

#include <algorithm>
#include <ctime>
#include <sstream>

#include "control/Control.h"
#include "control/settings/Settings.h"
#include "gui/MainWindow.h"
#include "gui/PageView.h"
#include "gui/XournalView.h"
#include "gui/scroll/ScrollHandling.h"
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
    this->engine.cancel();
    disconnectScrollListeners();
}

void AcademicTranslatePopover::setOnNoteSaved(std::function<void()> cb) { this->onNoteSaved = std::move(cb); }

void AcademicTranslatePopover::buildUi() {
    this->card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_name(this->card, "academicTranslateCard");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->card), "translate-popover-card");
    gtk_widget_set_size_request(this->card, 400, -1);

    // Header row: provider selector + status + config + pin + close
    GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    this->providerCombo = gtk_combo_box_text_new();
    gtk_widget_set_can_focus(this->providerCombo, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->providerCombo), "translate-provider-combo");
    for (const auto& p: AcademicTranslate::getProviderPresets()) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(this->providerCombo), p.id, p.displayName);
    }
    g_signal_connect(this->providerCombo, "changed",
                     G_CALLBACK(+[](GtkComboBox*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->syncingCombo) {
                             return;
                         }
                         const char* id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->providerCombo));
                         if (!id) {
                             return;
                         }
                         Settings* s = self->control->getSettings();
                         auto cfg = s->getTranslateConfig();
                         cfg.provider = id;
                         const auto& preset = AcademicTranslate::findProviderPreset(cfg.provider);
                         cfg.textModel = preset.defaultTextModel;
                         cfg.visionModel = preset.defaultVisionModel;
                         if (cfg.provider == "custom_openai" && cfg.customApiBase.empty()) {
                             cfg.customApiBase = preset.defaultBaseUrl;
                         }
                         s->setTranslateConfig(cfg);
                         self->refreshConfigFieldsFromSettings();
                         self->updateProviderFieldVisibility();
                         if (!self->lastWasSettingsOnly &&
                             (!self->currentCleanedText.empty() || !self->currentVisionBase64.empty())) {
                             self->executeCurrentTranslation();
                         }
                     }),
                     this);

    this->btnConfigToggle = gtk_toggle_button_new_with_label("设置");
    gtk_button_set_relief(GTK_BUTTON(this->btnConfigToggle), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnConfigToggle, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnConfigToggle), "translate-mini-btn");
    g_signal_connect(this->btnConfigToggle, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         const bool open = gtk_toggle_button_get_active(tb) != FALSE;
                         if (open) {
                             self->refreshConfigFieldsFromSettings();
                             self->updateProviderFieldVisibility();
                         }
                         gtk_revealer_set_reveal_child(GTK_REVEALER(self->configRevealer), open);
                     }),
                     this);

    this->btnPin = gtk_toggle_button_new_with_label("钉住");
    gtk_button_set_relief(GTK_BUTTON(this->btnPin), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnPin, FALSE);
    gtk_widget_set_tooltip_text(this->btnPin, "钉住在窗口右侧对照阅读");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnPin), "translate-mini-btn");
    g_signal_connect(this->btnPin, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         self->pinnedRight = gtk_toggle_button_get_active(tb) != FALSE;
                         self->updateOverlayPlacement();
                     }),
                     this);

    GtkWidget* btnClose = gtk_button_new_with_label("×");
    gtk_button_set_relief(GTK_BUTTON(btnClose), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(btnClose, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(btnClose), "translate-close-btn");
    g_signal_connect(btnClose, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<AcademicTranslatePopover*>(selfPtr)->hide();
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(header), this->providerCombo, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnConfigToggle, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), this->btnPin, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), btnClose, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->card), header, FALSE, FALSE, 0);

    // Privacy scope bar: local/online badge + paper context toggle
    GtkWidget* privacyRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(privacyRow), "translate-privacy-bar");
    this->privacyBadgeLabel = gtk_label_new("联网服务 · 仅发送选区");
    gtk_label_set_xalign(GTK_LABEL(this->privacyBadgeLabel), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(this->privacyBadgeLabel), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->privacyBadgeLabel), "translate-privacy-badge");

    this->chkIncludeContext = gtk_check_button_new_with_label("附带论文语境");
    gtk_widget_set_can_focus(this->chkIncludeContext, FALSE);
    gtk_widget_set_tooltip_text(this->chkIncludeContext,
                                "开启后会附带首页摘要与当前邻段消解多义词；关闭后仅发送当前选区");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->chkIncludeContext), "translate-privacy-chk");
    g_signal_connect(this->chkIncludeContext, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->syncingCombo || !self->control || !self->control->getSettings()) {
                             return;
                         }
                         auto cfg = self->control->getSettings()->getTranslateConfig();
                         cfg.includePaperContext = gtk_toggle_button_get_active(tb) != FALSE;
                         self->control->getSettings()->setTranslateConfig(cfg);
                         self->updatePrivacyBar();
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(privacyRow), this->privacyBadgeLabel, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(privacyRow), this->chkIncludeContext, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->card), privacyRow, FALSE, FALSE, 0);

    // Compact controls row: domain glossary selector + quick auto-translate toggle + force-retranslate
    GtkWidget* toolRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    this->domainCombo = gtk_combo_box_text_new();
    gtk_widget_set_can_focus(this->domainCombo, FALSE);
    gtk_widget_set_tooltip_text(this->domainCombo, "选择学科专业术语库（EEG/脑机接口、AI、高数物理）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->domainCombo), "translate-provider-combo");
    for (const auto& d: AcademicTranslate::getDomainGlossaryPresets()) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(this->domainCombo), d.id, d.displayName);
    }
    g_signal_connect(this->domainCombo, "changed",
                     G_CALLBACK(+[](GtkComboBox*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->syncingCombo || !self->control || !self->control->getSettings()) {
                             return;
                         }
                         const char* id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->domainCombo));
                         if (!id) return;
                         auto cfg = self->control->getSettings()->getTranslateConfig();
                         cfg.domainGlossary = id;
                         self->control->getSettings()->setTranslateConfig(cfg);
                         if (!self->lastWasSettingsOnly &&
                             (!self->currentCleanedText.empty() || !self->currentVisionBase64.empty())) {
                             self->executeCurrentTranslation();
                         }
                     }),
                     this);

    this->chkQuickAutoTranslate = gtk_check_button_new_with_label("划词即翻");
    gtk_widget_set_can_focus(this->chkQuickAutoTranslate, FALSE);
    gtk_widget_set_tooltip_text(this->chkQuickAutoTranslate, "阅读模式下松开鼠标选区后直接弹出译文");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->chkQuickAutoTranslate), "translate-privacy-chk");
    g_signal_connect(this->chkQuickAutoTranslate, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->syncingCombo || !self->control || !self->control->getSettings()) {
                             return;
                         }
                         const bool on = gtk_toggle_button_get_active(tb) != FALSE;
                         auto cfg = self->control->getSettings()->getTranslateConfig();
                         cfg.autoTranslateOnSelect = on;
                         self->control->getSettings()->setTranslateConfig(cfg);
                         if (self->chkAutoTranslate) {
                             gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->chkAutoTranslate), on);
                         }
                     }),
                     this);

    this->btnRetranslate = gtk_button_new_with_label("重译");
    gtk_button_set_relief(GTK_BUTTON(this->btnRetranslate), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->btnRetranslate, FALSE);
    gtk_widget_set_tooltip_text(this->btnRetranslate, "跳过本地缓存重新请求翻译");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnRetranslate), "translate-mini-btn");
    g_signal_connect(this->btnRetranslate, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (!self->lastWasSettingsOnly &&
                             (!self->currentCleanedText.empty() || !self->currentVisionBase64.empty())) {
                             self->executeCurrentTranslation(/*bypassCache=*/true);
                         }
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(toolRow), this->domainCombo, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(toolRow), this->chkQuickAutoTranslate, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolRow), this->btnRetranslate, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->card), toolRow, FALSE, FALSE, 0);

    // Status pill row wrapped in an invisible event box so dragging it repositions the floating card
    GtkWidget* dragHandle = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(dragHandle), FALSE);
    gtk_widget_add_events(dragHandle, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
    g_signal_connect(dragHandle, "button-press-event", G_CALLBACK(onDragPress), this);
    g_signal_connect(dragHandle, "motion-notify-event", G_CALLBACK(onDragMotion), this);
    g_signal_connect(dragHandle, "button-release-event", G_CALLBACK(onDragRelease), this);

    this->statusLabel = gtk_label_new("就绪");
    gtk_label_set_xalign(GTK_LABEL(this->statusLabel), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->statusLabel), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->statusLabel), "translate-status-label");
    gtk_container_add(GTK_CONTAINER(dragHandle), this->statusLabel);
    gtk_box_pack_start(GTK_BOX(this->card), dragHandle, FALSE, FALSE, 0);

    // Collapsible inline settings pane (DPAPI encrypted secrets)
    this->configRevealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(this->configRevealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    gtk_revealer_set_transition_duration(GTK_REVEALER(this->configRevealer), 180);

    GtkWidget* cfgBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(cfgBox), "translate-config-box");

    auto makeField = [&](const char* title, GtkWidget** outLbl, GtkWidget** outEntry, bool secret) {
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* lbl = gtk_label_new(title);
        gtk_widget_set_size_request(lbl, 86, -1);
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "translate-cfg-lbl");
        GtkWidget* entry = gtk_entry_new();
        gtk_widget_set_hexpand(entry, TRUE);
        if (secret) {
            gtk_entry_set_visibility(GTK_ENTRY(entry), FALSE);
        }
        gtk_style_context_add_class(gtk_widget_get_style_context(entry), "translate-cfg-entry");
        gtk_box_pack_start(GTK_BOX(row), lbl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(row), entry, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(cfgBox), row, FALSE, FALSE, 0);
        if (outLbl) *outLbl = lbl;
        if (outEntry) *outEntry = entry;
        return row;
    };

    makeField("API Key", &this->lblKeyA, &this->entryKeyA, true);
    makeField("应用密钥", &this->lblKeyB, &this->entryKeyB, true);
    this->lblModelRow = makeField("文本模型", nullptr, &this->entryTextModel, false);
    makeField("视觉模型", nullptr, &this->entryVisionModel, false);
    makeField("接口地址", nullptr, &this->entryBaseUrl, false);

    this->chkAutoTranslate = gtk_check_button_new_with_label("阅读模式下划词松手直接自动翻译");
    gtk_widget_set_can_focus(this->chkAutoTranslate, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->chkAutoTranslate), "translate-cfg-chk");
    gtk_box_pack_start(GTK_BOX(cfgBox), this->chkAutoTranslate, FALSE, FALSE, 2);

    this->lblConfigHint = gtk_label_new("密钥通过 Windows DPAPI 本机加密保存，绝不明文落盘。");
    gtk_label_set_xalign(GTK_LABEL(this->lblConfigHint), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->lblConfigHint), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->lblConfigHint), "translate-cfg-hint");
    gtk_box_pack_start(GTK_BOX(cfgBox), this->lblConfigHint, FALSE, FALSE, 0);

    GtkWidget* btnSaveCfg = gtk_button_new_with_label("加密保存并翻译");
    gtk_widget_set_can_focus(btnSaveCfg, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(btnSaveCfg), "translate-primary-btn");
    g_signal_connect(btnSaveCfg, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         self->saveConfigFieldsToSettings();
                         gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->btnConfigToggle), FALSE);
                         if (!self->lastWasSettingsOnly &&
                             (!self->currentCleanedText.empty() || !self->currentVisionBase64.empty())) {
                             self->executeCurrentTranslation();
                         } else {
                             self->setStatusBadge("配置已加密保存", false, true);
                         }
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(cfgBox), btnSaveCfg, FALSE, FALSE, 2);

    gtk_container_add(GTK_CONTAINER(this->configRevealer), cfgBox);
    gtk_box_pack_start(GTK_BOX(this->card), this->configRevealer, FALSE, FALSE, 0);

    // Optional collapsible source snippet + vision preview image
    this->visionPreviewImage = gtk_image_new();
    gtk_widget_set_no_show_all(this->visionPreviewImage, TRUE);
    gtk_box_pack_start(GTK_BOX(this->card), this->visionPreviewImage, FALSE, FALSE, 0);

    this->sourceExpander = gtk_expander_new("查看清洗后的原文");
    gtk_widget_set_can_focus(this->sourceExpander, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->sourceExpander), "translate-source-exp");
    this->sourceLabel = gtk_label_new("");
    gtk_label_set_line_wrap(GTK_LABEL(this->sourceLabel), TRUE);
    gtk_label_set_xalign(GTK_LABEL(this->sourceLabel), 0.0f);
    gtk_label_set_selectable(GTK_LABEL(this->sourceLabel), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->sourceLabel), "translate-source-text");
    gtk_container_add(GTK_CONTAINER(this->sourceExpander), this->sourceLabel);
    gtk_box_pack_start(GTK_BOX(this->card), this->sourceExpander, FALSE, FALSE, 0);

    // Scrollable streaming translation output (compact natural height, scrolls cleanly above 340px)
    GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 340);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);

    this->resultTextView = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(this->resultTextView), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(this->resultTextView), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(this->resultTextView), FALSE);
    gtk_text_view_set_pixels_above_lines(GTK_TEXT_VIEW(this->resultTextView), 3);
    gtk_text_view_set_pixels_below_lines(GTK_TEXT_VIEW(this->resultTextView), 3);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(this->resultTextView), 12);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(this->resultTextView), 12);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(this->resultTextView), 12);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(this->resultTextView), 12);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->resultTextView), "translate-result-view");
    this->resultBuffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(this->resultTextView));
    gtk_container_add(GTK_CONTAINER(scroll), this->resultTextView);
    gtk_box_pack_start(GTK_BOX(this->card), scroll, TRUE, TRUE, 0);

    // Action footer
    GtkWidget* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    this->btnCopy = gtk_button_new_with_label("复制译文");
    gtk_widget_set_can_focus(this->btnCopy, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnCopy), "translate-footer-btn");
    g_signal_connect(this->btnCopy, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (!self->currentResultText.empty()) {
                             gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                                                    self->currentResultText.c_str(),
                                                    static_cast<gint>(self->currentResultText.size()));
                             self->setStatusBadge("译文已复制到剪贴板", false, true);
                         }
                     }),
                     this);

    this->btnPinTerm = gtk_button_new_with_label("固定术语");
    gtk_widget_set_can_focus(this->btnPinTerm, FALSE);
    gtk_widget_set_tooltip_text(this->btnPinTerm, "将当前词条译法加入本篇文献术语表");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnPinTerm), "translate-footer-btn");
    g_signal_connect(this->btnPinTerm, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->currentCleanedText.empty() || self->currentResultText.empty()) {
                             return;
                         }
                         std::string shortZh = self->currentResultText;
                         const size_t nl = shortZh.find('\n');
                         if (nl != std::string::npos) {
                             shortZh = shortZh.substr(0, nl);
                         }
                         const std::string docKey =
                                 AcademicTranslate::DocumentContextExtractor::computeDocKey(self->control->getDocument());
                         AcademicTranslate::DocumentContextExtractor::instance().pinTerm(
                                 docKey, self->currentCleanedText, shortZh);
                         if (self->control && self->control->getSettings()) {
                             const std::string dom =
                                     self->control->getSettings()->getTranslateConfig().domainGlossary;
                             AcademicTranslate::LocalAcademicStore::instance().pinPersistentTerm(
                                     dom, self->currentCleanedText, shortZh);
                         }
                         self->setStatusBadge("已永久固定术语：" + self->currentCleanedText, false, true);
                     }),
                     this);

    this->btnSaveNote = gtk_button_new_with_label("存为页内便签");
    gtk_widget_set_can_focus(this->btnSaveNote, FALSE);
    gtk_widget_set_tooltip_text(this->btnSaveNote, "以标准 PDF /Subtype /Text 便签保存（Ctrl+S 写回原 PDF）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->btnSaveNote), "translate-primary-btn");
    g_signal_connect(this->btnSaveNote, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<AcademicTranslatePopover*>(selfPtr);
                         if (self->currentResultText.empty() || !self->control || !self->control->getDocument()) {
                             return;
                         }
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
                             note.x = std::clamp(std::max(self->currentAnchorRect.x1, self->currentAnchorRect.x2) + 8.0,
                                                 10.0, std::max(10.0, targetPage->getWidth() - 28.0));
                             note.y = std::clamp(std::min(self->currentAnchorRect.y1, self->currentAnchorRect.y2),
                                                 10.0, std::max(10.0, targetPage->getHeight() - 28.0));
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
                         self->setStatusBadge("已添加页内便签（按 Ctrl+S 写回原 PDF）", false, true);
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(footer), this->btnCopy, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(footer), this->btnPinTerm, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(footer), this->btnSaveNote, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->card), footer, FALSE, FALSE, 0);

    gtk_widget_show_all(this->card);
    gtk_widget_set_no_show_all(this->card, TRUE);
    gtk_widget_hide(this->card);
    gtk_overlay_add_overlay(this->overlay, this->card);
    gtk_overlay_set_overlay_pass_through(this->overlay, this->card, FALSE);
    g_signal_connect(this->overlay, "get-child-position", G_CALLBACK(onOverlayPosition), this);

    refreshConfigFieldsFromSettings();
    updateProviderFieldVisibility();
}

void AcademicTranslatePopover::ensureScrollListeners() {
    if (this->hAdjWatched || this->vAdjWatched || !this->mainWindow) {
        return;
    }
    XournalView* xoj = this->mainWindow->getXournal();
    if (!xoj || !xoj->getWidget()) {
        return;
    }
    GtkWidget* sw = gtk_widget_get_ancestor(xoj->getWidget(), GTK_TYPE_SCROLLED_WINDOW);
    if (!sw) {
        return;
    }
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
    if (self->visible && !self->pinnedRight && !self->hasManualPos && !self->lastWasSettingsOnly) {
        self->updateOverlayPlacement();
    }
}

gboolean AcademicTranslatePopover::onDragPress(GtkWidget*, GdkEventButton* ev, gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (!ev || ev->button != 1) {
        return FALSE;
    }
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
    if (!self->dragging || !ev) {
        return FALSE;
    }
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
    outVpRect = {0, 72, std::max(320, ow), std::max(240, oh - 72)};
    outSelRect = {this->anchorWidgetX, this->anchorWidgetY, 12, 18};

    if (!this->mainWindow || !this->overlay) {
        return false;
    }
    XournalView* xoj = this->mainWindow->getXournal();
    if (!xoj || !xoj->getWidget()) {
        return false;
    }
    GtkWidget* sw = gtk_widget_get_ancestor(xoj->getWidget(), GTK_TYPE_SCROLLED_WINDOW);
    if (!sw) {
        return false;
    }
    int vpX = 0;
    int vpY = 0;
    if (gtk_widget_translate_coordinates(sw, GTK_WIDGET(this->overlay), 0, 0, &vpX, &vpY)) {
        const int vpW = gtk_widget_get_allocated_width(sw);
        const int vpH = gtk_widget_get_allocated_height(sw);
        if (vpW > 100 && vpH > 100) {
            outVpRect = {vpX, vpY, vpW, vpH};
        }
    }

    if (this->lastWasSettingsOnly) {
        return false;
    }
    XojPageView* pv = xoj->getViewFor(this->currentPageIdx);
    ScrollHandling* sh = xoj->getScrollHandling();
    if (!pv || !sh) {
        return false;
    }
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

    int ox = sx;
    int oy = sy;
    if (gtk_widget_translate_coordinates(sw, GTK_WIDGET(this->overlay), sx, sy, &ox, &oy)) {
        outSelRect = {ox, oy, selW, selH};
        return true;
    }
    return false;
}

gboolean AcademicTranslatePopover::onOverlayPosition(GtkOverlay*, GtkWidget* widget, GdkRectangle* alloc,
                                                     gpointer userData) {
    auto* self = static_cast<AcademicTranslatePopover*>(userData);
    if (widget != self->card || !self->visible) {
        return FALSE;
    }
    GdkRectangle sel{};
    GdkRectangle vp{};
    const bool hasSelRect = self->computeSelectionOverlayGeometry(sel, vp);

    GtkRequisition nat{};
    gtk_widget_get_preferred_size(widget, nullptr, &nat);

    const bool isWord = (self->currentGranularity == AcademicTranslate::SelectionGranularity::WordOrTerm) &&
                        !self->lastWasSettingsOnly;
    const int targetW = isWord ? 440 : 520;
    const int maxAllowedW = std::max(380, static_cast<int>(vp.width * 0.46));
    const int w = std::clamp(std::max(targetW, nat.width), 380, maxAllowedW);
    const int h = std::max(140, std::min(nat.height, std::max(160, vp.height - 40)));

    const int pad = 16;
    const int gap = 16;
    const int hudH = 72;
    const int minX = vp.x + pad;
    const int maxX = std::max(minX, vp.x + vp.width - w - pad);
    const int minY = vp.y + pad;
    const int maxY = std::max(minY, vp.y + vp.height - h - pad);
    const int maxYSafeHud = std::max(minY, vp.y + vp.height - hudH - h);

    alloc->width = w;
    alloc->height = h;

    // A. Pinned right edge or settings-only mode: neatly dock at viewport top-right
    if (self->pinnedRight || self->lastWasSettingsOnly) {
        alloc->x = std::max(minX, vp.x + vp.width - w - 20);
        alloc->y = minY;
        return TRUE;
    }

    // B. User manually dragged this floating card
    if (self->hasManualPos) {
        alloc->x = std::clamp(self->manualX, minX, maxX);
        alloc->y = std::clamp(self->manualY, minY, maxY);
        return TRUE;
    }

    // C. Smart 4-way placement right beside the selected text (never obscures the selection itself)
    if (hasSelRect) {
        const int spaceRight = (vp.x + vp.width - pad) - (sel.x + sel.width + gap);
        const int spaceLeft = (sel.x - gap) - (vp.x + pad);
        const int spaceBelow = (vp.y + vp.height - pad) - (sel.y + sel.height + 12);
        const int spaceAbove = (sel.y - 12) - (vp.y + pad);

        if (spaceRight >= w) {
            // 1. Prefer right side horizontally aligned with the selected text
            alloc->x = sel.x + sel.width + gap;
            alloc->y = std::clamp(sel.y - 8, minY, maxYSafeHud);
            return TRUE;
        }
        if (spaceLeft >= w) {
            // 2. Fallback left side (e.g. right column in two-column papers)
            alloc->x = sel.x - gap - w;
            alloc->y = std::clamp(sel.y - 8, minY, maxYSafeHud);
            return TRUE;
        }
        if (spaceBelow >= h || spaceBelow >= spaceAbove) {
            // 3. Directly below the selected text
            alloc->x = std::clamp(sel.x, minX, maxX);
            alloc->y = std::clamp(sel.y + sel.height + 12, minY, maxY);
            return TRUE;
        }
        // 4. Directly above the selected text
        alloc->x = std::clamp(sel.x, minX, maxX);
        alloc->y = std::clamp(sel.y - 12 - h, minY, maxY);
        return TRUE;
    }

    // Fallback using pointer release anchor clamped safely inside canvas viewport
    int x = self->anchorWidgetX + 12;
    int y = self->anchorWidgetY + 12;
    if (x > maxX) {
        x = maxX;
    }
    if (y > maxY) {
        y = std::max(minY, self->anchorWidgetY - h - 12);
    }
    alloc->x = std::clamp(x, minX, maxX);
    alloc->y = std::clamp(y, minY, maxY);
    return TRUE;
}

void AcademicTranslatePopover::updateOverlayPlacement() {
    if (this->overlay && this->visible) {
        gtk_widget_queue_allocate(GTK_WIDGET(this->overlay));
    }
}

void AcademicTranslatePopover::refreshConfigFieldsFromSettings() {
    if (!this->control || !this->control->getSettings()) {
        return;
    }
    const auto& cfg = this->control->getSettings()->getTranslateConfig();
    this->syncingCombo = true;
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(this->providerCombo), cfg.provider.c_str());
    if (this->domainCombo) {
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(this->domainCombo),
                                    cfg.domainGlossary.empty() ? "eeg_bci" : cfg.domainGlossary.c_str());
    }
    if (this->chkQuickAutoTranslate) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->chkQuickAutoTranslate), cfg.autoTranslateOnSelect);
    }
    if (this->chkIncludeContext) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->chkIncludeContext), cfg.includePaperContext);
    }
    this->syncingCombo = false;

    const auto& preset = AcademicTranslate::findProviderPreset(cfg.provider);
    if (cfg.provider == "baidu") {
        gtk_entry_set_text(GTK_ENTRY(this->entryKeyA), cfg.baiduAppId.c_str());
        std::string dec;
        const bool ok = TranslateCrypto::decryptSecret(cfg.baiduSecretEnc, dec);
        gtk_entry_set_text(GTK_ENTRY(this->entryKeyB), ok ? dec.c_str() : "");
        TranslateCrypto::secureZero(dec);
    } else if (cfg.provider == "youdao") {
        gtk_entry_set_text(GTK_ENTRY(this->entryKeyA), cfg.youdaoAppKey.c_str());
        std::string dec;
        const bool ok = TranslateCrypto::decryptSecret(cfg.youdaoSecretEnc, dec);
        gtk_entry_set_text(GTK_ENTRY(this->entryKeyB), ok ? dec.c_str() : "");
        TranslateCrypto::secureZero(dec);
    } else {
        std::string dec;
        const bool ok = TranslateCrypto::decryptSecret(cfg.llmApiKeyEnc, dec);
        gtk_entry_set_text(GTK_ENTRY(this->entryKeyA), ok ? dec.c_str() : "");
        TranslateCrypto::secureZero(dec);
        gtk_entry_set_text(GTK_ENTRY(this->entryKeyB), "");
    }
    gtk_entry_set_text(GTK_ENTRY(this->entryTextModel),
                       cfg.textModel.empty() ? preset.defaultTextModel : cfg.textModel.c_str());
    gtk_entry_set_text(GTK_ENTRY(this->entryVisionModel),
                       cfg.visionModel.empty() ? preset.defaultVisionModel : cfg.visionModel.c_str());
    gtk_entry_set_text(GTK_ENTRY(this->entryBaseUrl),
                       cfg.customApiBase.empty() ? preset.defaultBaseUrl : cfg.customApiBase.c_str());
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->chkAutoTranslate), cfg.autoTranslateOnSelect);
}

void AcademicTranslatePopover::updateProviderFieldVisibility() {
    const char* id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(this->providerCombo));
    const std::string provider = id ? id : "smart_free";
    const bool isFree = (provider == "smart_free" || provider == "edge_free" || provider == "offline_local");
    const bool isBaidu = (provider == "baidu");
    const bool isYoudao = (provider == "youdao");
    const bool isTrad = isBaidu || isYoudao;

    if (isBaidu) {
        gtk_label_set_text(GTK_LABEL(this->lblKeyA), "App ID");
        gtk_entry_set_visibility(GTK_ENTRY(this->entryKeyA), TRUE);
        gtk_label_set_text(GTK_LABEL(this->lblKeyB), "百度密钥");
    } else if (isYoudao) {
        gtk_label_set_text(GTK_LABEL(this->lblKeyA), "App Key");
        gtk_entry_set_visibility(GTK_ENTRY(this->entryKeyA), TRUE);
        gtk_label_set_text(GTK_LABEL(this->lblKeyB), "有道密钥");
    } else {
        gtk_label_set_text(GTK_LABEL(this->lblKeyA), "API Key");
        gtk_entry_set_visibility(GTK_ENTRY(this->entryKeyA), FALSE);
    }

    gtk_widget_set_visible(gtk_widget_get_parent(this->lblKeyA), !isFree);
    gtk_widget_set_visible(gtk_widget_get_parent(this->lblKeyB), isTrad);
    gtk_widget_set_visible(this->lblModelRow, !isTrad && !isFree);
    gtk_widget_set_visible(gtk_widget_get_parent(this->entryVisionModel), !isTrad && !isFree);
    gtk_widget_set_visible(gtk_widget_get_parent(this->entryBaseUrl),
                           provider == "custom_openai" || provider == "ollama" || isBaidu || isYoudao);
    gtk_label_set_text(
            GTK_LABEL(this->lblConfigHint),
            isFree ? "无需 API Key，开箱划词即翻！联网优先走 Edge 免 Key 通道，断网自动回落本地学术词典与术语库。"
                   : (isTrad ? "百度/有道为传统句级机翻（已去断词），复杂学术长难句推荐切换 DeepSeek / 通义千问。"
                             : "密钥经 Windows DPAPI 本机加密保存；支持自动注入首页摘要与上下文语境。"));
    updatePrivacyBar();
}

void AcademicTranslatePopover::updatePrivacyBar() {
    if (!this->privacyBadgeLabel || !this->chkIncludeContext || !this->control || !this->control->getSettings()) {
        return;
    }
    const auto& cfg = this->control->getSettings()->getTranslateConfig();
    const auto& preset = AcademicTranslate::findProviderPreset(cfg.provider);
    const bool isOfflineDict = (cfg.provider == "offline_local");
    const bool isFreeOnline = (cfg.provider == "smart_free" || cfg.provider == "edge_free");
    const bool isLocal = (cfg.provider == "ollama") || isOfflineDict;
    const bool isTrad = preset.isTraditionalMt;

    const bool isVision = (this->currentGranularity == AcademicTranslate::SelectionGranularity::VisionFormula) &&
                          !this->currentVisionBase64.empty();
    gtk_widget_set_sensitive(this->chkIncludeContext, !isTrad);
    const bool sendCtx = !isTrad && cfg.includePaperContext;
    const std::string scope = isVision ? (isLocal ? "仅本机解析截图" : "将发送选区截图图像")
                                       : (sendCtx ? "含摘要与邻段" : "仅发送选区");

    std::string text;
    if (isOfflineDict) {
        text = "纯本机离线 · 零网络传输（词典与术语库）";
    } else if (isLocal) {
        text = "本机离线 · Ollama（" + scope + "）";
    } else if (isFreeOnline) {
        text = "免 Key 直连 · 仅发送选区（断网自动切本地词典）";
    } else if (isTrad) {
        text = std::string("联网机翻 · ") + preset.displayName + "（仅发送选区）";
    } else if (isVision) {
        text = std::string("联网视觉 · ") + preset.displayName + "（" + scope + "）";
    } else {
        text = std::string("联网服务 · ") + preset.displayName + "（" + scope + "）";
    }
    gtk_label_set_text(GTK_LABEL(this->privacyBadgeLabel), text.c_str());
    GtkStyleContext* sc = gtk_widget_get_style_context(this->privacyBadgeLabel);
    if (isLocal) {
        gtk_style_context_add_class(sc, "local-offline");
    } else {
        gtk_style_context_remove_class(sc, "local-offline");
    }
}

void AcademicTranslatePopover::saveConfigFieldsToSettings() {
    if (!this->control || !this->control->getSettings()) {
        return;
    }
    Settings* s = this->control->getSettings();
    auto cfg = s->getTranslateConfig();
    if (const char* id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(this->providerCombo))) {
        cfg.provider = id;
    }
    const std::string keyA = gtk_entry_get_text(GTK_ENTRY(this->entryKeyA));
    const std::string keyB = gtk_entry_get_text(GTK_ENTRY(this->entryKeyB));
    if (cfg.provider == "baidu") {
        cfg.baiduAppId = keyA;
        if (!keyB.empty()) {
            cfg.baiduSecretEnc = TranslateCrypto::encryptSecret(keyB);
        }
    } else if (cfg.provider == "youdao") {
        cfg.youdaoAppKey = keyA;
        if (!keyB.empty()) {
            cfg.youdaoSecretEnc = TranslateCrypto::encryptSecret(keyB);
        }
    } else {
        if (!keyA.empty()) {
            cfg.llmApiKeyEnc = TranslateCrypto::encryptSecret(keyA);
        }
    }
    cfg.textModel = gtk_entry_get_text(GTK_ENTRY(this->entryTextModel));
    cfg.visionModel = gtk_entry_get_text(GTK_ENTRY(this->entryVisionModel));
    cfg.customApiBase = gtk_entry_get_text(GTK_ENTRY(this->entryBaseUrl));
    if (const char* dom = gtk_combo_box_get_active_id(GTK_COMBO_BOX(this->domainCombo))) {
        cfg.domainGlossary = dom;
    }
    cfg.autoTranslateOnSelect = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(this->chkAutoTranslate)) != FALSE;
    if (this->chkQuickAutoTranslate) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->chkQuickAutoTranslate), cfg.autoTranslateOnSelect);
    }
    s->setTranslateConfig(cfg);
}

void AcademicTranslatePopover::setStatusBadge(const std::string& text, bool isError, bool isOk) {
    gtk_label_set_text(GTK_LABEL(this->statusLabel), text.c_str());
    GtkStyleContext* sc = gtk_widget_get_style_context(this->statusLabel);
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
}

void AcademicTranslatePopover::appendResultDelta(const std::string& delta) {
    this->currentResultText.append(delta);
    GtkTextIter endIter;
    gtk_text_buffer_get_end_iter(this->resultBuffer, &endIter);
    gtk_text_buffer_insert(this->resultBuffer, &endIter, delta.c_str(), static_cast<gint>(delta.size()));
}

void AcademicTranslatePopover::executeCurrentTranslation(bool bypassCache) {
    if (!this->control) {
        return;
    }
    const auto cfg = this->control->getSettings()->getTranslateConfig();
    const auto& preset = AcademicTranslate::findProviderPreset(cfg.provider);

    AcademicTranslate::TranslationRequest req;
    req.config = cfg;
    req.text = this->currentCleanedText;
    req.rawText = this->currentRawText;
    req.granularity = this->currentGranularity;
    req.visionPngBase64 = this->currentVisionBase64;
    req.bypassCache = bypassCache;
    if (!preset.isTraditionalMt && cfg.includePaperContext && this->control->getDocument()) {
        req.context = AcademicTranslate::DocumentContextExtractor::instance().buildSnapshot(
                this->control->getDocument(), this->currentPdfPageNr, this->currentCleanedText);
    }

    setResultText("");
    setStatusBadge(std::string("正在通过 ") + preset.displayName + " 翻译…");
    gtk_widget_set_visible(this->btnPinTerm,
                           this->currentGranularity == AcademicTranslate::SelectionGranularity::WordOrTerm &&
                                   !this->currentCleanedText.empty());

    auto sourceTagHolder = std::make_shared<std::string>(preset.displayName);
    AcademicTranslate::TranslationCallbackBundle cbs;
    cbs.onSourceInfo = [sourceTagHolder](const std::string& badge) {
        if (!badge.empty()) {
            *sourceTagHolder = badge;
        }
    };
    cbs.onDelta = [this](const std::string& delta) { appendResultDelta(delta); };
    cbs.onDone = [this, sourceTagHolder](const std::string& full, bool usedCtx) {
        if (this->currentResultText != full) {
            setResultText(full);
        }
        setStatusBadge(usedCtx ? ("已注入论文语境 · " + *sourceTagHolder) : *sourceTagHolder, false, true);
        updateOverlayPlacement();
    };
    cbs.onError = [this](const std::string& err, bool needsCfg) {
        setStatusBadge(err, true, false);
        if (needsCfg) {
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->btnConfigToggle), TRUE);
        }
        updateOverlayPlacement();
    };

    this->engine.start(std::move(req), std::move(cbs));
}

void AcademicTranslatePopover::showForSelection(size_t pageIdx, size_t pdfPageNr, const std::string& rawText,
                                                const XojPdfRectangle& anchorRect, int widgetX, int widgetY) {
    ensureScrollListeners();
    this->lastWasSettingsOnly = false;
    this->hasManualPos = false;
    this->currentPageIdx = pageIdx;
    this->currentPdfPageNr = pdfPageNr;
    this->currentAnchorRect = anchorRect;
    this->currentRawText = rawText;
    this->currentVisionBase64.clear();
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

    gtk_widget_hide(this->visionPreviewImage);
    gtk_label_set_text(GTK_LABEL(this->sourceLabel), this->currentCleanedText.c_str());
    gtk_widget_show(this->sourceExpander);
    gtk_expander_set_expanded(GTK_EXPANDER(this->sourceExpander), FALSE);

    refreshConfigFieldsFromSettings();
    updateProviderFieldVisibility();
    this->visible = true;
    gtk_widget_show(this->card);
    updateOverlayPlacement();

    executeCurrentTranslation();
}

void AcademicTranslatePopover::showVisionSelection(size_t pageIdx, size_t pdfPageNr, const std::string& pngBase64,
                                                   const std::string& fallbackText, const XojPdfRectangle& anchorRect,
                                                   int widgetX, int widgetY) {
    ensureScrollListeners();
    this->lastWasSettingsOnly = false;
    this->hasManualPos = false;
    this->currentPageIdx = pageIdx;
    this->currentPdfPageNr = pdfPageNr;
    this->currentAnchorRect = anchorRect;
    this->currentRawText = fallbackText;
    this->currentCleanedText = AcademicTranslate::cleanAcademicText(fallbackText).cleanedText;
    this->currentVisionBase64 = pngBase64;
    this->currentGranularity = AcademicTranslate::SelectionGranularity::VisionFormula;
    this->anchorWidgetX = widgetX;
    this->anchorWidgetY = widgetY;

    // Decode thumbnail preview
    std::vector<uint8_t> rawPng;
    if (TranslateCrypto::base64Decode(pngBase64, rawPng)) {
        GInputStream* is = g_memory_input_stream_new_from_data(rawPng.data(), static_cast<gssize>(rawPng.size()),
                                                               nullptr);
        GdkPixbuf* pb = gdk_pixbuf_new_from_stream_at_scale(is, 380, 120, TRUE, nullptr, nullptr);
        if (pb) {
            gtk_image_set_from_pixbuf(GTK_IMAGE(this->visionPreviewImage), pb);
            gtk_widget_show(this->visionPreviewImage);
            g_object_unref(pb);
        }
        g_object_unref(is);
    }
    gtk_widget_hide(this->sourceExpander);

    refreshConfigFieldsFromSettings();
    updateProviderFieldVisibility();
    this->visible = true;
    gtk_widget_show(this->card);
    updateOverlayPlacement();

    executeCurrentTranslation();
}

void AcademicTranslatePopover::showSettingsOnly() {
    ensureScrollListeners();
    this->lastWasSettingsOnly = true;
    this->hasManualPos = false;
    refreshConfigFieldsFromSettings();
    updateProviderFieldVisibility();
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->btnConfigToggle), TRUE);
    gtk_widget_hide(this->visionPreviewImage);
    gtk_widget_hide(this->sourceExpander);
    setStatusBadge("选择翻译引擎并加密保存密钥（支持百度 / 有道 / DeepSeek / 通义千问 / Ollama）");
    this->visible = true;
    gtk_widget_show(this->card);
    updateOverlayPlacement();
}

void AcademicTranslatePopover::hide() {
    this->engine.cancel();
    this->visible = false;
    if (this->card) {
        gtk_widget_hide(this->card);
    }
}

bool AcademicTranslatePopover::isVisible() const { return this->visible; }
