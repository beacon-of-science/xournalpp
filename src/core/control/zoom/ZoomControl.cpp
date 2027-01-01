#include "ZoomControl.h"

#include <algorithm>  // for find, max
#include <cmath>      // for isfinite

#include <glib-object.h>  // for G_CALLBACK, g_signal_connect
#include <glib.h>         // for g_warning, guint

#include "control/Control.h"  // for Control
#include "control/actions/ActionDatabase.h"
#include "control/jobs/XournalScheduler.h"  // for XournalScheduler
#include "control/settings/Settings.h"      // for Settings
#include "control/zoom/ZoomListener.h"  // for ZoomListener
#include "gui/DpiScale.h"
#include "gui/Layout.h"                 // for Layout
#include "gui/MainWindow.h"
#include "gui/PageView.h"               // for XojPageView
#include "gui/ScrollProfiler.h"
#include "gui/XournalView.h"            // for XournalView
#include "gui/scroll/ScrollHandling.h"  // for ScrollHandling
#include "util/Assert.h"                // for xoj_assert
#include "util/Util.h"                  // for execInUiThread
#include "util/gdk4_helper.h"           // for gdk_event_get_modifier_state
#include "util/glib_casts.h"            // for wrap_for_g_callback


namespace {
bool isPrecisionTouchpadScrollEvent(GdkEventScroll* event, gint64 nowUs, gint64& lastTouchpadStreamUs,
                                    gint64& lastSmoothEventUs) {
    if (!event || event->direction != GDK_SCROLL_SMOOTH) {
        return false;
    }
    const bool recentWin32Pad = MainWindow::isRecentWin32TouchpadWheel();
    GdkDevice* src = gdk_event_get_source_device(reinterpret_cast<GdkEvent*>(event));
    const GdkInputSource srcType = src ? gdk_device_get_source(src) : GDK_SOURCE_MOUSE;
    const double adx = std::abs(event->delta_x);
    const double ady = std::abs(event->delta_y);
    const double mag = std::max(adx, ady);
    const bool dualAxis = (adx > 1e-4 && ady > 1e-4);
    const bool fineStep = (mag > 1e-5 && mag < 0.48);
    const bool nonHalfStep = (std::abs(std::fmod(mag * 2.0, 1.0)) > 0.03 &&
                              std::abs(std::fmod(mag * 2.0, 1.0) - 1.0) > 0.03);
    const bool activeStream = (lastTouchpadStreamUs > 0) && ((nowUs - lastTouchpadStreamUs) < 160000);
    const bool highFreqSmooth = (lastSmoothEventUs > 0) && ((nowUs - lastSmoothEventUs) < 22000);
    lastSmoothEventUs = nowUs;

    const bool isPad = recentWin32Pad || srcType == GDK_SOURCE_TOUCHPAD || srcType == GDK_SOURCE_TOUCHSCREEN ||
                       dualAxis || fineStep || (activeStream && nonHalfStep) || highFreqSmooth;
    if (isPad) {
        lastTouchpadStreamUs = nowUs;
    }
    return isPad;
}
}  // namespace

