#include "FloatingHud.h"
#include "StudioSpring.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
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
struct PaperThemeSpec {
    const char* name;
    const char* hex;
    double r, g, b;
};

static constexpr std::array<PaperThemeSpec, 4> kPaperThemes{{
        {"原稿白", "#FFFFFF", 1.0, 1.0, 1.0},
        {"象牙白", "#FFFEFA", 1.0, 254.0 / 255.0, 250.0 / 255.0},
        {"暖米白", "#F8F3E8", 248.0 / 255.0, 243.0 / 255.0, 232.0 / 255.0},
        {"雾灰白", "#F1F3F5", 241.0 / 255.0, 243.0 / 255.0, 245.0 / 255.0},
}};

void traceRoundedRect(cairo_t* cr, double rx, double ry, double rw, double rh, double rr) {
    rr = std::min({rr, rw * 0.5, rh * 0.5});
    cairo_new_sub_path(cr);
    cairo_arc(cr, rx + rw - rr, ry + rr, rr, -M_PI * 0.5, 0.0);
    cairo_arc(cr, rx + rw - rr, ry + rh - rr, rr, 0.0, M_PI * 0.5);
    cairo_arc(cr, rx + rr, ry + rh - rr, rr, M_PI * 0.5, M_PI);
    cairo_arc(cr, rx + rr, ry + rr, rr, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

enum class HudGlyph { Prev, Next, ExpandOut, ShrinkToCompact, MinimizeDash, DoubleNext, ZoomOut, ZoomIn, FitWidth };

struct HudGlyphData {
    MainWindow* win;
    Control* control;
    HudGlyph glyph;
    bool accent;
};

GtkWidget* makeHudGlyphWidget(MainWindow* win, Control* control, HudGlyph glyph, int boxDp, bool accent = false) {
    GtkWidget* refWin = win ? win->getWindow() : nullptr;
    GtkWidget* area = gtk_drawing_area_new();
    const int boxSz = StudioDpi::dp(static_cast<double>(boxDp), refWin);
    gtk_widget_set_size_request(area, boxSz, boxSz);
    auto* data = new HudGlyphData{win, control, glyph, accent};
    g_signal_connect_data(
            area, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer ptr) -> gboolean {
                auto* d = static_cast<HudGlyphData*>(ptr);
                const int width = gtk_widget_get_allocated_width(w);
                const int height = gtk_widget_get_allocated_height(w);
                const double cx = width * 0.5;
                const double cy = height * 0.5;
                const double s = std::min(width, height) / 18.0;
                const bool dark = d->win && d->win->isDarkTheme();

                if (d->glyph == HudGlyph::FitWidth) {
                    const bool isFit = d->control && d->control->getZoomControl() &&
                                       d->control->getZoomControl()->isZoomFitMode();
                    if (isFit) {
                        cairo_set_source_rgb(cr, dark ? 0x99 / 255.0 : 0x29 / 255.0,
                                             dark ? 0xBC / 255.0 : 0x5F / 255.0, dark ? 1.0 : 0xCF / 255.0);
                    } else if (dark) {
                        cairo_set_source_rgb(cr, 0xD8 / 255.0, 0xE0 / 255.0, 0xEC / 255.0);
                    } else {
                        cairo_set_source_rgb(cr, 0x4A / 255.0, 0x5D / 255.0, 0x75 / 255.0);
                    }
                    traceRoundedRect(cr, cx - 6.8 * s, cy - 5.4 * s, 13.6 * s, 10.8 * s, 1.8 * s);
                    cairo_set_line_width(cr, 1.45);
                    cairo_stroke(cr);
                    // Inner page band matching user reference image 4
                    traceRoundedRect(cr, cx - 4.7 * s, cy - 0.6 * s, 9.4 * s, 3.8 * s, 0.8 * s);
                    cairo_fill(cr);
                    return FALSE;
                }

                if (d->accent) {
                    if (dark) {
                        cairo_set_source_rgb(cr, 0x5E / 255.0, 0x97 / 255.0, 1.0);
                    } else {
                        cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
                    }
                } else if (dark) {
                    cairo_set_source_rgba(cr, 0x9E / 255.0, 0xAC / 255.0, 0xC0 / 255.0, 0.94);
                } else {
                    cairo_set_source_rgba(cr, 0x68 / 255.0, 0x77 / 255.0, 0x8D / 255.0, 0.94);
                }
                cairo_set_line_width(cr, d->accent ? 1.85 : 1.55);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

                switch (d->glyph) {
                    case HudGlyph::Prev:
                        cairo_move_to(cr, cx + 2.4 * s, cy - 4.2 * s);
                        cairo_line_to(cr, cx - 2.0 * s, cy);
                        cairo_line_to(cr, cx + 2.4 * s, cy + 4.2 * s);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::Next:
                        cairo_move_to(cr, cx - 2.2 * s, cy - 4.2 * s);
                        cairo_line_to(cr, cx + 2.2 * s, cy);
                        cairo_line_to(cr, cx - 2.2 * s, cy + 4.2 * s);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::ExpandOut:
                        // Vertical stop bar + left chevron indicating "expand navigation bar"
                        cairo_move_to(cr, cx - 3.6 * s, cy - 4.2 * s);
                        cairo_line_to(cr, cx - 3.6 * s, cy + 4.2 * s);
                        cairo_move_to(cr, cx + 3.2 * s, cy - 3.8 * s);
                        cairo_line_to(cr, cx - 0.8 * s, cy);
                        cairo_line_to(cr, cx + 3.2 * s, cy + 3.8 * s);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::ShrinkToCompact:
                        // Inward-chevron + vertical stop bar indicating "narrow to compact bar"
                        cairo_move_to(cr, cx - 3.6 * s, cy - 3.8 * s);
                        cairo_line_to(cr, cx + 0.6 * s, cy);
                        cairo_line_to(cr, cx - 3.6 * s, cy + 3.8 * s);
                        cairo_move_to(cr, cx + 3.4 * s, cy - 4.2 * s);
                        cairo_line_to(cr, cx + 3.4 * s, cy + 4.2 * s);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::MinimizeDash:
                        // Clean minimize bar indicating "collapse to corner tab"
                        cairo_move_to(cr, cx - 4.2 * s, cy + 1.8 * s);
                        cairo_line_to(cr, cx + 4.2 * s, cy + 1.8 * s);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::DoubleNext:
                        cairo_move_to(cr, cx - 4.0 * s, cy - 3.8 * s);
                        cairo_line_to(cr, cx - 0.5 * s, cy);
                        cairo_line_to(cr, cx - 4.0 * s, cy + 3.8 * s);
                        cairo_move_to(cr, cx + 0.5 * s, cy - 3.8 * s);
                        cairo_line_to(cr, cx + 4.0 * s, cy);
                        cairo_line_to(cr, cx + 0.5 * s, cy + 3.8 * s);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::ZoomOut:
                        cairo_move_to(cr, cx - 4.6 * s, cy);
                        cairo_line_to(cr, cx + 4.6 * s, cy);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::ZoomIn:
                        cairo_move_to(cr, cx - 4.6 * s, cy);
                        cairo_line_to(cr, cx + 4.6 * s, cy);
                        cairo_move_to(cr, cx, cy - 4.6 * s);
                        cairo_line_to(cr, cx, cy + 4.6 * s);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::FitWidth:
                        break;
                }
                return FALSE;
            }),
            data, [](gpointer ptr, GClosure*) { delete static_cast<HudGlyphData*>(ptr); }, GConnectFlags(0));
    gtk_widget_show(area);
    return area;
}

GtkWidget* makeHudBtn(MainWindow* win, Control* control, HudGlyph glyph, const char* tooltip, const char* cssClass,
                      int boxDp, bool accent = false, GtkWidget** outArea = nullptr) {
    GtkWidget* btn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(btn, FALSE);
    gtk_widget_set_tooltip_text(btn, tooltip);
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), cssClass);
    GtkWidget* area = makeHudGlyphWidget(win, control, glyph, boxDp, accent);
    if (outArea) {
        *outArea = area;
    }
    gtk_container_add(GTK_CONTAINER(btn), area);
    return btn;
}

