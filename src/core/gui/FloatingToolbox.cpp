#include "FloatingToolbox.h"

#include <algorithm>
#include <cmath>

#include <gdk/gdk.h>
#include <glib-object.h>

#include "control/Control.h"
#include "control/ToolEnums.h"
#include "control/settings/ButtonConfig.h"
#include "control/settings/Settings.h"
#include "control/settings/SettingsEnums.h"
#include "util/glib_casts.h"

#include "MainWindow.h"
#include "StudioSpring.h"
#include "ToolbarDefinitions.h"
#include "XournalView.h"

namespace {
constexpr double DOCK_EDGE_MARGIN = 16.0;
constexpr double DOCK_TOP_SAFE_MARGIN = 24.0;
constexpr int SNAP_DURATION_US = 220000;
constexpr double DRAG_CLICK_THRESHOLD_PX = 5.0;

struct DockIconData {
    MainWindow* mainWindow;
    bool isCollapse;  // true = collapse/minus, false = undock/top-bar
};

void setAdaptiveStrokeColor(cairo_t* cr, MainWindow* win, double alpha = 1.0) {
    if (win && win->isDarkTheme()) {
        cairo_set_source_rgba(cr, 0.89, 0.91, 0.94, alpha);
    } else {
        cairo_set_source_rgba(cr, 0.20, 0.25, 0.33, alpha);
    }
}

void drawRoundedRect(cairo_t* cr, double x, double y, double w, double h, double r) {
    r = std::min({r, w * 0.5, h * 0.5});
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

GtkWidget* makeTinyIconButtonContent(MainWindow* win, bool isCollapse) {
    GtkWidget* area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, 16, 16);
    auto* data = new DockIconData{win, isCollapse};
    g_signal_connect_data(
            area, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer ptr) -> gboolean {
                auto* d = static_cast<DockIconData*>(ptr);
                const int width = gtk_widget_get_allocated_width(w);
                const int height = gtk_widget_get_allocated_height(w);
                const double cx = width * 0.5;
                const double cy = height * 0.5;
                cairo_set_line_width(cr, 1.6);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                setAdaptiveStrokeColor(cr, d->mainWindow, 0.85);
                if (d->isCollapse) {
                    // Minimal diagonal collapse/dot-minus icon
                    cairo_move_to(cr, cx - 4.0, cy);
                    cairo_line_to(cr, cx + 4.0, cy);
                    cairo_stroke(cr);
                } else {
                    // Dock back to top bar icon (bar on top + upward arrow)
                    cairo_move_to(cr, cx - 4.5, cy - 4.2);
                    cairo_line_to(cr, cx + 4.5, cy - 4.2);
                    cairo_move_to(cr, cx, cy + 4.5);
                    cairo_line_to(cr, cx, cy - 1.2);
                    cairo_move_to(cr, cx - 3.0, cy + 1.4);
                    cairo_line_to(cr, cx, cy - 1.4);
                    cairo_line_to(cr, cx + 3.0, cy + 1.4);
                    cairo_stroke(cr);
                }
                return FALSE;
            }),
            data, [](gpointer ptr, GClosure*) { delete static_cast<DockIconData*>(ptr); }, GConnectFlags(0));
    gtk_widget_show(area);
    return area;
}
}  // namespace

