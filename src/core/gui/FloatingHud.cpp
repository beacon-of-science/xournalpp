#include "FloatingHud.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "control/Control.h"
#include "control/NavigationHistory.h"
#include "control/PdfCache.h"
#include "control/ScrollHandler.h"
#include "control/settings/Settings.h"
#include "control/zoom/ZoomControl.h"
#include "gui/DpiScale.h"
#include "gui/MainWindow.h"
#include "gui/PageView.h"
#include "gui/XournalView.h"
#include "model/Document.h"
#include "util/Util.h"

namespace {
constexpr int FADE_IN_MS = 140;
constexpr int FADE_OUT_MS = 280;
constexpr int PEN_DOWN_FADE_OUT_MS = 140;
constexpr int HUD_BASE_MARGIN_BOTTOM = 16;
constexpr int HUD_SEARCH_GAP = 14;
constexpr guint AUTO_HIDE_DELAY_MS = 2800;

enum class HudGlyph { Prev, Next, ZoomOut, ZoomIn, ModeToggle };

struct HudGlyphData {
    MainWindow* win;
    HudGlyph glyph;
    bool* modeIsDockPtr;
};

GtkWidget* makeHudGlyphWidget(MainWindow* win, HudGlyph glyph, bool* modeIsDockPtr = nullptr) {
    GtkWidget* refWin = win ? win->getWindow() : nullptr;
    GtkWidget* area = gtk_drawing_area_new();
    const int boxSz = StudioDpi::dp(14.0, refWin);
    gtk_widget_set_size_request(area, boxSz, boxSz);
    auto* data = new HudGlyphData{win, glyph, modeIsDockPtr};
    g_signal_connect_data(
            area, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer ptr) -> gboolean {
                auto* d = static_cast<HudGlyphData*>(ptr);
                const int width = gtk_widget_get_allocated_width(w);
                const int height = gtk_widget_get_allocated_height(w);
                const double cx = width * 0.5;
                const double cy = height * 0.5;
                const double s = std::min(width, height) / 24.0;

                const bool dark = d->win && d->win->isDarkTheme();
                if (dark) {
                    cairo_set_source_rgba(cr, 0xA2 / 255.0, 0xB1 / 255.0, 0xC8 / 255.0, 0.96);
                } else {
                    cairo_set_source_rgba(cr, 0x65 / 255.0, 0x76 / 255.0, 0x8B / 255.0, 0.96);
                }
                cairo_set_line_width(cr, 1.55);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

                switch (d->glyph) {
                    case HudGlyph::Prev:
                        cairo_move_to(cr, cx + 3.2 * s, cy - 5.5 * s);
                        cairo_line_to(cr, cx - 2.6 * s, cy);
                        cairo_line_to(cr, cx + 3.2 * s, cy + 5.5 * s);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::Next:
                        cairo_move_to(cr, cx - 3.2 * s, cy - 5.5 * s);
                        cairo_line_to(cr, cx + 2.6 * s, cy);
                        cairo_line_to(cr, cx - 3.2 * s, cy + 5.5 * s);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::ZoomOut:
                        cairo_move_to(cr, cx - 5.5 * s, cy);
                        cairo_line_to(cr, cx + 5.5 * s, cy);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::ZoomIn:
                        cairo_move_to(cr, cx - 5.5 * s, cy);
                        cairo_line_to(cr, cx + 5.5 * s, cy);
                        cairo_move_to(cr, cx, cy - 5.5 * s);
                        cairo_line_to(cr, cx, cy + 5.5 * s);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::ModeToggle: {
                        const bool isDock = d->modeIsDockPtr && *d->modeIsDockPtr;
                        cairo_rectangle(cr, cx - 6.4 * s, cy - 5.4 * s, 12.8 * s, 10.8 * s);
                        cairo_stroke(cr);
                        if (isDock) {
                            cairo_rectangle(cr, cx - 4.4 * s, cy - 3.6 * s, 8.8 * s, 2.4 * s);
                            cairo_fill(cr);
                        } else {
                            cairo_rectangle(cr, cx - 4.4 * s, cy - 3.4 * s, 2.8 * s, 6.8 * s);
                            cairo_fill(cr);
                        }
                        break;
                    }
                }
                return FALSE;
            }),
            data, [](gpointer ptr, GClosure*) { delete static_cast<HudGlyphData*>(ptr); }, GConnectFlags(0));
    gtk_widget_show(area);
    return area;
}

GtkWidget* makeHudButton(MainWindow* win, HudGlyph glyph, const char* tooltip, bool* modeIsDockPtr = nullptr,
                         GtkWidget** outArea = nullptr) {
    GtkWidget* btn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(btn, FALSE);
    gtk_widget_set_tooltip_text(btn, tooltip);
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "hud-btn");
    GtkWidget* area = makeHudGlyphWidget(win, glyph, modeIsDockPtr);
    if (outArea) {
        *outArea = area;
    }
    gtk_container_add(GTK_CONTAINER(btn), area);
    return btn;
}

GtkWidget* makeHudSeparator(GtkWidget* refWin = nullptr) {
    GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_style_context_add_class(gtk_widget_get_style_context(sep), "hud-sep");
    const int m = StudioDpi::dp(6.0, refWin);
    gtk_widget_set_margin_top(sep, m);
    gtk_widget_set_margin_bottom(sep, m);
    return sep;
}

GtkWidget* makeChipButton(const char* label) {
    GtkWidget* btn = gtk_button_new_with_label(label);
    gtk_widget_set_can_focus(btn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "hud-popover-chip");
    return btn;
}
}  // namespace