auto onScrolledwindowMainScrollEvent(GtkWidget* widget, GdkEventScroll* event, ZoomControl* zoom) -> bool {
    auto state =
            gdk_event_get_modifier_state(reinterpret_cast<GdkEvent*>(event)) & gtk_accelerator_get_default_mod_mask();

    // do not handle e.g. ALT + Scroll (e.g. Compiz use this shortcut for setting transparency...)
    if (state & ~(GDK_CONTROL_MASK | GDK_SHIFT_MASK)) {
        return true;
    }

    static gint64 lastTouchpadStreamUs = 0;
    static gint64 lastSmoothEventUs = 0;
    const gint64 nowUs = g_get_monotonic_time();

    if (state & GDK_CONTROL_MASK) {
        xoj::util::Point<double> center;
        gdk_event_get_coords((GdkEvent*)event, &center.x, &center.y);
        if (event->direction == GDK_SCROLL_SMOOTH) {
            const bool isPad = isPrecisionTouchpadScrollEvent(event, nowUs, lastTouchpadStreamUs, lastSmoothEventUs);
            // Ignore terminal zero-delta frames emitted when fingers lift off a Precision Touchpad.
            if (std::abs(event->delta_y) < 1e-5) {
                if (isPad) {
                    zoom->handleTouchpadPinchDelta(0.0, center);
                }
                return true;
            }
            if (isPad) {
                zoom->handleTouchpadPinchDelta(event->delta_y, center);
            } else {
                zoom->zoomScrollSteps(-event->delta_y, center);
            }
            return true;
        }
        auto direction = (event->direction == GDK_SCROLL_UP) ? ZOOM_IN : ZOOM_OUT;
        zoom->zoomScroll(direction, center);
        return true;
    }

    // Abort any automatic page-jump scroll glide when user scrolls manually
    Layout* layout = zoom->view ? zoom->view->getLayout() : nullptr;
    if (layout) {
        if (zoom->isZoomPresentationMode()) {
            layout->cancelSmoothScroll();
            return true;
        }
    } else {
        return zoom->isZoomPresentationMode();
    }

    double dx = 0.0;
    double dy = 0.0;
    bool isTouchpad = false;

    if (event->direction == GDK_SCROLL_UP) {
        dy = -1.0;
    } else if (event->direction == GDK_SCROLL_DOWN) {
        dy = 1.0;
    } else if (event->direction == GDK_SCROLL_LEFT) {
        dx = -1.0;
    } else if (event->direction == GDK_SCROLL_RIGHT) {
        dx = 1.0;
    } else if (event->direction == GDK_SCROLL_SMOOTH) {
        dx = event->delta_x;
        dy = event->delta_y;
        isTouchpad = isPrecisionTouchpadScrollEvent(event, nowUs, lastTouchpadStreamUs, lastSmoothEventUs);
    } else {
        return false;
    }

    if ((state & GDK_SHIFT_MASK) && std::abs(dx) < 1e-6 && std::abs(dy) > 1e-6) {
        dx = dy;
        dy = 0.0;
    }

    if (std::abs(dx) < 1e-6 && std::abs(dy) < 1e-6) {
        return true;
    }

    // Cancel any programmatic page-jump glide (keep wheelGlideActive intact for accumulation/reversal inside addWheelImpulse)
    const bool reduceMotion = zoom->control && zoom->control->getSettings() &&
                              zoom->control->getSettings()->isReduceMotionEnabled();

    if (isTouchpad) {
        const double padUnitPx = StudioDpi::dpf(108.0, widget);
        ScrollProfiler::instance().record(ScrollProfileEvent::InputTouchpad, dy, dy * padUnitPx, 1);
        layout->applyDirectTouchpadDelta(dx * padUnitPx, dy * padUnitPx);
    } else {
        const double notchPx = StudioDpi::dp(92.0, widget);
        ScrollProfiler::instance().record(ScrollProfileEvent::InputWheel, dy, dy * notchPx, reduceMotion ? 2 : 0);
        if (reduceMotion) {
            layout->applyDirectTouchpadDelta(dx * notchPx, dy * notchPx);
        } else {
            layout->addWheelImpulse(dx * notchPx, dy * notchPx);
        }
    }
    return true;
}

auto onTouchpadPinchEvent(GtkWidget* widget, GdkEventTouchpadPinch* event, ZoomControl* zoom) -> bool {
    if (event->type == GDK_TOUCHPAD_PINCH && event->n_fingers == 2) {
        switch (event->phase) {
            case GDK_TOUCHPAD_GESTURE_PHASE_BEGIN: {
                zoom->stopZoomAnimation();
                if (zoom->isZoomFitMode()) {
                    zoom->setZoomFitMode(false);
                }
                xoj::util::Point<double> center;
                gdk_event_get_coords((GdkEvent*)event, &center.x, &center.y);
                zoom->startZoomSequence(center);
                break;
            }
            case GDK_TOUCHPAD_GESTURE_PHASE_UPDATE:
                zoom->zoomSequenceChange(event->scale, true);
                break;
            case GDK_TOUCHPAD_GESTURE_PHASE_END:
                zoom->endZoomSequence();
                break;
            case GDK_TOUCHPAD_GESTURE_PHASE_CANCEL:
                zoom->cancelZoomSequence();
                break;
        }
        return true;
    }
    return false;
}

auto ZoomControl::withZoomStep(ZoomDirection direction, double zoomStep) const -> double {
    double multiplier = 1.0 + zoomStep;
    double newZoom;

    if (direction == ZOOM_IN) {
        newZoom = this->zoom * multiplier;
    } else {
        newZoom = this->zoom / multiplier;
    }

    return newZoom;
}

ZoomControl::~ZoomControl() {
    stopZoomAnimation();
    if (this->touchpadPinchEndTimerId != 0) {
        g_source_remove(this->touchpadPinchEndTimerId);
        this->touchpadPinchEndTimerId = 0;
    }
    this->touchpadPinchActive = false;
    if (this->passiveZoomUnblockTimerId != 0) {
        g_source_remove(this->passiveZoomUnblockTimerId);
        this->passiveZoomUnblockTimerId = 0;
    }
}