FloatingToolbox::FloatingToolbox(MainWindow* theMainWindow, GtkOverlay* overlay):
        mainWindow(theMainWindow), overlay(overlay) {
    this->floatingToolbox = theMainWindow->get("floatingToolbox");
    this->dockHeader = theMainWindow->get("floatingDockHeader");
    this->dockHandle = theMainWindow->get("floatingDockHandle");
    this->dockGrip = theMainWindow->get("floatingDockGrip");
    this->dockPuck = theMainWindow->get("floatingDockPuck");
    this->dockPuckArea = theMainWindow->get("floatingDockPuckArea");
    this->btnCollapse = theMainWindow->get("btnDockCollapse");
    this->btnUndock = theMainWindow->get("btnDockUndock");

    // Enable toolbar overflow arrows so narrow windows never clip the floating toolbox right edge
    for (int index = TBFloatFirst; index <= TBFloatLast; index++) {
        if (GtkWidget* tb = theMainWindow->get(TOOLBAR_DEFINITIONS[index].guiName); tb && GTK_IS_TOOLBAR(tb)) {
            gtk_toolbar_set_show_arrow(GTK_TOOLBAR(tb), TRUE);
        }
    }

    // Add direct "退出专注" chip inside the dock header for touch/stylus users in Focus Mode
    if (this->dockHeader) {
        this->btnDockExitFocus = gtk_button_new_with_label("退出专注");
        gtk_button_set_relief(GTK_BUTTON(this->btnDockExitFocus), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(this->btnDockExitFocus, FALSE);
        gtk_widget_set_tooltip_text(this->btnDockExitFocus, "退出专注模式 (Esc)");
        gtk_widget_set_no_show_all(this->btnDockExitFocus, TRUE);
        gtk_style_context_add_class(gtk_widget_get_style_context(this->btnDockExitFocus), "dock-exit-focus-btn");
        g_signal_connect(this->btnDockExitFocus, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             auto* self = static_cast<FloatingToolbox*>(selfPtr);
                             if (self->mainWindow) {
                                 self->mainWindow->setFocusMode(false);
                             }
                         }),
                         this);
        gtk_box_pack_start(GTK_BOX(this->dockHeader), this->btnDockExitFocus, FALSE, FALSE, 2);
        gtk_box_reorder_child(GTK_BOX(this->dockHeader), this->btnDockExitFocus, 1);
        gtk_widget_hide(this->btnDockExitFocus);
    }

    this->floatingToolboxX = 80.0;
    this->floatingToolboxY = 260.0;
    this->floatingToolboxState = recalcSize;

    // Attach crisp vector icons to header action buttons
    if (this->btnCollapse) {
        gtk_container_add(GTK_CONTAINER(this->btnCollapse), makeTinyIconButtonContent(theMainWindow, true));
        gtk_style_context_add_class(gtk_widget_get_style_context(this->btnCollapse), "dock-header-btn");
        g_signal_connect(this->btnCollapse, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             static_cast<FloatingToolbox*>(selfPtr)->setCollapsed(true);
                         }),
                         this);
    }
    if (this->btnUndock) {
        gtk_container_add(GTK_CONTAINER(this->btnUndock), makeTinyIconButtonContent(theMainWindow, false));
        gtk_style_context_add_class(gtk_widget_get_style_context(this->btnUndock), "dock-header-btn");
        g_signal_connect(this->btnUndock, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             auto* self = static_cast<FloatingToolbox*>(selfPtr);
                             if (self->onUndockCallback) {
                                 self->onUndockCallback();
                             } else {
                                 self->setPinnedDockMode(false);
                             }
                         }),
                         this);
    }

    // Draw handle grip and collapsed puck
    if (this->dockGrip) {
        g_signal_connect(this->dockGrip, "draw", G_CALLBACK(onGripDraw), this);
    }
    if (this->dockPuckArea) {
        g_signal_connect(this->dockPuckArea, "draw", G_CALLBACK(onPuckDraw), this);
    }

    // Configure pointer dragging on both handle and puck
    auto wireDrag = [this](GtkWidget* w) {
        if (!w) {
            return;
        }
        gtk_event_box_set_visible_window(GTK_EVENT_BOX(w), FALSE);
        gtk_event_box_set_above_child(GTK_EVENT_BOX(w), TRUE);
        gtk_widget_add_events(w, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
        g_signal_connect(w, "button-press-event", G_CALLBACK(onHandleButtonPress), this);
        g_signal_connect(w, "button-release-event", G_CALLBACK(onHandleButtonRelease), this);
        g_signal_connect(w, "motion-notify-event", G_CALLBACK(onHandleMotionNotify), this);
    };
    wireDrag(this->dockHandle);
    wireDrag(this->dockPuck);

    gtk_overlay_add_overlay(overlay, this->floatingToolbox);
    gtk_overlay_set_overlay_pass_through(overlay, this->floatingToolbox, false);
    gtk_widget_add_events(this->floatingToolbox, GDK_LEAVE_NOTIFY_MASK);
    g_signal_connect(this->floatingToolbox, "leave-notify-event",
                     xoj::util::wrap_for_g_callback_v<handleLeaveFloatingToolbox>, this);
    g_signal_connect(overlay, "get-child-position", xoj::util::wrap_for_g_callback_v<getOverlayPosition>, this);

    // Ensure floatingToolbox starts hidden until explicitly invoked or pinned
    gtk_revealer_set_reveal_child(GTK_REVEALER(this->floatingToolbox), FALSE);
    gtk_widget_hide(this->floatingToolbox);
}