FloatingHud::FloatingHud(MainWindow* mainWindow, GtkOverlay* overlay, Control* control,
                         std::function<void()> onToggleMode):
        mainWindow(mainWindow), overlay(overlay), control(control), onToggleMode(std::move(onToggleMode)) {
    struct PaperThemeSpec {
        const char* label;
        double r, g, b;
    };
    static constexpr PaperThemeSpec kPaperThemes[4] = {
            {"原稿白", 1.0, 1.0, 1.0},
            {"象牙白", 1.0, 254.0 / 255.0, 250.0 / 255.0},
            {"暖米白", 248.0 / 255.0, 243.0 / 255.0, 232.0 / 255.0},
            {"雾灰白", 241.0 / 255.0, 243.0 / 255.0, 245.0 / 255.0},
    };

    GtkWidget* refWin = mainWindow ? mainWindow->getWindow() : nullptr;

    // Dedicated 38px non-floating bottom status bar (start / center / end)
    GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, refWin));
    gtk_widget_set_name(bar, "studioStatusBar");
    gtk_style_context_add_class(gtk_widget_get_style_context(bar), "studio-status-bar");
    gtk_widget_set_size_request(bar, -1, StudioDpi::dp(38.0, refWin));
    gtk_widget_set_hexpand(bar, TRUE);

    GtkWidget* leftBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6.0, refWin));
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4.0, refWin));
    GtkWidget* rightBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4.0, refWin));
    this->innerBox = box;

    // Left: cloud + animated check save indicator
    this->saveBtn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->saveBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->saveBtn, FALSE);
    gtk_widget_set_tooltip_text(this->saveBtn, "保存文档 (Ctrl+S)");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->saveBtn), "status-bar-btn");
    GtkWidget* saveHb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5.0, refWin));
    this->saveIconArea = gtk_drawing_area_new();
    gtk_widget_set_size_request(this->saveIconArea, StudioDpi::dp(18.0, refWin), StudioDpi::dp(16.0, refWin));
    gtk_widget_set_valign(this->saveIconArea, GTK_ALIGN_CENTER);
    g_signal_connect(
            this->saveIconArea, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
                auto* self = static_cast<FloatingHud*>(selfPtr);
                const double ww = gtk_widget_get_allocated_width(w);
                const double hh = gtk_widget_get_allocated_height(w);
                const double sc = std::min(ww / 24.0, hh / 20.0);
                const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();
                cairo_save(cr);
                cairo_translate(cr, (ww - 24.0 * sc) * 0.5, (hh - 20.0 * sc) * 0.5);
                cairo_scale(cr, sc, sc);
                cairo_set_line_width(cr, 1.85);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

                if (!self->docIsSaved) {
                    cairo_arc(cr, 12, 10, 4.2, 0, 2 * M_PI);
                    cairo_set_source_rgb(cr, 0xD9 / 255.0, 0x77 / 255.0, 0x06 / 255.0);
                    cairo_fill(cr);
                } else {
                    if (dark) {
                        cairo_set_source_rgb(cr, 0xA2 / 255.0, 0xB1 / 255.0, 0xC8 / 255.0);
                    } else {
                        cairo_set_source_rgb(cr, 0x65 / 255.0, 0x76 / 255.0, 0x8B / 255.0);
                    }
                    cairo_move_to(cr, 6.5, 16.0);
                    cairo_line_to(cr, 18.0, 16.0);
                    cairo_curve_to(cr, 21.0, 16.0, 22.0, 13.8, 22.0, 11.8);
                    cairo_curve_to(cr, 22.0, 9.7, 20.5, 8.2, 18.4, 8.0);
                    cairo_curve_to(cr, 17.8, 4.6, 15.0, 2.8, 12.0, 2.8);
                    cairo_curve_to(cr, 8.8, 2.8, 6.6, 5.0, 6.0, 7.6);
                    cairo_curve_to(cr, 3.6, 7.8, 2.0, 9.6, 2.0, 11.9);
                    cairo_curve_to(cr, 2.0, 14.3, 3.8, 16.0, 6.5, 16.0);
                    cairo_stroke(cr);

                    const double p = std::clamp(self->saveCheckProgress, 0.0, 1.0);
                    if (p > 0.01) {
                        if (p < 0.99) {
                            cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
                        }
                        const double p1 = std::min(1.0, p / 0.42);
                        const double p2 = std::clamp((p - 0.42) / 0.58, 0.0, 1.0);
                        cairo_move_to(cr, 9.0, 10.6);
                        cairo_line_to(cr, 9.0 + 2.3 * p1, 10.6 + 2.2 * p1);
                        if (p2 > 0.01) {
                            cairo_line_to(cr, 11.3 + 4.4 * p2, 12.8 - 4.4 * p2);
                        }
                        cairo_stroke(cr);
                    }
                }
                cairo_restore(cr);
                return FALSE;
            }),
            this);
    this->saveLabel = gtk_label_new("已保存");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->saveLabel), "status-bar-muted");
    gtk_box_pack_start(GTK_BOX(saveHb), this->saveIconArea, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(saveHb), this->saveLabel, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(this->saveBtn), saveHb);
    g_signal_connect(this->saveBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         if (self->control) {
                             self->control->save();
                         }
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(leftBox), this->saveBtn, FALSE, FALSE, 0);

    // Page navigation cluster
    this->btnPrev = makeHudButton(mainWindow, HudGlyph::Prev, "上一页", nullptr, &this->prevArea);
    g_signal_connect(this->btnPrev, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->control->getScrollHandler()->goToPreviousPage();
                         self->notifyActivity();
                     }),
                     this);

    // Clickable page indicator -> inline page number jump entry
    this->pageStack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(this->pageStack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(this->pageStack), 100);

    this->pageJumpBtn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->pageJumpBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->pageJumpBtn, FALSE);
    gtk_widget_set_tooltip_text(this->pageJumpBtn, "点击输入页码快速跳转");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->pageJumpBtn), "hud-page-jump-btn");
    this->pageLabel = gtk_label_new("1 / 1");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->pageLabel), "hud-page-label");
    gtk_container_add(GTK_CONTAINER(this->pageJumpBtn), this->pageLabel);

    this->pageJumpEntry = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(this->pageJumpEntry), 5);
    gtk_entry_set_alignment(GTK_ENTRY(this->pageJumpEntry), 0.5f);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->pageJumpEntry), "hud-page-entry");

    gtk_stack_add_named(GTK_STACK(this->pageStack), this->pageJumpBtn, "label");
    gtk_stack_add_named(GTK_STACK(this->pageStack), this->pageJumpEntry, "entry");
    gtk_stack_set_visible_child_name(GTK_STACK(this->pageStack), "label");

    g_signal_connect(this->pageJumpBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->stopAutoHideTimer();
                         self->fadeTo(1.0, FADE_IN_MS);
                         std::string cur = std::to_string(self->cachedPage);
                         gtk_entry_set_text(GTK_ENTRY(self->pageJumpEntry), cur.c_str());
                         gtk_stack_set_visible_child_name(GTK_STACK(self->pageStack), "entry");
                         gtk_widget_grab_focus(self->pageJumpEntry);
                         gtk_editable_select_region(GTK_EDITABLE(self->pageJumpEntry), 0, -1);
                     }),
                     this);

    g_signal_connect(this->pageJumpEntry, "activate",
                     G_CALLBACK(+[](GtkEntry* entry, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         const char* txt = gtk_entry_get_text(entry);
                         if (txt && *txt) {
                             char* end = nullptr;
                             long p = std::strtol(txt, &end, 10);
                             if (end != txt && p >= 1 && self->cachedPageCount > 0) {
                                 const size_t idx = static_cast<size_t>(
                                         std::clamp<long>(p, 1, static_cast<long>(self->cachedPageCount)) - 1);
                                 self->control->getScrollHandler()->scrollToPage(idx);
                             }
                         }
                         gtk_stack_set_visible_child_name(GTK_STACK(self->pageStack), "label");
                         if (self->mainWindow && self->mainWindow->getXournal()) {
                             gtk_widget_grab_focus(self->mainWindow->getXournal()->getWidget());
                         }
                         self->notifyActivity();
                     }),
                     this);

    g_signal_connect(this->pageJumpEntry, "focus-out-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer selfPtr) -> gboolean {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         gtk_stack_set_visible_child_name(GTK_STACK(self->pageStack), "label");
                         self->scheduleAutoHide();
                         return FALSE;
                     }),
                     this);

    g_signal_connect(this->pageJumpEntry, "key-press-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventKey* ev, gpointer selfPtr) -> gboolean {
                         if (ev && ev->keyval == GDK_KEY_Escape) {
                             auto* self = static_cast<FloatingHud*>(selfPtr);
                             gtk_stack_set_visible_child_name(GTK_STACK(self->pageStack), "label");
                             if (self->mainWindow && self->mainWindow->getXournal()) {
                                 gtk_widget_grab_focus(self->mainWindow->getXournal()->getWidget());
                             }
                             return TRUE;
                         }
                         return FALSE;
                     }),
                     this);

    this->btnNext = makeHudButton(mainWindow, HudGlyph::Next, "下一页", nullptr, &this->nextArea);
    g_signal_connect(this->btnNext, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->control->getScrollHandler()->goToNextPage();
                         self->notifyActivity();
                     }),
                     this);

    // Zoom cluster
    this->btnZoomOut = makeHudButton(mainWindow, HudGlyph::ZoomOut, "缩小", nullptr, &this->zoomOutArea);
    g_signal_connect(this->btnZoomOut, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->control->getZoomControl()->zoomOneStep(ZOOM_OUT);
                         self->notifyActivity();
                     }),
                     this);

    GtkWidget* btnZoomMenu = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(btnZoomMenu), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(btnZoomMenu, FALSE);
    gtk_widget_set_tooltip_text(btnZoomMenu, "缩放预设与打开新 PDF 默认比例");
    gtk_style_context_add_class(gtk_widget_get_style_context(btnZoomMenu), "hud-zoom-btn");
    this->zoomLabel = gtk_label_new("100%");
    gtk_container_add(GTK_CONTAINER(btnZoomMenu), this->zoomLabel);

    buildZoomPopover(btnZoomMenu);

    g_signal_connect(btnZoomMenu, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->refreshZoomPopoverState();
                         gtk_popover_popup(GTK_POPOVER(self->zoomPopover));
                         self->notifyActivity();
                     }),
                     this);

    this->btnZoomIn = makeHudButton(mainWindow, HudGlyph::ZoomIn, "放大", nullptr, &this->zoomInArea);
    g_signal_connect(this->btnZoomIn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->control->getZoomControl()->zoomOneStep(ZOOM_IN);
                         self->notifyActivity();
                     }),
                     this);

    // Inline "← 返回第 X 页" merged directly inside the navigation HUD
    this->jumpBackBtn = gtk_button_new_with_label("← 返回");
    gtk_button_set_relief(GTK_BUTTON(this->jumpBackBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->jumpBackBtn, FALSE);
    gtk_widget_set_tooltip_text(this->jumpBackBtn, "返回跳转前的位置 (Alt+←)");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->jumpBackBtn), "hud-jump-back-btn");
    g_signal_connect(this->jumpBackBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         const size_t fallbackPage = self->jumpBackTargetPage;
                         self->hideJumpBack();
                         if (self->control && self->control->getNavigationHistory() &&
                             self->control->getNavigationHistory()->canNavigate(-1)) {
                             self->control->getNavigationHistory()->navigate(-1);
                         } else if (self->control && self->control->getScrollHandler()) {
                             self->control->getScrollHandler()->scrollToPage(fallbackPage);
                         }
                         self->notifyActivity();
                     }),
                     this);
    this->jumpBackSep = makeHudSeparator(refWin);
    gtk_widget_set_no_show_all(this->jumpBackBtn, TRUE);
    gtk_widget_set_no_show_all(this->jumpBackSep, TRUE);
    gtk_widget_hide(this->jumpBackBtn);
    gtk_widget_hide(this->jumpBackSep);

    // Compact Drawboard-style quick zoom buttons: "适宽" (with "100% 原大" shown on wide viewports)
    this->fitWidthBtn = gtk_toggle_button_new_with_label("适宽");
    gtk_button_set_relief(GTK_BUTTON(this->fitWidthBtn), GTK_RELIEF_NORMAL);
    gtk_widget_set_can_focus(this->fitWidthBtn, FALSE);
    gtk_widget_set_tooltip_text(this->fitWidthBtn, "自适应页面宽度缩放（随窗口/侧栏自动适配最佳阅读宽度）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->fitWidthBtn), "hud-fit-btn");
    auto onFitToggled = +[](GtkToggleButton* tb, gpointer selfPtr) {
        auto* self = static_cast<FloatingHud*>(selfPtr);
        if (self->syncingFitWidth || !self->control || !self->control->getZoomControl()) {
            return;
        }
        auto* zc = self->control->getZoomControl();
        const bool on = gtk_toggle_button_get_active(tb) != FALSE;
        if (on) {
            zc->updateZoomFitValue();
        }
        zc->setZoomFitMode(on);
        self->updateZoomLabel();
        self->notifyActivity();
    };
    g_signal_connect(this->fitWidthBtn, "toggled", G_CALLBACK(onFitToggled), this);

    this->zoom100Btn = gtk_toggle_button_new_with_label("100% 原大");
    gtk_button_set_relief(GTK_BUTTON(this->zoom100Btn), GTK_RELIEF_NORMAL);
    gtk_widget_set_can_focus(this->zoom100Btn, FALSE);
    gtk_widget_set_tooltip_text(this->zoom100Btn, "按文章 100% 原大小缩放（严格跟随系统显示器 DPI）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->zoom100Btn), "hud-fit-btn");
    auto on100Toggled = +[](GtkToggleButton*, gpointer selfPtr) {
        auto* self = static_cast<FloatingHud*>(selfPtr);
        if (self->syncingZoom100 || !self->control || !self->control->getZoomControl()) {
            return;
        }
        auto* zc = self->control->getZoomControl();
        zc->setZoomFitMode(false);
        auto r = zc->getVisibleRect();
        zc->animateZoomTo(zc->getZoom100Value(), {r.width * 0.5, r.height * 0.5});
        self->updateZoomLabel();
        self->notifyActivity();
    };
    g_signal_connect(this->zoom100Btn, "toggled", G_CALLBACK(on100Toggled), this);

    this->sepNavZoom = makeHudSeparator(refWin);
    this->sepZoomFit = makeHudSeparator(refWin);
    gtk_box_pack_start(GTK_BOX(leftBox), this->jumpBackBtn, FALSE, FALSE, 0);

    // Center cluster: < 3 / 12 > | − 120% + 适宽
    gtk_box_pack_start(GTK_BOX(box), this->btnPrev, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), this->pageStack, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(box), this->btnNext, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), this->sepNavZoom, FALSE, FALSE, 5);
    gtk_box_pack_start(GTK_BOX(box), this->btnZoomOut, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), btnZoomMenu, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), this->btnZoomIn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), this->fitWidthBtn, FALSE, FALSE, 4);

    // Right cluster: inline 4-color reading paper reference swatches + labeled single/paired view toggle
    static constexpr const char* kPaperTooltips[4] = {
            "原稿白 (#FFFFFF) · 保持 PDF 原始白底",
            "象牙白 (#FFFEFA) · 微暖柔和纸感（仅屏幕显示）",
            "暖米白 (#F8F3E8) · 护眼书卷米色（仅屏幕显示）",
            "雾灰白 (#F1F3F5) · 低对比清冷灰白（仅屏幕显示）",
    };

    this->paperSwatchStrip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5.0, refWin));
    gtk_widget_set_valign(this->paperSwatchStrip, GTK_ALIGN_CENTER);

    this->paperPrefixLabel = gtk_label_new("纸张");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->paperPrefixLabel), "status-bar-muted");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->paperPrefixLabel), "status-paper-prefix");

    GtkWidget* swatchTray = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(2.0, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(swatchTray), "status-paper-strip");
    gtk_widget_set_valign(swatchTray, GTK_ALIGN_CENTER);

    struct PaperClickCtx {
        FloatingHud* self;
        int theme;
    };
    const int chipBtnSz = StudioDpi::dp(22.0, refWin);
    for (int t = 0; t < 4; ++t) {
        GtkWidget* pb = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(pb), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(pb, FALSE);
        gtk_widget_set_size_request(pb, chipBtnSz, chipBtnSz);
        gtk_widget_set_tooltip_text(pb, kPaperTooltips[t]);
        gtk_style_context_add_class(gtk_widget_get_style_context(pb), "status-paper-swatch-btn");

        GtkWidget* pd = gtk_drawing_area_new();
        gtk_widget_set_size_request(pd, chipBtnSz, chipBtnSz);
        g_object_set_data(G_OBJECT(pd), "paper-idx", GINT_TO_POINTER(t));
        g_signal_connect(
                pd, "draw",
                G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
                    auto* self = static_cast<FloatingHud*>(selfPtr);
                    const int idx = std::clamp(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "paper-idx")), 0, 3);
                    const int cur = (self->control && self->control->getSettings())
                                            ? std::clamp(self->control->getSettings()->getReadingPaperTheme(), 0, 3)
                                            : 0;
                    const bool active = (idx == cur);
                    const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();
                    const auto& sp = kPaperThemes[idx];
                    const double ww = gtk_widget_get_allocated_width(w);
                    const double hh = gtk_widget_get_allocated_height(w);
                    const double chipSz = std::min(ww, hh) * 0.68;
                    const double x = (ww - chipSz) * 0.5;
                    const double y = (hh - chipSz) * 0.5;
                    const double rad = 4.0;

                    auto traceRounded = [&](double rx, double ry, double rw, double rh, double rr) {
                        rr = std::min({rr, rw * 0.5, rh * 0.5});
                        cairo_new_sub_path(cr);
                        cairo_arc(cr, rx + rw - rr, ry + rr, rr, -M_PI * 0.5, 0.0);
                        cairo_arc(cr, rx + rw - rr, ry + rh - rr, rr, 0.0, M_PI * 0.5);
                        cairo_arc(cr, rx + rr, ry + rh - rr, rr, M_PI * 0.5, M_PI);
                        cairo_arc(cr, rx + rr, ry + rr, rr, M_PI, M_PI * 1.5);
                        cairo_close_path(cr);
                    };

                    if (active) {
                        traceRounded(x - 2.0, y - 2.0, chipSz + 4.0, chipSz + 4.0, rad + 1.5);
                        if (dark) {
                            cairo_set_source_rgb(cr, 0x99 / 255.0, 0xBC / 255.0, 1.0);
                        } else {
                            cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
                        }
                        cairo_set_line_width(cr, 1.8);
                        cairo_stroke(cr);
                    }

                    traceRounded(x, y, chipSz, chipSz, rad);
                    cairo_set_source_rgb(cr, sp.r, sp.g, sp.b);
                    cairo_fill_preserve(cr);
                    if (dark) {
                        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, active ? 0.25 : 0.20);
                    } else {
                        cairo_set_source_rgba(cr, 0x20 / 255.0, 0x32 / 255.0, 0x4A / 255.0, active ? 0.28 : 0.22);
                    }
                    cairo_set_line_width(cr, 1.0);
                    cairo_stroke(cr);
                    return FALSE;
                }),
                this);
        gtk_container_add(GTK_CONTAINER(pb), pd);
        g_signal_connect_data(
                pb, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer cp) {
                    auto* c = static_cast<PaperClickCtx*>(cp);
                    if (c->self->control && c->self->control->getSettings()) {
                        c->self->control->getSettings()->setReadingPaperTheme(c->theme);
                    }
                    if (c->self->mainWindow && c->self->mainWindow->getXournal()) {
                        auto* xoj = c->self->mainWindow->getXournal();
                        if (auto* cache = xoj->getCache()) {
                            cache->setPaperTheme(c->theme);
                        }
                        if (auto* doc = c->self->control->getDocument()) {
                            const size_t n = doc->getPageCount();
                            for (size_t pi = 0; pi < n; ++pi) {
                                if (auto* pv = xoj->getViewFor(pi)) {
                                    pv->rerenderPage();
                                }
                            }
                        }
                        gtk_widget_queue_draw(xoj->getWidget());
                    }
                    c->self->syncPaperThemeVisuals();
                }),
                new PaperClickCtx{this, t}, [](gpointer cp, GClosure*) { delete static_cast<PaperClickCtx*>(cp); },
                GConnectFlags(0));
        gtk_box_pack_start(GTK_BOX(swatchTray), pb, FALSE, FALSE, 0);
        this->paperChoiceBtns[t] = pb;
        this->paperChoiceAreas[t] = pd;
    }

    this->paperLabel = gtk_label_new("原稿白");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->paperLabel), "status-paper-active-name");

    gtk_box_pack_start(GTK_BOX(this->paperSwatchStrip), this->paperPrefixLabel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->paperSwatchStrip), swatchTray, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->paperSwatchStrip), this->paperLabel, FALSE, FALSE, 0);

    auto makePageLayoutBtn = [&](bool paired, const char* text, const char* tip, GtkWidget** outArea) {
        GtkWidget* b = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_widget_set_tooltip_text(b, tip);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), "status-layout-btn");

        GtkWidget* hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4.0, refWin));
        gtk_widget_set_valign(hb, GTK_ALIGN_CENTER);

        GtkWidget* da = gtk_drawing_area_new();
        gtk_widget_set_size_request(da, StudioDpi::dp(16.0, refWin), StudioDpi::dp(15.0, refWin));
        gtk_widget_set_valign(da, GTK_ALIGN_CENTER);
        g_object_set_data(G_OBJECT(da), "is-paired", GINT_TO_POINTER(paired ? 1 : 0));
        g_signal_connect(
                da, "draw",
                G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
                    auto* self = static_cast<FloatingHud*>(selfPtr);
                    const bool isP = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "is-paired")) != 0;
                    const bool curP = self->control && self->control->getSettings() &&
                                      self->control->getSettings()->isShowPairedPages();
                    const bool active = (isP == curP);
                    const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();
                    const double ww = gtk_widget_get_allocated_width(w);
                    const double hh = gtk_widget_get_allocated_height(w);
                    const double sc = std::min(ww / 16.0, hh / 15.0);
                    cairo_save(cr);
                    cairo_translate(cr, (ww - 16.0 * sc) * 0.5, (hh - 15.0 * sc) * 0.5);
                    cairo_scale(cr, sc, sc);

                    if (active) {
                        cairo_set_source_rgb(cr, dark ? 0x99 / 255.0 : 0x29 / 255.0,
                                             dark ? 0xBC / 255.0 : 0x5F / 255.0, dark ? 1.0 : 0xCF / 255.0);
                    } else if (dark) {
                        cairo_set_source_rgb(cr, 0xA2 / 255.0, 0xB1 / 255.0, 0xC8 / 255.0);
                    } else {
                        cairo_set_source_rgb(cr, 0x65 / 255.0, 0x76 / 255.0, 0x8B / 255.0);
                    }

                    auto traceRounded = [&](double rx, double ry, double rw, double rh, double rr) {
                        cairo_new_sub_path(cr);
                        cairo_arc(cr, rx + rw - rr, ry + rr, rr, -M_PI * 0.5, 0.0);
                        cairo_arc(cr, rx + rw - rr, ry + rh - rr, rr, 0.0, M_PI * 0.5);
                        cairo_arc(cr, rx + rr, ry + rh - rr, rr, M_PI * 0.5, M_PI);
                        cairo_arc(cr, rx + rr, ry + rr, rr, M_PI, M_PI * 1.5);
                        cairo_close_path(cr);
                    };

                    cairo_set_line_width(cr, 1.35);
                    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                    if (!isP) {
                        traceRounded(3.5, 1.5, 9.0, 12.0, 1.6);
                        cairo_stroke(cr);
                        cairo_set_line_width(cr, 1.05);
                        cairo_move_to(cr, 5.6, 5.0);
                        cairo_line_to(cr, 10.4, 5.0);
                        cairo_move_to(cr, 5.6, 7.6);
                        cairo_line_to(cr, 10.4, 7.6);
                        cairo_move_to(cr, 5.6, 10.2);
                        cairo_line_to(cr, 8.8, 10.2);
                        cairo_stroke(cr);
                    } else {
                        traceRounded(1.0, 2.0, 6.2, 11.0, 1.3);
                        cairo_stroke(cr);
                        traceRounded(8.8, 2.0, 6.2, 11.0, 1.3);
                        cairo_stroke(cr);
                        cairo_set_line_width(cr, 0.95);
                        cairo_move_to(cr, 2.5, 5.8);
                        cairo_line_to(cr, 5.7, 5.8);
                        cairo_move_to(cr, 2.5, 8.6);
                        cairo_line_to(cr, 5.7, 8.6);
                        cairo_move_to(cr, 10.3, 5.8);
                        cairo_line_to(cr, 13.5, 5.8);
                        cairo_move_to(cr, 10.3, 8.6);
                        cairo_line_to(cr, 13.5, 8.6);
                        cairo_stroke(cr);
                    }
                    cairo_restore(cr);
                    return FALSE;
                }),
                this);
        if (outArea) {
            *outArea = da;
        }
        GtkWidget* lbl = gtk_label_new(text);
        gtk_box_pack_start(GTK_BOX(hb), da, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(hb), lbl, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(b), hb);

        g_signal_connect_data(
                b, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer cp) {
                    auto* c = static_cast<PaperClickCtx*>(cp);
                    if (c->self->control && c->self->control->getSettings()) {
                        c->self->control->getSettings()->setShowPairedPages(c->theme != 0);
                    }
                    if (c->self->mainWindow && c->self->mainWindow->getXournal()) {
                        c->self->mainWindow->getXournal()->layoutPages();
                    }
                    c->self->syncPaperThemeVisuals();
                }),
                new PaperClickCtx{this, paired ? 1 : 0},
                [](gpointer cp, GClosure*) { delete static_cast<PaperClickCtx*>(cp); }, GConnectFlags(0));
        return b;
    };

    this->barLayoutSeg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(2.0, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->barLayoutSeg), "status-layout-seg");
    gtk_widget_set_valign(this->barLayoutSeg, GTK_ALIGN_CENTER);
    this->barSingleBtn = makePageLayoutBtn(false, "单页", "单页连续阅读视图", &this->barSingleArea);
    this->barPairedBtn = makePageLayoutBtn(true, "双页", "双页书籍并排视图", &this->barPairedArea);
    gtk_box_pack_start(GTK_BOX(this->barLayoutSeg), this->barSingleBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->barLayoutSeg), this->barPairedBtn, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(rightBox), this->paperSwatchStrip, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(rightBox), makeHudSeparator(refWin), FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(rightBox), this->barLayoutSeg, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(bar), leftBox, FALSE, FALSE, 0);
    gtk_box_set_center_widget(GTK_BOX(bar), box);
    gtk_box_pack_end(GTK_BOX(bar), rightBox, FALSE, FALSE, 0);

    this->container = bar;
    gtk_widget_show_all(this->container);

    this->control->getZoomControl()->addZoomListener(this);
    syncPaperThemeVisuals();
    updateZoomLabel();
}

