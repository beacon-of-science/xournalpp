#include "FloatingHud.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "control/Control.h"
#include "control/ScrollHandler.h"
#include "control/zoom/ZoomControl.h"
#include "gui/MainWindow.h"

namespace {
constexpr int FADE_IN_MS = 140;
constexpr int FADE_OUT_MS = 300;
constexpr guint AUTO_HIDE_DELAY_MS = 2000;

enum class HudGlyph { Prev, Next, ZoomOut, ZoomIn, ModeToggle };

struct HudGlyphData {
    MainWindow* win;
    HudGlyph glyph;
    bool* modeIsDockPtr;
};

GtkWidget* makeHudGlyphWidget(MainWindow* win, HudGlyph glyph, bool* modeIsDockPtr = nullptr) {
    GtkWidget* area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, 16, 16);
    auto* data = new HudGlyphData{win, glyph, modeIsDockPtr};
    g_signal_connect_data(
            area, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer ptr) -> gboolean {
                auto* d = static_cast<HudGlyphData*>(ptr);
                const int width = gtk_widget_get_allocated_width(w);
                const int height = gtk_widget_get_allocated_height(w);
                const double cx = width * 0.5;
                const double cy = height * 0.5;

                const bool dark = d->win && d->win->isDarkTheme();
                if (dark) {
                    cairo_set_source_rgba(cr, 0.90, 0.92, 0.96, 0.90);
                } else {
                    cairo_set_source_rgba(cr, 0.16, 0.21, 0.29, 0.88);
                }
                cairo_set_line_width(cr, 1.65);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

                switch (d->glyph) {
                    case HudGlyph::Prev:
                        cairo_move_to(cr, cx + 2.5, cy - 4.2);
                        cairo_line_to(cr, cx - 2.0, cy);
                        cairo_line_to(cr, cx + 2.5, cy + 4.2);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::Next:
                        cairo_move_to(cr, cx - 2.5, cy - 4.2);
                        cairo_line_to(cr, cx + 2.0, cy);
                        cairo_line_to(cr, cx - 2.5, cy + 4.2);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::ZoomOut:
                        cairo_move_to(cr, cx - 4.2, cy);
                        cairo_line_to(cr, cx + 4.2, cy);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::ZoomIn:
                        cairo_move_to(cr, cx - 4.2, cy);
                        cairo_line_to(cr, cx + 4.2, cy);
                        cairo_move_to(cr, cx, cy - 4.2);
                        cairo_line_to(cr, cx, cy + 4.2);
                        cairo_stroke(cr);
                        break;
                    case HudGlyph::ModeToggle: {
                        const bool isDock = d->modeIsDockPtr && *d->modeIsDockPtr;
                        // Outer frame
                        cairo_rectangle(cr, cx - 5.2, cy - 4.6, 10.4, 9.2);
                        cairo_stroke(cr);
                        if (isDock) {
                            // Show top-bar indicator (click to go to top pill mode)
                            cairo_rectangle(cr, cx - 3.6, cy - 3.0, 7.2, 2.0);
                            cairo_fill(cr);
                        } else {
                            // Show left-dock indicator (click to go to floating dock mode)
                            cairo_rectangle(cr, cx - 3.6, cy - 2.8, 2.2, 5.6);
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

GtkWidget* makeHudSeparator() {
    GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_style_context_add_class(gtk_widget_get_style_context(sep), "hud-sep");
    gtk_widget_set_margin_top(sep, 4);
    gtk_widget_set_margin_bottom(sep, 4);
    return sep;
}
}  // namespace

FloatingHud::FloatingHud(MainWindow* mainWindow, GtkOverlay* overlay, Control* control,
                         std::function<void()> onToggleMode):
        mainWindow(mainWindow), overlay(overlay), control(control), onToggleMode(std::move(onToggleMode)) {
    GtkWidget* eventBox = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(eventBox), FALSE);
    gtk_widget_add_events(eventBox, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
    g_signal_connect(eventBox, "enter-notify-event", G_CALLBACK(onHoverEnter), this);
    g_signal_connect(eventBox, "leave-notify-event", G_CALLBACK(onHoverLeave), this);

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(box), "floating-hud");
    gtk_container_add(GTK_CONTAINER(eventBox), box);

    // Page navigation cluster
    GtkWidget* btnPrev = makeHudButton(mainWindow, HudGlyph::Prev, "Previous page");
    g_signal_connect(btnPrev, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->control->getScrollHandler()->goToPreviousPage();
                         self->notifyActivity();
                     }),
                     this);

    this->pageLabel = gtk_label_new("1 / 1");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->pageLabel), "hud-page-label");

    GtkWidget* btnNext = makeHudButton(mainWindow, HudGlyph::Next, "Next page");
    g_signal_connect(btnNext, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->control->getScrollHandler()->goToNextPage();
                         self->notifyActivity();
                     }),
                     this);

    // Zoom cluster
    GtkWidget* btnZoomOut = makeHudButton(mainWindow, HudGlyph::ZoomOut, "Zoom out");
    g_signal_connect(btnZoomOut, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->control->getZoomControl()->zoomOneStep(ZOOM_OUT);
                         self->notifyActivity();
                     }),
                     this);

    GtkWidget* btnZoomReset = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(btnZoomReset), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(btnZoomReset, FALSE);
    gtk_widget_set_tooltip_text(btnZoomReset, "Click to toggle Fit Width / 100%");
    gtk_style_context_add_class(gtk_widget_get_style_context(btnZoomReset), "hud-zoom-btn");
    this->zoomLabel = gtk_label_new("100%");
    gtk_container_add(GTK_CONTAINER(btnZoomReset), this->zoomLabel);
    g_signal_connect(btnZoomReset, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         auto* zc = self->control->getZoomControl();
                         if (zc->isZoomFitMode()) {
                             zc->setZoomFitMode(false);
                             zc->zoom100();
                         } else {
                             zc->setZoomFitMode(true);
                         }
                         self->notifyActivity();
                     }),
                     this);

    GtkWidget* btnZoomIn = makeHudButton(mainWindow, HudGlyph::ZoomIn, "Zoom in");
    g_signal_connect(btnZoomIn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         self->control->getZoomControl()->zoomOneStep(ZOOM_IN);
                         self->notifyActivity();
                     }),
                     this);

    // Studio mode switch button
    GtkWidget* btnMode =
            makeHudButton(mainWindow, HudGlyph::ModeToggle, "Toggle Top Pill / Floating Dock mode",
                          &this->modeIsDock, &this->modeIconArea);
    g_signal_connect(btnMode, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<FloatingHud*>(selfPtr);
                         if (self->onToggleMode) {
                             self->onToggleMode();
                         }
                         self->notifyActivity();
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(box), btnPrev, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), this->pageLabel, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(box), btnNext, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), makeHudSeparator(), FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(box), btnZoomOut, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), btnZoomReset, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), btnZoomIn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), makeHudSeparator(), FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(box), btnMode, FALSE, FALSE, 0);

    this->container = eventBox;
    gtk_widget_set_halign(this->container, GTK_ALIGN_END);
    gtk_widget_set_valign(this->container, GTK_ALIGN_END);
    gtk_widget_set_margin_end(this->container, 18);
    gtk_widget_set_margin_bottom(this->container, 18);
    gtk_widget_set_opacity(this->container, this->currOpacity);

    gtk_overlay_add_overlay(this->overlay, this->container);
    gtk_overlay_set_overlay_pass_through(this->overlay, this->container, FALSE);
    gtk_widget_show_all(this->container);

    this->control->getZoomControl()->addZoomListener(this);
    updateZoomLabel();
    scheduleAutoHide();
}