void ZoomControl::attachAnimWidget(GtkWidget* widget) {
    if (this->animWidget == widget) {
        return;
    }
    detachAnimWidget();
    if (widget) {
        this->animWidget = widget;
        g_object_add_weak_pointer(G_OBJECT(widget), reinterpret_cast<gpointer*>(&this->animWidget));
    }
}

void ZoomControl::detachAnimWidget() {
    if (this->animWidget) {
        if (this->animTickId != 0) {
            gtk_widget_remove_tick_callback(this->animWidget, this->animTickId);
            this->animTickId = 0;
        }
        g_object_remove_weak_pointer(G_OBJECT(this->animWidget), reinterpret_cast<gpointer*>(&this->animWidget));
        this->animWidget = nullptr;
    } else {
        this->animTickId = 0;
    }
}

void ZoomControl::invalidatePassiveResizeAnchor() {
    this->passiveAnchorValid = false;
    this->lastPassiveFitPadPx = -1;
    this->lastPassiveContentW = -1.0;
}

void ZoomControl::stopZoomAnimation() {
    detachAnimWidget();
    if (this->touchpadPinchEndTimerId != 0) {
        g_source_remove(this->touchpadPinchEndTimerId);
        this->touchpadPinchEndTimerId = 0;
    }
    if (this->touchpadPinchActive) {
        this->touchpadPinchActive = false;
        if (isZoomSequenceActive()) {
            endZoomSequence();
        }
    }
    if (this->zoomAnimating) {
        this->zoomAnimating = false;
        if (isZoomSequenceActive()) {
            endZoomSequence();
        }
    }
}

void ZoomControl::handleTouchpadPinchDelta(double deltaY, xoj::util::Point<double> zoomCenter) {
    if (this->zoomPresentationMode) {
        return;
    }
    if (this->zoomAnimating) {
        detachAnimWidget();
        this->zoomAnimating = false;
    }
    if (this->isZoomFitMode()) {
        this->setZoomFitMode(false);
    }
    if (!this->touchpadPinchActive || !this->isZoomSequenceActive()) {
        startZoomSequence(zoomCenter);
        this->touchpadPinchActive = true;
    }
    if (std::abs(deltaY) >= 1e-5) {
        xoj::util::Point<double> panVec = zoomCenter - this->zoomWidgetPos;
        if (std::hypot(panVec.x, panVec.y) > 96.0) {
            startZoomSequence(zoomCenter);
            panVec = {0.0, 0.0};
        }
        const double factor = std::clamp(std::exp(-deltaY * 0.22), 0.78, 1.28);
        const double nextZoom = std::clamp(this->zoom * factor, this->zoomMin, this->zoomMax);
        zoomSequenceChange(nextZoom, false, panVec);
    }
    if (this->touchpadPinchEndTimerId != 0) {
        g_source_remove(this->touchpadPinchEndTimerId);
        this->touchpadPinchEndTimerId = 0;
    }
    auto onPinchEndTimeout = +[](gpointer selfPtr) -> gboolean {
        auto* self = static_cast<ZoomControl*>(selfPtr);
        self->touchpadPinchEndTimerId = 0;
        self->touchpadPinchActive = false;
        if (self->isZoomSequenceActive()) {
            self->endZoomSequence();
        }
        self->flushPassiveZoomRerender();
        return G_SOURCE_REMOVE;
    };
    this->touchpadPinchEndTimerId = g_timeout_add(160, onPinchEndTimeout, this);
}

void ZoomControl::zoomScrollSteps(double signedSteps, xoj::util::Point<double> zoomCenter) {
    if (this->zoomPresentationMode || std::abs(signedSteps) < 1e-5) {
        return;
    }
    if (this->isZoomFitMode()) {
        this->setZoomFitMode(false);
    }
    const double baseZoom = this->zoomAnimating ? this->animTargetZoom : this->zoom;
    const double stepFactor = std::max(this->control->getSettings()->getZoomStepScroll() / 100.0, 0.08);
    const double newZoom = baseZoom * std::pow(1.0 + stepFactor, std::clamp(signedSteps, -6.0, 6.0));
    animateZoomTo(newZoom, zoomCenter);
}