GtkWidget* makeHudSep(GtkWidget* refWin) {
    GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_style_context_add_class(gtk_widget_get_style_context(sep), "hud-sep");
    const int m = StudioDpi::dp(8.0, refWin);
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
    GtkWidget* refWin = mainWindow ? mainWindow->getWindow() : nullptr;

    this->container = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_name(this->container, "studioFloatingHud");
    gtk_widget_set_halign(this->container, GTK_ALIGN_END);
    gtk_widget_set_valign(this->container, GTK_ALIGN_END);
    gtk_widget_set_margin_bottom(this->container, StudioDpi::dp(12.0, refWin));
    gtk_widget_set_margin_end(this->container, StudioDpi::dp(14.0, refWin));

    this->stateStack = gtk_stack_new();
    gtk_stack_set_homogeneous(GTK_STACK(this->stateStack), FALSE);
    gtk_stack_set_transition_type(GTK_STACK(this->stateStack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(this->stateStack), 140);
    gtk_box_pack_start(GTK_BOX(this->container), this->stateStack, FALSE, FALSE, 0);

    // Helper: create inline page jump stack (label <-> entry)
    auto makePageJumpStack = [&](GtkWidget*& outBtn, GtkWidget*& outLabel, GtkWidget*& outEntry) {
        GtkWidget* st = gtk_stack_new();
        gtk_stack_set_transition_type(GTK_STACK(st), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
        gtk_stack_set_transition_duration(GTK_STACK(st), 90);

        outBtn = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(outBtn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(outBtn, FALSE);
        gtk_widget_set_tooltip_text(outBtn, "点击输入页码快速跳转");
        gtk_style_context_add_class(gtk_widget_get_style_context(outBtn), "hud-page-jump-btn");
        outLabel = gtk_label_new("1 / 1");
        gtk_style_context_add_class(gtk_widget_get_style_context(outLabel), "hud-page-label");
        gtk_container_add(GTK_CONTAINER(outBtn), outLabel);

        outEntry = gtk_entry_new();
        gtk_entry_set_width_chars(GTK_ENTRY(outEntry), 4);
        gtk_entry_set_alignment(GTK_ENTRY(outEntry), 0.5f);
        gtk_style_context_add_class(gtk_widget_get_style_context(outEntry), "hud-page-entry");

        gtk_stack_add_named(GTK_STACK(st), outBtn, "label");
        gtk_stack_add_named(GTK_STACK(st), outEntry, "entry");
        gtk_stack_set_visible_child_name(GTK_STACK(st), "label");

        struct JumpCtx {
            FloatingHud* self;
            GtkWidget* stack;
            GtkWidget* entry;
        };
        auto* jc = new JumpCtx{this, st, outEntry};
        g_signal_connect_data(
                outBtn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer p) {
                    auto* c = static_cast<JumpCtx*>(p);
                    std::string cur = std::to_string(c->self->cachedPage);
                    gtk_entry_set_text(GTK_ENTRY(c->entry), cur.c_str());
                    gtk_stack_set_visible_child_name(GTK_STACK(c->stack), "entry");
                    gtk_widget_grab_focus(c->entry);
                    gtk_editable_select_region(GTK_EDITABLE(c->entry), 0, -1);
                }),
                jc, [](gpointer p, GClosure*) { delete static_cast<JumpCtx*>(p); }, GConnectFlags(0));

        g_signal_connect_data(
                outEntry, "activate",
                G_CALLBACK(+[](GtkEntry* entry, gpointer p) {
                    auto* c = static_cast<JumpCtx*>(p);
                    const char* txt = gtk_entry_get_text(entry);
                    if (txt && *txt) {
                        char* end = nullptr;
                        long pg = std::strtol(txt, &end, 10);
                        if (end != txt && pg >= 1 && c->self->cachedPageCount > 0) {
                            const size_t idx = static_cast<size_t>(
                                    std::clamp<long>(pg, 1, static_cast<long>(c->self->cachedPageCount)) - 1);
                            c->self->control->getScrollHandler()->scrollToPage(idx);
                        }
                    }
                    gtk_stack_set_visible_child_name(GTK_STACK(c->stack), "label");
                    if (c->self->mainWindow && c->self->mainWindow->getXournal()) {
                        gtk_widget_grab_focus(c->self->mainWindow->getXournal()->getWidget());
                    }
                }),
                new JumpCtx{this, st, outEntry}, [](gpointer p, GClosure*) { delete static_cast<JumpCtx*>(p); },
                GConnectFlags(0));

        g_signal_connect_data(
                outEntry, "focus-out-event",
                G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer p) -> gboolean {
                    auto* c = static_cast<JumpCtx*>(p);
                    gtk_stack_set_visible_child_name(GTK_STACK(c->stack), "label");
                    return FALSE;
                }),
                new JumpCtx{this, st, outEntry}, [](gpointer p, GClosure*) { delete static_cast<JumpCtx*>(p); },
                GConnectFlags(0));

        g_signal_connect_data(
                outEntry, "key-press-event",
                G_CALLBACK(+[](GtkWidget*, GdkEventKey* ev, gpointer p) -> gboolean {
                    if (ev && ev->keyval == GDK_KEY_Escape) {
                        auto* c = static_cast<JumpCtx*>(p);
                        gtk_stack_set_visible_child_name(GTK_STACK(c->stack), "label");
                        if (c->self->mainWindow && c->self->mainWindow->getXournal()) {
                            gtk_widget_grab_focus(c->self->mainWindow->getXournal()->getWidget());
                        }
                        return TRUE;
                    }
                    return FALSE;
                }),
                new JumpCtx{this, st, outEntry}, [](gpointer p, GClosure*) { delete static_cast<JumpCtx*>(p); },
                GConnectFlags(0));
        return st;
    };

    auto drawPaperIcon = +[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
        auto* self = static_cast<FloatingHud*>(selfPtr);
        const int t = (self->control && self->control->getSettings())
                              ? std::clamp(self->control->getSettings()->getReadingPaperTheme(), 0, 3)
                              : 0;
        const auto& sp = kPaperThemes[t];
        const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();
        const double ww = gtk_widget_get_allocated_width(w);
        const double hh = gtk_widget_get_allocated_height(w);
        const double s = std::min(ww, hh) / 16.0;
        cairo_save(cr);
        cairo_translate(cr, (ww - 16.0 * s) * 0.5, (hh - 16.0 * s) * 0.5);
        cairo_scale(cr, s, s);
        // Clean paper sheet outline filled with active paper reference tint
        cairo_move_to(cr, 3.0, 2.0);
        cairo_line_to(cr, 10.2, 2.0);
        cairo_line_to(cr, 13.0, 4.8);
        cairo_line_to(cr, 13.0, 14.0);
        cairo_line_to(cr, 3.0, 14.0);
        cairo_close_path(cr);
        cairo_set_source_rgb(cr, sp.r, sp.g, sp.b);
        cairo_fill_preserve(cr);
        if (dark) {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.52);
        } else {
            cairo_set_source_rgba(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0, 0.65);
        }
        cairo_set_line_width(cr, 1.15);
        cairo_stroke(cr);
        // Small dog-ear fold line
        cairo_move_to(cr, 10.2, 2.0);
        cairo_line_to(cr, 10.2, 4.8);
        cairo_line_to(cr, 13.0, 4.8);
        cairo_set_line_width(cr, 0.9);
        cairo_stroke(cr);
        cairo_restore(cr);
        return FALSE;
    };

    // =====================================================================
    // State 1: Compact (default floating capsule inspired by user images 4/5)
    // =====================================================================
    this->compactBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(3.0, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->compactBox), "studio-hud-capsule");
    gtk_widget_set_valign(this->compactBox, GTK_ALIGN_CENTER);

    this->compactExpandBtn = makeHudBtn(mainWindow, control, HudGlyph::ExpandOut, "展开完整底部导航栏",
                                        "hud-capsule-left-gray-btn", 15, false);
    g_signal_connect(this->compactExpandBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->setDisplayState(DisplayState::Expanded);
                     }),
                     this);

    this->compactPrevBtn = makeHudBtn(mainWindow, control, HudGlyph::Prev, "上一页", "hud-capsule-icon-btn", 14);
    g_signal_connect(this->compactPrevBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->control->getScrollHandler()->goToPreviousPage();
                     }),
                     this);

    this->compactPageStack =
            makePageJumpStack(this->compactPageBtn, this->compactPageLabel, this->compactPageEntry);

    this->compactNextBtn = makeHudBtn(mainWindow, control, HudGlyph::Next, "下一页", "hud-capsule-icon-btn", 14);
    g_signal_connect(this->compactNextBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->control->getScrollHandler()->goToNextPage();
                     }),
                     this);

    this->compactPaperBtn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->compactPaperBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->compactPaperBtn, FALSE);
    gtk_widget_set_tooltip_text(this->compactPaperBtn, "阅读纸张底色（点击选择，不影响导出 PDF）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->compactPaperBtn), "hud-capsule-icon-btn");
    this->compactPaperArea = gtk_drawing_area_new();
    gtk_widget_set_size_request(this->compactPaperArea, StudioDpi::dp(16.0, refWin), StudioDpi::dp(16.0, refWin));
    g_signal_connect(this->compactPaperArea, "draw", G_CALLBACK(drawPaperIcon), this);
    gtk_container_add(GTK_CONTAINER(this->compactPaperBtn), this->compactPaperArea);

    this->compactZoomOutBtn = makeHudBtn(mainWindow, control, HudGlyph::ZoomOut, "缩小", "hud-capsule-icon-btn", 15);
    g_signal_connect(this->compactZoomOutBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->control->getZoomControl()->zoomOneStep(ZOOM_OUT);
                     }),
                     this);

    this->compactZoomBtn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->compactZoomBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->compactZoomBtn, FALSE);
    gtk_widget_set_tooltip_text(this->compactZoomBtn, "缩放预设与阅读版式");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->compactZoomBtn), "hud-zoom-btn");
    this->compactZoomLabel = gtk_label_new("100%");
    gtk_container_add(GTK_CONTAINER(this->compactZoomBtn), this->compactZoomLabel);

    this->compactZoomInBtn = makeHudBtn(mainWindow, control, HudGlyph::ZoomIn, "放大", "hud-capsule-icon-btn", 15);
    g_signal_connect(this->compactZoomInBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->control->getZoomControl()->zoomOneStep(ZOOM_IN);
                     }),
                     this);

    this->compactFitBtn = makeHudBtn(mainWindow, control, HudGlyph::FitWidth, "自适应页面宽度", "hud-capsule-icon-btn",
                                     16, false, &this->compactFitArea);
    g_signal_connect(this->compactFitBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         if (!self->control || !self->control->getZoomControl()) return;
                         auto* zc = self->control->getZoomControl();
                         const bool next = !zc->isZoomFitMode();
                         if (next) zc->updateZoomFitValue();
                         zc->setZoomFitMode(next);
                         self->updateZoomLabel();
                     }),
                     this);

    this->compactCollapseBtn = makeHudBtn(mainWindow, control, HudGlyph::MinimizeDash, "收起至右下角小标签",
                                          "hud-capsule-right-blue-btn", 15, true);
    g_signal_connect(this->compactCollapseBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->setDisplayState(DisplayState::Collapsed);
                     }),
                     this);

    this->compactJumpBackRevealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(this->compactJumpBackRevealer),
                                     GTK_REVEALER_TRANSITION_TYPE_SLIDE_LEFT);
    gtk_revealer_set_transition_duration(GTK_REVEALER(this->compactJumpBackRevealer), 150);
    gtk_revealer_set_reveal_child(GTK_REVEALER(this->compactJumpBackRevealer), FALSE);
    this->compactJumpBackBtn = gtk_button_new_with_label("← 返回");
    gtk_button_set_relief(GTK_BUTTON(this->compactJumpBackBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->compactJumpBackBtn, FALSE);
    gtk_widget_set_tooltip_text(this->compactJumpBackBtn, "返回跳转前的位置 (Alt+←)");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->compactJumpBackBtn), "hud-jump-back-btn");
    g_signal_connect(this->compactJumpBackBtn, "clicked",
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
                     }),
                     this);
    gtk_container_add(GTK_CONTAINER(this->compactJumpBackRevealer), this->compactJumpBackBtn);

    gtk_box_pack_start(GTK_BOX(this->compactBox), this->compactExpandBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->compactBox), this->compactJumpBackRevealer, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->compactBox), this->compactPrevBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->compactBox), this->compactPageStack, FALSE, FALSE, 1);
    gtk_box_pack_start(GTK_BOX(this->compactBox), this->compactNextBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->compactBox), this->compactPaperBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->compactBox), makeHudSep(refWin), FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(this->compactBox), this->compactZoomOutBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->compactBox), this->compactZoomBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->compactBox), this->compactZoomInBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->compactBox), this->compactFitBtn, FALSE, FALSE, 1);
    gtk_box_pack_start(GTK_BOX(this->compactBox), this->compactCollapseBtn, FALSE, FALSE, 0);

    // =====================================================================
    // State 2: Expanded (full capsule bar, no exposed single/paired buttons)
    // =====================================================================
    this->expandedBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4.0, refWin));
    gtk_style_context_add_class(gtk_widget_get_style_context(this->expandedBox), "studio-hud-capsule");
    gtk_widget_set_valign(this->expandedBox, GTK_ALIGN_CENTER);

    this->expShrinkBtn = makeHudBtn(mainWindow, control, HudGlyph::ShrinkToCompact, "收窄为紧凑导航栏",
                                    "hud-capsule-left-gray-btn", 15, false);
    g_signal_connect(this->expShrinkBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->setDisplayState(DisplayState::Compact);
                     }),
                     this);

    this->saveBtn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->saveBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->saveBtn, FALSE);
    gtk_widget_set_tooltip_text(this->saveBtn, "保存文档 (Ctrl+S)");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->saveBtn), "status-bar-btn");
    GtkWidget* saveHb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4.0, refWin));
    this->saveIconArea = gtk_drawing_area_new();
    gtk_widget_set_size_request(this->saveIconArea, StudioDpi::dp(17.0, refWin), StudioDpi::dp(15.0, refWin));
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
                    if (dark) cairo_set_source_rgb(cr, 0xA2 / 255.0, 0xB1 / 255.0, 0xC8 / 255.0);
                    else cairo_set_source_rgb(cr, 0x65 / 255.0, 0x76 / 255.0, 0x8B / 255.0);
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
                        const double chkScale = std::clamp(self->saveCheckScale, 0.85, 1.20);
                        cairo_save(cr);
                        cairo_translate(cr, 12.2, 10.6);
                        cairo_scale(cr, chkScale, chkScale);
                        cairo_translate(cr, -12.2, -10.6);
                        if (p < 0.99) cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
                        const double p1 = std::min(1.0, p / 0.42);
                        const double p2 = std::clamp((p - 0.42) / 0.58, 0.0, 1.0);
                        cairo_move_to(cr, 9.0, 10.6);
                        cairo_line_to(cr, 9.0 + 2.3 * p1, 10.6 + 2.2 * p1);
                        if (p2 > 0.01) cairo_line_to(cr, 11.3 + 4.4 * p2, 12.8 - 4.4 * p2);
                        cairo_stroke(cr);
                        cairo_restore(cr);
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
                         if (self->control) self->control->save();
                     }),
                     this);

    this->jumpBackRevealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(this->jumpBackRevealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_LEFT);
    gtk_revealer_set_transition_duration(GTK_REVEALER(this->jumpBackRevealer), 150);
    gtk_revealer_set_reveal_child(GTK_REVEALER(this->jumpBackRevealer), FALSE);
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
                     }),
                     this);
    gtk_container_add(GTK_CONTAINER(this->jumpBackRevealer), this->jumpBackBtn);

    this->btnPrev = makeHudBtn(mainWindow, control, HudGlyph::Prev, "上一页", "hud-capsule-icon-btn", 14, false,
                               &this->prevArea);
    g_signal_connect(this->btnPrev, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->control->getScrollHandler()->goToPreviousPage();
                     }),
                     this);
    this->pageStack = makePageJumpStack(this->pageJumpBtn, this->pageLabel, this->pageJumpEntry);
    this->btnNext = makeHudBtn(mainWindow, control, HudGlyph::Next, "下一页", "hud-capsule-icon-btn", 14, false,
                               &this->nextArea);
    g_signal_connect(this->btnNext, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->control->getScrollHandler()->goToNextPage();
                     }),
                     this);

    this->btnZoomOut = makeHudBtn(mainWindow, control, HudGlyph::ZoomOut, "缩小", "hud-capsule-icon-btn", 15, false,
                                  &this->zoomOutArea);
    g_signal_connect(this->btnZoomOut, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->control->getZoomControl()->zoomOneStep(ZOOM_OUT);
                     }),
                     this);

    this->zoomMenuBtn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->zoomMenuBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->zoomMenuBtn, FALSE);
    gtk_widget_set_tooltip_text(this->zoomMenuBtn, "缩放预设与打开新 PDF 默认比例");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->zoomMenuBtn), "hud-zoom-btn");
    this->zoomLabel = gtk_label_new("100%");
    gtk_container_add(GTK_CONTAINER(this->zoomMenuBtn), this->zoomLabel);

    this->btnZoomIn = makeHudBtn(mainWindow, control, HudGlyph::ZoomIn, "放大", "hud-capsule-icon-btn", 15, false,
                                 &this->zoomInArea);
    g_signal_connect(this->btnZoomIn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->control->getZoomControl()->zoomOneStep(ZOOM_IN);
                     }),
                     this);

    this->fitWidthBtn = gtk_toggle_button_new_with_label("适宽");
    gtk_button_set_relief(GTK_BUTTON(this->fitWidthBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->fitWidthBtn, FALSE);
    gtk_widget_set_tooltip_text(this->fitWidthBtn, "自适应页面宽度缩放");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->fitWidthBtn), "hud-capsule-fit-btn");
    g_signal_connect(this->fitWidthBtn, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         if (self->syncingFitWidth || !self->control || !self->control->getZoomControl()) return;
                         auto* zc = self->control->getZoomControl();
                         const bool on = gtk_toggle_button_get_active(tb) != FALSE;
                         if (on) zc->updateZoomFitValue();
                         zc->setZoomFitMode(on);
                         self->updateZoomLabel();
                     }),
                     this);

    this->expPaperBtn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(this->expPaperBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->expPaperBtn, FALSE);
    gtk_widget_set_tooltip_text(this->expPaperBtn, "阅读纸张底色（点击弹出选项，不影响导出 PDF）");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->expPaperBtn), "status-bar-btn");
    GtkWidget* epHb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(5.0, refWin));
    this->expPaperArea = gtk_drawing_area_new();
    gtk_widget_set_size_request(this->expPaperArea, StudioDpi::dp(15.0, refWin), StudioDpi::dp(15.0, refWin));
    g_signal_connect(this->expPaperArea, "draw", G_CALLBACK(drawPaperIcon), this);
    this->expPaperLabel = gtk_label_new("原稿白 ▾");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->expPaperLabel), "status-bar-muted");
    gtk_box_pack_start(GTK_BOX(epHb), this->expPaperArea, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(epHb), this->expPaperLabel, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(this->expPaperBtn), epHb);

    this->expHideBtn = makeHudBtn(mainWindow, control, HudGlyph::MinimizeDash, "收起至右下角小标签",
                                  "hud-capsule-right-blue-btn", 15, true);
    g_signal_connect(this->expHideBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->setDisplayState(DisplayState::Collapsed);
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(this->expandedBox), this->expShrinkBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), this->saveBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), this->jumpBackRevealer, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), makeHudSep(refWin), FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), this->btnPrev, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), this->pageStack, FALSE, FALSE, 1);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), this->btnNext, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), makeHudSep(refWin), FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), this->btnZoomOut, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), this->zoomMenuBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), this->btnZoomIn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), this->fitWidthBtn, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), makeHudSep(refWin), FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), this->expPaperBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->expandedBox), this->expHideBtn, FALSE, FALSE, 0);

    // =====================================================================
    // State 3: Collapsed (tiny right-edge arrow pill)
    // =====================================================================
    this->collapsedBtn = makeHudBtn(mainWindow, control, HudGlyph::Prev, "展开底部导航栏", "hud-collapsed-tab-btn", 15,
                                    true, &this->collapsedArea);
    gtk_widget_set_valign(this->collapsedBtn, GTK_ALIGN_CENTER);
    g_signal_connect(this->collapsedBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<FloatingHud*>(selfPtr)->setDisplayState(DisplayState::Compact);
                     }),
                     this);

    gtk_stack_add_named(GTK_STACK(this->stateStack), this->compactBox, "compact");
    gtk_stack_add_named(GTK_STACK(this->stateStack), this->expandedBox, "expanded");
    gtk_stack_add_named(GTK_STACK(this->stateStack), this->collapsedBtn, "collapsed");

    // Shared popovers (re-anchored dynamically to whichever button triggered them)
    buildZoomPopover(this->compactZoomBtn);
    buildPaperPopover(this->compactPaperBtn);

    auto openZoomMenu = +[](GtkButton* b, gpointer selfPtr) {
        auto* self = static_cast<FloatingHud*>(selfPtr);
        gtk_popover_set_relative_to(GTK_POPOVER(self->zoomPopover), GTK_WIDGET(b));
        self->refreshZoomPopoverState();
        gtk_popover_popup(GTK_POPOVER(self->zoomPopover));
    };
    g_signal_connect(this->compactZoomBtn, "clicked", G_CALLBACK(openZoomMenu), this);
    g_signal_connect(this->zoomMenuBtn, "clicked", G_CALLBACK(openZoomMenu), this);

    auto openPaperMenu = +[](GtkButton* b, gpointer selfPtr) {
        auto* self = static_cast<FloatingHud*>(selfPtr);
        gtk_popover_set_relative_to(GTK_POPOVER(self->paperPopover), GTK_WIDGET(b));
        self->syncPaperThemeVisuals();
        gtk_popover_popup(GTK_POPOVER(self->paperPopover));
    };
    g_signal_connect(this->compactPaperBtn, "clicked", G_CALLBACK(openPaperMenu), this);
    g_signal_connect(this->expPaperBtn, "clicked", G_CALLBACK(openPaperMenu), this);

    g_signal_connect(this->container, "destroy",
                     G_CALLBACK(+[](GtkWidget*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->releasePopoversAndTicks();
                         self->saveIconArea = nullptr;
                         self->container = nullptr;
                     }),
                     this);

    gtk_widget_show_all(this->container);
    gtk_widget_hide(this->jumpBackBtn);

    this->control->getZoomControl()->addZoomListener(this);
    syncDisplayStateUi();
    syncPaperThemeVisuals();
    updateZoomLabel();
}