FloatingToolbox::~FloatingToolbox() {
    stopSnapAnimation();
    if (this->overlay && G_IS_OBJECT(this->overlay)) {
        g_signal_handlers_disconnect_by_data(this->overlay, this);
    }
    auto disconnectRecursive = [](GtkWidget* w, gpointer target, auto& selfFn) -> void {
        if (!w || !GTK_IS_WIDGET(w)) {
            return;
        }
        g_signal_handlers_disconnect_by_data(w, target);
        if (GTK_IS_CONTAINER(w)) {
            GList* children = gtk_container_get_children(GTK_CONTAINER(w));
            for (GList* it = children; it != nullptr; it = it->next) {
                selfFn(GTK_WIDGET(it->data), target, selfFn);
            }
            g_list_free(children);
        }
    };
    if (this->floatingToolbox && GTK_IS_WIDGET(this->floatingToolbox)) {
        disconnectRecursive(this->floatingToolbox, this, disconnectRecursive);
    }
}

void FloatingToolbox::stopSnapAnimation() {
    if (this->snapTickId != 0) {
        if (this->floatingToolbox && GTK_IS_WIDGET(this->floatingToolbox) &&
            !gtk_widget_in_destruction(this->floatingToolbox)) {
            gtk_widget_remove_tick_callback(this->floatingToolbox, this->snapTickId);
        }
        this->snapTickId = 0;
    }
    this->snapFadeOpacity = false;
    if (this->floatingToolbox && GTK_IS_WIDGET(this->floatingToolbox)) {
        gtk_widget_set_opacity(this->floatingToolbox, 1.0);
    }
}

void FloatingToolbox::setOnUndockCallback(std::function<void()> cb) { this->onUndockCallback = std::move(cb); }

void FloatingToolbox::show(int x, int y) {
    if (this->pinnedDockMode) {
        if (this->collapsedPuckMode) {
            setCollapsed(false);
        }
        return;
    }
    this->floatingToolboxX = static_cast<double>(x);
    this->floatingToolboxY = static_cast<double>(y);
    this->show();
}

void FloatingToolbox::setPinnedDockMode(bool enabled) {
    if (this->pinnedDockMode == enabled) {
        return;
    }
    stopSnapAnimation();
    this->pinnedDockMode = enabled;
    this->collapsedPuckMode = false;
    this->floatingToolboxState = recalcSize;

    if (enabled) {
        int vw = 800;
        int vh = 600;
        getViewportBounds(vw, vh);
        int tw = 0;
        int th = 0;
        updateDockChildrenVisibility();
        getToolboxNaturalSize(tw, th);
        if (!this->dockInitializedPos) {
            this->dockedLeft = true;
            this->floatingToolboxX = DOCK_EDGE_MARGIN + tw * 0.5;
            this->floatingToolboxY = std::max(DOCK_TOP_SAFE_MARGIN + th * 0.5, vh * 0.45);
            this->dockInitializedPos = true;
        } else {
            this->floatingToolboxX =
                    this->dockedLeft ? (DOCK_EDGE_MARGIN + tw * 0.5) : (vw - DOCK_EDGE_MARGIN - tw * 0.5);
        }

        gtk_widget_show(this->floatingToolbox);
        GtkWidget* vbox = this->mainWindow->get("floatingvbox");
        if (vbox) {
            gtk_widget_show(vbox);
        }
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->floatingToolbox), TRUE);
        gtk_widget_queue_resize(GTK_WIDGET(this->overlay));
    } else {
        this->dragging = false;
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->floatingToolbox), FALSE);
        gtk_widget_hide(this->floatingToolbox);
        updateDockChildrenVisibility();
    }
}

