#include "ModernToolbarAnimator.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
constexpr double ALPHA_RAMP_SEC = 0.14;  // Monotonic opacity ramp (never overshoot alpha)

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

bool ModernToolbarAnimator::PillTrack::tickStep(double dt) {
    const double targetAlpha = this->hasTarget ? 1.0 : 0.0;
    if (this->hasCurrent) {
        this->centerX.step(dt, StudioSpring::Glide);
        this->centerY.step(dt, StudioSpring::Glide);
        this->widthSpring.step(dt, StudioSpring::Glide);
        this->heightSpring.step(dt, StudioSpring::Glide);
    }

    const double alphaStep = dt / ALPHA_RAMP_SEC;
    if (this->currAlpha < targetAlpha) {
        this->currAlpha = std::min(targetAlpha, this->currAlpha + alphaStep);
    } else if (this->currAlpha > targetAlpha) {
        this->currAlpha = std::max(targetAlpha, this->currAlpha - alphaStep);
    }

    const bool geomSettled = !this->hasCurrent || (this->centerX.settled(0.12, 3.0) &&
                                                   this->centerY.settled(0.12, 3.0) &&
                                                   this->widthSpring.settled(0.15, 4.0) &&
                                                   this->heightSpring.settled(0.15, 4.0));
    const bool alphaSettled = std::abs(targetAlpha - this->currAlpha) <= 0.015;
    const bool settled = geomSettled && alphaSettled;
    if (settled) {
        this->centerX.snap(this->centerX.target);
        this->centerY.snap(this->centerY.target);
        this->widthSpring.snap(this->widthSpring.target);
        this->heightSpring.snap(this->heightSpring.target);
        this->currAlpha = targetAlpha;
        if (!this->hasTarget) {
            this->hasCurrent = false;
        }
    }
    return settled;
}

void ModernToolbarAnimator::PillTrack::syncTarget(bool found, const GdkRectangle& rect, bool reduceMotion,
                                                  bool& needTick) {
    if (found) {
        const double nx = rect.x + this->insetX;
        const double ny = rect.y + this->insetY;
        const double nw = std::max(0.0, rect.width - 2.0 * this->insetX);
        const double nh = std::max(0.0, rect.height - 2.0 * this->insetY);
        const double ncx = nx + nw * 0.5;
        const double ncy = ny + nh * 0.5;

        if (!this->hasCurrent || reduceMotion) {
            this->hasCurrent = true;
            this->centerX.snap(ncx);
            this->centerY.snap(ncy);
            this->widthSpring.snap(nw);
            this->heightSpring.snap(nh);
            this->currAlpha = reduceMotion ? 1.0 : 0.0;
        }
        const bool changed = !this->hasTarget || std::abs(ncx - this->centerX.target) > 0.4 ||
                             std::abs(ncy - this->centerY.target) > 0.4 ||
                             std::abs(nw - this->widthSpring.target) > 0.4 ||
                             std::abs(nh - this->heightSpring.target) > 0.4;
        this->hasTarget = true;
        if (!reduceMotion) {
            this->centerX.retarget(ncx);
            this->centerY.retarget(ncy);
            this->widthSpring.retarget(nw);
            this->heightSpring.retarget(nh);
            if (changed || std::abs(this->currAlpha - 1.0) > 0.015 ||
                !this->centerX.settled(0.12, 3.0) || !this->widthSpring.settled(0.15, 4.0)) {
                needTick = true;
            }
        }
    } else if (this->hasTarget) {
        this->hasTarget = false;
        if (reduceMotion) {
            this->hasCurrent = false;
            this->currAlpha = 0.0;
        } else {
            needTick = true;
        }
    }
}