FloatingHud::~FloatingHud() {
    stopFade();
    stopAutoHideTimer();
    if (this->control && this->control->getZoomControl()) {
        this->control->getZoomControl()->removeZoomListener(this);
    }
    if (this->hadj && this->hadjHandlerId != 0) {
        g_signal_handler_disconnect(this->hadj, this->hadjHandlerId);
    }
    if (this->vadj && this->vadjHandlerId != 0) {
        g_signal_handler_disconnect(this->vadj, this->vadjHandlerId);
    }
}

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
    const size_t dispCurr = pageCount == 0 ? 0 : std::min(currentPage, pageCount);
    std::string text = std::to_string(dispCurr) + " / " + std::to_string(pageCount);
    gtk_label_set_text(GTK_LABEL(this->pageLabel), text.c_str());
    notifyActivity();
}

void FloatingHud::setModeIsDock(bool isDock) {
    this->modeIsDock = isDock;
    if (this->modeIconArea) {
        gtk_widget_queue_draw(this->modeIconArea);
    }
}

void FloatingHud::updateZoomLabel() {
    if (!this->zoomLabel || !this->control || !this->control->getZoomControl()) {
        return;
    }
    const int percent = static_cast<int>(std::lround(this->control->getZoomControl()->getZoomReal() * 100.0));
    std::string txt = std::to_string(percent) + "%";
    gtk_label_set_text(GTK_LABEL(this->zoomLabel), txt.c_str());
}