void FloatingToolbox::setCollapsed(bool collapsed) {
    if (!this->pinnedDockMode || this->collapsedPuckMode == collapsed) {
        return;
    }
    stopSnapAnimation();
    this->collapsedPuckMode = collapsed;
    this->floatingToolboxState = recalcSize;
    updateDockChildrenVisibility();

    int vw = 800;
    int vh = 600;
    getViewportBounds(vw, vh);
    int tw = 0;
    int th = 0;
    getToolboxNaturalSize(tw, th);
    const double startCenterX = this->floatingToolboxX;
    const double startCenterY = this->floatingToolboxY;
    // Keep snapped side cleanly aligned after size changes
    this->floatingToolboxX = this->dockedLeft ? (DOCK_EDGE_MARGIN + tw * 0.5) : (vw - DOCK_EDGE_MARGIN - tw * 0.5);
    int clampedX = 0;
    int clampedY = 0;
    clampPositionToViewport(tw, th, clampedX, clampedY);
    const double targetCenterX = clampedX + tw * 0.5;
    const double targetCenterY = clampedY + th * 0.5;

    if (this->mainWindow) {
        this->mainWindow->updateFloatingExitFocusVisibility();
    }

    const bool reduce = this->mainWindow && this->mainWindow->getControl() &&
                        this->mainWindow->getControl()->getSettings() &&
                        this->mainWindow->getControl()->getSettings()->isReduceMotionEnabled();
    if (!reduce && this->floatingToolbox && gtk_widget_get_mapped(this->floatingToolbox)) {
        this->snapFromX = startCenterX;
        this->snapFromY = startCenterY;
        this->snapToX = targetCenterX;
        this->snapToY = targetCenterY;
        this->snapFadeOpacity = true;
        this->snapStartTimeUs = g_get_monotonic_time();
        gtk_widget_set_opacity(this->floatingToolbox, 0.35);
        this->snapTickId = gtk_widget_add_tick_callback(this->floatingToolbox, onSnapTick, this, nullptr);
    } else {
        this->floatingToolboxX = targetCenterX;
        this->floatingToolboxY = targetCenterY;
    }
    gtk_widget_queue_resize(GTK_WIDGET(this->overlay));
}

void FloatingToolbox::setFocusMode(bool enabled) {
    if (this->btnDockExitFocus) {
        gtk_widget_set_visible(this->btnDockExitFocus, enabled && this->pinnedDockMode && !this->collapsedPuckMode);
    }
    this->floatingToolboxState = recalcSize;
    if (this->overlay) {
        gtk_widget_queue_resize(GTK_WIDGET(this->overlay));
    }
}

void FloatingToolbox::adaptToViewportWidth(int vw) {
    if (!this->floatingToolbox) {
        return;
    }
    const int tier = (vw < 400) ? 2 : ((vw < 540) ? 1 : 0);
    if (tier == this->lastWidthTier) {
        return;
    }
    this->lastWidthTier = tier;
    GtkStyleContext* ctx = gtk_widget_get_style_context(this->floatingToolbox);
    gtk_style_context_remove_class(ctx, "floating-compact");
    gtk_style_context_remove_class(ctx, "floating-narrow");
    if (tier == 1) {
        gtk_style_context_add_class(ctx, "floating-compact");
    } else if (tier == 2) {
        gtk_style_context_add_class(ctx, "floating-narrow");
    }
}