void FloatingHud::buildZoomPopover(GtkWidget* relativeBtn) {
    this->zoomPopover = gtk_popover_new(relativeBtn);
    gtk_popover_set_position(GTK_POPOVER(this->zoomPopover), GTK_POS_TOP);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->zoomPopover), "hud-zoom-popover");

    g_signal_connect(this->zoomPopover, "show",
                     G_CALLBACK(+[](GtkWidget*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->popoverOpen = true;
                         self->stopAutoHideTimer();
                         self->fadeTo(1.0, FADE_IN_MS);
                     }),
                     this);
    g_signal_connect(this->zoomPopover, "closed",
                     G_CALLBACK(+[](GtkPopover*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->popoverOpen = false;
                         self->scheduleAutoHide();
                     }),
                     this);

    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(10.0, refWin));
    gtk_container_add(GTK_CONTAINER(this->zoomPopover), root);

    // Quick zoom presets for current view
    GtkWidget* quickTitle = gtk_label_new("当前视图缩放");
    gtk_widget_set_halign(quickTitle, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(quickTitle), "hud-popover-title");
    gtk_box_pack_start(GTK_BOX(root), quickTitle, FALSE, FALSE, 0);

    GtkWidget* quickGrid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(quickGrid), StudioDpi::dp(8.0, refWin));
    gtk_grid_set_column_spacing(GTK_GRID(quickGrid), StudioDpi::dp(8.0, refWin));
    gtk_grid_set_column_homogeneous(GTK_GRID(quickGrid), TRUE);

    auto attachQuick = [&](GtkWidget* b, int col, int row) { gtk_grid_attach(GTK_GRID(quickGrid), b, col, row, 1, 1); };

    GtkWidget* qComfy = makeChipButton("舒适页宽");
    g_signal_connect(qComfy, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         auto* zc = self->control->getZoomControl();
                         auto* pv = self->mainWindow->getXournal()->getViewFor(
                                 self->mainWindow->getXournal()->getCurrentPage());
                         if (pv) {
                             zc->setZoomFitMode(false);
                             auto r = zc->getVisibleRect();
                             const double target = std::min((r.width * 0.86) / std::max(1.0, pv->getWidth()),
                                                            1.60 * zc->getZoom100Value());
                             zc->animateZoomTo(target, {r.width * 0.5, r.height * 0.5});
                         }
                         gtk_popover_popdown(GTK_POPOVER(self->zoomPopover));
                     }),
                     this);

    GtkWidget* qFitW = makeChipButton("撑满页宽");
    g_signal_connect(qFitW, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         auto* zc = self->control->getZoomControl();
                         zc->updateZoomFitValue();
                         zc->setZoomFitMode(true);
                         gtk_popover_popdown(GTK_POPOVER(self->zoomPopover));
                     }),
                     this);

    GtkWidget* qFitP = makeChipButton("适应整页");
    g_signal_connect(qFitP, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         auto* zc = self->control->getZoomControl();
                         auto* pv = self->mainWindow->getXournal()->getViewFor(
                                 self->mainWindow->getXournal()->getCurrentPage());
                         if (pv) {
                             zc->setZoomFitMode(false);
                             auto r = zc->getVisibleRect();
                             const double zx = std::max(100.0, r.width - 36.0) / std::max(1.0, pv->getWidth());
                             const double zy = std::max(100.0, r.height - 96.0) / std::max(1.0, pv->getHeight());
                             zc->animateZoomTo(std::min(zx, zy), {r.width * 0.5, r.height * 0.5});
                         }
                         gtk_popover_popdown(GTK_POPOVER(self->zoomPopover));
                     }),
                     this);

    auto makePctBtn = [&](const char* label, double factor) {
        GtkWidget* b = makeChipButton(label);
        struct PctData {
            FloatingHud* self;
            double factor;
        };
        g_signal_connect_data(
                b, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer ptr) {
                    auto* d = static_cast<PctData*>(ptr);
                    auto* zc = d->self->control->getZoomControl();
                    zc->setZoomFitMode(false);
                    auto r = zc->getVisibleRect();
                    zc->animateZoomTo(d->factor * zc->getZoom100Value(), {r.width * 0.5, r.height * 0.5});
                    gtk_popover_popdown(GTK_POPOVER(d->self->zoomPopover));
                }),
                new PctData{this, factor}, [](gpointer p, GClosure*) { delete static_cast<PctData*>(p); },
                GConnectFlags(0));
        return b;
    };

    attachQuick(qComfy, 0, 0);
    attachQuick(qFitW, 1, 0);
    attachQuick(qFitP, 2, 0);
    attachQuick(makePctBtn("100%", 1.00), 0, 1);
    attachQuick(makePctBtn("125%", 1.25), 1, 1);
    attachQuick(makePctBtn("150%", 1.50), 2, 1);
    gtk_box_pack_start(GTK_BOX(root), quickGrid, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);

    // Default zoom preference when opening new PDFs
    GtkWidget* defTitle = gtk_label_new("打开新 PDF 默认缩放");
    gtk_widget_set_halign(defTitle, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(defTitle), "hud-popover-title");
    gtk_box_pack_start(GTK_BOX(root), defTitle, FALSE, FALSE, 0);

    GtkWidget* modeGrid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(modeGrid), StudioDpi::dp(8.0, refWin));
    gtk_grid_set_column_spacing(GTK_GRID(modeGrid), StudioDpi::dp(8.0, refWin));
    gtk_grid_set_column_homogeneous(GTK_GRID(modeGrid), TRUE);

    const char* modeLabels[4] = {"舒适页宽 (推荐)", "撑满页宽", "适应整页", "自定义比例"};
    for (int i = 0; i < 4; i++) {
        GtkWidget* b = makeChipButton(modeLabels[i]);
        this->modeChipButtons[i] = b;
        struct ModeData {
            FloatingHud* self;
            int mode;
        };
        g_signal_connect_data(
                b, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer ptr) {
                    auto* d = static_cast<ModeData*>(ptr);
                    d->self->control->getSettings()->setPdfOpenZoomMode(d->mode);
                    d->self->control->applyPreferredOpenZoom();
                    d->self->refreshZoomPopoverState();
                }),
                new ModeData{this, i}, [](gpointer p, GClosure*) { delete static_cast<ModeData*>(p); },
                GConnectFlags(0));
        gtk_grid_attach(GTK_GRID(modeGrid), b, i % 2, i / 2, 1, 1);
    }
    gtk_box_pack_start(GTK_BOX(root), modeGrid, FALSE, FALSE, 0);

    // Custom percentage stepper row
    GtkWidget* customRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6.0, refWin));
    GtkWidget* btnMinus = makeChipButton("−");
    GtkWidget* btnPlus = makeChipButton("+");
    this->customPctLabel = gtk_label_new("115%");
    gtk_widget_set_hexpand(this->customPctLabel, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->customPctLabel), "hud-page-label");

    g_signal_connect(btnMinus, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         auto* s = self->control->getSettings();
                         s->setPdfOpenZoomPercent(s->getPdfOpenZoomPercent() - 5);
                         s->setPdfOpenZoomMode(3);
                         self->control->applyPreferredOpenZoom();
                         self->refreshZoomPopoverState();
                     }),
                     this);
    g_signal_connect(btnPlus, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         auto* s = self->control->getSettings();
                         s->setPdfOpenZoomPercent(s->getPdfOpenZoomPercent() + 5);
                         s->setPdfOpenZoomMode(3);
                         self->control->applyPreferredOpenZoom();
                         self->refreshZoomPopoverState();
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(customRow), btnMinus, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(customRow), this->customPctLabel, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(customRow), btnPlus, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), customRow, FALSE, FALSE, 0);

    // One-click "Use current zoom as default" button
    GtkWidget* btnSetCurr = makeChipButton("将当前缩放设为打开默认");
    g_signal_connect(btnSetCurr, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         const int currPct = std::clamp(
                                 static_cast<int>(std::lround(self->control->getZoomControl()->getZoomReal() * 100.0)),
                                 50, 250);
                         auto* s = self->control->getSettings();
                         s->setPdfOpenZoomPercent(currPct);
                         s->setPdfOpenZoomMode(3);
                         self->refreshZoomPopoverState();
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(root), btnSetCurr, FALSE, FALSE, 0);

    // Reading layout toggle row (Single vs Paired book view)
    gtk_box_pack_start(GTK_BOX(root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);
    GtkWidget* layoutTitle = gtk_label_new("阅读版式");
    gtk_widget_set_halign(layoutTitle, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(layoutTitle), "hud-popover-title");
    gtk_box_pack_start(GTK_BOX(root), layoutTitle, FALSE, FALSE, 0);

    GtkWidget* layoutRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, refWin));
    gtk_box_set_homogeneous(GTK_BOX(layoutRow), TRUE);
    this->layoutSingleBtn = makeChipButton("单页连续");
    this->layoutPairedBtn = makeChipButton("双页书籍并排");
    g_signal_connect(this->layoutSingleBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->control->getSettings()->setShowPairedPages(false);
                         self->control->getWindow()->getXournal()->layoutPages();
                         self->refreshZoomPopoverState();
                     }),
                     this);
    g_signal_connect(this->layoutPairedBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->control->getSettings()->setShowPairedPages(true);
                         self->control->getWindow()->getXournal()->layoutPages();
                         self->refreshZoomPopoverState();
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(layoutRow), this->layoutSingleBtn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(layoutRow), this->layoutPairedBtn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(root), layoutRow, FALSE, FALSE, 0);

    gtk_widget_show_all(root);
    refreshZoomPopoverState();
}