void FloatingHud::buildPaperPopover(GtkWidget* relativeBtn) {
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    this->paperPopover = gtk_popover_new(relativeBtn);
    g_object_ref_sink(this->paperPopover);
    gtk_popover_set_position(GTK_POPOVER(this->paperPopover), GTK_POS_TOP);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->paperPopover), "hud-zoom-popover");

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(3.0, refWin));
    gtk_widget_set_size_request(root, StudioDpi::dp(208.0, refWin), -1);
    GtkWidget* title = gtk_label_new("阅读纸张底色");
    gtk_widget_set_halign(title, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "hud-popover-title");
    gtk_box_pack_start(GTK_BOX(root), title, FALSE, FALSE, 2);

    struct PaperClickCtx {
        FloatingHud* self;
        int theme;
    };
    for (int t = 0; t < 4; ++t) {
        GtkWidget* btn = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(btn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "shape-picker-row");
        GtkWidget* hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, refWin));

        GtkWidget* chk = gtk_drawing_area_new();
        gtk_widget_set_size_request(chk, 18, 18);
        g_object_set_data(G_OBJECT(chk), "paper-idx", GINT_TO_POINTER(t));
        g_signal_connect(
                chk, "draw",
                G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
                    auto* self = static_cast<FloatingHud*>(selfPtr);
                    const int idx = std::clamp(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "paper-idx")), 0, 3);
                    const int cur = (self->control && self->control->getSettings())
                                            ? std::clamp(self->control->getSettings()->getReadingPaperTheme(), 0, 3)
                                            : 0;
                    const bool checked = (idx == cur);
                    const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();
                    const double ww = gtk_widget_get_allocated_width(w);
                    const double hh = gtk_widget_get_allocated_height(w);
                    const double sz = 14.5;
                    traceRoundedRect(cr, (ww - sz) * 0.5, (hh - sz) * 0.5, sz, sz, 3.8);
                    if (checked) {
                        cairo_set_source_rgb(cr, dark ? 0x4E / 255.0 : 0x29 / 255.0,
                                             dark ? 0x84 / 255.0 : 0x5F / 255.0,
                                             dark ? 0xF0 / 255.0 : 0xCF / 255.0);
                        cairo_fill(cr);
                        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
                        cairo_set_line_width(cr, 1.85);
                        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                        const double x = (ww - sz) * 0.5;
                        const double y = (hh - sz) * 0.5;
                        cairo_move_to(cr, x + 3.4, y + 7.5);
                        cairo_line_to(cr, x + 6.2, y + 10.2);
                        cairo_line_to(cr, x + 11.1, y + 4.6);
                        cairo_stroke(cr);
                    } else {
                        if (dark) cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.28);
                        else cairo_set_source_rgba(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0, 0.36);
                        cairo_set_line_width(cr, 1.25);
                        cairo_stroke(cr);
                    }
                    return FALSE;
                }),
                this);

        GtkWidget* chip = gtk_drawing_area_new();
        gtk_widget_set_size_request(chip, 16, 16);
        g_object_set_data(G_OBJECT(chip), "paper-idx", GINT_TO_POINTER(t));
        g_signal_connect(
                chip, "draw",
                G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
                    auto* self = static_cast<FloatingHud*>(selfPtr);
                    const int idx = std::clamp(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "paper-idx")), 0, 3);
                    const auto& sp = kPaperThemes[idx];
                    const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();
                    const double ww = gtk_widget_get_allocated_width(w);
                    const double hh = gtk_widget_get_allocated_height(w);
                    traceRoundedRect(cr, (ww - 14.0) * 0.5, (hh - 14.0) * 0.5, 14.0, 14.0, 3.6);
                    cairo_set_source_rgb(cr, sp.r, sp.g, sp.b);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgba(cr, dark ? 1.0 : 0x20 / 255.0, dark ? 1.0 : 0x32 / 255.0,
                                          dark ? 1.0 : 0x4A / 255.0, 0.24);
                    cairo_set_line_width(cr, 1.0);
                    cairo_stroke(cr);
                    return FALSE;
                }),
                this);

        GtkWidget* nameLbl = gtk_label_new(kPaperThemes[t].name);
        gtk_label_set_xalign(GTK_LABEL(nameLbl), 0.0f);
        GtkWidget* hexLbl = gtk_label_new(kPaperThemes[t].hex);
        gtk_style_context_add_class(gtk_widget_get_style_context(hexLbl), "status-bar-muted");

        gtk_box_pack_start(GTK_BOX(hb), chk, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(hb), chip, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(hb), nameLbl, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(hb), hexLbl, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(btn), hb);

        g_signal_connect_data(
                btn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer cp) {
                    auto* c = static_cast<PaperClickCtx*>(cp);
                    if (c->self->control && c->self->control->getSettings()) {
                        auto* st = c->self->control->getSettings();
                        st->transactionStart();
                        st->setDarkAutoAppliedPaper(false);
                        st->setReadingPaperTheme(c->theme);
                        st->transactionEnd();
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
                    gtk_popover_popdown(GTK_POPOVER(c->self->paperPopover));
                }),
                new PaperClickCtx{this, t}, [](gpointer cp, GClosure*) { delete static_cast<PaperClickCtx*>(cp); },
                GConnectFlags(0));

        this->paperCheckAreas[t] = chk;
        this->paperRowBtns[t] = btn;
        gtk_box_pack_start(GTK_BOX(root), btn, FALSE, FALSE, 0);
    }

    GtkWidget* hint = gtk_label_new("仅影响屏幕显示，不改导出 PDF");
    gtk_widget_set_halign(hint, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(hint), "status-bar-muted");
    gtk_widget_set_margin_top(hint, 3);
    gtk_box_pack_start(GTK_BOX(root), hint, FALSE, FALSE, 0);

    gtk_container_add(GTK_CONTAINER(this->paperPopover), root);
    gtk_widget_show_all(root);
}