void FloatingHud::zoomChanged() {
    updateZoomLabel();
    notifyActivity();
}

void FloatingHud::notifyActivity() {
    if (!this->container) {
        return;
    }
    gtk_overlay_set_overlay_pass_through(this->overlay, this->container, FALSE);
    fadeTo(1.0, FADE_IN_MS);
    scheduleAutoHide();
}

void FloatingHud::notifyPenDown() {
    if (!this->container) {
        return;
    }
    stopAutoHideTimer();
    gtk_overlay_set_overlay_pass_through(this->overlay, this->container, TRUE);
    fadeTo(0.0, FADE_OUT_MS);
}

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

void FloatingHud::scheduleAutoHide() {
    stopAutoHideTimer();
    if (this->pointerInside) {
        return;
    }
    this->hideTimerId = g_timeout_add(AUTO_HIDE_DELAY_MS, onAutoHideTimeout, this);
}

void FloatingHud::fadeTo(double targetOpacity, int durationMs) {
    if (!this->container) {
        return;
    }
    if (std::abs(this->fadeTarget - targetOpacity) < 0.01 &&
        (this->fadeTickId != 0 || std::abs(this->currOpacity - targetOpacity) < 0.01)) {
        return;
    }
    stopFade();
    this->fadeFrom = this->currOpacity;
    this->fadeTarget = targetOpacity;
    this->fadeStartTimeUs = g_get_monotonic_time();
    this->fadeDurationUs = static_cast<gint64>(std::max(durationMs, 16)) * 1000;
    this->fadeTickId = gtk_widget_add_tick_callback(this->container, onFadeTick, this, nullptr);
}

gboolean FloatingHud::onFadeTick(GtkWidget*, GdkFrameClock*, gpointer userData) {
    auto* self = static_cast<FloatingHud*>(userData);
    const gint64 elapsed = g_get_monotonic_time() - self->fadeStartTimeUs;
    const double t = std::clamp(static_cast<double>(elapsed) / static_cast<double>(self->fadeDurationUs), 0.0, 1.0);
    const double inv = 1.0 - t;
    const double ease = 1.0 - inv * inv * inv;

    self->currOpacity = self->fadeFrom + (self->fadeTarget - self->fadeFrom) * ease;
    gtk_widget_set_opacity(self->container, self->currOpacity);

    if (t >= 1.0) {
        self->currOpacity = self->fadeTarget;
        self->fadeTickId = 0;
        if (self->fadeTarget <= 0.01) {
            gtk_overlay_set_overlay_pass_through(self->overlay, self->container, TRUE);
        }
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean FloatingHud::onAutoHideTimeout(gpointer userData) {
    auto* self = static_cast<FloatingHud*>(userData);
    self->hideTimerId = 0;
    if (!self->pointerInside) {
        self->fadeTo(0.0, FADE_OUT_MS);
    }
    return G_SOURCE_REMOVE;
}

gboolean FloatingHud::onHoverEnter(GtkWidget*, GdkEventCrossing*, gpointer userData) {
    auto* self = static_cast<FloatingHud*>(userData);
    self->pointerInside = true;
    self->stopAutoHideTimer();
    gtk_overlay_set_overlay_pass_through(self->overlay, self->container, FALSE);
    self->fadeTo(1.0, FADE_IN_MS);
    return FALSE;
}

gboolean FloatingHud::onHoverLeave(GtkWidget*, GdkEventCrossing*, gpointer userData) {
    auto* self = static_cast<FloatingHud*>(userData);
    self->pointerInside = false;
    self->scheduleAutoHide();
    return FALSE;
}

void FloatingHud::onAdjustmentChanged(GtkAdjustment*, gpointer userData) {
    static_cast<FloatingHud*>(userData)->notifyActivity();
}