void ModernToolbarAnimator::PillTrack::draw(cairo_t* cr, bool dark, const ToolVisualState& state) const {
    if (!this->hasCurrent || this->currAlpha <= 0.01) {
        return;
    }

    const double baseW = std::max(0.0, this->widthSpring.x);
    const double baseH = std::max(0.0, this->heightSpring.x);
    const double speed = std::abs(this->centerX.v) / std::max(baseW, 12.0);
    const double energy = state.reduceMotion ? 0.0 : std::tanh(speed / 12.0);
    const double extraW = std::min(baseW * this->maxStretchRatio, this->maxStretchPx) * energy;
    const double drawW = baseW + extraW;
    const double drawH = baseH * (1.0 - this->maxCompressRatio * energy);
    const double drawX = this->centerX.x - drawW * 0.5;
    const double drawY = this->centerY.x - drawH * 0.5;

    cairo_save(cr);
    if (!this->drawBottomBar) {
        // Clean segmented-control active pill inside the shared size tray (no stray bottom tick mark)
        const double px = drawX + 3.0;
        const double py = drawY + 3.0;
        const double pw = std::max(8.0, drawW - 6.0);
        const double ph = std::max(14.0, drawH - 6.0);
        drawRoundedRect(cr, px, py, pw, ph, 7.0);
        if (dark) {
            cairo_set_source_rgba(cr, 0.278, 0.482, 0.918, 0.30 * this->currAlpha);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 0.60, 0.74, 1.0, 0.28 * this->currAlpha);
            cairo_set_line_width(cr, 0.9);
            cairo_stroke(cr);
        } else {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.98 * this->currAlpha);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0, 0.28 * this->currAlpha);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        }
        cairo_restore(cr);
        return;
    }
    drawRoundedRect(cr, drawX, drawY, drawW, drawH, this->cornerRadius);
    if (dark) {
        const double baseAlpha = this->drawBottomBar ? 0.24 : 0.26;
        cairo_set_source_rgba(cr, 0.278, 0.482, 0.918, baseAlpha * this->currAlpha);
    } else {
        cairo_set_source_rgba(cr, 0.906, 0.937, 1.0, 1.0 * this->currAlpha);
    }
    cairo_fill(cr);

    if (this->drawBottomBar) {
        // Bottom indicator bar inherits 50% of the pill's liquid velocity stretch
        const double barW = std::min(20.0, std::max(14.0, baseW * 0.46)) + extraW * 0.5;
        const double barH = 2.6;
        const double barX = this->centerX.x - barW * 0.5;
        const double barY = drawY + drawH - barH - 3.0;

        if (state.isDrawShape && !state.isDrawLine) {
            drawRoundedRect(cr, barX, barY, barW, barH, barH * 0.5);
            if (dark) {
                cairo_set_source_rgba(cr, 0.478, 0.655, 1.0, 0.95 * this->currAlpha);
            } else {
                cairo_set_source_rgba(cr, 0.161, 0.373, 0.812, 0.96 * this->currAlpha);
            }
            cairo_fill(cr);
        } else if (state.isDrawLine) {
            // Draw-line mode: crisp straight line bar with endpoint dots
            const double cy = barY + barH * 0.5;
            cairo_set_source_rgba(cr, dark ? 0.478 : 0.161, dark ? 0.655 : 0.373, dark ? 1.0 : 0.812,
                                  0.98 * this->currAlpha);
            cairo_set_line_width(cr, 2.1);
            cairo_move_to(cr, barX + 1.5, cy);
            cairo_line_to(cr, barX + barW - 1.5, cy);
            cairo_stroke(cr);
            cairo_arc(cr, barX + 1.5, cy, 2.1, 0.0, 2.0 * M_PI);
            cairo_fill(cr);
            cairo_arc(cr, barX + barW - 1.5, cy, 2.1, 0.0, 2.0 * M_PI);
            cairo_fill(cr);
        } else if (state.isEraser && state.eraserType == 1) {
            // Delete-stroke eraser: unmistakable coral segmented bar with center slash
            cairo_set_source_rgba(cr, dark ? 0.941 : 0.851, dark ? 0.459 : 0.282, dark ? 0.431 : 0.231,
                                  0.96 * this->currAlpha);
            cairo_set_line_width(cr, barH);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_move_to(cr, barX, barY + barH * 0.5);
            cairo_line_to(cr, barX + barW * 0.42, barY + barH * 0.5);
            cairo_move_to(cr, barX + barW * 0.58, barY + barH * 0.5);
            cairo_line_to(cr, barX + barW, barY + barH * 0.5);
            cairo_stroke(cr);
        } else if (state.isEraser && state.eraserType == 2) {
            // Whiteout eraser: subtle white outlined pill indicator
            drawRoundedRect(cr, barX, barY, barW, barH, barH * 0.5);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.95 * this->currAlpha);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 0.39, 0.45, 0.55, 0.55 * this->currAlpha);
            cairo_set_line_width(cr, 0.8);
            cairo_stroke(cr);
        } else if (state.isPen && !state.penDashes.empty()) {
            // Dashed/dotted pen: mirror active line style right beneath the active Pen icon
            cairo_set_source_rgba(cr, dark ? 0.478 : 0.161, dark ? 0.655 : 0.373, dark ? 1.0 : 0.812,
                                  0.96 * this->currAlpha);
            cairo_set_line_width(cr, barH);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            const double dashes[] = {state.penDashes[0] <= 1.2 ? 1.0 : 4.2, 4.0};
            cairo_set_dash(cr, dashes, 2, 0.0);
            cairo_move_to(cr, barX, barY + barH * 0.5);
            cairo_line_to(cr, barX + barW, barY + barH * 0.5);
            cairo_stroke(cr);
        } else {
            drawRoundedRect(cr, barX, barY, barW, barH, barH * 0.5);
            if (dark) {
                cairo_set_source_rgba(cr, 0.478, 0.655, 1.0, 0.95 * this->currAlpha);  // #7AA7FF
            } else {
                cairo_set_source_rgba(cr, 0.161, 0.373, 0.812, 0.96 * this->currAlpha);  // #295FCF
            }
            cairo_fill(cr);
        }
    }
    cairo_restore(cr);
}