void FloatingToolbox::updateDockChildrenVisibility() {
    auto* label = this->mainWindow->get("labelFloatingToolbox");
    auto* emptyLabel = this->mainWindow->get("showIfEmpty");

    if (this->pinnedDockMode) {
        if (label) {
            gtk_widget_hide(label);
        }
        if (emptyLabel) {
            gtk_widget_hide(emptyLabel);
        }
        if (this->collapsedPuckMode) {
            if (this->dockHeader) {
                gtk_widget_hide(this->dockHeader);
            }
            if (this->dockPuck) {
                gtk_widget_show_all(this->dockPuck);
            }
            for (int index = TBFloatFirst; index <= TBFloatLast; index++) {
                gtk_widget_hide(this->mainWindow->get(TOOLBAR_DEFINITIONS[index].guiName));
            }
            gtk_style_context_add_class(gtk_widget_get_style_context(this->floatingToolbox), "puck-collapsed");
        } else {
            if (this->dockPuck) {
                gtk_widget_hide(this->dockPuck);
            }
            if (this->dockHeader) {
                gtk_widget_show_all(this->dockHeader);
                if (this->btnDockExitFocus) {
                    gtk_widget_set_visible(this->btnDockExitFocus, this->mainWindow && this->mainWindow->isFocusMode());
                }
            }
            for (int index = TBFloatFirst; index <= TBFloatLast; index++) {
                GtkWidget* tb = this->mainWindow->get(TOOLBAR_DEFINITIONS[index].guiName);
                bool hasItems = gtk_toolbar_get_n_items(GTK_TOOLBAR(tb)) > 0;
                gtk_widget_set_visible(tb, hasItems);
                if (hasItems) {
                    gtk_widget_show_all(tb);
                }
            }
            gtk_style_context_remove_class(gtk_widget_get_style_context(this->floatingToolbox), "puck-collapsed");
        }
    } else {
        if (this->dockHeader) {
            gtk_widget_hide(this->dockHeader);
        }
        if (this->dockPuck) {
            gtk_widget_hide(this->dockPuck);
        }
        gtk_style_context_remove_class(gtk_widget_get_style_context(this->floatingToolbox), "puck-collapsed");
        if (label) {
            gtk_widget_set_visible(label, this->floatingToolboxState == configuration);
        }
        if (emptyLabel) {
            gtk_widget_set_visible(emptyLabel, this->floatingToolboxState != configuration && !hasWidgets());
        }
    }
}

auto FloatingToolbox::floatingToolboxActivated() -> bool {
    Settings* settings = this->mainWindow->getControl()->getSettings();
    for (unsigned int id = 0; id < BUTTON_COUNT; id++) {
        ButtonConfig* cfg = settings->getButtonConfig(id);
        if (cfg->getAction() == TOOL_FLOATING_TOOLBOX) {
            return true;
        }
    }
    if (settings->getDoActionOnStrokeFiltered() && settings->getStrokeFilterEnabled()) {
        return true;
    }
    return this->hasWidgets();
}

auto FloatingToolbox::hasWidgets() -> bool {
    for (int index = TBFloatFirst; index <= TBFloatLast; index++) {
        GtkToolbar* toolbar1 = GTK_TOOLBAR(this->mainWindow->get(TOOLBAR_DEFINITIONS[index].guiName));
        if (gtk_toolbar_get_n_items(toolbar1) > 0) {
            return true;
        }
    }
    return false;
}

void FloatingToolbox::showForConfiguration() {
    if (this->floatingToolboxActivated()) {
        this->floatingToolboxState = configuration;
        this->show();
    }
}

void FloatingToolbox::show() {
    gtk_widget_show_all(this->floatingToolbox);
    updateDockChildrenVisibility();
    gtk_revealer_set_reveal_child(GTK_REVEALER(this->floatingToolbox), TRUE);
    gtk_widget_queue_resize(GTK_WIDGET(this->overlay));
}

void FloatingToolbox::hide() {
    if (this->pinnedDockMode) {
        return;
    }
    if (this->floatingToolboxState == configuration) {
        this->floatingToolboxState = recalcSize;
    }
    gtk_revealer_set_reveal_child(GTK_REVEALER(this->floatingToolbox), FALSE);
    gtk_widget_hide(this->floatingToolbox);
}

void FloatingToolbox::flagRecalculateSizeRequired() {
    this->floatingToolboxState = recalcSize;
    if (this->pinnedDockMode) {
        updateDockChildrenVisibility();
    }
}

