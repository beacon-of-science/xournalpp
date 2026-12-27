/*
 * Xournal++
 *
 * 60/120fps sliding active pills for primary tools & stroke thickness segments
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>
#include <vector>

#include <gtk/gtk.h>

#include "gui/StudioSpring.h"
#include "util/Color.h"

class ModernToolbarAnimator {
public:
    struct ToolVisualState {
        bool isPen = false;
        bool isHighlighter = false;
        bool isEraser = false;
        bool isDrawLine = false;
        bool isDrawShape = false;
        int eraserType = 0;  // 0=default, 1=delete stroke, 2=whiteout
        Color activeColor{0xFF222F40U};
        std::vector<double> penDashes;
        bool reduceMotion = false;
    };

    ModernToolbarAnimator(GtkToolbar* toolbar, std::function<Color()> getActiveColor, std::function<bool()> isDarkMode,
                          std::function<ToolVisualState()> getToolState = nullptr);
    ~ModernToolbarAnimator();

    ModernToolbarAnimator(const ModernToolbarAnimator&) = delete;
    ModernToolbarAnimator& operator=(const ModernToolbarAnimator&) = delete;

    /// Force a repaint (e.g. when the pen color or theme changes).
    void queueRedraw();

private:
    struct PillTrack {
        const char* actionName = nullptr;
        double cornerRadius = 13.0;
        double insetX = 1.5;
        double insetY = 1.5;
        bool drawBottomBar = false;
        double maxStretchRatio = 0.14;
        double maxStretchPx = 14.0;
        double maxCompressRatio = 0.04;

        bool hasCurrent = false;
        bool hasTarget = false;
        StudioSpring::State centerX{};
        StudioSpring::State centerY{};
        StudioSpring::State widthSpring{};
        StudioSpring::State heightSpring{};
        double currAlpha = 0.0;

        bool tickStep(double dt);
        void syncTarget(bool found, const GdkRectangle& rect, bool reduceMotion, bool& needTick);
        void draw(cairo_t* cr, bool dark, const ToolVisualState& state) const;
    };

    static gboolean onDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData);
    static void onDestroy(GtkWidget* widget, gpointer userData);

    bool findActiveRectForAction(const char* actionName, GdkRectangle& outRect) const;
    void startTickIfNeeded();
    void stopTick();

private:
    GtkToolbar* toolbar = nullptr;
    std::function<Color()> getActiveColor;
    std::function<bool()> isDarkMode;
    std::function<ToolVisualState()> getToolState;

    gulong drawSignalId = 0;
    gulong destroySignalId = 0;
    guint tickId = 0;
    gint64 lastFrameTimeUs = 0;

    PillTrack toolTrack{"win.select-tool", 13.0, 1.5, 1.5, true, 0.14, 14.0, 0.04};
    PillTrack sizeTrack{"win.tool-size", 10.0, 1.5, 2.0, false, 0.08, 6.0, 0.025};
};