void FloatingHud::refreshZoomPopoverState() {
    if (!this->control || !this->control->getSettings()) {
        return;
    }
    Settings* s = this->control->getSettings();
    const int mode = s->getPdfOpenZoomMode();
    for (int i = 0; i < 4; i++) {
        if (!this->modeChipButtons[i]) {
            continue;
        }
        GtkStyleContext* ctx = gtk_widget_get_style_context(this->modeChipButtons[i]);
        if (i == mode) {
            gtk_style_context_add_class(ctx, "active-mode");
        } else {
            gtk_style_context_remove_class(ctx, "active-mode");
        }
    }
    if (this->customPctLabel) {
        std::string txt = std::to_string(s->getPdfOpenZoomPercent()) + "%";
        gtk_label_set_text(GTK_LABEL(this->customPctLabel), txt.c_str());
    }
    const bool paired = s->isShowPairedPages();
    if (this->layoutSingleBtn) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->layoutSingleBtn);
        if (!paired) gtk_style_context_add_class(sc, "active-mode");
        else gtk_style_context_remove_class(sc, "active-mode");
    }
    if (this->layoutPairedBtn) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->layoutPairedBtn);
        if (paired) gtk_style_context_add_class(sc, "active-mode");
        else gtk_style_context_remove_class(sc, "active-mode");
    }
}