void FloatingHud::buildZoomPopover(GtkWidget* relativeBtn) {
    this->zoomPopover = gtk_popover_new(relativeBtn);
    g_object_ref_sink(this->zoomPopover);
    gtk_popover_set_position(GTK_POPOVER(this->zoomPopover), GTK_POS_TOP);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->zoomPopover), "hud-zoom-popover");

    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(10.0, refWin));
    gtk_container_add(GTK_CONTAINER(this->zoomPopover), root);

    GtkWidget* quickTitle = gtk_label_new("当前视图缩放");
    gtk_widget_set_halign(quickTitle, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(quickTitle), "hud-popover-title");
    gtk_box_pack_start(GTK_BOX(root), quickTitle, FALSE, FALSE, 0);

    GtkWidget* quickGrid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(quickGrid), StudioDpi::dp(8.0, refWin));
    gtk_grid_set_column_spacing(GTK_GRID(quickGrid), StudioDpi::dp(8.0, refWin));
    gtk_grid_set_column_homogeneous(GTK_GRID(quickGrid), TRUE);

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

    gtk_grid_attach(GTK_GRID(quickGrid), qComfy, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(quickGrid), qFitW, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(quickGrid), qFitP, 2, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(quickGrid), makePctBtn("100%", 1.00), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(quickGrid), makePctBtn("125%", 1.25), 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(quickGrid), makePctBtn("150%", 1.50), 2, 1, 1, 1);
    gtk_box_pack_start(GTK_BOX(root), quickGrid, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);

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

    gtk_box_pack_start(GTK_BOX(root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);
    GtkWidget* layoutTitle = gtk_label_new("阅读版式");
    gtk_widget_set_halign(layoutTitle, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(layoutTitle), "hud-popover-title");
    gtk_box_pack_start(GTK_BOX(root), layoutTitle, FALSE, FALSE, 0);

    GtkWidget* layoutRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, refWin));
    gtk_box_set_homogeneous(GTK_BOX(layoutRow), TRUE);
    this->layoutSingleBtn = makeChipButton("单页连续");
    this->layoutPairedBtn = makeChipButton("双页并排");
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
                         self->control->getSettings()->setPairsOffset(0);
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
    if (!this->control || !this->control->getSettings()) return;
    Settings* s = this->control->getSettings();
    const int mode = s->getPdfOpenZoomMode();
    for (int i = 0; i < 4; i++) {
        if (!this->modeChipButtons[i]) continue;
        GtkStyleContext* ctx = gtk_widget_get_style_context(this->modeChipButtons[i]);
        if (i == mode) gtk_style_context_add_class(ctx, "active-mode");
        else gtk_style_context_remove_class(ctx, "active-mode");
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

void FloatingHud::releasePopoversAndTicks() {
    if (this->penRestoreTimerId != 0) {
        g_source_remove(this->penRestoreTimerId);
        this->penRestoreTimerId = 0;
    }
    if (this->saveCheckTickId != 0) {
        if (this->saveIconArea && GTK_IS_WIDGET(this->saveIconArea) &&
            !gtk_widget_in_destruction(this->saveIconArea)) {
            gtk_widget_remove_tick_callback(this->saveIconArea, this->saveCheckTickId);
        }
        this->saveCheckTickId = 0;
    }
    if (this->jumpBackPulseTickId != 0) {
        if (this->jumpBackBtn && GTK_IS_WIDGET(this->jumpBackBtn) &&
            !gtk_widget_in_destruction(this->jumpBackBtn)) {
            gtk_widget_remove_tick_callback(this->jumpBackBtn, this->jumpBackPulseTickId);
        }
        this->jumpBackPulseTickId = 0;
    }
    if (this->paperPopover) {
        if (GTK_IS_POPOVER(this->paperPopover)) {
            gtk_popover_set_relative_to(GTK_POPOVER(this->paperPopover), nullptr);
        }
        if (GTK_IS_WIDGET(this->paperPopover)) {
            gtk_widget_destroy(this->paperPopover);
        }
        g_object_unref(this->paperPopover);
        this->paperPopover = nullptr;
    }
    if (this->zoomPopover) {
        if (GTK_IS_POPOVER(this->zoomPopover)) {
            gtk_popover_set_relative_to(GTK_POPOVER(this->zoomPopover), nullptr);
        }
        if (GTK_IS_WIDGET(this->zoomPopover)) {
            gtk_widget_destroy(this->zoomPopover);
        }
        g_object_unref(this->zoomPopover);
        this->zoomPopover = nullptr;
    }
}

FloatingHud::~FloatingHud() {
    if (this->jumpBackTimerId != 0) {
        g_source_remove(this->jumpBackTimerId);
        this->jumpBackTimerId = 0;
    }
    if (this->jumpBackPulseTickId != 0) {
        if (this->jumpBackBtn && GTK_IS_WIDGET(this->jumpBackBtn) &&
            !gtk_widget_in_destruction(this->jumpBackBtn)) {
            gtk_widget_remove_tick_callback(this->jumpBackBtn, this->jumpBackPulseTickId);
        }
        this->jumpBackPulseTickId = 0;
        if (this->jumpBackBtn && GTK_IS_WIDGET(this->jumpBackBtn)) {
            gtk_widget_set_margin_start(this->jumpBackBtn, 0);
        }
    }
    if (this->container && G_IS_OBJECT(this->container)) {
        g_signal_handlers_disconnect_by_data(this->container, this);
    }
    releasePopoversAndTicks();
    this->saveIconArea = nullptr;
    this->container = nullptr;
    if (this->control && this->control->getZoomControl()) {
        this->control->getZoomControl()->removeZoomListener(this);
    }
    if (this->hadj) {
        g_object_remove_weak_pointer(G_OBJECT(this->hadj), reinterpret_cast<gpointer*>(&this->hadj));
        if (this->hadjHandlerId != 0 && G_IS_OBJECT(this->hadj)) {
            g_signal_handler_disconnect(this->hadj, this->hadjHandlerId);
        }
        this->hadj = nullptr;
        this->hadjHandlerId = 0;
    }
    if (this->vadj) {
        g_object_remove_weak_pointer(G_OBJECT(this->vadj), reinterpret_cast<gpointer*>(&this->vadj));
        if (this->vadjHandlerId != 0 && G_IS_OBJECT(this->vadj)) {
            g_signal_handler_disconnect(this->vadj, this->vadjHandlerId);
        }
        this->vadj = nullptr;
        this->vadjHandlerId = 0;
    }
}

bool FloatingHud::isReduceMotionEnabled() const {
    return this->control && this->control->getSettings() && this->control->getSettings()->isReduceMotionEnabled();
}

void FloatingHud::setDisplayStateInternal(DisplayState state) {
    this->displayState = state;
    if (this->paperPopover) gtk_popover_popdown(GTK_POPOVER(this->paperPopover));
    if (this->zoomPopover) gtk_popover_popdown(GTK_POPOVER(this->zoomPopover));
    syncDisplayStateUi();
}

void FloatingHud::setDisplayState(DisplayState state) {
    this->autoCollapsedForNarrow = false;
    if (this->stateStack) {
        gtk_stack_set_transition_duration(GTK_STACK(this->stateStack), isReduceMotionEnabled() ? 0 : 140);
    }
    setDisplayStateInternal(state);
}

void FloatingHud::setRightOverlayInsetPx(int insetPx) {
    this->externalRightInsetPx = insetPx;
    if (!this->container) return;
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    if (insetPx >= 0) {
        gtk_widget_set_margin_end(this->container, insetPx);
    } else {
        gtk_widget_set_margin_end(
                this->container,
                StudioDpi::dp(this->displayState == DisplayState::Collapsed ? 12.0 : 14.0, refWin));
    }
}

void FloatingHud::syncDisplayStateUi() {
    if (!this->stateStack || !this->container) return;
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    switch (this->displayState) {
        case DisplayState::Compact:
            gtk_stack_set_visible_child_name(GTK_STACK(this->stateStack), "compact");
            gtk_widget_set_margin_end(this->container,
                                      this->externalRightInsetPx >= 0 ? this->externalRightInsetPx
                                                                      : StudioDpi::dp(14.0, refWin));
            break;
        case DisplayState::Expanded:
            gtk_stack_set_visible_child_name(GTK_STACK(this->stateStack), "expanded");
            gtk_widget_set_margin_end(this->container,
                                      this->externalRightInsetPx >= 0 ? this->externalRightInsetPx
                                                                      : StudioDpi::dp(14.0, refWin));
            break;
        case DisplayState::Collapsed:
            gtk_stack_set_visible_child_name(GTK_STACK(this->stateStack), "collapsed");
            gtk_widget_set_margin_end(this->container,
                                      this->externalRightInsetPx >= 0 ? this->externalRightInsetPx
                                                                      : StudioDpi::dp(12.0, refWin));
            break;
    }
}

void FloatingHud::notifySaveState(bool isSaved, bool hasDiskPath, bool animateCheck) {
    this->docIsSaved = isSaved;
    this->docHasDisk = hasDiskPath;
    if (this->saveLabel) {
        if (!isSaved) gtk_label_set_text(GTK_LABEL(this->saveLabel), "未保存");
        else if (hasDiskPath) gtk_label_set_text(GTK_LABEL(this->saveLabel), "已保存");
        else gtk_label_set_text(GTK_LABEL(this->saveLabel), "新文档");
    }
    if (this->saveCheckTickId != 0) {
        if (this->saveIconArea && GTK_IS_WIDGET(this->saveIconArea) &&
            !gtk_widget_in_destruction(this->saveIconArea)) {
            gtk_widget_remove_tick_callback(this->saveIconArea, this->saveCheckTickId);
        }
        this->saveCheckTickId = 0;
    }
    if (animateCheck && isSaved && !isReduceMotionEnabled() && this->saveIconArea) {
        this->saveCheckProgress = 0.0;
        this->saveCheckScale = 0.92;
        this->saveCheckStartUs = g_get_monotonic_time();
        this->saveCheckTickId = gtk_widget_add_tick_callback(
                this->saveIconArea,
                +[](GtkWidget* w, GdkFrameClock* clk, gpointer selfPtr) -> gboolean {
                    auto* self = static_cast<FloatingHud*>(selfPtr);
                    const double sec = std::max(
                            0.0, static_cast<double>(StudioSpring::frameTimeUs(clk) - self->saveCheckStartUs) /
                                         1000000.0);
                    const double t = std::clamp(sec / 0.14, 0.0, 1.0);
                    const double inv = 1.0 - t;
                    self->saveCheckProgress = 1.0 - inv * inv * inv;
                    if (sec >= 0.085) {
                        const double pop = StudioSpring::sample(sec - 0.085, StudioSpring::Pop);
                        self->saveCheckScale = 0.92 + 0.08 * pop + 0.09 * std::max(0.0, pop - 1.0) * 6.0;
                    } else {
                        self->saveCheckScale = 0.92;
                    }
                    gtk_widget_queue_draw(w);
                    if (sec >= 0.30) {
                        self->saveCheckProgress = 1.0;
                        self->saveCheckScale = 1.0;
                        self->saveCheckTickId = 0;
                        return G_SOURCE_REMOVE;
                    }
                    return G_SOURCE_CONTINUE;
                },
                this, nullptr);
    } else {
        this->saveCheckProgress = isSaved ? 1.0 : 0.0;
        this->saveCheckScale = 1.0;
        if (this->saveIconArea) gtk_widget_queue_draw(this->saveIconArea);
    }
}

void FloatingHud::syncPaperThemeVisuals() {
    const int theme = (this->control && this->control->getSettings())
                              ? std::clamp(this->control->getSettings()->getReadingPaperTheme(), 0, 3)
                              : 0;
    if (this->expPaperLabel) {
        std::string txt = std::string(kPaperThemes[theme].name) + " ▾";
        gtk_label_set_text(GTK_LABEL(this->expPaperLabel), txt.c_str());
    }
    if (this->compactPaperArea) gtk_widget_queue_draw(this->compactPaperArea);
    if (this->expPaperArea) gtk_widget_queue_draw(this->expPaperArea);
    for (int i = 0; i < 4; ++i) {
        if (this->paperRowBtns[i]) {
            GtkStyleContext* sc = gtk_widget_get_style_context(this->paperRowBtns[i]);
            if (i == theme) gtk_style_context_add_class(sc, "active");
            else gtk_style_context_remove_class(sc, "active");
        }
        if (this->paperCheckAreas[i]) gtk_widget_queue_draw(this->paperCheckAreas[i]);
    }
}

void FloatingHud::updateResponsiveWidthOnly(int viewportWidth) {
    if (viewportWidth > 80) this->lastViewportWidth = viewportWidth;
    else if (this->lastViewportWidth > 80) viewportWidth = this->lastViewportWidth;

    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    if (viewportWidth > 80) {
        if (viewportWidth < StudioDpi::dp(640.0, refWin)) {
            if (this->displayState != DisplayState::Collapsed) {
                this->autoCollapsedForNarrow = true;
                setDisplayStateInternal(DisplayState::Collapsed);
            }
        } else if (viewportWidth >= StudioDpi::dp(680.0, refWin) && this->autoCollapsedForNarrow) {
            this->autoCollapsedForNarrow = false;
            if (this->displayState == DisplayState::Collapsed) {
                setDisplayStateInternal(DisplayState::Compact);
            }
        } else if (this->displayState == DisplayState::Expanded && viewportWidth < StudioDpi::dp(760.0, refWin)) {
            setDisplayStateInternal(DisplayState::Compact);
        }
    }
}

void FloatingHud::refreshForDpiAndWidth(int viewportWidth) {
    updateResponsiveWidthOnly(viewportWidth);
    syncPaperThemeVisuals();
    updateZoomLabel();
}

int FloatingHud::getBottomClearancePx() const {
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    if (this->suppressed || this->displayState == DisplayState::Collapsed) {
        return StudioDpi::dp(14.0, refWin);
    }
    return StudioDpi::dp(54.0, refWin);
}

void FloatingHud::collapseTemporarilyForTarget() {
    if (this->suppressed || this->tempCollapsed) {
        return;
    }
    this->stateBeforeTempCollapse = this->displayState;
    this->tempCollapsed = true;
    if (this->displayState != DisplayState::Collapsed) {
        setDisplayStateInternal(DisplayState::Collapsed);
    }
}

void FloatingHud::setSearchBarVisible(bool visible, int barHeight) {
    this->searchBarVisible = visible;
    if (barHeight > 0) this->searchBarHeight = barHeight;
    if (this->container) {
        GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
        const int baseBottom = StudioDpi::dp(14.0, refWin);
        gtk_widget_set_margin_bottom(this->container, visible ? (baseBottom + std::min(this->searchBarHeight, 56)) : baseBottom);
        gtk_widget_queue_resize(this->container);
    }
}

void FloatingHud::setSearchNavigating(bool navigating) {
    this->searchNavigating = navigating;
    if (!this->container) return;
    gtk_widget_set_opacity(this->container, navigating ? 0.55 : (this->penDodgeActive ? 0.12 : 1.0));
}

void FloatingHud::connectScrollAdjustments(GtkAdjustment* h, GtkAdjustment* v) {
    if (this->hadj) {
        g_object_remove_weak_pointer(G_OBJECT(this->hadj), reinterpret_cast<gpointer*>(&this->hadj));
        if (this->hadjHandlerId != 0 && G_IS_OBJECT(this->hadj)) {
            g_signal_handler_disconnect(this->hadj, this->hadjHandlerId);
        }
        this->hadjHandlerId = 0;
    }
    if (this->vadj) {
        g_object_remove_weak_pointer(G_OBJECT(this->vadj), reinterpret_cast<gpointer*>(&this->vadj));
        if (this->vadjHandlerId != 0 && G_IS_OBJECT(this->vadj)) {
            g_signal_handler_disconnect(this->vadj, this->vadjHandlerId);
        }
        this->vadjHandlerId = 0;
    }
    this->hadj = h;
    this->vadj = v;
    if (this->hadj) {
        g_object_add_weak_pointer(G_OBJECT(this->hadj), reinterpret_cast<gpointer*>(&this->hadj));
        this->hadjHandlerId = g_signal_connect(this->hadj, "value-changed", G_CALLBACK(onAdjustmentChanged), this);
    }
    if (this->vadj) {
        g_object_add_weak_pointer(G_OBJECT(this->vadj), reinterpret_cast<gpointer*>(&this->vadj));
        this->vadjHandlerId = g_signal_connect(this->vadj, "value-changed", G_CALLBACK(onAdjustmentChanged), this);
    }
}

void FloatingHud::updatePageLabels() {
    std::string text = std::to_string(this->cachedPage) + " / " + std::to_string(this->cachedPageCount);
    if (this->pageLabel) gtk_label_set_text(GTK_LABEL(this->pageLabel), text.c_str());
    if (this->compactPageLabel) gtk_label_set_text(GTK_LABEL(this->compactPageLabel), text.c_str());
}

void FloatingHud::updatePageInfo(size_t currentPage, size_t pageCount) {
    const size_t oneBased = (currentPage == npos) ? 1 : (currentPage + 1);
    const size_t dispCurr = pageCount == 0 ? 0 : std::clamp<size_t>(oneBased, 1, pageCount);
    this->cachedPage = dispCurr;
    this->cachedPageCount = pageCount;
    updatePageLabels();
}

void FloatingHud::setModeIsDock(bool isDock) { this->modeIsDock = isDock; }

void FloatingHud::showJumpBack(size_t fromPageIdx) {
    this->jumpBackTargetPage = fromPageIdx;
    const int dur = isReduceMotionEnabled() ? 0 : 150;
    if (this->jumpBackBtn) {
        std::string lbl = "← 返回第 " + std::to_string(fromPageIdx + 1) + " 页";
        gtk_button_set_label(GTK_BUTTON(this->jumpBackBtn), lbl.c_str());
    }
    if (this->compactJumpBackBtn) {
        std::string lbl = "← P." + std::to_string(fromPageIdx + 1);
        gtk_button_set_label(GTK_BUTTON(this->compactJumpBackBtn), lbl.c_str());
    }
    if (this->jumpBackRevealer) {
        gtk_revealer_set_transition_duration(GTK_REVEALER(this->jumpBackRevealer), dur);
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->jumpBackRevealer), TRUE);
    }
    if (this->compactJumpBackRevealer) {
        gtk_revealer_set_transition_duration(GTK_REVEALER(this->compactJumpBackRevealer), dur);
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->compactJumpBackRevealer), TRUE);
    }
    if (!isReduceMotionEnabled() && this->jumpBackBtn && gtk_widget_get_realized(this->jumpBackBtn)) {
        if (this->jumpBackPulseTickId != 0) {
            gtk_widget_remove_tick_callback(this->jumpBackBtn, this->jumpBackPulseTickId);
            this->jumpBackPulseTickId = 0;
        }
        this->jumpBackPulseStartUs = g_get_monotonic_time();
        this->jumpBackPulseTickId = gtk_widget_add_tick_callback(
                this->jumpBackBtn,
                +[](GtkWidget* w, GdkFrameClock* clk, gpointer selfPtr) -> gboolean {
                    auto* self = static_cast<FloatingHud*>(selfPtr);
                    const double sec = std::max(
                            0.0, static_cast<double>(StudioSpring::frameTimeUs(clk) - self->jumpBackPulseStartUs) /
                                         1000000.0);
                    const double wave = std::sin(std::clamp(sec / 0.20, 0.0, 1.0) * M_PI);
                    const int pullPx = static_cast<int>(std::lround(wave * 2.5));
                    gtk_widget_set_margin_start(w, std::max(0, 2 - pullPx));
                    if (sec >= 0.20) {
                        gtk_widget_set_margin_start(w, 0);
                        self->jumpBackPulseTickId = 0;
                        return G_SOURCE_REMOVE;
                    }
                    return G_SOURCE_CONTINUE;
                },
                this, nullptr);
    }
    if (this->jumpBackTimerId != 0) g_source_remove(this->jumpBackTimerId);
    this->jumpBackTimerId = g_timeout_add(
            8000,
            +[](gpointer selfPtr) -> gboolean {
                auto* self = static_cast<FloatingHud*>(selfPtr);
                self->jumpBackTimerId = 0;
                self->hideJumpBack();
                return G_SOURCE_REMOVE;
            },
            this);
}