void ZoomControl::animateZoomTo(double targetZoom, xoj::util::Point<double> zoomCenter) {
    targetZoom = std::clamp(targetZoom, this->zoomMin, this->zoomMax);
    if (!this->view || !this->view->getWidget()) {
        startZoomSequence(zoomCenter);
        zoomSequenceChange(targetZoom, false);
        endZoomSequence();
        return;
    }

    if (std::abs(targetZoom - this->zoom) < 0.001) {
        return;
    }

    attachAnimWidget(this->view->getWidget());
    this->animTargetZoom = targetZoom;

    if (!this->zoomAnimating) {
        startZoomSequence(zoomCenter);
        this->zoomAnimating = true;
    } else {
        // Re-anchor smoothly to the latest pointer center without losing accumulated target zoom
        this->zoomWidgetPos = zoomCenter;
        auto rect = getVisibleRect();
        auto view_pos = xoj::util::Point{rect.x, rect.y};
        auto fixedPadding = view->getLayout()->getFixedPaddingBeforePoint(view_pos + this->zoomWidgetPos);
        this->unscaledPixels = {static_cast<double>(fixedPadding.x), static_cast<double>(fixedPadding.y)};
        auto centeringPadding = view->getLayout()->getCenteringPadding();
        this->scrollPosition = (view_pos + this->zoomWidgetPos - this->unscaledPixels -
                                xoj::util::Point<double>(centeringPadding.x, centeringPadding.y)) /
                               this->zoom;
    }

    if (this->animTickId == 0) {
        this->animLastFrameUs = g_get_monotonic_time();
        this->animTickId = gtk_widget_add_tick_callback(this->animWidget, onZoomAnimTick, this, nullptr);
    }
}

gboolean ZoomControl::onZoomAnimTick(GtkWidget*, GdkFrameClock*, gpointer userData) {
    auto* self = static_cast<ZoomControl*>(userData);
    const gint64 now = g_get_monotonic_time();
    double dt = static_cast<double>(now - self->animLastFrameUs) / 1000000.0;
    self->animLastFrameUs = now;
    dt = std::clamp(dt, 0.001, 0.05);

    const double diff = self->animTargetZoom - self->zoom;
    if (std::abs(diff) < 0.0015) {
        self->zoomSequenceChange(self->animTargetZoom, false);
        self->zoomAnimating = false;
        self->animTickId = 0;
        self->detachAnimWidget();
        self->endZoomSequence();
        if (self->control && self->control->getScheduler()) {
            self->control->getScheduler()->unblockRerenderZoom();
        }
        return G_SOURCE_REMOVE;
    }

    const double nextZoom = self->zoom + diff * (1.0 - std::exp(-dt * 18.0));
    self->zoomSequenceChange(nextZoom, false);
    return G_SOURCE_CONTINUE;
}

void ZoomControl::zoomOneStep(ZoomDirection direction, xoj::util::Point<double> zoomCenter) {
    if (this->zoomPresentationMode) {
        return;
    }
    this->setZoomFitMode(false);

    const double baseZoom = this->zoomAnimating ? this->animTargetZoom : this->zoom;
    const double mult = 1.0 + (this->control->getSettings()->getZoomStep() / 100.0);
    const double newZoom = (direction == ZOOM_IN) ? (baseZoom * mult) : (baseZoom / mult);
    animateZoomTo(newZoom, zoomCenter);
}

void ZoomControl::zoomOneStep(ZoomDirection direction) {
    xoj::util::Rectangle<double> rect = getVisibleRect();
    zoomOneStep(direction, {rect.width / 2.0, rect.height / 2.0});
}

void ZoomControl::zoomScroll(ZoomDirection direction, xoj::util::Point<double> zoomCenter) {
    if (this->zoomPresentationMode) {
        return;
    }

    if (this->isZoomFitMode()) {
        this->setZoomFitMode(false);
    }

    const double baseZoom = this->zoomAnimating ? this->animTargetZoom : this->zoom;
    const double stepFactor = std::max(this->control->getSettings()->getZoomStepScroll() / 100.0, 0.08);
    const double mult = 1.0 + stepFactor;
    const double newZoom = (direction == ZOOM_IN) ? (baseZoom * mult) : (baseZoom / mult);
    animateZoomTo(newZoom, zoomCenter);
}

void ZoomControl::startZoomSequence() {
    xoj::util::Rectangle<double> rect = getVisibleRect();
    startZoomSequence({rect.width / 2.0, rect.height / 2.0});
}

void ZoomControl::startZoomSequence(xoj::util::Point<double> zoomCenter) {
    // * set zoom center and zoom startlevel
    this->zoomWidgetPos = zoomCenter;  // widget space coordinates of the zoomCenter!
    this->zoomSequenceStart = this->zoom;

    auto rect = getVisibleRect();
    auto view_pos = xoj::util::Point{rect.x, rect.y};

    // Not everything changes size as we zoom in/out: the padding remains constant
    auto fixedPadding = view->getLayout()->getFixedPaddingBeforePoint(view_pos + this->zoomWidgetPos);
    this->unscaledPixels = {static_cast<double>(fixedPadding.x), static_cast<double>(fixedPadding.y)};

    // Except the padding added to center the page when zoomed out
    auto centeringPadding = view->getLayout()->getCenteringPadding();

    // Use this->zoomWidgetPos to zoom into a location other than the top-left (e.g. where the user pinched).
    this->scrollPosition = (view_pos + this->zoomWidgetPos - this->unscaledPixels -
                            xoj::util::Point<double>(centeringPadding.x, centeringPadding.y)) /
                           this->zoom;
}

