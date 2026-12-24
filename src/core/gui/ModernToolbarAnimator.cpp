#include "ModernToolbarAnimator.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
constexpr double ANIM_STIFFNESS = 22.0;  // framerate-independent exponential decay
constexpr double CORNER_RADIUS = 12.0;
constexpr double INSET_X = 2.0;
constexpr double INSET_Y = 2.0;

void drawRoundedRect(cairo_t* cr, double x, double y, double w, double h, double r) {
    r = std::min({r, w * 0.5, h * 0.5});
    if (w <= 0.0 || h <= 0.0) {
        return;
    }
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

bool isPrimaryToolAction(GtkWidget* btn) {
    if (!GTK_IS_TOGGLE_BUTTON(btn) || !GTK_IS_ACTIONABLE(btn)) {
        return false;
    }
    const char* actionName = gtk_actionable_get_action_name(GTK_ACTIONABLE(btn));
    if (!actionName) {
        return false;
    }
    return std::strcmp(actionName, "win.select-tool") == 0;
}

GtkWidget* findToggleButtonInItem(GtkWidget* w) {
    if (!w) {
        return nullptr;
    }
    if (GTK_IS_TOGGLE_BUTTON(w) && isPrimaryToolAction(w)) {
        return w;
    }
    if (GTK_IS_CONTAINER(w)) {
        GList* children = gtk_container_get_children(GTK_CONTAINER(w));
        for (GList* it = children; it != nullptr; it = it->next) {
            if (GtkWidget* found = findToggleButtonInItem(GTK_WIDGET(it->data))) {
                g_list_free(children);
                return found;
            }
        }
        g_list_free(children);
    }
    return nullptr;
}
}  // namespace

ModernToolbarAnimator::ModernToolbarAnimator(GtkToolbar* toolbar, std::function<Color()> getActiveColor,
                                             std::function<bool()> isDarkMode):
        toolbar(toolbar), getActiveColor(std::move(getActiveColor)), isDarkMode(std::move(isDarkMode)) {
    if (!this->toolbar) {
        return;
    }
    gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(this->toolbar)), "modern-animated-toolbar");
    this->drawSignalId = g_signal_connect(this->toolbar, "draw", G_CALLBACK(onDraw), this);
    this->destroySignalId = g_signal_connect(this->toolbar, "destroy", G_CALLBACK(onDestroy), this);
}

ModernToolbarAnimator::~ModernToolbarAnimator() {
    if (this->toolbar) {
        stopTick();
        if (this->drawSignalId != 0) {
            g_signal_handler_disconnect(this->toolbar, this->drawSignalId);
            this->drawSignalId = 0;
        }
        if (this->destroySignalId != 0) {
            g_signal_handler_disconnect(this->toolbar, this->destroySignalId);
            this->destroySignalId = 0;
        }
        this->toolbar = nullptr;
    }
}

void ModernToolbarAnimator::onDestroy(GtkWidget*, gpointer userData) {
    auto* self = static_cast<ModernToolbarAnimator*>(userData);
    self->tickId = 0;
    self->drawSignalId = 0;
    self->destroySignalId = 0;
    self->toolbar = nullptr;
}

void ModernToolbarAnimator::queueRedraw() {
    if (this->toolbar) {
        gtk_widget_queue_draw(GTK_WIDGET(this->toolbar));
    }
}

bool ModernToolbarAnimator::findActiveToolRect(GdkRectangle& outRect) const {
    if (!this->toolbar) {
        return false;
    }
    const int n = gtk_toolbar_get_n_items(this->toolbar);
    for (int i = 0; i < n; i++) {
        GtkToolItem* item = gtk_toolbar_get_nth_item(this->toolbar, i);
        if (!item || !gtk_widget_get_visible(GTK_WIDGET(item)) || !gtk_widget_get_child_visible(GTK_WIDGET(item))) {
            continue;
        }
        GtkWidget* btn = findToggleButtonInItem(GTK_WIDGET(item));
        if (!btn || !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(btn))) {
            continue;
        }
        GtkAllocation alloc{};
        gtk_widget_get_allocation(btn, &alloc);
        if (alloc.width <= 0 || alloc.height <= 0) {
            continue;
        }
        int tx = 0;
        int ty = 0;
        if (gtk_widget_translate_coordinates(btn, GTK_WIDGET(this->toolbar), 0, 0, &tx, &ty)) {
            outRect = {tx, ty, alloc.width, alloc.height};
            return true;
        }
    }
    return false;
}

void ModernToolbarAnimator::startTickIfNeeded() {
    if (this->tickId == 0 && this->toolbar) {
        this->lastFrameTimeUs = g_get_monotonic_time();
        this->tickId = gtk_widget_add_tick_callback(GTK_WIDGET(this->toolbar), onTick, this, nullptr);
    }
}