void FloatingHud::hideJumpBack() {
    if (this->jumpBackTimerId != 0) {
        g_source_remove(this->jumpBackTimerId);
        this->jumpBackTimerId = 0;
    }
    if (this->jumpBackPulseTickId != 0) {
        if (this->jumpBackBtn && GTK_IS_WIDGET(this->jumpBackBtn) &&
            !gtk_widget_in_destruction(this->jumpBackBtn)) {
            gtk_widget_remove_tick_callback(this->jumpBackBtn, this->jumpBackPulseTickId);
        }
        this->jumpBackPulseTickId = 0;
        if (this->jumpBackBtn && GTK_IS_WIDGET(this->jumpBackBtn)) {
            gtk_widget_set_margin_start(this->jumpBackBtn, 0);
        }
    }
    const int dur = isReduceMotionEnabled() ? 0 : 150;
    if (this->jumpBackRevealer) {
        gtk_revealer_set_transition_duration(GTK_REVEALER(this->jumpBackRevealer), dur);
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->jumpBackRevealer), FALSE);
    }
    if (this->compactJumpBackRevealer) {
        gtk_revealer_set_transition_duration(GTK_REVEALER(this->compactJumpBackRevealer), dur);
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->compactJumpBackRevealer), FALSE);
    }
}

void FloatingHud::updateZoomLabel() {
    if (!this->control || !this->control->getZoomControl()) return;
    ZoomControl* zc = this->control->getZoomControl();
    const int percent = static_cast<int>(std::lround(zc->getZoomReal() * 100.0));
    std::string txt = std::to_string(percent) + "%";
    if (this->zoomLabel) gtk_label_set_text(GTK_LABEL(this->zoomLabel), txt.c_str());
    if (this->compactZoomLabel) gtk_label_set_text(GTK_LABEL(this->compactZoomLabel), txt.c_str());
    if (this->compactFitArea) gtk_widget_queue_draw(this->compactFitArea);
    const bool isFit = zc->isZoomFitMode();
    if (this->fitWidthBtn) {
        this->syncingFitWidth = true;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->fitWidthBtn), isFit);
        this->syncingFitWidth = false;
    }
}

