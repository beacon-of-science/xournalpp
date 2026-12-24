/*
 * Xournal++
 *
 * 60/120fps sliding active pill & dynamic pen-color bar for GtkToolbars
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>

#include <gtk/gtk.h>

#include "util/Color.h"

class ModernToolbarAnimator {
public:
    ModernToolbarAnimator(GtkToolbar* toolbar, std::function<Color()> getActiveColor, std::function<bool()> isDarkMode);
    ~ModernToolbarAnimator();

    ModernToolbarAnimator(const ModernToolbarAnimator&) = delete;
    ModernToolbarAnimator& operator=(const ModernToolbarAnimator&) = delete;

    /// Force a repaint (e.g. when the pen color or theme changes).
    void queueRedraw();

private:
    static gboolean onDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData);
    static void onDestroy(GtkWidget* widget, gpointer userData);

    bool findActiveToolRect(GdkRectangle& outRect) const;
    void startTickIfNeeded();
    void stopTick();

private:
    GtkToolbar* toolbar = nullptr;
    std::function<Color()> getActiveColor;
    std::function<bool()> isDarkMode;

    gulong drawSignalId = 0;
    gulong destroySignalId = 0;
    guint tickId = 0;
    gint64 lastFrameTimeUs = 0;

    bool hasCurrent = false;
    bool hasTarget = false;
    double currX = 0.0;
    double currY = 0.0;
    double currW = 0.0;
    double currH = 0.0;
    double currAlpha = 0.0;

    double targetX = 0.0;
    double targetY = 0.0;
    double targetW = 0.0;
    double targetH = 0.0;
};
