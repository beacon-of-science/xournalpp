#include "Layout.h"

#include "gui/DpiScale.h"

#include <algorithm>    // for max, lower_bound, transform
#include <cmath>        // for abs, exp
#include <cstdlib>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <gdk/gdkwin32.h>
#endif
#include <iterator>     // for begin, end, distance
#include <numeric>      // for accumulate
#include <optional>     // for optional
#include <type_traits>  // for make_signed_t, remove_referen...

#include <glib-object.h>  // for G_CALLBACK, g_signal_connect

#include "control/Control.h"            // for Control
#include "control/settings/Settings.h"  // for Settings
#include "gui/LayoutMapper.h"           // for LayoutMapper, GridPosition
#include "gui/MainWindow.h"             // for MainWindow
#include "gui/PageView.h"               // for XojPageView
#include "gui/ScrollProfiler.h"
#include "gui/scroll/ScrollHandling.h"  // for ScrollHandling
#include "model/Document.h"             // for Document
#include "util/Range.h"                 // for Range
#include "util/Rectangle.h"             // for Rectangle
#include "util/safe_casts.h"            // for strict_cast, as_signed, as_si...

#include "XournalView.h"  // for XournalView

/**
 * Padding outside the pages, including shadow
 */
constexpr auto const XOURNAL_PADDING = 22;

/**
 * Allowance for shadow between page pairs in paired page mode
 */
constexpr auto const XOURNAL_ROOM_FOR_SHADOW = 3;

/**
 * Padding between the pages
 */
constexpr auto const XOURNAL_PADDING_BETWEEN = 24;


Layout::Layout(XournalView* view, ScrollHandling* scrollHandling): view(view), scrollHandling(scrollHandling) {
    this->lastAdjValY = gtk_adjustment_get_value(scrollHandling->getVertical());
    g_signal_connect(scrollHandling->getHorizontal(), "value-changed",
                     xoj::util::wrap_for_g_callback_v<horizontalScrollChanged>, this);
    g_signal_connect(scrollHandling->getVertical(), "value-changed",
                     xoj::util::wrap_for_g_callback_v<verticalScrollChanged>, this);
}

#ifdef _WIN32
namespace {
using TimePeriodFn = UINT(WINAPI*)(UINT);
TimePeriodFn getWin32TimeBeginPeriod() {
    static TimePeriodFn fn = []() -> TimePeriodFn {
        HMODULE mod = LoadLibraryW(L"winmm.dll");
        return mod ? reinterpret_cast<TimePeriodFn>(GetProcAddress(mod, "timeBeginPeriod")) : nullptr;
    }();
    return fn;
}
TimePeriodFn getWin32TimeEndPeriod() {
    static TimePeriodFn fn = []() -> TimePeriodFn {
        HMODULE mod = LoadLibraryW(L"winmm.dll");
        return mod ? reinterpret_cast<TimePeriodFn>(GetProcAddress(mod, "timeEndPeriod")) : nullptr;
    }();
    return fn;
}
}  // namespace
#endif

Layout::~Layout() {
    cancelSmoothScroll();
    stopScrollPump(false);
}

static inline void afterMove(Layout* layout, GtkWidget* w) {
    layout->updateVisibility();
    gtk_widget_queue_draw(w);
}