void FloatingHud::zoomChanged() { updateZoomLabel(); }

void FloatingHud::setSuppressed(bool sup) {
    if (this->suppressed == sup) return;
    this->suppressed = sup;
    if (!this->container) return;
    if (this->suppressed) {
        if (this->zoomPopover) gtk_popover_popdown(GTK_POPOVER(this->zoomPopover));
        if (this->paperPopover) gtk_popover_popdown(GTK_POPOVER(this->paperPopover));
        gtk_widget_hide(this->container);
    } else {
        gtk_widget_show(this->container);
        syncDisplayStateUi();
        syncPaperThemeVisuals();
    }
}

void FloatingHud::transitionForWorkspaceMode(bool toReading) {
    (void)toReading;
    syncPaperThemeVisuals();
}

void FloatingHud::notifyActivity() {
    if (this->tempCollapsed) {
        this->tempCollapsed = false;
        if (!this->suppressed && this->displayState != this->stateBeforeTempCollapse) {
            setDisplayStateInternal(this->stateBeforeTempCollapse);
        }
    }
    if (this->penDodgeActive && !this->penDownActive && this->container) {
        this->penDodgeActive = false;
        gtk_widget_set_opacity(this->container, this->searchNavigating ? 0.55 : 1.0);
        gtk_widget_input_shape_combine_region(this->container, nullptr);
    }
}