void ZoomControl::zoomSequenceChange(double zoom, bool relative) {
    if (relative) {
        if (isZoomSequenceActive()) {
            zoom *= zoomSequenceStart;
        } else {
            zoom *= this->zoom;
        }
    }

    setZoom(zoom);
}

void ZoomControl::zoomSequenceChange(double zoom, bool relative, xoj::util::Point<double> scrollVector) {
    if (relative) {
        if (isZoomSequenceActive()) {
            zoom *= zoomSequenceStart;
        } else {
            zoom *= this->zoom;
        }
    }

    // scroll update
    this->zoomWidgetPos += scrollVector;

    setZoom(zoom);
}

void ZoomControl::endZoomSequence() {
    scrollPosition = {-1, -1};
    zoomSequenceStart = -1;
}

void ZoomControl::cancelZoomSequence() {
    if (isZoomSequenceActive()) {
        setZoom(zoomSequenceStart);
        endZoomSequence();
    }
}

auto ZoomControl::isZoomSequenceActive() const -> bool { return zoomSequenceStart != -1; }

auto ZoomControl::getVisibleRect() -> xoj::util::Rectangle<double> { return view->getLayout()->getVisibleRect(); }

auto ZoomControl::getScrollPositionAfterZoom() const -> xoj::util::Point<double> {
    //  If we aren't in a zoomSequence, `unscaledPixels`, `scrollPosition`, and `zoomWidgetPos
    // can't be used to determine the scroll position! Return now.
    // NOTE: this case should never happen currently.
    //       getScrollPositionAfterZoom is called from XournalView after setZoom() fired the ZoomListeners
    if (!this->isZoomSequenceActive()) {
        xoj_assert_message(false, "ZoomControl::getScrollPositionAfterZoom() was called outside of a zoom sequence.");
        return {0, 0};
    }

    auto centeringPadding = view->getLayout()->getCenteringPadding();
    return this->scrollPosition * this->zoom - this->zoomWidgetPos + this->unscaledPixels +
           xoj::util::Point<double>(centeringPadding.x, centeringPadding.y);
}

void ZoomControl::addZoomListener(ZoomListener* l) { this->listener.emplace_back(l); }

void ZoomControl::removeZoomListener(ZoomListener* l) {
    if (auto it = std::find(this->listener.begin(), this->listener.end(), l); it != this->listener.end()) {
        this->listener.erase(it);
    }
}

void ZoomControl::flushPassiveZoomRerender() {
    if (this->passiveZoomUnblockTimerId != 0) {
        g_source_remove(this->passiveZoomUnblockTimerId);
        this->passiveZoomUnblockTimerId = 0;
    }
    if (this->control && this->control->getScheduler()) {
        this->control->getScheduler()->unblockRerenderZoom();
    }
}

void ZoomControl::schedulePassiveZoomRerenderUnblock() {
    if (this->passiveZoomUnblockTimerId != 0) {
        g_source_remove(this->passiveZoomUnblockTimerId);
        this->passiveZoomUnblockTimerId = 0;
    }
    auto onTimeout = +[](gpointer selfPtr) -> gboolean {
        auto* self = static_cast<ZoomControl*>(selfPtr);
        self->passiveZoomUnblockTimerId = 0;
        if (self->control && self->control->getScheduler()) {
            self->control->getScheduler()->unblockRerenderZoom();
        }
        return G_SOURCE_REMOVE;
    };
    this->passiveZoomUnblockTimerId = g_timeout_add(110, onTimeout, this);
}

auto ZoomControl::computeFitZoomForViewportWidth(double viewportWidth, size_t pageNo) const -> double {
    if (!this->view || !this->view->getLayout() || !std::isfinite(viewportWidth) || viewportWidth <= 1.0) {
        return -1.0;
    }
    if (pageNo == 0) {
        pageNo = this->view->getCurrentPage();
    }
    XojPageView* page = this->view->getViewFor(pageNo);
    if (!page) {
        return -1.0;
    }
    int fixedPadPx = 0;
    double contentW = 0.0;
    this->view->getLayout()->getFitWidthMetrics(page->getWidth(), fixedPadPx, contentW);
    if (!std::isfinite(contentW) || contentW <= 1.0) {
        return -1.0;
    }
    // Reserve 2px slack so ceil_cast<int>(contentW * zoom) + fixedPadPx never exceeds viewportWidth
    const double availW = std::max(32.0, viewportWidth - static_cast<double>(fixedPadPx) - 2.0);
    return std::clamp(availW / contentW, this->zoomMin, this->zoomMax);
}