FloatingHud::~FloatingHud() {
    stopFade();
    stopAutoHideTimer();
    if (this->modeFadeInDelayTimerId != 0) {
        g_source_remove(this->modeFadeInDelayTimerId);
        this->modeFadeInDelayTimerId = 0;
    }
    if (this->jumpBackTimerId != 0) {
        g_source_remove(this->jumpBackTimerId);
        this->jumpBackTimerId = 0;
    }
    if (this->saveCheckTickId != 0 && this->saveIconArea) {
        gtk_widget_remove_tick_callback(this->saveIconArea, this->saveCheckTickId);
        this->saveCheckTickId = 0;
    }
    if (this->zoomPopover) {
        gtk_widget_destroy(this->zoomPopover);
        this->zoomPopover = nullptr;
    }
    if (this->control && this->control->getZoomControl()) {
        this->control->getZoomControl()->removeZoomListener(this);
    }
    if (this->hadj && this->hadjHandlerId != 0) {
        g_signal_handler_disconnect(this->hadj, this->hadjHandlerId);
    }
    if (this->vadj && this->vadjHandlerId != 0) {
        g_signal_handler_disconnect(this->vadj, this->vadjHandlerId);
    }
    if (this->searchBarWidget) {
        if (this->searchAllocHandlerId != 0) {
            g_signal_handler_disconnect(this->searchBarWidget, this->searchAllocHandlerId);
        }
        if (this->searchShowHandlerId != 0) {
            g_signal_handler_disconnect(this->searchBarWidget, this->searchShowHandlerId);
        }
        if (this->searchHideHandlerId != 0) {
            g_signal_handler_disconnect(this->searchBarWidget, this->searchHideHandlerId);
        }
    }
}