void FloatingHud::notifyPointerAt(double overlayX, double overlayY, bool isPenDown) {
    if (!this->container || this->suppressed || !gtk_widget_get_mapped(this->container)) {
        return;
    }
    GtkWidget* refWin = this->mainWindow ? this->mainWindow->getWindow() : nullptr;
    GtkAllocation alloc{};
    gtk_widget_get_allocation(this->container, &alloc);
    const double pad = StudioDpi::dp(72.0, refWin);
    const bool nearHud = (overlayX >= alloc.x - pad && overlayX <= alloc.x + alloc.width + pad &&
                          overlayY >= alloc.y - pad && overlayY <= alloc.y + alloc.height + pad);
    if (isPenDown && nearHud) {
        if (this->penRestoreTimerId != 0) {
            g_source_remove(this->penRestoreTimerId);
            this->penRestoreTimerId = 0;
        }
        if (!this->penDodgeActive) {
            this->penDodgeActive = true;
            gtk_widget_set_opacity(this->container, 0.12);
            cairo_region_t* empty = cairo_region_create();
            gtk_widget_input_shape_combine_region(this->container, empty);
            cairo_region_destroy(empty);
        }
    } else if (!isPenDown && this->penDodgeActive) {
        notifyPenUp();
    }
}

void FloatingHud::notifyPenDown() {
    this->penDownActive = true;
    if (this->penRestoreTimerId != 0) {
        g_source_remove(this->penRestoreTimerId);
        this->penRestoreTimerId = 0;
    }
}

void FloatingHud::notifyPenUp() {
    this->penDownActive = false;
    if (!this->penDodgeActive) {
        return;
    }
    if (this->penRestoreTimerId != 0) {
        g_source_remove(this->penRestoreTimerId);
    }
    this->penRestoreTimerId = g_timeout_add(
            280,
            +[](gpointer selfPtr) -> gboolean {
                auto* self = static_cast<FloatingHud*>(selfPtr);
                self->penRestoreTimerId = 0;
                if (!self->penDownActive && self->container) {
                    self->penDodgeActive = false;
                    gtk_widget_set_opacity(self->container, self->searchNavigating ? 0.55 : 1.0);
                    gtk_widget_input_shape_combine_region(self->container, nullptr);
                }
                return G_SOURCE_REMOVE;
            },
            this);
}

void FloatingHud::onAdjustmentChanged(GtkAdjustment*, gpointer selfPtr) {
    auto* self = static_cast<FloatingHud*>(selfPtr);
    if (self && !self->penDownActive) {
        self->notifyActivity();
    }
}