ModernToolbarAnimator::ModernToolbarAnimator(GtkToolbar* toolbar, std::function<Color()> getActiveColor,
                                             std::function<bool()> isDarkMode,
                                             std::function<ToolVisualState()> getToolState):
        toolbar(toolbar),
        getActiveColor(std::move(getActiveColor)),
        isDarkMode(std::move(isDarkMode)),
        getToolState(std::move(getToolState)) {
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
        GtkWidget* measureWidget = btn;
        if (GtkWidget* parent = gtk_widget_get_parent(btn);
            parent && GTK_IS_BOX(parent) && parent != GTK_WIDGET(this->toolbar)) {
            GList* ch = gtk_container_get_children(GTK_CONTAINER(parent));
            for (GList* p = ch; p != nullptr; p = p->next) {
                if (GTK_IS_WIDGET(p->data) &&
                    gtk_style_context_has_class(gtk_widget_get_style_context(GTK_WIDGET(p->data)), "combo-arrow-btn")) {
                    measureWidget = parent;
                    break;
                }
            }
            g_list_free(ch);
        }
        GtkAllocation alloc{};
        gtk_widget_get_allocation(measureWidget, &alloc);
        if (alloc.width <= 0 || alloc.height <= 0) {
            continue;
        }
        int tx = 0;
        int ty = 0;
        if (gtk_widget_translate_coordinates(measureWidget, GTK_WIDGET(this->toolbar), 0, 0, &tx, &ty)) {
            outRect = {tx, ty, alloc.width, alloc.height};
            return true;
        }
    }
    return false;
}

void ModernToolbarAnimator::startTickIfNeeded() {
    if (this->tickId == 0 && this->toolbar) {
        this->lastFrameTimeUs = 0;
        this->tickId = gtk_widget_add_tick_callback(GTK_WIDGET(this->toolbar), onTick, this, nullptr);
    }
}

void ModernToolbarAnimator::stopTick() {
    if (this->tickId != 0 && this->toolbar) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(this->toolbar), this->tickId);
        this->tickId = 0;
    }
}

