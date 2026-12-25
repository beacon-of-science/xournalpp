#include "ModernToolbarAnimator.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
constexpr double ANIM_STIFFNESS = 24.0;  // framerate-independent exponential decay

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

bool matchesToggleAction(GtkWidget* btn, const char* targetAction) {
    if (!GTK_IS_TOGGLE_BUTTON(btn) || !GTK_IS_ACTIONABLE(btn) || !targetAction) {
        return false;
    }
    const char* actionName = gtk_actionable_get_action_name(GTK_ACTIONABLE(btn));
    return actionName && std::strcmp(actionName, targetAction) == 0;
}

GtkWidget* findToggleButtonForAction(GtkWidget* w, const char* targetAction) {
    if (!w) {
        return nullptr;
    }
    if (matchesToggleAction(w, targetAction)) {
        return w;
    }
    if (GTK_IS_CONTAINER(w)) {
        GList* children = gtk_container_get_children(GTK_CONTAINER(w));
        for (GList* it = children; it != nullptr; it = it->next) {
            if (GtkWidget* found = findToggleButtonForAction(GTK_WIDGET(it->data), targetAction)) {
                g_list_free(children);
                return found;
            }
        }
        g_list_free(children);
    }
    return nullptr;
}
}  // namespace

bool ModernToolbarAnimator::PillTrack::tickStep(double factor) {
    const double targetAlpha = this->hasTarget ? 1.0 : 0.0;
    this->currX += (this->targetX - this->currX) * factor;
    this->currY += (this->targetY - this->currY) * factor;
    this->currW += (this->targetW - this->currW) * factor;
    this->currH += (this->targetH - this->currH) * factor;
    this->currAlpha += (targetAlpha - this->currAlpha) * factor;

    const bool settled = std::abs(this->targetX - this->currX) < 0.35 &&
                         std::abs(this->targetY - this->currY) < 0.35 &&
                         std::abs(this->targetW - this->currW) < 0.35 &&
                         std::abs(this->targetH - this->currH) < 0.35 &&
                         std::abs(targetAlpha - this->currAlpha) < 0.02;
    if (settled) {
        this->currX = this->targetX;
        this->currY = this->targetY;
        this->currW = this->targetW;
        this->currH = this->targetH;
        this->currAlpha = targetAlpha;
        if (!this->hasTarget) {
            this->hasCurrent = false;
        }
    }
    return settled;
}

void ModernToolbarAnimator::PillTrack::syncTarget(bool found, const GdkRectangle& rect, bool& needTick) {
    if (found) {
        const double nx = rect.x + this->insetX;
        const double ny = rect.y + this->insetY;
        const double nw = std::max(0.0, rect.width - 2.0 * this->insetX);
        const double nh = std::max(0.0, rect.height - 2.0 * this->insetY);

        if (!this->hasCurrent) {
            this->hasCurrent = true;
            this->currX = nx;
            this->currY = ny;
            this->currW = nw;
            this->currH = nh;
            this->currAlpha = 0.0;
        }
        const bool changed = !this->hasTarget || std::abs(nx - this->targetX) > 0.5 ||
                             std::abs(ny - this->targetY) > 0.5 || std::abs(nw - this->targetW) > 0.5 ||
                             std::abs(nh - this->targetH) > 0.5;
        this->hasTarget = true;
        this->targetX = nx;
        this->targetY = ny;
        this->targetW = nw;
        this->targetH = nh;
        if (changed || std::abs(this->currAlpha - 1.0) > 0.02) {
            needTick = true;
        }
    } else if (this->hasTarget) {
        this->hasTarget = false;
        needTick = true;
    }
}

void ModernToolbarAnimator::PillTrack::draw(cairo_t* cr, bool dark) const {
    if (!this->hasCurrent || this->currAlpha <= 0.01) {
        return;
    }

    cairo_save(cr);
    drawRoundedRect(cr, this->currX, this->currY, this->currW, this->currH, this->cornerRadius);
    if (dark) {
        const double baseAlpha = this->drawBottomBar ? 0.24 : 0.26;
        cairo_set_source_rgba(cr, 0.278, 0.482, 0.918, baseAlpha * this->currAlpha);
    } else {
        cairo_set_source_rgba(cr, 0.906, 0.937, 1.0, 1.0 * this->currAlpha);
    }
    cairo_fill(cr);

    if (this->drawBottomBar) {
        const double barW = std::min(18.0, std::max(12.0, this->currW * 0.42));
        const double barH = 2.6;
        const double barX = this->currX + (this->currW - barW) * 0.5;
        const double barY = this->currY + this->currH - barH - 3.0;
        drawRoundedRect(cr, barX, barY, barW, barH, barH * 0.5);
        if (dark) {
            cairo_set_source_rgba(cr, 0.478, 0.655, 1.0, 0.95 * this->currAlpha);  // #7AA7FF
        } else {
            cairo_set_source_rgba(cr, 0.161, 0.373, 0.812, 0.96 * this->currAlpha);  // #295FCF
        }
        cairo_fill(cr);
    }
    cairo_restore(cr);
}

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

bool ModernToolbarAnimator::findActiveRectForAction(const char* actionName, GdkRectangle& outRect) const {
    if (!this->toolbar || !actionName) {
        return false;
    }
    const int n = gtk_toolbar_get_n_items(this->toolbar);
    for (int i = 0; i < n; i++) {
        GtkToolItem* item = gtk_toolbar_get_nth_item(this->toolbar, i);
        if (!item || !gtk_widget_get_visible(GTK_WIDGET(item)) || !gtk_widget_get_child_visible(GTK_WIDGET(item))) {
            continue;
        }
        GtkWidget* btn = findToggleButtonForAction(GTK_WIDGET(item), actionName);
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
    const bool toolDone = self->toolTrack.tickStep(factor);
    const bool sizeDone = self->sizeTrack.tickStep(factor);

    gtk_widget_queue_draw(widget);

    if (toolDone && sizeDone) {
        self->tickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean ModernToolbarAnimator::onDraw(GtkWidget*, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<ModernToolbarAnimator*>(userData);

    bool needTick = false;
    GdkRectangle toolRect{};
    self->toolTrack.syncTarget(self->findActiveRectForAction(self->toolTrack.actionName, toolRect), toolRect, needTick);
    GdkRectangle sizeRect{};
    self->sizeTrack.syncTarget(self->findActiveRectForAction(self->sizeTrack.actionName, sizeRect), sizeRect, needTick);

    if (needTick) {
        self->startTickIfNeeded();
    }

    const bool dark = self->isDarkMode ? self->isDarkMode() : false;
    self->toolTrack.draw(cr, dark);
    self->sizeTrack.draw(cr, dark);

    // Return FALSE so GTK draws toolbar tool buttons on top of the sliding pills.
    return FALSE;
}