void FloatingToolbox::getViewportBounds(int& width, int& height) const {
    GtkWidget* scrolledWindow =
            gtk_widget_get_ancestor(this->mainWindow->getXournal()->getWidget(), GTK_TYPE_SCROLLED_WINDOW);
    if (scrolledWindow) {
        width = std::max(gtk_widget_get_allocated_width(scrolledWindow), 100);
        height = std::max(gtk_widget_get_allocated_height(scrolledWindow), 100);
    } else {
        width = std::max(gtk_widget_get_allocated_width(GTK_WIDGET(this->overlay)), 100);
        height = std::max(gtk_widget_get_allocated_height(GTK_WIDGET(this->overlay)), 100);
    }
}

void FloatingToolbox::getToolboxNaturalSize(int& w, int& h) const {
    GtkRequisition natural{};
    gtk_widget_get_preferred_size(this->floatingToolbox, nullptr, &natural);
    w = std::max(natural.width, this->collapsedPuckMode ? 52 : 60);
    h = std::max(natural.height, this->collapsedPuckMode ? 52 : 44);
}

void FloatingToolbox::clampPositionToViewport(int w, int h, int& outX, int& outY) const {
    int vw = 800;
    int vh = 600;
    getViewportBounds(vw, vh);

    int margin = this->pinnedDockMode ? static_cast<int>(DOCK_EDGE_MARGIN) : 10;
    int minX = margin;
    int maxX = std::max(vw - w - margin, minX);
    int minY = margin;
    int maxY = std::max(vh - h - margin, minY);

    outX = std::clamp(static_cast<int>(std::lround(this->floatingToolboxX - w * 0.5)), minX, maxX);
    outY = std::clamp(static_cast<int>(std::lround(this->floatingToolboxY - h * 0.5)), minY, maxY);
}

auto FloatingToolbox::getOverlayPosition(GtkOverlay* overlay, GtkWidget* widget, GdkRectangle* allocation,
                                         FloatingToolbox* self) -> bool {
    if (widget != self->floatingToolbox) {
        return false;
    }

    GtkRequisition natural{};
    gtk_widget_get_preferred_size(widget, nullptr, &natural);

    int vw = 800;
    int vh = 600;
    self->getViewportBounds(vw, vh);
    if (self->pinnedDockMode && !self->collapsedPuckMode) {
        self->adaptToViewportWidth(vw);
        // Re-measure after compact/narrow class toggle and strictly clamp max width to viewport
        gtk_widget_get_preferred_size(widget, nullptr, &natural);
        const int margin = static_cast<int>(DOCK_EDGE_MARGIN);
        const int maxAllowedW = std::max(180, vw - 2 * margin);
        allocation->width = std::min(natural.width, maxAllowedW);
    } else {
        allocation->width = natural.width;
    }
    allocation->height = natural.height;

    GtkWidget* scrolledWindow =
            gtk_widget_get_ancestor(self->mainWindow->getXournal()->getWidget(), GTK_TYPE_SCROLLED_WINDOW);

    switch (self->floatingToolboxState) {
        case recalcSize:
            [[fallthrough]];
        case noChange: {
            int clampedX = 0;
            int clampedY = 0;
            self->clampPositionToViewport(allocation->width, allocation->height, clampedX, clampedY);
            allocation->x = clampedX;
            allocation->y = clampedY;
            self->floatingToolboxState = noChange;
            break;
        }

        case configuration:
            allocation->x = 40;
            allocation->y = 40;
            allocation->width = std::max(allocation->width + 32, 50);
            allocation->height = std::max(allocation->height, 50);
            break;
    }

    if (scrolledWindow) {
        gtk_widget_translate_coordinates(scrolledWindow, GTK_WIDGET(overlay), allocation->x, allocation->y,
                                         &allocation->x, &allocation->y);
    }

    return true;
}