void ModernToolbarAnimator::stopTick() {
    if (this->tickId != 0 && this->toolbar) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(this->toolbar), this->tickId);
        this->tickId = 0;
    }
}

gboolean ModernToolbarAnimator::onTick(GtkWidget* widget, GdkFrameClock*, gpointer userData) {
    auto* self = static_cast<ModernToolbarAnimator*>(userData);
    const gint64 now = g_get_monotonic_time();
    double dt = static_cast<double>(now - self->lastFrameTimeUs) / 1000000.0;
    self->lastFrameTimeUs = now;
    dt = std::clamp(dt, 0.001, 0.05);

    const double factor = 1.0 - std::exp(-dt * ANIM_STIFFNESS);
    const double targetAlpha = self->hasTarget ? 1.0 : 0.0;

    self->currX += (self->targetX - self->currX) * factor;
    self->currY += (self->targetY - self->currY) * factor;
    self->currW += (self->targetW - self->currW) * factor;
    self->currH += (self->targetH - self->currH) * factor;
    self->currAlpha += (targetAlpha - self->currAlpha) * factor;

    gtk_widget_queue_draw(widget);

    const bool settled = std::abs(self->targetX - self->currX) < 0.35 && std::abs(self->targetY - self->currY) < 0.35 &&
                         std::abs(self->targetW - self->currW) < 0.35 && std::abs(self->targetH - self->currH) < 0.35 &&
                         std::abs(targetAlpha - self->currAlpha) < 0.02;

    if (settled) {
        self->currX = self->targetX;
        self->currY = self->targetY;
        self->currW = self->targetW;
        self->currH = self->targetH;
        self->currAlpha = targetAlpha;
        if (!self->hasTarget) {
            self->hasCurrent = false;
        }
        self->tickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean ModernToolbarAnimator::onDraw(GtkWidget*, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<ModernToolbarAnimator*>(userData);

    GdkRectangle activeRect{};
    if (self->findActiveToolRect(activeRect)) {
        const double nx = activeRect.x + INSET_X;
        const double ny = activeRect.y + INSET_Y;
        const double nw = std::max(0.0, activeRect.width - 2.0 * INSET_X);
        const double nh = std::max(0.0, activeRect.height - 2.0 * INSET_Y);

        if (!self->hasCurrent) {
            self->hasCurrent = true;
            self->currX = nx;
            self->currY = ny;
            self->currW = nw;
            self->currH = nh;
            self->currAlpha = 0.0;
        }
        const bool changed = !self->hasTarget || std::abs(nx - self->targetX) > 0.5 ||
                             std::abs(ny - self->targetY) > 0.5 || std::abs(nw - self->targetW) > 0.5 ||
                             std::abs(nh - self->targetH) > 0.5;
        self->hasTarget = true;
        self->targetX = nx;
        self->targetY = ny;
        self->targetW = nw;
        self->targetH = nh;
        if (changed || std::abs(self->currAlpha - 1.0) > 0.02) {
            self->startTickIfNeeded();
        }
    } else if (self->hasTarget) {
        self->hasTarget = false;
        self->startTickIfNeeded();
    }

    if (self->hasCurrent && self->currAlpha > 0.01) {
        const bool dark = self->isDarkMode ? self->isDarkMode() : false;
        const Color penColor = self->getActiveColor ? self->getActiveColor() : Color(0xFF2563EBU);

        cairo_save(cr);
        // Active sliding pill background
        drawRoundedRect(cr, self->currX, self->currY, self->currW, self->currH, CORNER_RADIUS);
        if (dark) {
            cairo_set_source_rgba(cr, 0.38, 0.65, 0.98, 0.22 * self->currAlpha);
        } else {
            cairo_set_source_rgba(cr, 0.15, 0.39, 0.92, 0.13 * self->currAlpha);
        }
        cairo_fill_preserve(cr);

        if (dark) {
            cairo_set_source_rgba(cr, 0.38, 0.65, 0.98, 0.34 * self->currAlpha);
        } else {
            cairo_set_source_rgba(cr, 0.15, 0.39, 0.92, 0.20 * self->currAlpha);
        }
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        // Dynamic pen-color indicator bar at the bottom of the pill
        const double barW = std::min(22.0, std::max(12.0, self->currW * 0.50));
        const double barH = 3.2;
        const double barX = self->currX + (self->currW - barW) * 0.5;
        const double barY = self->currY + self->currH - barH - 2.0;
        drawRoundedRect(cr, barX, barY, barW, barH, barH * 0.5);
        cairo_set_source_rgba(cr, penColor.red / 255.0, penColor.green / 255.0, penColor.blue / 255.0,
                              0.95 * self->currAlpha);
        cairo_fill(cr);
        cairo_restore(cr);
    }

    // Return FALSE so GTK draws toolbar tool buttons on top of the sliding pill.
    return FALSE;
}