bool FloatingHud::isReduceMotionEnabled() const {
    return this->control && this->control->getSettings() && this->control->getSettings()->isReduceMotionEnabled();
}

void FloatingHud::updateBottomMargin() {
    // Non-floating 38px bottom status bar sits outside canvasOverlay and never overlaps PDF content.
}

void FloatingHud::notifySaveState(bool isSaved, bool hasDiskPath, bool animateCheck) {
    this->docIsSaved = isSaved;
    this->docHasDisk = hasDiskPath;
    if (this->saveLabel) {
        if (!isSaved) {
            gtk_label_set_text(GTK_LABEL(this->saveLabel), "未保存");
        } else if (hasDiskPath) {
            gtk_label_set_text(GTK_LABEL(this->saveLabel), "已保存");
        } else {
            gtk_label_set_text(GTK_LABEL(this->saveLabel), "新文档");
        }
    }
    if (animateCheck && isSaved && !isReduceMotionEnabled() && this->saveIconArea) {
        if (this->saveCheckTickId != 0) {
            gtk_widget_remove_tick_callback(this->saveIconArea, this->saveCheckTickId);
            this->saveCheckTickId = 0;
        }
        this->saveCheckProgress = 0.0;
        this->saveCheckStartUs = g_get_monotonic_time();
        this->saveCheckTickId = gtk_widget_add_tick_callback(
                this->saveIconArea,
                +[](GtkWidget* w, GdkFrameClock*, gpointer selfPtr) -> gboolean {
                    auto* self = static_cast<FloatingHud*>(selfPtr);
                    const double t = std::clamp(
                            static_cast<double>(g_get_monotonic_time() - self->saveCheckStartUs) / 240000.0, 0.0, 1.0);
                    const double inv = 1.0 - t;
                    self->saveCheckProgress = 1.0 - inv * inv * inv;
                    gtk_widget_queue_draw(w);
                    if (t >= 1.0) {
                        self->saveCheckProgress = 1.0;
                        self->saveCheckTickId = 0;
                        return G_SOURCE_REMOVE;
                    }
                    return G_SOURCE_CONTINUE;
                },
                this, nullptr);
    } else {
        this->saveCheckProgress = isSaved ? 1.0 : 0.0;
        if (this->saveIconArea) {
            gtk_widget_queue_draw(this->saveIconArea);
        }
    }
}