bool FloatingToolbox::handleLeaveFloatingToolbox(GtkWidget* floatingToolbox, GdkEvent* event, FloatingToolbox* self) {
    if (floatingToolbox == self->floatingToolbox) {
        if (!self->pinnedDockMode && self->floatingToolboxState != configuration) {
            self->hide();
        }
        return true;
    }
    return false;
}

gboolean FloatingToolbox::onHandleButtonPress(GtkWidget*, GdkEventButton* event, FloatingToolbox* self) {
    if (!self->pinnedDockMode || event->button != GDK_BUTTON_PRIMARY) {
        return FALSE;
    }
    self->stopSnapAnimation();
    self->dragging = true;
    self->dragMoved = false;
    self->dragStartRootX = event->x_root;
    self->dragStartRootY = event->y_root;
    self->dragStartCenterX = self->floatingToolboxX;
    self->dragStartCenterY = self->floatingToolboxY;
    return TRUE;
}

gboolean FloatingToolbox::onHandleMotionNotify(GtkWidget*, GdkEventMotion* event, FloatingToolbox* self) {
    if (!self->dragging) {
        return FALSE;
    }
    const double dx = event->x_root - self->dragStartRootX;
    const double dy = event->y_root - self->dragStartRootY;
    if (!self->dragMoved && std::hypot(dx, dy) >= DRAG_CLICK_THRESHOLD_PX) {
        self->dragMoved = true;
    }
    if (self->dragMoved) {
        self->floatingToolboxX = self->dragStartCenterX + dx;
        self->floatingToolboxY = self->dragStartCenterY + dy;
        if (self->overlay) {
            gtk_widget_queue_allocate(GTK_WIDGET(self->overlay));
        }
    }
    return TRUE;
}

gboolean FloatingToolbox::onHandleButtonRelease(GtkWidget*, GdkEventButton* event, FloatingToolbox* self) {
    if (!self->dragging || event->button != GDK_BUTTON_PRIMARY) {
        return FALSE;
    }
    self->dragging = false;

    if (self->collapsedPuckMode && !self->dragMoved) {
        self->setCollapsed(false);
        return TRUE;
    }

    self->startSnapAnimation();
    return TRUE;
}

void FloatingToolbox::startSnapAnimation() {
    stopSnapAnimation();

    int vw = 800;
    int vh = 600;
    getViewportBounds(vw, vh);
    int tw = 0;
    int th = 0;
    getToolboxNaturalSize(tw, th);

    int clampedX = 0;
    int clampedY = 0;
    clampPositionToViewport(tw, th, clampedX, clampedY);

    const double currCenterX = clampedX + tw * 0.5;
    const double currCenterY = clampedY + th * 0.5;
    const double leftTargetX = DOCK_EDGE_MARGIN + tw * 0.5;
    const double rightTargetX = std::max(leftTargetX, vw - DOCK_EDGE_MARGIN - tw * 0.5);

    this->dockedLeft = (currCenterX <= vw * 0.5);
    this->snapFromX = currCenterX;
    this->snapFromY = currCenterY;
    this->snapToX = this->dockedLeft ? leftTargetX : rightTargetX;
    this->snapToY = currCenterY;

    const bool reduce = this->mainWindow && this->mainWindow->getControl() &&
                        this->mainWindow->getControl()->getSettings() &&
                        this->mainWindow->getControl()->getSettings()->isReduceMotionEnabled();
    if (reduce || !this->floatingToolbox || !gtk_widget_get_mapped(this->floatingToolbox)) {
        this->floatingToolboxX = this->snapToX;
        this->floatingToolboxY = this->snapToY;
        if (this->overlay) {
            gtk_widget_queue_allocate(GTK_WIDGET(this->overlay));
        }
        return;
    }

    this->snapStartTimeUs = g_get_monotonic_time();
    this->snapTickId = gtk_widget_add_tick_callback(this->floatingToolbox, onSnapTick, this, nullptr);
}

