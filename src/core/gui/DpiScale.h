#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <gdk/gdk.h>
#include <gtk/gtk.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <gdk/gdkwin32.h>
#include <windows.h>
#ifdef DELETE
#undef DELETE
#endif
#ifdef ERROR
#undef ERROR
#endif
#endif

namespace StudioDpi {

inline double queryWin32MonitorDpi(GtkWidget* widget) {
#ifdef _WIN32
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);

    static GetDpiForWindowFn pGetDpiForWindow = []() -> GetDpiForWindowFn {
        if (HMODULE u = GetModuleHandleW(L"user32.dll")) {
            return reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(u, "GetDpiForWindow"));
        }
        return nullptr;
    }();

    static GetDpiForMonitorFn pGetDpiForMonitor = []() -> GetDpiForMonitorFn {
        HMODULE shcore = GetModuleHandleW(L"shcore.dll");
        if (!shcore) {
            shcore = LoadLibraryW(L"shcore.dll");
        }
        if (shcore) {
            return reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor"));
        }
        return nullptr;
    }();

    if (widget && gtk_widget_get_realized(widget) && pGetDpiForWindow) {
        GdkWindow* gdkWin = gtk_widget_get_window(widget);
        if (gdkWin && GDK_IS_WIN32_WINDOW(gdkWin)) {
            if (HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin)) {
                const UINT winDpi = pGetDpiForWindow(hwnd);
                if (winDpi >= 72 && winDpi <= 384) {
                    return static_cast<double>(winDpi);
                }
            }
        }
    }

    if (pGetDpiForMonitor) {
        HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        UINT dx = 96;
        UINT dy = 96;
        if (mon && SUCCEEDED(pGetDpiForMonitor(mon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx >= 72 && dx <= 384) {
            return static_cast<double>(dx);
        }
    }

    if (HDC dc = GetDC(nullptr)) {
        const int lx = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(nullptr, dc);
        if (lx >= 72 && lx <= 384) {
            return static_cast<double>(lx);
        }
    }
#else
    (void)widget;
#endif
    return 0.0;
}

inline double getMonitorEffectiveDpi(GtkWidget* widget = nullptr) {
    if (const char* envDpi = std::getenv("XOPP_TEST_DPI"); envDpi && *envDpi) {
        const double v = std::atof(envDpi);
        if (v >= 72.0 && v <= 384.0) {
            return v;
        }
    }
    if (const double winDpi = queryWin32MonitorDpi(widget); winDpi > 0.0) {
        return winDpi;
    }
    if (GdkScreen* screen = gdk_screen_get_default()) {
        const double res = gdk_screen_get_resolution(screen);
        if (res >= 72.0 && res <= 384.0) {
            return res;
        }
    }
    return 96.0;
}

/// Returns UI scale relative to 96 DPI (1.00 = 100%, 1.25 = 125%, 1.50 = 150%, 1.75 = 175%, 2.00 = 200%, 2.50 = 250%).
/// Automatically divides by GTK's own integer scale factor to avoid double-scaling.
inline double getUiDpiScale(GtkWidget* widget = nullptr) {
    const int gdkScale = widget ? std::max(1, gtk_widget_get_scale_factor(widget)) : 1;
    const double rawScale = (getMonitorEffectiveDpi(widget) / 96.0) / static_cast<double>(gdkScale);
    return std::clamp(rawScale, 0.85, 3.50);
}

inline double dpf(double base96Px, GtkWidget* widget = nullptr) { return base96Px * getUiDpiScale(widget); }

inline int dp(double base96Px, GtkWidget* widget = nullptr) {
    return static_cast<int>(std::lround(base96Px * getUiDpiScale(widget)));
}

}  // namespace StudioDpi
