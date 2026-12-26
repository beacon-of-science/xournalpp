/*
 * Xournal++
 *
 * The Floating Toolbox (upgraded with Drawboard-style pinned dock,
 * edge-snap physics animation, and collapsible mini puck mode)
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <functional>

#include <gdk/gdk.h>  // for GdkEvent, GdkRectangle
#include <glib.h>     // for gboolean, guint
#include <gtk/gtk.h>  // for GtkWidget, GtkOverlay

class MainWindow;

enum FloatingToolBoxState { recalcSize = 0, configuration, noChange };

class FloatingToolbox {
public:
    FloatingToolbox(MainWindow* theMainWindow, GtkOverlay* overlay);
    virtual ~FloatingToolbox();

public:
    /// Show the toolbox temporarily at the provided coordinates (in widget-coordinates).
    void show(int x, int y);

    /**
     * showForConfiguration
     * i.e. appear in fixed position in top left, extra space and do not hide automatically.
     */
    void showForConfiguration();

    void hide();

    /**
     * flagRecalculateSizeRequired(): trigger recalc size on next getOverlayPosition. Used when new toolbars loaded.
     */
    void flagRecalculateSizeRequired();

    /// Enable or disable Drawboard-style pinned floating dock mode.
    void setPinnedDockMode(bool enabled);
    bool isPinnedDockMode() const { return pinnedDockMode; }

    /// Collapse/expand the pinned dock to a 44x44 floating puck.
    void setCollapsed(bool collapsed);
    bool isCollapsed() const { return collapsedPuckMode; }

    /// Update dock header Focus Mode exit button visibility.
    void setFocusMode(bool enabled);

    /// Callback invoked when the user clicks "undock back to top pill" inside the dock header.
    void setOnUndockCallback(std::function<void()> cb);

private:
    static bool getOverlayPosition(GtkOverlay* overlay, GtkWidget* widget, GdkRectangle* alloc, FloatingToolbox* self);
    static bool handleLeaveFloatingToolbox(GtkWidget* floatingToolbox, GdkEvent* event, FloatingToolbox* self);

    static gboolean onHandleButtonPress(GtkWidget* widget, GdkEventButton* event, FloatingToolbox* self);
    static gboolean onHandleButtonRelease(GtkWidget* widget, GdkEventButton* event, FloatingToolbox* self);
    static gboolean onHandleMotionNotify(GtkWidget* widget, GdkEventMotion* event, FloatingToolbox* self);
    static gboolean onGripDraw(GtkWidget* widget, cairo_t* cr, FloatingToolbox* self);
    static gboolean onPuckDraw(GtkWidget* widget, cairo_t* cr, FloatingToolbox* self);
    static gboolean onDockIconDraw(GtkWidget* widget, cairo_t* cr, gpointer userData);
    static gboolean onSnapTick(GtkWidget* widget, GdkFrameClock* clock, gpointer userData);

    void show();
    bool floatingToolboxActivated();
    bool hasWidgets();
    void updateDockChildrenVisibility();
    void startSnapAnimation();
    void stopSnapAnimation();
    void getViewportBounds(int& width, int& height) const;
    void clampPositionToViewport(int w, int h, int& outX, int& outY) const;
    void getToolboxNaturalSize(int& w, int& h) const;
    void adaptToViewportWidth(int vw);

private:
    MainWindow* mainWindow = nullptr;
    GtkOverlay* overlay = nullptr;
    GtkWidget* floatingToolbox = nullptr;
    GtkWidget* dockHeader = nullptr;
    GtkWidget* dockHandle = nullptr;
    GtkWidget* dockGrip = nullptr;
    GtkWidget* dockPuck = nullptr;
    GtkWidget* dockPuckArea = nullptr;
    GtkWidget* btnDockExitFocus = nullptr;
    GtkWidget* btnCollapse = nullptr;
    GtkWidget* btnUndock = nullptr;
    int lastWidthTier = -1;  // 0 = regular, 1 = compact, 2 = narrow

    double floatingToolboxX = 200.0;
    double floatingToolboxY = 200.0;
    FloatingToolBoxState floatingToolboxState = recalcSize;

    bool pinnedDockMode = false;
    bool collapsedPuckMode = false;
    bool dockInitializedPos = false;
    bool dockedLeft = true;

    // Drag state
    bool dragging = false;
    bool dragMoved = false;
    double dragStartRootX = 0.0;
    double dragStartRootY = 0.0;
    double dragStartCenterX = 0.0;
    double dragStartCenterY = 0.0;

    // Edge-snap animation state
    guint snapTickId = 0;
    gint64 snapStartTimeUs = 0;
    double snapFromX = 0.0;
    double snapFromY = 0.0;
    double snapToX = 0.0;
    double snapToY = 0.0;
    bool snapFadeOpacity = false;

    std::function<void()> onUndockCallback;
};