gboolean FloatingToolbox::onSnapTick(GtkWidget*, GdkFrameClock* clk, gpointer userData) {
    auto* self = static_cast<FloatingToolbox*>(userData);
    const gint64 elapsed = StudioSpring::frameTimeUs(clk) - self->snapStartTimeUs;
    const double durUs = self->snapFadeOpacity ? 210000.0 : 250000.0;
    const double sec = std::max(0.0, static_cast<double>(elapsed) / 1000000.0);
    const double t = std::clamp(static_cast<double>(elapsed) / durUs, 0.0, 1.0);
    const double springVal = StudioSpring::sample(sec, StudioSpring::Float);

    // Cushioned magnetic bumper: reflect tiny overshoot inward so toolbox never leaves screen margin
    double nextX = self->snapFromX + (self->snapToX - self->snapFromX) * springVal;
    if (springVal > 1.0) {
        const double over = (springVal - 1.0) * std::abs(self->snapToX - self->snapFromX);
        const double bounceIn = std::min(over, 3.0);
        nextX = self->dockedLeft ? (self->snapToX + bounceIn) : (self->snapToX - bounceIn);
    }
    const double easeY = 1.0 - std::pow(1.0 - t, 3.0);
    self->floatingToolboxX = nextX;
    self->floatingToolboxY = self->snapFromY + (self->snapToY - self->snapFromY) * easeY;
    if (self->snapFadeOpacity && self->floatingToolbox) {
        const double opT = std::clamp(static_cast<double>(elapsed) / 140000.0, 0.0, 1.0);
        const double opEase = 1.0 - std::pow(1.0 - opT, 3.0);
        gtk_widget_set_opacity(self->floatingToolbox, 0.35 + 0.65 * opEase);
        self->floatingToolboxState = recalcSize;
        gtk_widget_queue_resize(GTK_WIDGET(self->overlay));
    } else if (self->overlay) {
        gtk_widget_queue_allocate(GTK_WIDGET(self->overlay));
    }

    if (t >= 1.0) {
        self->floatingToolboxX = self->snapToX;
        self->floatingToolboxY = self->snapToY;
        if (self->snapFadeOpacity && self->floatingToolbox) {
            gtk_widget_set_opacity(self->floatingToolbox, 1.0);
        }
        self->snapFadeOpacity = false;
        self->snapTickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean FloatingToolbox::onGripDraw(GtkWidget* widget, cairo_t* cr, FloatingToolbox* self) {
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);
    const double pillW = std::min(34.0, w - 8.0);
    const double pillH = 4.0;
    const double px = (w - pillW) * 0.5;
    const double py = (h - pillH) * 0.5;

    setAdaptiveStrokeColor(cr, self->mainWindow, 0.30);
    drawRoundedRect(cr, px, py, pillW, pillH, 2.0);
    cairo_fill(cr);
    return FALSE;
}

gboolean FloatingToolbox::onPuckDraw(GtkWidget* widget, cairo_t* cr, FloatingToolbox* self) {
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);
    const double cx = w * 0.5;
    const double cy = h * 0.5;

    const bool dark = self->mainWindow && self->mainWindow->isDarkTheme();
    // Accent ring + soft inner dot
    if (dark) {
        cairo_set_source_rgba(cr, 0.38, 0.65, 0.98, 0.22);
    } else {
        cairo_set_source_rgba(cr, 0.15, 0.39, 0.92, 0.14);
    }
    cairo_arc(cr, cx, cy, 14.0, 0.0, 2.0 * M_PI);
    cairo_fill(cr);

    // Minimalist stylus nib icon
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, -M_PI * 0.25);
    cairo_set_line_width(cr, 1.8);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    if (dark) {
        cairo_set_source_rgba(cr, 0.38, 0.65, 0.98, 1.0);
    } else {
        cairo_set_source_rgba(cr, 0.15, 0.39, 0.92, 1.0);
    }
    cairo_move_to(cr, -7.0, 0.0);
    cairo_line_to(cr, 4.5, 0.0);
    cairo_stroke(cr);
    cairo_move_to(cr, 4.5, -2.5);
    cairo_line_to(cr, 8.0, 0.0);
    cairo_line_to(cr, 4.5, 2.5);
    cairo_close_path(cr);
    cairo_fill(cr);
    cairo_restore(cr);

    return FALSE;
}