void ZoomControl::beginViewportResizeCycle() {
    this->inViewportAllocation = true;
    if (!this->view || !this->view->getLayout()) {
        return;
    }
    // Do not disturb active pinch-to-zoom gestures
    if (!this->isZoomFitMode() || (isZoomSequenceActive() && !this->zoomAnimating)) {
        this->passiveAnchorValid = false;
        return;
    }
    if (this->zoomAnimating) {
        stopZoomAnimation();
    }
    const gint64 nowUs = g_get_monotonic_time();
    const auto rect = getVisibleRect();
    int curFitPadPx = 0;
    double curContentW = 0.0;
    if (XojPageView* pg = this->view->getViewFor(this->view->getCurrentPage())) {
        this->view->getLayout()->getFitWidthMetrics(pg->getWidth(), curFitPadPx, curContentW);
    }
    const bool reuseLocked = this->passiveAnchorValid && (nowUs - this->lastPassiveResizeUs) < 250000 &&
                             std::abs(rect.y - this->lastPassiveScrollPos.y) <= 2.0 &&
                             std::abs(rect.x - this->lastPassiveScrollPos.x) <= 2.0 &&
                             curFitPadPx == this->lastPassiveFitPadPx &&
                             std::abs(curContentW - this->lastPassiveContentW) <= 0.5;
    if (reuseLocked) {
        return;
    }
    const auto centerPad = this->view->getLayout()->getCenteringPadding();
    this->passiveAnchorRatioY = (rect.y <= 24.0 && centerPad.y <= 0) ? 0.0 : 0.5;
    const xoj::util::Point<double> oldWidgetAnchor{rect.width * 0.5, rect.height * this->passiveAnchorRatioY};
    const xoj::util::Point<double> oldViewPos{rect.x, rect.y};
    const auto fixedPad = this->view->getLayout()->getFixedPaddingBeforePoint(oldViewPos + oldWidgetAnchor);
    this->passiveFixedPadding = {static_cast<double>(fixedPad.x), static_cast<double>(fixedPad.y)};
    this->passiveDocAnchor = (oldViewPos + oldWidgetAnchor - this->passiveFixedPadding -
                              xoj::util::Point<double>(centerPad.x, centerPad.y)) /
                             this->zoom;
    this->passiveDocAnchor.y = std::max(0.0, this->passiveDocAnchor.y);
    this->lastPassiveFitPadPx = curFitPadPx;
    this->lastPassiveContentW = curContentW;
    this->passiveAnchorValid = true;
}

void ZoomControl::onViewportResized(int allocWidth, int allocHeight) {
    struct ResetAllocGuard {
        bool& flag;
        ~ResetAllocGuard() { flag = false; }
    } resetAlloc{this->inViewportAllocation};

    if (this->isZoomFittingNow || !this->view || allocWidth <= 1 || allocHeight <= 1) {
        return;
    }

    struct ResetFitGuard {
        bool& flag;
        ~ResetFitGuard() { flag = false; }
    } resetFit{this->isZoomFittingNow};
    this->isZoomFittingNow = true;

    // Update presentation and fit zoom targets against the exact new viewport allocation
    if (XojPageView* page = this->view->getViewFor(this->view->getCurrentPage())) {
        const double zfw = static_cast<double>(allocWidth) / (page->getWidth() + 14.0);
        const double zfh = static_cast<double>(allocHeight) / (page->getHeight() + 14.0);
        this->zoomPresentationValue = std::clamp(zfw < zfh ? zfw : zfh, this->zoomMin, this->zoomMax);
    }
    const double newFitZoom = computeFitZoomForViewportWidth(static_cast<double>(allocWidth), 0);
    if (newFitZoom > 0.0) {
        this->zoomFitValue = newFitZoom;
        fireZoomRangeValueChanged();
    }

    if (isZoomSequenceActive() && !this->zoomAnimating) {
        return;
    }

    if (this->zoomPresentationMode) {
        if (std::abs(this->zoom - this->zoomPresentationValue) > 1e-6) {
            stopZoomAnimation();
            zoomPresentation();
            schedulePassiveZoomRerenderUnblock();
        }
        return;
    }

    if (!this->isZoomFitMode()) {
        return;
    }

    stopZoomAnimation();
    if (std::isfinite(this->zoomFitValue) && std::abs(this->zoom - this->zoomFitValue) > 1e-6) {
        if (!this->passiveAnchorValid) {
            const auto rect = getVisibleRect();
            const auto centerPad = this->view->getLayout()->getCenteringPadding();
            const double anchorY = (rect.y <= 24.0 && centerPad.y <= 0) ? 0.0 : (static_cast<double>(allocHeight) * 0.5);
            startZoomSequence({static_cast<double>(allocWidth) * 0.5, anchorY});
        } else {
            this->zoomSequenceStart = this->zoom;
            this->zoomWidgetPos = {static_cast<double>(allocWidth) * 0.5,
                                   static_cast<double>(allocHeight) * this->passiveAnchorRatioY};
            this->unscaledPixels = this->passiveFixedPadding;
            this->scrollPosition = this->passiveDocAnchor;
        }
        setZoom(this->zoomFitValue);
        endZoomSequence();
        const auto afterRect = getVisibleRect();
        this->lastPassiveScrollPos = {afterRect.x, afterRect.y};
        this->lastPassiveResizeUs = g_get_monotonic_time();
        schedulePassiveZoomRerenderUnblock();
    }
}