gboolean ModernToolbarAnimator::onTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData) {
    auto* self = static_cast<ModernToolbarAnimator*>(userData);
    const double dt = StudioSpring::computeDt(self->lastFrameTimeUs, clock);
    if (dt <= 0.0) {
        return G_SOURCE_CONTINUE;
    }

    const bool toolDone = self->toolTrack.tickStep(dt);
    const bool sizeDone = self->sizeTrack.tickStep(dt);

    gtk_widget_queue_draw(widget);

    if (toolDone && sizeDone) {
        self->tickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean ModernToolbarAnimator::onDraw(GtkWidget*, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<ModernToolbarAnimator*>(userData);

    ToolVisualState state{};
    if (self->getToolState) {
        state = self->getToolState();
    }

    bool needTick = false;
    GdkRectangle toolRect{};
    bool foundTool = false;
    if (state.isDrawShape || state.isDrawLine) {
        static constexpr const char* kShapeActions[] = {
                "win.tool-draw-line",
                "win.tool-draw-rectangle",
                "win.tool-draw-ellipse",
                "win.tool-draw-arrow",
                "win.tool-draw-double-arrow",
                "win.tool-draw-coordinate-system",
                "win.tool-draw-spline",
                "win.tool-draw-shape-recognizer",
        };
        for (const char* act: kShapeActions) {
            if (self->findActiveRectForAction(act, toolRect)) {
                foundTool = true;
                break;
            }
        }
    }
    if (!foundTool) {
        foundTool = self->findActiveRectForAction(self->toolTrack.actionName, toolRect);
    }
    self->toolTrack.syncTarget(foundTool, toolRect, state.reduceMotion, needTick);
    GdkRectangle sizeRect{};
    self->sizeTrack.syncTarget(self->findActiveRectForAction(self->sizeTrack.actionName, sizeRect), sizeRect,
                               state.reduceMotion, needTick);

    if (needTick) {
        self->startTickIfNeeded();
    }

    const bool dark = self->isDarkMode ? self->isDarkMode() : false;

    // Draw one continuous shared sample-paper strip (#F2F4F8 light / #E6EAF1 dark) behind all visible size buttons
    if (self->toolbar) {
        const int n = gtk_toolbar_get_n_items(self->toolbar);
        bool hasStrip = false;
        double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
        for (int i = 0; i < n; ++i) {
            GtkToolItem* item = gtk_toolbar_get_nth_item(self->toolbar, i);
            if (!item || !gtk_widget_get_visible(GTK_WIDGET(item)) || !gtk_widget_get_child_visible(GTK_WIDGET(item))) {
                continue;
            }
            GtkWidget* btn = findToggleButtonForAction(GTK_WIDGET(item), "win.tool-size");
            if (!btn) {
                continue;
            }
            GtkAllocation alloc{};
            gtk_widget_get_allocation(btn, &alloc);
            if (alloc.width <= 0 || alloc.height <= 0) {
                continue;
            }
            int tx = 0, ty = 0;
            if (gtk_widget_translate_coordinates(btn, GTK_WIDGET(self->toolbar), 0, 0, &tx, &ty)) {
                if (!hasStrip) {
                    minX = tx;
                    minY = ty;
                    maxX = tx + alloc.width;
                    maxY = ty + alloc.height;
                    hasStrip = true;
                } else {
                    minX = std::min(minX, static_cast<double>(tx));
                    minY = std::min(minY, static_cast<double>(ty));
                    maxX = std::max(maxX, static_cast<double>(tx + alloc.width));
                    maxY = std::max(maxY, static_cast<double>(ty + alloc.height));
                }
            }
        }
        if (hasStrip) {
            const double padX = 4.0;
            const double padY = 1.5;
            cairo_save(cr);
            drawRoundedRect(cr, minX - padX, minY + padY, (maxX - minX) + padX * 2.0,
                            std::max(18.0, (maxY - minY) - padY * 2.0), 9.0);
            if (dark) {
                // Dark recessed tray that blends naturally into the dark toolbar island (no harsh white strip)
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.06);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.11);
            } else {
                cairo_set_source_rgb(cr, 0xF2 / 255.0, 0xF4 / 255.0, 0xF8 / 255.0);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0x20 / 255.0, 0x32 / 255.0, 0x4A / 255.0, 0.06);
            }
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
            cairo_restore(cr);
        }
    }

    self->toolTrack.draw(cr, dark, state);
    self->sizeTrack.draw(cr, dark, state);

    // Subtle ink/highlighter micro-indicator beneath Pen/Highlighter when a shape tool owns the primary pill
    if ((state.isDrawLine || state.isDrawShape) && (state.isPen || state.isHighlighter)) {
        GdkRectangle penRect{};
        if (self->findActiveRectForAction("win.select-tool", penRect)) {
            const double uw = std::min(16.0, std::max(12.0, penRect.width * 0.36));
            const double uh = 2.8;
            const double ux = penRect.x + (penRect.width - uw) * 0.5;
            const double uy = penRect.y + penRect.height - uh - 3.5;
            cairo_save(cr);
            drawRoundedRect(cr, ux, uy, uw, uh, uh * 0.5);
            cairo_set_source_rgba(cr, state.activeColor.red / 255.0, state.activeColor.green / 255.0,
                                  state.activeColor.blue / 255.0, state.isHighlighter ? 0.88 : 0.92);
            cairo_fill(cr);
            if (!dark && state.activeColor.getRelativeLuminance() > 0.72) {
                cairo_set_source_rgba(cr, 0.25, 0.30, 0.38, 0.42);
                cairo_set_line_width(cr, 0.75);
                cairo_stroke(cr);
            }
            cairo_restore(cr);
        }
    }

    // Return FALSE so GTK draws toolbar tool buttons on top of the sliding pills.
    return FALSE;
}