void FloatingHud::syncPaperThemeVisuals() {
    static const char* kNames[4] = {"原稿白", "象牙白", "暖米白", "雾灰白"};
    const int theme = (this->control && this->control->getSettings())
                              ? std::clamp(this->control->getSettings()->getReadingPaperTheme(), 0, 3)
                              : 0;
    if (this->paperLabel) {
        gtk_label_set_text(GTK_LABEL(this->paperLabel), kNames[theme]);
    }
    for (int i = 0; i < 4; ++i) {
        if (this->paperChoiceBtns[i]) {
            GtkStyleContext* sc = gtk_widget_get_style_context(this->paperChoiceBtns[i]);
            if (i == theme) gtk_style_context_add_class(sc, "active");
            else gtk_style_context_remove_class(sc, "active");
        }
        if (this->paperChoiceAreas[i]) {
            gtk_widget_queue_draw(this->paperChoiceAreas[i]);
        }
    }
    const bool paired = this->control && this->control->getSettings() &&
                        this->control->getSettings()->isShowPairedPages();
    if (this->barSingleBtn) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->barSingleBtn);
        if (!paired) gtk_style_context_add_class(sc, "active");
        else gtk_style_context_remove_class(sc, "active");
    }
    if (this->barPairedBtn) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->barPairedBtn);
        if (paired) gtk_style_context_add_class(sc, "active");
        else gtk_style_context_remove_class(sc, "active");
    }
    if (this->barSingleArea) gtk_widget_queue_draw(this->barSingleArea);
    if (this->barPairedArea) gtk_widget_queue_draw(this->barPairedArea);
}

void FloatingHud::refreshForDpiAndWidth(int viewportWidth) {
    if (viewportWidth > 80) {
        this->lastViewportWidth = viewportWidth;
    } else if (this->lastViewportWidth > 80) {
        viewportWidth = this->lastViewportWidth;
    }
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    const int glyphSz = StudioDpi::dp(14.0, refWin);
    for (GtkWidget* a: {this->prevArea, this->nextArea, this->zoomOutArea, this->zoomInArea, this->modeIconArea}) {
        if (a) {
            gtk_widget_set_size_request(a, glyphSz, glyphSz);
            gtk_widget_queue_draw(a);
        }
    }
    if (this->container) {
        gtk_widget_set_size_request(this->container, -1, StudioDpi::dp(38.0, refWin));
    }
    if (viewportWidth > 80) {
        const bool showZoomStep = (viewportWidth >= StudioDpi::dp(520.0, refWin));
        const bool showPaper = (viewportWidth >= StudioDpi::dp(640.0, refWin));
        const bool showPaperPrefix = (viewportWidth >= StudioDpi::dp(860.0, refWin));
        if (this->btnZoomOut) gtk_widget_set_visible(this->btnZoomOut, showZoomStep);
        if (this->btnZoomIn) gtk_widget_set_visible(this->btnZoomIn, showZoomStep);
        if (this->paperSwatchStrip) gtk_widget_set_visible(this->paperSwatchStrip, showPaper);
        if (this->paperPrefixLabel) gtk_widget_set_visible(this->paperPrefixLabel, showPaperPrefix);
        if (this->fitWidthBtn) gtk_widget_set_visible(this->fitWidthBtn, viewportWidth >= StudioDpi::dp(420.0, refWin));
    }
    syncPaperThemeVisuals();
}