void ZoomControl::initZoomHandler(GtkWidget* window, GtkWidget* widget, XournalView* v, Control* c) {
    this->control = c;
    this->view = v;
    gtk_widget_add_events(widget, GDK_TOUCHPAD_GESTURE_MASK);
    g_signal_connect(widget, "scroll-event", xoj::util::wrap_for_g_callback_v<onScrolledwindowMainScrollEvent>, this);
    g_signal_connect(widget, "event", xoj::util::wrap_for_g_callback_v<onTouchpadPinchEvent>, this);
    auto onFallbackPageSize = +[](GObject*, GParamSpec*, gpointer self) {
        auto* z = static_cast<ZoomControl*>(self);
        if (z->inViewportAllocation) {
            return;
        }
        z->invalidatePassiveResizeAnchor();
        const auto rect = z->getVisibleRect();
        z->onViewportResized(static_cast<int>(std::lround(rect.width)), static_cast<int>(std::lround(rect.height)));
    };
    g_signal_connect(v->getScrollHandling()->getHorizontal(), "notify::page-size", G_CALLBACK(onFallbackPageSize), this);
    g_signal_connect(v->getScrollHandling()->getVertical(), "notify::page-size", G_CALLBACK(onFallbackPageSize), this);

    registerListener(this->control);
}

void ZoomControl::fireZoomChanged() {
    for (ZoomListener* z: this->listener) {
        z->zoomChanged();
    }
}

void ZoomControl::fireZoomRangeValueChanged() {
    for (ZoomListener* z: this->listener) {
        z->zoomRangeValuesChanged();
    }
}

auto ZoomControl::getZoom() const -> double { return this->zoom; }

auto ZoomControl::getZoomReal() const -> double { return this->zoom / this->zoom100Value; }

void ZoomControl::setZoom(double zoomI) {
    zoomI = std::clamp(zoomI, this->zoomMin, this->zoomMax);
    if (this->zoom == zoomI) {
        return;
    }
    this->zoom = zoomI;
    this->control->getActionDatabase()->setActionState(Action::ZOOM, getZoomReal());
    fireZoomChanged();
}

void ZoomControl::setZoom100Value(double zoom100Val) {
    // Reject invalid values: they would zero out zoomMin/zoomMax and poison paste/selection math with NaNs/Infs
    // (e.g. corrupted displayDpi settings, or bogus monitor metrics on Windows)
    if (!std::isfinite(zoom100Val) || zoom100Val <= 0.0) {
        g_warning("Ignoring invalid zoom100Value: %f", zoom100Val);
        return;
    }
    // zoom100Value = DPI / Util::DPI_NORMALIZATION_FACTOR, so these bounds mirror the [36, 720] DPI range the
    // automatic detection clamps to in xoj::util::gtk::getWidgetDPI() (36 / 72 = 0.5, 720 / 72 = 10.0). They also
    // contain the manual calibration slider's range [50, 400] DPI (see the adjustmentZoom in settings.glade).
    zoom100Val = std::clamp(zoom100Val, 0.5, 10.0);
    auto setWithRelZoom = [zoomOld = this->zoom100Value, zoom100Val](double& val) { val = val / zoomOld * zoom100Val; };
    setWithRelZoom(this->zoomMax);
    setWithRelZoom(this->zoomMin);
    this->zoom100Value = zoom100Val;
    fireZoomRangeValueChanged();
}

auto ZoomControl::updateZoomFitValue(size_t pageNo) -> bool {
    const double fitZoom = computeFitZoomForViewportWidth(getVisibleRect().width, pageNo);
    if (fitZoom <= 0.0) {  // no page
        return false;
    }

    this->zoomFitValue = fitZoom;
    fireZoomRangeValueChanged();
    if (this->isZoomFitMode() && !this->zoomPresentationMode) {
        this->zoomFit();
    }
    return true;
}