gint64 Layout::queryMonitorFrameIntervalUs() const {
    const gint64 now = g_get_monotonic_time();
    if (this->lastMonitorQueryUs != 0 && (now - this->lastMonitorQueryUs) < 2000000) {
        return this->cachedMonitorIntervalUs;
    }
    auto* mutSelf = const_cast<Layout*>(this);
    mutSelf->lastMonitorQueryUs = now;
    gint64 interval = 16667;
    if (this->view && this->view->getWidget()) {
        GdkWindow* gwin = gtk_widget_get_window(this->view->getWidget());
        GdkDisplay* disp = gwin ? gdk_window_get_display(gwin) : gdk_display_get_default();
        if (disp) {
            GdkMonitor* mon = gwin ? gdk_display_get_monitor_at_window(disp, gwin) : gdk_display_get_primary_monitor(disp);
            if (mon) {
                const int mHz = gdk_monitor_get_refresh_rate(mon);
                if (mHz > 65000) {
                    interval = std::clamp<gint64>(1000000000LL / mHz, 4000, 16667);
                }
            }
        }
#ifdef _WIN32
        // GDK on Windows often reports 0 or 60000 mHz on high-refresh displays; query Win32 DEVMODE directly.
        if (interval >= 16000) {
            HWND hwnd = gwin ? static_cast<HWND>(gdk_win32_window_get_handle(gwin)) : nullptr;
            const wchar_t* devName = nullptr;
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof(mi);
            if (hwnd) {
                HMONITOR hmon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                if (hmon && GetMonitorInfoW(hmon, &mi)) {
                    devName = mi.szDevice;
                }
            }
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            if (EnumDisplaySettingsW(devName, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 65) {
                interval = std::clamp<gint64>(1000000LL / static_cast<gint64>(dm.dmDisplayFrequency), 4000, 16667);
            }
        }
#endif
    }
    mutSelf->cachedMonitorIntervalUs = interval;
    return interval;
}

void Layout::notifyDrawCompleted(gint64 drawBeginUs, gint64 drawEndUs, gint64 drawCostUs) {
    this->lastDrawBeginUs = drawBeginUs;
    this->lastDrawEndUs = drawEndUs;
    const double clampedCost = std::clamp(static_cast<double>(drawCostUs), 250.0, 25000.0);
    this->drawCostEwmaUs = this->drawCostEwmaUs * 0.72 + clampedCost * 0.28;
}

void Layout::ensureScrollPumpActive() {
    GtkWidget* w = this->view ? this->view->getWidget() : nullptr;
    if (!w || !gtk_widget_get_realized(w)) {
        return;
    }
    const gint64 now = g_get_monotonic_time();
    this->lastScrollEventUs = now;
    if (!this->scrollPumpActive) {
        this->scrollPumpActive = true;
        this->lastPumpStepUs = now;
        this->lastTickTimestampUs = 0;
    }
    if (this->scrollPumpTickId == 0) {
        this->scrollPumpTickId = gtk_widget_add_tick_callback(w, onScrollPumpTick, this, nullptr);
    }
#ifdef _WIN32
    static const bool highRefreshDisabled = []() {
        const char* env = std::getenv("XOURNALPP_HIGH_REFRESH");
        return env && env[0] == '0' && env[1] == '\0';
    }();
    if (!highRefreshDisabled && this->highRefreshTimerId == 0) {
        const gint64 targetUs = queryMonitorFrameIntervalUs();
        if (targetUs < 14000) {
            if (!this->win32HiResTimerActive) {
                if (auto fn = getWin32TimeBeginPeriod()) {
                    fn(1);
                    this->win32HiResTimerActive = true;
                }
            }
            // Lightweight 2ms poller paces high-refresh displays without coarse integer timer rounding drift.
            this->highRefreshTimerId = g_timeout_add_full(G_PRIORITY_HIGH_IDLE, 2, onHighRefreshTimer, this, nullptr);
        }
    }
#endif
}

void Layout::stopScrollPump(bool notifyView) {
    if (this->scrollPumpTickId != 0) {
        GtkWidget* w = this->view ? this->view->getWidget() : nullptr;
        if (w && GTK_IS_WIDGET(w) && !gtk_widget_in_destruction(w)) {
            gtk_widget_remove_tick_callback(w, this->scrollPumpTickId);
        }
        this->scrollPumpTickId = 0;
    }
    if (this->highRefreshTimerId != 0) {
        g_source_remove(this->highRefreshTimerId);
        this->highRefreshTimerId = 0;
    }
#ifdef _WIN32
    if (this->win32HiResTimerActive) {
        if (auto fn = getWin32TimeEndPeriod()) {
            fn(1);
        }
        this->win32HiResTimerActive = false;
    }
#endif
    const bool wasActive = this->scrollPumpActive;
    this->scrollPumpActive = false;
    this->wheelGlideActive = false;
    this->scrollVisibilityDirty = false;
    this->scrollDrawDirty = false;
    this->scrollMaybeAddPageDirty = false;
    if (notifyView && wasActive && this->view) {
        this->view->onScrollSettled();
    }
}

void Layout::stepScrollFrame(gint64 nowUs, bool allowProcessUpdates) {
    GtkWidget* w = this->view ? this->view->getWidget() : nullptr;
    if (!w) {
        stopScrollPump();
        return;
    }
    double dt = static_cast<double>(nowUs - this->lastPumpStepUs) / 1000000.0;
    this->lastPumpStepUs = nowUs;
    dt = std::clamp(dt, 0.0005, 0.050);

    // 1. Advance damped exponential mouse-wheel glide (tau = 30 ms -> ~95% in 90 ms)
    if (this->wheelGlideActive) {
        GtkAdjustment* hadj = this->scrollHandling->getHorizontal();
        GtkAdjustment* vadj = this->scrollHandling->getVertical();
        const double curX = gtk_adjustment_get_value(hadj);
        const double curY = gtk_adjustment_get_value(vadj);
        const double dx = this->wheelTargetX - curX;
        const double dy = this->wheelTargetY - curY;
        const double factor = 1.0 - std::exp(-dt / 0.030);
        double nextX = curX + dx * factor;
        double nextY = curY + dy * factor;
        bool finished = false;
        if (std::abs(this->wheelTargetX - nextX) < 0.30 && std::abs(this->wheelTargetY - nextY) < 0.30) {
            nextX = this->wheelTargetX;
            nextY = this->wheelTargetY;
            finished = true;
        }
        this->inInternalScrollAdjust = true;
        this->delayUpdate = DelayStatus::DELAY;
        if (std::abs(nextX - curX) > 1e-4) {
            gtk_adjustment_set_value(hadj, nextX);
        }
        if (std::abs(nextY - curY) > 1e-4) {
            gtk_adjustment_set_value(vadj, nextY);
        }
        if (this->delayUpdate == DelayStatus::MUST_RUN_AFTER) {
            this->scrollVisibilityDirty = true;
            this->scrollDrawDirty = true;
            this->scrollMaybeAddPageDirty = true;
        }
        this->delayUpdate = DelayStatus::NO_DELAY;
        this->inInternalScrollAdjust = false;
        this->lastScrollEventUs = nowUs;
        if (finished) {
            this->wheelGlideActive = false;
        }
    }

    // 2. Coalesced visibility & single-per-frame draw request
    const bool didWork = this->scrollVisibilityDirty || this->scrollDrawDirty;
    if (this->scrollMaybeAddPageDirty) {
        this->scrollMaybeAddPageDirty = false;
        maybeAddLastPage(this);
    }
    if (this->scrollVisibilityDirty) {
        this->scrollVisibilityDirty = false;
        updateVisibility();
    }
    if (this->scrollDrawDirty) {
        this->scrollDrawDirty = false;
        gtk_widget_queue_draw(w);
        if (allowProcessUpdates && gtk_widget_get_realized(w)) {
            const gint64 targetUs = queryMonitorFrameIntervalUs();
            // Gate against frame-start interval (not frame-end!) plus a small main-thread breathing margin.
            const bool frameStartDue = (this->lastDrawBeginUs == 0) || ((nowUs - this->lastDrawBeginUs) >= (targetUs - 650));
            const gint64 marginUs = std::max<gint64>(1000, static_cast<gint64>(this->drawCostEwmaUs * 0.40));
            const bool breatheOk = (this->lastDrawEndUs == 0) || ((nowUs - this->lastDrawEndUs) >= marginUs);
            if (frameStartDue && breatheOk) {
                GdkWindow* gwin = gtk_widget_get_window(w);
                if (gwin) {
                    gdk_window_process_updates(gwin, FALSE);
                }
            }
        }
    }

    if (!this->wheelGlideActive && !didWork && (nowUs - this->lastScrollEventUs) > 120000) {
        stopScrollPump();
    }
}

gboolean Layout::onScrollPumpTick(GtkWidget*, GdkFrameClock*, gpointer userData) {
    auto* self = static_cast<Layout*>(userData);
    const gint64 nowUs = g_get_monotonic_time();
    if (self->lastTickTimestampUs != 0) {
        self->observedTickIntervalUs = nowUs - self->lastTickTimestampUs;
    }
    self->lastTickTimestampUs = nowUs;
    ScrollProfiler::instance().record(ScrollProfileEvent::FrameTick,
                                      static_cast<double>(self->observedTickIntervalUs),
                                      self->wheelGlideActive ? 1.0 : 0.0, 0);
    // Hand off frame stepping exclusively to the 2ms high-refresh poller while it is active on >65Hz displays
    // to eliminate beat-frequency jitter between GTK's ~60Hz frame clock and the high-refresh timer.
    if (self->highRefreshTimerId != 0 && self->lastPresentedStepUs != 0) {
        const gint64 targetUs = self->queryMonitorFrameIntervalUs();
        const bool clockAlreadyFast = (self->observedTickIntervalUs > 0 && self->observedTickIntervalUs <= targetUs + 1800);
        if (targetUs < 14000 && !clockAlreadyFast) {
            return self->scrollPumpActive ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
        }
    }
    self->lastPresentedStepUs = nowUs;
    self->stepScrollFrame(nowUs, false);
    return self->scrollPumpActive ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

gboolean Layout::onHighRefreshTimer(gpointer userData) {
    auto* self = static_cast<Layout*>(userData);
    if (!self->scrollPumpActive) {
        self->highRefreshTimerId = 0;
        return G_SOURCE_REMOVE;
    }
    const gint64 nowUs = g_get_monotonic_time();
    const gint64 targetUs = self->queryMonitorFrameIntervalUs();
    // If GTK's native frame clock is already pacing close to the monitor refresh rate, stay idle.
    const bool clockAlreadyFast = (self->observedTickIntervalUs > 0 && self->observedTickIntervalUs <= targetUs + 1800);
    if (!clockAlreadyFast && (self->lastPresentedStepUs == 0 || (nowUs - self->lastPresentedStepUs) >= (targetUs - 500))) {
        self->lastPresentedStepUs = nowUs;
        self->stepScrollFrame(nowUs, true);
    }
    return self->scrollPumpActive ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

void Layout::applyDirectTouchpadDelta(double dxPx, double dyPx) {
    if (this->view->getControl()->getSettings()->isPresentationMode()) {
        return;
    }
    if (this->scrollAnimTickId != 0 && this->view && this->view->getWidget()) {
        gtk_widget_remove_tick_callback(this->view->getWidget(), this->scrollAnimTickId);
        this->scrollAnimTickId = 0;
    }
    // Precision touchpad takes immediate ownership and cancels any wheel glide
    this->wheelGlideActive = false;
    GtkAdjustment* hadj = this->scrollHandling->getHorizontal();
    GtkAdjustment* vadj = this->scrollHandling->getVertical();
    const double maxX = std::max(0.0, gtk_adjustment_get_upper(hadj) - gtk_adjustment_get_page_size(hadj));
    const double maxY = std::max(0.0, gtk_adjustment_get_upper(vadj) - gtk_adjustment_get_page_size(vadj));
    const double nx = std::clamp(gtk_adjustment_get_value(hadj) + dxPx, 0.0, maxX);
    const double ny = std::clamp(gtk_adjustment_get_value(vadj) + dyPx, 0.0, maxY);

    this->delayUpdate = DelayStatus::DELAY;
    if (std::abs(dxPx) > 1e-6) {
        gtk_adjustment_set_value(hadj, nx);
    }
    if (std::abs(dyPx) > 1e-6) {
        gtk_adjustment_set_value(vadj, ny);
    }
    const bool changed = (this->delayUpdate == DelayStatus::MUST_RUN_AFTER);
    this->delayUpdate = DelayStatus::NO_DELAY;
    if (changed) {
        const bool wasActive = this->scrollPumpActive;
        this->lastScrollEventUs = g_get_monotonic_time();
        this->scrollVisibilityDirty = true;
        this->scrollDrawDirty = true;
        this->scrollMaybeAddPageDirty = true;
        ensureScrollPumpActive();
        if (!wasActive) {
            // First event after rest flushes immediately with zero extra frame latency
            stepScrollFrame(this->lastScrollEventUs, false);
        }
    }
}

void Layout::addWheelImpulse(double dxPx, double dyPx) {
    if (this->view->getControl()->getSettings()->isPresentationMode()) {
        return;
    }
    if (this->scrollAnimTickId != 0 && this->view && this->view->getWidget()) {
        gtk_widget_remove_tick_callback(this->view->getWidget(), this->scrollAnimTickId);
        this->scrollAnimTickId = 0;
    }
    GtkAdjustment* hadj = this->scrollHandling->getHorizontal();
    GtkAdjustment* vadj = this->scrollHandling->getVertical();
    const double curX = gtk_adjustment_get_value(hadj);
    const double curY = gtk_adjustment_get_value(vadj);
    const double maxX = std::max(0.0, gtk_adjustment_get_upper(hadj) - gtk_adjustment_get_page_size(hadj));
    const double maxY = std::max(0.0, gtk_adjustment_get_upper(vadj) - gtk_adjustment_get_page_size(vadj));

    if (!this->wheelGlideActive) {
        this->wheelTargetX = std::clamp(curX + dxPx, 0.0, maxX);
        this->wheelTargetY = std::clamp(curY + dyPx, 0.0, maxY);
        this->wheelGlideActive = true;
    } else {
        // Immediate reversal from current visible position if scroll direction flips
        if (dxPx != 0.0 && (this->wheelTargetX - curX) * dxPx < -0.5) {
            this->wheelTargetX = std::clamp(curX + dxPx, 0.0, maxX);
        } else {
            this->wheelTargetX = std::clamp(this->wheelTargetX + dxPx, 0.0, maxX);
        }
        if (dyPx != 0.0 && (this->wheelTargetY - curY) * dyPx < -0.5) {
            this->wheelTargetY = std::clamp(curY + dyPx, 0.0, maxY);
        } else {
            this->wheelTargetY = std::clamp(this->wheelTargetY + dyPx, 0.0, maxY);
        }
    }

    const bool wasActive = this->scrollPumpActive;
    ensureScrollPumpActive();
    if (!wasActive) {
        stepScrollFrame(g_get_monotonic_time(), false);
    }
}

void Layout::horizontalScrollChanged(GtkAdjustment*, Layout* layout) {
    if (layout->delayUpdate != DelayStatus::NO_DELAY) {
        layout->delayUpdate = DelayStatus::MUST_RUN_AFTER;
        return;
    }
    if (layout->inInternalScrollAdjust) {
        return;
    }
    const bool wasActive = layout->scrollPumpActive;
    layout->scrollVisibilityDirty = true;
    layout->scrollDrawDirty = true;
    layout->ensureScrollPumpActive();
    if (!wasActive) {
        layout->stepScrollFrame(g_get_monotonic_time(), false);
    }
}

void Layout::verticalScrollChanged(GtkAdjustment* adj, Layout* layout) {
    const double curV = gtk_adjustment_get_value(adj);
    const double dv = curV - layout->lastAdjValY;
    if (std::abs(dv) > 0.01) {
        layout->lastScrollDirY = (dv >= 0.0) ? 1 : -1;
    }
    layout->lastAdjValY = curV;
    ScrollProfiler::instance().record(ScrollProfileEvent::AdjChanged, curV, dv, layout->scrollPumpActive ? 1 : 0);

    if (layout->delayUpdate != DelayStatus::NO_DELAY) {
        layout->delayUpdate = DelayStatus::MUST_RUN_AFTER;
        return;
    }
    if (layout->inInternalScrollAdjust) {
        return;
    }
    const bool wasActive = layout->scrollPumpActive;
    layout->scrollMaybeAddPageDirty = true;
    layout->scrollVisibilityDirty = true;
    layout->scrollDrawDirty = true;
    layout->ensureScrollPumpActive();
    if (!wasActive) {
        layout->stepScrollFrame(g_get_monotonic_time(), false);
    }
}

void Layout::maybeAddLastPage(Layout* layout) {
    auto* control = this->view->getControl();
    auto* settings = control->getSettings();
    if (settings->getEmptyLastPageAppend() == EmptyLastPageAppendType::OnScrollToEndOfLastPage) {
        // If the layout is 5px away from the end of the last page
        if (std::abs((layout->getTotalPixelHeight() - layout->getVisibleRect().y) - layout->getVisibleRect().height) <
            5) {
            auto* doc = control->getDocument();
            doc->lock_shared();
            auto pdfPageCount = doc->getPdfPageCount();
            auto lastPage = doc->getPageCount() - 1;
            doc->unlock_shared();
            if (pdfPageCount == 0) {
                auto currentPage = control->getCurrentPageNo();
                if (currentPage == lastPage) {
                    control->insertNewPage(currentPage + 1, true);
                }
            }
        }
    }
}

/**
 * Iteratable view that computes the pixel coordinates of the delimitation between columns (makeHorizontal) or rows
 * (makeVertical) in the layout from the PreCalculated zoom-agnostic data
 *
 * The value returned by a given iterator is the pixel coordinate AFTER the corresponding column/row.
 */
struct Layout::PixelCounter {
    static PixelCounter makeVertical(const PreCalculated& pc, double zoom) {
        return {pc.stretchableVerticalPixelsAfterRow, pc.paddingTop + pc.verticalCenteringPadding, zoom};
    }
    static PixelCounter makeHorizontal(const PreCalculated& pc, double zoom) {
        return {pc.stretchableHorizontalPixelsAfterColumn, pc.paddingLeft + pc.horizontalCenteringPadding, zoom};
    }

    static_assert(std::is_same<decltype(PreCalculated::stretchableHorizontalPixelsAfterColumn),
                               decltype(PreCalculated::stretchableVerticalPixelsAfterRow)>());
    using base_container = decltype(PreCalculated::stretchableHorizontalPixelsAfterColumn);
    using base_iterator = base_container::const_iterator;

private:
    PixelCounter(const base_container& c, int padding, double zoom):
            b(c.begin()), e(c.end()), padding(padding), zoom(zoom) {}

    base_iterator b;
    base_iterator e;
    int padding;
    double zoom;

public:
    struct iterator {
        iterator() = default;
        iterator(const iterator& o) = default;
        iterator(iterator&& o) = default;
        iterator& operator=(const iterator& o) = default;
        iterator& operator=(iterator&& o) = default;

        using difference_type = base_iterator::difference_type;
        using iterator_category = std::random_access_iterator_tag;
        using value_type = double;
        using reference = double;
        using pointer = void;

        iterator(base_iterator base, const PixelCounter* parent): it(base), parent(parent) {}


        /**
         * This is the only function with non-trivial content of this iterator class. Computes the pixel position based
         * on the precalculated zoom-agnostic data
         */
        value_type operator*() const {
            return *it * parent->zoom + parent->padding +
                   XOURNAL_PADDING_BETWEEN * static_cast<double>(std::distance(parent->b, it)) +
                   .5 * XOURNAL_PADDING_BETWEEN;
        }

        // input iterator
        bool operator==(const iterator& o) const { return it == o.it; }
        bool operator!=(const iterator& o) const { return it != o.it; }
        iterator& operator++() {
            ++it;
            return *this;
        }

        // forward iterator
        iterator operator++(int) {
            auto c = *this;
            this->operator++();
            return c;
        }

        // bidirectional operator
        iterator& operator--() {
            --it;
            return *this;
        }
        iterator operator--(int) {
            auto c = *this;
            this->operator--();
            return c;
        }

        // random access iterator
        iterator& operator+=(difference_type n) {
            it += n;
            return *this;
        }
        iterator operator+(difference_type n) const { return iterator(it + n, parent); }
        friend iterator operator+(iterator::difference_type n, const iterator& self) { return self + n; }
        iterator& operator-=(difference_type n) {
            it -= n;
            return *this;
        }
        iterator operator-(difference_type n) const { return iterator(it - n, parent); }
        difference_type operator-(const iterator& o) const { return it - o.it; }
        value_type operator[](difference_type n) const { return *(*this + n); }
        bool operator<(const iterator& o) const { return it < o.it; }
        bool operator<=(const iterator& o) const { return it <= o.it; }
        bool operator>(const iterator& o) const { return it > o.it; }
        bool operator>=(const iterator& o) const { return it >= o.it; }

    private:
        base_iterator it;
        const PixelCounter* parent;
    };
    iterator begin() const { return iterator(b, this); }
    iterator end() const { return iterator(e, this); }
};

void Layout::forEachEntriesIntersectingRange(
        const Range& rg, std::function<void(size_t, const Range&, xoj::util::Point<int>)> fun) const {
    if (rg.empty()) {
        return;
    }
    xoj_assert(rg.isValid());
    const double zoom = this->view->getZoom();

    std::lock_guard g{pc.m};
    auto verticalPixels = PixelCounter::makeVertical(this->pc, zoom);
    auto horizontalPixels = PixelCounter::makeHorizontal(this->pc, zoom);

    // Use binary search to find the possibly visible slots
    auto xEnd = [&]() {
        // To get an actual "end", take the next one
        auto it = std::upper_bound(horizontalPixels.begin(), horizontalPixels.end(), rg.maxX);
        return it == horizontalPixels.end() ? horizontalPixels.end() : std::next(it);
    }();
    auto xBegin = std::lower_bound(horizontalPixels.begin(), xEnd, rg.minX);

    auto yEnd = [&]() {
        // To get an actual "end", take the next one
        auto it = std::upper_bound(verticalPixels.begin(), verticalPixels.end(), rg.maxY);
        return it == verticalPixels.end() ? verticalPixels.end() : std::next(it);
    }();
    auto yBegin = std::lower_bound(verticalPixels.begin(), yEnd, rg.minY);

    for (auto col = as_unsigned(std::distance(horizontalPixels.begin(), xBegin)),
              endCol = as_unsigned(std::distance(horizontalPixels.begin(), xEnd));
         col != endCol; col++) {
        for (auto row = as_unsigned(std::distance(verticalPixels.begin(), yBegin)),
                  endRow = as_unsigned(std::distance(verticalPixels.begin(), yEnd));
             row != endRow; row++) {
            auto optionalPage = pc.mapper.at({as_unsigned(col), as_unsigned(row)});
            if (optionalPage) {
                auto pos = this->getPixelCoordinatesOfEntryUnsafe(optionalPage.value());
                auto& pageView = this->view->getViewPages()[optionalPage.value()];
                double w = pageView->getWidth();
                double h = pageView->getHeight();
                Range pageRg(pos.x, pos.y, pos.x + w * zoom, pos.y + h * zoom);
                if (auto intersection = pageRg.intersect(rg); !intersection.empty()) {
                    fun(optionalPage.value(), intersection, pos);
                }
            }
        }
    }
}

void Layout::updateVisibility() {
    auto visibleRg = Range(getVisibleRect());
    xoj::util::Point<int> center(round_cast<int>(.5 * (visibleRg.minX + visibleRg.maxX)),
                                 round_cast<int>(.5 * (visibleRg.minY + visibleRg.maxY)));

    // Data to select page based on visibility
    std::optional<size_t> mostPageNr;
    double mostPagePercent = 0;

    std::vector<size_t> visiblePages;
    forEachEntriesIntersectingRange(visibleRg, [&](size_t index, const Range& intersection, xoj::util::Point<int> pos) {
        auto& pageView = this->view->getViewPages()[index];
        pageView->setIsVisible(true);
        visiblePages.emplace_back(index);

        // Set the selected page
        double percent =
                intersection.getWidth() * intersection.getHeight() / (visibleRg.getWidth() * visibleRg.getHeight());

        if (percent > mostPagePercent) {
            mostPageNr = index;
            mostPagePercent = percent;
        }
    });

    std::sort(visiblePages.begin(), visiblePages.end());
    xoj_assert(std::is_sorted(this->previouslyVisiblePages.begin(), this->previouslyVisiblePages.end()));

    auto it = visiblePages.begin();
    for (auto&& s: this->previouslyVisiblePages) {
        xoj_assert(s < this->view->getViewPages().size());
        while (it != visiblePages.end() && *it < s) {
            it++;
        }
        if (it == visiblePages.end() || *it != s) {
            // This page is no longer visible
            this->view->getViewPages()[s]->setIsVisible(false);
        }
    }
    this->previouslyVisiblePages = std::move(visiblePages);
    if (mostPageNr) {
        this->view->getControl()->firePageSelected(*mostPageNr);
    }
}

auto Layout::getVisiblePages() const -> std::vector<size_t> {
    // We make a copy in case previouslyVisiblePages's iterators get invalidated. The vector is typically very small.
    return previouslyVisiblePages;
}

auto Layout::getVisibleRect() -> xoj::util::Rectangle<double> {
    return xoj::util::Rectangle<double>(gtk_adjustment_get_value(scrollHandling->getHorizontal()),
                                        gtk_adjustment_get_value(scrollHandling->getVertical()),
                                        gtk_adjustment_get_page_size(scrollHandling->getHorizontal()),
                                        gtk_adjustment_get_page_size(scrollHandling->getVertical()));
}

void Layout::computePrecalculated() {
    auto len = view->getViewPages().size();
    pc.mapper.configureFromSettings(len, view->getControl()->getSettings());
    auto colCount = pc.mapper.getColumns();
    auto rowCount = pc.mapper.getRows();

    pc.widthCols.assign(colCount, 0);
    pc.heightRows.assign(rowCount, 0);

    // When we add/remove a page, the indices in previouslyVisiblePages are invalidated
    previouslyVisiblePages.clear();

    for (size_t pageIdx{}; pageIdx < len; ++pageIdx) {
        auto const& raster_p = pc.mapper.at(pageIdx);  // auto [c, r] raster = mapper.at();
        auto const& c = raster_p.col;
        auto const& r = raster_p.row;
        auto& v = view->viewPages[pageIdx];
        pc.widthCols[c] = std::max(pc.widthCols[c], v->getWidth());
        pc.heightRows[r] = std::max(pc.heightRows[r], v->getHeight());
        v->setGridCoordinates({strict_cast<int>(c), strict_cast<int>(r)});
        if (v->isVisible()) {
            // The page may no longer be visible after the relayout. That will be handled in updateVisibility() later
            previouslyVisiblePages.emplace_back(pageIdx);
        }
    }

    pc.stretchableHorizontalPixelsAfterColumn.clear();
    pc.stretchableHorizontalPixelsAfterColumn.reserve(colCount);
    pc.stretchableVerticalPixelsAfterRow.clear();
    pc.stretchableVerticalPixelsAfterRow.reserve(rowCount);

    std::partial_sum(pc.widthCols.begin(), pc.widthCols.end(),
                     std::back_inserter(pc.stretchableHorizontalPixelsAfterColumn));
    std::partial_sum(pc.heightRows.begin(), pc.heightRows.end(),
                     std::back_inserter(pc.stretchableVerticalPixelsAfterRow));

    auto* settings = view->getControl()->getSettings();
    MainWindow* win = view->getControl()->getWindow();
    const int topClearance = (win && !win->isFocusMode()) ? StudioDpi::dp(58.0, view->getWidget())
                                                          : StudioDpi::dp(16.0, view->getWidget());
    pc.paddingTop = XOURNAL_PADDING + topClearance;
    pc.paddingBottom = XOURNAL_PADDING;
    if (settings->getUnlimitedScrolling()) {
        pc.paddingTop += round_cast<int>(gtk_adjustment_get_page_size(scrollHandling->getVertical()));
        pc.paddingBottom = pc.paddingTop;
    } else if (settings->getAddVerticalSpace()) {
        pc.paddingTop += settings->getAddVerticalSpaceAmountAbove();
        pc.paddingBottom += settings->getAddVerticalSpaceAmountBelow();
    }

    pc.paddingLeft = XOURNAL_PADDING;
    pc.paddingRight = XOURNAL_PADDING;
    if (settings->getUnlimitedScrolling()) {
        pc.paddingLeft += round_cast<int>(gtk_adjustment_get_page_size(scrollHandling->getHorizontal()));
        pc.paddingRight = pc.paddingLeft;
    } else if (settings->getAddHorizontalSpace()) {
        pc.paddingLeft += settings->getAddHorizontalSpaceAmountLeft();
        pc.paddingRight += settings->getAddHorizontalSpaceAmountRight();
    }

    recomputeCenteringPaddingUnsafe(gtk_widget_get_allocated_width(view->getWidget()),
                                    gtk_widget_get_allocated_height(view->getWidget()));
}

void Layout::recomputeCenteringPaddingUnsafe(int allocWidth, int allocHeight) {
    if (int w = getMinimalPixelWidthUnsafe(); w < allocWidth) {
        // We have more space than needed: add padding to center the content
        pc.horizontalCenteringPadding = (allocWidth - w) / 2;
    } else {
        pc.horizontalCenteringPadding = 0;
    }

    if (int h = getMinimalPixelHeightUnsafe(); h < allocHeight) {
        // We have more space than needed: add padding to center the content
        pc.verticalCenteringPadding = (allocHeight - h) / 2;
    } else {
        pc.verticalCenteringPadding = 0;
    }
}

void Layout::recomputeCenteringPadding(int allocWidth, int allocHeight) {
    if (allocWidth == -1 || allocHeight == -1) {
        allocWidth = round_cast<int>(gtk_adjustment_get_page_size(scrollHandling->getHorizontal()));
        allocHeight = round_cast<int>(gtk_adjustment_get_page_size(scrollHandling->getVertical()));
    }
    std::unique_lock g{pc.m};
    recomputeCenteringPaddingUnsafe(allocWidth, allocHeight);
    auto width = getTotalPixelWidthUnsafe();
    auto height = getTotalPixelHeightUnsafe();
    g.unlock();
    gtk_adjustment_set_upper(scrollHandling->getHorizontal(), width);
    gtk_adjustment_set_upper(scrollHandling->getVertical(), height);
}

void Layout::recalculate() {
    computePrecalculated();
    gtk_adjustment_set_upper(scrollHandling->getHorizontal(), getTotalPixelWidth());
    gtk_adjustment_set_upper(scrollHandling->getVertical(), getTotalPixelHeight());
    gtk_widget_queue_draw(view->getWidget());
}

auto Layout::getFixedPaddingBeforePoint(const xoj::util::Point<double>& ref) const -> xoj::util::Point<int> {
    std::lock_guard g{pc.m};
    auto pos = getGridPositionAtUnsafe(ref);
    int paddingY = strict_cast<int>(pos.row) * XOURNAL_PADDING_BETWEEN + pc.paddingTop;
    int paddingX =
            [&](int col) {
                if (!pc.mapper.isPairedPages()) {
                    // No page pairing or we haven't rendered enough pages in the row for page pairing to have an effect
                    return col * XOURNAL_PADDING_BETWEEN;
                } else {
                    auto columnPadding = XOURNAL_PADDING_BETWEEN + col * XOURNAL_PADDING_BETWEEN;
                    if (col % 2 == 0) {
                        return columnPadding - XOURNAL_ROOM_FOR_SHADOW;
                    } else {
                        return columnPadding + XOURNAL_ROOM_FOR_SHADOW;
                    }
                }
            }(strict_cast<int>(pos.col)) +
            pc.paddingLeft;
    return {paddingX, paddingY};
}

auto Layout::getCenteringPadding() const -> xoj::util::Point<int> {
    std::lock_guard g{pc.m};
    return {pc.horizontalCenteringPadding, pc.verticalCenteringPadding};
}

void Layout::scrollRelative(double x, double y) {
    scrollAbs(gtk_adjustment_get_value(scrollHandling->getHorizontal()) + x,
              gtk_adjustment_get_value(scrollHandling->getVertical()) + y);
}

void Layout::scrollAbs(double x, double y) {
    if (this->view->getControl()->getSettings()->isPresentationMode()) {
        return;
    }

    // We delay the update to avoid calling updateVisibility() twice
    this->delayUpdate = DelayStatus::DELAY;
    gtk_adjustment_set_value(scrollHandling->getHorizontal(), x);
    gtk_adjustment_set_value(scrollHandling->getVertical(), y);
    if (delayUpdate == DelayStatus::MUST_RUN_AFTER) {
        // At least one of the two values really was changed. Update
        afterMove(this, this->view->getWidget());
    }
    this->delayUpdate = DelayStatus::NO_DELAY;
}

void Layout::cancelSmoothScroll() {
    if (this->scrollAnimTickId != 0) {
        GtkWidget* w = this->view ? this->view->getWidget() : nullptr;
        if (w && GTK_IS_WIDGET(w) && !gtk_widget_in_destruction(w)) {
            gtk_widget_remove_tick_callback(w, this->scrollAnimTickId);
        }
        this->scrollAnimTickId = 0;
    }
    this->wheelGlideActive = false;
}

gboolean Layout::onSmoothScrollTick(GtkWidget*, GdkFrameClock*, gpointer userData) {
    auto* self = static_cast<Layout*>(userData);
    const gint64 elapsed = g_get_monotonic_time() - self->scrollAnimStartUs;
    const double t =
            std::clamp(static_cast<double>(elapsed) / static_cast<double>(self->scrollAnimDurationUs), 0.0, 1.0);
    const double inv = 1.0 - t;
    const double ease = 1.0 - inv * inv * inv;

    const double nx = self->scrollAnimFromX + (self->scrollAnimToX - self->scrollAnimFromX) * ease;
    const double ny = self->scrollAnimFromY + (self->scrollAnimToY - self->scrollAnimFromY) * ease;
    self->scrollAbs(nx, ny);

    if (t >= 1.0) {
        self->scrollAnimTickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void Layout::smoothScrollAbs(double targetX, double targetY, int durationMs) {
    if (this->view->getControl()->getSettings()->isPresentationMode()) {
        return;
    }
    GtkWidget* widget = this->view->getWidget();
    if (!widget || !gtk_widget_get_realized(widget)) {
        scrollAbs(targetX, targetY);
        return;
    }

    GtkAdjustment* hadj = scrollHandling->getHorizontal();
    GtkAdjustment* vadj = scrollHandling->getVertical();
    const double maxX = std::max(0.0, gtk_adjustment_get_upper(hadj) - gtk_adjustment_get_page_size(hadj));
    const double maxY = std::max(0.0, gtk_adjustment_get_upper(vadj) - gtk_adjustment_get_page_size(vadj));
    targetX = std::clamp(targetX, 0.0, maxX);
    targetY = std::clamp(targetY, 0.0, maxY);

    double fromX = gtk_adjustment_get_value(hadj);
    double fromY = gtk_adjustment_get_value(vadj);
    const double pageH = std::max(200.0, gtk_adjustment_get_page_size(vadj));
    const double distY = std::abs(targetY - fromY);

    if (distY < 2.0 && std::abs(targetX - fromX) < 2.0) {
        scrollAbs(targetX, targetY);
        return;
    }

    cancelSmoothScroll();

    // Long jump (>3 viewports): teleport close then glide in softly to avoid thrashing PDF caches
    if (distY > pageH * 3.0) {
        const double dir = (targetY > fromY) ? -1.0 : 1.0;
        fromY = std::clamp(targetY + dir * pageH * 0.6, 0.0, maxY);
        fromX = targetX;
        scrollAbs(fromX, fromY);
        durationMs = 180;
    }

    this->scrollAnimFromX = fromX;
    this->scrollAnimFromY = fromY;
    this->scrollAnimToX = targetX;
    this->scrollAnimToY = targetY;
    this->scrollAnimDurationUs = static_cast<gint64>(std::max(durationMs, 16)) * 1000;
    this->scrollAnimStartUs = g_get_monotonic_time();
    this->scrollAnimTickId = gtk_widget_add_tick_callback(widget, onSmoothScrollTick, this, nullptr);
}

void Layout::ensureRectIsVisible(int x, int y, int width, int height) {
    // We delay the update to avoid calling updateVisibility() twice
    this->delayUpdate = DelayStatus::DELAY;
    gtk_adjustment_clamp_page(scrollHandling->getHorizontal(), x - 5, x + width + 10);
    gtk_adjustment_clamp_page(scrollHandling->getVertical(), y - 5, y + height + 10);
    if (delayUpdate == DelayStatus::MUST_RUN_AFTER) {
        // At least one of the two values really was changed. Update
        afterMove(this, this->view->getWidget());
    }
    this->delayUpdate = DelayStatus::NO_DELAY;
}

auto Layout::getGridPositionAtUnsafe(const xoj::util::Point<double>& p) const -> GridPosition {
    // We do a binary search to find the grid position
    double zoom = this->view->getZoom();
    auto verticalPixels = PixelCounter::makeVertical(this->pc, zoom);
    auto rit = std::lower_bound(verticalPixels.begin(), verticalPixels.end(), p.y);
    auto const foundRow = strict_cast<size_t>(std::distance(verticalPixels.begin(), rit));

    auto horizontalPixels = PixelCounter::makeHorizontal(this->pc, zoom);
    auto cit = std::lower_bound(horizontalPixels.begin(), horizontalPixels.end(), p.x);
    auto const foundCol = strict_cast<size_t>(std::distance(horizontalPixels.begin(), cit));
    return GridPosition{foundCol, foundRow};
}

auto Layout::getPageViewAt(int x, int y) const -> XojPageView* {
    auto optionalPage = [&]() {
        std::lock_guard g{pc.m};
        return pc.mapper.at(getGridPositionAtUnsafe(xoj::util::Point<double>(x, y)));
    }();

    if (optionalPage && this->view->getViewPages()[*optionalPage]->containsPoint(x, y, false)) {
        return this->view->getViewPages()[*optionalPage].get();
    }

    return nullptr;
}

auto Layout::getPageWithRelativePosition(size_t referencePageNumber, int columnOffset, int rowOffset) const
        -> std::optional<size_t> {
    auto pos = pc.mapper.at(referencePageNumber);
    return pc.mapper.at({as_unsigned(as_signed(pos.col) + columnOffset), as_unsigned(as_signed(pos.row) + rowOffset)});
}

auto Layout::getTotalPixelHeight() const -> int {
    std::lock_guard g{pc.m};
    return getTotalPixelHeightUnsafe();
}

auto Layout::getTotalPixelHeightUnsafe() const -> int {
    return getMinimalPixelHeightUnsafe() + 2 * pc.verticalCenteringPadding;
}

auto Layout::getMinimalPixelHeight() const -> int {
    std::lock_guard g{pc.m};
    return getMinimalPixelHeightUnsafe();
}

auto Layout::getMinimalPixelHeightUnsafe() const -> int {
    auto rowCount = pc.mapper.getRows();
    return pc.paddingTop + pc.paddingBottom + strict_cast<int>(rowCount - 1) * XOURNAL_PADDING_BETWEEN +
           ceil_cast<int>(pc.stretchableVerticalPixelsAfterRow.back() * view->getZoom());
}

auto Layout::getTotalPixelWidth() const -> int {
    std::lock_guard g{pc.m};
    return getTotalPixelWidthUnsafe();
}

auto Layout::getTotalPixelWidthUnsafe() const -> int {
    return getMinimalPixelWidthUnsafe() + 2 * pc.horizontalCenteringPadding;
}

auto Layout::getMinimalPixelWidth() const -> int {
    std::lock_guard g{pc.m};
    return getMinimalPixelWidthUnsafe();
}

auto Layout::getMinimalPixelWidthUnsafe() const -> int {
    auto colCount = pc.mapper.getColumns();
    return pc.paddingLeft + pc.paddingRight + strict_cast<int>(colCount - 1) * XOURNAL_PADDING_BETWEEN +
           ceil_cast<int>(pc.stretchableHorizontalPixelsAfterColumn.back() * view->getZoom());
}

auto Layout::getPixelCoordinatesOfEntry(xoj::util::Point<int> gridCoords) const -> xoj::util::Point<int> {
    std::lock_guard g{pc.m};
    return getPixelCoordinatesOfEntryUnsafe(gridCoords);
}

auto Layout::getPixelCoordinatesOfEntry(size_t n) const -> xoj::util::Point<int> {
    std::lock_guard g{pc.m};
    return getPixelCoordinatesOfEntryUnsafe(n);
}

static xoj::util::Point<int> getPixelCoords(const Layout::PreCalculated& pc, const GridPosition& pos, XojPageView& pv) {
    double zoom = pv.getZoom();
    int y = floor_cast<int>(((pos.row == 0 ? 0. : pc.stretchableVerticalPixelsAfterRow[pos.row - 1]) +
                             .5 * (pc.heightRows[pos.row] - pv.getHeight())) *
                            zoom) +
            strict_cast<int>(pos.row) * XOURNAL_PADDING_BETWEEN + pc.paddingTop + pc.verticalCenteringPadding;

    // In paired two-column mode, horizontally center a lone page (e.g., cover page with offset=1 or odd final page)
    if (pc.mapper.isPairedPages() && pc.widthCols.size() == 2) {
        const size_t partnerCol = (pos.col == 0) ? 1UL : 0UL;
        if (!pc.mapper.at({partnerCol, pos.row}).has_value()) {
            const double totalRowSpan =
                    pc.stretchableHorizontalPixelsAfterColumn.back() * zoom + XOURNAL_PADDING_BETWEEN;
            const double pageDispW = pv.getWidth() * zoom;
            const int centeredX = pc.paddingLeft + pc.horizontalCenteringPadding +
                                  floor_cast<int>(0.5 * (totalRowSpan - pageDispW));
            return {centeredX, y};
        }
    }

    int x = floor_cast<int>(((pos.col == 0 ? 0. : pc.stretchableHorizontalPixelsAfterColumn[pos.col - 1]) +
                             .5 * (pc.widthCols[pos.col] - pv.getWidth())) *
                            zoom) +
            strict_cast<int>(pos.col) * XOURNAL_PADDING_BETWEEN + pc.paddingLeft + pc.horizontalCenteringPadding;
    return {x, y};
}

auto Layout::getPixelCoordinatesOfEntryUnsafe(xoj::util::Point<int> gridCoords) const -> xoj::util::Point<int> {
    GridPosition pos{size_t(gridCoords.x), size_t(gridCoords.y)};

    auto optionalPage = pc.mapper.at(pos);

    if (optionalPage) {
        return getPixelCoords(this->pc, pos, *this->view->getViewPages()[*optionalPage]);
    } else {
        return {0, 0};
    }
}

auto Layout::getPixelCoordinatesOfEntryUnsafe(size_t n) const -> xoj::util::Point<int> {
    return getPixelCoords(this->pc, pc.mapper.at(n), *this->view->getViewPages()[n]);
}