int FloatingHud::getBottomClearancePx() const {
    return StudioDpi::dp(12.0, this->mainWindow ? this->mainWindow->getWindow() : nullptr);
}

void FloatingHud::collapseTemporarilyForTarget() {}

void FloatingHud::setSearchBarVisible(bool visible, int barHeight) {
    this->searchBarVisible = visible;
    if (barHeight > 0) {
        this->searchBarHeight = barHeight;
    }
    updateBottomMargin();
}

void FloatingHud::setSearchNavigating(bool navigating) { this->searchNavigating = navigating; }

void FloatingHud::connectScrollAdjustments(GtkAdjustment* h, GtkAdjustment* v) {
    if (this->hadj && this->hadjHandlerId != 0) {
        g_signal_handler_disconnect(this->hadj, this->hadjHandlerId);
    }
    if (this->vadj && this->vadjHandlerId != 0) {
        g_signal_handler_disconnect(this->vadj, this->vadjHandlerId);
    }
    this->hadj = h;
    this->vadj = v;
    if (this->hadj) {
        this->hadjHandlerId = g_signal_connect(this->hadj, "value-changed", G_CALLBACK(onAdjustmentChanged), this);
    }
    if (this->vadj) {
        this->vadjHandlerId = g_signal_connect(this->vadj, "value-changed", G_CALLBACK(onAdjustmentChanged), this);
    }
}

void FloatingHud::updatePageInfo(size_t currentPage, size_t pageCount) {
    if (!this->pageLabel) {
        return;
    }
    const size_t oneBased = (currentPage == npos) ? 1 : (currentPage + 1);
    const size_t dispCurr = pageCount == 0 ? 0 : std::clamp<size_t>(oneBased, 1, pageCount);
    this->cachedPage = dispCurr;
    this->cachedPageCount = pageCount;
    std::string text = std::to_string(dispCurr) + " / " + std::to_string(pageCount);
    gtk_label_set_text(GTK_LABEL(this->pageLabel), text.c_str());
    if (!this->searchNavigating) {
        notifyActivity();
    }
}

void FloatingHud::setModeIsDock(bool isDock) {
    this->modeIsDock = isDock;
    if (this->modeIconArea) {
        gtk_widget_queue_draw(this->modeIconArea);
    }
}

void FloatingHud::showJumpBack(size_t fromPageIdx) {
    this->jumpBackTargetPage = fromPageIdx;
    if (this->jumpBackBtn) {
        std::string lbl = "← 返回第 " + std::to_string(fromPageIdx + 1) + " 页";
        gtk_button_set_label(GTK_BUTTON(this->jumpBackBtn), lbl.c_str());
        gtk_widget_show(this->jumpBackBtn);
    }
    if (this->jumpBackSep) {
        gtk_widget_show(this->jumpBackSep);
    }
    if (this->jumpBackTimerId != 0) {
        g_source_remove(this->jumpBackTimerId);
    }
    this->jumpBackTimerId = g_timeout_add(
            8000,
            +[](gpointer selfPtr) -> gboolean {
                auto* self = static_cast<FloatingHud*>(selfPtr);
                self->jumpBackTimerId = 0;
                self->hideJumpBack();
                return G_SOURCE_REMOVE;
            },
            this);
    notifyActivity();
}

void FloatingHud::hideJumpBack() {
    if (this->jumpBackTimerId != 0) {
        g_source_remove(this->jumpBackTimerId);
        this->jumpBackTimerId = 0;
    }
    if (this->jumpBackBtn) {
        gtk_widget_hide(this->jumpBackBtn);
    }
    if (this->jumpBackSep) {
        gtk_widget_hide(this->jumpBackSep);
    }
}

void FloatingHud::updateZoomLabel() {
    if (!this->zoomLabel || !this->control || !this->control->getZoomControl()) {
        return;
    }
    ZoomControl* zc = this->control->getZoomControl();
    const int percent = static_cast<int>(std::lround(zc->getZoomReal() * 100.0));
    std::string txt = std::to_string(percent) + "%";
    gtk_label_set_text(GTK_LABEL(this->zoomLabel), txt.c_str());
    const bool isFit = zc->isZoomFitMode();
    if (this->fitWidthBtn) {
        this->syncingFitWidth = true;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->fitWidthBtn), isFit);
        this->syncingFitWidth = false;
    }
    if (this->zoom100Btn) {
        this->syncingZoom100 = true;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->zoom100Btn), !isFit && std::abs(percent - 100) <= 1);
        this->syncingZoom100 = false;
    }
}

void FloatingHud::zoomChanged() {
    updateZoomLabel();
    notifyActivity();
}

void FloatingHud::setSuppressed(bool sup) {
    if (this->suppressed == sup) {
        return;
    }
    this->suppressed = sup;
    if (!this->container) {
        return;
    }
    if (this->suppressed) {
        if (this->zoomPopover) gtk_popover_popdown(GTK_POPOVER(this->zoomPopover));
        gtk_widget_hide(this->container);
    } else {
        gtk_widget_show(this->container);
        syncPaperThemeVisuals();
    }
}

void FloatingHud::transitionForWorkspaceMode(bool toReading) {
    (void)toReading;
    syncPaperThemeVisuals();
}

void FloatingHud::notifyActivity() {}

void FloatingHud::notifyPenDown() {}

void FloatingHud::notifyPenUp() {}

void FloatingHud::stopFade() {
    if (this->fadeTickId != 0 && this->container) {
        gtk_widget_remove_tick_callback(this->container, this->fadeTickId);
        this->fadeTickId = 0;
    }
}

void FloatingHud::stopAutoHideTimer() {
    if (this->hideTimerId != 0) {
        g_source_remove(this->hideTimerId);
        this->hideTimerId = 0;
    }
}

void FloatingHud::scheduleAutoHide() {}

void FloatingHud::fadeTo(double, int) {}

gboolean FloatingHud::onFadeTick(GtkWidget*, GdkFrameClock*, gpointer) { return G_SOURCE_REMOVE; }

gboolean FloatingHud::onAutoHideTimeout(gpointer) { return G_SOURCE_REMOVE; }

gboolean FloatingHud::onHoverEnter(GtkWidget*, GdkEventCrossing*, gpointer) { return FALSE; }

gboolean FloatingHud::onHoverLeave(GtkWidget*, GdkEventCrossing*, gpointer) { return FALSE; }

void FloatingHud::onAdjustmentChanged(GtkAdjustment*, gpointer userData) {
    auto* self = static_cast<FloatingHud*>(userData);
    if (!self->searchNavigating) {
        self->notifyActivity();
    }
}