auto ZoomControl::getZoomFitValue() const -> double { return this->zoomFitValue; }

auto ZoomControl::updateZoomPresentationValue(size_t pageNo) -> bool {
    XojPageView* page = view->getViewFor(view->getCurrentPage());
    if (!page) {
        if (!view->getViewPages().empty()) {
            g_warning("Cannot update zoomPresentationValue: no page view for the current page.");
        }
        return false;
    }

    xoj::util::Rectangle<double> widget_rect = getVisibleRect();
    double zoom_fit_width = widget_rect.width / (page->getWidth() + 14.0);
    double zoom_fit_height = widget_rect.height / (page->getHeight() + 14.0);
    double zoom_presentation = zoom_fit_width < zoom_fit_height ? zoom_fit_width : zoom_fit_height;

    this->zoomPresentationValue = std::clamp(zoom_presentation, this->zoomMin, this->zoomMax);
    if (this->zoomPresentationMode) {
        this->zoomPresentation();
    }
    return true;
}

auto ZoomControl::getZoom100Value() const -> double { return this->zoom100Value; }

void ZoomControl::zoom100() {
    if (this->zoomPresentationMode) {
        return;
    }

    if (this->zoomFitMode) {
        this->setZoomFitMode(false);
    }

    xoj::util::Rectangle<double> rect = getVisibleRect();
    animateZoomTo(this->zoom100Value, {rect.width / 2.0, rect.height / 2.0});
}

void ZoomControl::zoomFit() {
    // TODO: properly fix the zoom fit infinite recursion
    if (this->isZoomFittingNow) {
        return;
    }

    this->isZoomFittingNow = true;
    if (this->isZoomFitMode() && !this->zoomPresentationMode && this->zoom != this->zoomFitValue) {
        xoj::util::Rectangle<double> rect = getVisibleRect();
        const double anchorY = (rect.y <= 24.0) ? 0.0 : (rect.height / 2.0);
        animateZoomTo(this->zoomFitValue, {rect.width / 2.0, anchorY});
    }
    this->isZoomFittingNow = false;
}

void ZoomControl::zoomPresentation() {
    if (this->zoomPresentationMode && this->zoom != this->zoomPresentationValue) {
        startZoomSequence();
        this->zoomSequenceChange(this->zoomPresentationValue, false);
        endZoomSequence();
    }
}

void ZoomControl::setZoomFitMode(bool isZoomFitMode) {
    if (this->zoomFitMode != isZoomFitMode) {
        this->zoomFitMode = isZoomFitMode;
        this->control->getActionDatabase()->setActionState(Action::ZOOM_FIT, this->zoomFitMode);
    }

    if (this->isZoomFitMode()) {
        zoomFit();
    }
}

auto ZoomControl::isZoomFitMode() const -> bool {
    // Todo(fabian): Remove this fix and make both modes possible in parallel, after fixing the infinite loop.
    //  Explanation: First of all, zoomFit never worked with paired pages. Also, using both resulted in a stackoverflow
    //               when different page sizes are used. This is caused by a logical loop.
    //               We decided to deactivate it in PR#2821 & I#2770. instead of fixing it, to get release 1.1.0 ready.
    //               Zoom presentation mode is also excluded, because it was never intended to work together.
    //               It is also excluded everywhere else (duplicate code).
    if (!this->control || !this->control->getSettings()) {
        return this->zoomFitMode && !this->zoomPresentationMode;
    }
    auto infiniteLoopFixup = !this->zoomPresentationMode && !this->control->getSettings()->isShowPairedPages();
    return this->zoomFitMode && infiniteLoopFixup;
}

void ZoomControl::setZoomPresentationMode(bool isZoomPresentationMode) {
    this->zoomPresentationMode = isZoomPresentationMode;

    if (isZoomPresentationMode) {
        zoomPresentation();
    }
}

auto ZoomControl::isZoomPresentationMode() const -> bool { return this->zoomPresentationMode; }

void ZoomControl::pageSizeChanged(size_t page) {
    updateZoomPresentationValue(page);
    updateZoomFitValue(page);
}

void ZoomControl::pageSelected(size_t page) {
    // Todo (fabian): page selected should do nothing here, since Zoom Controls, which page is selected.
    //                This results in a logical loop. See PR#2821 & I#2770
    if (current_page != page) {
        this->last_page = this->current_page;
        this->current_page = page;
    }

    updateZoomPresentationValue(this->current_page);
    if (view->isPageVisible(this->last_page, nullptr)) {
        return;
    }
    updateZoomFitValue(this->current_page);
}
