#include "MainWindow.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <regex>
#include <shared_mutex>

#include <gdk-pixbuf/gdk-pixbuf.h>  // for gdk_pixbuf_new_fr...
#include <gdk/gdk.h>                // for gdk_screen_get_de...
#include <gio/gio.h>                // for g_cancellable_is_...
#include <gtk/gtkcssprovider.h>     // for gtk_css_provider_...

#include "control/AudioController.h"                    // for AudioController
#include "control/Control.h"                            // for Control
#include "control/DeviceListHelper.h"                   // for getSourceMapping
#include "control/NavigationHistory.h"
#include "control/PdfCache.h"
#include "control/tools/StrokeStabilizerEnum.h"
#include "control/RecentManager.h"                      // for RecentManager
#include "control/ScrollHandler.h"                      // for ScrollHandler
#include "control/actions/ActionDatabase.h"             // for ActionDatabase
#include "control/jobs/XournalScheduler.h"              // for XournalScheduler
#include "control/layer/LayerController.h"              // for LayerController
#include "control/settings/Settings.h"                  // for Settings
#include "control/settings/SettingsEnums.h"             // for SCROLLBAR_HIDE_HO...
#include "control/ToolHandler.h"                        // for ToolHandler
#include "control/zoom/ZoomControl.h"                   // for ZoomControl
#include "gui/DpiScale.h"
#include "gui/FloatingHud.h"                            // for FloatingHud
#include "gui/FloatingToolbox.h"                        // for FloatingToolbox
#include "gui/GladeGui.h"                               // for GladeGui
#include "gui/ModernToolbarAnimator.h"                  // for ModernToolbarAnimator
#include "gui/PageView.h"                               // for XojPageView
#include "gui/PdfFloatingToolbox.h"                     // for PdfFloatingToolbox
#include "gui/SearchBar.h"                              // for SearchBar
#include "gui/StatusBar.h"                              // for StatusBar
#include "gui/translate/AcademicTranslatePopover.h"
#include "translate/LocalAcademicStore.h"
#include "translate/Win32DpapiSecret.h"
#include "view/DocumentView.h"
#include "gui/dialog/ModernDialogStyler.h"              // for ModernDialogStyler
#include "gui/dialog/XojOpenDlg.h"                      // for XojOpenDlg
#include "gui/toolbarMenubar/ToolButton.h"              // for ToolButton
#include "gui/inputdevices/InputEvents.h"               // for INPUT_DEVICE_TOUC...
#include "gui/menus/menubar/Menubar.h"                  // for Menubar
#include "gui/menus/menubar/ToolbarSelectionSubmenu.h"  // for ToolbarSelectionSubmenu
#include "gui/scroll/ScrollHandling.h"                  // for ScrollHandling
#include "gui/sidebar/Sidebar.h"                        // for Sidebar
#include "gui/sidebar/previews/page/PageGridOverview.h"
#include "gui/toolbarMenubar/ToolMenuHandler.h"         // for ToolMenuHandler
#include "gui/toolbarMenubar/model/ToolbarData.h"       // for ToolbarData
#include "gui/toolbarMenubar/model/ToolbarModel.h"      // for ToolbarModel
#include "gui/widgets/SpinPageAdapter.h"                // for SpinPageAdapter
#include "gui/widgets/XournalWidget.h"                  // for gtk_xournal_get_l...
#include "model/Document.h"                             // for Document
#include "model/Image.h"                                // for Image
#include "model/Stroke.h"                               // for Stroke, StrokeTool
#include "model/StrokeStyle.h"                          // for StrokeStyle
#include "undo/LayerPropertyUndoAction.h"               // for ImageOpacityUndoAction
#include "undo/UndoAction.h"                            // for UndoActionPtr
#include "undo/UndoRedoHandler.h"                       // for UndoRedoHandler
#include "util/GListView.h"                             // for GListView, GListV...
#include "util/GtkUtil.h"                               // for getWidgetDPI
#include "util/PathUtil.h"                              // for getConfigFile
#include "util/StringUtils.h"                           // for char_cast
#include "util/Util.h"                                  // for execInUiThread, npos
#include "util/XojMsgBox.h"                             // for XojMsgBox
#include "util/glib_casts.h"                            // for wrap_for_once_v
#include "util/gtk4_helper.h"                           // for gtk_widget_get_width
#include "util/i18n.h"                                  // for FS, _F
#include "util/raii/CStringWrapper.h"                   // for OwnedCString

#include "GladeSearchpath.h"     // for GladeSearchpath
#include "ToolbarDefinitions.h"  // for TOOLBAR_DEFINITIO...
#include "XournalView.h"         // for XournalView
#include "XournalppCursor.h"     // for XournalppCursor
#include "config-dev.h"          // for TOOLBAR_CONFIG
#include "filesystem.h"          // for path, exists

#ifdef __APPLE__
// the following header file contains a definition of struct Point that conflicts with model/Point.h
#define Point Point_CF
#include <CoreFoundation/CoreFoundation.h>
#undef Point
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <cstring>
#include <gdk/gdkwin32.h>
#include <imm.h>
#include <unordered_map>
#include <windowsx.h>
#ifdef DELETE
#undef DELETE
#endif
#ifdef ERROR
#undef ERROR
#endif
#endif

using std::string;


namespace {
#ifdef _WIN32
LPARAM stripWin32ImeCompositionWindowFlag(LPARAM lParam) {
    return lParam & ~static_cast<LPARAM>(ISC_SHOWUICOMPOSITIONWINDOW);
}

struct Win32SubclassEntry {
    WNDPROC origProc = nullptr;
    MainWindow* win = nullptr;
};

static std::unordered_map<HWND, Win32SubclassEntry> g_win32Subclasses;

HMODULE getDwmapiModule() {
    HMODULE dwmapi = GetModuleHandleW(L"dwmapi.dll");
    if (!dwmapi) {
        dwmapi = LoadLibraryW(L"dwmapi.dll");
    }
    return dwmapi;
}

void applyWin32CornerPref(HWND hwnd, DWORD roundPref) {
    HMODULE dwmapi = getDwmapiModule();
    if (!dwmapi) {
        return;
    }
    using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    auto setAttr = reinterpret_cast<DwmSetWindowAttributeFn>(GetProcAddress(dwmapi, "DwmSetWindowAttribute"));
    if (setAttr) {
        // 33 = DWMWA_WINDOW_CORNER_PREFERENCE: 1 = DWMWCP_DONOTROUND, 2 = DWMWCP_ROUND
        setAttr(hwnd, 33, &roundPref, sizeof(roundPref));
        // 34 = DWMWA_BORDER_COLOR: 0xFFFFFFFE = DWMWA_COLOR_NONE (eliminates Win11 top 1px border hairline)
        const DWORD borderColor = (roundPref == 1) ? 0xFFFFFFFEU : 0xFFFFFFFFU;
        setAttr(hwnd, 34, &borderColor, sizeof(borderColor));
    }
}

void cairoRoundRect(cairo_t* cr, double x, double y, double w, double h, double r) {
    const double rad = std::min(r, std::min(w, h) * 0.5);
    if (rad <= 0.01) {
        cairo_rectangle(cr, x, y, w, h);
        return;
    }
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rad, y + rad, rad, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - rad, y + h - rad, rad, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + rad, y + h - rad, rad, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + rad, y + rad, rad, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

void presentCairoSurfaceToLayeredHwnd(HWND hwnd, cairo_surface_t* surf, int x, int y, BYTE alpha = 255) {
    if (!hwnd || !surf || cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        return;
    }
    cairo_surface_flush(surf);
    const int w = cairo_image_surface_get_width(surf);
    const int h = cairo_image_surface_get_height(surf);
    const int stride = cairo_image_surface_get_stride(surf);
    const unsigned char* srcData = cairo_image_surface_get_data(surf);
    if (w <= 0 || h <= 0 || !srcData) {
        return;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;  // top-down DIB matches Cairo ARGB32 byte layout on little-endian
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    HBITMAP bmp = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp && bits) {
        const size_t rowBytes = static_cast<size_t>(w) * 4;
        for (int row = 0; row < h; ++row) {
            std::memcpy(static_cast<unsigned char*>(bits) + static_cast<size_t>(row) * rowBytes,
                        srcData + static_cast<size_t>(row) * static_cast<size_t>(stride), rowBytes);
        }
        HGDIOBJ oldObj = SelectObject(memDc, bmp);
        POINT ptDst{x, y};
        SIZE sz{w, h};
        POINT ptSrc{0, 0};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA};
        UpdateLayeredWindow(hwnd, screenDc, &ptDst, &sz, memDc, &ptSrc, 0, &blend, ULW_ALPHA);
        SelectObject(memDc, oldObj);
    }
    if (bmp) {
        DeleteObject(bmp);
    }
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
}

cairo_surface_t* captureWindowToCairoSurface(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) {
        return nullptr;
    }
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) {
        return nullptr;
    }
    const int w = std::max(1L, rc.right - rc.left);
    const int h = std::max(1L, rc.bottom - rc.top);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    HBITMAP bmp = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    cairo_surface_t* surf = nullptr;
    if (bmp && bits) {
        HGDIOBJ oldObj = SelectObject(memDc, bmp);
        BOOL ok = PrintWindow(hwnd, memDc, 2 /* PW_RENDERFULLCONTENT */);
        if (!ok) {
            ok = BitBlt(memDc, 0, 0, w, h, screenDc, rc.left, rc.top, SRCCOPY | CAPTUREBLT);
        }
        GdiFlush();
        SelectObject(memDc, oldObj);
        if (ok) {
            surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
            if (cairo_surface_status(surf) == CAIRO_STATUS_SUCCESS) {
                unsigned char* dst = cairo_image_surface_get_data(surf);
                const int dstStride = cairo_image_surface_get_stride(surf);
                const size_t rowBytes = static_cast<size_t>(w) * 4;
                for (int y = 0; y < h; ++y) {
                    unsigned char* dstRow = dst + static_cast<size_t>(y) * static_cast<size_t>(dstStride);
                    std::memcpy(dstRow, static_cast<const unsigned char*>(bits) + static_cast<size_t>(y) * rowBytes,
                                rowBytes);
                    for (int x = 0; x < w; ++x) {
                        dstRow[x * 4 + 3] = 255;  // Force opaque snapshot to prevent washed-out ghosts
                    }
                }
                cairo_surface_mark_dirty(surf);
            } else {
                cairo_surface_destroy(surf);
                surf = nullptr;
            }
        }
    }
    if (bmp) {
        DeleteObject(bmp);
    }
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
    return surf;
}

RECT lerpRect(const RECT& a, const RECT& b, double t) {
    RECT out{};
    out.left = static_cast<LONG>(std::lround(a.left + (b.left - a.left) * t));
    out.top = static_cast<LONG>(std::lround(a.top + (b.top - a.top) * t));
    out.right = static_cast<LONG>(std::lround(a.right + (b.right - a.right) * t));
    out.bottom = static_cast<LONG>(std::lround(a.bottom + (b.bottom - a.bottom) * t));
    return out;
}

bool rectsNearEqual(const RECT& a, const RECT& b, int tol = 1) {
    return std::abs(a.left - b.left) <= tol && std::abs(a.top - b.top) <= tol &&
           std::abs(a.right - b.right) <= tol && std::abs(a.bottom - b.bottom) <= tol;
}

bool rectMostlyContains(const RECT& outer, const RECT& inner, int tol = 6) {
    return outer.left <= inner.left + tol && outer.top <= inner.top + tol &&
           outer.right >= inner.right - tol && outer.bottom >= inner.bottom - tol;
}

MainWindow::Win32SnapZone computeSnapZoneForCursor(POINT pt, RECT& outTargetRect) {
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        return MainWindow::Win32SnapZone::None;
    }
    const RECT wa = mi.rcWork;
    const int W = wa.right - wa.left;
    const int H = wa.bottom - wa.top;
    const int halfW = W / 2;
    const int halfH = H / 2;

    if (pt.x <= wa.left + 20 && pt.y <= wa.top + 48) {
        outTargetRect = RECT{wa.left, wa.top, wa.left + halfW, wa.top + halfH};
        return MainWindow::Win32SnapZone::TopLeft;
    }
    if (pt.x <= wa.left + 20 && pt.y >= wa.bottom - 48) {
        outTargetRect = RECT{wa.left, wa.top + halfH, wa.left + halfW, wa.bottom};
        return MainWindow::Win32SnapZone::BottomLeft;
    }
    if (pt.x >= wa.right - 20 && pt.y <= wa.top + 48) {
        outTargetRect = RECT{wa.left + halfW, wa.top, wa.right, wa.top + halfH};
        return MainWindow::Win32SnapZone::TopRight;
    }
    if (pt.x >= wa.right - 20 && pt.y >= wa.bottom - 48) {
        outTargetRect = RECT{wa.left + halfW, wa.top + halfH, wa.right, wa.bottom};
        return MainWindow::Win32SnapZone::BottomRight;
    }
    if (pt.y <= wa.top + 10) {
        outTargetRect = wa;
        return MainWindow::Win32SnapZone::Maximize;
    }
    if (pt.x <= wa.left + 14) {
        outTargetRect = RECT{wa.left, wa.top, wa.left + halfW, wa.bottom};
        return MainWindow::Win32SnapZone::Left;
    }
    if (pt.x >= wa.right - 14) {
        outTargetRect = RECT{wa.left + halfW, wa.top, wa.right, wa.bottom};
        return MainWindow::Win32SnapZone::Right;
    }
    return MainWindow::Win32SnapZone::None;
}

// ============================================================================
// Frosted-glass rounded Snap Preview Overlay (130ms cubic ease-out morph)
// ============================================================================
struct SnapPreviewState {
    HWND hwnd = nullptr;
    RECT fromRect{};
    RECT curRect{};
    RECT targetRect{};
    DWORD startTick = 0;
    DWORD durationMs = 130;
    bool dark = false;
    bool animating = false;
    bool visible = false;
};

static std::unordered_map<HWND, SnapPreviewState*> g_snapPreviews;

void renderSnapPreview(SnapPreviewState* st, const RECT& target, double opacityScale) {
    if (!st || !st->hwnd) {
        return;
    }
    const int w = std::max(32L, target.right - target.left);
    const int h = std::max(32L, target.bottom - target.top);
    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return;
    }
    cairo_t* cr = cairo_create(surf);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    const double pad = 10.0;
    const double cw = std::max(10.0, w - pad * 2.0);
    const double ch = std::max(10.0, h - pad * 2.0);
    const double rad = 12.0;

    // Soft outer ambient shadow rings
    for (int i = 5; i >= 1; --i) {
        const double sp = i * 1.4;
        const double a = (st->dark ? 0.045 : 0.025) * (6 - i) / 5.0 * opacityScale;
        cairoRoundRect(cr, pad - sp, pad - sp + 1.5, cw + sp * 2.0, ch + sp * 2.0, rad + sp);
        cairo_set_source_rgba(cr, 0.05, 0.09, 0.16, a);
        cairo_fill(cr);
    }

    // Translucent frosted glass fill
    cairoRoundRect(cr, pad, pad, cw, ch, rad);
    if (st->dark) {
        cairo_set_source_rgba(cr, 0.094, 0.118, 0.165, 0.44 * opacityScale);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.478, 0.655, 1.0, 0.11 * opacityScale);
        cairo_fill_preserve(cr);
        cairo_set_line_width(cr, 1.5);
        cairo_set_source_rgba(cr, 0.478, 0.655, 1.0, 0.68 * opacityScale);
        cairo_stroke(cr);

        // Subtle inner glass highlight hairline
        cairoRoundRect(cr, pad + 1.5, pad + 1.5, std::max(4.0, cw - 3.0), std::max(4.0, ch - 3.0), rad - 1.5);
        cairo_set_line_width(cr, 1.0);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.15 * opacityScale);
        cairo_stroke(cr);
    } else {
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.42 * opacityScale);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.161, 0.373, 0.812, 0.08 * opacityScale);
        cairo_fill_preserve(cr);
        cairo_set_line_width(cr, 1.5);
        cairo_set_source_rgba(cr, 0.161, 0.373, 0.812, 0.56 * opacityScale);
        cairo_stroke(cr);

        // Subtle inner crisp white edge
        cairoRoundRect(cr, pad + 1.5, pad + 1.5, std::max(4.0, cw - 3.0), std::max(4.0, ch - 3.0), rad - 1.5);
        cairo_set_line_width(cr, 1.0);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.78 * opacityScale);
        cairo_stroke(cr);
    }

    cairo_destroy(cr);
    presentCairoSurfaceToLayeredHwnd(st->hwnd, surf, target.left, target.top, 255);
    cairo_surface_destroy(surf);
}

LRESULT CALLBACK snapPreviewWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_TIMER && wParam == 1) {
        auto it = g_snapPreviews.find(hwnd);
        if (it == g_snapPreviews.end()) {
            KillTimer(hwnd, 1);
            return 0;
        }
        SnapPreviewState* st = it->second;
        const DWORD elapsed = GetTickCount() - st->startTick;
        const double t = st->durationMs == 0 ? 1.0 : std::clamp(static_cast<double>(elapsed) / st->durationMs, 0.0, 1.0);
        const double inv = 1.0 - t;
        const double ease = 1.0 - inv * inv * inv;
        st->curRect = lerpRect(st->fromRect, st->targetRect, ease);
        renderSnapPreview(st, st->curRect, 0.35 + 0.65 * ease);
        if (t >= 1.0) {
            st->animating = false;
            st->curRect = st->targetRect;
            KillTimer(hwnd, 1);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

SnapPreviewState* ensureSnapPreviewState(void*& slot) {
    if (slot) {
        return static_cast<SnapPreviewState*>(slot);
    }
    static bool classRegistered = false;
    static const wchar_t* CLASS_NAME = L"XournalppSnapPreviewOverlay";
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = snapPreviewWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = CLASS_NAME;
        RegisterClassExW(&wc);
        classRegistered = true;
    }
    HWND pw = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
            CLASS_NAME, L"", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!pw) {
        return nullptr;
    }
    auto* st = new SnapPreviewState{};
    st->hwnd = pw;
    g_snapPreviews[pw] = st;
    slot = st;
    return st;
}

void showOrAnimateSnapPreview(void*& slot, const RECT& rawTarget, bool dark, bool reduceMotion, HWND ownerBelow = nullptr) {
    SnapPreviewState* st = ensureSnapPreviewState(slot);
    if (!st) {
        return;
    }
    const int margin = 2;
    RECT target{rawTarget.left - margin, rawTarget.top - margin, rawTarget.right + margin, rawTarget.bottom + margin};
    if (st->visible && rectsNearEqual(st->targetRect, target, 2) && st->dark == dark) {
        return;
    }
    st->dark = dark;
    st->targetRect = target;
    if (st->visible) {
        st->fromRect = st->curRect;
    } else {
        const int cx = (target.left + target.right) / 2;
        const int cy = (target.top + target.bottom) / 2;
        const int hw = std::max(40L, (target.right - target.left) * 42 / 100);
        const int hh = std::max(40L, (target.bottom - target.top) * 42 / 100);
        st->fromRect = RECT{cx - hw, cy - hh, cx + hw, cy + hh};
    }
    st->visible = true;
    // Place preview just below the snap flyout if visible, otherwise topmost
    SetWindowPos(st->hwnd, ownerBelow ? ownerBelow : HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (reduceMotion) {
        KillTimer(st->hwnd, 1);
        st->animating = false;
        st->curRect = target;
        renderSnapPreview(st, target, 1.0);
        return;
    }
    st->durationMs = 130;
    st->startTick = GetTickCount();
    st->animating = true;
    renderSnapPreview(st, st->fromRect, 0.35);
    SetTimer(st->hwnd, 1, 8, nullptr);
}

void hideSnapPreviewState(void*& slot) {
    if (!slot) {
        return;
    }
    auto* st = static_cast<SnapPreviewState*>(slot);
    KillTimer(st->hwnd, 1);
    st->animating = false;
    st->visible = false;
    ShowWindow(st->hwnd, SW_HIDE);
}

void destroySnapPreviewState(void*& slot) {
    if (!slot) {
        return;
    }
    auto* st = static_cast<SnapPreviewState*>(slot);
    KillTimer(st->hwnd, 1);
    g_snapPreviews.erase(st->hwnd);
    DestroyWindow(st->hwnd);
    delete st;
    slot = nullptr;
}

// ============================================================================
// Windows 11-style 4-Group (11-Cell) Snap Layout Flyout & Top Snap Bar
// ============================================================================
struct SnapLayoutCellSpec {
    int group;
    double fx;
    double fy;
    double fw;
    double fh;
    MainWindow::Win32SnapZone zone;
};

static const SnapLayoutCellSpec kSnapLayoutCells[11] = {
        // Group 0: 50 | 50
        {0, 0.0, 0.0, 0.5, 1.0, MainWindow::Win32SnapZone::Left},
        {0, 0.5, 0.0, 0.5, 1.0, MainWindow::Win32SnapZone::Right},
        // Group 1: 65 | 35
        {1, 0.0, 0.0, 0.65, 1.0, MainWindow::Win32SnapZone::Custom},
        {1, 0.65, 0.0, 0.35, 1.0, MainWindow::Win32SnapZone::Custom},
        // Group 2: 50 | top-right + bottom-right
        {2, 0.0, 0.0, 0.5, 1.0, MainWindow::Win32SnapZone::Left},
        {2, 0.5, 0.0, 0.5, 0.5, MainWindow::Win32SnapZone::TopRight},
        {2, 0.5, 0.5, 0.5, 0.5, MainWindow::Win32SnapZone::BottomRight},
        // Group 3: 2x2 quadrants
        {3, 0.0, 0.0, 0.5, 0.5, MainWindow::Win32SnapZone::TopLeft},
        {3, 0.5, 0.0, 0.5, 0.5, MainWindow::Win32SnapZone::TopRight},
        {3, 0.0, 0.5, 0.5, 0.5, MainWindow::Win32SnapZone::BottomLeft},
        {3, 0.5, 0.5, 0.5, 0.5, MainWindow::Win32SnapZone::BottomRight},
};

struct SnapFlyoutState {
    enum class Mode { Hidden, TopPill, TopExpanded, HoverMaxExpanded };
    HWND hwnd = nullptr;
    HWND ownerHwnd = nullptr;
    MainWindow* win = nullptr;
    Mode mode = Mode::Hidden;
    HMONITOR monitor = nullptr;
    bool dark = false;
    int hoverIndex = -1;
    DWORD outsideSinceTick = 0;
    bool trackingLeave = false;
    RECT btnScreenRect{};
    int flyoutX = 0;
    int flyoutY = 0;
    int flyoutW = 0;
    int flyoutH = 0;
};

static std::unordered_map<HWND, SnapFlyoutState*> g_snapFlyouts;
constexpr UINT_PTR IDT_FLYOUT_WATCHDOG = 2;

RECT computeCellRectInFlyout(const SnapFlyoutState*, int idx) {
    const int shadowPad = 12;
    const int innerPadX = 15;
    const int topY = 26;
    const int groupW = 102;
    const int groupH = 68;
    const int groupGap = 10;
    const int cellGap = 4;

    const auto& spec = kSnapLayoutCells[idx];
    const int gx = shadowPad + innerPadX + spec.group * (groupW + groupGap);
    const int gy = shadowPad + topY;

    const int x0 = gx + static_cast<int>(std::lround(spec.fx * groupW));
    const int y0 = gy + static_cast<int>(std::lround(spec.fy * groupH));
    const int x1 = gx + static_cast<int>(std::lround((spec.fx + spec.fw) * groupW));
    const int y1 = gy + static_cast<int>(std::lround((spec.fy + spec.fh) * groupH));

    RECT r{x0, y0, x1, y1};
    if (spec.fx > 0.01) {
        r.left += cellGap / 2;
    }
    if (spec.fx + spec.fw < 0.99) {
        r.right -= cellGap / 2;
    }
    if (spec.fy > 0.01) {
        r.top += cellGap / 2;
    }
    if (spec.fy + spec.fh < 0.99) {
        r.bottom -= cellGap / 2;
    }
    return r;
}

RECT computeTargetMonitorRectForCell(HMONITOR mon, int idx) {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        return RECT{0, 0, 800, 600};
    }
    const RECT wa = mi.rcWork;
    const int W = wa.right - wa.left;
    const int H = wa.bottom - wa.top;
    const auto& spec = kSnapLayoutCells[idx];
    return RECT{
            wa.left + static_cast<int>(std::lround(spec.fx * W)),
            wa.top + static_cast<int>(std::lround(spec.fy * H)),
            wa.left + static_cast<int>(std::lround((spec.fx + spec.fw) * W)),
            wa.top + static_cast<int>(std::lround((spec.fy + spec.fh) * H)),
    };
}

int hitTestFlyoutCell(const SnapFlyoutState* st, int localX, int localY) {
    if (!st || (st->mode != SnapFlyoutState::Mode::TopExpanded && st->mode != SnapFlyoutState::Mode::HoverMaxExpanded)) {
        return -1;
    }
    for (int i = 0; i < 11; ++i) {
        const RECT r = computeCellRectInFlyout(st, i);
        if (localX >= r.left && localX <= r.right && localY >= r.top && localY <= r.bottom) {
            return i;
        }
    }
    return -1;
}

void renderSnapFlyout(SnapFlyoutState* st) {
    if (!st || !st->hwnd || st->mode == SnapFlyoutState::Mode::Hidden) {
        return;
    }
    if (st->mode == SnapFlyoutState::Mode::TopPill) {
        const int shadowPad = 10;
        const int pw = 136;
        const int ph = 10;
        const int w = pw + shadowPad * 2;
        const int h = ph + shadowPad * 2;
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
        cairo_t* cr = cairo_create(surf);
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(cr, 0, 0, 0, 0);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

        // Soft shadow under capsule
        for (int i = 4; i >= 1; --i) {
            const double sp = i * 1.1;
            cairoRoundRect(cr, shadowPad - sp, shadowPad - sp + 1.5, pw + sp * 2.0, ph + sp * 2.0, (ph + sp * 2.0) * 0.5);
            cairo_set_source_rgba(cr, 0.05, 0.08, 0.14, st->dark ? 0.08 : 0.045);
            cairo_fill(cr);
        }
        cairoRoundRect(cr, shadowPad, shadowPad, pw, ph, ph * 0.5);
        if (st->dark) {
            cairo_set_source_rgba(cr, 0.22, 0.26, 0.34, 0.90);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.24);
        } else {
            cairo_set_source_rgba(cr, 0.96, 0.97, 0.99, 0.92);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 0.16, 0.37, 0.81, 0.35);
        }
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        cairo_destroy(cr);

        st->flyoutW = w;
        st->flyoutH = h;
        presentCairoSurfaceToLayeredHwnd(st->hwnd, surf, st->flyoutX, st->flyoutY, 255);
        cairo_surface_destroy(surf);
        return;
    }

    // Expanded 4-group (11-cell) Win11 snap layout card: 468x118 + 12px shadow => 492x142
    const int shadowPad = 12;
    const int cardW = 468;
    const int cardH = 112;
    const int w = cardW + shadowPad * 2;
    const int h = cardH + shadowPad * 2;
    st->flyoutW = w;
    st->flyoutH = h;

    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t* cr = cairo_create(surf);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    // Smooth ambient drop shadow
    for (int i = 7; i >= 1; --i) {
        const double sp = i * 1.3;
        const double oy = 1.2 + i * 0.6;
        const double a = (st->dark ? 0.055 : 0.022) * (8 - i) / 7.0;
        cairoRoundRect(cr, shadowPad - sp, shadowPad - sp + oy, cardW + sp * 2.0, cardH + sp * 2.0, 14.0 + sp);
        cairo_set_source_rgba(cr, 0.04, 0.07, 0.14, a);
        cairo_fill(cr);
    }

    // Card surface
    cairoRoundRect(cr, shadowPad, shadowPad, cardW, cardH, 14.0);
    if (st->dark) {
        cairo_set_source_rgba(cr, 0.137, 0.157, 0.200, 0.96);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.12);
    } else {
        cairo_set_source_rgba(cr, 0.985, 0.990, 0.998, 0.97);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.14, 0.21, 0.31, 0.12);
    }
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    // Subtle header caption via Pango (crisp CJK typography)
    PangoLayout* layout = pango_cairo_create_layout(cr);
    PangoFontDescription* fd = pango_font_description_from_string("Microsoft YaHei UI 9.5");
    pango_layout_set_font_description(layout, fd);
    pango_font_description_free(fd);
    pango_layout_set_text(layout,
                          st->mode == SnapFlyoutState::Mode::TopExpanded ? "松手即可贴靠到对应分屏" : "选择分屏布局",
                          -1);
    if (st->dark) {
        cairo_set_source_rgba(cr, 0.68, 0.74, 0.84, 0.90);
    } else {
        cairo_set_source_rgba(cr, 0.32, 0.39, 0.49, 0.88);
    }
    cairo_move_to(cr, shadowPad + 16, shadowPad + 6);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);

    // Draw all 11 cells across the 4 groups
    for (int i = 0; i < 11; ++i) {
        const RECT r = computeCellRectInFlyout(st, i);
        const bool hot = (i == st->hoverIndex);
        cairoRoundRect(cr, r.left, r.top, r.right - r.left, r.bottom - r.top, 4.5);
        if (hot) {
            if (st->dark) {
                cairo_set_source_rgba(cr, 0.298, 0.553, 1.0, 0.92);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0.68, 0.82, 1.0, 0.95);
            } else {
                cairo_set_source_rgba(cr, 0.161, 0.373, 0.812, 0.90);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0.11, 0.28, 0.68, 0.95);
            }
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        } else {
            if (st->dark) {
                cairo_set_source_rgba(cr, 0.240, 0.282, 0.365, 0.92);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.20);
            } else {
                cairo_set_source_rgba(cr, 0.855, 0.888, 0.940, 0.96);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0.20, 0.31, 0.48, 0.32);
            }
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        }
    }

    cairo_destroy(cr);
    presentCairoSurfaceToLayeredHwnd(st->hwnd, surf, st->flyoutX, st->flyoutY, 255);
    cairo_surface_destroy(surf);
}

void hideSnapFlyoutInternal(SnapFlyoutState* st, bool hidePreviewToo) {
    if (!st) {
        return;
    }
    KillTimer(st->hwnd, IDT_FLYOUT_WATCHDOG);
    st->mode = SnapFlyoutState::Mode::Hidden;
    st->hoverIndex = -1;
    st->outsideSinceTick = 0;
    st->trackingLeave = false;
    ShowWindow(st->hwnd, SW_HIDE);
    if (hidePreviewToo && st->win) {
        st->win->hideSnapPreviewOverlay();
    }
}

void setFlyoutClickThrough(HWND hwnd, bool passThrough) {
    if (!hwnd) {
        return;
    }
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    const LONG_PTR next = passThrough ? (ex | WS_EX_TRANSPARENT) : (ex & ~WS_EX_TRANSPARENT);
    if (next != ex) {
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, next);
    }
}

LRESULT CALLBACK snapFlyoutWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto it = g_snapFlyouts.find(hwnd);
    if (it == g_snapFlyouts.end()) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    SnapFlyoutState* st = it->second;

    if (msg == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATE;
    }

    if (msg == WM_LBUTTONDOWN) {
        return 0;
    }

    if (msg == WM_MOUSEMOVE) {
        if (st->mode != SnapFlyoutState::Mode::HoverMaxExpanded) {
            return 0;
        }
        st->outsideSinceTick = 0;
        if (!st->trackingLeave) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            st->trackingLeave = true;
        }
        const int lx = GET_X_LPARAM(lParam);
        const int ly = GET_Y_LPARAM(lParam);
        const int hit = hitTestFlyoutCell(st, lx, ly);
        if (hit != st->hoverIndex) {
            st->hoverIndex = hit;
            renderSnapFlyout(st);
            if (st->win) {
                if (hit >= 0) {
                    const RECT target = computeTargetMonitorRectForCell(st->monitor, hit);
                    st->win->updateSnapPreviewToRect(&target, kSnapLayoutCells[hit].zone);
                } else {
                    st->win->hideSnapPreviewOverlay();
                }
            }
        }
        return 0;
    }

    if (msg == WM_MOUSELEAVE) {
        st->trackingLeave = false;
        if (st->mode == SnapFlyoutState::Mode::HoverMaxExpanded && st->hoverIndex != -1) {
            st->hoverIndex = -1;
            renderSnapFlyout(st);
            if (st->win) {
                st->win->hideSnapPreviewOverlay();
            }
        }
        return 0;
    }

    if (msg == WM_LBUTTONUP && st->mode == SnapFlyoutState::Mode::HoverMaxExpanded) {
        const int lx = GET_X_LPARAM(lParam);
        const int ly = GET_Y_LPARAM(lParam);
        const int hit = hitTestFlyoutCell(st, lx, ly);
        if (hit >= 0 && st->win) {
            const RECT target = computeTargetMonitorRectForCell(st->monitor, hit);
            const auto zone = kSnapLayoutCells[hit].zone;
            hideSnapFlyoutInternal(st, true);
            st->win->applyWin32SnapToRect(&target, zone, false);
        } else {
            hideSnapFlyoutInternal(st, true);
        }
        return 0;
    }

    if (msg == WM_TIMER && wParam == IDT_FLYOUT_WATCHDOG) {
        if (st->mode != SnapFlyoutState::Mode::HoverMaxExpanded) {
            KillTimer(hwnd, IDT_FLYOUT_WATCHDOG);
            return 0;
        }
        if (!st->ownerHwnd || !IsWindow(st->ownerHwnd) || IsIconic(st->ownerHwnd) ||
            GetForegroundWindow() != st->ownerHwnd || (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) {
            hideSnapFlyoutInternal(st, true);
            return 0;
        }
        POINT pt{};
        if (GetCursorPos(&pt)) {
            RECT flyRc{st->flyoutX + 4, st->flyoutY + 4, st->flyoutX + st->flyoutW - 4, st->flyoutY + st->flyoutH - 4};
            RECT btnRc = st->btnScreenRect;
            // Safe corridor connecting the maximize button to the top of the flyout
            RECT bridgeRc{std::min(btnRc.left, flyRc.left) - 8, btnRc.top - 4,
                          std::max(btnRc.right, flyRc.right) + 8, flyRc.top + 16};
            const bool inside = PtInRect(&flyRc, pt) || PtInRect(&btnRc, pt) ||
                                (pt.y >= btnRc.top - 4 && pt.y <= flyRc.top + 16 && PtInRect(&bridgeRc, pt));
            if (inside) {
                st->outsideSinceTick = 0;
            } else {
                const DWORD now = GetTickCount();
                if (st->outsideSinceTick == 0) {
                    st->outsideSinceTick = now;
                } else if (now - st->outsideSinceTick >= 180) {
                    hideSnapFlyoutInternal(st, true);
                }
            }
        }
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

SnapFlyoutState* ensureSnapFlyoutState(void*& slot, MainWindow* win, HWND ownerHwnd) {
    if (slot) {
        auto* st = static_cast<SnapFlyoutState*>(slot);
        st->ownerHwnd = ownerHwnd;
        st->win = win;
        return st;
    }
    static bool classRegistered = false;
    static const wchar_t* CLASS_NAME = L"XournalppSnapLayoutFlyout";
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = snapFlyoutWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
        wc.lpszClassName = CLASS_NAME;
        RegisterClassExW(&wc);
        classRegistered = true;
    }
    HWND fw = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
            CLASS_NAME, L"", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!fw) {
        return nullptr;
    }
    auto* st = new SnapFlyoutState{};
    st->hwnd = fw;
    st->ownerHwnd = ownerHwnd;
    st->win = win;
    g_snapFlyouts[fw] = st;
    slot = st;
    return st;
}

void destroySnapFlyoutState(void*& slot) {
    if (!slot) {
        return;
    }
    auto* st = static_cast<SnapFlyoutState*>(slot);
    KillTimer(st->hwnd, IDT_FLYOUT_WATCHDOG);
    g_snapFlyouts.erase(st->hwnd);
    DestroyWindow(st->hwnd);
    delete st;
    slot = nullptr;
}

// ============================================================================
// Window Transition Animation Overlay (Superset Occlusion, zero flicker)
// ============================================================================
struct WindowAnimState {
    HWND hwnd = nullptr;
    HWND targetHwnd = nullptr;
    MainWindow* win = nullptr;
    cairo_surface_t* snapshot = nullptr;
    RECT fromRect{};
    RECT toRect{};
    DWORD startTick = 0;
    DWORD durationMs = 200;
    bool active = false;
    bool isMinimize = false;
    bool applyTargetAtEnd = false;
    bool targetUseMaximize = false;
    bool targetUseFullscreen = false;
    bool targetUseRestore = false;
    MainWindow::Win32SnapZone targetZone = MainWindow::Win32SnapZone::None;
    bool dark = false;
};

static std::unordered_map<HWND, WindowAnimState*> g_windowAnims;
constexpr UINT_PTR IDT_WINDOW_ANIM = 1;

void renderWindowAnimFrame(WindowAnimState* st, const RECT& r, BYTE alpha, double cornerRadius) {
    if (!st || !st->hwnd || !st->snapshot) {
        return;
    }
    const int w = std::max(2L, r.right - r.left);
    const int h = std::max(2L, r.bottom - r.top);
    const int srcW = cairo_image_surface_get_width(st->snapshot);
    const int srcH = cairo_image_surface_get_height(st->snapshot);
    if (srcW <= 0 || srcH <= 0) {
        return;
    }

    cairo_surface_t* frame = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(frame) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(frame);
        return;
    }
    cairo_t* cr = cairo_create(frame);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    cairoRoundRect(cr, 0.0, 0.0, w, h, cornerRadius);
    cairo_clip(cr);

    cairo_save(cr);
    cairo_scale(cr, static_cast<double>(w) / static_cast<double>(srcW),
                static_cast<double>(h) / static_cast<double>(srcH));
    cairo_set_source_surface(cr, st->snapshot, 0.0, 0.0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_restore(cr);

    // Subtle crisp edge highlight during flight
    cairo_reset_clip(cr);
    cairoRoundRect(cr, 0.5, 0.5, std::max(1.0, w - 1.0), std::max(1.0, h - 1.0), cornerRadius);
    cairo_set_line_width(cr, 1.0);
    if (st->dark) {
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14);
    } else {
        cairo_set_source_rgba(cr, 0.14, 0.21, 0.31, 0.14);
    }
    cairo_stroke(cr);

    cairo_destroy(cr);
    presentCairoSurfaceToLayeredHwnd(st->hwnd, frame, r.left, r.top, alpha);
    cairo_surface_destroy(frame);
}

void applyTargetWindowRectNow(HWND targetHwnd, const RECT& toRect, bool useMax, bool useRestore) {
    if (!targetHwnd || !IsWindow(targetHwnd)) {
        return;
    }
    if (useMax) {
        if (!IsZoomed(targetHwnd)) {
            ShowWindow(targetHwnd, SW_MAXIMIZE);
        }
        if (toRect.right > toRect.left && toRect.bottom > toRect.top) {
            SetWindowPos(targetHwnd, nullptr, toRect.left, toRect.top,
                         std::max(320L, toRect.right - toRect.left), std::max(240L, toRect.bottom - toRect.top),
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
    } else {
        if (useRestore && IsZoomed(targetHwnd)) {
            ShowWindow(targetHwnd, SW_RESTORE);
        }
        SetWindowPos(targetHwnd, nullptr, toRect.left, toRect.top,
                     std::max(320L, toRect.right - toRect.left), std::max(240L, toRect.bottom - toRect.top),
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    RedrawWindow(targetHwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
}

void finishWindowAnim(WindowAnimState* st, bool commitTarget) {
    if (!st) {
        return;
    }
    KillTimer(st->hwnd, IDT_WINDOW_ANIM);
    if (commitTarget && st->applyTargetAtEnd && !st->isMinimize && st->targetHwnd && IsWindow(st->targetHwnd)) {
        applyTargetWindowRectNow(st->targetHwnd, st->toRect, st->targetUseMaximize, st->targetUseRestore);
        if (st->win) {
            st->win->setWin32CurrentSnapZone(st->targetZone);
            st->win->syncWin32WindowState(st->targetHwnd);
        }
    }
    st->active = false;
    ShowWindow(st->hwnd, SW_HIDE);
    if (st->snapshot) {
        cairo_surface_destroy(st->snapshot);
        st->snapshot = nullptr;
    }
}

LRESULT CALLBACK windowAnimWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_TIMER && wParam == IDT_WINDOW_ANIM) {
        auto it = g_windowAnims.find(hwnd);
        if (it == g_windowAnims.end()) {
            KillTimer(hwnd, IDT_WINDOW_ANIM);
            return 0;
        }
        WindowAnimState* st = it->second;
        if (!st->active) {
            KillTimer(hwnd, IDT_WINDOW_ANIM);
            return 0;
        }
        const DWORD elapsed = GetTickCount() - st->startTick;
        const double t = st->durationMs == 0 ? 1.0 : std::clamp(static_cast<double>(elapsed) / st->durationMs, 0.0, 1.0);
        const double inv = 1.0 - t;
        const double ease = 1.0 - inv * inv * inv;
        const RECT cur = lerpRect(st->fromRect, st->toRect, ease);
        const BYTE alpha = st->isMinimize ? static_cast<BYTE>(std::clamp(std::lround(255.0 * (1.0 - ease * 0.96)), 0L, 255L))
                                          : 255;
        const double cornerR = st->isMinimize ? 10.0 : (st->targetZone == MainWindow::Win32SnapZone::None ? (8.0 * ease) : (8.0 * (1.0 - ease)));
        renderWindowAnimFrame(st, cur, alpha, cornerR);
        if (t >= 1.0) {
            finishWindowAnim(st, true);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

WindowAnimState* ensureWindowAnimState(void*& slot, MainWindow* win, HWND targetHwnd) {
    if (slot) {
        auto* st = static_cast<WindowAnimState*>(slot);
        st->targetHwnd = targetHwnd;
        st->win = win;
        return st;
    }
    static bool classRegistered = false;
    static const wchar_t* CLASS_NAME = L"XournalppWindowAnimOverlay";
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = windowAnimWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = CLASS_NAME;
        RegisterClassExW(&wc);
        classRegistered = true;
    }
    HWND aw = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
            CLASS_NAME, L"", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!aw) {
        return nullptr;
    }
    auto* st = new WindowAnimState{};
    st->hwnd = aw;
    st->targetHwnd = targetHwnd;
    st->win = win;
    g_windowAnims[aw] = st;
    slot = st;
    return st;
}

void destroyWindowAnimState(void*& slot) {
    if (!slot) {
        return;
    }
    auto* st = static_cast<WindowAnimState*>(slot);
    finishWindowAnim(st, false);
    g_windowAnims.erase(st->hwnd);
    DestroyWindow(st->hwnd);
    delete st;
    slot = nullptr;
}

bool startSupersetWindowTransition(void*& slot, MainWindow* win, HWND hwnd, const RECT& toRect, bool useMax,
                                   bool useRestore, MainWindow::Win32SnapZone zone, bool dark, bool reduceMotion,
                                   DWORD durationMs = 200) {
    if (!hwnd || !IsWindow(hwnd)) {
        return false;
    }
    if (slot) {
        auto* prev = static_cast<WindowAnimState*>(slot);
        if (prev->active) {
            finishWindowAnim(prev, true);
        }
    }
    RECT fromRect{};
    if (!GetWindowRect(hwnd, &fromRect) || reduceMotion || rectsNearEqual(fromRect, toRect, 2)) {
        applyTargetWindowRectNow(hwnd, toRect, useMax, useRestore);
        if (win) {
            win->setWin32CurrentSnapZone(zone);
            win->syncWin32WindowState(hwnd);
        }
        return false;
    }
    cairo_surface_t* snap = captureWindowToCairoSurface(hwnd);
    if (!snap) {
        applyTargetWindowRectNow(hwnd, toRect, useMax, useRestore);
        if (win) {
            win->setWin32CurrentSnapZone(zone);
            win->syncWin32WindowState(hwnd);
        }
        return false;
    }
    WindowAnimState* st = ensureWindowAnimState(slot, win, hwnd);
    if (!st) {
        cairo_surface_destroy(snap);
        applyTargetWindowRectNow(hwnd, toRect, useMax, useRestore);
        if (win) {
            win->setWin32CurrentSnapZone(zone);
            win->syncWin32WindowState(hwnd);
        }
        return false;
    }

    st->snapshot = snap;
    st->fromRect = fromRect;
    st->toRect = toRect;
    st->startTick = GetTickCount();
    st->durationMs = 230;
    st->active = true;
    st->isMinimize = false;
    st->targetUseMaximize = useMax;
    st->targetUseRestore = useRestore;
    st->targetZone = zone;
    st->dark = dark;

    // Superset occlusion:
    // - Enlarge (toRect contains fromRect): real window stays at fromRect, commits at end.
    // - Shrink (fromRect contains toRect) or cross-move: show overlay at fromRect first, move real window behind immediately.
    const bool enlarge = rectMostlyContains(toRect, fromRect);
    st->applyTargetAtEnd = enlarge;

    renderWindowAnimFrame(st, fromRect, 255, zone == MainWindow::Win32SnapZone::None ? 0.0 : 8.0);
    SetWindowPos(st->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);

    if (!enlarge) {
        applyTargetWindowRectNow(hwnd, toRect, useMax, useRestore);
        if (win) {
            win->setWin32CurrentSnapZone(zone);
            win->syncWin32WindowState(hwnd);
        }
    }
    SetTimer(st->hwnd, IDT_WINDOW_ANIM, 8, nullptr);
    return true;
}

void startWin32MinimizeAnim(void*& slot, MainWindow* win, HWND hwnd, bool dark, bool reduceMotion) {
    if (!hwnd || !IsWindow(hwnd)) {
        return;
    }
    if (slot) {
        auto* prev = static_cast<WindowAnimState*>(slot);
        if (prev->active) {
            finishWindowAnim(prev, true);
        }
    }
    RECT fromRect{};
    if (!GetWindowRect(hwnd, &fromRect) || reduceMotion) {
        ShowWindow(hwnd, SW_MINIMIZE);
        return;
    }
    cairo_surface_t* snap = captureWindowToCairoSurface(hwnd);
    if (!snap) {
        ShowWindow(hwnd, SW_MINIMIZE);
        return;
    }
    WindowAnimState* st = ensureWindowAnimState(slot, win, hwnd);
    if (!st) {
        cairo_surface_destroy(snap);
        ShowWindow(hwnd, SW_MINIMIZE);
        return;
    }
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const int cx = (mi.rcMonitor.left + mi.rcMonitor.right) / 2;
    const int by = mi.rcMonitor.bottom - 18;
    const int tw = std::max(80L, (fromRect.right - fromRect.left) / 7);
    const int th = std::max(44L, (fromRect.bottom - fromRect.top) / 9);
    const RECT toRect{cx - tw / 2, by - th, cx + tw / 2, by};

    st->snapshot = snap;
    st->fromRect = fromRect;
    st->toRect = toRect;
    st->startTick = GetTickCount();
    st->durationMs = 185;
    st->active = true;
    st->isMinimize = true;
    st->applyTargetAtEnd = false;
    st->dark = dark;

    renderWindowAnimFrame(st, fromRect, 255, 8.0);
    SetWindowPos(st->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    ShowWindow(hwnd, SW_MINIMIZE);
    SetTimer(st->hwnd, IDT_WINDOW_ANIM, 8, nullptr);
}

static std::atomic<gint64> g_lastWin32TouchpadWheelUs{0};
static std::atomic<gint64> g_lastWin32AnyWheelUs{0};

LRESULT CALLBACK mainWindowBorderlessSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto it = g_win32Subclasses.find(hwnd);
    if (it == g_win32Subclasses.end()) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    WNDPROC orig = it->second.origProc;
    MainWindow* win = it->second.win;

    if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) {
        const gint64 nowUs = g_get_monotonic_time();
        const int rawDelta = std::abs(GET_WHEEL_DELTA_WPARAM(wParam));
        const gint64 prevPadUs = g_lastWin32TouchpadWheelUs.load(std::memory_order_relaxed);
        const gint64 prevAnyUs = g_lastWin32AnyWheelUs.exchange(nowUs, std::memory_order_relaxed);
        // Physical notched mouse wheels emit exact multiples of WHEEL_DELTA (120).
        // Windows Precision Touchpads emit sub-detent deltas, horizontal wheel streams, or <14ms bursts.
        const bool subDetent = (rawDelta == 0) || ((rawDelta % WHEEL_DELTA) != 0);
        const bool horizontal = (msg == WM_MOUSEHWHEEL);
        const bool activePadStream = (prevPadUs > 0 && (nowUs - prevPadUs) < 160000);
        const bool ultraFastBurst = (prevAnyUs > 0 && (nowUs - prevAnyUs) < 14000 && rawDelta <= WHEEL_DELTA);
        if (subDetent || horizontal || activePadStream || ultraFastBurst) {
            g_lastWin32TouchpadWheelUs.store(nowUs, std::memory_order_relaxed);
        }
    }

    if (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE && win) {
        win->hideSnapLayoutFlyout();
    }

    // GTK3 Win32 draws inline IME preedit inside GtkEntry/GtkTextView via GtkIMContextIME;
    // suppress Windows' legacy default floating composition window so it never spawns a
    // second dashed preedit strip that wraps to the far left edge of the monitor (x=0).
    if (msg == WM_IME_SETCONTEXT) {
        lParam = stripWin32ImeCompositionWindowFlag(lParam);
    }

    if (msg == WM_DPICHANGED && lParam != 0 && win) {
        const auto* suggested = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        win->handleDpiChanged();
        return 0;
    }

    if (msg == WM_NCCALCSIZE && wParam == TRUE) {
        return 0;
    }

    if (msg == WM_STYLECHANGING && wParam == static_cast<WPARAM>(GWL_STYLE) && lParam != 0) {
        auto* ss = reinterpret_cast<STYLESTRUCT*>(lParam);
        ss->styleNew &= ~(WS_CAPTION | WS_THICKFRAME | WS_BORDER | WS_DLGFRAME);
        return 0;
    }

    if (msg == WM_GETMINMAXINFO && lParam != 0 && win) {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        if (win->isWin32TrueFullscreen()) {
            HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(mon, &mi)) {
                mmi->ptMaxPosition.x = 0;
                mmi->ptMaxPosition.y = 0;
                mmi->ptMaxSize.x = mi.rcMonitor.right - mi.rcMonitor.left;
                mmi->ptMaxSize.y = mi.rcMonitor.bottom - mi.rcMonitor.top;
                mmi->ptMaxTrackSize.x = mmi->ptMaxSize.x;
                mmi->ptMaxTrackSize.y = mmi->ptMaxSize.y;
                return 0;
            }
        } else {
            // Window is subclassed via SetWindowLongPtrW (not SetWindowSubclass), so invoke orig directly and clamp maximize to rcWork (taskbar stays visible)
            const LRESULT defRes = CallWindowProcW(orig, hwnd, msg, wParam, lParam);
            HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(mon, &mi)) {
                mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
                mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
                mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
                mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
                mmi->ptMaxTrackSize.x = std::max<LONG>(mmi->ptMaxTrackSize.x, mmi->ptMaxSize.x);
                mmi->ptMaxTrackSize.y = std::max<LONG>(mmi->ptMaxTrackSize.y, mmi->ptMaxSize.y);
            }
            mmi->ptMinTrackSize.x = std::min<LONG>(mmi->ptMinTrackSize.x, StudioDpi::dp(520.0, win->getWindow()));
            mmi->ptMinTrackSize.y = std::min<LONG>(mmi->ptMinTrackSize.y, StudioDpi::dp(380.0, win->getWindow()));
            return defRes;
        }
    }

    if (msg == WM_NCPAINT) {
        return 0;
    }

    if (msg == WM_NCACTIVATE) {
        return TRUE;
    }

    if (msg == WM_NCHITTEST && win) {
        if (!win->isWin32TrueFullscreen() && !IsZoomed(hwnd) && !win->isWin32MaximizedOrFullSnap()) {
            RECT rc{};
            GetWindowRect(hwnd, &rc);
            const int x = GET_X_LPARAM(lParam);
            const int y = GET_Y_LPARAM(lParam);
            const int border = 8;
            const bool left = (x >= rc.left && x < rc.left + border);
            const bool right = (x <= rc.right && x > rc.right - border);
            const bool top = (y >= rc.top && y < rc.top + border);
            const bool bottom = (y <= rc.bottom && y > rc.bottom - border);

            if (top && left) {
                return HTTOPLEFT;
            }
            if (top && right) {
                return HTTOPRIGHT;
            }
            if (bottom && left) {
                return HTBOTTOMLEFT;
            }
            if (bottom && right) {
                return HTBOTTOMRIGHT;
            }
            if (left) {
                return HTLEFT;
            }
            if (right) {
                return HTRIGHT;
            }
            if (top) {
                return HTTOP;
            }
            if (bottom) {
                return HTBOTTOM;
            }
        }
        return HTCLIENT;
    }

    LRESULT res = CallWindowProcW(orig, hwnd, msg, wParam, lParam);

    if ((msg == WM_SIZE || msg == WM_WINDOWPOSCHANGED) && win) {
        win->syncWin32WindowState(hwnd);
    }
    return res;
}

void syncWin32ImmersiveDarkTitleBar(GtkWidget* toplevel, bool dark) {
    if (!toplevel || !gtk_widget_get_realized(toplevel)) {
        return;
    }
    GdkWindow* gdkWin = gtk_widget_get_window(toplevel);
    if (!gdkWin || !GDK_IS_WIN32_WINDOW(gdkWin)) {
        return;
    }
    HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
    if (!hwnd) {
        return;
    }
    HMODULE dwmapi = getDwmapiModule();
    if (!dwmapi) {
        return;
    }
    using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    auto setAttr = reinterpret_cast<DwmSetWindowAttributeFn>(GetProcAddress(dwmapi, "DwmSetWindowAttribute"));
    if (!setAttr) {
        return;
    }
    BOOL useDark = dark ? TRUE : FALSE;
    // Attribute 20 = DWMWA_USE_IMMERSIVE_DARK_MODE (Win11 / Win10 20H1+), fallback 19 for older Win10
    if (FAILED(setAttr(hwnd, 20, &useDark, sizeof(useDark)))) {
        setAttr(hwnd, 19, &useDark, sizeof(useDark));
    }
    if (auto it = g_win32Subclasses.find(hwnd); it != g_win32Subclasses.end() && it->second.win) {
        it->second.win->syncWin32WindowState(hwnd);
    }
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}
#else
inline void syncWin32ImmersiveDarkTitleBar(GtkWidget*, bool) {}
#endif

enum class HeaderGlyph { ModeSwitch, ThemeToggle, MenuToggle, FocusMode, Search, SettingsGear };

enum class LeftGlyph { BrandLogo, SidebarToggle, SaveStatus, Undo, Redo, DocTabIcon };

enum class WinCtrlGlyph { Minimize, Maximize, Close };

struct HeaderGlyphData {
    MainWindow* win;
    HeaderGlyph glyph;
};

GtkWidget* makeHeaderGlyphArea(MainWindow* win, HeaderGlyph glyph) {
    GtkWidget* area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, 32, 32);
    auto* data = new HeaderGlyphData{win, glyph};
    g_signal_connect_data(
            area, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer ptr) -> gboolean {
                auto* d = static_cast<HeaderGlyphData*>(ptr);
                const int width = gtk_widget_get_allocated_width(w);
                const int height = gtk_widget_get_allocated_height(w);
                const double cx = width * 0.5;
                const double cy = height * 0.5;

                const bool dark = d->win && d->win->isDarkTheme();
                if (dark) {
                    cairo_set_source_rgba(cr, 0xCC / 255.0, 0xD5 / 255.0, 0xE3 / 255.0, 0.96);
                } else {
                    // Refined blue-grey linear command icon color: #3F516A
                    cairo_set_source_rgba(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0, 0.96);
                }
                cairo_set_line_width(cr, 1.65);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

                switch (d->glyph) {
                    case HeaderGlyph::ModeSwitch: {
                        // Clean layout frame (20.5x16.5) showing active mode (top pill vs left floating dock)
                        cairo_rectangle(cr, cx - 10.2, cy - 8.2, 20.4, 16.4);
                        cairo_stroke(cr);
                        if (d->win && d->win->isStudioDockMode()) {
                            cairo_rectangle(cr, cx - 7.3, cy - 5.2, 4.4, 10.4);
                            cairo_fill(cr);
                        } else {
                            cairo_rectangle(cr, cx - 7.0, cy - 5.4, 14.0, 3.6);
                            cairo_fill(cr);
                        }
                        break;
                    }
                    case HeaderGlyph::ThemeToggle: {
                        // Smoothly morph between crescent moon (p=0) and radiating sun (p=1) with subtle pop & tilt
                        const double p = d->win ? std::clamp(d->win->getThemeGlyphProgress(), 0.0, 1.0) : (dark ? 1.0 : 0.0);
                        const double gScale = d->win ? std::clamp(d->win->getThemeGlyphScale(), 0.82, 1.15) : 1.0;
                        const double extraRot = d->win ? d->win->getThemeGlyphExtraRot() : 0.0;
                        cairo_save(cr);
                        cairo_translate(cr, cx, cy);
                        cairo_rotate(cr, (p - 1.0) * (M_PI * 0.42) + extraRot);
                        cairo_scale(cr, gScale, gScale);

                        if (p >= 0.45) {
                            const double sp = std::clamp((p - 0.45) / 0.55, 0.0, 1.0);
                            const double discR = 3.6 + 1.5 * sp;
                            cairo_arc(cr, 0.0, 0.0, discR, 0.0, 2.0 * M_PI);
                            cairo_stroke(cr);

                            const double innerR = 7.4 + 0.8 * sp;
                            const double outerR = innerR + 3.0 * sp;
                            for (int i = 0; i < 8; i++) {
                                const double a = i * (M_PI * 0.25);
                                cairo_move_to(cr, std::cos(a) * innerR, std::sin(a) * innerR);
                                cairo_line_to(cr, std::cos(a) * outerR, std::sin(a) * outerR);
                            }
                            cairo_stroke(cr);
                        } else {
                            const double mp = std::clamp(1.0 - p / 0.45, 0.0, 1.0);
                            const double arcShift = 0.2 + 0.4 * mp;
                            cairo_arc(cr, arcShift, 0.0, 7.2 + 1.3 * mp, 0.45 * M_PI, 1.65 * M_PI);
                            cairo_arc_negative(cr, arcShift + 4.0 * mp, -2.5 * mp, 6.0 + 1.2 * mp, 1.45 * M_PI, 0.65 * M_PI);
                            cairo_close_path(cr);
                            cairo_fill(cr);
                        }
                        cairo_restore(cr);
                        break;
                    }
                    case HeaderGlyph::MenuToggle: {
                        cairo_move_to(cr, cx - 9.0, cy - 6.5);
                        cairo_line_to(cr, cx + 9.0, cy - 6.5);
                        cairo_move_to(cr, cx - 9.0, cy);
                        cairo_line_to(cr, cx + 9.0, cy);
                        cairo_move_to(cr, cx - 9.0, cy + 6.5);
                        cairo_line_to(cr, cx + 9.0, cy + 6.5);
                        cairo_stroke(cr);
                        break;
                    }
                    case HeaderGlyph::FocusMode: {
                        // Diagonal opposing expand arrows matching Drawboard PDF reference (144 DPI scaled)
                        cairo_move_to(cr, cx - 8.0, cy + 8.0);
                        cairo_line_to(cr, cx - 2.4, cy + 2.4);
                        cairo_move_to(cr, cx - 8.0, cy + 3.0);
                        cairo_line_to(cr, cx - 8.0, cy + 8.0);
                        cairo_line_to(cr, cx - 3.0, cy + 8.0);

                        cairo_move_to(cr, cx + 8.0, cy - 8.0);
                        cairo_line_to(cr, cx + 2.4, cy - 2.4);
                        cairo_move_to(cr, cx + 3.0, cy - 8.0);
                        cairo_line_to(cr, cx + 8.0, cy - 8.0);
                        cairo_line_to(cr, cx + 8.0, cy - 3.0);
                        cairo_stroke(cr);
                        break;
                    }
                    case HeaderGlyph::Search: {
                        cairo_arc(cr, cx - 1.6, cy - 1.6, 6.6, 0.0, 2.0 * M_PI);
                        cairo_stroke(cr);
                        cairo_move_to(cr, cx + 3.2, cy + 3.2);
                        cairo_line_to(cr, cx + 8.2, cy + 8.2);
                        cairo_stroke(cr);
                        break;
                    }
                    case HeaderGlyph::SettingsGear: {
                        cairo_save(cr);
                        cairo_translate(cr, cx, cy);
                        cairo_set_line_width(cr, 1.80);
                        // Crisp 8-tooth modern studio gear
                        const double outerR = 8.4;
                        const double rootR = 6.2;
                        const double toothHalf = 0.21;
                        const double slope = 0.10;
                        cairo_new_path(cr);
                        for (int i = 0; i < 8; ++i) {
                            const double a = i * (M_PI * 0.25);
                            const double p1x = std::cos(a - toothHalf - slope) * rootR;
                            const double p1y = std::sin(a - toothHalf - slope) * rootR;
                            const double p2x = std::cos(a - toothHalf) * outerR;
                            const double p2y = std::sin(a - toothHalf) * outerR;
                            const double p3x = std::cos(a + toothHalf) * outerR;
                            const double p3y = std::sin(a + toothHalf) * outerR;
                            const double p4x = std::cos(a + toothHalf + slope) * rootR;
                            const double p4y = std::sin(a + toothHalf + slope) * rootR;
                            if (i == 0) {
                                cairo_move_to(cr, p1x, p1y);
                            } else {
                                cairo_line_to(cr, p1x, p1y);
                            }
                            cairo_line_to(cr, p2x, p2y);
                            cairo_line_to(cr, p3x, p3y);
                            cairo_line_to(cr, p4x, p4y);
                        }
                        cairo_close_path(cr);
                        cairo_stroke(cr);
                        cairo_arc(cr, 0.0, 0.0, 2.8, 0.0, 2.0 * M_PI);
                        cairo_stroke(cr);
                        cairo_restore(cr);
                        break;
                    }
                }
                return FALSE;
            }),
            data, [](gpointer ptr, GClosure*) { delete static_cast<HeaderGlyphData*>(ptr); }, GConnectFlags(0));
    gtk_widget_show(area);
    return area;
}
}  // namespace

static MainWindow* g_activeMainWindow = nullptr;

static void themeCallback(GObject*, GParamSpec*, gpointer data) { static_cast<MainWindow*>(data)->updateColorscheme(); }

MainWindow::MainWindow(GladeSearchpath* gladeSearchPath, Control* control, GtkApplication* parent):
        GladeGui(gladeSearchPath, "main.glade", "mainWindow"),
        control(control),
        toolbar(std::make_unique<ToolMenuHandler>(control, this)),
        menubar(std::make_unique<Menubar>()),
        statusbar(std::make_unique<StatusBar>(*this)) {
    gtk_window_set_application(GTK_WINDOW(getWindow()), parent);

    // gdk-win32 defaults gtk-enable-animations to FALSE; sync it with the user's reduceMotion preference
    if (GtkSettings* gs = gtk_settings_get_default()) {
        const gboolean enableAnim = control->getSettings()->getReduceMotion() ? FALSE : TRUE;
        g_object_set(gs, "gtk-enable-animations", enableAnim, nullptr);
    }

    {
        auto iconFile = gladeSearchPath->findFile("pixmaps", "com.github.xournalpp.xournalpp.svg");
        if (iconFile.empty() || !fs::exists(iconFile)) {
            iconFile = gladeSearchPath->findFile("pixmaps", "com.github.xournalpp.xournalpp.png");
        }
        if (!iconFile.empty() && fs::exists(iconFile)) {
            GError* iconErr = nullptr;
            GdkPixbuf* iconPixbuf =
                    gdk_pixbuf_new_from_file_at_size(char_cast(iconFile.u8string().c_str()), 128, 128, &iconErr);
            if (iconPixbuf) {
                gtk_window_set_default_icon(iconPixbuf);
                gtk_window_set_icon(GTK_WINDOW(getWindow()), iconPixbuf);
                g_object_unref(iconPixbuf);
            } else if (iconErr) {
                g_error_free(iconErr);
            }
        }
    }

    // Activate zero-height CSD titlebar so gdk-win32 removes the legacy native caption with 0px pointer offset
    GtkWidget* csdZero = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_name(csdZero, "csdZeroTitlebar");
    gtk_style_context_add_class(gtk_widget_get_style_context(csdZero), "csd-zero-titlebar");
    gtk_widget_set_size_request(csdZero, 0, 0);
    gtk_widget_set_valign(csdZero, GTK_ALIGN_START);
    gtk_widget_hide(csdZero);
    gtk_window_set_titlebar(GTK_WINDOW(this->window), csdZero);

    if (this->window && this->control) {
        g_object_set_data(G_OBJECT(this->window), "xopp-control", this->control);
    }

    panedContainerWidget.reset(get("panelMainContents"), xoj::util::ref);
    boxContainerWidget.reset(get("mainContentContainer"), xoj::util::ref);
    mainContentWidget.reset(get("boxContents"), xoj::util::ref);
    sidebarWidget.reset(get("sidebar"), xoj::util::ref);

    loadMainCSS(gladeSearchPath, "xournalpp.css");

    GtkOverlay* overlay = GTK_OVERLAY(get("mainOverlay"));
    this->mainOverlayWidget = overlay;
    this->pdfFloatingToolBox = std::make_unique<PdfFloatingToolbox>(this, overlay);
    this->floatingToolbox = std::make_unique<FloatingToolbox>(this, overlay);
    this->floatingToolbox->setOnUndockCallback([this]() {
        if (this->studioDockMode) {
            toggleStudioMode();
        }
    });

    this->headerBarRevealer = get("headerBarRevealer");
    this->headerBarOverlay = get("modernHeaderBar");
    this->headerLeftCluster = get("headerLeftCluster");
    this->docTabStripBox = get("docTabStripBox");
    this->captionDragBox = get("captionDragBox");
    this->lbSidebarPageCount = get("lbSidebarPageCount");
    if (this->lbSidebarPageCount) {
        gtk_widget_set_no_show_all(this->lbSidebarPageCount, TRUE);
        gtk_widget_hide(this->lbSidebarPageCount);
    }
    this->topPillShelf = get("topPillShelf");
    this->topPillRevealer = get("topPillRevealer");
    this->topPillContainer = get("topPillContainer");
    this->pillExitFocusRevealer = get("pillExitFocusRevealer");
    this->pillExitFocusBox = get("pillExitFocusBox");
    if (this->topPillContainer) {
        gtk_style_context_add_class(gtk_widget_get_style_context(this->topPillContainer), "pill-size-lg");
        initFavoritePenCluster();
    }
    if (GtkWidget* btnExitFocus = get("btnExitFocusPill")) {
        g_signal_connect(btnExitFocus, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             static_cast<MainWindow*>(selfPtr)->setFocusMode(false);
                         }),
                         this);
    }

    initModernHeaderControls(overlay);

    for (size_t i = 0; i < TOOLBAR_DEFINITIONS_LEN; i++) {
        this->toolbarWidgets[i].reset(get(TOOLBAR_DEFINITIONS[i].guiName), xoj::util::ref);
    }

    // Attach 60/120fps sliding active-pill animators to primary toolbars
    auto getPenColor = [this]() -> Color {
        if (this->control && this->control->getToolHandler()) {
            return this->control->getToolHandler()->getColor();
        }
        return Color(0xFF2563EBU);
    };
    auto getDark = [this]() -> bool { return this->darkMode; };
    auto getToolState = [this]() -> ModernToolbarAnimator::ToolVisualState {
        ModernToolbarAnimator::ToolVisualState st{};
        if (this->control) {
            if (Settings* s = this->control->getSettings()) {
                st.reduceMotion = s->isReduceMotionEnabled();
            }
            if (ToolHandler* th = this->control->getToolHandler()) {
                const ToolType tt = th->getToolType();
                st.isPen = (tt == TOOL_PEN);
                st.isEraser = (tt == TOOL_ERASER);
                if (st.isEraser) {
                    const EraserType et = th->getEraserType();
                    st.eraserType = (et == ERASER_TYPE_DELETE_STROKE) ? 1 : ((et == ERASER_TYPE_WHITEOUT) ? 2 : 0);
                }
                st.isHighlighter = (tt == TOOL_HIGHLIGHTER);
                const DrawingType dt = th->getDrawingType(SelectedTool::toolbar);
                st.isDrawLine = ((tt == TOOL_PEN || tt == TOOL_HIGHLIGHTER) && dt == DRAWING_TYPE_LINE);
                st.isDrawShape = ((tt == TOOL_PEN || tt == TOOL_HIGHLIGHTER) && dt != DRAWING_TYPE_DEFAULT);
                st.activeColor = th->getColorMaskAlpha();
                if (st.isPen) {
                    st.penDashes = th->getLineStyle().getDashes();
                }
            }
        }
        return st;
    };
    ToolButton::setActiveDashProvider([this]() -> std::vector<double> {
        if (this->control && this->control->getToolHandler()) {
            ToolHandler* th = this->control->getToolHandler();
            if (th->getToolType() == TOOL_PEN) {
                return th->getLineStyle().getDashes();
            }
        }
        return {};
    });
    ToolButton::setStationeryColorProvider([this]() -> ToolButton::StationeryColorState {
        ToolButton::StationeryColorState st{};
        st.darkMode = this->darkMode;
        if (this->control) {
            if (Settings* s = this->control->getSettings()) {
                st.reduceMotion = s->isReduceMotionEnabled();
                st.flatHighlighterCap = s->isHighlighterFlatCap();
            }
            if (ToolHandler* th = this->control->getToolHandler()) {
                st.penColor = th->getTool(TOOL_PEN).getColor();
                st.penColor.alpha = 0xFFU;
                st.highlighterColor = th->getTool(TOOL_HIGHLIGHTER).getColor();
                st.highlighterColor.alpha = 0xFFU;
                st.penFilled = th->getTool(TOOL_PEN).getFill();
                st.hlFilled = th->getTool(TOOL_HIGHLIGHTER).getFill();
                const ToolType tt = th->getToolType();
                if (tt == TOOL_PEN || tt == TOOL_HIGHLIGHTER) {
                    st.activeDrawingType = static_cast<int>(th->getDrawingType(SelectedTool::toolbar));
                }
                st.displayDrawingType =
                        (st.activeDrawingType != DRAWING_TYPE_DONT_CHANGE &&
                         st.activeDrawingType != DRAWING_TYPE_DEFAULT)
                                ? st.activeDrawingType
                                : ToolButton::getLastSelectedShapeType();
            }
        }
        return st;
    });
    ToolButton::setThicknessPreviewProvider([this]() -> ToolButton::ThicknessPreviewState {
        ToolButton::ThicknessPreviewState st{};
        st.darkMode = this->darkMode;
        if (this->control) {
            if (Settings* s = this->control->getSettings()) {
                st.reduceMotion = s->isReduceMotionEnabled();
                st.flatHighlighterCap = s->isHighlighterFlatCap();
            }
            if (ToolHandler* th = this->control->getToolHandler()) {
                const ToolType tb = th->getToolbarToolType();
                const ToolType act = th->getToolType();
                const bool isEr = (act == TOOL_ERASER) || (tb == TOOL_ERASER);
                const bool isHl = !isEr && ((act == TOOL_HIGHLIGHTER) ||
                                            (act != TOOL_PEN && tb == TOOL_HIGHLIGHTER) ||
                                            (act == TOOL_HAND && tb != TOOL_PEN &&
                                             th->getLastWritingToolType() == TOOL_HIGHLIGHTER));
                st.isEraser = isEr;
                st.isHighlighter = isHl;
                st.highlighterAlpha = th->getHighlighterOpacityAlpha() / 255.0;
                st.color = th->getTool(isHl ? TOOL_HIGHLIGHTER : TOOL_PEN).getColor();
                st.color.alpha = 0xFFU;
                if (!isHl) {
                    st.dashes = th->getTool(TOOL_PEN).getLineStyle().getDashes();
                }
            }
        }
        return st;
    });
    for (int idx: {0, 1, 8, 9, 10, 11}) {
        if (idx < TOOLBAR_DEFINITIONS_LEN && this->toolbarWidgets[idx]) {
            this->toolbarAnimators.emplace_back(std::make_unique<ModernToolbarAnimator>(
                    GTK_TOOLBAR(this->toolbarWidgets[idx].get()), getPenColor, getDark, getToolState));
        }
    }

    initXournalWidget();

    if (this->floatingHud && this->scrollHandling) {
        this->floatingHud->connectScrollAdjustments(this->scrollHandling->getHorizontal(),
                                                    this->scrollHandling->getVertical());
    }

    setSidebarVisible(control->getSettings()->isSidebarVisible());

    // Window handler
    g_signal_connect(this->window, "delete-event", xoj::util::wrap_for_g_callback_v<deleteEventCallback>,
                     this->control);
#if GTK_MAJOR_VERSION == 3
    g_signal_connect(this->window, "notify::is-maximized", xoj::util::wrap_for_g_callback_v<windowMaximizedCallback>,
                     this);
#else
    g_signal_connect(this->window, "notify::maximized", xoj::util::wrap_for_g_callback_v<windowMaximizedCallback>,
                     this);
#endif

    g_signal_connect(
            this->window, "configure-event", G_CALLBACK(+[](GtkWidget* widget, GdkEvent* event, gpointer self) -> gboolean {
                auto win = static_cast<MainWindow*>(self);
                GdkWindow* gdkWindow = gtk_widget_get_window(widget);
                GdkDisplay* display = gdkWindow ? gdk_window_get_display(gdkWindow) : nullptr;
                GdkMonitor* monitor = display ? gdk_display_get_monitor_at_window(display, gdkWindow) : nullptr;
                if (monitor && monitor != win->lastMonitor) {
                    win->lastMonitor = monitor;
                    const char* monitorName = gdk_monitor_get_model(monitor);
                    g_debug("Window moved to monitor \"%s\"", monitorName);
                    win->setDPI();
                }
                if (event && event->type == GDK_CONFIGURE) {
                    const int w = reinterpret_cast<GdkEventConfigure*>(event)->width;
                    if (w > 100) {
                        win->applyHeaderCompactForWindowWidth(w);
                    }
                }
                return false;
            }),
            this);
    g_signal_connect(
            this->window, "size-allocate",
            G_CALLBACK(+[](GtkWidget*, GtkAllocation* alloc, gpointer self) {
                if (alloc && alloc->width > 100) {
                    auto* win = static_cast<MainWindow*>(self);
                    win->applyHeaderCompactForWindowWidth(alloc->width);
                    win->updateSearchCardOffset();
                    if (win->rightAiDrawerVisible && win->rightAiRelayoutIdleId == 0 &&
                        std::abs(alloc->width - win->lastRightAiRelayoutWinW) >= 4) {
                        win->rightAiRelayoutIdleId = g_idle_add(
                                +[](gpointer sp) -> gboolean {
                                    auto* w = static_cast<MainWindow*>(sp);
                                    w->rightAiRelayoutIdleId = 0;
                                    if (!w->rightAiDrawerVisible || w->isDestroying) {
                                        return G_SOURCE_REMOVE;
                                    }
                                    if (w->rightAiClosingAnim) {
                                        return G_SOURCE_REMOVE;
                                    }
                                    if (w->rightAiAnimating) {
                                        const int curWinW = w->window ? gtk_widget_get_allocated_width(w->window) : 0;
                                        if (curWinW > 100 &&
                                            w->computeAiLayoutTierForWidth(curWinW) == w->rightAiLayoutTier) {
                                            w->pendingRightAiRelayout = true;
                                            return G_SOURCE_REMOVE;
                                        }
                                    }
                                    w->syncRightAiResponsiveLayout(true);
                                    return G_SOURCE_REMOVE;
                                },
                                win);
                    }
                    // Protect narrow/low-res windows so a wide saved sidebar never swallows the PDF canvas
                    if (win->sidebarVisible && win->panedContainerWidget &&
                        alloc->width < StudioDpi::dp(960.0, win->window)) {
                        GtkPaned* paned = GTK_PANED(win->panedContainerWidget.get());
                        const int maxSideW =
                                std::max(StudioDpi::dp(230.0, win->window), static_cast<int>(alloc->width * 0.44));
                        const int curPos = gtk_paned_get_position(paned);
                        const bool onRight = win->control && win->control->getSettings() &&
                                             win->control->getSettings()->isSidebarOnRight();
                        if (!onRight && curPos > maxSideW) {
                            gtk_paned_set_position(paned, maxSideW);
                        } else if (onRight && (alloc->width - curPos) > maxSideW) {
                            gtk_paned_set_position(paned, std::max(120, alloc->width - maxSideW));
                        }
                    }
                }
            }),
            this);

    // "watch over" all key events (modal sheet interception + Escape Focus Mode + Ctrl+Shift+F)
    auto keyPropagate = +[](GtkWidget* w, GdkEvent* e, gpointer selfPtr) -> gboolean {
        auto* win = static_cast<MainWindow*>(selfPtr);
#ifdef _WIN32
        if (win && e && e->type == GDK_KEY_PRESS) {
            auto* key = reinterpret_cast<GdkEventKey*>(e);
            const bool superDown = (key->state & GDK_SUPER_MASK) != 0;
            const bool otherMods = (key->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SHIFT_MASK)) != 0;
            if (superDown && !otherMods) {
                unsigned long vk = 0;
                if (key->keyval == GDK_KEY_Left) vk = VK_LEFT;
                else if (key->keyval == GDK_KEY_Right) vk = VK_RIGHT;
                else if (key->keyval == GDK_KEY_Up) vk = VK_UP;
                else if (key->keyval == GDK_KEY_Down) vk = VK_DOWN;
                if (vk != 0) {
                    win->handleWin32SnapHotkey(vk);
                    return TRUE;
                }
            }
        }
#endif
        if (win && win->isModalSheetActive()) {
            if (e && e->type == GDK_KEY_PRESS) {
                auto* key = reinterpret_cast<GdkEventKey*>(e);
                if (key->keyval == GDK_KEY_Escape) {
                    if (win->modalHasCancel) {
                        win->dismissModalSheet(win->modalCancelResponse);
                    }
                    return TRUE;
                }
                if (key->keyval == GDK_KEY_Tab || key->keyval == GDK_KEY_ISO_Left_Tab) {
                    GtkWidget* focused = gtk_window_get_focus(GTK_WINDOW(w));
                    if (focused && gtk_widget_get_realized(focused) && gtk_widget_get_mapped(focused)) {
                        return gtk_window_propagate_key_event(GTK_WINDOW(w), key);
                    }
                    return FALSE;
                }
                if (key->keyval == GDK_KEY_Return || key->keyval == GDK_KEY_KP_Enter) {
                    GtkWidget* focused = gtk_window_get_focus(GTK_WINDOW(w));
                    if (focused && GTK_IS_BUTTON(focused) && win->modalCardBox &&
                        gtk_widget_is_ancestor(focused, win->modalCardBox)) {
                        gtk_button_clicked(GTK_BUTTON(focused));
                    } else if (win->modalHasDefault) {
                        win->dismissModalSheet(win->modalDefaultResponse);
                    }
                    return TRUE;
                }
            }
            return TRUE;
        }
        if (e && e->type == GDK_KEY_PRESS && win) {
            auto* key = reinterpret_cast<GdkEventKey*>(e);
            const GdkModifierType mods = static_cast<GdkModifierType>(key->state & gtk_accelerator_get_default_mod_mask());
            GtkWidget* focused = gtk_window_get_focus(GTK_WINDOW(w));
            const bool searchOpen = win->searchBarRevealer &&
                                    gtk_revealer_get_reveal_child(GTK_REVEALER(win->searchBarRevealer));
            const bool textEditorOpen = win->xournal && win->xournal->getTextEditor() != nullptr;
            const bool widgetEditableFocused =
                    focused && (GTK_IS_EDITABLE(focused) ||
                                (GTK_IS_TEXT_VIEW(focused) &&
                                 gtk_text_view_get_editable(GTK_TEXT_VIEW(focused)) && !textEditorOpen));
            const bool editableActive = widgetEditableFocused || textEditorOpen;
            GtkWidget* canvasW = win->xournal ? win->xournal->getWidget() : nullptr;
            const bool canvasFocused =
                    !editableActive &&
                    (!focused || (canvasW && (focused == canvasW || gtk_widget_is_ancestor(focused, canvasW))));
            if (key->keyval == GDK_KEY_Escape && mods == 0) {
#ifdef _WIN32
                if (win->isWin32SnapFlyoutVisible()) {
                    win->hideSnapLayoutFlyout();
                    return TRUE;
                }
#endif
                if (win->control && win->control->isEyedropperActive()) {
                    win->control->cancelEyedropper();
                    return TRUE;
                }
                if (win->isAiRegionCaptureMode()) {
                    win->cancelAiRegionCaptureMode();
                    return TRUE;
                }
                // Let IME preedit consume Escape before closing search bar / AI panel
                if (widgetEditableFocused && gtk_widget_get_realized(focused) && gtk_widget_get_mapped(focused)) {
                    if (gtk_window_propagate_key_event(GTK_WINDOW(w), key)) {
                        return TRUE;
                    }
                }
                if (searchOpen && !textEditorOpen && win->control && win->control->getSearchBar()) {
                    win->control->getSearchBar()->showSearchBar(false);
                    return TRUE;
                }
                if (win->isPageOverviewVisible()) {
                    win->setPageOverviewVisible(false);
                    return TRUE;
                }
                if (win->translatePopover && win->translatePopover->isVisible()) {
                    win->translatePopover->hide();
                    return TRUE;
                }
                if (win->pdfFloatingToolBox && win->pdfFloatingToolBox->hasSelection()) {
                    win->pdfFloatingToolBox->userCancelSelection();
                    if (win->xournal && win->xournal->getWidget()) {
                        gtk_widget_queue_draw(win->xournal->getWidget());
                    }
                    return TRUE;
                }
                if (win->xournal && win->xournal->getSelection()) {
                    win->xournal->clearSelection();
                    return TRUE;
                }
                if (win->miniInkVisible) {
                    win->hideMiniInkBar(false);
                    return TRUE;
                }
                if (!editableActive && win->control && win->control->getToolHandler()) {
                    ToolHandler* th = win->control->getToolHandler();
                    // Priority 1: turn off virtual drafting instruments (Setsquare / Compass)
                    if (win->control->getGeometryTool() != nullptr) {
                        win->control->getActionDatabase()->fireChangeActionState(Action::SETSQUARE, false);
                        win->control->getActionDatabase()->fireChangeActionState(Action::COMPASS, false);
                        return TRUE;
                    }
                    // Priority 2: exit ANY active geometric/recognizer drawing mode (not just straight line!)
                    if ((th->getToolType() == TOOL_PEN || th->getToolType() == TOOL_HIGHLIGHTER) &&
                        th->getDrawingType(SelectedTool::toolbar) != DRAWING_TYPE_DEFAULT) {
                        win->control->setToolDrawingType(DRAWING_TYPE_DEFAULT);
                        ToolButton::queueRepaintStationeryIcons();
                        return TRUE;
                    }
                }
                if (!editableActive && (win->focusMode || win->gtkFullscreenRequested)) {
                    if (win->gtkFullscreenRequested) {
                        if (win->control) {
                            win->control->setFullscreen(false);
                        } else {
                            win->setFullscreen(false);
                        }
                    }
                    if (win->focusMode) {
                        win->setFocusMode(false);
                    }
                    return TRUE;
                }
            }
            if (mods == GDK_CONTROL_MASK && (key->keyval == GDK_KEY_R || key->keyval == GDK_KEY_r)) {
                if (!editableActive) {
                    win->toggleReaderMode();
                    return TRUE;
                }
            }
            if ((mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) &&
                (key->keyval == GDK_KEY_O || key->keyval == GDK_KEY_o)) {
                if (!editableActive) {
                    if (win->isOcrRegionCaptureMode()) {
                        win->cancelAiRegionCaptureMode();
                    } else {
                        win->startOcrRegionCaptureMode();
                    }
                    return TRUE;
                }
            }
            if ((mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) &&
                (key->keyval == GDK_KEY_D || key->keyval == GDK_KEY_d)) {
                if (!editableActive) {
                    win->toggleDarkTheme();
                    win->showQuickToolToast(win->isDarkTheme() ? "已切换至深色主题" : "已切换至浅色主题",
                                            Color{0xFF295FCFU}, false);
                    return TRUE;
                }
            }
            if (mods == 0 && (key->keyval == GDK_KEY_e || key->keyval == GDK_KEY_E)) {
                if (!editableActive) {
                    win->togglePenEraserShortcut();
                    return TRUE;
                }
            }
            if (mods == 0 && (key->keyval == GDK_KEY_I || key->keyval == GDK_KEY_i)) {
                if (canvasFocused && win->control) {
                    if (win->control->isEyedropperActive()) {
                        win->control->cancelEyedropper();
                    } else {
                        win->control->startCanvasEyedropper();
                    }
                    return TRUE;
                }
            }
            if (mods == GDK_MOD1_MASK && key->keyval == GDK_KEY_Left) {
                if (win->control && win->control->getNavigationHistory() &&
                    win->control->getNavigationHistory()->canNavigate(-1)) {
                    win->control->getNavigationHistory()->navigate(-1);
                    return TRUE;
                }
            }
            if (mods == GDK_MOD1_MASK && key->keyval == GDK_KEY_Right) {
                if (win->control && win->control->getNavigationHistory() &&
                    win->control->getNavigationHistory()->canNavigate(1)) {
                    win->control->getNavigationHistory()->navigate(1);
                    return TRUE;
                }
            }
            if (mods == GDK_CONTROL_MASK && (key->keyval == GDK_KEY_J || key->keyval == GDK_KEY_j)) {
                if (!editableActive && win->translatePopover) {
                    if (win->translatePopover->isVisible()) {
                        win->translatePopover->hide();
                    } else {
                        win->translatePopover->showAiHome();
                    }
                    return TRUE;
                }
            }
            if ((mods == 0 || mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) &&
                (key->keyval == GDK_KEY_Q || key->keyval == GDK_KEY_q)) {
                const bool textEditorOpen = win->xournal && win->xournal->getTextEditor() != nullptr;
                const bool editableActive =
                        (focused && (GTK_IS_EDITABLE(focused) || GTK_IS_TEXT_VIEW(focused))) || textEditorOpen;
                if (!editableActive && win->pdfFloatingToolBox && win->pdfFloatingToolBox->hasSelection()) {
                    if (win->pdfFloatingToolBox->triggerAskAi()) {
                        return TRUE;
                    }
                }
            }
            if (mods == 0 && (key->keyval == GDK_KEY_bracketleft || key->keyval == GDK_KEY_bracketright)) {
                if (canvasFocused && win->control && win->control->getToolHandler()) {
                    ToolHandler* th = win->control->getToolHandler();
                    const ToolType tt = th->getToolType();
                    if (tt == TOOL_PEN || tt == TOOL_HIGHLIGHTER || tt == TOOL_ERASER) {
                        const int curSz = static_cast<int>(th->getSize());
                        const int delta = (key->keyval == GDK_KEY_bracketright) ? 1 : -1;
                        const int nextSz = std::clamp(curSz + delta, static_cast<int>(TOOL_SIZE_VERY_FINE),
                                                      static_cast<int>(TOOL_SIZE_VERY_THICK));
                        if (nextSz != curSz) {
                            const auto sz = static_cast<ToolSize>(nextSz);
                            th->setSize(sz);
                            win->control->getActionDatabase()->fireChangeActionState(Action::TOOL_SIZE, sz);
                            ToolButton::queueRepaintThicknessButtons();
                            if (win->xournal && win->xournal->getCursor()) {
                                win->xournal->getCursor()->updateCursor();
                            }
                        }
                        return TRUE;
                    }
                }
            }
            if ((mods == 0 || mods == GDK_CONTROL_MASK) && (key->keyval == GDK_KEY_T || key->keyval == GDK_KEY_t)) {
                const bool textEditorOpen = win->xournal && win->xournal->getTextEditor() != nullptr;
                const bool editableActive =
                        (focused && (GTK_IS_EDITABLE(focused) || GTK_IS_TEXT_VIEW(focused))) || textEditorOpen;
                if (!editableActive && win->pdfFloatingToolBox && win->pdfFloatingToolBox->hasSelection()) {
                    if (win->pdfFloatingToolBox->triggerTranslate()) {
                        return TRUE;
                    }
                }
            }
            if (mods == 0 && key->keyval >= GDK_KEY_1 && key->keyval <= GDK_KEY_4) {
                if (!win->isReaderMode() && canvasFocused) {
                    win->applyFavoritePenSlot(static_cast<size_t>(key->keyval - GDK_KEY_1));
                    return TRUE;
                }
            }
            if (key->keyval == GDK_KEY_space && mods == 0) {
                if (canvasFocused && !win->isAiRegionCaptureMode()) {
                    if (!win->spacePanHeld) {
                        win->spacePanHeld = true;
                        win->spacePanUsedDrag = false;
                        if (win->xournal && win->xournal->getWidget()) {
                            if (GdkWindow* gw = gtk_widget_get_window(win->xournal->getWidget())) {
                                if (GdkCursor* grab = gdk_cursor_new_from_name(
                                            gtk_widget_get_display(win->xournal->getWidget()), "grab")) {
                                    gdk_window_set_cursor(gw, grab);
                                    g_object_unref(grab);
                                }
                            }
                        }
                    }
                    return TRUE;
                }
            }
            if (mods == GDK_CONTROL_MASK && (key->keyval == GDK_KEY_F || key->keyval == GDK_KEY_f)) {
                if (win->control && win->control->getSearchBar()) {
                    win->control->getSearchBar()->showSearchBar(true);
                    return TRUE;
                }
            }
            if ((mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) &&
                (key->keyval == GDK_KEY_F || key->keyval == GDK_KEY_f)) {
                win->toggleFocusMode();
                return TRUE;
            }
            if (widgetEditableFocused) {
                if (gtk_widget_get_realized(focused) && gtk_widget_get_mapped(focused)) {
                    return gtk_window_propagate_key_event(GTK_WINDOW(w), key);
                }
                return FALSE;
            }
        }
        return FALSE;
    };
    g_signal_connect(this->window, "key-press-event", G_CALLBACK(keyPropagate), this);
    g_signal_connect(this->window, "key-release-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEvent* e, gpointer selfPtr) -> gboolean {
                         if (e && e->type == GDK_KEY_RELEASE) {
                             auto* key = reinterpret_cast<GdkEventKey*>(e);
                             if (key->keyval == GDK_KEY_space) {
                                 auto* self = static_cast<MainWindow*>(selfPtr);
                                 const bool shortTapInReader =
                                         self->isReaderMode() && self->spacePanHeld && !self->spacePanUsedDrag;
                                 self->releaseSpacePan();
                                 if (shortTapInReader && self->xournal && self->xournal->getLayout() &&
                                     self->xournal->getWidget()) {
                                     if (GtkWidget* parent = gtk_widget_get_parent(self->xournal->getWidget())) {
                                         GtkAllocation alloc{};
                                         gtk_widget_get_allocation(parent, &alloc);
                                         const int stepH = std::max(120, alloc.height - 48);
                                         auto* layout = self->xournal->getLayout();
                                         const auto r = layout->getVisibleRect();
                                         layout->smoothScrollAbs(r.x, r.y + stepH, 210);
                                     }
                                 }
                             }
                         }
                         return FALSE;
                     }),
                     this);
    g_signal_connect(this->window, "focus-out-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventFocus*, gpointer selfPtr) -> gboolean {
                         auto* self = static_cast<MainWindow*>(selfPtr);
                         self->releaseSpacePan();
                         self->hideSnapLayoutFlyout();
                         return FALSE;
                     }),
                     this);
    g_signal_connect(this->window, "set-focus",
                     G_CALLBACK(+[](GtkWidget*, GtkWidget* newFocus, gpointer selfPtr) {
                         auto* self = static_cast<MainWindow*>(selfPtr);
                         GtkWidget* cw = self->xournal ? self->xournal->getWidget() : nullptr;
                         if (newFocus && (!cw || (newFocus != cw && !gtk_widget_is_ancestor(newFocus, cw)))) {
                             self->releaseSpacePan();
                         }
                     }),
                     this);

    g_signal_connect_after(this->window, "realize",
                           G_CALLBACK(+[](GtkWidget*, gpointer self) {
                               auto* win = static_cast<MainWindow*>(self);
                               win->syncImeForFocus();
                               syncWin32ImmersiveDarkTitleBar(win->window, win->darkMode);
                               win->installWin32BorderlessSubclass();
                               win->handleDpiChanged();
                           }),
                           this);
    g_signal_connect(this->window, "focus-in-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer self) -> gboolean {
                         static_cast<MainWindow*>(self)->syncImeForFocus();
                         return FALSE;
                     }),
                     this);
    auto onSetFocus = +[](GtkWindow*, GtkWidget* newFocus, gpointer self) {
        auto* win = static_cast<MainWindow*>(self);
        if (g_get_monotonic_time() < win->searchFocusGuardUntilUs && win->searchBarRevealer &&
            gtk_revealer_get_reveal_child(GTK_REVEALER(win->searchBarRevealer))) {
            GtkWidget* entry = win->get("searchTextField");
            const bool isOtherEditable =
                    newFocus && newFocus != entry && (GTK_IS_EDITABLE(newFocus) || GTK_IS_TEXT_VIEW(newFocus));
            if (entry && newFocus != entry && !isOtherEditable && gtk_widget_get_mapped(entry) &&
                gtk_widget_get_visible(entry)) {
                win->syncImeForFocus(true, entry);
                struct GuardRestoreCtx {
                    MainWindow* win;
                    std::weak_ptr<bool> alive;
                    GtkWidget* revealer;
                    GtkWidget* entry;
                };
                auto* ctx = new GuardRestoreCtx{win, win->aliveToken, win->searchBarRevealer, entry};
                g_object_ref(ctx->revealer);
                g_object_ref(ctx->entry);
                auto onGuardRestore = +[](gpointer p) -> gboolean {
                    auto* c = static_cast<GuardRestoreCtx*>(p);
                    if (auto alive = c->alive.lock(); alive && *alive && !c->win->isDestroying &&
                        g_get_monotonic_time() < c->win->searchFocusGuardUntilUs &&
                        gtk_revealer_get_reveal_child(GTK_REVEALER(c->revealer)) &&
                        gtk_widget_get_mapped(c->entry)) {
                        c->win->syncImeForFocus(true, c->entry);
                        gtk_widget_grab_focus(c->entry);
                        gtk_editable_set_position(GTK_EDITABLE(c->entry), -1);
                    }
                    g_object_unref(c->revealer);
                    g_object_unref(c->entry);
                    delete c;
                    return G_SOURCE_REMOVE;
                };
                g_idle_add(onGuardRestore, ctx);
                return;
            }
        }
        win->syncImeForFocus(std::nullopt, newFocus);
    };
    g_signal_connect(this->window, "set-focus", G_CALLBACK(onSetFocus), this);

    updateScrollbarSidebarPosition();

    gtk_window_set_default_size(GTK_WINDOW(this->window), control->getSettings()->getMainWndWidth(),
                                control->getSettings()->getMainWndHeight());

    if (control->getSettings()->isMainWndMaximized()) {
        gtk_window_maximize(GTK_WINDOW(this->window));
    } else {
        gtk_window_unmaximize(GTK_WINDOW(this->window));
    }

    Util::execInUiThread([=]() {
        // Execute after the window is visible, else the check won't work
        control->setShowMenubar(control->getSettings()->isMenubarVisible());
    });

    // Drag and Drop
    g_signal_connect(this->window, "drag-data-received", G_CALLBACK(dragDataRecived), this);

    gtk_drag_dest_set(this->window, GTK_DEST_DEFAULT_ALL, nullptr, 0, GDK_ACTION_COPY);
    gtk_drag_dest_add_uri_targets(this->window);
    gtk_drag_dest_add_image_targets(this->window);
    gtk_drag_dest_add_text_targets(this->window);

    g_signal_connect(gtk_widget_get_settings(this->window), "notify::gtk-theme-name", G_CALLBACK(themeCallback), this);
    g_signal_connect(gtk_widget_get_settings(this->window), "notify::gtk-application-prefer-dark-theme",
                     G_CALLBACK(themeCallback), this);

    updateColorscheme();

    g_activeMainWindow = this;
    XojMsgBox::setCustomSheetHandler(&MainWindow::handleCustomSheetRequest);
    XojMsgBox::setPopupWindowStyler(&ModernDialogStyler::apply);
}

void MainWindow::populate(GladeSearchpath* gladeSearchPath) {

    toolbar->populate(gladeSearchPath);
    menubar->populate(gladeSearchPath, this);

    // Mount the optional classic menubar inside mainBox *below* the frameless 48px header bar
    // so it never pushes the custom titlebar / window controls down.
    if (GtkWidget* mainBox = get("mainBox"); mainBox && GTK_IS_BOX(mainBox) && !this->appMenubarRevealer) {
        gtk_application_window_set_show_menubar(GTK_APPLICATION_WINDOW(this->window), FALSE);
        GtkWidget* bar = gtk_menu_bar_new_from_model(menubar->getModel());
        gtk_style_context_add_class(gtk_widget_get_style_context(bar), "classic-embedded-menubar");
        this->appMenubarRevealer = gtk_revealer_new();
        gtk_revealer_set_transition_type(GTK_REVEALER(this->appMenubarRevealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
        gtk_revealer_set_transition_duration(GTK_REVEALER(this->appMenubarRevealer), 150);
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->appMenubarRevealer), FALSE);
        gtk_container_add(GTK_CONTAINER(this->appMenubarRevealer), bar);
        gtk_box_pack_start(GTK_BOX(mainBox), this->appMenubarRevealer, FALSE, FALSE, 0);
        gtk_box_reorder_child(GTK_BOX(mainBox), this->appMenubarRevealer, 1);
        gtk_widget_show_all(this->appMenubarRevealer);
    }

    // need to create tool buttons registered in plugins, so they can be added to toolbars
    control->registerPluginToolButtons(this->toolbar.get());

    createToolbar();

    setToolbarVisible(control->getSettings()->isToolbarVisible());
}

GMenuModel* MainWindow::getMenuModel() const { return menubar->getModel(); }

MainWindow::~MainWindow() {
    this->isDestroying = true;
    if (this->aliveToken) {
        *this->aliveToken = false;
    }
    if (this->control) {
        this->control->cancelEyedropper();
    }
    ToolButton::setActiveDashProvider(nullptr);
    ToolButton::setStationeryColorProvider(nullptr);
    ToolButton::setThicknessPreviewProvider(nullptr);
    // Disconnect signals referencing `this` / `this->control` before any member or GTK subtree tears down.
    auto disconnectFor = [this](GtkWidget* w) {
        if (w && GTK_IS_WIDGET(w)) {
            g_signal_handlers_disconnect_by_data(w, this);
        }
    };
    if (this->window) {
        if (GtkSettings* gs = gtk_widget_get_settings(this->window)) {
            g_signal_handlers_disconnect_by_data(gs, this);
        }
        g_signal_handlers_disconnect_by_data(this->window, this);
        if (this->control) {
            g_signal_handlers_disconnect_by_data(this->window, this->control);
        }
        g_object_set_data(G_OBJECT(this->window), "xopp-control", nullptr);
    }
    disconnectFor(this->rightAiPaned);
    disconnectFor(GTK_WIDGET(this->canvasOverlayWidget));
    disconnectFor(this->modeSegmentArea);
    disconnectFor(this->modeSegmentEventBox);
    disconnectFor(this->miniInkEventBox);
    disconnectFor(this->winXournal);
    uninstallWin32BorderlessSubclass();
    if (this->darkPopupCssProvider) {
        GdkScreen* screen = this->window ? gtk_widget_get_screen(this->window) : gdk_screen_get_default();
        if (screen) {
            gtk_style_context_remove_provider_for_screen(screen, GTK_STYLE_PROVIDER(this->darkPopupCssProvider));
        }
        g_clear_object(&this->darkPopupCssProvider);
    }
    if (this->insertToolsPopover && GTK_IS_WIDGET(this->insertToolsPopover)) {
        gtk_popover_popdown(GTK_POPOVER(this->insertToolsPopover));
        gtk_popover_set_relative_to(GTK_POPOVER(this->insertToolsPopover), nullptr);
        gtk_widget_destroy(this->insertToolsPopover);
        g_object_unref(this->insertToolsPopover);
        this->insertToolsPopover = nullptr;
    }
    if (this->newWindowPopover) {
        gtk_widget_destroy(this->newWindowPopover);
        this->newWindowPopover = nullptr;
    }
    if (g_activeMainWindow == this) {
        XojMsgBox::setCustomSheetHandler(nullptr);
        XojMsgBox::setPopupWindowStyler(nullptr);
        g_activeMainWindow = nullptr;
    }
    if (this->pillResizeIdleId != 0) {
        g_source_remove(this->pillResizeIdleId);
        this->pillResizeIdleId = 0;
    }
    if (this->rightAiRelayoutIdleId != 0) {
        g_source_remove(this->rightAiRelayoutIdleId);
        this->rightAiRelayoutIdleId = 0;
    }
    if (this->miniInkAutoHideTimerId != 0) {
        g_source_remove(this->miniInkAutoHideTimerId);
        this->miniInkAutoHideTimerId = 0;
    }
    if (this->favLongPressTimerId != 0) {
        g_source_remove(this->favLongPressTimerId);
        this->favLongPressTimerId = 0;
    }
    if (this->jumpBackHideTimerId != 0) {
        g_source_remove(this->jumpBackHideTimerId);
        this->jumpBackHideTimerId = 0;
    }
    if (this->lassoHAdj) {
        if (this->lassoHAdjId != 0 && g_signal_handler_is_connected(this->lassoHAdj, this->lassoHAdjId)) {
            g_signal_handler_disconnect(this->lassoHAdj, this->lassoHAdjId);
        }
        g_object_unref(this->lassoHAdj);
        this->lassoHAdj = nullptr;
        this->lassoHAdjId = 0;
    }
    if (this->lassoVAdj) {
        if (this->lassoVAdjId != 0 && g_signal_handler_is_connected(this->lassoVAdj, this->lassoVAdjId)) {
            g_signal_handler_disconnect(this->lassoVAdj, this->lassoVAdjId);
        }
        g_object_unref(this->lassoVAdj);
        this->lassoVAdj = nullptr;
        this->lassoVAdjId = 0;
    }
    stopSidebarAnimation();
    stopRightAiAnimation();
    if (this->control && this->control->getZoomControl()) {
        this->control->getZoomControl()->stopZoomAnimation();
    }
    stopTopPillSlideAnim();
    stopMiniInkAnim();
    stopMiniBarInnerAnim();
    stopModeSegAnimations();
    stopTargetPulse();
    stopLassoAiAnim();
    stopThemeRevealAnimation();
    stopThemeGlyphAnimation();
    stopToolToastAnimation();
    stopModalSheetAnimation();
    if (this->btnHeaderAiLongPressTimerId != 0) {
        g_source_remove(this->btnHeaderAiLongPressTimerId);
        this->btnHeaderAiLongPressTimerId = 0;
    }
    for (size_t i = 0; i < 4; ++i) {
        if (this->favPenTickIds[i] != 0 && this->favPenAreas[i] && GTK_IS_WIDGET(this->favPenAreas[i]) &&
            !gtk_widget_in_destruction(this->favPenAreas[i])) {
            gtk_widget_remove_tick_callback(this->favPenAreas[i], this->favPenTickIds[i]);
        }
        this->favPenTickIds[i] = 0;
    }
    // Release overlay children in safe reverse order before GTK tears down the toplevel window
    this->pageGridOverview.reset();
    if (this->translatePopover) {
        this->translatePopover->prepareForShutdown();
        this->translatePopover.reset();
    }
    this->rightAiPanelWidget = nullptr;
    this->lassoAiPillBox = nullptr;
    this->pdfFloatingToolBox.reset();
    this->floatingHud.reset();
    // Destroy the GTK window while MainWindow's own members are still alive (GladeGui::~GladeGui is then a no-op).
    this->destroyWindow();
}

struct ThemeProperties {
    bool dark;
    bool darkSuffix;
    std::string rootname;  ///< Name without any putative -dark suffix
};
static ThemeProperties getThemeProperties(GtkWidget* w) {
    xoj::util::OwnedCString name;
    [[maybe_unused]] bool useEnv = false;
    // Gtk prioritizes GTK_THEME over GtkSettings content
    // cf https://gitlab.gnome.org/GNOME/gtk/blob/90d84a2af8b367bd5a5312b3fa3b67563462c0ef/gtk/gtksettings.c#L1567-L1622
    if (auto* p = g_getenv("GTK_THEME")) {
        *(name.contentReplacer()) = g_strdup(p);
        useEnv = true;
    } else {
        g_object_get(gtk_widget_get_settings(w), "gtk-theme-name", name.contentReplacer(), nullptr);
    }

    // Try to figure out if the theme is dark or light
    // Some themes handle their dark variant via "gtk-application-prefer-dark-theme" while other just append "-dark"
    const std::regex nameparser("([a-zA-Z0-9_\\.-]+?)([:-][dD]ark)?");
    std::cmatch sm;
    std::regex_match(name.get(), sm, nameparser);

    ThemeProperties props;
    if (sm.size() < 3) {
        g_warning("Fails to extract theme root name from: \"%s\"", name.get());
        props.rootname = name.get();
        props.darkSuffix = false;
    } else {
        props.rootname = sm[1];
        props.darkSuffix = sm[2].length() > 0;
    }
    gboolean dark = false;

#ifdef __APPLE__
    if (!useEnv) {
        CFStringRef interfaceStyle =
                (CFStringRef)CFPreferencesCopyAppValue(CFSTR("AppleInterfaceStyle"), kCFPreferencesCurrentApplication);
        if (interfaceStyle) {
            char buffer[128];
            if (CFStringGetCString(interfaceStyle, buffer, sizeof(buffer), kCFStringEncodingUTF8)) {
                std::string style = buffer;
                if (auto pos = style.find("Dark"); pos != std::string::npos) {
                    dark = true;
                }
            }
        }
    }
#else
    g_object_get(gtk_widget_get_settings(w), "gtk-application-prefer-dark-theme", &dark, nullptr);
#endif

    g_debug("Extracted theme info: Name = %s, rootname = %s, dark = %s", name.get(), props.rootname.c_str(),
            dark ? "true" : "false");

    props.dark = props.darkSuffix || dark;  // Some themes handle their dark variant via this setting

    return props;
}

void MainWindow::updateColorscheme() {
    g_signal_handlers_block_by_func(gtk_widget_get_settings(this->window),
                                    reinterpret_cast<gpointer>(G_CALLBACK(themeCallback)), this);
    auto variant = control->getSettings()->getThemeVariant();
    if (variant == THEME_VARIANT_USE_SYSTEM) {
        gtk_settings_reset_property(gtk_widget_get_settings(this->window), "gtk-application-prefer-dark-theme");
        if (modifiedGtkSettingsTheme) {
            // Some bug in Gtk makes an infinite loop despite us blocking the signals
            gtk_settings_reset_property(gtk_widget_get_settings(this->window), "gtk-theme-name");
            modifiedGtkSettingsTheme = false;
        }
    }
    auto props = getThemeProperties(this->window);

    this->darkMode = (props.dark && variant != THEME_VARIANT_FORCE_LIGHT) || variant == THEME_VARIANT_FORCE_DARK;

    // Set up icons
    {
        const auto uiPath = this->getGladeSearchPath()->getFirstSearchPath();
        const auto lightColorIcons = (uiPath / "iconsColor-light");
        const auto darkColorIcons = (uiPath / "iconsColor-dark");
        const auto lightLucideIcons = (uiPath / "iconsLucide-light");
        const auto darkLucideIcons = (uiPath / "iconsLucide-dark");

        // icon load order from lowest priority to highest priority
        std::vector<fs::path> iconLoadOrder = {};
        const auto chosenTheme = control->getSettings()->getIconTheme();
        switch (chosenTheme) {
            case ICON_THEME_COLOR:
                iconLoadOrder = {darkLucideIcons, lightLucideIcons, darkColorIcons, lightColorIcons};
                break;
            case ICON_THEME_LUCIDE:
                iconLoadOrder = {darkColorIcons, lightColorIcons, darkLucideIcons, lightLucideIcons};
                break;
            default:
                g_message("Unknown icon theme!");
        }

        if (this->darkMode) {
            for (size_t i = 0; 2 * i + 1 < iconLoadOrder.size(); ++i) {
                std::swap(iconLoadOrder[2 * i], iconLoadOrder[2 * i + 1]);
            }
        }

        for (auto& p: iconLoadOrder) {
            gtk_icon_theme_prepend_search_path(gtk_icon_theme_get_default(), char_cast(p.u8string().c_str()));
        }
    }

    GtkStyleContext* context = gtk_widget_get_style_context(GTK_WIDGET(this->window));

    if (this->darkMode) {
        gtk_style_context_add_class(context, "darkMode");
        g_object_set(gtk_widget_get_settings(this->window), "gtk-application-prefer-dark-theme", true, nullptr);
        if (!this->darkPopupCssProvider) {
            this->darkPopupCssProvider = gtk_css_provider_new();
            static constexpr const char* kDarkPopupCss = R"CSS(
menu,
.context-menu,
menubar menu {
    background-color: #222834;
    border: 1px solid #364054;
    color: #E5ECF6;
}
menu menuitem,
menubar menu menuitem {
    color: #E5ECF6;
}
menu menuitem:hover,
menubar menu menuitem:hover {
    background-color: rgba(153, 188, 255, 0.16);
    color: #FFFFFF;
}
menu menuitem:disabled,
menubar menu menuitem:disabled {
    color: #64748B;
}
menu separator {
    background-color: #343E50;
}
menu menuitem check,
menu menuitem radio {
    border-color: #4B5870;
    background-color: #1D2330;
}
menu menuitem check:checked,
menu menuitem:hover check:checked,
menu menuitem radio:checked,
menu menuitem:hover radio:checked {
    background-color: #3B71E0;
    border-color: #3B71E0;
    color: #FFFFFF;
}
tooltip,
tooltip.background {
    background-color: #1E2430;
    border: 1px solid #364054;
    color: #E5ECF6;
}
)CSS";
            gtk_css_provider_load_from_data(this->darkPopupCssProvider, kDarkPopupCss, -1, nullptr);
        }
        if (GdkScreen* screen = gtk_widget_get_screen(this->window)) {
            gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(this->darkPopupCssProvider),
                                                      GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 2);
        }
    } else {
        gtk_style_context_remove_class(context, "darkMode");
        if (this->darkPopupCssProvider) {
            if (GdkScreen* screen = gtk_widget_get_screen(this->window)) {
                gtk_style_context_remove_provider_for_screen(screen, GTK_STYLE_PROVIDER(this->darkPopupCssProvider));
            }
        }
        g_object_set(gtk_widget_get_settings(this->window), "gtk-application-prefer-dark-theme", false, nullptr);
        if (props.darkSuffix) {  // The active theme is all dark. Remove the trailing "-dark"
            g_object_set(gtk_widget_get_settings(this->window), "gtk-theme-name", props.rootname.c_str(), nullptr);
            modifiedGtkSettingsTheme = true;
        }
    }

    {
        gchar* name = nullptr;
        g_object_get(gtk_widget_get_settings(this->window), "gtk-theme-name", &name, nullptr);
        g_debug("Theme name: %s", name);
        g_debug("Modified in GtkSettings: %s", modifiedGtkSettingsTheme ? "true" : "false");
        g_free(name);
        gboolean gtkdark = true;
        g_object_get(gtk_widget_get_settings(this->window), "gtk-application-prefer-dark-theme", &gtkdark, nullptr);
        g_debug("Theme variant: %s", gtkdark ? "dark" : "light");
        g_debug("Icon theme: %s", iconThemeToString(control->getSettings()->getIconTheme()));
    }
    g_signal_handlers_unblock_by_func(gtk_widget_get_settings(this->window), reinterpret_cast<gpointer>(themeCallback),
                                      this);

    if (this->winXournal) {
        gtk_widget_queue_draw(this->winXournal);
    }
    if (this->xournal && this->xournal->getWidget()) {
        gtk_widget_queue_draw(this->xournal->getWidget());
    }
    if (this->modeToggleIconArea) {
        gtk_widget_queue_draw(this->modeToggleIconArea);
    }
    if (this->themeToggleIconArea) {
        if (!this->themeGlyphInitialized || isReduceMotionEnabled()) {
            this->themeGlyphInitialized = true;
            stopThemeGlyphAnimation();
            this->themeGlyphProgress = this->darkMode ? 1.0 : 0.0;
            this->themeGlyphTarget = this->themeGlyphProgress;
            gtk_widget_queue_draw(this->themeToggleIconArea);
        } else {
            startThemeGlyphAnimation(this->darkMode);
        }
    }
    if (this->menuToggleIconArea) {
        gtk_widget_queue_draw(this->menuToggleIconArea);
    }
    if (this->focusToggleIconArea) {
        gtk_widget_queue_draw(this->focusToggleIconArea);
    }
    if (this->searchIconArea) {
        gtk_widget_queue_draw(this->searchIconArea);
    }
    if (this->brandIconArea) {
        gtk_widget_queue_draw(this->brandIconArea);
    }
    if (this->sidebarToggleIconArea) {
        gtk_widget_queue_draw(this->sidebarToggleIconArea);
    }
    if (this->saveStatusIconArea) {
        gtk_widget_queue_draw(this->saveStatusIconArea);
    }
    if (this->undoIconArea) {
        gtk_widget_queue_draw(this->undoIconArea);
    }
    if (this->redoIconArea) {
        gtk_widget_queue_draw(this->redoIconArea);
    }
    if (this->docTabCard) {
        gtk_widget_queue_draw(this->docTabCard);
    }
    if (this->docTabIconArea) {
        gtk_widget_queue_draw(this->docTabIconArea);
    }
    if (this->btnNewWindowPlus) {
        gtk_widget_queue_draw(this->btnNewWindowPlus);
    }
    if (this->winMinBtn) {
        gtk_widget_queue_draw(this->winMinBtn);
    }
    if (this->winMaxBtn) {
        gtk_widget_queue_draw(this->winMaxBtn);
    }
    if (this->winCloseBtn) {
        gtk_widget_queue_draw(this->winCloseBtn);
    }
    if (this->translatePopover) {
        this->translatePopover->refreshThemeColors();
    }
    for (auto& anim: this->toolbarAnimators) {
        anim->queueRedraw();
    }
    syncWin32ImmersiveDarkTitleBar(this->window, this->darkMode);
}

void MainWindow::initXournalWidget() {
    winXournal = gtk_scrolled_window_new();
    g_signal_connect(winXournal, "size-allocate",
                     G_CALLBACK(+[](GtkWidget*, GtkAllocation* alloc, gpointer selfPtr) {
                         if (alloc && alloc->width > 0) {
                             auto* self = static_cast<MainWindow*>(selfPtr);
                             if (self->rightAiAnimating || self->sidebarAnimating) {
                                 return;
                             }
                             self->scheduleTopPillScaleTierForWidth(alloc->width);
                             if (self->floatingHud) {
                                 self->floatingHud->refreshForDpiAndWidth(alloc->width);
                             }
                         }
                     }),
                     this);

    setGtkTouchscreenScrollingForDeviceMapping();

    GtkWidget* boxContents = get("boxContents");
    GtkOverlay* canvasOverlay = GTK_OVERLAY(gtk_overlay_new());
    gtk_widget_set_hexpand(GTK_WIDGET(canvasOverlay), TRUE);
    gtk_widget_set_vexpand(GTK_WIDGET(canvasOverlay), TRUE);
    gtk_container_add(GTK_CONTAINER(canvasOverlay), winXournal);

    // Three-column layout host: [Left Sidebar] | [Center Canvas Overlay] | [Right AI Companion Drawer]
    this->rightAiPaned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_set_name(this->rightAiPaned, "rightAiPaned");
    gtk_paned_set_wide_handle(GTK_PANED(this->rightAiPaned), FALSE);
    gtk_paned_pack1(GTK_PANED(this->rightAiPaned), GTK_WIDGET(canvasOverlay), TRUE, TRUE);

    this->rightAiDrawerBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_name(this->rightAiDrawerBox, "rightAiDrawerBox");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->rightAiDrawerBox), "right-ai-drawer");
    gtk_widget_set_size_request(this->rightAiDrawerBox, StudioDpi::dp(340.0, this->window), -1);
    gtk_paned_pack2(GTK_PANED(this->rightAiPaned), this->rightAiDrawerBox, FALSE, FALSE);
    g_signal_connect(this->rightAiPaned, "notify::position",
                     G_CALLBACK(+[](GObject*, GParamSpec*, gpointer selfPtr) {
                         if (auto* self = static_cast<MainWindow*>(selfPtr)) {
                             self->clampRightAiPanedPosition();
                         }
                     }),
                     this);
    g_signal_connect(this->rightAiPaned, "size-allocate",
                     G_CALLBACK(+[](GtkWidget*, GtkAllocation*, gpointer selfPtr) {
                         if (auto* self = static_cast<MainWindow*>(selfPtr)) {
                             self->clampRightAiPanedPosition();
                         }
                     }),
                     this);
    g_signal_connect(this->rightAiPaned, "button-press-event",
                     G_CALLBACK(+[](GtkWidget* paned, GdkEventButton* ev, gpointer) -> gboolean {
                         if (!ev || !paned) {
                             return FALSE;
                         }
                         GdkDevice* dev = gdk_event_get_source_device(reinterpret_cast<const GdkEvent*>(ev));
                         if (dev && gdk_device_get_source(dev) == GDK_SOURCE_TOUCHSCREEN &&
                             ev->window != gtk_widget_get_window(paned)) {
                             // Swallow touchscreen palm presses on the GtkPaned handle window.
                             return TRUE;
                         }
                         return FALSE;
                     }),
                     this);
    gtk_widget_show(this->rightAiPaned);
    gtk_widget_set_no_show_all(this->rightAiDrawerBox, TRUE);
    gtk_widget_hide(this->rightAiDrawerBox);
    this->rightAiDrawerVisible = false;

    // Overlay host used for OverlayDrawer (640..1099dp) and FullHeightSheet (<640dp)
    // Positioned strictly via canvasOverlay "get-child-position" (zero negative margin Gtk-WARNINGs!)
    this->rightAiOverlayBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_name(this->rightAiOverlayBox, "rightAiOverlayBox");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->rightAiOverlayBox), "right-ai-overlay-drawer");
    gtk_widget_set_hexpand(this->rightAiOverlayBox, FALSE);
    gtk_widget_set_vexpand(this->rightAiOverlayBox, TRUE);
    gtk_overlay_add_overlay(canvasOverlay, this->rightAiOverlayBox);
    gtk_overlay_set_overlay_pass_through(canvasOverlay, this->rightAiOverlayBox, FALSE);
    gtk_widget_set_no_show_all(this->rightAiOverlayBox, TRUE);
    gtk_widget_hide(this->rightAiOverlayBox);
    g_signal_connect(canvasOverlay, "get-child-position", G_CALLBACK(onCanvasOverlayChildPosition), this);

    gtk_box_pack_start(GTK_BOX(boxContents), this->rightAiPaned, TRUE, TRUE, 0);

    // Wrap panelMainContents inside a full-workspace GtkOverlay so PageGridOverview spans 100% width below topbar
    if (this->boxContainerWidget && this->panedContainerWidget &&
        gtk_widget_get_parent(this->panedContainerWidget.get()) == this->boxContainerWidget.get()) {
        GtkOverlay* wsOverlay = GTK_OVERLAY(gtk_overlay_new());
        GtkWidget* panedW = this->panedContainerWidget.get();
        g_object_ref(panedW);
        gtk_container_remove(GTK_CONTAINER(this->boxContainerWidget.get()), panedW);
        gtk_container_add(GTK_CONTAINER(wsOverlay), panedW);
        g_object_unref(panedW);
        gtk_box_pack_start(GTK_BOX(this->boxContainerWidget.get()), GTK_WIDGET(wsOverlay), TRUE, TRUE, 0);
        gtk_widget_show(GTK_WIDGET(wsOverlay));
        this->workspaceOverlayWidget = wsOverlay;

        this->pageGridOverview = std::make_unique<PageGridOverview>(
                this->control, [this]() { this->setPageOverviewVisible(false); });
        GtkWidget* ovW = this->pageGridOverview->getWidget();
        gtk_widget_set_hexpand(ovW, TRUE);
        gtk_widget_set_vexpand(ovW, TRUE);
        gtk_widget_set_halign(ovW, GTK_ALIGN_FILL);
        gtk_widget_set_valign(ovW, GTK_ALIGN_FILL);
        gtk_widget_set_no_show_all(ovW, TRUE);
        gtk_widget_hide(ovW);
        gtk_overlay_add_overlay(wsOverlay, ovW);
        gtk_overlay_set_overlay_pass_through(wsOverlay, ovW, FALSE);
    }
    if (this->topPillShelf && gtk_widget_get_parent(this->topPillShelf) == boxContents) {
        g_object_ref(this->topPillShelf);
        gtk_container_remove(GTK_CONTAINER(boxContents), this->topPillShelf);
        gtk_widget_set_halign(this->topPillShelf, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(this->topPillShelf, GTK_ALIGN_START);
        gtk_widget_set_hexpand(this->topPillShelf, FALSE);
        // Positioned via onCanvasOverlayChildPosition so Float spring drop-in never fights margin_top
        gtk_widget_set_margin_top(this->topPillShelf, 0);
        gtk_overlay_add_overlay(canvasOverlay, this->topPillShelf);
        gtk_widget_show_all(this->topPillShelf);
        gtk_widget_set_no_show_all(this->topPillShelf, TRUE);
        g_object_unref(this->topPillShelf);
    }
    gtk_widget_show(GTK_WIDGET(canvasOverlay));
    this->canvasOverlayWidget = canvasOverlay;
    initLassoAiPill(canvasOverlay);
    // Pure-overlay mini floating ink bar shown during SmartInk writing in Reading mode
    initMiniInkBar(canvasOverlay);

    if (this->floatingHud && this->floatingHud->getWidget() &&
        gtk_widget_get_parent(this->floatingHud->getWidget()) == nullptr) {
        GtkWidget* hudW = this->floatingHud->getWidget();
        gtk_widget_set_halign(hudW, GTK_ALIGN_END);
        gtk_widget_set_valign(hudW, GTK_ALIGN_END);
        gtk_widget_set_hexpand(hudW, FALSE);
        gtk_widget_set_vexpand(hudW, FALSE);
        this->hudDefaultMarginEnd = gtk_widget_get_margin_end(hudW);
        gtk_overlay_add_overlay(canvasOverlay, hudW);
    }
    // Always keep the AI overlay drawer above topPillShelf, lassoAiPillBox and floatingHud in Z-order
    if (this->rightAiOverlayBox && gtk_widget_get_parent(this->rightAiOverlayBox) == GTK_WIDGET(canvasOverlay)) {
        gtk_overlay_reorder_overlay(canvasOverlay, this->rightAiOverlayBox, -1);
    }

    scrollHandling = std::make_unique<ScrollHandling>(GTK_SCROLLED_WINDOW(winXournal));

    if (GtkAdjustment* vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(winXournal))) {
        this->lassoVAdj = static_cast<GtkAdjustment*>(g_object_ref(vadj));
        this->lassoVAdjId = g_signal_connect(
                vadj, "value-changed",
                G_CALLBACK(+[](GtkAdjustment*, gpointer selfPtr) {
                    auto* self = static_cast<MainWindow*>(selfPtr);
                    if (self && self->miniInkVisible && !self->miniInkStrokeActive && !self->miniInkHovered) {
                        self->hideMiniInkBar(false);
                    }
                    if (self && self->lassoAiVisible) {
                        self->syncLassoAiActionBar();
                    }
                }),
                this);
    }
    if (GtkAdjustment* hadj = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(winXournal))) {
        this->lassoHAdj = static_cast<GtkAdjustment*>(g_object_ref(hadj));
        this->lassoHAdjId = g_signal_connect(
                hadj, "value-changed",
                G_CALLBACK(+[](GtkAdjustment*, gpointer selfPtr) {
                    auto* self = static_cast<MainWindow*>(selfPtr);
                    if (self && self->lassoAiVisible) {
                        self->syncLassoAiActionBar();
                    }
                }),
                this);
    }

    this->xournal = std::make_unique<XournalView>(GTK_SCROLLED_WINDOW(winXournal), control, scrollHandling.get());

    control->getZoomControl()->initZoomHandler(this->window, winXournal, xournal.get(), control);
    gtk_widget_show_all(winXournal);
}

void MainWindow::setGtkTouchscreenScrollingForDeviceMapping() {
    InputDeviceClass touchscreenClass =
            DeviceListHelper::getSourceMapping(GDK_SOURCE_TOUCHSCREEN, this->getControl()->getSettings());

    setGtkTouchscreenScrollingEnabled(touchscreenClass == INPUT_DEVICE_TOUCHSCREEN &&
                                      !control->getSettings()->getTouchDrawingEnabled());
}

void MainWindow::setGtkTouchscreenScrollingEnabled(bool enabled) {
    if (!control->getSettings()->getGtkTouchInertialScrollingEnabled()) {
        enabled = false;
    }
    gtk_scrolled_window_set_kinetic_scrolling(GTK_SCROLLED_WINDOW(winXournal), enabled);
}

auto MainWindow::getLayout() const -> Layout* { return this->xournal->getLayout(); }

auto cancellable_cancel(GCancellable* cancel) -> bool {
    g_cancellable_cancel(cancel);

    g_warning("Timeout... Cancel loading URL");

    return false;
}

void MainWindow::dragDataRecived(GtkWidget* widget, GdkDragContext* dragContext, gint x, gint y, GtkSelectionData* data,
                                 guint info, guint time, MainWindow* win) {
    GtkWidget* source = gtk_drag_get_source_widget(dragContext);
    if (source && widget == gtk_widget_get_toplevel(source)) {
        gtk_drag_finish(dragContext, false, false, time);
        return;
    }

    guchar* text = gtk_selection_data_get_text(data);
    if (text) {
        win->control->clipboardPasteText(reinterpret_cast<const char*>(text));

        g_free(text);
        gtk_drag_finish(dragContext, true, false, time);
        return;
    }

    xoj::util::GObjectSPtr<GdkPixbuf> image(gtk_selection_data_get_pixbuf(data), xoj::util::adopt);
    if (image) {
        win->control->clipboardPasteImage(image.get());

        gtk_drag_finish(dragContext, true, false, time);
        return;
    }

    gchar** uris = gtk_selection_data_get_uris(data);
    if (uris) {
        for (int i = 0; uris[i] != nullptr && i < 3; i++) {
            const char* uri = uris[i];

            GCancellable* cancel = g_cancellable_new();
            auto cancelTimeout = g_timeout_add(3000, xoj::util::wrap_for_once_v<cancellable_cancel>, cancel);

            xoj::util::GObjectSPtr<GFile> file(g_file_new_for_uri(uri), xoj::util::adopt);
            GError* err = nullptr;
            GFileInputStream* in = g_file_read(file.get(), cancel, &err);
            if (g_cancellable_is_cancelled(cancel)) {
                continue;
            }

            if (err == nullptr) {
                xoj::util::GObjectSPtr<GdkPixbuf> pixbuf(
                        gdk_pixbuf_new_from_stream(G_INPUT_STREAM(in), cancel, nullptr), xoj::util::adopt);
                if (g_cancellable_is_cancelled(cancel)) {
                    continue;
                }
                g_input_stream_close(G_INPUT_STREAM(in), cancel, nullptr);
                if (g_cancellable_is_cancelled(cancel)) {
                    continue;
                }

                if (pixbuf) {
                    win->control->clipboardPasteImage(pixbuf.get());
                }
            } else {
                g_error_free(err);
            }

            if (!g_cancellable_is_cancelled(cancel)) {
                g_source_remove(cancelTimeout);
            }
            g_object_unref(cancel);
        }

        gtk_drag_finish(dragContext, true, false, time);

        g_strfreev(uris);
    }

    gtk_drag_finish(dragContext, false, false, time);
}

auto MainWindow::getControl() const -> Control* { return control; }

void MainWindow::updateScrollbarSidebarPosition() {
    // Part 1: update scrollbar position
    if (winXournal != nullptr) {
        GtkScrolledWindow* scrolledWindow = GTK_SCROLLED_WINDOW(winXournal);

        ScrollbarHideType type = this->getControl()->getSettings()->getScrollbarHideType();

        bool scrollbarOnLeft = control->getSettings()->isScrollbarOnLeft();
        if (scrollbarOnLeft) {
            gtk_scrolled_window_set_placement(scrolledWindow, GTK_CORNER_TOP_RIGHT);
        } else {
            gtk_scrolled_window_set_placement(scrolledWindow, GTK_CORNER_TOP_LEFT);
        }

        gtk_widget_set_visible(gtk_scrolled_window_get_hscrollbar(scrolledWindow), !(type & SCROLLBAR_HIDE_HORIZONTAL));
        gtk_widget_set_visible(gtk_scrolled_window_get_vscrollbar(scrolledWindow), !(type & SCROLLBAR_HIDE_VERTICAL));

        gtk_scrolled_window_set_overlay_scrolling(scrolledWindow,
                                                  !control->getSettings()->isScrollbarFadeoutDisabled());
    }

    // Part 2: update sidebar position (sidebarWidget and mainContentWidget stay permanently inside GtkPaned)
    GtkPaned* paned = GTK_PANED(this->panedContainerWidget.get());

    int contentWidth = gtk_widget_get_width(this->boxContainerWidget.get());

    bool sidebarRight = control->getSettings()->isSidebarOnRight();
    if (sidebarRight != (gtk_paned_get_child2(paned) == this->sidebarWidget.get())) {
        GtkWidget* sidebar = this->sidebarWidget.get();
        GtkWidget* mainContent = this->mainContentWidget.get();
#if GTK_MAJOR_VERSION == 3
        gtk_container_remove(GTK_CONTAINER(paned), sidebar);
        gtk_container_remove(GTK_CONTAINER(paned), mainContent);

        if (sidebarRight) {
            gtk_paned_pack1(paned, mainContent, true, false);
            gtk_paned_pack2(paned, sidebar, false, false);
        } else {
            gtk_paned_pack1(paned, sidebar, false, false);
            gtk_paned_pack2(paned, mainContent, true, false);
        }
#else
        gtk_paned_set_start_child(paned, nullptr);
        gtk_paned_set_end_child(paned, nullptr);
        if (sidebarRight) {
            gtk_paned_set_start_child(paned, mainContent);
            gtk_paned_set_resize_start_child(paned, true);
            gtk_paned_set_shrink_start_child(paned, false);
            gtk_paned_set_end_child(paned, sidebar);
            gtk_paned_set_resize_end_child(paned, false);
            gtk_paned_set_shrink_end_child(paned, false);
        } else {
            gtk_paned_set_end_child(paned, mainContent);
            gtk_paned_set_resize_end_child(paned, true);
            gtk_paned_set_shrink_end_child(paned, false);
            gtk_paned_set_start_child(paned, sidebar);
            gtk_paned_set_resize_start_child(paned, false);
            gtk_paned_set_shrink_start_child(paned, false);
        }
#endif
    }

    if (this->sidebarVisible) {
        updatePanedPosition(contentWidth);
    }
}

auto MainWindow::deleteEventCallback(GtkWidget* widget, GdkEvent* event, Control* control) -> bool {
    control->quit();

    return true;
}

void MainWindow::stopSidebarAnimation() {
    if (this->sidebarAnimTickId != 0) {
        if (this->boxContainerWidget && GTK_IS_WIDGET(this->boxContainerWidget.get()) &&
            !gtk_widget_in_destruction(this->boxContainerWidget.get())) {
            gtk_widget_remove_tick_callback(this->boxContainerWidget.get(), this->sidebarAnimTickId);
        }
        this->sidebarAnimTickId = 0;
    }
    this->sidebarAnimating = false;
    if (this->panedContainerWidget && GTK_IS_PANED(this->panedContainerWidget.get()) && this->sidebarWidget &&
        gtk_widget_get_parent(this->sidebarWidget.get()) == this->panedContainerWidget.get()) {
        gtk_widget_set_size_request(this->sidebarWidget.get(), -1, -1);
        gtk_container_child_set(GTK_CONTAINER(this->panedContainerWidget.get()), this->sidebarWidget.get(), "shrink",
                                FALSE, nullptr);
    }
    if (this->control && this->control->getSidebar()) {
        this->control->getSidebar()->setAnimating(false);
    }
}

void MainWindow::finalizeSidebarHide() {
    const int outerW = std::max(this->sidebarAnimContentW, gtk_widget_get_width(this->boxContainerWidget.get()));
    const int outerHandle = queryPanedHandleSize(this->panedContainerWidget.get());
    const int availW = std::max(0, outerW - outerHandle);
    const bool sidebarRight = control->getSettings()->isSidebarOnRight();
    gtk_paned_set_position(GTK_PANED(panedContainerWidget.get()), sidebarRight ? availW : 0);
    if (this->sidebarWidget && gtk_widget_get_parent(this->sidebarWidget.get()) == this->panedContainerWidget.get()) {
        gtk_widget_set_size_request(this->sidebarWidget.get(), -1, -1);
        gtk_container_child_set(GTK_CONTAINER(this->panedContainerWidget.get()), this->sidebarWidget.get(), "shrink",
                                FALSE, nullptr);
    }
    gtk_widget_set_visible(sidebarWidget.get(), false);
    this->sidebarVisible = false;
    this->sidebarAnimating = false;
    if (this->control && this->control->getSidebar()) {
        this->control->getSidebar()->setAnimating(false);
    }
    updateSidebarToggleButtonVisual();
    refreshCanvasChromeAfterDrawerSettle();
}

gint64 MainWindow::resolveSharedAnimNowUs(GdkFrameClock* clock) {
    if (clock) {
        const gint64 counter = gdk_frame_clock_get_frame_counter(clock);
        if (counter > 0 && counter == this->lastSharedAnimFrameCounter && this->lastSharedAnimTimestampUs > 0) {
            return this->lastSharedAnimTimestampUs;
        }
        this->lastSharedAnimFrameCounter = counter;
    }
    const gint64 nowUs = g_get_monotonic_time();
    this->lastSharedAnimTimestampUs = nowUs;
    return nowUs;
}

gboolean MainWindow::onSidebarAnimTick(GtkWidget*, GdkFrameClock* clock, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    const gint64 nowUs = self->resolveSharedAnimNowUs(clock);
    const gint64 elapsed = std::max<gint64>(0, nowUs - self->sidebarAnimStartUs);
    const double t =
            std::clamp(static_cast<double>(elapsed) / static_cast<double>(self->sidebarAnimDurationUs), 0.0, 1.0);
    const double inv = 1.0 - t;
    // Crisp quartic ease-out for silky drawer slide without bouncy overshoot
    const double ease = 1.0 - inv * inv * inv * inv;

    const int currSidebarW = static_cast<int>(
            std::lround(self->sidebarAnimFromW + (self->sidebarAnimToW - self->sidebarAnimFromW) * ease));
    const int allocW = gtk_widget_get_width(self->panedContainerWidget.get());
    const int outerW = (allocW > 100) ? allocW : self->sidebarAnimContentW;
    const int outerHandle = self->queryPanedHandleSize(self->panedContainerWidget.get());
    const int availW = std::max(0, outerW - outerHandle);
    const bool sidebarRight = self->control->getSettings()->isSidebarOnRight();

    if (sidebarRight) {
        gtk_paned_set_position(GTK_PANED(self->panedContainerWidget.get()), std::max(0, availW - currSidebarW));
    } else {
        gtk_paned_set_position(GTK_PANED(self->panedContainerWidget.get()), std::clamp(currSidebarW, 0, availW));
    }

    if (t >= 1.0) {
        self->sidebarAnimTickId = 0;
        if (!self->sidebarTargetVisible) {
            self->finalizeSidebarHide();
        } else {
            self->sidebarAnimating = false;
            if (self->sidebarWidget &&
                gtk_widget_get_parent(self->sidebarWidget.get()) == self->panedContainerWidget.get()) {
                gtk_widget_set_size_request(self->sidebarWidget.get(), -1, -1);
                gtk_container_child_set(GTK_CONTAINER(self->panedContainerWidget.get()), self->sidebarWidget.get(),
                                        "shrink", FALSE, nullptr);
            }
            self->control->getSettings()->setSidebarWidth(std::max(180, self->sidebarSavedWidth));
            if (self->control && self->control->getSidebar()) {
                self->control->getSidebar()->setAnimating(false);
            }
            self->refreshCanvasChromeAfterDrawerSettle();
        }
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void MainWindow::updateSidebarToggleButtonVisual() {
    if (!this->sidebarToggleIconArea) {
        return;
    }
    const bool sideShown = this->sidebarAnimating ? this->sidebarTargetVisible : this->sidebarVisible;
    if (GtkWidget* btn = gtk_widget_get_parent(this->sidebarToggleIconArea)) {
        GtkStyleContext* sc = gtk_widget_get_style_context(btn);
        if (this->pageOverviewVisible) {
            gtk_style_context_add_class(sc, "ai-panel-active");
            gtk_widget_set_tooltip_text(btn, "点击退出全局页面总览 (Esc)");
        } else {
            gtk_style_context_remove_class(sc, "ai-panel-active");
            gtk_widget_set_tooltip_text(
                    btn, sideShown ? "再点展开全局页面总览（右键直接关闭侧栏）"
                                   : "显示单列页面侧栏（再点展开全局总览）");
        }
    }
    gtk_widget_queue_draw(this->sidebarToggleIconArea);
}

void MainWindow::setPageOverviewVisible(bool visible) {
    if (!this->pageGridOverview || this->pageOverviewVisible == visible) {
        return;
    }
    this->pageOverviewVisible = visible;
    if (visible) {
        // Collapse narrow left sidebar cleanly so Action::SHOW_SIDEBAR stays consistent with the 3-state cycle
        if (this->sidebarVisible || this->sidebarTargetVisible) {
            this->internalAiSidebarToggle = true;
            this->control->setShowSidebar(false);
            this->internalAiSidebarToggle = false;
        }
        const size_t curPg = this->xournal ? this->xournal->getCurrentPage() : 0;
        this->pageGridOverview->openOverview(curPg);
    } else {
        this->pageGridOverview->closeOverview();
    }
    updateSidebarToggleButtonVisual();
}

void MainWindow::cycleSidebarAndPageOverview() {
    if (this->pageOverviewVisible) {
        setPageOverviewVisible(false);
    } else if (this->sidebarVisible || this->sidebarTargetVisible) {
        setPageOverviewVisible(true);
    } else {
        this->control->setShowSidebar(true);
    }
}

void MainWindow::setSidebarVisible(bool visible) {
    if (visible && this->pageOverviewVisible && !this->internalAiSidebarToggle) {
        setPageOverviewVisible(false);
    }
    // Respect manual sidebar toggles while AI drawer is open (do not overwrite on AI close)
    if (!this->internalAiSidebarToggle && this->rightAiDrawerVisible) {
        this->preAiSidebarSaved = false;
    }
    // Save true sidebar width BEFORE any collapse animation touches allocation
    if (!visible && !this->sidebarAnimating && (this->control->getSidebar() != nullptr)) {
        this->control->getSidebar()->saveSize();
    }

    const bool realized = this->window && gtk_widget_get_realized(this->window);
    if (!realized || isReduceMotionEnabled()) {
        stopSidebarAnimation();
        gtk_widget_set_visible(sidebarWidget.get(), visible);
        this->sidebarVisible = visible;
        this->sidebarTargetVisible = visible;
        if (visible) {
            updatePanedPosition(gtk_widget_get_width(boxContainerWidget.get()));
        }
        updateSidebarToggleButtonVisual();
        return;
    }

    if (visible == this->sidebarTargetVisible && (this->sidebarAnimating || visible == this->sidebarVisible)) {
        return;
    }

    const int contentWidth = gtk_widget_get_width(panedContainerWidget.get()) > 100
                                     ? gtk_widget_get_width(panedContainerWidget.get())
                                     : gtk_widget_get_width(boxContainerWidget.get());
    const int outerHandle = queryPanedHandleSize(this->panedContainerWidget.get());
    const int availW = std::max(0, contentWidth - outerHandle);
    const bool sidebarRight = control->getSettings()->isSidebarOnRight();
    const int savedW = std::max(290, control->getSettings()->getSidebarWidth());

    int currentW = 0;
    if (this->sidebarVisible && gtk_widget_get_visible(sidebarWidget.get())) {
        const int pos = gtk_paned_get_position(GTK_PANED(panedContainerWidget.get()));
        currentW = sidebarRight ? std::max(0, availW - pos) : std::max(0, pos);
    }

    stopSidebarAnimation();
    this->sidebarTargetVisible = visible;
    this->sidebarSavedWidth = savedW;
    this->sidebarAnimContentW = contentWidth;

    if (this->control && this->control->getSidebar()) {
        this->control->getSidebar()->setAnimating(true);
    }

    if (visible) {
        if (!this->sidebarVisible) {
            this->sidebarVisible = true;
            currentW = 0;
        }
        const int lockedW = std::max(currentW, savedW);
        gtk_container_child_set(GTK_CONTAINER(this->panedContainerWidget.get()), this->sidebarWidget.get(), "shrink",
                                TRUE, nullptr);
        gtk_widget_set_size_request(this->sidebarWidget.get(), lockedW, -1);
        gtk_paned_set_position(GTK_PANED(panedContainerWidget.get()),
                               sidebarRight ? std::max(0, availW - currentW) : std::clamp(currentW, 0, availW));
        gtk_widget_set_visible(sidebarWidget.get(), true);
        this->sidebarAnimFromW = currentW;
        this->sidebarAnimToW = savedW;
        this->sidebarAnimDurationUs = 220000;
    } else {
        const int startW = currentW > 0 ? currentW : savedW;
        const int lockedW = std::max(startW, gtk_widget_get_width(this->sidebarWidget.get()));
        gtk_container_child_set(GTK_CONTAINER(this->panedContainerWidget.get()), this->sidebarWidget.get(), "shrink",
                                TRUE, nullptr);
        gtk_widget_set_size_request(this->sidebarWidget.get(), lockedW, -1);
        this->sidebarAnimFromW = startW;
        this->sidebarAnimToW = 0;
        this->sidebarAnimDurationUs = 180000;
    }

    this->sidebarAnimating = true;
    this->sidebarAnimStartUs = g_get_monotonic_time();
    this->sidebarAnimTickId =
            gtk_widget_add_tick_callback(this->boxContainerWidget.get(), onSidebarAnimTick, this, nullptr);
    updateSidebarToggleButtonVisual();
}

/**
 * Invert the position of the paned widget and disconnect from the signal.
 * @param handlerId should be the ID of the signal handler that should be disconnected.
 */
static void invertPanedPosition(GtkWidget* widget, GtkAllocation* allocation, gulong* handlerId) {
    int newDividerPos = allocation->width - gtk_paned_get_position(GTK_PANED(widget));
    gtk_paned_set_position(GTK_PANED(widget), newDividerPos);

    // We only need to switch the position once, so disconnect the signal right away.
    g_signal_handler_disconnect(widget, *handlerId);
}

void MainWindow::updatePanedPosition(int contentWidth) {
    if (!this->control->getSettings()->isSidebarOnRight()) {
        // Sidebar is on the left side.
        gtk_paned_set_position(GTK_PANED(this->panedContainerWidget.get()),
                               this->control->getSettings()->getSidebarWidth());
    } else {
        // Sidebar is on the right side.
        if (contentWidth > 0) {
            int dividerPos = contentWidth - this->control->getSettings()->getSidebarWidth();
            gtk_paned_set_position(GTK_PANED(this->panedContainerWidget.get()), dividerPos);
        } else {
            // Allocation is unkown (window hasn't been shown yet). We have to wait for the signal.
            // Set position as if the sidebar was on the left side, and let the signal handler
            // simply invert the position when the allocation is known.
            gtk_paned_set_position(GTK_PANED(this->panedContainerWidget.get()),
                                   this->control->getSettings()->getSidebarWidth());
            gulong* signal_id = new gulong{};
            *signal_id = g_signal_connect_data(
                    this->panedContainerWidget.get(), "size-allocate",
                    xoj::util::wrap_for_g_callback_v<invertPanedPosition>, signal_id,
                    [](gpointer d, GClosure*) { delete reinterpret_cast<gulong*>(d); }, GConnectFlags(0));
        }
    }
}

void MainWindow::updateTopPillVisibility() {
    const bool showPill = isTopPillVisible();
    if (this->topPillRevealer) {
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->topPillRevealer), TRUE);
        gtk_widget_set_visible(this->topPillRevealer, TRUE);
    }
    const bool immediate = isReduceMotionEnabled() || !this->window || !gtk_widget_get_mapped(this->window);
    startTopPillSlideAnim(showPill, immediate);
    updateSearchCardOffset();
}

void MainWindow::setToolbarVisible(bool visible) {
    Settings* settings = control->getSettings();

    settings->setToolbarVisible(visible);
    const bool isStudio = this->selectedToolbar && this->selectedToolbar->getId() == "Modern Studio";
    for (size_t i = 0; i < TOOLBAR_DEFINITIONS_LEN; i++) {
        auto& w = this->toolbarWidgets[i];
        if (i == 0 && isStudio) {
            gtk_widget_set_visible(w.get(), false);
            continue;
        }
        if (!visible || (gtk_toolbar_get_n_items(GTK_TOOLBAR(w.get())) != 0)) {
            gtk_widget_set_visible(w.get(), visible);
        }
    }
    updateTopPillVisibility();
    if (this->xournal) {
        this->xournal->layoutPages();
    }
}

namespace {
struct LeftGlyphCtx {
    MainWindow* win;
    LeftGlyph glyph;
};

struct WinCtrlCtx {
    MainWindow* win;
    WinCtrlGlyph glyph;
    bool hovered;
};

void drawRoundedBoxPath(cairo_t* cr, double x, double y, double w, double h, double r) {
    r = std::min({r, w * 0.5, h * 0.5});
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

GtkWidget* makeLeftGlyphArea(MainWindow* win, LeftGlyph glyph, int size = 24) {
    GtkWidget* area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, size, size);
    auto* ctx = new LeftGlyphCtx{win, glyph};
    g_object_set_data_full(G_OBJECT(area), "left-glyph-ctx", ctx, [](gpointer p) { delete static_cast<LeftGlyphCtx*>(p); });
    return area;
}
}  // namespace

bool MainWindow::isWin32TrueFullscreen() const {
#ifdef _WIN32
    return this->win32TrueFullscreen;
#else
    return false;
#endif
}

bool MainWindow::isWin32MaximizedOrFullSnap() const {
#ifdef _WIN32
    return this->currentSnapZone != Win32SnapZone::None;
#else
    return false;
#endif
}

bool MainWindow::isWin32CaptionDragPoint(int clientX, int clientY) const {
    if (this->focusMode || this->modalSheetActive || !this->window || !this->headerBarOverlay ||
        !gtk_widget_get_mapped(this->headerBarOverlay)) {
        return false;
    }
    int hx = 0;
    int hy = 0;
    const int hw = gtk_widget_get_allocated_width(this->headerBarOverlay);
    const int hh = gtk_widget_get_allocated_height(this->headerBarOverlay);
    if (hh <= 10 || !gtk_widget_translate_coordinates(this->headerBarOverlay, this->window, 0, 0, &hx, &hy)) {
        return false;
    }
    if (clientX < hx || clientX >= hx + hw || clientY < hy || clientY >= hy + hh) {
        return false;
    }
    auto insideWidget = [this, clientX, clientY](GtkWidget* w, int pad = 3) -> bool {
        if (!w || !gtk_widget_get_mapped(w) || !gtk_widget_get_visible(w)) {
            return false;
        }
        int wx = 0;
        int wy = 0;
        const int ww = gtk_widget_get_allocated_width(w);
        const int wh = gtk_widget_get_allocated_height(w);
        if (ww <= 0 || wh <= 0 || !gtk_widget_translate_coordinates(w, this->window, 0, 0, &wx, &wy)) {
            return false;
        }
        return clientX >= wx - pad && clientX < wx + ww + pad && clientY >= wy - pad && clientY < wy + wh + pad;
    };
    if (insideWidget(this->headerLeftCluster) || insideWidget(this->btnNewWindowPlus) ||
        insideWidget(this->modeSegmentEventBox) || insideWidget(this->headerRightControls)) {
        return false;
    }
    return true;
}

#ifdef _WIN32
void MainWindow::syncWin32WindowCornerPreference(void* hwndPtr) {
    HWND hwnd = static_cast<HWND>(hwndPtr);
    if (!hwnd) {
        return;
    }
    bool disableRound = this->win32TrueFullscreen || this->focusMode || this->gtkFullscreenRequested ||
                        (IsZoomed(hwnd) != FALSE);
    if (!disableRound) {
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        RECT rc{};
        if (GetMonitorInfoW(mon, &mi) && GetWindowRect(hwnd, &rc)) {
            const int workH = mi.rcWork.bottom - mi.rcWork.top;
            const int winH = rc.bottom - rc.top;
            const bool touchesLeft = std::abs(rc.left - mi.rcWork.left) <= 4;
            const bool touchesRight = std::abs(rc.right - mi.rcWork.right) <= 4;
            const bool touchesTop = std::abs(rc.top - mi.rcWork.top) <= 6;
            const bool touchesBottom = std::abs(rc.bottom - mi.rcWork.bottom) <= 4;
            const bool fillsHeight = std::abs(winH - workH) <= 4;
            // Disable rounded corners and DWM border hairline when touching top edge or snapped
            if (touchesTop || (fillsHeight && (touchesLeft || touchesRight)) ||
                ((touchesLeft || touchesRight) && (touchesTop || touchesBottom))) {
                disableRound = true;
            }
        }
    }
    const DWORD pref = disableRound ? 1 : 2;  // 1 = DWMWCP_DONOTROUND, 2 = DWMWCP_ROUND
    if (pref != this->lastWin32CornerPref) {
        this->lastWin32CornerPref = pref;
        applyWin32CornerPref(hwnd, pref);
    }
}

void MainWindow::hideSnapPreviewOverlay() {
    this->previewSnapZone = Win32SnapZone::None;
    hideSnapPreviewState(this->snapPreviewHwnd);
}

void MainWindow::updateSnapPreviewToRect(const void* targetRectPtr, Win32SnapZone zone) {
    if (!targetRectPtr) {
        hideSnapPreviewOverlay();
        return;
    }
    this->previewSnapZone = zone;
    const auto* rect = static_cast<const RECT*>(targetRectPtr);
    HWND flyoutBelow = nullptr;
    if (this->snapFlyoutHwnd) {
        auto* fst = static_cast<SnapFlyoutState*>(this->snapFlyoutHwnd);
        if (fst->mode == SnapFlyoutState::Mode::TopExpanded ||
            fst->mode == SnapFlyoutState::Mode::HoverMaxExpanded) {
            flyoutBelow = fst->hwnd;
        }
    }
    showOrAnimateSnapPreview(this->snapPreviewHwnd, *rect, this->darkMode, isReduceMotionEnabled(), flyoutBelow);
}

void MainWindow::cancelWin32MaxHoverTimer() {
    if (this->maxHoverTimerId != 0) {
        g_source_remove(this->maxHoverTimerId);
        this->maxHoverTimerId = 0;
    }
}

bool MainWindow::isWin32SnapFlyoutVisible() const {
    if (!this->snapFlyoutHwnd) {
        return false;
    }
    auto* fst = static_cast<SnapFlyoutState*>(this->snapFlyoutHwnd);
    return fst->mode == SnapFlyoutState::Mode::HoverMaxExpanded || fst->mode == SnapFlyoutState::Mode::TopExpanded;
}

void MainWindow::hideSnapLayoutFlyout() {
    cancelWin32MaxHoverTimer();
    if (this->snapFlyoutHwnd) {
        hideSnapFlyoutInternal(static_cast<SnapFlyoutState*>(this->snapFlyoutHwnd), true);
    }
}

void MainWindow::hideTopSnapBar() {
    if (this->snapFlyoutHwnd) {
        auto* fst = static_cast<SnapFlyoutState*>(this->snapFlyoutHwnd);
        if (fst->mode == SnapFlyoutState::Mode::TopPill || fst->mode == SnapFlyoutState::Mode::TopExpanded) {
            hideSnapFlyoutInternal(fst, false);
        }
    }
}

void MainWindow::showSnapLayoutFlyoutFromMaxButton() {
    if (!this->window || !this->winMaxBtn || !gtk_widget_get_realized(this->window) ||
        !gtk_widget_get_mapped(this->winMaxBtn) || this->win32TrueFullscreen || this->win32DraggingCaption ||
        this->modalSheetActive) {
        return;
    }
    GdkWindow* gdkWin = gtk_widget_get_window(this->window);
    if (!gdkWin || !GDK_IS_WIN32_WINDOW(gdkWin)) {
        return;
    }
    HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
    if (!hwnd || IsIconic(hwnd) || GetForegroundWindow() != hwnd) {
        return;
    }
    RECT winRc{};
    if (!GetWindowRect(hwnd, &winRc)) {
        return;
    }
    int bx = 0;
    int by = 0;
    if (!gtk_widget_translate_coordinates(this->winMaxBtn, this->window, 0, 0, &bx, &by)) {
        return;
    }
    const int bw = gtk_widget_get_allocated_width(this->winMaxBtn);
    const int bh = gtk_widget_get_allocated_height(this->winMaxBtn);
    const int scale = std::max(1, gtk_widget_get_scale_factor(this->window));

    RECT btnScreen{
            winRc.left + bx * scale,
            winRc.top + by * scale,
            winRc.left + (bx + bw) * scale,
            winRc.top + (by + bh) * scale,
    };
    POINT curPt{};
    RECT hitBtn = btnScreen;
    InflateRect(&hitBtn, 12, 12);
    if (GetCursorPos(&curPt) && !PtInRect(&hitBtn, curPt)) {
        return;
    }

    SnapFlyoutState* st = ensureSnapFlyoutState(this->snapFlyoutHwnd, this, hwnd);
    if (!st) {
        return;
    }
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        return;
    }
    const int cardW = 468;
    const int shadowPad = 12;
    const int totalW = cardW + shadowPad * 2;
    int fx = btnScreen.right - cardW - shadowPad + 8;
    int fy = btnScreen.bottom - shadowPad + 4;
    fx = std::clamp(fx, static_cast<int>(mi.rcWork.left), static_cast<int>(mi.rcWork.right - totalW));
    fy = std::max(fy, static_cast<int>(mi.rcWork.top));

    st->monitor = mon;
    st->dark = this->darkMode;
    st->mode = SnapFlyoutState::Mode::HoverMaxExpanded;
    st->hoverIndex = -1;
    st->outsideSinceTick = 0;
    st->btnScreenRect = btnScreen;
    st->flyoutX = fx;
    st->flyoutY = fy;
    setFlyoutClickThrough(st->hwnd, false);
    SetWindowPos(st->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    renderSnapFlyout(st);
    SetTimer(st->hwnd, IDT_FLYOUT_WATCHDOG, 80, nullptr);
}

void MainWindow::applyWin32SnapToRect(const void* targetRectPtr, Win32SnapZone zone, bool useMaximizeState) {
    if (!targetRectPtr || !this->window || !gtk_widget_get_realized(this->window)) {
        return;
    }
    GdkWindow* gdkWin = gtk_widget_get_window(this->window);
    if (!gdkWin || !GDK_IS_WIN32_WINDOW(gdkWin)) {
        return;
    }
    HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
    if (!hwnd) {
        return;
    }
    hideSnapPreviewOverlay();
    hideSnapLayoutFlyout();

    if (!IsZoomed(hwnd) && !this->win32TrueFullscreen) {
        RECT cur{};
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetWindowRect(hwnd, &cur) && GetMonitorInfoW(mon, &mi)) {
            const bool touchesEdge = (std::abs(cur.left - mi.rcWork.left) <= 6) ||
                                     (std::abs(cur.right - mi.rcWork.right) <= 6) ||
                                     (std::abs(cur.top - mi.rcWork.top) <= 6) ||
                                     (std::abs(cur.bottom - mi.rcWork.bottom) <= 6);
            if (this->currentSnapZone == Win32SnapZone::None || !touchesEdge) {
                this->savedFloatingLeft = cur.left;
                this->savedFloatingTop = cur.top;
                this->savedFloatingWidth = cur.right - cur.left;
                this->savedFloatingHeight = cur.bottom - cur.top;
            }
        }
    }
    const RECT targetRect = *static_cast<const RECT*>(targetRectPtr);
    this->currentSnapZone = zone;
    startSupersetWindowTransition(this->windowAnimHwnd, this, hwnd, targetRect, useMaximizeState,
                                  /*useRestore=*/!useMaximizeState, zone, this->darkMode, isReduceMotionEnabled(),
                                  200);
}

void MainWindow::animateWin32Minimize() {
    if (!this->window || !gtk_widget_get_realized(this->window)) {
        gtk_window_iconify(GTK_WINDOW(this->window));
        return;
    }
    GdkWindow* gdkWin = gtk_widget_get_window(this->window);
    if (!gdkWin || !GDK_IS_WIN32_WINDOW(gdkWin)) {
        gtk_window_iconify(GTK_WINDOW(this->window));
        return;
    }
    HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
    if (!hwnd) {
        gtk_window_iconify(GTK_WINDOW(this->window));
        return;
    }
    hideSnapPreviewOverlay();
    hideSnapLayoutFlyout();
    startWin32MinimizeAnim(this->windowAnimHwnd, this, hwnd, this->darkMode, isReduceMotionEnabled());
}

void MainWindow::toggleWin32MaximizeOrRestore() {
    if (!this->window || !gtk_widget_get_realized(this->window)) {
        return;
    }
    GdkWindow* gdkWin = gtk_widget_get_window(this->window);
    if (!gdkWin || !GDK_IS_WIN32_WINDOW(gdkWin)) {
        return;
    }
    HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
    if (!hwnd) {
        return;
    }
    hideSnapPreviewOverlay();
    hideSnapLayoutFlyout();
    if (this->focusMode || this->gtkFullscreenRequested) {
        this->gtkFullscreenRequested = false;
        setFocusMode(false);
        updateTrueFullscreenState();
        return;
    }
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        return;
    }
    if (IsZoomed(hwnd) || this->currentSnapZone != Win32SnapZone::None) {
        RECT target{this->savedFloatingLeft, this->savedFloatingTop,
                    this->savedFloatingLeft + std::max(480, this->savedFloatingWidth),
                    this->savedFloatingTop + std::max(360, this->savedFloatingHeight)};
        this->currentSnapZone = Win32SnapZone::None;
        startSupersetWindowTransition(this->windowAnimHwnd, this, hwnd, target, /*useMax=*/false, /*useRestore=*/true,
                                      Win32SnapZone::None, this->darkMode, isReduceMotionEnabled(), 200);
    } else {
        RECT rc{};
        if (GetWindowRect(hwnd, &rc)) {
            this->savedFloatingLeft = rc.left;
            this->savedFloatingTop = rc.top;
            this->savedFloatingWidth = rc.right - rc.left;
            this->savedFloatingHeight = rc.bottom - rc.top;
        }
        this->currentSnapZone = Win32SnapZone::Maximize;
        startSupersetWindowTransition(this->windowAnimHwnd, this, hwnd, mi.rcWork, /*useMax=*/true, /*useRestore=*/false,
                                      Win32SnapZone::Maximize, this->darkMode, isReduceMotionEnabled(), 200);
    }
}

void MainWindow::handleWin32SnapHotkey(unsigned long vkCode) {
    if (!this->window || !gtk_widget_get_realized(this->window) || this->win32TrueFullscreen) {
        return;
    }
    GdkWindow* gdkWin = gtk_widget_get_window(this->window);
    if (!gdkWin || !GDK_IS_WIN32_WINDOW(gdkWin)) {
        return;
    }
    HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
    if (!hwnd) {
        return;
    }
    hideSnapPreviewOverlay();
    hideSnapLayoutFlyout();
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        return;
    }
    const RECT wa = mi.rcWork;
    const int workW = wa.right - wa.left;
    const int halfW = workW / 2;

    auto saveFloatingIfNeeded = [&]() {
        if (!IsZoomed(hwnd) && this->currentSnapZone == Win32SnapZone::None) {
            RECT rc{};
            if (GetWindowRect(hwnd, &rc)) {
                this->savedFloatingLeft = rc.left;
                this->savedFloatingTop = rc.top;
                this->savedFloatingWidth = rc.right - rc.left;
                this->savedFloatingHeight = rc.bottom - rc.top;
            }
        }
    };

    if (vkCode == VK_UP) {
        if (!IsZoomed(hwnd)) {
            saveFloatingIfNeeded();
            this->currentSnapZone = Win32SnapZone::Maximize;
            startSupersetWindowTransition(this->windowAnimHwnd, this, hwnd, wa, /*useMax=*/true, /*useRestore=*/false,
                                          Win32SnapZone::Maximize, this->darkMode, isReduceMotionEnabled(), 200);
        }
    } else if (vkCode == VK_DOWN) {
        if (IsZoomed(hwnd) || this->currentSnapZone != Win32SnapZone::None) {
            RECT target{this->savedFloatingLeft, this->savedFloatingTop,
                        this->savedFloatingLeft + std::max(480, this->savedFloatingWidth),
                        this->savedFloatingTop + std::max(360, this->savedFloatingHeight)};
            this->currentSnapZone = Win32SnapZone::None;
            startSupersetWindowTransition(this->windowAnimHwnd, this, hwnd, target, /*useMax=*/false,
                                          /*useRestore=*/true, Win32SnapZone::None, this->darkMode,
                                          isReduceMotionEnabled(), 200);
        } else {
            animateWin32Minimize();
        }
    } else if (vkCode == VK_LEFT) {
        if (this->currentSnapZone == Win32SnapZone::Right) {
            RECT target{this->savedFloatingLeft, this->savedFloatingTop,
                        this->savedFloatingLeft + std::max(480, this->savedFloatingWidth),
                        this->savedFloatingTop + std::max(360, this->savedFloatingHeight)};
            this->currentSnapZone = Win32SnapZone::None;
            startSupersetWindowTransition(this->windowAnimHwnd, this, hwnd, target, /*useMax=*/false,
                                          /*useRestore=*/true, Win32SnapZone::None, this->darkMode,
                                          isReduceMotionEnabled(), 200);
        } else {
            saveFloatingIfNeeded();
            RECT target{wa.left, wa.top, wa.left + halfW, wa.bottom};
            this->currentSnapZone = Win32SnapZone::Left;
            startSupersetWindowTransition(this->windowAnimHwnd, this, hwnd, target, /*useMax=*/false,
                                          /*useRestore=*/true, Win32SnapZone::Left, this->darkMode,
                                          isReduceMotionEnabled(), 200);
        }
    } else if (vkCode == VK_RIGHT) {
        if (this->currentSnapZone == Win32SnapZone::Left) {
            RECT target{this->savedFloatingLeft, this->savedFloatingTop,
                        this->savedFloatingLeft + std::max(480, this->savedFloatingWidth),
                        this->savedFloatingTop + std::max(360, this->savedFloatingHeight)};
            this->currentSnapZone = Win32SnapZone::None;
            startSupersetWindowTransition(this->windowAnimHwnd, this, hwnd, target, /*useMax=*/false,
                                          /*useRestore=*/true, Win32SnapZone::None, this->darkMode,
                                          isReduceMotionEnabled(), 200);
        } else {
            saveFloatingIfNeeded();
            RECT target{wa.left + halfW, wa.top, wa.right, wa.bottom};
            this->currentSnapZone = Win32SnapZone::Right;
            startSupersetWindowTransition(this->windowAnimHwnd, this, hwnd, target, /*useMax=*/false,
                                          /*useRestore=*/true, Win32SnapZone::Right, this->darkMode,
                                          isReduceMotionEnabled(), 200);
        }
    }
}

void MainWindow::syncWin32WindowState(void* hwndPtr) {
    HWND hwnd = static_cast<HWND>(hwndPtr);
    if (!hwnd || IsIconic(hwnd)) {
        return;
    }
    const bool zoomed = (IsZoomed(hwnd) != FALSE);
    if (zoomed != this->maximized) {
        this->maximized = zoomed;
        refreshWinMaximizeGlyph();
    }
    if (zoomed) {
        this->currentSnapZone = Win32SnapZone::Maximize;
        if (!this->win32TrueFullscreen) {
            HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            RECT rc{};
            if (GetMonitorInfoW(mon, &mi) && GetWindowRect(hwnd, &rc)) {
                if (rc.left != mi.rcWork.left || rc.top != mi.rcWork.top ||
                    rc.right != mi.rcWork.right || rc.bottom != mi.rcWork.bottom) {
                    SetWindowPos(hwnd, nullptr, mi.rcWork.left, mi.rcWork.top,
                                 mi.rcWork.right - mi.rcWork.left, mi.rcWork.bottom - mi.rcWork.top,
                                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                }
            }
        }
    } else if (this->currentSnapZone != Win32SnapZone::None && !this->win32DraggingCaption &&
               !this->win32TrueFullscreen) {
        bool stillSnapped = false;
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        RECT rc{};
        if (GetMonitorInfoW(mon, &mi) && GetWindowRect(hwnd, &rc)) {
            const bool touchesEdge = (std::abs(rc.left - mi.rcWork.left) <= 6) ||
                                     (std::abs(rc.right - mi.rcWork.right) <= 6) ||
                                     (std::abs(rc.top - mi.rcWork.top) <= 6) ||
                                     (std::abs(rc.bottom - mi.rcWork.bottom) <= 6);
            stillSnapped = touchesEdge;
        }
        if (!stillSnapped || this->currentSnapZone == Win32SnapZone::Maximize) {
            this->currentSnapZone = Win32SnapZone::None;
        }
    }
    syncWin32WindowCornerPreference(hwnd);
}
#endif

void MainWindow::installWin32BorderlessSubclass() {
#ifdef _WIN32
    if (!this->window || !gtk_widget_get_realized(this->window)) {
        return;
    }
    GdkWindow* gdkWin = gtk_widget_get_window(this->window);
    if (!gdkWin || !GDK_IS_WIN32_WINDOW(gdkWin)) {
        return;
    }
    HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
    if (!hwnd) {
        return;
    }
    if (g_win32Subclasses.find(hwnd) == g_win32Subclasses.end()) {
        auto orig = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(mainWindowBorderlessSubclassProc)));
        if (orig) {
            g_win32Subclasses[hwnd] = Win32SubclassEntry{orig, this};
        }
    }
    // Keep gdk-win32's pure 0px borderless style (NO WS_CAPTION / NO WS_THICKFRAME)
    // so AdjustWindowRectEx inside GTK/Wintab always returns 0px offset (1:1 pen accuracy).
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if ((style & (WS_CAPTION | WS_THICKFRAME)) != 0) {
        style &= ~(WS_CAPTION | WS_THICKFRAME);
        SetWindowLongPtrW(hwnd, GWL_STYLE, style);
    }
    this->lastWin32CornerPref = 0;
    syncWin32WindowCornerPreference(hwnd);
    if (this->focusMode || this->gtkFullscreenRequested) {
        updateTrueFullscreenState();
    } else if (IsZoomed(hwnd)) {
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            SetWindowPos(hwnd, nullptr, mi.rcWork.left, mi.rcWork.top, mi.rcWork.right - mi.rcWork.left,
                         mi.rcWork.bottom - mi.rcWork.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
    }
#endif
}

void MainWindow::uninstallWin32BorderlessSubclass() {
#ifdef _WIN32
    cancelWin32MaxHoverTimer();
    destroySnapPreviewState(this->snapPreviewHwnd);
    destroySnapFlyoutState(this->snapFlyoutHwnd);
    destroyWindowAnimState(this->windowAnimHwnd);
    for (auto it = g_win32Subclasses.begin(); it != g_win32Subclasses.end();) {
        if (it->second.win == this) {
            SetWindowLongPtrW(it->first, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(it->second.origProc));
            it = g_win32Subclasses.erase(it);
        } else {
            ++it;
        }
    }
#endif
}

gboolean MainWindow::onHeaderLeftGlyphDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* d = static_cast<LeftGlyphCtx*>(userData);
    if (!d || !d->win) {
        return FALSE;
    }
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);
    const double cx = w * 0.5;
    const double cy = h * 0.5;
    const bool dark = d->win->isDarkTheme();

    cairo_save(cr);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    switch (d->glyph) {
        case LeftGlyph::BrandLogo: {
            // Refined Studio brand disc (radius 15.0 for balanced 54px topbar proportion)
            cairo_arc(cr, cx - 1.0, cy, 15.0, 0.0, 2.0 * M_PI);
            if (dark) {
                cairo_set_source_rgb(cr, 0.855, 0.878, 0.918);  // #DAE0EA
            } else {
                cairo_set_source_rgb(cr, 0.161, 0.373, 0.812);  // #295FCF
            }
            cairo_fill(cr);

            // Stylized open notebook page + diagonal ink flourish inside disc
            const double icx = cx - 1.0;
            if (dark) {
                cairo_set_source_rgb(cr, 0.114, 0.176, 0.306);  // #1D2D4E
            } else {
                cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
            }
            cairo_set_line_width(cr, 1.75);
            cairo_move_to(cr, icx - 5.6, cy - 6.5);
            cairo_line_to(cr, icx + 1.5, cy - 6.5);
            cairo_line_to(cr, icx + 5.3, cy - 2.7);
            cairo_line_to(cr, icx + 5.3, cy + 6.5);
            cairo_line_to(cr, icx - 5.6, cy + 6.5);
            cairo_close_path(cr);
            cairo_stroke(cr);

            cairo_move_to(cr, icx - 3.2, cy + 2.7);
            cairo_curve_to(cr, icx - 0.8, cy - 1.8, icx + 1.0, cy + 3.0, icx + 3.0, cy - 1.2);
            cairo_stroke(cr);
            break;
        }
        case LeftGlyph::SidebarToggle: {
            if (d->win->pageOverviewVisible) {
                if (dark) {
                    cairo_set_source_rgb(cr, 0x93 / 255.0, 0xC5 / 255.0, 0xFD / 255.0);
                } else {
                    cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
                }
                const double cw = 7.4;
                const double ch = 6.2;
                const double gap = 2.6;
                const double x0 = cx - (cw * 2.0 + gap) * 0.5;
                const double y0 = cy - (ch * 2.0 + gap) * 0.5;
                drawRoundedBoxPath(cr, x0, y0, cw, ch, 1.5);
                cairo_fill(cr);
                drawRoundedBoxPath(cr, x0 + cw + gap, y0, cw, ch, 1.5);
                cairo_fill(cr);
                drawRoundedBoxPath(cr, x0, y0 + ch + gap, cw, ch, 1.5);
                cairo_fill(cr);
                drawRoundedBoxPath(cr, x0 + cw + gap, y0 + ch + gap, cw, ch, 1.5);
                cairo_fill(cr);
                break;
            }
            if (dark) {
                cairo_set_source_rgba(cr, 0.84, 0.88, 0.94, d->win->sidebarVisible ? 0.96 : 0.72);
            } else {
                cairo_set_source_rgba(cr, 0.18, 0.25, 0.35, d->win->sidebarVisible ? 0.96 : 0.70);
            }
            cairo_set_line_width(cr, 2.15);
            drawRoundedBoxPath(cr, cx - 10.5, cy - 8.8, 21.0, 17.6, 3.2);
            cairo_stroke(cr);
            cairo_move_to(cr, cx - 3.6, cy - 8.6);
            cairo_line_to(cr, cx - 3.6, cy + 8.6);
            cairo_stroke(cr);
            if (d->win->sidebarVisible) {
                drawRoundedBoxPath(cr, cx - 8.4, cy - 6.2, 3.3, 12.4, 1.2);
                cairo_fill(cr);
            }
            break;
        }
        case LeftGlyph::SaveStatus: {
            // Document outline with live green check (saved) or amber dot (unsaved) corner badge (144 DPI)
            const bool hasBadge = (d->win->docModified || d->win->docHasDiskPath);
            const double bx = cx + 6.4;
            const double by = cy + 6.6;
            cairo_save(cr);
            if (hasBadge) {
                // True even-odd clip cutout so the badge never paints a stale hardcoded background color patch.
                cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
                cairo_rectangle(cr, cx - 20.0, cy - 20.0, 40.0, 40.0);
                cairo_new_sub_path(cr);
                cairo_arc(cr, bx, by, 8.0, 0.0, 2.0 * M_PI);
                cairo_clip(cr);
            }
            if (dark) {
                cairo_set_source_rgba(cr, 0.86, 0.90, 0.95, 0.90);
            } else {
                cairo_set_source_rgba(cr, 0.18, 0.25, 0.35, 0.90);
            }
            cairo_set_line_width(cr, 2.1);
            cairo_move_to(cr, cx - 9.0, cy - 10.2);
            cairo_line_to(cr, cx + 1.5, cy - 10.2);
            cairo_line_to(cr, cx + 6.8, cy - 5.0);
            cairo_line_to(cr, cx + 6.8, cy + 10.0);
            cairo_line_to(cr, cx - 9.0, cy + 10.0);
            cairo_close_path(cr);
            cairo_stroke(cr);

            cairo_move_to(cr, cx + 1.5, cy - 10.2);
            cairo_line_to(cr, cx + 1.5, cy - 5.0);
            cairo_line_to(cr, cx + 6.8, cy - 5.0);
            cairo_stroke(cr);
            cairo_restore(cr);

            // Three-state corner status badge:
            //   unsaved edits -> amber dot
            //   saved on disk -> emerald check
            //   new blank note (not yet saved to disk) -> clean neutral document icon
            if (hasBadge) {
                cairo_arc(cr, bx, by, 6.5, 0.0, 2.0 * M_PI);
                if (d->win->docModified) {
                    cairo_set_source_rgb(cr, 0.961, 0.620, 0.043);  // #F59E0B amber unsaved
                    cairo_fill(cr);
                    cairo_arc(cr, bx, by, 2.1, 0.0, 2.0 * M_PI);
                    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
                    cairo_fill(cr);
                } else {
                    cairo_set_source_rgb(cr, 0.133, 0.773, 0.369);  // #22C55E emerald saved
                    cairo_fill(cr);
                    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
                    cairo_set_line_width(cr, 1.9);
                    cairo_move_to(cr, bx - 2.9, by + 0.2);
                    cairo_line_to(cr, bx - 0.7, by + 2.5);
                    cairo_line_to(cr, bx + 3.2, by - 2.2);
                    cairo_stroke(cr);
                }
            }
            break;
        }
        case LeftGlyph::Undo:
        case LeftGlyph::Redo: {
            const bool enabled = (d->glyph == LeftGlyph::Undo) ? d->win->canUndoCached : d->win->canRedoCached;
            const double alpha = enabled ? 0.90 : 0.30;
            if (dark) {
                cairo_set_source_rgba(cr, 0.84, 0.88, 0.94, alpha);
            } else {
                cairo_set_source_rgba(cr, 0.18, 0.25, 0.35, alpha);
            }
            cairo_set_line_width(cr, 2.15);
            const double dir = (d->glyph == LeftGlyph::Undo) ? 1.0 : -1.0;
            cairo_save(cr);
            cairo_translate(cr, cx, cy);
            cairo_scale(cr, dir, 1.0);
            cairo_move_to(cr, -4.8, -6.6);
            cairo_line_to(cr, -9.4, -2.2);
            cairo_line_to(cr, -4.8, 2.2);
            cairo_stroke(cr);
            cairo_move_to(cr, -8.8, -2.2);
            cairo_line_to(cr, 2.1, -2.2);
            cairo_arc(cr, 2.1, 2.8, 5.0, -M_PI * 0.5, M_PI * 0.5);
            cairo_line_to(cr, -3.5, 7.8);
            cairo_stroke(cr);
            cairo_restore(cr);
            break;
        }
        case LeftGlyph::DocTabIcon: {
            // Color-coded document sheet icon matching the Modern Studio file-type artwork family
            double ar = 0.36, ag = 0.43, ab = 0.54;  // neutral unsaved draft
            bool hasAccentBand = false;
            if (d->win->docHasDiskPath) {
                hasAccentBand = true;
                if (d->win->docFileExt == ".pdf") {
                    ar = 0.851;
                    ag = 0.282;
                    ab = 0.231;  // #D9483B PDF vermilion
                } else if (d->win->docFileExt == ".xopp") {
                    ar = 0.161;
                    ag = 0.373;
                    ab = 0.812;  // #295FCF XOPP indigo
                } else if (d->win->docFileExt == ".xopt") {
                    ar = 0.122;
                    ag = 0.541;
                    ab = 0.396;  // #1F8A65 XOPT pine green
                } else if (d->win->docFileExt == ".xoj") {
                    ar = 0.788;
                    ag = 0.478;
                    ab = 0.118;  // #C97A1E XOJ amber
                } else {
                    hasAccentBand = false;
                }
            }
            if (dark) {
                cairo_set_source_rgba(cr, 0.72, 0.77, 0.85, 0.88);
            } else {
                cairo_set_source_rgba(cr, 0.34, 0.41, 0.52, 0.90);
            }
            cairo_set_line_width(cr, 1.75);
            cairo_move_to(cr, cx - 6.8, cy - 8.6);
            cairo_line_to(cr, cx + 1.8, cy - 8.6);
            cairo_line_to(cr, cx + 6.8, cy - 3.6);
            cairo_line_to(cr, cx + 6.8, cy + 8.6);
            cairo_line_to(cr, cx - 6.8, cy + 8.6);
            cairo_close_path(cr);
            cairo_stroke(cr);
            cairo_move_to(cr, cx + 1.8, cy - 8.6);
            cairo_line_to(cr, cx + 1.8, cy - 3.6);
            cairo_line_to(cr, cx + 6.8, cy - 3.6);
            cairo_stroke(cr);
            if (hasAccentBand) {
                cairo_set_source_rgba(cr, ar, ag, ab, 0.95);
                drawRoundedBoxPath(cr, cx - 5.2, cy + 1.8, 10.4, 4.6, 1.6);
                cairo_fill(cr);
            } else {
                cairo_set_source_rgba(cr, ar, ag, ab, 0.45);
                cairo_set_line_width(cr, 1.4);
                cairo_move_to(cr, cx - 3.8, cy + 0.4);
                cairo_line_to(cr, cx + 3.4, cy + 0.4);
                cairo_move_to(cr, cx - 3.8, cy + 4.2);
                cairo_line_to(cr, cx + 1.6, cy + 4.2);
                cairo_stroke(cr);
            }
            break;
        }
    }
    cairo_restore(cr);
    return FALSE;
}

gboolean MainWindow::onDocTabDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    const double w = gtk_widget_get_allocated_width(widget);
    const double h = gtk_widget_get_allocated_height(widget);
    const bool dark = self && self->isDarkTheme();
    const double padY = std::clamp(h * 0.16, 6.0, 10.0);
    const double pillH = std::max(24.0, h - padY * 2.0);
    const double pillW = std::max(40.0, w - 4.0);

    cairo_save(cr);
    drawRoundedBoxPath(cr, 2.0, padY, pillW, pillH, 10.0);
    if (dark) {
        cairo_set_source_rgb(cr, 0x24 / 255.0, 0x2B / 255.0, 0x38 / 255.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0x34 / 255.0, 0x3E / 255.0, 0x50 / 255.0);
    } else {
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0xDA / 255.0, 0xE3 / 255.0, 0xEE / 255.0);
    }
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    cairo_restore(cr);
    return FALSE;
}

gboolean MainWindow::onPlusBtnDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);
    const double cx = w * 0.5;
    const double cy = h * 0.5;
    const bool dark = self && self->isDarkTheme();
    const bool hovered = (gtk_widget_get_state_flags(widget) & GTK_STATE_FLAG_PRELIGHT) != 0;
    const bool popOpen = self && self->newWindowPopover && gtk_widget_get_visible(self->newWindowPopover);

    cairo_save(cr);
    if (hovered || popOpen) {
        drawRoundedBoxPath(cr, 2.0, 2.0, std::max(0.0, w - 4.0), std::max(0.0, h - 4.0), 8.0);
        if (dark) {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, popOpen ? 0.14 : 0.10);
        } else {
            cairo_set_source_rgba(cr, 0x20 / 255.0, 0x32 / 255.0, 0x4A / 255.0, popOpen ? 0.11 : 0.08);
        }
        cairo_fill(cr);
    }

    if (dark) {
        if (hovered || popOpen) {
            cairo_set_source_rgb(cr, 0xED / 255.0, 0xF2 / 255.0, 0xFB / 255.0);
        } else {
            cairo_set_source_rgb(cr, 0xCC / 255.0, 0xD5 / 255.0, 0xE3 / 255.0);
        }
    } else {
        if (hovered || popOpen) {
            cairo_set_source_rgb(cr, 0x20 / 255.0, 0x32 / 255.0, 0x4A / 255.0);
        } else {
            cairo_set_source_rgb(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0);
        }
    }
    const double arm = std::min(w, h) * 0.21;
    cairo_set_line_width(cr, 1.75);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, cx - arm, cy);
    cairo_line_to(cr, cx + arm, cy);
    cairo_move_to(cr, cx, cy - arm);
    cairo_line_to(cr, cx, cy + arm);
    cairo_stroke(cr);
    cairo_restore(cr);
    return TRUE;
}

gboolean MainWindow::onWinCtrlDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* ctx = static_cast<WinCtrlCtx*>(userData);
    if (!ctx || !ctx->win) {
        return FALSE;
    }
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);
    const double cx = w * 0.5;
    const double cy = h * 0.5;
    const bool dark = ctx->win->isDarkTheme();
    const bool hovered = (gtk_widget_get_state_flags(widget) & GTK_STATE_FLAG_PRELIGHT) != 0;

    cairo_save(cr);
    if (hovered) {
        if (ctx->glyph == WinCtrlGlyph::Close) {
            cairo_set_source_rgb(cr, 0.910, 0.067, 0.137);  // #E81123 Windows close red
        } else if (dark) {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.08);
        } else {
            cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.06);
        }
        cairo_rectangle(cr, 0.0, 0.0, w, h);
        cairo_fill(cr);
    }

    if (ctx->glyph == WinCtrlGlyph::Close && hovered) {
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    } else if (dark) {
        cairo_set_source_rgba(cr, 0.80, 0.84, 0.90, 0.86);
    } else {
        cairo_set_source_rgba(cr, 0.16, 0.22, 0.30, 0.86);
    }
    cairo_set_line_width(cr, 1.65);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    switch (ctx->glyph) {
        case WinCtrlGlyph::Minimize: {
            cairo_move_to(cr, cx - 7.2, std::floor(cy) + 0.5);
            cairo_line_to(cr, cx + 7.2, std::floor(cy) + 0.5);
            cairo_stroke(cr);
            break;
        }
        case WinCtrlGlyph::Maximize: {
            if (ctx->win->isMaximized()) {
                // Overlapping restore rounded squares using true even-odd clip cutout (no hardcoded bg patch)
                cairo_save(cr);
                cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
                cairo_rectangle(cr, cx - 20.0, cy - 20.0, 40.0, 40.0);
                cairo_new_sub_path(cr);
                drawRoundedBoxPath(cr, cx - 7.2, cy - 3.6, 10.8, 10.8, 2.0);
                cairo_clip(cr);
                drawRoundedBoxPath(cr, cx - 3.6, cy - 7.2, 10.8, 10.8, 2.0);
                cairo_stroke(cr);
                cairo_restore(cr);
                drawRoundedBoxPath(cr, cx - 7.2, cy - 3.6, 10.8, 10.8, 2.0);
                cairo_stroke(cr);
            } else {
                drawRoundedBoxPath(cr, cx - 6.8, cy - 6.8, 13.6, 13.6, 2.0);
                cairo_stroke(cr);
            }
            break;
        }
        case WinCtrlGlyph::Close: {
            cairo_move_to(cr, cx - 6.6, cy - 6.6);
            cairo_line_to(cr, cx + 6.6, cy + 6.6);
            cairo_move_to(cr, cx + 6.6, cy - 6.6);
            cairo_line_to(cr, cx - 6.6, cy + 6.6);
            cairo_stroke(cr);
            break;
        }
    }
    cairo_restore(cr);
    return TRUE;
}

gboolean MainWindow::onCaptionButtonPress(GtkWidget*, GdkEventButton* event, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    if (!self || !event) {
        return FALSE;
    }
    if (event->type == GDK_2BUTTON_PRESS && event->button == 1) {
        self->captionDragPending = false;
#ifdef _WIN32
        self->win32DraggingCaption = false;
        self->hideSnapPreviewOverlay();
        self->toggleWin32MaximizeOrRestore();
        return TRUE;
#else
        if (self->isMaximized()) {
            gtk_window_unmaximize(GTK_WINDOW(self->window));
        } else {
            gtk_window_maximize(GTK_WINDOW(self->window));
        }
        return TRUE;
#endif
    }
    if (event->type == GDK_BUTTON_PRESS && event->button == 1) {
        self->captionDragPending = true;
        self->captionDragStartX = event->x_root;
        self->captionDragStartY = event->y_root;
#ifdef _WIN32
        self->win32DraggingCaption = false;
        self->hideSnapPreviewOverlay();
        self->hideSnapLayoutFlyout();
        if (GdkWindow* gdkWin = gtk_widget_get_window(self->window); gdkWin && GDK_IS_WIN32_WINDOW(gdkWin)) {
            HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
            POINT pt{};
            RECT rc{};
            if (GetCursorPos(&pt) && GetWindowRect(hwnd, &rc)) {
                self->dragGrabOffsetX = pt.x - rc.left;
                self->dragGrabOffsetY = pt.y - rc.top;
            }
        }
#endif
        return TRUE;
    }
#ifdef _WIN32
    if (event->type == GDK_BUTTON_PRESS && event->button == 3 && gtk_widget_get_realized(self->window)) {
        GdkWindow* gdkWin = gtk_widget_get_window(self->window);
        if (gdkWin && GDK_IS_WIN32_WINDOW(gdkWin)) {
            HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
            HMENU menu = CreatePopupMenu();
            if (menu) {
                const bool isMaxOrSnap = (IsZoomed(hwnd) != FALSE) || self->currentSnapZone != Win32SnapZone::None;
                AppendMenuW(menu, isMaxOrSnap ? MF_STRING : MF_STRING | MF_GRAYED, 1, L"还原");
                AppendMenuW(menu, (IsZoomed(hwnd) != FALSE) ? MF_STRING | MF_GRAYED : MF_STRING, 2, L"最大化");
                AppendMenuW(menu, MF_STRING, 3, L"贴靠左半屏");
                AppendMenuW(menu, MF_STRING, 4, L"贴靠右半屏");
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(menu, MF_STRING, 5, L"最小化");
                AppendMenuW(menu, MF_STRING, 6, L"关闭");
                POINT pt{};
                GetCursorPos(&pt);
                const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
                DestroyMenu(menu);
                switch (cmd) {
                    case 1:
                        self->handleWin32SnapHotkey(VK_DOWN);
                        break;
                    case 2:
                        self->handleWin32SnapHotkey(VK_UP);
                        break;
                    case 3:
                        self->currentSnapZone = Win32SnapZone::None;
                        self->handleWin32SnapHotkey(VK_LEFT);
                        break;
                    case 4:
                        self->currentSnapZone = Win32SnapZone::None;
                        self->handleWin32SnapHotkey(VK_RIGHT);
                        break;
                    case 5:
                        self->animateWin32Minimize();
                        break;
                    case 6:
                        self->control->quit();
                        break;
                    default:
                        break;
                }
            }
        }
        return TRUE;
    }
#endif
    return FALSE;
}

gboolean MainWindow::onCaptionMotion(GtkWidget*, GdkEventMotion* event, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    if (!self || !event) {
        return FALSE;
    }
#ifdef _WIN32
    if (!self->captionDragPending && !self->win32DraggingCaption) {
        return FALSE;
    }
    if ((event->state & GDK_BUTTON1_MASK) == 0) {
        self->captionDragPending = false;
        self->win32DraggingCaption = false;
        self->hideSnapPreviewOverlay();
        return FALSE;
    }
    GdkWindow* gdkWin = gtk_widget_get_window(self->window);
    if (!gdkWin || !GDK_IS_WIN32_WINDOW(gdkWin)) {
        return FALSE;
    }
    HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
    if (!hwnd || self->win32TrueFullscreen) {
        return FALSE;
    }
    POINT pt{};
    if (!GetCursorPos(&pt)) {
        return FALSE;
    }
    if (!self->win32DraggingCaption) {
        const double dx = std::abs(event->x_root - self->captionDragStartX);
        const double dy = std::abs(event->y_root - self->captionDragStartY);
        if (dx <= 4.0 && dy <= 4.0) {
            return FALSE;
        }
        self->captionDragPending = false;
        self->win32DraggingCaption = true;

        // Tear-off restore when dragging away from maximized or snapped state
        if (IsZoomed(hwnd) || self->currentSnapZone != Win32SnapZone::None) {
            RECT curRc{};
            GetWindowRect(hwnd, &curRc);
            const double ratio = std::clamp(
                    static_cast<double>(pt.x - curRc.left) / static_cast<double>(std::max(1L, curRc.right - curRc.left)),
                    0.12, 0.88);
            if (IsZoomed(hwnd)) {
                ShowWindow(hwnd, SW_RESTORE);
            }
            self->currentSnapZone = Win32SnapZone::None;
            const int targetW = std::max(480, self->savedFloatingWidth);
            const int targetH = std::max(360, self->savedFloatingHeight);
            self->dragGrabOffsetX = static_cast<int>(ratio * targetW);
            self->dragGrabOffsetY = std::clamp(static_cast<int>(pt.y - curRc.top), 12, 48);
            SetWindowPos(hwnd, nullptr, pt.x - self->dragGrabOffsetX, pt.y - self->dragGrabOffsetY, targetW, targetH,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            self->syncWin32WindowState(hwnd);
        }
    }

    SetWindowPos(hwnd, nullptr, pt.x - self->dragGrabOffsetX, pt.y - self->dragGrabOffsetY, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        const RECT wa = mi.rcWork;
        const int centerX = (wa.left + wa.right) / 2;
        const bool inTopSnapZone = (pt.y <= wa.top + 148 && std::abs(pt.x - centerX) <= 320);

        if (SnapFlyoutState* fst = ensureSnapFlyoutState(self->snapFlyoutHwnd, self, hwnd)) {
            fst->monitor = mon;
            fst->dark = self->darkMode;
            if (inTopSnapZone) {
                const int totalW = 468 + 24;
                fst->flyoutX = centerX - totalW / 2;
                fst->flyoutY = wa.top + 4;
                const bool modeChanged = (fst->mode != SnapFlyoutState::Mode::TopExpanded);
                fst->mode = SnapFlyoutState::Mode::TopExpanded;
                const int lx = pt.x - fst->flyoutX;
                const int ly = pt.y - fst->flyoutY;
                const int hit = hitTestFlyoutCell(fst, lx, ly);
                if (modeChanged || hit != fst->hoverIndex) {
                    fst->hoverIndex = hit;
                    setFlyoutClickThrough(fst->hwnd, true);
                    SetWindowPos(fst->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    renderSnapFlyout(fst);
                }
                if (hit >= 0) {
                    const RECT cellTarget = computeTargetMonitorRectForCell(mon, hit);
                    self->updateSnapPreviewToRect(&cellTarget, kSnapLayoutCells[hit].zone);
                } else {
                    RECT edgeTarget{};
                    const Win32SnapZone edgeZone = (pt.y <= wa.top + 10) ? Win32SnapZone::Maximize : Win32SnapZone::None;
                    if (edgeZone == Win32SnapZone::Maximize) {
                        edgeTarget = wa;
                        self->updateSnapPreviewToRect(&edgeTarget, Win32SnapZone::Maximize);
                    } else {
                        self->hideSnapPreviewOverlay();
                    }
                }
                return TRUE;
            } else {
                const int pillTotalW = 136 + 20;
                fst->flyoutX = centerX - pillTotalW / 2;
                fst->flyoutY = wa.top + 2;
                if (fst->mode != SnapFlyoutState::Mode::TopPill) {
                    fst->mode = SnapFlyoutState::Mode::TopPill;
                    fst->hoverIndex = -1;
                    setFlyoutClickThrough(fst->hwnd, true);
                    SetWindowPos(fst->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    renderSnapFlyout(fst);
                }
            }
        }
    }

    RECT targetRect{};
    const Win32SnapZone zone = computeSnapZoneForCursor(pt, targetRect);
    if (zone == Win32SnapZone::None) {
        self->hideSnapPreviewOverlay();
    } else {
        self->updateSnapPreviewToRect(&targetRect, zone);
    }
    return TRUE;
#else
    if (!self->captionDragPending) {
        return FALSE;
    }
    if ((event->state & GDK_BUTTON1_MASK) == 0) {
        self->captionDragPending = false;
        return FALSE;
    }
    const double dx = std::abs(event->x_root - self->captionDragStartX);
    const double dy = std::abs(event->y_root - self->captionDragStartY);
    if (dx > 3.0 || dy > 3.0) {
        self->captionDragPending = false;
        gtk_window_begin_move_drag(GTK_WINDOW(self->window), 1, static_cast<gint>(event->x_root),
                                   static_cast<gint>(event->y_root), event->time);
        return TRUE;
    }
    return FALSE;
#endif
}

gboolean MainWindow::onCaptionButtonRelease(GtkWidget*, GdkEventButton*, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    if (!self) {
        return FALSE;
    }
    self->captionDragPending = false;
#ifdef _WIN32
    if (self->win32DraggingCaption) {
        self->win32DraggingCaption = false;
        int flyoutHit = -1;
        HMONITOR flyoutMon = nullptr;
        if (self->snapFlyoutHwnd) {
            auto* fst = static_cast<SnapFlyoutState*>(self->snapFlyoutHwnd);
            if (fst->mode == SnapFlyoutState::Mode::TopExpanded && fst->hoverIndex >= 0) {
                flyoutHit = fst->hoverIndex;
                flyoutMon = fst->monitor;
            }
        }
        self->hideTopSnapBar();
        const Win32SnapZone zone = self->previewSnapZone;
        self->hideSnapPreviewOverlay();

        if (flyoutHit >= 0 && flyoutMon) {
            const RECT cellTarget = computeTargetMonitorRectForCell(flyoutMon, flyoutHit);
            self->applyWin32SnapToRect(&cellTarget, kSnapLayoutCells[flyoutHit].zone, false);
            return TRUE;
        }

        if (zone != Win32SnapZone::None) {
            POINT pt{};
            RECT targetRect{};
            if (GetCursorPos(&pt) && computeSnapZoneForCursor(pt, targetRect) != Win32SnapZone::None) {
                self->applyWin32SnapToRect(&targetRect, zone, zone == Win32SnapZone::Maximize);
            }
        }
        return TRUE;
    }
#endif
    return FALSE;
}

void MainWindow::spawnNewXournalWindow(const fs::path& path) const {
#ifdef _WIN32
    wchar_t exePath[MAX_PATH] = {0};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0) {
        return;
    }
    std::wstring cmdLine = L"\"";
    cmdLine += exePath;
    cmdLine += L"\"";
    if (!path.empty()) {
        cmdLine += L" \"";
        cmdLine += path.wstring();
        cmdLine += L"\"";
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exePath, cmdLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
#else
    if (path.empty()) {
        const char* argv[] = {"xournalpp", nullptr};
        g_spawn_async(nullptr, const_cast<gchar**>(argv), nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr,
                      nullptr);
    } else {
        std::string pStr(char_cast(path.u8string()));
        const char* argv[] = {"xournalpp", pStr.c_str(), nullptr};
        g_spawn_async(nullptr, const_cast<gchar**>(argv), nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr,
                      nullptr);
    }
#endif
}

void MainWindow::openPathInNewOrCurrentWindow(const fs::path& path) {
    if (path.empty()) {
        spawnNewXournalWindow({});
        return;
    }
    bool currentIsPristineEmpty = false;
    if (this->control && this->control->getDocument()) {
        Document* doc = this->control->getDocument();
        doc->lock_shared();
        const bool noPath = doc->getFilepath().empty() && doc->getPdfFilepath().empty();
        doc->unlock_shared();
        const bool unchanged = !this->control->getUndoRedoHandler() || !this->control->getUndoRedoHandler()->isChanged();
        currentIsPristineEmpty = noPath && unchanged;
    }
    if (currentIsPristineEmpty) {
        this->control->openFileWithoutSavingTheCurrentDocument(path, false, -1, [](bool) {});
    } else {
        spawnNewXournalWindow(path);
    }
}

MainWindow::RightAiLayoutTier MainWindow::computeAiLayoutTierForWidth(int winW) const {
    const double rawScale = StudioDpi::getUiDpiScale(this->window);
    // At 100% DPI: exact 1440 / 1100 / 640 px.
    // At 150% DPI: ~1836 / 1402 / 816 px so an 880px half-screen window gets OverlayDrawer with visible PDF + HUD
    // instead of being swallowed by FullHeightSheet.
    const double effScale = (rawScale <= 1.02) ? 1.0 : (1.0 + (rawScale - 1.0) * 0.55);
    const int w1440 = static_cast<int>(std::lround(1440.0 * effScale));
    const int w1100 = static_cast<int>(std::lround(1100.0 * effScale));
    const int w640 = static_cast<int>(std::lround(640.0 * effScale));
    const int hyst = static_cast<int>(std::lround(8.0 * effScale));
    const auto cur = this->rightAiLayoutTier;

    if (winW >= (cur == RightAiLayoutTier::SplitDualSidebar ? w1440 - hyst : w1440)) {
        return RightAiLayoutTier::SplitDualSidebar;
    }
    if (winW >= (cur == RightAiLayoutTier::SplitAutoCollapseLeft ? w1100 - hyst : w1100)) {
        return RightAiLayoutTier::SplitAutoCollapseLeft;
    }
    if (winW >= (cur == RightAiLayoutTier::OverlayDrawer ? w640 - hyst : w640)) {
        return RightAiLayoutTier::OverlayDrawer;
    }
    return RightAiLayoutTier::FullHeightSheet;
}

gboolean MainWindow::onCanvasOverlayChildPosition(GtkOverlay* overlay, GtkWidget* widget, GdkRectangle* alloc,
                                                  gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    if (!self || !overlay || !widget || !alloc) {
        return FALSE;
    }
    const int ovW = gtk_widget_get_allocated_width(GTK_WIDGET(overlay));
    const int ovH = gtk_widget_get_allocated_height(GTK_WIDGET(overlay));
    if (ovW <= 10 || ovH <= 10) {
        return FALSE;
    }

    if (widget == self->rightAiOverlayBox) {
        if (self->rightAiLayoutTier == RightAiLayoutTier::OverlayDrawer) {
            const int drawerW = std::max(StudioDpi::dp(300.0, self->window), self->rightAiOverlayTargetW);
            const int visW = std::clamp(self->rightAiOverlayCurVisW, 0, drawerW);
            alloc->x = ovW - visW;
            alloc->y = 0;
            alloc->width = drawerW;
            alloc->height = ovH;
            return TRUE;
        }
        // FullHeightSheet (<640dp): subtle vertical slide + opacity fade
        const double inv = 1.0 - std::clamp(self->rightAiSheetSlideProgress, 0.0, 1.0);
        alloc->x = 0;
        alloc->y = static_cast<int>(std::lround(inv * StudioDpi::dp(12.0, self->window)));
        alloc->width = ovW;
        alloc->height = ovH;
        return TRUE;
    }

    if (widget == self->topPillShelf) {
        GtkRequisition nat{};
        gtk_widget_get_preferred_size(widget, nullptr, &nat);
        const int availW = ((self->rightAiDrawerVisible || self->rightAiClosingAnim) &&
                            self->rightAiLayoutTier == RightAiLayoutTier::OverlayDrawer)
                                   ? std::max(80, ovW - self->rightAiOverlayCurVisW)
                                   : ovW;
        const int pw = std::min(availW, std::max(1, nat.width));
        const int ph = std::max(1, nat.height);
        const int baseY = StudioDpi::dp(10.0, self->window);
        const int offY = self->lastAllocatedTopPillOffset;
        alloc->x = std::max(0, (availW - pw) / 2);
        alloc->y = std::max(0, baseY + offY);
        alloc->width = pw;
        alloc->height = ph;
        return TRUE;
    }

    if (widget == self->miniInkEventBox) {
        GtkRequisition nat{};
        gtk_widget_get_preferred_size(widget, nullptr, &nat);
        const int availW = ((self->rightAiDrawerVisible || self->rightAiClosingAnim) &&
                            self->rightAiLayoutTier == RightAiLayoutTier::OverlayDrawer)
                                   ? std::max(1, ovW - self->rightAiOverlayCurVisW)
                                   : std::max(1, ovW);
        const int pw = std::min(availW, std::max(1, nat.width));
        const int ph = std::max(1, nat.height);
        const int baseY = StudioDpi::dp(14.0, self->window);
        const int offY = self->lastAllocatedMiniInkOffset;
        alloc->x = std::max(0, (availW - pw) / 2);
        alloc->y = std::max(0, baseY + offY);
        alloc->width = pw;
        alloc->height = ph;
        return TRUE;
    }

    if (widget == self->lassoAiPillBox) {
        GtkRequisition nat{};
        gtk_widget_get_preferred_size(widget, nullptr, &nat);
        const int pw = std::max(120, nat.width);
        const int ph = std::max(34, nat.height);
        const int sidePad = StudioDpi::dp(10.0, self->window);
        const int gap = StudioDpi::dp(10.0, self->window);
        const int topSafe = self->getTopPillClearance() + StudioDpi::dp(6.0, self->window);
        const int bottomSafe = ovH - StudioDpi::dp(58.0, self->window);
        const int maxRight = (self->rightAiDrawerVisible && self->rightAiLayoutTier == RightAiLayoutTier::OverlayDrawer)
                                     ? std::max(sidePad + pw, ovW - self->rightAiOverlayCurVisW - sidePad)
                                     : (ovW - sidePad);

        int px = std::clamp(self->lassoAiAnchorX - pw / 2, sidePad, std::max(sidePad, maxRight - pw));
        int side = self->lassoAiLockedSide;
        if (side == 0) {
            side = (self->lassoAiAnchorBottomY + gap + ph <= bottomSafe) ? 1 : -1;
            self->lassoAiLockedSide = side;
        }
        int py = (side > 0) ? (self->lassoAiAnchorBottomY + gap) : (self->lassoAiAnchorY - gap - ph);
        py = std::clamp(py, topSafe, std::max(topSafe, bottomSafe - ph));
        const int dir = (side > 0) ? -1 : 1;
        const int offY = dir * static_cast<int>(
                                       std::lround((1.0 - self->lassoAiSlideProgress) *
                                                   StudioDpi::dp(6.0, self->window)));
        self->lassoAiLastOffsetPx = offY;
        alloc->x = px;
        alloc->y = std::clamp(py + offY, 2, std::max(2, ovH - ph - 2));
        alloc->width = pw;
        alloc->height = ph;
        return TRUE;
    }

    return FALSE;
}

int MainWindow::queryPanedHandleSize(GtkWidget* paned) const {
    if (!paned || !GTK_IS_PANED(paned)) {
        return 0;
    }
    gint handleSize = 1;
    gtk_widget_style_get(paned, "handle-size", &handleSize, nullptr);
    return std::max(0, static_cast<int>(handleSize));
}

int MainWindow::computeExpectedRightAiPanedAvailWidth(gint64 frameTimeUs) const {
    int expectedPanedW = 0;
    const int outerW = (this->panedContainerWidget && GTK_IS_WIDGET(this->panedContainerWidget.get()))
                               ? gtk_widget_get_allocated_width(this->panedContainerWidget.get())
                               : 0;
    if (outerW > 100) {
        const bool sidebarShown = this->sidebarWidget && gtk_widget_get_visible(this->sidebarWidget.get());
        if (sidebarShown) {
            const int outerHandle = queryPanedHandleSize(this->panedContainerWidget.get());
            int currSidebarW = 0;
            if (this->sidebarAnimating && this->sidebarAnimDurationUs > 0) {
                const gint64 elapsed = std::max<gint64>(0, frameTimeUs - this->sidebarAnimStartUs);
                const double t = std::clamp(
                        static_cast<double>(elapsed) / static_cast<double>(this->sidebarAnimDurationUs), 0.0, 1.0);
                const double inv = 1.0 - t;
                const double ease = 1.0 - inv * inv * inv * inv;
                currSidebarW = std::max(
                        0, static_cast<int>(std::lround(this->sidebarAnimFromW +
                                                        (this->sidebarAnimToW - this->sidebarAnimFromW) * ease)));
            } else {
                const int pos = gtk_paned_get_position(GTK_PANED(this->panedContainerWidget.get()));
                const bool sidebarRight =
                        this->control && this->control->getSettings() && this->control->getSettings()->isSidebarOnRight();
                currSidebarW = sidebarRight ? std::max(0, outerW - outerHandle - pos) : std::max(0, pos);
            }
            expectedPanedW = std::max(120, outerW - currSidebarW - outerHandle);
        } else {
            expectedPanedW = outerW;
        }
    } else if (this->rightAiPaned) {
        expectedPanedW = gtk_widget_get_allocated_width(this->rightAiPaned);
    }
    if (expectedPanedW <= 100 && this->window) {
        expectedPanedW = gtk_widget_get_allocated_width(this->window);
    }
    const int innerHandle = (this->rightAiDrawerBox && gtk_widget_get_visible(this->rightAiDrawerBox))
                                    ? queryPanedHandleSize(this->rightAiPaned)
                                    : 0;
    return std::max(0, expectedPanedW - innerHandle);
}

void MainWindow::refreshCanvasChromeAfterDrawerSettle() {
    if (this->isDestroying) {
        return;
    }
    if (this->control && this->control->getZoomControl()) {
        this->control->getZoomControl()->flushPassiveZoomRerender();
    }
    if (this->winXournal && gtk_widget_get_mapped(this->winXournal)) {
        const int vpW = gtk_widget_get_allocated_width(this->winXournal);
        if (vpW > 0) {
            scheduleTopPillScaleTierForWidth(vpW);
            if (this->floatingHud) {
                this->floatingHud->refreshForDpiAndWidth(vpW);
            }
        }
    }
}

void MainWindow::stopRightAiAnimation() {
    if (this->rightAiAnimTickId != 0) {
        if (this->boxContainerWidget && GTK_IS_WIDGET(this->boxContainerWidget.get()) &&
            !gtk_widget_in_destruction(this->boxContainerWidget.get())) {
            gtk_widget_remove_tick_callback(this->boxContainerWidget.get(), this->rightAiAnimTickId);
        }
        this->rightAiAnimTickId = 0;
    }
    this->rightAiAnimating = false;
}

void MainWindow::finalizeRightAiHide() {
    this->rightAiAnimating = false;
    this->rightAiClosingAnim = false;
    this->rightAiPanedInitDone = false;
    this->lastRightAiRelayoutWinW = 0;
    this->rightAiSplitCurVisW = 0;
    this->rightAiSplitTargetW = 0;
    this->rightAiOverlayCurVisW = 0;
    this->rightAiOverlayTargetW = 0;
    this->preAiSidebarSaved = false;
    this->pendingRightAiRelayout = false;
    this->rightAiSheetSlideProgress = 1.0;
    if (this->rightAiDrawerBox && GTK_IS_WIDGET(this->rightAiDrawerBox)) {
        if (this->rightAiPaned && GTK_IS_PANED(this->rightAiPaned) &&
            gtk_widget_get_parent(this->rightAiDrawerBox) == this->rightAiPaned) {
            gtk_container_child_set(GTK_CONTAINER(this->rightAiPaned), this->rightAiDrawerBox, "shrink", FALSE,
                                    nullptr);
        }
        gtk_widget_set_size_request(this->rightAiDrawerBox, -1, -1);
        gtk_widget_set_opacity(this->rightAiDrawerBox, 1.0);
        gtk_widget_hide(this->rightAiDrawerBox);
    }
    if (this->rightAiOverlayBox && GTK_IS_WIDGET(this->rightAiOverlayBox)) {
        gtk_widget_set_opacity(this->rightAiOverlayBox, 1.0);
        gtk_widget_hide(this->rightAiOverlayBox);
    }
    if (this->floatingHud && this->floatingHud->getWidget()) {
        this->floatingHud->setRightOverlayInsetPx(-1);
        if (this->hudSuppressedBySheet) {
            this->hudSuppressedBySheet = false;
            this->floatingHud->setSuppressed(this->focusMode);
        }
        const int vpW = this->winXournal ? gtk_widget_get_allocated_width(this->winXournal) : -1;
        this->floatingHud->refreshForDpiAndWidth(vpW);
    }
    if (this->topPillShelf && GTK_IS_WIDGET(this->topPillShelf)) {
        gtk_widget_set_margin_end(this->topPillShelf, 0);
    }
    if (this->translatePopover) {
        this->translatePopover->onResponsiveTierChanged(0);
        this->translatePopover->onDockedCloseAnimationFinished();
    }
    refreshCanvasChromeAfterDrawerSettle();
}

void MainWindow::applyRightAiOverlayWidth(int width) {
    this->rightAiOverlayCurVisW = std::max(0, width);
    if (this->canvasOverlayWidget) {
        gtk_widget_queue_allocate(GTK_WIDGET(this->canvasOverlayWidget));
    }
    const int ovW = this->canvasOverlayWidget ? gtk_widget_get_allocated_width(GTK_WIDGET(this->canvasOverlayWidget))
                                              : this->rightAiAnimTargetPanW;
    if (this->topPillShelf) {
        // Keep margin_end at 0: onCanvasOverlayChildPosition() already subtracts rightAiOverlayCurVisW
        gtk_widget_set_margin_end(this->topPillShelf, 0);
    }
    if (this->floatingHud && this->floatingHud->getWidget()) {
        const int hudMargin = (this->rightAiOverlayCurVisW > 0)
                                      ? (this->rightAiOverlayCurVisW + StudioDpi::dp(10.0, this->window))
                                      : -1;
        this->floatingHud->setRightOverlayInsetPx(hudMargin);
        if (ovW > 100) {
            this->floatingHud->updateResponsiveWidthOnly(std::max(120, ovW - this->rightAiOverlayCurVisW));
        }
    }
}

gboolean MainWindow::onRightAiAnimTick(GtkWidget*, GdkFrameClock* clock, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    if (!self || self->isDestroying) {
        if (self) self->rightAiAnimTickId = 0;
        return G_SOURCE_REMOVE;
    }
    const gint64 nowUs = self->resolveSharedAnimNowUs(clock);
    const gint64 elapsed = std::max<gint64>(0, nowUs - self->rightAiAnimStartUs);
    const double t =
            std::clamp(static_cast<double>(elapsed) / static_cast<double>(self->rightAiAnimDurationUs), 0.0, 1.0);
    const double inv = 1.0 - t;
    // Shared quartic ease-out curve with left sidebar drawer (210ms open / 180ms close)
    const double ease = 1.0 - inv * inv * inv * inv;
    const int curW = static_cast<int>(
            std::lround(self->rightAiAnimFromW + (self->rightAiAnimToW - self->rightAiAnimFromW) * ease));

    if (self->rightAiAnimSheetMode && self->rightAiOverlayBox) {
        self->rightAiSheetSlideProgress =
                std::clamp((self->rightAiAnimFromW + (self->rightAiAnimToW - self->rightAiAnimFromW) * ease) / 100.0,
                           0.0, 1.0);
        gtk_widget_set_opacity(self->rightAiOverlayBox, self->rightAiSheetSlideProgress);
        if (self->canvasOverlayWidget) {
            gtk_widget_queue_allocate(GTK_WIDGET(self->canvasOverlayWidget));
        }
    } else if (self->rightAiAnimOverlayMode && self->rightAiOverlayBox) {
        self->applyRightAiOverlayWidth(curW);
    } else if (self->rightAiPaned) {
        self->rightAiSplitCurVisW = std::max(0, curW);
        const int availW = self->computeExpectedRightAiPanedAvailWidth(nowUs);
        gtk_paned_set_position(GTK_PANED(self->rightAiPaned), std::max(0, availW - self->rightAiSplitCurVisW));
    }

    if (t >= 1.0) {
        self->rightAiAnimTickId = 0;
        self->rightAiAnimating = false;
        if (self->rightAiClosingAnim || !self->rightAiDrawerVisible) {
            self->finalizeRightAiHide();
        } else if (self->rightAiAnimOverlayMode && self->rightAiOverlayBox) {
            self->applyRightAiOverlayWidth(self->rightAiAnimToW);
            self->refreshCanvasChromeAfterDrawerSettle();
        } else if (self->rightAiAnimSheetMode && self->rightAiOverlayBox) {
            self->rightAiSheetSlideProgress = 1.0;
            gtk_widget_set_opacity(self->rightAiOverlayBox, 1.0);
            self->refreshCanvasChromeAfterDrawerSettle();
        } else if (self->rightAiPaned && self->rightAiDrawerBox) {
            self->rightAiSplitCurVisW = self->rightAiSplitTargetW;
            const int minSide = StudioDpi::dp(320.0, self->window);
            // Set min size BEFORE restoring shrink=FALSE so user dragging can never crush content below minSide
            gtk_widget_set_size_request(self->rightAiDrawerBox, minSide, -1);
            gtk_container_child_set(GTK_CONTAINER(self->rightAiPaned), self->rightAiDrawerBox, "shrink", FALSE,
                                    nullptr);
            const int availW = self->computeExpectedRightAiPanedAvailWidth(nowUs);
            gtk_paned_set_position(GTK_PANED(self->rightAiPaned), std::max(0, availW - self->rightAiSplitTargetW));
            self->refreshCanvasChromeAfterDrawerSettle();
        }
        if (self->pendingRightAiRelayout && self->rightAiDrawerVisible && !self->rightAiClosingAnim) {
            self->pendingRightAiRelayout = false;
            self->syncRightAiResponsiveLayout(true);
        }
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void MainWindow::startRightAiWidthAnim(int fromW, int toW, int panW, bool overlayMode, bool sheetMode,
                                       gint64 durationUs, gint64 sharedStartUs) {
    stopRightAiAnimation();
    const bool realized = this->window && gtk_widget_get_realized(this->window);
    if (!realized || isReduceMotionEnabled() || !this->boxContainerWidget) {
        if (sheetMode && this->rightAiOverlayBox) {
            this->rightAiSheetSlideProgress = this->rightAiClosingAnim ? 0.0 : 1.0;
            gtk_widget_set_opacity(this->rightAiOverlayBox, this->rightAiSheetSlideProgress);
            if (this->canvasOverlayWidget) gtk_widget_queue_allocate(GTK_WIDGET(this->canvasOverlayWidget));
        } else if (overlayMode && this->rightAiOverlayBox) {
            this->applyRightAiOverlayWidth(toW);
        } else if (this->rightAiPaned && panW > 0) {
            this->rightAiSplitCurVisW = std::max(0, toW);
            gtk_paned_set_position(GTK_PANED(this->rightAiPaned), std::max(0, panW - toW));
        }
        if (this->rightAiClosingAnim) {
            finalizeRightAiHide();
        } else {
            refreshCanvasChromeAfterDrawerSettle();
        }
        return;
    }
    this->rightAiAnimFromW = fromW;
    this->rightAiAnimToW = toW;
    this->rightAiAnimTargetPanW = panW;
    this->rightAiAnimOverlayMode = overlayMode;
    this->rightAiAnimSheetMode = sheetMode;
    this->rightAiAnimDurationUs = durationUs;
    this->rightAiAnimStartUs = (sharedStartUs > 0) ? sharedStartUs : g_get_monotonic_time();
    this->rightAiAnimating = true;
    this->rightAiAnimTickId =
            gtk_widget_add_tick_callback(this->boxContainerWidget.get(), onRightAiAnimTick, this, nullptr);
}

void MainWindow::syncRightAiResponsiveLayout(bool immediate) {
    if (!this->rightAiDrawerVisible || !this->rightAiPaned || !this->rightAiDrawerBox || !this->rightAiOverlayBox) {
        return;
    }
    int winW = this->window ? gtk_widget_get_allocated_width(this->window) : 0;
    if (winW <= 100 && this->boxContainerWidget) {
        winW = gtk_widget_get_allocated_width(this->boxContainerWidget.get());
    }
    if (winW <= 100) {
        winW = StudioDpi::dp(1280.0, this->window);
    }

    const RightAiLayoutTier tier = computeAiLayoutTierForWidth(winW);
    this->rightAiLayoutTier = tier;
    this->lastRightAiRelayoutWinW = winW;

    // Auto-collapse or restore left thumbnail sidebar according to responsive breakpoint
    bool sidebarAnimStartedNow = false;
    if (tier != RightAiLayoutTier::SplitDualSidebar) {
        if (this->preAiSidebarSaved && this->sidebarTargetVisible) {
            this->internalAiSidebarToggle = true;
            setSidebarVisible(false);
            this->internalAiSidebarToggle = false;
            sidebarAnimStartedNow = this->sidebarAnimating;
        }
    } else if (this->preAiSidebarSaved && this->preAiSidebarWasVisible && !this->sidebarTargetVisible) {
        this->internalAiSidebarToggle = true;
        setSidebarVisible(true);
        this->internalAiSidebarToggle = false;
        sidebarAnimStartedNow = this->sidebarAnimating;
    }

    auto reparentPanel = [](GtkWidget* panel, GtkWidget* targetBox) {
        if (!panel || !targetBox) return;
        GtkWidget* oldParent = gtk_widget_get_parent(panel);
        if (oldParent == targetBox) return;
        g_object_ref(panel);
        if (oldParent) {
            gtk_container_remove(GTK_CONTAINER(oldParent), panel);
        }
        gtk_box_pack_start(GTK_BOX(targetBox), panel, TRUE, TRUE, 0);
        g_object_unref(panel);
    };

    const bool isSplit = (tier == RightAiLayoutTier::SplitDualSidebar ||
                          tier == RightAiLayoutTier::SplitAutoCollapseLeft);
    if (isSplit) {
        if (this->hudSuppressedBySheet && this->floatingHud) {
            this->hudSuppressedBySheet = false;
            this->floatingHud->setSuppressed(this->focusMode);
        }
        reparentPanel(this->rightAiPanelWidget, this->rightAiDrawerBox);
        gtk_widget_set_opacity(this->rightAiOverlayBox, 1.0);
        gtk_widget_hide(this->rightAiOverlayBox);
        this->rightAiOverlayCurVisW = 0;
        this->rightAiOverlayTargetW = 0;

        const bool wasDrawerVisible = gtk_widget_get_visible(this->rightAiDrawerBox) != FALSE;
        const gint64 nowUs = g_get_monotonic_time();
        const int outerW = (this->panedContainerWidget && GTK_IS_WIDGET(this->panedContainerWidget.get()))
                                   ? gtk_widget_get_allocated_width(this->panedContainerWidget.get())
                                   : winW;
        const int innerHandle = queryPanedHandleSize(this->rightAiPaned);
        const int outerHandle = queryPanedHandleSize(this->panedContainerWidget.get());
        int settledSideW = 0;
        if (this->sidebarTargetVisible) {
            settledSideW = this->sidebarAnimating ? this->sidebarAnimToW : std::max(0, this->control->getSettings()->getSidebarWidth());
            settledSideW += outerHandle;
        }
        const int finalAvailW = std::max(320, ((outerW > 100) ? outerW : winW) - settledSideW - innerHandle);
        const int desiredW = std::clamp(
                static_cast<int>(winW * (tier == RightAiLayoutTier::SplitDualSidebar ? 0.29 : 0.34)),
                StudioDpi::dp(340.0, this->window), StudioDpi::dp(430.0, this->window));
        const int minSide = StudioDpi::dp(320.0, this->window);
        const int clampedW = std::min(desiredW, std::max(minSide, finalAvailW - StudioDpi::dp(520.0, this->window)));
        this->rightAiSplitTargetW = clampedW;

        gtk_widget_set_opacity(this->rightAiDrawerBox, 1.0);
        gtk_widget_show(this->rightAiDrawerBox);
        if (this->rightAiPanelWidget) gtk_widget_show(this->rightAiPanelWidget);

        const bool canAnimate = !immediate && !isReduceMotionEnabled() && this->window &&
                                gtk_widget_get_realized(this->window) && this->boxContainerWidget;
        if (canAnimate && (!this->rightAiPanedInitDone || this->rightAiSplitCurVisW != clampedW)) {
            const int startW = (wasDrawerVisible && this->rightAiPanedInitDone)
                                       ? std::clamp(this->rightAiSplitCurVisW, 0, clampedW)
                                       : 0;
            this->rightAiSplitCurVisW = startW;
            // Native GtkPaned child-window clip: keep inner drawer width rigid at clampedW during slide so Pango text never re-wraps per frame
            gtk_container_child_set(GTK_CONTAINER(this->rightAiPaned), this->rightAiDrawerBox, "shrink", TRUE,
                                    nullptr);
            gtk_widget_set_size_request(this->rightAiDrawerBox, clampedW, -1);
            const int startAvailW = computeExpectedRightAiPanedAvailWidth(nowUs);
            gtk_paned_set_position(GTK_PANED(this->rightAiPaned), std::max(0, startAvailW - startW));

            const gint64 durUs = std::max<gint64>(
                    70000, static_cast<gint64>(210000.0 * (clampedW - startW) / std::max(1, clampedW)));
            if (sidebarAnimStartedNow) {
                this->sidebarAnimStartUs = nowUs;
                this->sidebarAnimDurationUs = durUs;
            }
            this->rightAiPanedInitDone = true;
            startRightAiWidthAnim(startW, clampedW, finalAvailW, false, false, durUs, nowUs);
        } else {
            stopRightAiAnimation();
            this->rightAiSplitCurVisW = clampedW;
            this->rightAiPanedInitDone = true;
            gtk_widget_set_size_request(this->rightAiDrawerBox, minSide, -1);
            gtk_container_child_set(GTK_CONTAINER(this->rightAiPaned), this->rightAiDrawerBox, "shrink", FALSE,
                                    nullptr);
            const int availW = computeExpectedRightAiPanedAvailWidth(nowUs);
            const int targetPos = std::max(0, availW - clampedW);
            if (gtk_paned_get_position(GTK_PANED(this->rightAiPaned)) != targetPos) {
                gtk_paned_set_position(GTK_PANED(this->rightAiPaned), targetPos);
            }
            refreshCanvasChromeAfterDrawerSettle();
        }

        if (this->floatingHud && this->floatingHud->getWidget()) {
            this->floatingHud->setRightOverlayInsetPx(-1);
        }
        if (this->topPillShelf) {
            gtk_widget_set_margin_end(this->topPillShelf, 0);
        }
    } else if (tier == RightAiLayoutTier::OverlayDrawer) {
        if (this->hudSuppressedBySheet && this->floatingHud) {
            this->hudSuppressedBySheet = false;
            this->floatingHud->setSuppressed(this->focusMode);
        }
        reparentPanel(this->rightAiPanelWidget, this->rightAiOverlayBox);
        gtk_container_child_set(GTK_CONTAINER(this->rightAiPaned), this->rightAiDrawerBox, "shrink", FALSE, nullptr);
        gtk_widget_set_size_request(this->rightAiDrawerBox, -1, -1);
        gtk_widget_hide(this->rightAiDrawerBox);
        this->rightAiSplitCurVisW = 0;
        if (this->canvasOverlayWidget) {
            gtk_overlay_reorder_overlay(this->canvasOverlayWidget, this->rightAiOverlayBox, -1);
        }

        const int ovW = this->canvasOverlayWidget ? gtk_widget_get_allocated_width(GTK_WIDGET(this->canvasOverlayWidget))
                                                  : winW;
        const int refW = (ovW > 200) ? ovW : winW;
        const int drawerW = std::clamp(static_cast<int>(refW * 0.43), StudioDpi::dp(310.0, this->window),
                                       StudioDpi::dp(400.0, this->window));
        this->rightAiOverlayTargetW = drawerW;
        gtk_widget_set_opacity(this->rightAiOverlayBox, 1.0);
        gtk_widget_set_size_request(this->rightAiOverlayBox, drawerW, -1);
        gtk_widget_show(this->rightAiOverlayBox);
        if (this->rightAiPanelWidget) gtk_widget_show(this->rightAiPanelWidget);

        if (immediate) {
            stopRightAiAnimation();
            applyRightAiOverlayWidth(drawerW);
            refreshCanvasChromeAfterDrawerSettle();
        } else {
            const gint64 nowUs = g_get_monotonic_time();
            const int startW = std::clamp(this->rightAiOverlayCurVisW, 0, drawerW);
            applyRightAiOverlayWidth(startW);
            const gint64 dur = std::max<gint64>(60000, static_cast<gint64>(200000.0 * (drawerW - startW) /
                                                                           std::max(1, drawerW)));
            if (sidebarAnimStartedNow) {
                this->sidebarAnimStartUs = nowUs;
                this->sidebarAnimDurationUs = dur;
            }
            startRightAiWidthAnim(startW, drawerW, refW, true, false, dur, nowUs);
        }
    } else {
        // FullHeightSheet (< 640dp): full canvas width & height with smooth slide-fade and HUD temporarily suppressed
        reparentPanel(this->rightAiPanelWidget, this->rightAiOverlayBox);
        gtk_container_child_set(GTK_CONTAINER(this->rightAiPaned), this->rightAiDrawerBox, "shrink", FALSE, nullptr);
        gtk_widget_set_size_request(this->rightAiDrawerBox, -1, -1);
        gtk_widget_hide(this->rightAiDrawerBox);
        this->rightAiSplitCurVisW = 0;
        if (this->canvasOverlayWidget) {
            gtk_overlay_reorder_overlay(this->canvasOverlayWidget, this->rightAiOverlayBox, -1);
        }
        gtk_widget_set_size_request(this->rightAiOverlayBox, -1, -1);
        if (this->floatingHud && !this->hudSuppressedBySheet) {
            this->hudSuppressedBySheet = true;
            this->floatingHud->setSuppressed(true);
        }
        if (this->topPillShelf) {
            gtk_widget_set_margin_end(this->topPillShelf, 0);
        }
        gtk_widget_show(this->rightAiOverlayBox);
        if (this->rightAiPanelWidget) gtk_widget_show(this->rightAiPanelWidget);
        if (immediate) {
            stopRightAiAnimation();
            this->rightAiSheetSlideProgress = 1.0;
            gtk_widget_set_opacity(this->rightAiOverlayBox, 1.0);
            if (this->canvasOverlayWidget) gtk_widget_queue_allocate(GTK_WIDGET(this->canvasOverlayWidget));
        } else {
            const gint64 nowUs = g_get_monotonic_time();
            const int startPct =
                    this->rightAiAnimating
                            ? std::clamp(static_cast<int>(std::lround(this->rightAiSheetSlideProgress * 100.0)), 0, 100)
                            : 0;
            this->rightAiSheetSlideProgress = static_cast<double>(startPct) / 100.0;
            const gint64 dur = std::max<gint64>(50000, static_cast<gint64>(160000.0 * (100 - startPct) / 100.0));
            gtk_widget_set_opacity(this->rightAiOverlayBox, this->rightAiSheetSlideProgress);
            startRightAiWidthAnim(startPct, 100, winW, false, true, dur, nowUs);
        }
    }

    if (this->translatePopover) {
        this->translatePopover->onResponsiveTierChanged(static_cast<int>(tier));
    }
    syncLassoAiActionBar();
}

void MainWindow::clampRightAiPanedPosition() {
    if (this->isDestroying || this->clampingRightAiPaned || !this->rightAiPaned || !this->rightAiDrawerVisible ||
        this->rightAiAnimating || this->rightAiClosingAnim) {
        return;
    }
    if (this->rightAiLayoutTier != RightAiLayoutTier::SplitDualSidebar &&
        this->rightAiLayoutTier != RightAiLayoutTier::SplitAutoCollapseLeft) {
        return;
    }
    const int innerHandle = queryPanedHandleSize(this->rightAiPaned);
    int availW = gtk_widget_get_allocated_width(this->rightAiPaned) - innerHandle;
    if (availW <= 100) {
        availW = computeExpectedRightAiPanedAvailWidth(g_get_monotonic_time());
    }
    if (availW <= StudioDpi::dp(480.0, this->window)) {
        return;
    }

    const int minDrawerW = StudioDpi::dp(320.0, this->window);
    const int maxDrawerW = std::clamp(static_cast<int>(availW * 0.48), StudioDpi::dp(340.0, this->window),
                                      StudioDpi::dp(560.0, this->window));
    const int minCanvasW = std::min(StudioDpi::dp(380.0, this->window),
                                    std::max(220, availW - StudioDpi::dp(340.0, this->window)));
    const int minPos = std::max(minCanvasW, availW - maxDrawerW);
    const int maxPos = std::max(minPos, availW - minDrawerW);

    const int curPos = gtk_paned_get_position(GTK_PANED(this->rightAiPaned));
    const int clampedPos = std::clamp(curPos, minPos, maxPos);
    if (curPos != clampedPos) {
        this->clampingRightAiPaned = true;
        gtk_paned_set_position(GTK_PANED(this->rightAiPaned), clampedPos);
        this->clampingRightAiPaned = false;
    }
    const int visDrawerW = std::max(0, availW - clampedPos);
    this->rightAiSplitCurVisW = visDrawerW;
    this->rightAiSplitTargetW = visDrawerW;
}

void MainWindow::ensureRightAiDrawerHealthyWidth() {
    if (this->isDestroying || !this->rightAiPaned || !this->rightAiDrawerVisible || this->rightAiAnimating ||
        this->rightAiClosingAnim) {
        return;
    }
    if (this->rightAiLayoutTier != RightAiLayoutTier::SplitDualSidebar &&
        this->rightAiLayoutTier != RightAiLayoutTier::SplitAutoCollapseLeft) {
        return;
    }
    int winW = this->window ? gtk_widget_get_allocated_width(this->window) : 0;
    if (winW <= 100 && this->boxContainerWidget) {
        winW = gtk_widget_get_allocated_width(this->boxContainerWidget.get());
    }
    if (winW <= 100) {
        winW = StudioDpi::dp(1280.0, this->window);
    }

    const int innerHandle = queryPanedHandleSize(this->rightAiPaned);
    int availW = gtk_widget_get_allocated_width(this->rightAiPaned) - innerHandle;
    if (availW <= 100) {
        availW = computeExpectedRightAiPanedAvailWidth(g_get_monotonic_time());
    }
    if (availW <= StudioDpi::dp(480.0, this->window)) {
        return;
    }

    const int minSide = StudioDpi::dp(320.0, this->window);
    const int desiredW = std::clamp(
            static_cast<int>(winW * (this->rightAiLayoutTier == RightAiLayoutTier::SplitDualSidebar ? 0.29 : 0.34)),
            StudioDpi::dp(340.0, this->window), StudioDpi::dp(430.0, this->window));
    const int maxDrawerW = std::clamp(static_cast<int>(availW * 0.48), StudioDpi::dp(340.0, this->window),
                                      StudioDpi::dp(560.0, this->window));
    const int minCanvasW = std::min(StudioDpi::dp(380.0, this->window),
                                    std::max(220, availW - StudioDpi::dp(340.0, this->window)));
    const int minPos = std::max(minCanvasW, availW - maxDrawerW);
    const int maxPos = std::max(minPos, availW - minSide);

    const int curPos = gtk_paned_get_position(GTK_PANED(this->rightAiPaned));
    const int curDrawerW = availW - curPos;
    if (curPos < minPos || curPos > maxPos || curDrawerW > desiredW + StudioDpi::dp(16.0, this->window)) {
        const int healthyDrawerW = std::min(desiredW, std::max(minSide, availW - minCanvasW));
        const int targetPos = std::clamp(availW - healthyDrawerW, minPos, maxPos);
        this->clampingRightAiPaned = true;
        gtk_paned_set_position(GTK_PANED(this->rightAiPaned), targetPos);
        this->clampingRightAiPaned = false;
        const int finalW = std::max(0, availW - targetPos);
        this->rightAiSplitCurVisW = finalW;
        this->rightAiSplitTargetW = finalW;
        refreshCanvasChromeAfterDrawerSettle();
    }
}

void MainWindow::setRightAiDrawerVisible(bool visible, GtkWidget* panelWidget) {
    if (!this->rightAiPaned || !this->rightAiDrawerBox || !this->rightAiOverlayBox) {
        return;
    }
    if (visible) {
        const bool wasClosedOrClosing = !this->rightAiDrawerVisible || this->rightAiClosingAnim;
        if (!this->rightAiDrawerVisible && !this->rightAiClosingAnim) {
            this->preAiSidebarSaved = true;
            this->preAiSidebarWasVisible = this->sidebarAnimating ? this->sidebarTargetVisible : this->sidebarVisible;
            this->rightAiPanedInitDone = false;
            this->rightAiSplitCurVisW = 0;
        }
        this->rightAiClosingAnim = false;
        this->pendingRightAiRelayout = false;
        if (panelWidget) {
            this->rightAiPanelWidget = panelWidget;
        }
        this->rightAiDrawerVisible = true;
        syncRightAiResponsiveLayout(!wasClosedOrClosing);
    } else {
        if (!this->rightAiDrawerVisible && !this->rightAiClosingAnim) {
            return;
        }
        this->rightAiDrawerVisible = false;
        this->pendingRightAiRelayout = false;
        // Restore pre-AI sidebar state simultaneously, keeping snapshot until finalizeRightAiHide() so mid-close reopen re-collapses cleanly
        bool sidebarAnimStartedNow = false;
        if (this->preAiSidebarSaved) {
            if (this->sidebarTargetVisible != this->preAiSidebarWasVisible) {
                this->internalAiSidebarToggle = true;
                setSidebarVisible(this->preAiSidebarWasVisible);
                this->internalAiSidebarToggle = false;
                sidebarAnimStartedNow = this->sidebarAnimating;
            }
        }
        const bool hasPanelInside =
                this->rightAiPanelWidget &&
                (gtk_widget_get_parent(this->rightAiPanelWidget) == this->rightAiDrawerBox ||
                 gtk_widget_get_parent(this->rightAiPanelWidget) == this->rightAiOverlayBox);
        const bool canAnimate = !this->isDestroying && hasPanelInside && this->window &&
                                gtk_widget_get_mapped(this->window) && !isReduceMotionEnabled();
        if (!canAnimate) {
            stopRightAiAnimation();
            finalizeRightAiHide();
        } else {
            const gint64 nowUs = g_get_monotonic_time();
            this->rightAiClosingAnim = true;
            if (this->rightAiLayoutTier == RightAiLayoutTier::OverlayDrawer) {
                const int ovW = this->canvasOverlayWidget
                                        ? gtk_widget_get_allocated_width(GTK_WIDGET(this->canvasOverlayWidget))
                                        : 800;
                const int curW = (this->rightAiOverlayCurVisW > 0) ? this->rightAiOverlayCurVisW
                                                                   : this->rightAiOverlayTargetW;
                const gint64 dur = std::max<gint64>(
                        60000, static_cast<gint64>(180000.0 * curW / std::max(1, this->rightAiOverlayTargetW)));
                if (sidebarAnimStartedNow) {
                    this->sidebarAnimStartUs = nowUs;
                    this->sidebarAnimDurationUs = dur;
                }
                startRightAiWidthAnim(curW, 0, ovW, true, false, dur, nowUs);
            } else if (this->rightAiLayoutTier == RightAiLayoutTier::FullHeightSheet) {
                const int startPct =
                        std::clamp(static_cast<int>(std::lround(this->rightAiSheetSlideProgress * 100.0)), 0, 100);
                const gint64 dur = std::max<gint64>(50000, static_cast<gint64>(160000.0 * startPct / 100.0));
                if (sidebarAnimStartedNow) {
                    this->sidebarAnimStartUs = nowUs;
                    this->sidebarAnimDurationUs = dur;
                }
                startRightAiWidthAnim(startPct, 0, 800, false, true, dur, nowUs);
            } else {
                const int availW = computeExpectedRightAiPanedAvailWidth(nowUs);
                const int curPos = gtk_paned_get_position(GTK_PANED(this->rightAiPaned));
                const int curVisW = this->rightAiAnimating ? std::max(0, this->rightAiSplitCurVisW)
                                                           : std::max(0, availW - curPos);
                if (curVisW <= 2) {
                    stopRightAiAnimation();
                    finalizeRightAiHide();
                } else {
                    const int lockedW = std::max(
                            {StudioDpi::dp(320.0, this->window), curVisW,
                             gtk_widget_get_allocated_width(this->rightAiDrawerBox)});
                    this->rightAiSplitCurVisW = curVisW;
                    gtk_container_child_set(GTK_CONTAINER(this->rightAiPaned), this->rightAiDrawerBox, "shrink", TRUE,
                                            nullptr);
                    gtk_widget_set_size_request(this->rightAiDrawerBox, lockedW, -1);
                    gtk_widget_set_opacity(this->rightAiDrawerBox, 1.0);
                    const gint64 dur = std::max<gint64>(
                            60000, static_cast<gint64>(180000.0 * curVisW / std::max(1, lockedW)));
                    if (sidebarAnimStartedNow) {
                        this->sidebarAnimStartUs = nowUs;
                        this->sidebarAnimDurationUs = dur;
                    }
                    startRightAiWidthAnim(curVisW, 0, availW, false, false, dur, nowUs);
                }
            }
        }
    }
    refreshAiHeaderActiveState();
}

void MainWindow::notifyDocumentChanged() {
    if (this->pdfFloatingToolBox) {
        this->pdfFloatingToolBox->clearSelection();
    }
    if (this->translatePopover) {
        this->translatePopover->onDocumentChanged();
    }
}

void MainWindow::refreshAiHeaderActiveState() {
    const bool popVis = this->translatePopover && this->translatePopover->isVisible();
    const bool isTr = popVis && !this->translatePopover->isAiMode();
    if (this->btnHeaderAi) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->btnHeaderAi);
        // Highlight the visible unified AI/Translate trigger whenever the right panel is open.
        if (popVis) gtk_style_context_add_class(sc, "ai-panel-active");
        else gtk_style_context_remove_class(sc, "ai-panel-active");
    }
    if (this->btnHeaderTranslate) {
        GtkStyleContext* sc = gtk_widget_get_style_context(this->btnHeaderTranslate);
        if (isTr) gtk_style_context_add_class(sc, "ai-panel-active");
        else gtk_style_context_remove_class(sc, "ai-panel-active");
    }
}

void MainWindow::refreshQuickSettingsPopover() {
    if (!this->quickSettingsPopover || !this->control || !this->control->getSettings()) {
        return;
    }
    Settings* s = this->control->getSettings();
    this->qsSyncing = true;
    if (this->qsChkMousePan) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->qsChkMousePan), s->getMousePanStylusWrite());
    }
    if (this->qsChkEraserAutoBack) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->qsChkEraserAutoBack), s->isEraserAutoSwitchBack());
    }
    if (this->qsChkHoldStraight) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->qsChkHoldStraight), s->isHoldToStraightenEnabled());
    }
    if (this->qsChkAutoTrans) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->qsChkAutoTrans),
                                     s->getTranslateConfig().autoTranslateOnSelect);
    }
    if (this->qsChkMenubar) {
        const bool mbVis = this->appMenubarRevealer &&
                           gtk_revealer_get_reveal_child(GTK_REVEALER(this->appMenubarRevealer));
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->qsChkMenubar), mbVis);
    }
    const int beh = static_cast<int>(s->getReaderPenBehavior());
    for (int i = 0; i < 3; ++i) {
        if (!this->qsPenBehBtns[i]) continue;
        GtkStyleContext* sc = gtk_widget_get_style_context(this->qsPenBehBtns[i]);
        if (i == beh) gtk_style_context_add_class(sc, "active");
        else gtk_style_context_remove_class(sc, "active");
    }
    const int layIdx = this->studioDockMode ? 1 : 0;
    for (int i = 0; i < 2; ++i) {
        if (!this->qsLayoutBtns[i]) continue;
        GtkStyleContext* sc = gtk_widget_get_style_context(this->qsLayoutBtns[i]);
        if (i == layIdx) gtk_style_context_add_class(sc, "active");
        else gtk_style_context_remove_class(sc, "active");
    }
    for (int i = 0; i < 4; ++i) {
        if (this->qsPaperDots[i]) gtk_widget_queue_draw(this->qsPaperDots[i]);
    }
    const int themeIdx = this->darkMode ? 1 : 0;
    for (int i = 0; i < 2; ++i) {
        if (!this->qsThemeBtns[i]) continue;
        GtkStyleContext* sc = gtk_widget_get_style_context(this->qsThemeBtns[i]);
        if (i == themeIdx) gtk_style_context_add_class(sc, "active");
        else gtk_style_context_remove_class(sc, "active");
    }
    if (this->qsChkDarkAutoPaper) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(this->qsChkDarkAutoPaper),
                                     s->isDarkAutoPaperThemeEnabled());
    }
    this->qsSyncing = false;
}

void MainWindow::initQuickSettingsPopover(GtkWidget* relativeBtn) {
    this->quickSettingsPopover = gtk_popover_new(relativeBtn);
    gtk_popover_set_position(GTK_POPOVER(this->quickSettingsPopover), GTK_POS_BOTTOM);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->quickSettingsPopover), "quick-settings-popover");

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, StudioDpi::dp(8.0, this->window));
    gtk_container_set_border_width(GTK_CONTAINER(root), StudioDpi::dp(10.0, this->window));
    gtk_widget_set_size_request(root, StudioDpi::dp(348.0, this->window), -1);

    auto makeSectionLbl = [](const char* text) {
        GtkWidget* l = gtk_label_new(text);
        gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(l), "qs-section-title");
        return l;
    };

    // Theme appearance switcher consolidated from header bar (Ctrl+Shift+D shortcut)
    GtkWidget* themeRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, this->window));
    GtkWidget* themeLbl = gtk_label_new("界面外观");
    gtk_style_context_add_class(gtk_widget_get_style_context(themeLbl), "qs-section-title");
    gtk_widget_set_valign(themeLbl, GTK_ALIGN_CENTER);
    GtkWidget* themeSeg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(themeSeg), "qs-seg-box");
    const char* kThemeNames[2] = {"浅色", "深色"};
    for (int i = 0; i < 2; ++i) {
        GtkWidget* b = gtk_button_new_with_label(kThemeNames[i]);
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), "qs-seg-btn");
        g_object_set_data(G_OBJECT(b), "qs-theme-idx", GINT_TO_POINTER(i));
        auto onThemeSegClick = +[](GtkButton* btn, gpointer p) {
            auto* self = static_cast<MainWindow*>(p);
            const bool wantDark = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "qs-theme-idx")) == 1;
            if (wantDark != self->darkMode) {
                if (self->quickSettingsPopover) {
                    gtk_popover_popdown(GTK_POPOVER(self->quickSettingsPopover));
                }
                self->toggleDarkTheme();
            }
            self->refreshQuickSettingsPopover();
        };
        g_signal_connect(b, "clicked", G_CALLBACK(onThemeSegClick), this);
        this->qsThemeBtns[i] = b;
        gtk_box_pack_start(GTK_BOX(themeSeg), b, TRUE, TRUE, 0);
    }
    gtk_box_pack_start(GTK_BOX(themeRow), themeLbl, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(themeRow), themeSeg, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(root), themeRow, FALSE, FALSE, 0);

    this->qsChkDarkAutoPaper = gtk_check_button_new_with_label("深色界面自动搭配柔和雾灰纸色（防刺眼）");
    gtk_widget_set_can_focus(this->qsChkDarkAutoPaper, FALSE);
    auto onDarkAutoPaperToggled = +[](GtkToggleButton* tb, gpointer p) {
        auto* self = static_cast<MainWindow*>(p);
        if (self->qsSyncing || !self->control || !self->control->getSettings()) return;
        Settings* st = self->control->getSettings();
        const bool on = gtk_toggle_button_get_active(tb) != FALSE;
        st->setDarkAutoPaperThemeEnabled(on);
        if (!self->darkMode) {
            return;
        }
        int nextPaper = -1;
        if (on && st->getReadingPaperTheme() == 0) {
            st->transactionStart();
            st->setPreDarkPaperTheme(0);
            st->setDarkAutoAppliedPaper(true);
            st->setReadingPaperTheme(3);
            st->transactionEnd();
            nextPaper = 3;
        } else if (!on && st->isDarkAutoAppliedPaper() && st->getReadingPaperTheme() == 3) {
            nextPaper = st->getPreDarkPaperTheme();
            st->transactionStart();
            st->setDarkAutoAppliedPaper(false);
            st->setReadingPaperTheme(nextPaper);
            st->transactionEnd();
        }
        if (nextPaper >= 0) {
            if (self->xournal) {
                if (auto* cache = self->xournal->getCache()) {
                    cache->setPaperTheme(nextPaper);
                }
                if (Document* doc = self->control->getDocument()) {
                    doc->lock_shared();
                    const size_t pc = doc->getPageCount();
                    doc->unlock_shared();
                    for (size_t pi = 0; pi < pc; ++pi) {
                        if (auto* pv = self->xournal->getViewFor(pi)) {
                            pv->rerenderPage();
                        }
                    }
                }
            }
            if (self->floatingHud) {
                self->floatingHud->syncPaperThemeVisuals();
            }
            self->refreshQuickSettingsPopover();
        }
    };
    g_signal_connect(this->qsChkDarkAutoPaper, "toggled", G_CALLBACK(onDarkAutoPaperToggled), this);
    gtk_box_pack_start(GTK_BOX(root), this->qsChkDarkAutoPaper, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);

    gtk_box_pack_start(GTK_BOX(root), makeSectionLbl("手写与鼠笔协同"), FALSE, FALSE, 0);

    this->qsChkMousePan = gtk_check_button_new_with_label("智能鼠笔分流（鼠标左键拖页 · 数位笔直接写）");
    gtk_widget_set_can_focus(this->qsChkMousePan, FALSE);
    g_signal_connect(this->qsChkMousePan, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer p) {
                         auto* self = static_cast<MainWindow*>(p);
                         if (self->qsSyncing || !self->control || !self->control->getSettings()) return;
                         const bool on = gtk_toggle_button_get_active(tb) != FALSE;
                         self->control->getSettings()->setMousePanStylusWrite(on);
                         self->showQuickToolToast(on ? "已开启智能鼠笔分流" : "已关闭智能鼠笔分流",
                                                  Color{0xFF295FCFU}, false);
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(root), this->qsChkMousePan, FALSE, FALSE, 0);

    this->qsChkEraserAutoBack = gtk_check_button_new_with_label("擦完抬笔自动切回上一支笔");
    gtk_widget_set_can_focus(this->qsChkEraserAutoBack, FALSE);
    g_signal_connect(this->qsChkEraserAutoBack, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer p) {
                         auto* self = static_cast<MainWindow*>(p);
                         if (self->qsSyncing || !self->control || !self->control->getSettings()) return;
                         const bool on = gtk_toggle_button_get_active(tb) != FALSE;
                         self->control->getSettings()->setEraserAutoSwitchBack(on);
                         self->showQuickToolToast(on ? "已开启擦完抬笔自动回切" : "已关闭擦完抬笔自动回切",
                                                  Color{0xFF295FCFU}, false);
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(root), this->qsChkEraserAutoBack, FALSE, FALSE, 0);

    this->qsChkHoldStraight = gtk_check_button_new_with_label("停笔自动拉直（画线停顿 0.36s 自动规整）");
    gtk_widget_set_can_focus(this->qsChkHoldStraight, FALSE);
    g_signal_connect(this->qsChkHoldStraight, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer p) {
                         auto* self = static_cast<MainWindow*>(p);
                         if (self->qsSyncing || !self->control || !self->control->getSettings()) return;
                         const bool on = gtk_toggle_button_get_active(tb) != FALSE;
                         self->control->getSettings()->setHoldToStraightenEnabled(on);
                         self->showQuickToolToast(on ? "已开启停笔自动拉直" : "已关闭停笔自动拉直",
                                                  Color{0xFF295FCFU}, false);
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(root), this->qsChkHoldStraight, FALSE, FALSE, 0);

    GtkWidget* behRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, this->window));
    GtkWidget* behLbl = gtk_label_new("阅读落笔");
    gtk_style_context_add_class(gtk_widget_get_style_context(behLbl), "qs-section-title");
    gtk_widget_set_valign(behLbl, GTK_ALIGN_CENTER);
    GtkWidget* behSeg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(behSeg), "qs-seg-box");
    const char* kBehNames[3] = {"智能书写", "自动切手写", "纯阅读"};
    for (int i = 0; i < 3; ++i) {
        GtkWidget* b = gtk_button_new_with_label(kBehNames[i]);
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), "qs-seg-btn");
        g_object_set_data(G_OBJECT(b), "qs-beh-idx", GINT_TO_POINTER(i));
        g_signal_connect(b, "clicked",
                         G_CALLBACK(+[](GtkButton* btn, gpointer p) {
                             auto* self = static_cast<MainWindow*>(p);
                             if (!self->control || !self->control->getSettings()) return;
                             const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "qs-beh-idx"));
                             self->control->getSettings()->setReaderPenBehavior(
                                     static_cast<ReaderPenBehavior>(idx));
                             self->refreshModeSegment();
                             self->refreshQuickSettingsPopover();
                         }),
                         this);
        this->qsPenBehBtns[i] = b;
        gtk_box_pack_start(GTK_BOX(behSeg), b, TRUE, TRUE, 0);
    }
    gtk_box_pack_start(GTK_BOX(behRow), behLbl, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(behRow), behSeg, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(root), behRow, FALSE, FALSE, 2);

    gtk_box_pack_start(GTK_BOX(root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(root), makeSectionLbl("阅读界面与工具栏"), FALSE, FALSE, 0);

    // Eye-care paper tint selector row
    GtkWidget* paperRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, this->window));
    GtkWidget* paperLbl = gtk_label_new("护眼纸色");
    gtk_style_context_add_class(gtk_widget_get_style_context(paperLbl), "qs-section-title");
    gtk_widget_set_valign(paperLbl, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(paperRow), paperLbl, FALSE, FALSE, 0);

    struct PaperOpt { const char* name; double r, g, b; };
    static constexpr PaperOpt kPapers[4] = {
            {"原稿白", 1.0, 1.0, 1.0},
            {"象牙白", 1.0, 254.0 / 255.0, 250.0 / 255.0},
            {"暖米白", 248.0 / 255.0, 243.0 / 255.0, 232.0 / 255.0},
            {"雾灰白", 241.0 / 255.0, 243.0 / 255.0, 245.0 / 255.0},
    };
    GtkWidget* dotsBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6.0, this->window));
    for (int i = 0; i < 4; ++i) {
        GtkWidget* pb = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(pb), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(pb, FALSE);
        gtk_widget_set_tooltip_text(pb, kPapers[i].name);
        gtk_style_context_add_class(gtk_widget_get_style_context(pb), "status-paper-swatch-btn");
        GtkWidget* dot = gtk_drawing_area_new();
        const int ds = StudioDpi::dp(24.0, this->window);
        gtk_widget_set_size_request(dot, ds, ds);
        struct DotCtx { MainWindow* win; int idx; double r, g, b; };
        auto* dctx = new DotCtx{this, i, kPapers[i].r, kPapers[i].g, kPapers[i].b};
        auto onDotDraw = +[](GtkWidget* w, cairo_t* cr, gpointer ptr) -> gboolean {
            auto* c = static_cast<DotCtx*>(ptr);
            const double ww = gtk_widget_get_allocated_width(w);
            const double hh = gtk_widget_get_allocated_height(w);
            const int cur = (c->win->control && c->win->control->getSettings())
                                    ? c->win->control->getSettings()->getReadingPaperTheme()
                                    : 0;
            const double cx = ww * 0.5, cy = hh * 0.5;
            const double rad = std::min(ww, hh) * 0.36;
            if (cur == c->idx) {
                cairo_arc(cr, cx, cy, rad + 2.8, 0.0, 2.0 * M_PI);
                cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
                cairo_set_line_width(cr, 2.0);
                cairo_stroke(cr);
            }
            cairo_arc(cr, cx, cy, rad, 0.0, 2.0 * M_PI);
            cairo_set_source_rgb(cr, c->r, c->g, c->b);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 0.12, 0.18, 0.28, 0.28);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
            return FALSE;
        };
        g_signal_connect_data(
                dot, "draw", G_CALLBACK(onDotDraw),
                dctx, [](gpointer p, GClosure*) { delete static_cast<DotCtx*>(p); }, GConnectFlags(0));
        gtk_container_add(GTK_CONTAINER(pb), dot);
        this->qsPaperDots[i] = dot;
        g_object_set_data(G_OBJECT(pb), "qs-paper-idx", GINT_TO_POINTER(i));
        g_signal_connect(pb, "clicked",
                         G_CALLBACK(+[](GtkButton* btn, gpointer p) {
                             auto* self = static_cast<MainWindow*>(p);
                             if (!self->control || !self->control->getSettings()) return;
                             const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "qs-paper-idx"));
                             Settings* st = self->control->getSettings();
                             st->transactionStart();
                             st->setDarkAutoAppliedPaper(false);
                             st->setReadingPaperTheme(idx);
                             st->transactionEnd();
                             if (self->xournal) {
                                 if (auto* cache = self->xournal->getCache()) {
                                     cache->setPaperTheme(idx);
                                 }
                                 if (Document* doc = self->control->getDocument()) {
                                     doc->lock_shared();
                                     const size_t pc = doc->getPageCount();
                                     doc->unlock_shared();
                                     for (size_t pi = 0; pi < pc; ++pi) {
                                         if (auto* pv = self->xournal->getViewFor(pi)) {
                                             pv->rerenderPage();
                                         }
                                     }
                                 }
                                 if (self->xournal->getWidget()) {
                                     gtk_widget_queue_draw(self->xournal->getWidget());
                                 }
                             }
                             if (self->floatingHud) {
                                 self->floatingHud->syncPaperThemeVisuals();
                             }
                             self->refreshQuickSettingsPopover();
                             self->showQuickToolToast(std::string("护眼纸色：") + kPapers[idx].name,
                                                      Color{0xFF295FCFU}, false);
                         }),
                         this);
        gtk_box_pack_start(GTK_BOX(dotsBox), pb, FALSE, FALSE, 0);
    }
    gtk_box_pack_end(GTK_BOX(paperRow), dotsBox, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), paperRow, FALSE, FALSE, 2);

    // Toolbar layout segmented toggle
    GtkWidget* layRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, this->window));
    GtkWidget* layLbl = gtk_label_new("工具栏布局");
    gtk_style_context_add_class(gtk_widget_get_style_context(layLbl), "qs-section-title");
    gtk_widget_set_valign(layLbl, GTK_ALIGN_CENTER);
    GtkWidget* laySeg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(laySeg), "qs-seg-box");
    const char* kLayNames[2] = {"顶部悬浮栏", "侧边停靠盒"};
    for (int i = 0; i < 2; ++i) {
        GtkWidget* b = gtk_button_new_with_label(kLayNames[i]);
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), "qs-seg-btn");
        g_object_set_data(G_OBJECT(b), "qs-lay-idx", GINT_TO_POINTER(i));
        g_signal_connect(b, "clicked",
                         G_CALLBACK(+[](GtkButton* btn, gpointer p) {
                             auto* self = static_cast<MainWindow*>(p);
                             const bool wantDock =
                                     GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "qs-lay-idx")) == 1;
                             if (wantDock != self->studioDockMode) {
                                 self->toggleStudioMode();
                             }
                             self->refreshQuickSettingsPopover();
                         }),
                         this);
        this->qsLayoutBtns[i] = b;
        gtk_box_pack_start(GTK_BOX(laySeg), b, TRUE, TRUE, 0);
    }
    gtk_box_pack_start(GTK_BOX(layRow), layLbl, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(layRow), laySeg, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(root), layRow, FALSE, FALSE, 2);

    this->qsChkAutoTrans = gtk_check_button_new_with_label("划词后自动弹出翻译速查");
    gtk_widget_set_can_focus(this->qsChkAutoTrans, FALSE);
    g_signal_connect(this->qsChkAutoTrans, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer p) {
                         auto* self = static_cast<MainWindow*>(p);
                         if (self->qsSyncing || !self->control || !self->control->getSettings()) return;
                         auto cfg = self->control->getSettings()->getTranslateConfig();
                         cfg.autoTranslateOnSelect = gtk_toggle_button_get_active(tb) != FALSE;
                         self->control->getSettings()->setTranslateConfig(cfg);
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(root), this->qsChkAutoTrans, FALSE, FALSE, 0);
    gtk_widget_set_no_show_all(this->qsChkAutoTrans, TRUE);
    gtk_widget_hide(this->qsChkAutoTrans);

    this->qsChkMenubar = gtk_check_button_new_with_label("显示传统顶部菜单栏（文件 / 编辑 / 视图…）");
    gtk_widget_set_can_focus(this->qsChkMenubar, FALSE);
    g_signal_connect(this->qsChkMenubar, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer p) {
                         auto* self = static_cast<MainWindow*>(p);
                         if (self->qsSyncing) return;
                         self->setMenubarVisible(gtk_toggle_button_get_active(tb) != FALSE);
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(root), this->qsChkMenubar, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);

    GtkWidget* foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(8.0, this->window));
    GtkWidget* btnAiCfg = gtk_button_new_with_label("✦ AI 大模型与 API 配置…");
    gtk_widget_set_can_focus(btnAiCfg, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(btnAiCfg), "qs-action-btn");
    g_signal_connect(btnAiCfg, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer p) {
                         auto* self = static_cast<MainWindow*>(p);
                         if (self->quickSettingsPopover) gtk_popover_popdown(GTK_POPOVER(self->quickSettingsPopover));
                         if (self->translatePopover) self->translatePopover->openAiConfigInDrawer();
                     }),
                     this);

    GtkWidget* btnFullPrefs = gtk_button_new();
    gtk_widget_set_can_focus(btnFullPrefs, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(btnFullPrefs), "qs-action-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(btnFullPrefs), "qs-primary");
    GtkWidget* fpBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(6.0, this->window));
    gtk_widget_set_halign(fpBox, GTK_ALIGN_CENTER);
    GtkWidget* fpGear = gtk_drawing_area_new();
    const int fpGearSz = StudioDpi::dp(14.0, this->window);
    gtk_widget_set_size_request(fpGear, fpGearSz, fpGearSz);
    gtk_widget_set_valign(fpGear, GTK_ALIGN_CENTER);
    auto onWhiteGearDraw = +[](GtkWidget* w, cairo_t* cr, gpointer) -> gboolean {
        const double ww = gtk_widget_get_allocated_width(w);
        const double hh = gtk_widget_get_allocated_height(w);
        cairo_save(cr);
        cairo_translate(cr, ww * 0.5, hh * 0.5);
        cairo_scale(cr, std::min(ww, hh) / 18.0, std::min(ww, hh) / 18.0);
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_set_line_width(cr, 1.8);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        cairo_new_path(cr);
        for (int i = 0; i < 8; ++i) {
            const double a = i * (M_PI * 0.25);
            const double p1x = std::cos(a - 0.31) * 5.3, p1y = std::sin(a - 0.31) * 5.3;
            const double p2x = std::cos(a - 0.21) * 7.4, p2y = std::sin(a - 0.21) * 7.4;
            const double p3x = std::cos(a + 0.21) * 7.4, p3y = std::sin(a + 0.21) * 7.4;
            const double p4x = std::cos(a + 0.31) * 5.3, p4y = std::sin(a + 0.31) * 5.3;
            if (i == 0) cairo_move_to(cr, p1x, p1y);
            else cairo_line_to(cr, p1x, p1y);
            cairo_line_to(cr, p2x, p2y);
            cairo_line_to(cr, p3x, p3y);
            cairo_line_to(cr, p4x, p4y);
        }
        cairo_close_path(cr);
        cairo_stroke(cr);
        cairo_arc(cr, 0.0, 0.0, 2.3, 0.0, 2.0 * M_PI);
        cairo_stroke(cr);
        cairo_restore(cr);
        return FALSE;
    };
    g_signal_connect(fpGear, "draw", G_CALLBACK(onWhiteGearDraw), nullptr);
    gtk_box_pack_start(GTK_BOX(fpBox), fpGear, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fpBox), gtk_label_new("全部系统首选项…"), FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(btnFullPrefs), fpBox);
    g_signal_connect(btnFullPrefs, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer p) {
                         auto* self = static_cast<MainWindow*>(p);
                         if (self->quickSettingsPopover) gtk_popover_popdown(GTK_POPOVER(self->quickSettingsPopover));
                         if (self->control) self->control->showSettings();
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(foot), btnAiCfg, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(foot), btnFullPrefs, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(root), foot, FALSE, FALSE, 2);

    gtk_widget_show_all(root);
    gtk_container_add(GTK_CONTAINER(this->quickSettingsPopover), root);
    refreshQuickSettingsPopover();
}

void MainWindow::initNewWindowPopover(GtkWidget* relativeBtn) {
    this->newWindowPopover = gtk_popover_new(relativeBtn);
    gtk_popover_set_position(GTK_POPOVER(this->newWindowPopover), GTK_POS_BOTTOM);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->newWindowPopover), "new-win-popover");

    // Repaint the "+" button whenever the popover opens/closes so its active tint updates cleanly
    auto repaintPlus = +[](GtkWidget*, gpointer btnPtr) {
        if (btnPtr) {
            gtk_widget_queue_draw(GTK_WIDGET(btnPtr));
        }
    };
    g_signal_connect(this->newWindowPopover, "show", G_CALLBACK(repaintPlus), relativeBtn);
    g_signal_connect(this->newWindowPopover, "closed", G_CALLBACK(repaintPlus), relativeBtn);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_margin_start(root, 6);
    gtk_widget_set_margin_end(root, 6);
    gtk_widget_set_margin_top(root, 6);
    gtk_widget_set_margin_bottom(root, 6);

    GtkWidget* topHdr = gtk_label_new("新建与打开");
    gtk_label_set_xalign(GTK_LABEL(topHdr), 0.0f);
    gtk_widget_set_margin_start(topHdr, 10);
    gtk_widget_set_margin_top(topHdr, 2);
    gtk_widget_set_margin_bottom(topHdr, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(topHdr), "new-win-section-title");
    gtk_box_pack_start(GTK_BOX(root), topHdr, FALSE, FALSE, 0);

    enum class NewWinIcon { OpenPdf, NewBlank };
    struct IconCtx {
        MainWindow* self;
        NewWinIcon icon;
    };
    auto makeIconItemBtn = [this](const char* label, NewWinIcon icon) {
        GtkWidget* btn = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(btn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "new-win-item");
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        GtkWidget* da = gtk_drawing_area_new();
        gtk_widget_set_size_request(da, 18, 18);
        gtk_widget_set_valign(da, GTK_ALIGN_CENTER);
        g_signal_connect_data(
                da, "draw",
                G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer ptr) -> gboolean {
                    auto* ctx = static_cast<IconCtx*>(ptr);
                    const bool dark = ctx->self && ctx->self->isDarkTheme();
                    const double ww = gtk_widget_get_allocated_width(w);
                    const double hh = gtk_widget_get_allocated_height(w);
                    const double sc = std::min(ww, hh) / 18.0;
                    cairo_save(cr);
                    cairo_translate(cr, (ww - 18.0 * sc) * 0.5, (hh - 18.0 * sc) * 0.5);
                    cairo_scale(cr, sc, sc);
                    cairo_set_line_width(cr, 1.55);
                    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                    if (ctx->icon == NewWinIcon::OpenPdf) {
                        if (dark) {
                            cairo_set_source_rgb(cr, 0x99 / 255.0, 0xBC / 255.0, 1.0);
                        } else {
                            cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
                        }
                        cairo_move_to(cr, 2.0, 5.2);
                        cairo_line_to(cr, 7.2, 5.2);
                        cairo_line_to(cr, 8.8, 7.0);
                        cairo_line_to(cr, 16.0, 7.0);
                        cairo_line_to(cr, 16.0, 14.5);
                        cairo_line_to(cr, 2.0, 14.5);
                        cairo_close_path(cr);
                        cairo_stroke(cr);
                    } else {
                        if (dark) {
                            cairo_set_source_rgb(cr, 0xCC / 255.0, 0xD5 / 255.0, 0xE3 / 255.0);
                        } else {
                            cairo_set_source_rgb(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0);
                        }
                        cairo_move_to(cr, 4.0, 2.5);
                        cairo_line_to(cr, 10.6, 2.5);
                        cairo_line_to(cr, 14.0, 5.9);
                        cairo_line_to(cr, 14.0, 15.5);
                        cairo_line_to(cr, 4.0, 15.5);
                        cairo_close_path(cr);
                        cairo_stroke(cr);
                        cairo_move_to(cr, 10.6, 2.5);
                        cairo_line_to(cr, 10.6, 5.9);
                        cairo_line_to(cr, 14.0, 5.9);
                        cairo_stroke(cr);
                        cairo_move_to(cr, 6.8, 10.6);
                        cairo_line_to(cr, 11.2, 10.6);
                        cairo_move_to(cr, 9.0, 8.4);
                        cairo_line_to(cr, 9.0, 12.8);
                        cairo_stroke(cr);
                    }
                    cairo_restore(cr);
                    return FALSE;
                }),
                new IconCtx{this, icon}, [](gpointer p, GClosure*) { delete static_cast<IconCtx*>(p); },
                GConnectFlags(0));

        GtkWidget* lbl = gtk_label_new(label);
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_max_width_chars(GTK_LABEL(lbl), 30);
        gtk_box_pack_start(GTK_BOX(row), da, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(row), lbl, TRUE, TRUE, 0);
        gtk_container_add(GTK_CONTAINER(btn), row);
        return btn;
    };

    GtkWidget* btnOpenPdf = makeIconItemBtn("打开 PDF 文档…", NewWinIcon::OpenPdf);
    g_signal_connect(btnOpenPdf, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<MainWindow*>(selfPtr);
                         gtk_popover_popdown(GTK_POPOVER(self->newWindowPopover));
                         xoj::OpenDlg::showOpenFileDialog(
                                 GTK_WINDOW(self->window), self->control->getSettings(),
                                 [self](fs::path path) { self->openPathInNewOrCurrentWindow(path); });
                     }),
                     this);

    GtkWidget* btnNewBlank = makeIconItemBtn("新建空白手写笔记", NewWinIcon::NewBlank);
    g_signal_connect(btnNewBlank, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<MainWindow*>(selfPtr);
                         gtk_popover_popdown(GTK_POPOVER(self->newWindowPopover));
                         self->spawnNewXournalWindow({});
                     }),
                     this);

    gtk_box_pack_start(GTK_BOX(root), btnOpenPdf, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), btnNewBlank, FALSE, FALSE, 0);

    this->newWindowRecentBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_pack_start(GTK_BOX(root), this->newWindowRecentBox, FALSE, FALSE, 0);

    gtk_container_add(GTK_CONTAINER(this->newWindowPopover), root);
    gtk_widget_show_all(root);
}

void MainWindow::refreshNewWindowPopover() {
    if (!this->newWindowRecentBox) {
        return;
    }
    GList* old = gtk_container_get_children(GTK_CONTAINER(this->newWindowRecentBox));
    for (GList* it = old; it != nullptr; it = it->next) {
        gtk_widget_destroy(GTK_WIDGET(it->data));
    }
    g_list_free(old);

    auto recent = RecentManager::getRecentFiles();
    std::vector<fs::path> items;
    auto collect = [&](const auto& list) {
        for (const auto& info: list) {
            if (items.size() >= 5 || !info) {
                break;
            }
            const char* uri = gtk_recent_info_get_uri(info.get());
            if (!uri) {
                continue;
            }
            gchar* fname = g_filename_from_uri(uri, nullptr, nullptr);
            if (!fname) {
                continue;
            }
            fs::path p(reinterpret_cast<const char8_t*>(fname));
            g_free(fname);
            std::error_code ec;
            if (!fs::exists(p, ec) || fs::is_directory(p, ec)) {
                continue;
            }
            bool dup = std::any_of(items.begin(), items.end(), [&](const fs::path& ex) { return ex == p; });
            if (!dup) {
                items.push_back(std::move(p));
            }
        }
    };
    collect(recent.recentPdfFiles);
    collect(recent.recentXoppFiles);

    if (items.empty()) {
        return;
    }

    GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_set_margin_top(sep, 4);
    gtk_widget_set_margin_bottom(sep, 4);
    gtk_box_pack_start(GTK_BOX(this->newWindowRecentBox), sep, FALSE, FALSE, 0);

    GtkWidget* hdr = gtk_label_new("最近打开");
    gtk_label_set_xalign(GTK_LABEL(hdr), 0.0f);
    gtk_widget_set_margin_start(hdr, 10);
    gtk_widget_set_margin_bottom(hdr, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(hdr), "new-win-section-title");
    gtk_box_pack_start(GTK_BOX(this->newWindowRecentBox), hdr, FALSE, FALSE, 0);

    struct RecentClickCtx {
        MainWindow* self;
        fs::path path;
    };
    for (const auto& p: items) {
        std::u8string fnU8 = p.filename().u8string();
        std::string label(char_cast(fnU8));
        std::string ext(char_cast(p.extension().u8string()));
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
        GtkWidget* btn = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(btn, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "new-win-item");
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        GtkWidget* badge = gtk_label_new(ext == ".pdf"  ? "PDF" :
                                         ext == ".xopp" ? "NOTE" :
                                         ext == ".xopt" ? "TPL" :
                                         ext == ".xoj"  ? "XOJ" :
                                                          "DOC");
        GtkStyleContext* bctx = gtk_widget_get_style_context(badge);
        gtk_style_context_add_class(bctx, "new-win-ext-badge");
        gtk_style_context_add_class(bctx, ext == ".pdf"  ? "ext-pdf" :
                                          ext == ".xopp" ? "ext-xopp" :
                                          ext == ".xopt" ? "ext-xopt" :
                                          ext == ".xoj"  ? "ext-xoj" :
                                                           "ext-other");
        GtkWidget* lbl = gtk_label_new(label.c_str());
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_max_width_chars(GTK_LABEL(lbl), 28);
        gtk_widget_set_hexpand(lbl, TRUE);
        gtk_box_pack_start(GTK_BOX(row), badge, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(row), lbl, TRUE, TRUE, 0);
        gtk_container_add(GTK_CONTAINER(btn), row);
        auto* ctx = new RecentClickCtx{this, p};
        g_signal_connect_data(
                btn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer ptr) {
                    auto* c = static_cast<RecentClickCtx*>(ptr);
                    gtk_popover_popdown(GTK_POPOVER(c->self->newWindowPopover));
                    c->self->openPathInNewOrCurrentWindow(c->path);
                }),
                ctx, [](gpointer ptr, GClosure*) { delete static_cast<RecentClickCtx*>(ptr); }, GConnectFlags(0));
        gtk_box_pack_start(GTK_BOX(this->newWindowRecentBox), btn, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(this->newWindowRecentBox);
}

void MainWindow::refreshUndoRedoGlyphs() {
    if (this->control && this->control->getUndoRedoHandler()) {
        this->canUndoCached = this->control->getUndoRedoHandler()->canUndo();
        this->canRedoCached = this->control->getUndoRedoHandler()->canRedo();
    }
    if (this->undoIconArea) {
        gtk_widget_queue_draw(this->undoIconArea);
    }
    if (this->redoIconArea) {
        gtk_widget_queue_draw(this->redoIconArea);
    }
}

void MainWindow::refreshWinMaximizeGlyph() {
    if (this->winMaxBtn) {
        gtk_widget_queue_draw(this->winMaxBtn);
    }
}

void MainWindow::initModernHeaderControls(GtkOverlay* overlay) {
    // 1. Left cluster: Brand disc (menu) + Sidebar toggle + Save w/ live badge + Undo/Redo (144 DPI)
    if (this->headerLeftCluster) {
        gtk_box_set_spacing(GTK_BOX(this->headerLeftCluster), 6);
        auto makeLeftBtn = [this](const char* name, const char* tooltip, LeftGlyph glyph, int boxSize, int iconSize,
                                  const char* cssClass, GtkWidget** outArea) {
            GtkWidget* btn = gtk_button_new();
            gtk_widget_set_name(btn, name);
            gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btn, FALSE);
            gtk_widget_set_tooltip_text(btn, tooltip);
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), cssClass);
            gtk_widget_set_size_request(btn, boxSize, boxSize);
            GtkWidget* area = makeLeftGlyphArea(this, glyph, iconSize);
            auto* ctx = static_cast<LeftGlyphCtx*>(g_object_get_data(G_OBJECT(area), "left-glyph-ctx"));
            g_signal_connect(area, "draw", G_CALLBACK(onHeaderLeftGlyphDraw), ctx);
            if (outArea) {
                *outArea = area;
            }
            gtk_container_add(GTK_CONTAINER(btn), area);
            return btn;
        };

        GtkWidget* btnBrand = makeLeftBtn("btnBrandMenu", "切换传统菜单栏", LeftGlyph::BrandLogo, 40, 34,
                                          "header-brand-btn", &this->brandIconArea);
        g_signal_connect(btnBrand, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             static_cast<MainWindow*>(selfPtr)->toggleMenubarVisibility();
                         }),
                         this);

        GtkWidget* btnSidebar = makeLeftBtn("btnHeaderSidebar", "显示单列页面侧栏（再点展开全局总览）",
                                            LeftGlyph::SidebarToggle, 38, 26, "modern-header-btn",
                                            &this->sidebarToggleIconArea);
        g_signal_connect(btnSidebar, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             auto* self = static_cast<MainWindow*>(selfPtr);
                             self->cycleSidebarAndPageOverview();
                             if (self->sidebarToggleIconArea) {
                                 gtk_widget_queue_draw(self->sidebarToggleIconArea);
                             }
                         }),
                         this);
        auto onSidebarBtnPress = +[](GtkWidget*, GdkEventButton* ev, gpointer selfPtr) -> gboolean {
            if (ev && ev->button == 3) {
                auto* self = static_cast<MainWindow*>(selfPtr);
                if (self->pageOverviewVisible) {
                    self->setPageOverviewVisible(false);
                } else if (self->sidebarVisible || self->sidebarTargetVisible) {
                    self->control->setShowSidebar(false);
                } else {
                    self->setPageOverviewVisible(true);
                }
                return TRUE;
            }
            return FALSE;
        };
        g_signal_connect(btnSidebar, "button-press-event", G_CALLBACK(onSidebarBtnPress), this);

        this->btnHeaderSave = makeLeftBtn("btnHeaderSave", "新笔记（尚未保存，按 Ctrl+S 保存）", LeftGlyph::SaveStatus,
                                          38, 26, "modern-header-btn", &this->saveStatusIconArea);
        g_signal_connect(this->btnHeaderSave, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             static_cast<MainWindow*>(selfPtr)->control->save();
                         }),
                         this);

        GtkWidget* btnUndo = makeLeftBtn("btnHeaderUndo", "撤销 (Ctrl+Z)", LeftGlyph::Undo, 38, 25,
                                         "modern-header-btn", &this->undoIconArea);
        g_signal_connect(btnUndo, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             auto* self = static_cast<MainWindow*>(selfPtr);
                             if (self->control && self->control->getUndoRedoHandler()) {
                                 self->control->getUndoRedoHandler()->undo();
                                 self->refreshUndoRedoGlyphs();
                             }
                         }),
                         this);

        GtkWidget* btnRedo = makeLeftBtn("btnHeaderRedo", "重做 (Ctrl+Y)", LeftGlyph::Redo, 38, 25,
                                         "modern-header-btn", &this->redoIconArea);
        g_signal_connect(btnRedo, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             auto* self = static_cast<MainWindow*>(selfPtr);
                             if (self->control && self->control->getUndoRedoHandler()) {
                                 self->control->getUndoRedoHandler()->redo();
                                 self->refreshUndoRedoGlyphs();
                             }
                         }),
                         this);

        gtk_box_pack_start(GTK_BOX(this->headerLeftCluster), btnBrand, FALSE, FALSE, 2);
        gtk_box_pack_start(GTK_BOX(this->headerLeftCluster), btnSidebar, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(this->headerLeftCluster), this->btnHeaderSave, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(this->headerLeftCluster), btnUndo, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(this->headerLeftCluster), btnRedo, FALSE, FALSE, 0);
        gtk_widget_show_all(this->headerLeftCluster);
    }

    // 2. Single merged document title tab card + circular "+" new-window button (one PDF per window)
    if (this->docTabStripBox) {
        GtkWidget* tabEvt = gtk_event_box_new();
        gtk_event_box_set_visible_window(GTK_EVENT_BOX(tabEvt), FALSE);
        gtk_widget_add_events(tabEvt, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
        g_signal_connect(tabEvt, "button-press-event", G_CALLBACK(onCaptionButtonPress), this);
        g_signal_connect(tabEvt, "motion-notify-event", G_CALLBACK(onCaptionMotion), this);
        g_signal_connect(tabEvt, "button-release-event", G_CALLBACK(onCaptionButtonRelease), this);

        this->docTabCard = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_widget_set_name(this->docTabCard, "docTabCard");
        gtk_style_context_add_class(gtk_widget_get_style_context(this->docTabCard), "doc-tab-card");
        gtk_widget_set_valign(this->docTabCard, GTK_ALIGN_FILL);
        g_signal_connect(this->docTabCard, "draw", G_CALLBACK(onDocTabDraw), this);

        this->docTabIconArea = makeLeftGlyphArea(this, LeftGlyph::DocTabIcon, 20);
        auto* tabIconCtx = static_cast<LeftGlyphCtx*>(g_object_get_data(G_OBJECT(this->docTabIconArea), "left-glyph-ctx"));
        g_signal_connect(this->docTabIconArea, "draw", G_CALLBACK(onHeaderLeftGlyphDraw), tabIconCtx);
        gtk_widget_set_valign(this->docTabIconArea, GTK_ALIGN_CENTER);

        this->lbHeaderDocTitle = gtk_label_new("未命名笔记.pdf");
        gtk_widget_set_name(this->lbHeaderDocTitle, "lbHeaderDocTitle");
        gtk_style_context_add_class(gtk_widget_get_style_context(this->lbHeaderDocTitle), "header-doc-title");
        gtk_label_set_ellipsize(GTK_LABEL(this->lbHeaderDocTitle), PANGO_ELLIPSIZE_END);
        gtk_label_set_width_chars(GTK_LABEL(this->lbHeaderDocTitle), 7);
        gtk_label_set_max_width_chars(GTK_LABEL(this->lbHeaderDocTitle), 28);
        gtk_widget_set_size_request(this->lbHeaderDocTitle, StudioDpi::dp(88.0, this->window), -1);
        gtk_widget_set_valign(this->lbHeaderDocTitle, GTK_ALIGN_CENTER);

        gtk_box_pack_start(GTK_BOX(this->docTabCard), this->docTabIconArea, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(this->docTabCard), this->lbHeaderDocTitle, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(tabEvt), this->docTabCard);

        // Borderless "+" button opening new independent PDF/note windows
        this->btnNewWindowPlus = gtk_button_new();
        gtk_widget_set_name(this->btnNewWindowPlus, "btnNewWindowPlus");
        gtk_button_set_relief(GTK_BUTTON(this->btnNewWindowPlus), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(this->btnNewWindowPlus, FALSE);
        const int plusSz = StudioDpi::dp(30.0, this->window);
        gtk_widget_set_size_request(this->btnNewWindowPlus, plusSz, plusSz);
        gtk_widget_set_valign(this->btnNewWindowPlus, GTK_ALIGN_CENTER);
        gtk_widget_set_margin_start(this->btnNewWindowPlus, StudioDpi::dp(4.0, this->window));
        gtk_widget_set_tooltip_text(this->btnNewWindowPlus, "新建笔记或打开 PDF 文档");
        gtk_style_context_add_class(gtk_widget_get_style_context(this->btnNewWindowPlus), "header-plus-btn");
        g_signal_connect(this->btnNewWindowPlus, "draw", G_CALLBACK(onPlusBtnDraw), this);

        initNewWindowPopover(this->btnNewWindowPlus);
        g_signal_connect(this->btnNewWindowPlus, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             auto* self = static_cast<MainWindow*>(selfPtr);
                             self->refreshNewWindowPopover();
                             gtk_popover_popup(GTK_POPOVER(self->newWindowPopover));
                         }),
                         this);

        gtk_box_pack_start(GTK_BOX(this->docTabStripBox), tabEvt, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(this->docTabStripBox), this->btnNewWindowPlus, FALSE, FALSE, 0);
        gtk_widget_show_all(this->docTabStripBox);
    }

    // 3. Center blank drag strip (drives zero-offset Win32 Aero Snap & double-click maximize)
    if (this->captionDragBox) {
        gtk_widget_add_events(this->captionDragBox,
                              GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
        g_signal_connect(this->captionDragBox, "button-press-event", G_CALLBACK(onCaptionButtonPress), this);
        g_signal_connect(this->captionDragBox, "motion-notify-event", G_CALLBACK(onCaptionMotion), this);
        g_signal_connect(this->captionDragBox, "button-release-event", G_CALLBACK(onCaptionButtonRelease), this);
    }

    // 4. Right cluster: Search + Layout + Theme (circular reveal origin) + Focus diagonal arrows + Window controls
    GtkWidget* controls = get("headerRightControls");
    this->headerRightControls = controls;
    if (controls) {
        auto makeHeaderBtn = [](const char* name, const char* tooltip, GtkWidget* iconArea) {
            GtkWidget* btn = gtk_button_new();
            gtk_widget_set_name(btn, name);
            gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btn, FALSE);
            gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
            gtk_widget_set_tooltip_text(btn, tooltip);
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), "modern-header-btn");
            gtk_container_add(GTK_CONTAINER(btn), iconArea);
            return btn;
        };

        this->searchIconArea = makeHeaderGlyphArea(this, HeaderGlyph::Search);
        GtkWidget* btnSearch =
                makeHeaderBtn("btnHeaderSearch", "查找 PDF 正文或笔记文字 (Ctrl+F)", this->searchIconArea);
        g_signal_connect(btnSearch, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             auto* self = static_cast<MainWindow*>(selfPtr);
                             if (self->control && self->control->getSearchBar()) {
                                 const bool revealed = self->searchBarRevealer &&
                                                       gtk_revealer_get_reveal_child(GTK_REVEALER(self->searchBarRevealer));
                                 GtkWidget* entry = self->get("searchTextField");
                                 const bool focused = entry && gtk_widget_has_focus(entry);
                                 self->control->getSearchBar()->showSearchBar(!(revealed && focused));
                             }
                         }),
                         this);

        this->modeToggleIconArea = makeHeaderGlyphArea(this, HeaderGlyph::ModeSwitch);
        this->btnHeaderMode = makeHeaderBtn("btnToggleStudioMode", "切换工具栏布局（顶部悬浮栏 / 侧边停靠栏）",
                                            this->modeToggleIconArea);
        g_signal_connect(this->btnHeaderMode, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             static_cast<MainWindow*>(selfPtr)->toggleStudioMode();
                         }),
                         this);

        this->themeToggleIconArea = makeHeaderGlyphArea(this, HeaderGlyph::ThemeToggle);
        this->btnHeaderTheme =
                makeHeaderBtn("btnToggleDarkTheme", "切换浅色 / 深色主题", this->themeToggleIconArea);
        g_signal_connect(this->btnHeaderTheme, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             static_cast<MainWindow*>(selfPtr)->toggleDarkTheme();
                         }),
                         this);

        this->settingsIconArea = makeHeaderGlyphArea(this, HeaderGlyph::SettingsGear);
        this->btnHeaderSettings =
                makeHeaderBtn("btnHeaderSettings", "快捷设置与系统首选项", this->settingsIconArea);
        initQuickSettingsPopover(this->btnHeaderSettings);
        g_signal_connect(this->btnHeaderSettings, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             auto* self = static_cast<MainWindow*>(selfPtr);
                             if (self->quickSettingsPopover) {
                                 self->refreshQuickSettingsPopover();
                                 gtk_popover_popup(GTK_POPOVER(self->quickSettingsPopover));
                             }
                         }),
                         this);

        this->focusToggleIconArea = makeHeaderGlyphArea(this, HeaderGlyph::FocusMode);
        GtkWidget* btnFocus =
                makeHeaderBtn("btnFocusMode", "沉浸式专注书写 (Ctrl+Shift+F)", this->focusToggleIconArea);
        g_signal_connect(btnFocus, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             static_cast<MainWindow*>(selfPtr)->toggleFocusMode();
                         }),
                         this);

        GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
        gtk_style_context_add_class(gtk_widget_get_style_context(sep), "header-win-sep");
        gtk_widget_set_valign(sep, GTK_ALIGN_CENTER);
        gtk_widget_set_margin_start(sep, 8);
        gtk_widget_set_margin_end(sep, 6);

        auto makeWinCtrlBtn = [this](const char* name, const char* tooltip, WinCtrlGlyph glyph) {
            GtkWidget* btn = gtk_button_new();
            gtk_widget_set_name(btn, name);
            gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(btn, FALSE);
            const int ctrlSz = StudioDpi::dp(43.0, this->window);
            gtk_widget_set_size_request(btn, ctrlSz, ctrlSz);
            gtk_widget_set_valign(btn, GTK_ALIGN_FILL);
            gtk_widget_set_tooltip_text(btn, tooltip);
            gtk_style_context_add_class(gtk_widget_get_style_context(btn), "header-win-ctrl-btn");
            auto* ctx = new WinCtrlCtx{this, glyph, false};
            g_signal_connect_data(
                    btn, "draw", G_CALLBACK(onWinCtrlDraw), ctx,
                    [](gpointer ptr, GClosure*) { delete static_cast<WinCtrlCtx*>(ptr); }, GConnectFlags(0));
            return btn;
        };

        this->winMinBtn = makeWinCtrlBtn("btnWinMin", "最小化", WinCtrlGlyph::Minimize);
        g_signal_connect(this->winMinBtn, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             auto* self = static_cast<MainWindow*>(selfPtr);
#ifdef _WIN32
                             self->animateWin32Minimize();
                             return;
#endif
                             gtk_window_iconify(GTK_WINDOW(self->window));
                         }),
                         this);

        this->winMaxBtn = makeWinCtrlBtn("btnWinMax", nullptr, WinCtrlGlyph::Maximize);
        gtk_widget_set_tooltip_text(this->winMaxBtn, nullptr);
        gtk_widget_add_events(this->winMaxBtn, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK | GDK_POINTER_MOTION_MASK);
        auto armMaxHover = +[](GtkWidget*, GdkEvent*, gpointer selfPtr) -> gboolean {
#ifdef _WIN32
            auto* self = static_cast<MainWindow*>(selfPtr);
            if (!self->isWin32SnapFlyoutVisible()) {
                self->cancelWin32MaxHoverTimer();
                self->maxHoverTimerId = g_timeout_add(
                        320,
                        +[](gpointer p) -> gboolean {
                            auto* win = static_cast<MainWindow*>(p);
                            win->maxHoverTimerId = 0;
                            win->showSnapLayoutFlyoutFromMaxButton();
                            return G_SOURCE_REMOVE;
                        },
                        self);
            }
#endif
            return FALSE;
        };
        g_signal_connect(this->winMaxBtn, "enter-notify-event", G_CALLBACK(armMaxHover), this);
        g_signal_connect(this->winMaxBtn, "motion-notify-event",
                         G_CALLBACK(+[](GtkWidget*, GdkEventMotion*, gpointer selfPtr) -> gboolean {
#ifdef _WIN32
                             auto* self = static_cast<MainWindow*>(selfPtr);
                             if (!self->isWin32SnapFlyoutVisible() && self->maxHoverTimerId == 0) {
                                 self->maxHoverTimerId = g_timeout_add(
                                         320,
                                         +[](gpointer p) -> gboolean {
                                             auto* win = static_cast<MainWindow*>(p);
                                             win->maxHoverTimerId = 0;
                                             win->showSnapLayoutFlyoutFromMaxButton();
                                             return G_SOURCE_REMOVE;
                                         },
                                         self);
                             }
#endif
                             return FALSE;
                         }),
                         this);
        g_signal_connect(this->winMaxBtn, "leave-notify-event",
                         G_CALLBACK(+[](GtkWidget*, GdkEventCrossing* ev, gpointer selfPtr) -> gboolean {
#ifdef _WIN32
                             if (ev && (ev->detail == GDK_NOTIFY_INFERIOR || ev->mode != GDK_CROSSING_NORMAL)) {
                                 return FALSE;
                             }
                             static_cast<MainWindow*>(selfPtr)->cancelWin32MaxHoverTimer();
#endif
                             return FALSE;
                         }),
                         this);
        g_signal_connect(this->winMaxBtn, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             auto* self = static_cast<MainWindow*>(selfPtr);
#ifdef _WIN32
                             self->hideSnapLayoutFlyout();
                             self->toggleWin32MaximizeOrRestore();
                             return;
#else
                             if (self->focusMode || self->gtkFullscreenRequested) {
                                 self->gtkFullscreenRequested = false;
                                 self->setFocusMode(false);
                                 self->updateTrueFullscreenState();
                                 return;
                             }
                             if (self->isMaximized()) {
                                 gtk_window_unmaximize(GTK_WINDOW(self->window));
                             } else {
                                 gtk_window_maximize(GTK_WINDOW(self->window));
                             }
#endif
                         }),
                         this);

        this->winCloseBtn = makeWinCtrlBtn("btnWinClose", "关闭", WinCtrlGlyph::Close);
        g_signal_connect(this->winCloseBtn, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             static_cast<MainWindow*>(selfPtr)->control->quit();
                         }),
                         this);

        // Scheme A sliding segmented control: [ 阅读 | 手写 ] (Ctrl+R)
        this->modeSegmentEventBox = gtk_event_box_new();
        gtk_widget_set_name(this->modeSegmentEventBox, "modeSegmentControl");
        gtk_event_box_set_visible_window(GTK_EVENT_BOX(this->modeSegmentEventBox), FALSE);
        gtk_event_box_set_above_child(GTK_EVENT_BOX(this->modeSegmentEventBox), TRUE);
        gtk_widget_set_valign(this->modeSegmentEventBox, GTK_ALIGN_CENTER);
        gtk_widget_set_margin_start(this->modeSegmentEventBox, 16);
        gtk_widget_set_can_focus(this->modeSegmentEventBox, FALSE);
        gtk_widget_add_events(this->modeSegmentEventBox,
                              GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK |
                                      GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);

        this->modeSegmentArea = gtk_drawing_area_new();
        gtk_widget_set_size_request(this->modeSegmentArea, StudioDpi::dp(166.0, this->window),
                                    StudioDpi::dp(34.0, this->window));
        gtk_container_add(GTK_CONTAINER(this->modeSegmentEventBox), this->modeSegmentArea);
        g_signal_connect(this->modeSegmentArea, "draw", G_CALLBACK(onModeSegmentDraw), this);

        auto onModeSegDestroy = +[](GtkWidget*, gpointer selfPtr) {
            auto* self = static_cast<MainWindow*>(selfPtr);
            if (self->modeSegTempInkHoldTimerId != 0) {
                g_source_remove(self->modeSegTempInkHoldTimerId);
                self->modeSegTempInkHoldTimerId = 0;
            }
            self->modeSegAnimTickId = 0;
            self->modeSegTempInkTickId = 0;
        };
        g_signal_connect(this->modeSegmentArea, "destroy", G_CALLBACK(onModeSegDestroy), this);

        auto onModeSegMotion = +[](GtkWidget* widget, GdkEventMotion* ev, gpointer selfPtr) -> gboolean {
            auto* self = static_cast<MainWindow*>(selfPtr);
            const int w = gtk_widget_get_allocated_width(widget);
            const int side = (ev && ev->x < w * 0.5) ? 0 : 1;
            if (self->modeSegHoverSide != side) {
                self->modeSegHoverSide = side;
                gtk_widget_set_tooltip_text(
                        widget, (side == 0) ? "阅读模式 · 划词翻译与链接直跳，右键设置落笔行为 (Ctrl+R)"
                                            : "手写模式 · 展开完整画笔工具栏 (Ctrl+R)");
                if (self->modeSegmentArea) {
                    gtk_widget_queue_draw(self->modeSegmentArea);
                }
            }
            return FALSE;
        };
        g_signal_connect(this->modeSegmentEventBox, "motion-notify-event", G_CALLBACK(onModeSegMotion), this);

        auto onModeSegLeave = +[](GtkWidget*, GdkEventCrossing*, gpointer selfPtr) -> gboolean {
            auto* self = static_cast<MainWindow*>(selfPtr);
            if (self->modeSegHoverSide != -1) {
                self->modeSegHoverSide = -1;
                if (self->modeSegmentArea) {
                    gtk_widget_queue_draw(self->modeSegmentArea);
                }
            }
            return FALSE;
        };
        g_signal_connect(this->modeSegmentEventBox, "leave-notify-event", G_CALLBACK(onModeSegLeave), this);

        auto onModeSegPress = +[](GtkWidget* widget, GdkEventButton* ev, gpointer selfPtr) -> gboolean {
            if (!ev) {
                return FALSE;
            }
            auto* self = static_cast<MainWindow*>(selfPtr);
            if (ev->button == 1) {
                const int w = gtk_widget_get_allocated_width(widget);
                const bool toRead = (ev->x < w * 0.5);
                self->setWorkspaceMode(toRead ? WorkspaceMode::Reading : WorkspaceMode::Handwriting, false, false, true);
                return TRUE;
            }
            if (ev->button != 3) {
                return FALSE;
            }
            Settings* s = self->control ? self->control->getSettings() : nullptr;
            if (!s) {
                return FALSE;
            }
            GtkWidget* menu = gtk_menu_new();
            GtkWidget* headerItem = gtk_menu_item_new_with_label("数位笔在阅读模式中的行为");
            gtk_widget_set_sensitive(headerItem, FALSE);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), headerItem);

            const ReaderPenBehavior curBeh = s->getReaderPenBehavior();
            GSList* radioGroup = nullptr;
            struct BehOpt {
                ReaderPenBehavior val;
                const char* label;
            };
            static const BehOpt kBehOpts[3] = {
                    {ReaderPenBehavior::SmartInk, "智能书写（推荐 · 保留阅读界面）"},
                    {ReaderPenBehavior::SwitchToHandwriting, "自动切换至手写模式（展开完整工具栏）"},
                    {ReaderPenBehavior::ReadOnly, "纯阅读（数位笔仅用于选词与点击链接）"},
            };
            for (const auto& opt: kBehOpts) {
                GtkWidget* ri = gtk_radio_menu_item_new_with_label(radioGroup, opt.label);
                radioGroup = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(ri));
                gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(ri), curBeh == opt.val);
                g_object_set_data(G_OBJECT(ri), "pen-beh-val", GINT_TO_POINTER(static_cast<int>(opt.val)));
                auto onBehToggled = +[](GtkCheckMenuItem* mi, gpointer p) {
                    if (!gtk_check_menu_item_get_active(mi)) {
                        return;
                    }
                    auto* w = static_cast<MainWindow*>(p);
                    if (auto* st = w->control ? w->control->getSettings() : nullptr) {
                        const auto b = static_cast<ReaderPenBehavior>(
                                GPOINTER_TO_INT(g_object_get_data(G_OBJECT(mi), "pen-beh-val")));
                        st->setReaderPenBehavior(b);
                        w->refreshModeSegment();
                        const char* msg = (b == ReaderPenBehavior::SmartInk)
                                                  ? "已切换为智能书写（落笔不切界面）"
                                                  : ((b == ReaderPenBehavior::SwitchToHandwriting)
                                                             ? "已切换为落笔展开手写模式"
                                                             : "已切换为纯阅读模式");
                        w->showQuickToolToast(msg, Color{0xFF295FCFU}, false);
                    }
                };
                g_signal_connect(ri, "toggled", G_CALLBACK(onBehToggled), self);
                gtk_menu_shell_append(GTK_MENU_SHELL(menu), ri);
            }

            gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

            GtkWidget* itemHold = gtk_check_menu_item_new_with_label("停笔自动拉直（画线停顿 0.36s 自动规整）");
            gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(itemHold), s->isHoldToStraightenEnabled());
            auto onHoldToggled = +[](GtkCheckMenuItem* mi, gpointer p) {
                auto* w = static_cast<MainWindow*>(p);
                if (auto* st = w->control ? w->control->getSettings() : nullptr) {
                    const bool on = gtk_check_menu_item_get_active(mi) != FALSE;
                    st->setHoldToStraightenEnabled(on);
                    w->showQuickToolToast(on ? "已开启停笔自动拉直" : "已关闭停笔自动拉直", Color{0xFF295FCFU}, false);
                }
            };
            g_signal_connect(itemHold, "toggled", G_CALLBACK(onHoldToggled), self);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), itemHold);

            GtkWidget* itemMousePan = gtk_check_menu_item_new_with_label("智能鼠笔分流（鼠标左键拖页 · 数位笔直接写）");
            gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(itemMousePan), s->getMousePanStylusWrite());
            auto onMousePanToggled = +[](GtkCheckMenuItem* mi, gpointer p) {
                auto* w = static_cast<MainWindow*>(p);
                if (auto* st = w->control ? w->control->getSettings() : nullptr) {
                    const bool on = gtk_check_menu_item_get_active(mi) != FALSE;
                    st->setMousePanStylusWrite(on);
                    w->refreshQuickSettingsPopover();
                    w->showQuickToolToast(on ? "已开启智能鼠笔分流" : "已关闭智能鼠笔分流", Color{0xFF295FCFU}, false);
                }
            };
            g_signal_connect(itemMousePan, "toggled", G_CALLBACK(onMousePanToggled), self);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), itemMousePan);

            gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
            GtkWidget* itemPrefs = gtk_menu_item_new_with_label("打开完整系统首选项…");
            g_signal_connect(itemPrefs, "activate",
                             G_CALLBACK(+[](GtkMenuItem*, gpointer p) {
                                 auto* w = static_cast<MainWindow*>(p);
                                 if (w->control) w->control->showSettings();
                             }),
                             self);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), itemPrefs);

            gtk_widget_show_all(menu);
            g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), nullptr);
            gtk_menu_popup_at_widget(GTK_MENU(menu), widget, GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST,
                                     reinterpret_cast<const GdkEvent*>(ev));
            return TRUE;
        };
        g_signal_connect(this->modeSegmentEventBox, "button-press-event", G_CALLBACK(onModeSegPress), this);

        this->headerModeSep = gtk_drawing_area_new();
        gtk_widget_set_size_request(this->headerModeSep, 1, StudioDpi::dp(14.0, this->window));
        gtk_widget_set_valign(this->headerModeSep, GTK_ALIGN_CENTER);
        gtk_widget_set_margin_start(this->headerModeSep, StudioDpi::dp(11.0, this->window));
        gtk_widget_set_margin_end(this->headerModeSep, StudioDpi::dp(11.0, this->window));
        auto onModeSepDraw = +[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
            auto* self = static_cast<MainWindow*>(p);
            const double ww = gtk_widget_get_allocated_width(w);
            const double hh = gtk_widget_get_allocated_height(w);
            if (self->darkMode) {
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.16);
            } else {
                cairo_set_source_rgb(cr, 0xBF / 255.0, 0xCB / 255.0, 0xDC / 255.0);
            }
            cairo_rectangle(cr, 0.0, 0.0, std::max(1.0, ww), hh);
            cairo_fill(cr);
            return FALSE;
        };
        g_signal_connect(this->headerModeSep, "draw", G_CALLBACK(onModeSepDraw), this);

        this->btnHeaderTranslate = gtk_button_new();
        gtk_widget_set_name(this->btnHeaderTranslate, "btnHeaderTranslate");
        gtk_button_set_relief(GTK_BUTTON(this->btnHeaderTranslate), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(this->btnHeaderTranslate, FALSE);
        gtk_widget_set_valign(this->btnHeaderTranslate, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(this->btnHeaderTranslate, "学术速查（AI 语境精翻 + 7 万词全学科离线词库）");
        gtk_style_context_add_class(gtk_widget_get_style_context(this->btnHeaderTranslate), "header-translate-btn");
        gtk_style_context_add_class(gtk_widget_get_style_context(this->btnHeaderTranslate), "modern-header-btn");
        GtkWidget* trIcon = gtk_drawing_area_new();
        gtk_widget_set_size_request(trIcon, 24, 24);
        g_signal_connect(
                trIcon, "draw",
                G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
                    auto* self = static_cast<MainWindow*>(selfPtr);
                    const double ww = gtk_widget_get_allocated_width(w);
                    const double hh = gtk_widget_get_allocated_height(w);
                    const double sc = (std::min(ww, hh) * 0.74) / 24.0;
                    const bool dark = self && self->isDarkTheme();
                    cairo_save(cr);
                    cairo_translate(cr, (ww - 24.0 * sc) * 0.5, (hh - 24.0 * sc) * 0.5);
                    cairo_scale(cr, sc, sc);
                    if (dark) {
                        cairo_set_source_rgba(cr, 0xCC / 255.0, 0xD5 / 255.0, 0xE3 / 255.0, 0.96);
                    } else {
                        cairo_set_source_rgba(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0, 0.96);
                    }
                    cairo_set_line_width(cr, 1.95);
                    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                    // Matches Studio-Tools-SVG line/translate.svg
                    cairo_move_to(cr, 3, 6);
                    cairo_line_to(cr, 15, 6);
                    cairo_move_to(cr, 9, 3);
                    cairo_line_to(cr, 9, 6);
                    cairo_move_to(cr, 5, 9);
                    cairo_curve_to(cr, 6.3, 12.3, 8.7, 14.7, 12, 16);
                    cairo_move_to(cr, 13, 6);
                    cairo_curve_to(cr, 11.7, 12, 7.7, 16, 3, 18);
                    cairo_move_to(cr, 13, 21);
                    cairo_line_to(cr, 17.5, 10);
                    cairo_line_to(cr, 22, 21);
                    cairo_move_to(cr, 15, 17);
                    cairo_line_to(cr, 20, 17);
                    cairo_stroke(cr);
                    cairo_restore(cr);
                    return FALSE;
                }),
                this);
        gtk_container_add(GTK_CONTAINER(this->btnHeaderTranslate), trIcon);
        gtk_widget_show(trIcon);
        g_signal_connect(this->btnHeaderTranslate, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             auto* self = static_cast<MainWindow*>(selfPtr);
                             if (self->translatePopover) {
                                 if (self->translatePopover->isVisible() && !self->translatePopover->isAiMode()) {
                                     self->translatePopover->hide();
                                 } else {
                                     self->translatePopover->showSettingsOnly();
                                 }
                             }
                         }),
                         this);

        this->btnHeaderAi = gtk_button_new();
        gtk_widget_set_name(this->btnHeaderAi, "btnHeaderAi");
        gtk_button_set_relief(GTK_BUTTON(this->btnHeaderAi), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(this->btnHeaderAi, FALSE);
        gtk_widget_set_valign(this->btnHeaderAi, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(this->btnHeaderAi, "AI 学术助手：全文导读 / 本页精讲 / 框选公式与手写提问 (Ctrl+J)");
        gtk_style_context_add_class(gtk_widget_get_style_context(this->btnHeaderAi), "header-ai-btn");
        gtk_style_context_add_class(gtk_widget_get_style_context(this->btnHeaderAi), "modern-header-btn");
        GtkWidget* aiIcon = gtk_drawing_area_new();
        gtk_widget_set_size_request(aiIcon, 24, 24);
        g_signal_connect(
                aiIcon, "draw",
                G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
                    auto* self = static_cast<MainWindow*>(selfPtr);
                    const double ww = gtk_widget_get_allocated_width(w);
                    const double hh = gtk_widget_get_allocated_height(w);
                    const double sc = (std::min(ww, hh) * 0.78) / 24.0;
                    const bool dark = self && self->isDarkTheme();
                    const bool active = self && self->isVisionAskCaptureMode();
                    cairo_save(cr);
                    cairo_translate(cr, (ww - 24.0 * sc) * 0.5, (hh - 24.0 * sc) * 0.5);
                    cairo_scale(cr, sc, sc);
                    if (active) {
                        if (dark) {
                            cairo_set_source_rgb(cr, 0x99 / 255.0, 0xBC / 255.0, 1.0);
                        } else {
                            cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
                        }
                    } else if (dark) {
                        cairo_set_source_rgba(cr, 0x99 / 255.0, 0xBC / 255.0, 1.0, 0.96);
                    } else {
                        cairo_set_source_rgba(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0, 0.95);
                    }
                    // Primary 4-point sparkle star
                    cairo_move_to(cr, 11.0, 3.0);
                    cairo_curve_to(cr, 11.6, 8.2, 13.8, 10.4, 19.0, 11.0);
                    cairo_curve_to(cr, 13.8, 11.6, 11.6, 13.8, 11.0, 19.0);
                    cairo_curve_to(cr, 10.4, 13.8, 8.2, 11.6, 3.0, 11.0);
                    cairo_curve_to(cr, 8.2, 10.4, 10.4, 8.2, 11.0, 3.0);
                    cairo_close_path(cr);
                    cairo_fill(cr);
                    // Secondary corner sparkle
                    cairo_move_to(cr, 18.5, 14.5);
                    cairo_curve_to(cr, 18.8, 16.5, 19.5, 17.2, 21.5, 17.5);
                    cairo_curve_to(cr, 19.5, 17.8, 18.8, 18.5, 18.5, 20.5);
                    cairo_curve_to(cr, 18.2, 18.5, 17.5, 17.8, 15.5, 17.5);
                    cairo_curve_to(cr, 17.5, 17.2, 18.2, 16.5, 18.5, 14.5);
                    cairo_close_path(cr);
                    cairo_fill(cr);
                    cairo_restore(cr);
                    return FALSE;
                }),
                this);
        gtk_container_add(GTK_CONTAINER(this->btnHeaderAi), aiIcon);
        gtk_widget_show(aiIcon);
        g_signal_connect(this->btnHeaderAi, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                             auto* self = static_cast<MainWindow*>(selfPtr);
                             if (self->btnHeaderAiLongPressFired) {
                                 self->btnHeaderAiLongPressFired = false;
                                 return;
                             }
                             if (self->translatePopover) {
                                 if (self->translatePopover->isVisible()) {
                                     self->translatePopover->hide();
                                 } else {
                                     self->translatePopover->showAiHome();
                                 }
                             }
                         }),
                         this);

        this->btnHeaderOcr = gtk_button_new();
        gtk_widget_set_name(this->btnHeaderOcr, "btnHeaderOcr");
        gtk_button_set_relief(GTK_BUTTON(this->btnHeaderOcr), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(this->btnHeaderOcr, FALSE);
        gtk_widget_set_valign(this->btnHeaderOcr, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(this->btnHeaderOcr, "框选 OCR 提取文字（印刷 / 扫描件 / 手写笔记，Ctrl+Shift+O）");
        gtk_style_context_add_class(gtk_widget_get_style_context(this->btnHeaderOcr), "header-ocr-btn");
        gtk_style_context_add_class(gtk_widget_get_style_context(this->btnHeaderOcr), "modern-header-btn");
        GtkWidget* ocrIcon = gtk_drawing_area_new();
        gtk_widget_set_size_request(ocrIcon, 24, 24);
        auto onOcrIconDraw = +[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
            auto* self = static_cast<MainWindow*>(selfPtr);
            const double ww = gtk_widget_get_allocated_width(w);
            const double hh = gtk_widget_get_allocated_height(w);
            const double sc = (std::min(ww, hh) * 0.78) / 24.0;
            const bool dark = self && self->isDarkTheme();
            const bool active = self && self->isOcrRegionCaptureMode();
            cairo_save(cr);
            cairo_translate(cr, (ww - 24.0 * sc) * 0.5, (hh - 24.0 * sc) * 0.5);
            cairo_scale(cr, sc, sc);
            if (active) {
                if (dark) {
                    cairo_set_source_rgb(cr, 0x99 / 255.0, 0xBC / 255.0, 1.0);
                } else {
                    cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
                }
            } else if (dark) {
                cairo_set_source_rgba(cr, 0xD2 / 255.0, 0xDC / 255.0, 0xEC / 255.0, 0.96);
            } else {
                cairo_set_source_rgba(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0, 0.96);
            }
            cairo_set_line_width(cr, 1.8);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
            // 4 corner viewfinder brackets (24x24 grid)
            cairo_move_to(cr, 3.5, 8.2); cairo_line_to(cr, 3.5, 5.2);
            cairo_curve_to(cr, 3.5, 4.1, 4.1, 3.5, 5.2, 3.5); cairo_line_to(cr, 8.2, 3.5);
            cairo_move_to(cr, 15.8, 3.5); cairo_line_to(cr, 18.8, 3.5);
            cairo_curve_to(cr, 19.9, 3.5, 20.5, 4.1, 20.5, 5.2); cairo_line_to(cr, 20.5, 8.2);
            cairo_move_to(cr, 20.5, 15.8); cairo_line_to(cr, 20.5, 18.8);
            cairo_curve_to(cr, 20.5, 19.9, 19.9, 20.5, 18.8, 20.5); cairo_line_to(cr, 15.8, 20.5);
            cairo_move_to(cr, 8.2, 20.5); cairo_line_to(cr, 5.2, 20.5);
            cairo_curve_to(cr, 4.1, 20.5, 3.5, 19.9, 3.5, 18.8); cairo_line_to(cr, 3.5, 15.8);
            // Centered "T" glyph
            cairo_move_to(cr, 8.5, 8.2); cairo_line_to(cr, 15.5, 8.2);
            cairo_move_to(cr, 12.0, 8.2); cairo_line_to(cr, 12.0, 16.0);
            cairo_stroke(cr);
            // Crisp accent scan line
            cairo_set_source_rgba(cr, dark ? 0x99 / 255.0 : 0x29 / 255.0,
                                  dark ? 0xBC / 255.0 : 0x5F / 255.0, dark ? 1.0 : 0xCF / 255.0, 0.92);
            cairo_set_line_width(cr, 1.5);
            cairo_move_to(cr, 6.2, 12.2); cairo_line_to(cr, 17.8, 12.2);
            cairo_stroke(cr);
            cairo_restore(cr);
            return FALSE;
        };
        g_signal_connect(ocrIcon, "draw", G_CALLBACK(onOcrIconDraw), this);
        gtk_container_add(GTK_CONTAINER(this->btnHeaderOcr), ocrIcon);
        gtk_widget_show(ocrIcon);
        auto onOcrBtnClick = +[](GtkButton*, gpointer selfPtr) {
            auto* self = static_cast<MainWindow*>(selfPtr);
            if (self->isOcrRegionCaptureMode()) {
                self->cancelAiRegionCaptureMode();
            } else {
                self->startOcrRegionCaptureMode();
            }
        };
        g_signal_connect(this->btnHeaderOcr, "clicked", G_CALLBACK(onOcrBtnClick), this);

        auto popupAiQuickMenu = +[](MainWindow* self, GtkWidget* widget, const GdkEvent* ev) {
            if (!self || !widget) return;
            GtkWidget* menu = gtk_menu_new();
            auto addItem = [&](const char* label, GCallback cb) {
                GtkWidget* mi = gtk_menu_item_new_with_label(label);
                g_signal_connect(mi, "activate", cb, self);
                gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
            };
            addItem("译  学术词典与翻译速查",
                    G_CALLBACK(+[](GtkMenuItem*, gpointer p) {
                        auto* w = static_cast<MainWindow*>(p);
                        if (w->translatePopover) w->translatePopover->showSettingsOnly();
                    }));
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
            addItem("✦  全文快速导读",
                    G_CALLBACK(+[](GtkMenuItem*, gpointer p) {
                        auto* w = static_cast<MainWindow*>(p);
                        if (w->translatePopover) {
                            w->translatePopover->showAiHome();
                            w->translatePopover->triggerAiDocSummary();
                        }
                    }));
            addItem("✦  本页精讲",
                    G_CALLBACK(+[](GtkMenuItem*, gpointer p) {
                        auto* w = static_cast<MainWindow*>(p);
                        if (w->translatePopover) {
                            w->translatePopover->showAiHome();
                            w->translatePopover->triggerAiPageSummary();
                        }
                    }));
            addItem("⛶  框选 OCR 提取文字",
                    G_CALLBACK(+[](GtkMenuItem*, gpointer p) {
                        static_cast<MainWindow*>(p)->startOcrRegionCaptureMode();
                    }));
            addItem("⬚  框选公式 / 手写提问",
                    G_CALLBACK(+[](GtkMenuItem*, gpointer p) {
                        static_cast<MainWindow*>(p)->startAiRegionCaptureMode();
                    }));
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
            addItem("⚙  AI 模型与 API 配置…",
                    G_CALLBACK(+[](GtkMenuItem*, gpointer p) {
                        auto* w = static_cast<MainWindow*>(p);
                        if (w->translatePopover) w->translatePopover->openAiConfigInDrawer();
                    }));
            gtk_widget_show_all(menu);
            g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), nullptr);
            gtk_menu_popup_at_widget(GTK_MENU(menu), widget, GDK_GRAVITY_SOUTH_EAST, GDK_GRAVITY_NORTH_EAST, ev);
        };
        g_object_set_data(G_OBJECT(this->btnHeaderAi), "ai-quick-menu-fn",
                          reinterpret_cast<gpointer>(popupAiQuickMenu));
        auto onAiPress = +[](GtkWidget* widget, GdkEventButton* ev, gpointer selfPtr) -> gboolean {
            if (!ev) return FALSE;
            auto* self = static_cast<MainWindow*>(selfPtr);
            auto menuFn = reinterpret_cast<void (*)(MainWindow*, GtkWidget*, const GdkEvent*)>(
                    g_object_get_data(G_OBJECT(widget), "ai-quick-menu-fn"));
            if (ev->button == 3 && menuFn) {
                menuFn(self, widget, reinterpret_cast<const GdkEvent*>(ev));
                return TRUE;
            }
            if (ev->button == 1) {
                self->btnHeaderAiLongPressFired = false;
                if (self->btnHeaderAiLongPressTimerId != 0) {
                    g_source_remove(self->btnHeaderAiLongPressTimerId);
                }
                struct LongCtx {
                    MainWindow* self;
                    std::weak_ptr<bool> alive;
                    GtkWidget* btn;
                };
                auto* lctx = new LongCtx{self, self->aliveToken, widget};
                g_object_ref(lctx->btn);
                auto onLongTimer = +[](gpointer p) -> gboolean {
                    auto* c = static_cast<LongCtx*>(p);
                    if (auto alive = c->alive.lock(); alive && *alive && !c->self->isDestroying) {
                        c->self->btnHeaderAiLongPressTimerId = 0;
                        c->self->btnHeaderAiLongPressFired = true;
                        auto fn = reinterpret_cast<void (*)(MainWindow*, GtkWidget*, const GdkEvent*)>(
                                g_object_get_data(G_OBJECT(c->btn), "ai-quick-menu-fn"));
                        if (fn) {
                            fn(c->self, c->btn, nullptr);
                        }
                    }
                    return G_SOURCE_REMOVE;
                };
                auto onLongDestroy = +[](gpointer p) {
                    auto* c = static_cast<LongCtx*>(p);
                    g_object_unref(c->btn);
                    delete c;
                };
                self->btnHeaderAiLongPressTimerId =
                        g_timeout_add_full(G_PRIORITY_DEFAULT, 320, onLongTimer, lctx, onLongDestroy);
            }
            return FALSE;
        };
        auto onAiRelease = +[](GtkWidget*, GdkEventButton*, gpointer selfPtr) -> gboolean {
            auto* self = static_cast<MainWindow*>(selfPtr);
            if (self->btnHeaderAiLongPressTimerId != 0) {
                g_source_remove(self->btnHeaderAiLongPressTimerId);
                self->btnHeaderAiLongPressTimerId = 0;
            }
            return FALSE;
        };
        g_signal_connect(this->btnHeaderAi, "button-press-event", G_CALLBACK(onAiPress), this);
        g_signal_connect(this->btnHeaderAi, "button-release-event", G_CALLBACK(onAiRelease), this);
        gtk_widget_set_tooltip_text(
                this->btnHeaderAi,
                "AI 助手 & 翻译速查（左键打开 · 右键/长按快捷直达导读 / 速查 / OCR，Ctrl+J）");

        gtk_box_pack_start(GTK_BOX(controls), this->modeSegmentEventBox, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), this->headerModeSep, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), this->btnHeaderOcr, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), this->btnHeaderTranslate, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), this->btnHeaderAi, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), btnSearch, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), this->btnHeaderTheme, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), this->btnHeaderSettings, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), btnFocus, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), sep, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), this->winMinBtn, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), this->winMaxBtn, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(controls), this->winCloseBtn, FALSE, FALSE, 0);
        gtk_widget_show_all(controls);
        // Consolidate duplicate translate button & low-frequency theme/layout toggles to keep header crisp (5 core icons)
        if (this->btnHeaderMode) {
            gtk_widget_set_no_show_all(this->btnHeaderMode, TRUE);
            gtk_widget_hide(this->btnHeaderMode);
        }
        if (this->btnHeaderTranslate) {
            gtk_widget_set_no_show_all(this->btnHeaderTranslate, TRUE);
            gtk_widget_hide(this->btnHeaderTranslate);
        }
        if (this->btnHeaderTheme) {
            gtk_widget_set_no_show_all(this->btnHeaderTheme, TRUE);
            gtk_widget_hide(this->btnHeaderTheme);
        }
    }

    this->floatingHud = std::make_unique<FloatingHud>(this, overlay, this->control, [this]() { toggleStudioMode(); });
    if (this->canvasOverlayWidget && this->floatingHud->getWidget() &&
        gtk_widget_get_parent(this->floatingHud->getWidget()) == nullptr) {
        GtkWidget* hudW = this->floatingHud->getWidget();
        gtk_widget_set_halign(hudW, GTK_ALIGN_END);
        gtk_widget_set_valign(hudW, GTK_ALIGN_END);
        gtk_widget_set_hexpand(hudW, FALSE);
        gtk_widget_set_vexpand(hudW, FALSE);
        gtk_overlay_add_overlay(this->canvasOverlayWidget, hudW);
    }

    // Non-interactive quick tool-switch micro-toast badge
    this->toolToastWidget = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(9.0, this->window));
    gtk_widget_set_name(this->toolToastWidget, "quickToolToast");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->toolToastWidget), "quick-tool-toast");
    gtk_widget_set_halign(this->toolToastWidget, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(this->toolToastWidget, GTK_ALIGN_START);
    gtk_widget_set_margin_top(this->toolToastWidget, StudioDpi::dp(146.0, this->window));
    gtk_widget_set_can_focus(this->toolToastWidget, FALSE);

    this->toolToastDot = gtk_drawing_area_new();
    gtk_widget_set_size_request(this->toolToastDot, StudioDpi::dp(20.0, this->window),
                                StudioDpi::dp(20.0, this->window));
    g_signal_connect(this->toolToastDot, "draw", G_CALLBACK(onToolToastDotDraw), this);

    this->toolToastLabel = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->toolToastLabel), "quick-tool-toast-label");

    gtk_box_pack_start(GTK_BOX(this->toolToastWidget), this->toolToastDot, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->toolToastWidget), this->toolToastLabel, FALSE, FALSE, 0);
    gtk_widget_show_all(this->toolToastWidget);
    gtk_widget_hide(this->toolToastWidget);
    gtk_overlay_add_overlay(overlay, this->toolToastWidget);
    gtk_overlay_set_overlay_pass_through(overlay, this->toolToastWidget, TRUE);

    // Persistent interactive Draw Line mode badge at canvas top-center
    this->drawModeBadgeBtn = gtk_button_new();
    gtk_widget_set_name(this->drawModeBadgeBtn, "drawModeBadge");
    gtk_button_set_relief(GTK_BUTTON(this->drawModeBadgeBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->drawModeBadgeBtn, FALSE);
    gtk_widget_set_tooltip_text(this->drawModeBadgeBtn, "点击退出直线绘制，返回自由书写 (Esc)");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->drawModeBadgeBtn), "draw-mode-badge");
    gtk_widget_set_halign(this->drawModeBadgeBtn, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(this->drawModeBadgeBtn, GTK_ALIGN_START);
    gtk_widget_set_margin_top(this->drawModeBadgeBtn, StudioDpi::dp(176.0, this->window));

    GtkWidget* badgeBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(7.0, this->window));
    this->drawModeBadgeIcon = gtk_drawing_area_new();
    gtk_widget_set_size_request(this->drawModeBadgeIcon, StudioDpi::dp(20.0, this->window),
                                StudioDpi::dp(18.0, this->window));
    g_signal_connect(
            this->drawModeBadgeIcon, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
                auto* self = static_cast<MainWindow*>(selfPtr);
                const int width = gtk_widget_get_allocated_width(w);
                const int height = gtk_widget_get_allocated_height(w);
                const Color col = self->drawModeBadgeColor;
                const double r = col.red / 255.0;
                const double g = col.green / 255.0;
                const double b = col.blue / 255.0;

                const double x0 = 3.5;
                const double y0 = height - 4.0;
                const double x1 = width - 3.5;
                const double y1 = 4.0;
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                if (self->drawModeBadgeIsHl) {
                    cairo_set_source_rgba(cr, r, g, b, 0.72);
                    cairo_set_line_width(cr, 4.8);
                } else {
                    cairo_set_source_rgba(cr, r, g, b, 0.96);
                    cairo_set_line_width(cr, 2.2);
                }
                cairo_move_to(cr, x0, y0);
                cairo_line_to(cr, x1, y1);
                cairo_stroke(cr);

                // Endpoints
                for (auto [px, py]: {std::pair{x0, y0}, std::pair{x1, y1}}) {
                    cairo_arc(cr, px, py, 2.6, 0.0, 2.0 * M_PI);
                    cairo_set_source_rgb(cr, r, g, b);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.92);
                    cairo_set_line_width(cr, 0.9);
                    cairo_stroke(cr);
                }
                return FALSE;
            }),
            this);

    this->drawModeBadgeLabel = gtk_label_new("直线绘制 · 钢笔");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->drawModeBadgeLabel), "draw-mode-badge-label");

    GtkWidget* closeIcon = gtk_label_new("×");
    gtk_style_context_add_class(gtk_widget_get_style_context(closeIcon), "draw-mode-badge-close");

    gtk_box_pack_start(GTK_BOX(badgeBox), this->drawModeBadgeIcon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(badgeBox), this->drawModeBadgeLabel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(badgeBox), closeIcon, FALSE, FALSE, 2);
    gtk_container_add(GTK_CONTAINER(this->drawModeBadgeBtn), badgeBox);
    g_signal_connect(this->drawModeBadgeBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         auto* self = static_cast<MainWindow*>(selfPtr);
                         if (self->control) {
                             self->control->setToolDrawingType(DRAWING_TYPE_DEFAULT);
                         }
                     }),
                     this);
    gtk_widget_show_all(this->drawModeBadgeBtn);
    gtk_widget_set_no_show_all(this->drawModeBadgeBtn, TRUE);
    gtk_widget_hide(this->drawModeBadgeBtn);
    gtk_overlay_add_overlay(overlay, this->drawModeBadgeBtn);

    // Fallback floating "退出专注" button for Focus Mode when top pill is hidden (e.g., dock puck mode)
    this->floatingExitFocusBtn = gtk_button_new_with_label("退出专注");
    gtk_widget_set_name(this->floatingExitFocusBtn, "floatingExitFocusBtn");
    gtk_button_set_relief(GTK_BUTTON(this->floatingExitFocusBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(this->floatingExitFocusBtn, FALSE);
    gtk_widget_set_tooltip_text(this->floatingExitFocusBtn, "退出专注模式 (Esc)");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->floatingExitFocusBtn), "floating-exit-focus-btn");
    gtk_widget_set_halign(this->floatingExitFocusBtn, GTK_ALIGN_END);
    gtk_widget_set_valign(this->floatingExitFocusBtn, GTK_ALIGN_START);
    gtk_widget_set_margin_top(this->floatingExitFocusBtn, StudioDpi::dp(16.0, this->window));
    gtk_widget_set_margin_end(this->floatingExitFocusBtn, StudioDpi::dp(20.0, this->window));
    g_signal_connect(this->floatingExitFocusBtn, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer selfPtr) {
                         static_cast<MainWindow*>(selfPtr)->setFocusMode(false);
                     }),
                     this);
    gtk_widget_set_no_show_all(this->floatingExitFocusBtn, TRUE);
    gtk_widget_hide(this->floatingExitFocusBtn);
    gtk_overlay_add_overlay(overlay, this->floatingExitFocusBtn);

    // Reparent legacy bottom searchBar into a top-right floating search card right below the Search icon
    initFloatingSearchCard(overlay);

    // Academic translation popover card (follows selection or pins to right edge)
    this->translatePopover = std::make_unique<AcademicTranslatePopover>(this, overlay, this->control);
    this->translatePopover->setOnNoteSaved([this]() { refreshAnnotationsSidebar(); });

    // Pass-through 600ms target pulse highlight layer for links, search hits & annotations
    initTargetPulseOverlay(overlay);

    // Native borderless in-window modal sheet (sits below theme reveal overlay)
    initModalSheetOverlay(overlay);

    // Topmost pass-through circular theme reveal canvas (hidden when idle)
    this->themeRevealArea = gtk_drawing_area_new();
    gtk_widget_set_name(this->themeRevealArea, "themeRevealArea");
    gtk_widget_set_halign(this->themeRevealArea, GTK_ALIGN_FILL);
    gtk_widget_set_valign(this->themeRevealArea, GTK_ALIGN_FILL);
    gtk_widget_set_hexpand(this->themeRevealArea, TRUE);
    gtk_widget_set_vexpand(this->themeRevealArea, TRUE);
    gtk_widget_set_can_focus(this->themeRevealArea, FALSE);
    g_signal_connect(this->themeRevealArea, "draw", G_CALLBACK(onThemeRevealDraw), this);
    gtk_widget_hide(this->themeRevealArea);
    gtk_overlay_add_overlay(overlay, this->themeRevealArea);
    gtk_overlay_set_overlay_pass_through(overlay, this->themeRevealArea, TRUE);
}

void MainWindow::initFloatingSearchCard(GtkOverlay* overlay) {
    GtkWidget* searchBar = get("searchBar");
    if (!overlay || !searchBar) {
        return;
    }
    this->searchBarWidget = searchBar;

    GtkWidget* entry = get("searchTextField");
    GtkWidget* stateLbl = get("lbSearchState");
    GtkWidget* btPrev = get("btSearchBack");
    GtkWidget* btNext = get("btSearchForward");
    GtkWidget* btClose = get("buttonCloseSearch");

    // Helper to detach existing Glade widgets safely without destroying them
    auto detachKeepRef = [](GtkWidget* w) {
        if (!w) {
            return;
        }
        g_object_ref(w);
        if (GtkWidget* p = gtk_widget_get_parent(w)) {
            gtk_container_remove(GTK_CONTAINER(p), w);
        }
    };

    detachKeepRef(searchBar);
    detachKeepRef(entry);
    detachKeepRef(stateLbl);
    detachKeepRef(btPrev);
    detachKeepRef(btNext);
    detachKeepRef(btClose);

    // Clear old bottom toolbar/separator chrome inside searchBar
    GList* oldChildren = gtk_container_get_children(GTK_CONTAINER(searchBar));
    for (GList* it = oldChildren; it != nullptr; it = it->next) {
        gtk_container_remove(GTK_CONTAINER(searchBar), GTK_WIDGET(it->data));
    }
    g_list_free(oldChildren);

    gtk_orientable_set_orientation(GTK_ORIENTABLE(searchBar), GTK_ORIENTATION_VERTICAL);
    gtk_box_set_spacing(GTK_BOX(searchBar), 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(searchBar), "floating-search-card");

    GtkWidget* topRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    if (entry) {
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "全文查找 PDF 正文或笔记…");
        gtk_widget_set_size_request(entry, 220, -1);
        gtk_box_pack_start(GTK_BOX(topRow), entry, TRUE, TRUE, 0);
        g_object_unref(entry);
    }
    if (stateLbl) {
        gtk_label_set_text(GTK_LABEL(stateLbl), "");
        gtk_widget_set_valign(stateLbl, GTK_ALIGN_CENTER);
        gtk_style_context_add_class(gtk_widget_get_style_context(stateLbl), "floating-search-state");
        gtk_box_pack_start(GTK_BOX(topRow), stateLbl, FALSE, FALSE, 2);
        g_object_unref(stateLbl);
    }
    GtkWidget* ocrHintBtn = gtk_button_new_with_label("⛶ 框选 OCR");
    gtk_button_set_relief(GTK_BUTTON(ocrHintBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(ocrHintBtn, FALSE);
    gtk_widget_set_valign(ocrHintBtn, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(ocrHintBtn, "当前扫描 PDF 无文字层，点击框选区域提取文字 (Ctrl+Shift+O)");
    gtk_style_context_add_class(gtk_widget_get_style_context(ocrHintBtn), "search-ocr-hint-btn");
    gtk_widget_set_no_show_all(ocrHintBtn, TRUE);
    gtk_widget_hide(ocrHintBtn);
    gtk_box_pack_start(GTK_BOX(topRow), ocrHintBtn, FALSE, FALSE, 0);
    GtkWidget* caseBtn = gtk_toggle_button_new_with_label("Aa");
    gtk_button_set_relief(GTK_BUTTON(caseBtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(caseBtn, FALSE);
    gtk_widget_set_tooltip_text(caseBtn, "区分大小写");
    gtk_style_context_add_class(gtk_widget_get_style_context(caseBtn), "floating-search-case-btn");
    gtk_box_pack_start(GTK_BOX(topRow), caseBtn, FALSE, FALSE, 0);

    if (btPrev) {
        gtk_button_set_relief(GTK_BUTTON(btPrev), GTK_RELIEF_NONE);
        gtk_widget_set_tooltip_text(btPrev, "上一处匹配 (Shift+Enter)");
        gtk_style_context_add_class(gtk_widget_get_style_context(btPrev), "floating-search-btn");
        gtk_box_pack_start(GTK_BOX(topRow), btPrev, FALSE, FALSE, 0);
        g_object_unref(btPrev);
    }
    if (btNext) {
        gtk_button_set_relief(GTK_BUTTON(btNext), GTK_RELIEF_NONE);
        gtk_widget_set_tooltip_text(btNext, "下一处匹配 (Enter)");
        gtk_style_context_add_class(gtk_widget_get_style_context(btNext), "floating-search-btn");
        gtk_box_pack_start(GTK_BOX(topRow), btNext, FALSE, FALSE, 0);
        g_object_unref(btNext);
    }
    if (btClose) {
        gtk_button_set_relief(GTK_BUTTON(btClose), GTK_RELIEF_NONE);
        gtk_widget_set_tooltip_text(btClose, "关闭查找 (Esc)");
        gtk_style_context_add_class(gtk_widget_get_style_context(btClose), "floating-search-btn");
        gtk_box_pack_start(GTK_BOX(topRow), btClose, FALSE, FALSE, 0);
        g_object_unref(btClose);
    }
    gtk_box_pack_start(GTK_BOX(searchBar), topRow, FALSE, FALSE, 0);

    GtkWidget* resultsRevealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(resultsRevealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
    gtk_revealer_set_transition_duration(GTK_REVEALER(resultsRevealer), 150);
    gtk_revealer_set_reveal_child(GTK_REVEALER(resultsRevealer), FALSE);

    GtkWidget* resultsScroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(resultsScroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(resultsScroll), 340);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(resultsScroll), TRUE);
    gtk_widget_set_size_request(resultsScroll, 380, -1);

    GtkWidget* resultsList = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(resultsList), "floating-search-results");
    gtk_container_add(GTK_CONTAINER(resultsScroll), resultsList);
    gtk_container_add(GTK_CONTAINER(resultsRevealer), resultsScroll);
    gtk_box_pack_start(GTK_BOX(searchBar), resultsRevealer, FALSE, FALSE, 0);

    g_object_set_data(G_OBJECT(searchBar), "search-case-btn", caseBtn);
    g_object_set_data(G_OBJECT(searchBar), "search-ocr-hint-btn", ocrHintBtn);
    g_object_set_data(G_OBJECT(searchBar), "search-results-revealer", resultsRevealer);
    g_object_set_data(G_OBJECT(searchBar), "search-results-list", resultsList);

    this->searchBarRevealer = gtk_revealer_new();
    gtk_widget_set_name(this->searchBarRevealer, "searchBarRevealer");
    // Use CROSSFADE so rounded corners and ambient shadow stay intact (no SLIDE_DOWN guillotine clipping)
    gtk_revealer_set_transition_type(GTK_REVEALER(this->searchBarRevealer), GTK_REVEALER_TRANSITION_TYPE_CROSSFADE);
    gtk_revealer_set_transition_duration(GTK_REVEALER(this->searchBarRevealer), 130);
    gtk_revealer_set_reveal_child(GTK_REVEALER(this->searchBarRevealer), FALSE);
    gtk_widget_set_halign(this->searchBarRevealer, GTK_ALIGN_END);
    gtk_widget_set_valign(this->searchBarRevealer, GTK_ALIGN_START);
    gtk_widget_set_margin_end(this->searchBarRevealer, 20);
    gtk_widget_set_margin_top(this->searchBarRevealer, 74);

    gtk_widget_show_all(searchBar);
    gtk_container_add(GTK_CONTAINER(this->searchBarRevealer), searchBar);
    gtk_widget_set_no_show_all(this->searchBarRevealer, TRUE);
    gtk_widget_hide(this->searchBarRevealer);
    g_signal_connect(this->searchBarRevealer, "notify::child-revealed",
                     G_CALLBACK(+[](GObject* obj, GParamSpec*, gpointer) {
                         auto* r = GTK_REVEALER(obj);
                         if (!gtk_revealer_get_reveal_child(r) && !gtk_revealer_get_child_revealed(r)) {
                             gtk_widget_hide(GTK_WIDGET(r));
                         }
                     }),
                     nullptr);
    gtk_overlay_add_overlay(overlay, this->searchBarRevealer);
    g_object_unref(searchBar);
}

void MainWindow::updateSearchCardOffset() {
    if (!this->searchBarRevealer) {
        return;
    }
    int top = StudioDpi::dp(16.0, this->window);
    if (!this->focusMode) {
        top = StudioDpi::dp(74.0, this->window);
        if (this->appMenubarRevealer && gtk_revealer_get_reveal_child(GTK_REVEALER(this->appMenubarRevealer))) {
            const int mh = gtk_widget_get_allocated_height(this->appMenubarRevealer);
            top += (mh > 10 ? mh : StudioDpi::dp(42.0, this->window));
        }
    }
    if (isTopPillVisible()) {
        int pillClear = top + StudioDpi::dp(62.0, this->window);
        if (this->topPillContainer && this->mainOverlayWidget && gtk_widget_get_mapped(this->topPillContainer)) {
            int ax = 0, ay = 0;
            const int ah = gtk_widget_get_allocated_height(this->topPillContainer);
            if (ah > 10 && gtk_widget_translate_coordinates(this->topPillContainer,
                                                            GTK_WIDGET(this->mainOverlayWidget), 0, ah, &ax, &ay)) {
                pillClear = ay + StudioDpi::dp(8.0, this->window);
            }
        }
        top = std::max(top, pillClear);
    }
    gtk_widget_set_margin_top(this->searchBarRevealer, top);

    if (this->drawModeBadgeBtn) {
        int badgeTop = this->focusMode ? StudioDpi::dp(112.0, this->window) : StudioDpi::dp(176.0, this->window);
        if (!this->focusMode && this->appMenubarRevealer &&
            gtk_revealer_get_reveal_child(GTK_REVEALER(this->appMenubarRevealer))) {
            const int mh = gtk_widget_get_allocated_height(this->appMenubarRevealer);
            badgeTop += (mh > 10 ? mh : StudioDpi::dp(42.0, this->window));
        }
        GtkWidget* anchor = isTopPillVisible() ? this->topPillContainer : this->headerBarOverlay;
        if (anchor && this->mainOverlayWidget && gtk_widget_get_mapped(anchor)) {
            int ax = 0;
            int ay = 0;
            const int ah = gtk_widget_get_allocated_height(anchor);
            if (gtk_widget_translate_coordinates(anchor, GTK_WIDGET(this->mainOverlayWidget), 0, ah, &ax, &ay)) {
                badgeTop = std::max(StudioDpi::dp(16.0, this->window), ay + StudioDpi::dp(10.0, this->window));
            }
        }
        gtk_widget_set_margin_top(this->drawModeBadgeBtn, badgeTop);
    }
}

void MainWindow::refreshHeaderDocTitleLabel() {
    if (!this->lbHeaderDocTitle) {
        return;
    }
    std::string disp = this->currentRawDocTitle;
    if (this->headerCompactTier >= 1) {
        const size_t dot = disp.rfind('.');
        if (dot != std::string::npos && dot > 0) {
            std::string ext = disp.substr(dot);
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext == ".pdf" || ext == ".xopp" || ext == ".xoj") {
                disp.erase(dot);
            }
        }
    }
    gtk_label_set_text(GTK_LABEL(this->lbHeaderDocTitle), disp.c_str());
}

void MainWindow::updateHeaderTitle(const std::string& docTitle, bool modified, bool hasDiskPath) {
    const bool justSaved = (this->docModified && !modified && hasDiskPath);
    this->docModified = modified;
    this->docHasDiskPath = hasDiskPath;
    this->currentRawDocTitle = docTitle;
    std::string ext = ".pdf";
    const size_t dotPos = docTitle.rfind('.');
    if (dotPos != std::string::npos) {
        ext = docTitle.substr(dotPos);
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
    }
    this->docFileExt = hasDiskPath ? ext : "";

    refreshHeaderDocTitleLabel();
    if (this->docTabCard && this->control && this->control->getDocument()) {
        Document* doc = this->control->getDocument();
        doc->lock_shared();
        const fs::path& refPath = doc->getFilepath().empty() ? doc->getPdfFilepath() : doc->getFilepath();
        std::u8string tipU8 = refPath.empty() ? std::u8string{} : refPath.u8string();
        doc->unlock_shared();
        this->currentDocTooltip = tipU8.empty() ? docTitle : std::string(char_cast(tipU8));
        gtk_widget_set_tooltip_text(this->docTabCard, this->currentDocTooltip.c_str());
    }
    if (this->btnHeaderSave) {
        std::string saveTip;
        if (modified) {
            saveTip = "有未保存的更改，点击保存 (Ctrl+S)";
        } else if (hasDiskPath) {
            saveTip = "已保存：" + this->currentDocTooltip;
        } else {
            saveTip = "新笔记（尚未落盘保存，按 Ctrl+S 保存）";
        }
        gtk_widget_set_tooltip_text(this->btnHeaderSave, saveTip.c_str());
    }
    if (this->docTabIconArea) {
        gtk_widget_queue_draw(this->docTabIconArea);
    }
    if (this->saveStatusIconArea) {
        gtk_widget_queue_draw(this->saveStatusIconArea);
    }
    if (this->floatingHud) {
        this->floatingHud->notifySaveState(!modified, hasDiskPath, justSaved);
    }
    refreshUndoRedoGlyphs();
}

bool MainWindow::isReduceMotionEnabled() const {
    return this->control && this->control->getSettings() && this->control->getSettings()->isReduceMotionEnabled();
}

void MainWindow::updateFloatingExitFocusVisibility() {
    if (!this->floatingExitFocusBtn) {
        return;
    }
    const bool topPillShowingExit = isTopPillVisible();
    const bool dockShowingExit =
            this->studioDockMode && this->floatingToolbox && !this->floatingToolbox->isCollapsed();
    const bool showFallback = this->focusMode && (isReaderMode() || (!topPillShowingExit && !dockShowingExit));
    gtk_widget_set_visible(this->floatingExitFocusBtn, showFallback);
}

void MainWindow::applyHeaderCompactForWindowWidth(int winWidth) {
    const double s = StudioDpi::getUiDpiScale(this->window);
    const int tier = (winWidth < static_cast<int>(std::lround(860.0 * s)))
                             ? 2
                             : ((winWidth < static_cast<int>(std::lround(1160.0 * s))) ? 1 : 0);
    const int prevTier = this->headerCompactTier;
    if (tier == prevTier) {
        return;
    }
    this->headerCompactTier = tier;
    const bool hideAux = (tier >= 1);
    const bool ultraCompact = (tier >= 2);
    applyHeaderModeSegLayoutForTier(tier);
    refreshHeaderDocTitleLabel();
    if (this->btnHeaderMode) {
        gtk_widget_set_visible(this->btnHeaderMode, FALSE);
    }
    if (this->btnHeaderTranslate) {
        gtk_widget_set_visible(this->btnHeaderTranslate, FALSE);
    }
    if (this->btnHeaderSettings) {
        gtk_widget_set_visible(this->btnHeaderSettings, TRUE);
    }
    if (this->btnHeaderTheme) {
        gtk_widget_set_visible(this->btnHeaderTheme, FALSE);
    }
    if (this->undoIconArea) {
        if (GtkWidget* btn = gtk_widget_get_parent(this->undoIconArea)) {
            gtk_widget_set_visible(btn, !hideAux);
        }
    }
    if (this->redoIconArea) {
        if (GtkWidget* btn = gtk_widget_get_parent(this->redoIconArea)) {
            gtk_widget_set_visible(btn, !hideAux);
        }
    }
    if (this->btnNewWindowPlus) {
        gtk_widget_set_visible(this->btnNewWindowPlus, !ultraCompact);
    }
    if (this->focusToggleIconArea) {
        if (GtkWidget* btn = gtk_widget_get_parent(this->focusToggleIconArea)) {
            gtk_widget_set_visible(btn, !ultraCompact);
        }
    }
    if (this->headerBarOverlay) {
        GtkStyleContext* ctx = gtk_widget_get_style_context(this->headerBarOverlay);
        if (ultraCompact) {
            gtk_style_context_add_class(ctx, "header-ultra-compact");
        } else {
            gtk_style_context_remove_class(ctx, "header-ultra-compact");
        }
    }
    if (this->lbHeaderDocTitle) {
        gtk_label_set_width_chars(GTK_LABEL(this->lbHeaderDocTitle), ultraCompact ? 4 : 7);
        gtk_label_set_max_width_chars(GTK_LABEL(this->lbHeaderDocTitle),
                                        ultraCompact ? 14 : (hideAux ? 24 : 28));
        gtk_widget_set_size_request(this->lbHeaderDocTitle,
                                    StudioDpi::dp(ultraCompact ? 46.0 : 88.0, this->window), -1);
    }
    const int leftBtnSz = ultraCompact ? 36 : 46;
    if (this->brandIconArea) {
        if (GtkWidget* btn = gtk_widget_get_parent(this->brandIconArea)) {
            gtk_widget_set_size_request(btn, leftBtnSz, leftBtnSz);
        }
    }
    if (this->sidebarToggleIconArea) {
        if (GtkWidget* btn = gtk_widget_get_parent(this->sidebarToggleIconArea)) {
            gtk_widget_set_size_request(btn, leftBtnSz, leftBtnSz);
        }
    }
    if (this->btnHeaderSave) {
        gtk_widget_set_size_request(this->btnHeaderSave, leftBtnSz, leftBtnSz);
    }
    const int ctrlW = StudioDpi::dp(ultraCompact ? 32.0 : 43.0, this->window);
    const int ctrlH = StudioDpi::dp(43.0, this->window);
    if (this->winMinBtn) gtk_widget_set_size_request(this->winMinBtn, ctrlW, ctrlH);
    if (this->winMaxBtn) gtk_widget_set_size_request(this->winMaxBtn, ctrlW, ctrlH);
    if (this->winCloseBtn) gtk_widget_set_size_request(this->winCloseBtn, ctrlW, ctrlH);
    if (this->headerRightControls) {
        gtk_widget_queue_resize(this->headerRightControls);
    }
    if (this->headerBarOverlay) {
        gtk_widget_queue_resize(this->headerBarOverlay);
    }
    // Defer auto-collapse so GtkPaned is never mutated synchronously mid-size-allocate
    if (prevTier >= 0 && prevTier < 2 && tier == 2 && this->sidebarVisible) {
        const int estCanvasW = winWidth - this->sidebarSavedWidth;
        if (estCanvasW < static_cast<int>(std::lround(540.0 * s))) {
            g_idle_add(
                    +[](gpointer ptr) -> gboolean {
                        auto* self = static_cast<MainWindow*>(ptr);
                        if (self && !self->isDestroying && self->headerCompactTier >= 2 && self->sidebarVisible) {
                            self->setSidebarVisible(false);
                        }
                        return G_SOURCE_REMOVE;
                    },
                    this);
        }
    }
}

void MainWindow::setFocusMode(bool enabled) {
    if (this->focusMode == enabled) {
        return;
    }
    this->focusMode = enabled;
    Settings* settings = control->getSettings();
    const bool reduce = isReduceMotionEnabled();

    if (this->headerBarRevealer) {
        gtk_revealer_set_transition_duration(GTK_REVEALER(this->headerBarRevealer), reduce ? 0 : 180);
    }
    if (this->pillExitFocusRevealer) {
        gtk_revealer_set_transition_duration(GTK_REVEALER(this->pillExitFocusRevealer), reduce ? 0 : 180);
    }

    if (enabled) {
        this->preFocusSidebarVisible = this->sidebarVisible;
        this->preFocusMenubarVisible = settings->isMenubarVisible();

        // Precompute post-collapse canvas width and lock top pill scale tier once to prevent double reflow
        if (this->window) {
            const int winW = gtk_widget_get_allocated_width(this->window);
            if (winW > 200) {
                const int wCompact = StudioDpi::dp(680.0, this->window);
                const int wMedium = StudioDpi::dp(893.0, this->window);
                const PillScaleTier targetTier =
                        (winW < wCompact) ? PillScaleTier::Compact :
                        ((winW < wMedium) ? PillScaleTier::Medium : PillScaleTier::Large);
                if (targetTier != this->pillScaleTier) {
                    this->pillScaleTier = targetTier;
                    applyTopPillScaleTier(targetTier);
                }
            }
        }

        if (this->headerBarRevealer) {
            gtk_revealer_set_reveal_child(GTK_REVEALER(this->headerBarRevealer), FALSE);
        } else if (this->headerBarOverlay) {
            gtk_widget_hide(this->headerBarOverlay);
        }
        control->setShowMenubar(false);
        setSidebarVisible(false);
        if (this->floatingHud) {
            this->floatingHud->setSuppressed(true);
        }
        if (this->pillExitFocusRevealer) {
            gtk_revealer_set_reveal_child(GTK_REVEALER(this->pillExitFocusRevealer), TRUE);
        } else if (this->pillExitFocusBox) {
            gtk_widget_show_all(this->pillExitFocusBox);
        }
    } else {
        if (this->pillExitFocusRevealer) {
            gtk_revealer_set_reveal_child(GTK_REVEALER(this->pillExitFocusRevealer), FALSE);
        } else if (this->pillExitFocusBox) {
            gtk_widget_hide(this->pillExitFocusBox);
        }
        if (this->headerBarRevealer) {
            gtk_revealer_set_reveal_child(GTK_REVEALER(this->headerBarRevealer), TRUE);
        } else if (this->headerBarOverlay) {
            gtk_widget_show(this->headerBarOverlay);
        }
        control->setShowMenubar(this->preFocusMenubarVisible);
        setSidebarVisible(this->preFocusSidebarVisible);
        if (this->floatingHud) {
            this->floatingHud->setSuppressed(false);
        }
    }
    if (this->floatingToolbox) {
        this->floatingToolbox->setFocusMode(enabled);
    }
    updateFloatingExitFocusVisibility();
    updateSearchCardOffset();
    updateTrueFullscreenState();
    if (this->xournal) {
        this->xournal->layoutPages();
    }
}

void MainWindow::toggleFocusMode() { setFocusMode(!this->focusMode); }

void MainWindow::toggleStudioMode() {
    this->studioDockMode = !this->studioDockMode;

    // If entering dock mode and floating toolbars are empty, auto-switch to Modern Studio preset
    if (this->studioDockMode) {
        bool floatHasItems = false;
        for (int idx = TBFloatFirst; idx <= TBFloatLast; idx++) {
            if (gtk_toolbar_get_n_items(GTK_TOOLBAR(this->toolbarWidgets[idx].get())) > 0) {
                floatHasItems = true;
                break;
            }
        }
        if (!floatHasItems) {
            toolbarSelected("Modern Studio");
        }
    }

    updateTopPillVisibility();

    if (this->floatingToolbox) {
        this->floatingToolbox->setPinnedDockMode(this->studioDockMode);
        this->floatingToolbox->setFocusMode(this->focusMode);
    }
    updateFloatingExitFocusVisibility();
    if (this->floatingHud) {
        this->floatingHud->setModeIsDock(this->studioDockMode);
    }
    if (this->modeToggleIconArea) {
        gtk_widget_queue_draw(this->modeToggleIconArea);
    }
    if (this->xournal) {
        this->xournal->layoutPages();
    }
}

void MainWindow::stopThemeRevealAnimation() {
    if (this->themeRevealTickId != 0) {
        if (this->themeRevealArea && GTK_IS_WIDGET(this->themeRevealArea) &&
            !gtk_widget_in_destruction(this->themeRevealArea)) {
            gtk_widget_remove_tick_callback(this->themeRevealArea, this->themeRevealTickId);
        }
        this->themeRevealTickId = 0;
    }
    if (this->themeSnapshotSurface) {
        cairo_surface_destroy(this->themeSnapshotSurface);
        this->themeSnapshotSurface = nullptr;
    }
    if (this->themeRevealArea && GTK_IS_WIDGET(this->themeRevealArea)) {
        gtk_widget_hide(this->themeRevealArea);
    }
    this->themeRevealProgress = 1.0;
}

gboolean MainWindow::onThemeRevealTick(GtkWidget* widget, GdkFrameClock*, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    const gint64 elapsed = g_get_monotonic_time() - self->themeRevealStartUs;
    const double t =
            std::clamp(static_cast<double>(elapsed) / static_cast<double>(self->themeRevealDurationUs), 0.0, 1.0);
    self->themeRevealProgress = t;
    gtk_widget_queue_draw(widget);

    if (t >= 1.0) {
        self->themeRevealTickId = 0;
        if (self->themeSnapshotSurface) {
            cairo_surface_destroy(self->themeSnapshotSurface);
            self->themeSnapshotSurface = nullptr;
        }
        gtk_widget_hide(widget);
        if (self->mainOverlayWidget) {
            gtk_widget_queue_draw(GTK_WIDGET(self->mainOverlayWidget));
        }
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean MainWindow::onThemeRevealDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    if (!self || !self->themeSnapshotSurface || self->themeRevealProgress >= 1.0) {
        return FALSE;
    }
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);
    if (w <= 0 || h <= 0) {
        return FALSE;
    }

    const double t = std::clamp(self->themeRevealProgress, 0.0, 1.0);
    const double inv = 1.0 - t;
    // Crisp 460ms quartic ease-out expanding circle wave
    const double ease = 1.0 - inv * inv * inv * inv;
    const double currRadius = std::max(0.0, self->themeRevealMaxRadius * ease);

    // Clip outside the expanding circle to reveal the live new theme inside
    cairo_save(cr);
    cairo_rectangle(cr, 0.0, 0.0, w, h);
    if (currRadius > 0.5) {
        cairo_new_sub_path(cr);
        cairo_arc(cr, self->themeRevealOriginX, self->themeRevealOriginY, currRadius, 0.0, 2.0 * M_PI);
    }
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_clip(cr);
    cairo_set_source_surface(cr, self->themeSnapshotSurface, 0.0, 0.0);
    cairo_paint(cr);
    cairo_restore(cr);

    // Luminous fading wavefront rim riding the expanding circular reveal
    if (currRadius > 1.0 && inv > 0.02) {
        cairo_save(cr);
        cairo_arc(cr, self->themeRevealOriginX, self->themeRevealOriginY, currRadius, 0.0, 2.0 * M_PI);
        if (self->themeRevealToDark) {
            cairo_set_source_rgba(cr, 0.478, 0.655, 1.0, 0.40 * inv);
        } else {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.40 * inv);
        }
        cairo_set_line_width(cr, std::max(1.0, 2.2 * inv));
        cairo_stroke(cr);
        cairo_restore(cr);
    }
    return TRUE;
}

void MainWindow::stopThemeGlyphAnimation() {
    if (this->themeGlyphTickId != 0) {
        if (this->themeToggleIconArea && GTK_IS_WIDGET(this->themeToggleIconArea) &&
            !gtk_widget_in_destruction(this->themeToggleIconArea)) {
            gtk_widget_remove_tick_callback(this->themeToggleIconArea, this->themeGlyphTickId);
        }
        this->themeGlyphTickId = 0;
    }
    this->themeGlyphScale = 1.0;
    this->themeGlyphExtraRot = 0.0;
}

void MainWindow::startThemeGlyphAnimation(bool toDark) {
    if (!this->themeToggleIconArea) {
        return;
    }
    const double target = toDark ? 1.0 : 0.0;
    if (std::abs(this->themeGlyphTarget - target) < 0.01 && this->themeGlyphTickId != 0) {
        return;
    }
    stopThemeGlyphAnimation();
    this->themeGlyphFrom = this->themeGlyphProgress;
    this->themeGlyphTarget = target;
    this->themeGlyphStartUs = g_get_monotonic_time();
    this->themeGlyphTickId =
            gtk_widget_add_tick_callback(this->themeToggleIconArea, onThemeGlyphTick, this, nullptr);
}

gboolean MainWindow::onThemeGlyphTick(GtkWidget* widget, GdkFrameClock* clk, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    const gint64 elapsed = StudioSpring::frameTimeUs(clk) - self->themeGlyphStartUs;
    const double sec = std::max(0.0, static_cast<double>(elapsed) / 1000000.0);
    const double t = std::clamp(sec / 0.34, 0.0, 1.0);
    const double inv = 1.0 - t;
    const double ease = 1.0 - inv * inv * inv;
    // Keep morph [0,1] monotonic; add crisp Pop scale dip->bloom and 16deg spring tilt settle
    self->themeGlyphProgress = self->themeGlyphFrom + (self->themeGlyphTarget - self->themeGlyphFrom) * ease;
    if (sec < 0.075) {
        const double dipT = sec / 0.075;
        self->themeGlyphScale = 1.0 - 0.12 * std::sin(dipT * M_PI * 0.5);
    } else {
        const double pop = StudioSpring::sample(sec - 0.075, StudioSpring::Pop);
        self->themeGlyphScale = 0.88 + 0.12 * pop;
    }
    const double dir = (self->themeGlyphTarget >= self->themeGlyphFrom) ? 1.0 : -1.0;
    self->themeGlyphExtraRot = dir * (1.0 - StudioSpring::sample(sec, StudioSpring::Pop)) * (16.0 * M_PI / 180.0);
    gtk_widget_queue_draw(widget);
    if (t >= 1.0) {
        self->themeGlyphProgress = self->themeGlyphTarget;
        self->themeGlyphScale = 1.0;
        self->themeGlyphExtraRot = 0.0;
        self->themeGlyphTickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void MainWindow::stopToolToastAnimation() {
    if (this->toolToastTickId != 0) {
        if (this->toolToastWidget && GTK_IS_WIDGET(this->toolToastWidget) &&
            !gtk_widget_in_destruction(this->toolToastWidget)) {
            gtk_widget_remove_tick_callback(this->toolToastWidget, this->toolToastTickId);
        }
        this->toolToastTickId = 0;
    }
}

gboolean MainWindow::onToolToastDotDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);
    const double cx = w * 0.5;
    const double cy = h * 0.5;
    if (!self) {
        return FALSE;
    }
    const double dScale = std::clamp(self->toolToastDotScale.x, 0.80, 1.24);
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_scale(cr, dScale, dScale);
    cairo_translate(cr, -cx, -cy);
    if (self->toolToastIsEraser) {
        cairo_arc(cr, cx, cy, 7.2, 0.0, 2.0 * M_PI);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.25);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, self->darkMode ? 0.88 : 0.20, self->darkMode ? 0.91 : 0.25, self->darkMode ? 0.95 : 0.34);
        cairo_set_line_width(cr, 2.1);
        cairo_stroke(cr);
    } else {
        const bool flatHl =
                self->control && self->control->getToolHandler() &&
                self->control->getToolHandler()->getToolType() == TOOL_HIGHLIGHTER &&
                (!self->control->getSettings() || self->control->getSettings()->isHighlighterFlatCap());
        if (flatHl) {
            cairo_rectangle(cr, cx - 3.6, cy - 7.2, 7.2, 14.4);
        } else {
            cairo_arc(cr, cx, cy, 7.2, 0.0, 2.0 * M_PI);
        }
        cairo_set_source_rgb(cr, self->toolToastColor.red / 255.0, self->toolToastColor.green / 255.0,
                             self->toolToastColor.blue / 255.0);
        cairo_fill(cr);
    }
    cairo_restore(cr);
    return FALSE;
}

gboolean MainWindow::onToolToastTick(GtkWidget* widget, GdkFrameClock* clk, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    const gint64 nowUs = StudioSpring::frameTimeUs(clk);
    const double dt = StudioSpring::computeDt(self->toolToastLastUs, clk);
    const gint64 elapsedUs = nowUs - self->toolToastStartUs;
    const double ms = static_cast<double>(elapsedUs) / 1000.0;
    const double sec = std::max(0.0, ms / 1000.0);
    // 0..110ms fade in + Float spring drop-in, 110..580ms hold, 580..760ms monotonic fade out
    double opacity = 1.0;
    if (ms < 110.0) {
        const double t = std::clamp(ms / 110.0, 0.0, 1.0);
        opacity = 1.0 - (1.0 - t) * (1.0 - t);
    } else if (ms > 580.0) {
        const double t = std::clamp((ms - 580.0) / 180.0, 0.0, 1.0);
        opacity = 1.0 - t * t;
    }
    gtk_widget_set_opacity(widget, opacity);

    if (!self->isReduceMotionEnabled()) {
        if (ms < 250.0) {
            const double p = StudioSpring::sample(sec, StudioSpring::Float);
            const int dropPx = static_cast<int>(std::lround((1.0 - p) * StudioDpi::dp(5.0, self->window)));
            const int nextTop = std::max(0, self->toolToastBaseMarginTop - dropPx);
            if (nextTop != self->toolToastLastMarginTop) {
                self->toolToastLastMarginTop = nextTop;
                gtk_widget_set_margin_top(widget, nextTop);
            }
        } else if (self->toolToastLastMarginTop != self->toolToastBaseMarginTop) {
            self->toolToastLastMarginTop = self->toolToastBaseMarginTop;
            gtk_widget_set_margin_top(widget, self->toolToastBaseMarginTop);
        }
        if (dt > 0.0) {
            self->toolToastDotScale.step(dt, StudioSpring::Pop);
            if (self->toolToastDotScale.settled(0.002, 0.03)) {
                self->toolToastDotScale.snap(1.0);
            } else if (self->toolToastDot) {
                gtk_widget_queue_draw(self->toolToastDot);
            }
        }
    }

    if (ms >= 850.0) {
        self->toolToastTickId = 0;
        self->toolToastDotScale.snap(1.0);
        gtk_widget_set_opacity(widget, 0.0);
        gtk_widget_hide(widget);
        if (self->mainOverlayWidget) {
            gtk_widget_queue_draw(GTK_WIDGET(self->mainOverlayWidget));
        }
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void MainWindow::showQuickToolToast(const std::string& label, Color accentColor, bool isEraser) {
    if (!this->toolToastWidget || !this->toolToastLabel || !this->window || !gtk_widget_get_realized(this->window)) {
        return;
    }
    this->toolToastColor = accentColor;
    this->toolToastIsEraser = isEraser;
    gtk_label_set_text(GTK_LABEL(this->toolToastLabel), label.c_str());
    if (this->toolToastDot) {
        gtk_widget_queue_draw(this->toolToastDot);
    }

    // Position dynamically right below whichever top chrome element is currently visible
    int topOffset = this->focusMode ? StudioDpi::dp(112.0, this->window) : StudioDpi::dp(176.0, this->window);
    GtkWidget* anchor = isTopPillVisible() ? this->topPillContainer : this->headerBarOverlay;
    if (anchor && this->mainOverlayWidget && gtk_widget_get_mapped(anchor)) {
        int ax = 0;
        int ay = 0;
        const int ah = gtk_widget_get_allocated_height(anchor);
        if (gtk_widget_translate_coordinates(anchor, GTK_WIDGET(this->mainOverlayWidget), 0, ah, &ax, &ay)) {
            topOffset = std::max(StudioDpi::dp(16.0, this->window), ay + StudioDpi::dp(14.0, this->window));
        }
    }
    if (this->drawModeBadgeBtn && gtk_widget_get_visible(this->drawModeBadgeBtn)) {
        int bx = 0;
        int by = 0;
        const int bh = gtk_widget_get_allocated_height(this->drawModeBadgeBtn);
        if (this->mainOverlayWidget && gtk_widget_get_mapped(this->drawModeBadgeBtn) &&
            gtk_widget_translate_coordinates(this->drawModeBadgeBtn, GTK_WIDGET(this->mainOverlayWidget), 0, bh, &bx,
                                             &by)) {
            topOffset = std::max(topOffset, by + StudioDpi::dp(10.0, this->window));
        } else {
            topOffset += StudioDpi::dp(50.0, this->window);
        }
    }
    this->toolToastBaseMarginTop = topOffset;
    if (isReduceMotionEnabled()) {
        stopToolToastAnimation();
        this->toolToastDotScale.snap(1.0);
        this->toolToastLastMarginTop = topOffset;
        gtk_widget_set_margin_top(this->toolToastWidget, topOffset);
        gtk_widget_set_opacity(this->toolToastWidget, 1.0);
        gtk_widget_show_all(this->toolToastWidget);
        this->toolToastStartUs = g_get_monotonic_time() - 130000;
        this->toolToastLastUs = 0;
        this->toolToastTickId = gtk_widget_add_tick_callback(this->toolToastWidget, onToolToastTick, this, nullptr);
        return;
    }

    const bool alreadyVisible = this->toolToastTickId != 0 && gtk_widget_get_visible(this->toolToastWidget);
    if (alreadyVisible) {
        // Keep current opacity & position on rapid E presses; pop only the color dot (throttled 80ms)
        const gint64 now = g_get_monotonic_time();
        this->toolToastStartUs = now - 250000;
        if (now - this->toolToastPulseLastUs >= 80000) {
            this->toolToastPulseLastUs = now;
            this->toolToastDotScale.retarget(1.0);
            this->toolToastDotScale.impulse(3.2, 7.0);
            if (this->toolToastDot) {
                gtk_widget_queue_draw(this->toolToastDot);
            }
        }
    } else {
        const int initTop = std::max(0, topOffset - StudioDpi::dp(5.0, this->window));
        this->toolToastLastMarginTop = initTop;
        this->toolToastDotScale.snap(0.88);
        this->toolToastDotScale.retarget(1.0);
        this->toolToastDotScale.impulse(2.6, 6.5);
        this->toolToastLastUs = 0;
        this->toolToastPulseLastUs = g_get_monotonic_time();
        gtk_widget_set_margin_top(this->toolToastWidget, initTop);
        gtk_widget_set_opacity(this->toolToastWidget, 0.0);
        gtk_widget_show_all(this->toolToastWidget);
        stopToolToastAnimation();
        this->toolToastStartUs = g_get_monotonic_time();
        this->toolToastTickId = gtk_widget_add_tick_callback(this->toolToastWidget, onToolToastTick, this, nullptr);
    }
}

namespace {
void drawSheetRoundedRect(cairo_t* cr, double x, double y, double w, double h, double r) {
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

bool isDestructiveButtonLabel(const std::string& label) {
    return label.find("不保存") != std::string::npos || label.find("丢弃") != std::string::npos ||
           label.find("Discard") != std::string::npos || label.find("删除") != std::string::npos ||
           label.find("Delete") != std::string::npos;
}

bool isCancelButtonLabel(const std::string& label) {
    return label.find("取消") != std::string::npos || label.find("Cancel") != std::string::npos ||
           label.find("关闭") != std::string::npos || label.find("Select another") != std::string::npos;
}
}  // namespace

void MainWindow::initModalSheetOverlay(GtkOverlay* overlay) {
    // Use visible_window=FALSE so Win32 GTK3 composites the translucent scrim directly over mainOverlay
    // instead of creating an opaque black native child HWND. Input blocking uses gtk_grab_add().
    this->modalScrimEventBox = gtk_event_box_new();
    gtk_widget_set_name(this->modalScrimEventBox, "modalScrimEventBox");
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(this->modalScrimEventBox), FALSE);
    gtk_widget_set_halign(this->modalScrimEventBox, GTK_ALIGN_FILL);
    gtk_widget_set_valign(this->modalScrimEventBox, GTK_ALIGN_FILL);
    gtk_widget_set_hexpand(this->modalScrimEventBox, TRUE);
    gtk_widget_set_vexpand(this->modalScrimEventBox, TRUE);
    gtk_widget_add_events(this->modalScrimEventBox, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                                            GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK |
                                                            GDK_POINTER_MOTION_MASK);
    g_signal_connect(this->modalScrimEventBox, "draw", G_CALLBACK(onModalScrimDraw), this);
    g_signal_connect(this->modalScrimEventBox, "button-press-event", G_CALLBACK(onModalScrimSwallowEvent), this);
    g_signal_connect(this->modalScrimEventBox, "button-release-event", G_CALLBACK(onModalScrimSwallowEvent), this);
    g_signal_connect(this->modalScrimEventBox, "scroll-event", G_CALLBACK(onModalScrimSwallowEvent), this);
    g_signal_connect(this->modalScrimEventBox, "motion-notify-event", G_CALLBACK(onModalScrimSwallowEvent), this);

    this->modalCardBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_name(this->modalCardBox, "modalSheetCard");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->modalCardBox), "modal-sheet-card");
    gtk_widget_set_halign(this->modalCardBox, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(this->modalCardBox, GTK_ALIGN_CENTER);
    g_signal_connect(this->modalCardBox, "draw", G_CALLBACK(onModalCardDraw), this);

    // Outer padding inside modalCardBox leaves room for smooth 10-step Cairo drop shadow (144 DPI scaled)
    GtkWidget* inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(inner, 520, -1);
    gtk_widget_set_margin_start(inner, 62);
    gtk_widget_set_margin_end(inner, 62);
    gtk_widget_set_margin_top(inner, 60);
    gtk_widget_set_margin_bottom(inner, 56);

    this->modalTitleLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->modalTitleLabel), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->modalTitleLabel), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(this->modalTitleLabel), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(this->modalTitleLabel), 32);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->modalTitleLabel), "modal-sheet-title");

    this->modalBodyLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(this->modalBodyLabel), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(this->modalBodyLabel), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(this->modalBodyLabel), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(this->modalBodyLabel), 36);
    gtk_widget_set_margin_top(this->modalBodyLabel, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->modalBodyLabel), "modal-sheet-body");

    this->modalButtonRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_margin_top(this->modalButtonRow, 28);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->modalButtonRow), "modal-sheet-actions");

    gtk_box_pack_start(GTK_BOX(inner), this->modalTitleLabel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(inner), this->modalBodyLabel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(inner), this->modalButtonRow, FALSE, FALSE, 0);

    gtk_container_add(GTK_CONTAINER(this->modalCardBox), inner);
    gtk_container_add(GTK_CONTAINER(this->modalScrimEventBox), this->modalCardBox);

    gtk_widget_show_all(this->modalCardBox);
    gtk_widget_hide(this->modalScrimEventBox);
    gtk_overlay_add_overlay(overlay, this->modalScrimEventBox);
    gtk_overlay_set_overlay_pass_through(overlay, this->modalScrimEventBox, FALSE);
}

void MainWindow::stopModalSheetAnimation() {
    if (this->modalAnimTickId != 0) {
        if (this->modalScrimEventBox && GTK_IS_WIDGET(this->modalScrimEventBox) &&
            !gtk_widget_in_destruction(this->modalScrimEventBox)) {
            gtk_widget_remove_tick_callback(this->modalScrimEventBox, this->modalAnimTickId);
        }
        this->modalAnimTickId = 0;
    }
    if (this->modalGrabbed && this->modalScrimEventBox && GTK_IS_WIDGET(this->modalScrimEventBox)) {
        gtk_grab_remove(this->modalScrimEventBox);
        this->modalGrabbed = false;
    }
}

bool MainWindow::handleCustomSheetRequest(GtkWindow* targetWin, const std::string& markupMain,
                                          const std::string& secondary,
                                          const std::vector<XojMsgBox::Button>& buttons,
                                          xoj::util::move_only_function<void(int)>& callback) {
    if (!g_activeMainWindow || g_activeMainWindow->isDestroying) {
        return false;
    }
    if (targetWin != nullptr && targetWin != GTK_WINDOW(g_activeMainWindow->window)) {
        return false;
    }
    return g_activeMainWindow->showModalSheet(markupMain, secondary, buttons, callback);
}

bool MainWindow::showModalSheet(const std::string& markupMain, const std::string& secondary,
                                const std::vector<XojMsgBox::Button>& buttons,
                                xoj::util::move_only_function<void(int)>& callback) {
    if (!this->modalScrimEventBox || !this->modalCardBox || !this->window || !gtk_widget_get_realized(this->window) ||
        this->modalSheetActive || buttons.empty()) {
        return false;
    }

    gtk_label_set_markup(GTK_LABEL(this->modalTitleLabel), markupMain.c_str());
    if (secondary.empty()) {
        gtk_widget_hide(this->modalBodyLabel);
    } else {
        gtk_label_set_text(GTK_LABEL(this->modalBodyLabel), secondary.c_str());
        gtk_widget_show(this->modalBodyLabel);
    }

    // Clear previous action row widgets
    GList* oldChildren = gtk_container_get_children(GTK_CONTAINER(this->modalButtonRow));
    for (GList* it = oldChildren; it != nullptr; it = it->next) {
        gtk_widget_destroy(GTK_WIDGET(it->data));
    }
    g_list_free(oldChildren);

    this->modalHasCancel = false;
    this->modalHasDefault = false;
    this->modalDefaultBtn = nullptr;

    GtkWidget* rightBtnBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_halign(rightBtnBox, GTK_ALIGN_END);

    std::vector<const XojMsgBox::Button*> destructiveList;
    std::vector<const XojMsgBox::Button*> secondaryList;
    std::vector<const XojMsgBox::Button*> primaryList;

    for (const auto& b: buttons) {
        if (b.role == XojMsgBox::Button::Role::Destructive) {
            destructiveList.push_back(&b);
        } else if (b.role == XojMsgBox::Button::Role::Secondary) {
            secondaryList.push_back(&b);
        } else if (b.role == XojMsgBox::Button::Role::Primary) {
            primaryList.push_back(&b);
        } else if (isDestructiveButtonLabel(b.label)) {
            destructiveList.push_back(&b);
        } else if (isCancelButtonLabel(b.label) || b.response == GTK_RESPONSE_CANCEL ||
                   b.response == GTK_RESPONSE_NO || b.response == GTK_RESPONSE_CLOSE) {
            secondaryList.push_back(&b);
        } else {
            primaryList.push_back(&b);
        }
    }

    // If a single-button dialog or no explicit primary exists, promote the last non-destructive button
    if (primaryList.empty() && !secondaryList.empty() && buttons.size() == 1) {
        primaryList.push_back(secondaryList.back());
        secondaryList.pop_back();
    }

    auto makeSheetButton = [this](const XojMsgBox::Button& b, const char* cssClass) {
        GtkWidget* btn = gtk_button_new_with_label(b.label.c_str());
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(btn, TRUE);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "modal-sheet-btn");
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), cssClass);
        g_object_set_data(G_OBJECT(btn), "modal-response", GINT_TO_POINTER(b.response));
        g_signal_connect(btn, "clicked", G_CALLBACK(onModalButtonClicked), this);
        return btn;
    };

    for (const auto* b: destructiveList) {
        GtkWidget* btn = makeSheetButton(*b, "sheet-btn-destructive");
        gtk_box_pack_start(GTK_BOX(this->modalButtonRow), btn, FALSE, FALSE, 0);
    }

    for (const auto* b: secondaryList) {
        GtkWidget* btn = makeSheetButton(*b, "sheet-btn-secondary");
        gtk_box_pack_start(GTK_BOX(rightBtnBox), btn, FALSE, FALSE, 0);
        if (!this->modalHasCancel) {
            this->modalHasCancel = true;
            this->modalCancelResponse = b->response;
        }
    }

    for (const auto* b: primaryList) {
        GtkWidget* btn = makeSheetButton(*b, "sheet-btn-primary");
        gtk_box_pack_start(GTK_BOX(rightBtnBox), btn, FALSE, FALSE, 0);
        if (!this->modalHasDefault) {
            this->modalHasDefault = true;
            this->modalDefaultResponse = b->response;
            this->modalDefaultBtn = btn;
        }
        if (buttons.size() == 1 && !this->modalHasCancel) {
            this->modalHasCancel = true;
            this->modalCancelResponse = b->response;
        }
    }

    gtk_box_pack_end(GTK_BOX(this->modalButtonRow), rightBtnBox, FALSE, FALSE, 0);
    gtk_widget_show_all(this->modalButtonRow);

    this->modalCallback = std::move(callback);
    this->modalSheetActive = true;

    stopModalSheetAnimation();
    this->modalAnimAlpha = 0.0;
    gtk_widget_set_margin_top(this->modalCardBox, 8);
    gtk_widget_set_margin_bottom(this->modalCardBox, 8);
    if (isReduceMotionEnabled()) {
        this->modalAnimAlpha = 1.0;
        gtk_widget_set_opacity(this->modalCardBox, 1.0);
        gtk_widget_show(this->modalScrimEventBox);
        gtk_grab_add(this->modalScrimEventBox);
        this->modalGrabbed = true;
        if (this->modalDefaultBtn) {
            gtk_widget_grab_focus(this->modalDefaultBtn);
        }
        gtk_widget_queue_draw(this->modalScrimEventBox);
        return true;
    }
    gtk_widget_set_opacity(this->modalCardBox, 0.0);
    const int initOff = StudioDpi::dp(6.0, this->window);
    const int baseM = 8;
    gtk_widget_set_margin_top(this->modalCardBox, std::clamp(baseM + initOff, 0, baseM * 2));
    gtk_widget_set_margin_bottom(this->modalCardBox, std::clamp(baseM - initOff, 0, baseM * 2));
    gtk_widget_show(this->modalScrimEventBox);
    gtk_grab_add(this->modalScrimEventBox);
    this->modalGrabbed = true;
    if (this->modalDefaultBtn) {
        gtk_widget_grab_focus(this->modalDefaultBtn);
    }

    this->modalAnimStartUs = g_get_monotonic_time();
    this->modalAnimTickId =
            gtk_widget_add_tick_callback(this->modalScrimEventBox, onModalSheetTick, this, nullptr);
    return true;
}

void MainWindow::dismissModalSheet(int response) {
    if (!this->modalSheetActive) {
        return;
    }
    this->modalSheetActive = false;
    stopModalSheetAnimation();
    if (this->modalGrabbed && this->modalScrimEventBox) {
        gtk_grab_remove(this->modalScrimEventBox);
        this->modalGrabbed = false;
    }
    if (this->modalScrimEventBox) {
        gtk_widget_hide(this->modalScrimEventBox);
    }
    if (this->mainOverlayWidget) {
        gtk_widget_queue_draw(GTK_WIDGET(this->mainOverlayWidget));
    }
    if (this->xournal) {
        this->xournal->requestFocus();
    }

    auto cb = std::move(this->modalCallback);
    this->modalCallback = nullptr;
    if (cb) {
        Util::execInUiThread([callback = std::move(cb), response]() mutable { callback(response); });
    }
}

gboolean MainWindow::onModalSheetTick(GtkWidget* widget, GdkFrameClock* clk, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    const gint64 elapsedUs = StudioSpring::frameTimeUs(clk) - self->modalAnimStartUs;
    const double sec = std::max(0.0, static_cast<double>(elapsedUs) / 1000000.0);
    const double alphaT = std::clamp(sec / 0.13, 0.0, 1.0);
    const double alphaInv = 1.0 - alphaT;
    const double alphaEase = 1.0 - alphaInv * alphaInv * alphaInv;

    self->modalAnimAlpha = alphaEase;
    if (self->modalCardBox) {
        gtk_widget_set_opacity(self->modalCardBox, alphaEase);
        if (!self->isReduceMotionEnabled()) {
            const double lift = StudioSpring::sample(sec, StudioSpring::Float);
            const int off = static_cast<int>(std::lround((1.0 - lift) * StudioDpi::dp(6.0, self->window)));
            // Symmetrical margins keep total requested height constant so card + child text lift coherently
            const int baseM = 8;
            gtk_widget_set_margin_top(self->modalCardBox, std::clamp(baseM + off, 0, baseM * 2));
            gtk_widget_set_margin_bottom(self->modalCardBox, std::clamp(baseM - off, 0, baseM * 2));
        }
    }
    gtk_widget_queue_draw(widget);

    if (sec >= 0.27) {
        self->modalAnimAlpha = 1.0;
        if (self->modalCardBox) {
            gtk_widget_set_opacity(self->modalCardBox, 1.0);
            gtk_widget_set_margin_top(self->modalCardBox, 8);
            gtk_widget_set_margin_bottom(self->modalCardBox, 8);
        }
        self->modalAnimTickId = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

gboolean MainWindow::onModalScrimDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    if (!self || !self->modalSheetActive) {
        return FALSE;
    }
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    if (self->darkMode) {
        cairo_set_source_rgba(cr, 0.020, 0.031, 0.055, 0.48 * self->modalAnimAlpha);
    } else {
        cairo_set_source_rgba(cr, 0.059, 0.090, 0.165, 0.22 * self->modalAnimAlpha);
    }
    cairo_rectangle(cr, 0.0, 0.0, w, h);
    cairo_fill(cr);
    cairo_restore(cr);
    return FALSE;
}

gboolean MainWindow::onModalCardDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    const int w = gtk_widget_get_allocated_width(widget);
    const int h = gtk_widget_get_allocated_height(widget);
    const double pad = 28.0;
    const double cw = std::max(0.0, w - pad * 2.0);
    const double ch = std::max(0.0, h - pad * 2.0);
    const double r = 18.0;
    const bool dark = self && self->darkMode;

    cairo_save(cr);
    // Smooth 10-step soft ambient drop shadow (zero stepped rings or Win32 CSS artifacts)
    for (int i = 10; i >= 1; --i) {
        const double spread = i * 1.45;
        const double offsetY = 1.5 + i * 0.95;
        const double t = static_cast<double>(11 - i) / 10.0;  // 0.1 outer -> 1.0 inner
        const double alpha = dark ? (0.018 + 0.034 * t * t) : (0.008 + 0.016 * t * t);
        drawSheetRoundedRect(cr, pad - spread, pad + offsetY - spread * 0.35, cw + spread * 2.0,
                             ch + spread * 1.35, r + spread);
        if (dark) {
            cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, alpha);
        } else {
            cairo_set_source_rgba(cr, 0.059, 0.090, 0.165, alpha);
        }
        cairo_fill(cr);
    }

    // Crisp main sheet card body + subtle hairline border
    drawSheetRoundedRect(cr, pad, pad, cw, ch, r);
    if (dark) {
        cairo_set_source_rgba(cr, 0.145, 0.165, 0.204, 1.0);  // #252A34 warm slate
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.10);
    } else {
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 1.0);  // #FFFFFF clean paper
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.059, 0.090, 0.165, 0.08);
    }
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    cairo_restore(cr);
    return FALSE;
}

gboolean MainWindow::onModalScrimSwallowEvent(GtkWidget*, GdkEvent*, gpointer) { return TRUE; }

void MainWindow::onModalButtonClicked(GtkButton* btn, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    const int response = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "modal-response"));
    self->dismissModalSheet(response);
}

void MainWindow::toggleDarkTheme() {
    Settings* settings = control->getSettings();
    const bool nextDark = !this->darkMode;

    // Stop any in-flight reveal animation before capturing the snapshot so we never freeze a half-revealed frame.
    stopThemeRevealAnimation();

    // Capture current overlay visual before flipping theme for Telegram-style circular reveal
    bool canAnimate = false;
    cairo_surface_t* capturedSurface = nullptr;
    if (!isReduceMotionEnabled() && this->window && gtk_widget_get_realized(this->window) &&
        this->mainOverlayWidget && this->themeRevealArea) {
        GtkWidget* ovWidget = GTK_WIDGET(this->mainOverlayWidget);
        const int ovW = gtk_widget_get_allocated_width(ovWidget);
        const int ovH = gtk_widget_get_allocated_height(ovWidget);
        if (ovW > 40 && ovH > 40) {
            capturedSurface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, ovW, ovH);
            if (cairo_surface_status(capturedSurface) == CAIRO_STATUS_SUCCESS) {
                cairo_t* snapCr = cairo_create(capturedSurface);
                gtk_widget_draw(ovWidget, snapCr);
                cairo_destroy(snapCr);

                double ox = ovW - 88.0;
                double oy = 30.0;
                GtkWidget* originW = (this->themeToggleIconArea && gtk_widget_get_mapped(this->themeToggleIconArea))
                                             ? this->themeToggleIconArea
                                             : ((this->btnHeaderSettings && gtk_widget_get_mapped(this->btnHeaderSettings))
                                                        ? this->btnHeaderSettings
                                                        : nullptr);
                if (originW) {
                    const int iw = gtk_widget_get_allocated_width(originW);
                    const int ih = gtk_widget_get_allocated_height(originW);
                    int tx = 0;
                    int ty = 0;
                    if (gtk_widget_translate_coordinates(originW, ovWidget, iw / 2, ih / 2, &tx, &ty)) {
                        ox = tx;
                        oy = ty;
                    }
                }
                this->themeRevealOriginX = ox;
                this->themeRevealOriginY = oy;
                this->themeRevealMaxRadius =
                        std::hypot(std::max(ox, ovW - ox), std::max(oy, ovH - oy)) + 12.0;
                this->themeRevealToDark = nextDark;
                canAnimate = true;
            } else {
                cairo_surface_destroy(capturedSurface);
                capturedSurface = nullptr;
            }
        }
    }

    stopThemeRevealAnimation();
    settings->setThemeVariant(nextDark ? THEME_VARIANT_FORCE_DARK : THEME_VARIANT_FORCE_LIGHT);
    {
        int nextPaper = -1;
        if (nextDark && settings->isDarkAutoPaperThemeEnabled() && settings->getReadingPaperTheme() == 0) {
            settings->transactionStart();
            settings->setPreDarkPaperTheme(0);
            settings->setDarkAutoAppliedPaper(true);
            settings->setReadingPaperTheme(3);  // Mist grey softly cuts glare under dark chrome without inverting PDF diagrams
            settings->transactionEnd();
            nextPaper = 3;
        } else if (!nextDark && settings->isDarkAutoAppliedPaper() && settings->getReadingPaperTheme() == 3) {
            nextPaper = settings->getPreDarkPaperTheme();
            settings->transactionStart();
            settings->setDarkAutoAppliedPaper(false);
            settings->setReadingPaperTheme(nextPaper);
            settings->transactionEnd();
        }
        if (nextPaper >= 0) {
            if (this->xournal) {
                if (auto* cache = this->xournal->getCache()) {
                    cache->setPaperTheme(nextPaper);
                }
                if (Document* doc = this->control->getDocument()) {
                    doc->lock_shared();
                    const size_t pc = doc->getPageCount();
                    doc->unlock_shared();
                    for (size_t pi = 0; pi < pc; ++pi) {
                        if (auto* pv = this->xournal->getViewFor(pi)) {
                            pv->rerenderPage();
                        }
                    }
                }
            }
            if (this->floatingHud) {
                this->floatingHud->syncPaperThemeVisuals();
            }
        }
    }
    updateColorscheme();
    refreshQuickSettingsPopover();

    if (canAnimate && capturedSurface && this->themeRevealArea) {
        this->themeSnapshotSurface = capturedSurface;
        this->themeRevealProgress = 0.0;
        this->themeRevealStartUs = g_get_monotonic_time();
        gtk_widget_show(this->themeRevealArea);
        gtk_widget_queue_draw(this->themeRevealArea);
        this->themeRevealTickId =
                gtk_widget_add_tick_callback(this->themeRevealArea, onThemeRevealTick, this, nullptr);
    } else if (capturedSurface) {
        cairo_surface_destroy(capturedSurface);
    }
}

void MainWindow::toggleMenubarVisibility() {
    Settings* settings = control->getSettings();
    const bool nextVis = !settings->isMenubarVisible();
    settings->setMenubarVisible(nextVis);
    control->setShowMenubar(nextVis);
}

void MainWindow::armSearchFocusGuard(int durationMs) {
    if (durationMs <= 0) {
        this->searchFocusGuardUntilUs = 0;
    } else {
        this->searchFocusGuardUntilUs = g_get_monotonic_time() + static_cast<gint64>(durationMs) * 1000;
    }
}

void MainWindow::syncImeForFocus(std::optional<bool> textEditorOverride, GtkWidget* explicitFocus) {
#ifdef _WIN32
    if (this->isDestroying || !this->window || !gtk_widget_get_realized(this->window)) {
        return;
    }
    GdkWindow* gdkWin = gtk_widget_get_window(this->window);
    if (!gdkWin || !GDK_IS_WIN32_WINDOW(gdkWin)) {
        return;
    }
    HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
    if (!hwnd) {
        return;
    }
    GtkWidget* focused = explicitFocus ? explicitFocus : gtk_window_get_focus(GTK_WINDOW(this->window));
    const bool editableFocused = focused && (GTK_IS_EDITABLE(focused) || GTK_IS_TEXT_VIEW(focused));
    const bool textEditorActive = textEditorOverride.has_value() ?
                                          *textEditorOverride :
                                          (this->xournal && this->xournal->getTextEditor() != nullptr);
    const bool enableIme = editableFocused || textEditorActive;
    ImmAssociateContextEx(hwnd, nullptr, enableIme ? IACE_DEFAULT : 0);
#else
    (void)textEditorOverride;
    (void)explicitFocus;
#endif
}

bool MainWindow::isTopPillVisible() const {
    return this->topPillRevealer && !isReaderMode() && !this->studioDockMode &&
           control->getSettings()->isToolbarVisible() &&
           gtk_toolbar_get_n_items(GTK_TOOLBAR(this->toolbarWidgets[1].get())) != 0;
}

int MainWindow::getTopPillClearance() const {
    if (!isTopPillVisible()) {
        return StudioDpi::dp(this->focusMode ? 14.0 : 20.0, this->window);
    }
    if (this->topPillContainer && gtk_widget_get_mapped(this->topPillContainer)) {
        const int ah = gtk_widget_get_allocated_height(this->topPillContainer);
        if (ah > 10) {
            return ah + StudioDpi::dp(18.0, this->window);
        }
    }
    return StudioDpi::dp(70.0, this->window);
}

int MainWindow::getBottomHudClearance() const {
    if (this->floatingHud) {
        return this->floatingHud->getBottomClearancePx();
    }
    return StudioDpi::dp(20.0, this->window);
}

void MainWindow::scheduleTopPillScaleTierForWidth(int vpWidth) {
    const int wCompact = StudioDpi::dp(680.0, this->window);
    const int wCompactUp = StudioDpi::dp(706.0, this->window);
    const int wMedium = StudioDpi::dp(893.0, this->window);
    const int wLargeUp = StudioDpi::dp(920.0, this->window);
    PillScaleTier next = this->pillScaleTier;
    switch (this->pillScaleTier) {
        case PillScaleTier::Large:
            if (vpWidth < wCompact) {
                next = PillScaleTier::Compact;
            } else if (vpWidth < wMedium) {
                next = PillScaleTier::Medium;
            }
            break;
        case PillScaleTier::Medium:
            if (vpWidth >= wLargeUp) {
                next = PillScaleTier::Large;
            } else if (vpWidth < wCompact) {
                next = PillScaleTier::Compact;
            }
            break;
        case PillScaleTier::Compact:
            if (vpWidth >= wLargeUp) {
                next = PillScaleTier::Large;
            } else if (vpWidth >= wCompactUp) {
                next = PillScaleTier::Medium;
            }
            break;
    }

    if (next == this->pillScaleTier) {
        return;
    }
    this->pillScaleTier = next;
    if (this->pillResizeIdleId == 0) {
        this->pillResizeIdleId = g_idle_add(
                +[](gpointer selfPtr) -> gboolean {
                    auto* self = static_cast<MainWindow*>(selfPtr);
                    self->pillResizeIdleId = 0;
                    self->applyTopPillScaleTier(self->pillScaleTier);
                    return G_SOURCE_REMOVE;
                },
                this);
    }
}

void MainWindow::applyTopPillScaleTier(PillScaleTier tier) {
    if (this->topPillContainer) {
        GtkStyleContext* ctx = gtk_widget_get_style_context(this->topPillContainer);
        gtk_style_context_remove_class(ctx, "pill-size-lg");
        gtk_style_context_remove_class(ctx, "pill-size-md");
        gtk_style_context_remove_class(ctx, "pill-size-sm");
        switch (tier) {
            case PillScaleTier::Large:
                gtk_style_context_add_class(ctx, "pill-size-lg");
                break;
            case PillScaleTier::Medium:
                gtk_style_context_add_class(ctx, "pill-size-md");
                break;
            case PillScaleTier::Compact:
                gtk_style_context_add_class(ctx, "pill-size-sm");
                break;
        }
    }

    const int iconSize = (tier == PillScaleTier::Large) ? 27 : ((tier == PillScaleTier::Medium) ? 21 : 18);
    auto hasComboArrowAncestor = [](GtkWidget* w) {
        for (GtkWidget* cur = w; cur != nullptr; cur = gtk_widget_get_parent(cur)) {
            if (gtk_style_context_has_class(gtk_widget_get_style_context(cur), "combo-arrow-btn")) {
                return true;
            }
            if (GTK_IS_TOOLBAR(cur)) {
                break;
            }
        }
        return false;
    };
    std::function<void(GtkWidget*)> rescaleIcons = [&](GtkWidget* w) {
        if (!w) {
            return;
        }
        if (GTK_IS_IMAGE(w) && !hasComboArrowAncestor(w)) {
            GtkImage* img = GTK_IMAGE(w);
            if (gtk_image_get_storage_type(img) == GTK_IMAGE_ICON_NAME) {
                gtk_image_set_pixel_size(img, iconSize);
            }
        }
        if (GTK_IS_CONTAINER(w)) {
            GList* children = gtk_container_get_children(GTK_CONTAINER(w));
            for (GList* it = children; it != nullptr; it = it->next) {
                rescaleIcons(GTK_WIDGET(it->data));
            }
            g_list_free(children);
        }
    };
    if (this->toolbarWidgets[1]) {
        rescaleIcons(this->toolbarWidgets[1].get());
        // Collapse low-frequency tools (Hand & Text) on compact windows before shrinking buttons
        const bool hideLowFreq = (tier == PillScaleTier::Compact);
        GtkToolbar* tb = GTK_TOOLBAR(this->toolbarWidgets[1].get());
        gtk_toolbar_set_show_arrow(tb, TRUE);
        const int nItems = gtk_toolbar_get_n_items(tb);
        for (int i = 0; i < nItems; ++i) {
            GtkToolItem* it = gtk_toolbar_get_nth_item(tb, i);
            if (!it) continue;
            bool isLowFreq = false;
            std::function<void(GtkWidget*)> inspect = [&](GtkWidget* w) {
                if (!w || isLowFreq) return;
                if (GTK_IS_ACTIONABLE(w)) {
                    const char* name = gtk_actionable_get_action_name(GTK_ACTIONABLE(w));
                    GVariant* target = gtk_actionable_get_action_target_value(GTK_ACTIONABLE(w));
                    if (name && (std::strstr(name, "select-tool") != nullptr ||
                                 std::strstr(name, "SELECT_TOOL") != nullptr) &&
                        target) {
                        int tv = -1;
                        if (g_variant_is_of_type(target, G_VARIANT_TYPE_UINT64)) {
                            tv = static_cast<int>(g_variant_get_uint64(target));
                        } else if (g_variant_is_of_type(target, G_VARIANT_TYPE_INT32)) {
                            tv = g_variant_get_int32(target);
                        }
                        if (tv == static_cast<int>(TOOL_HAND)) {
                            isLowFreq = true;
                        }
                    }
                }
                if (!isLowFreq && GTK_IS_IMAGE(w)) {
                    const char* iconName = nullptr;
                    gtk_image_get_icon_name(GTK_IMAGE(w), &iconName, nullptr);
                    if (iconName && (std::strcmp(iconName, "hand") == 0 || std::strcmp(iconName, "xopp-hand") == 0)) {
                        isLowFreq = true;
                    }
                }
                if (!isLowFreq && GTK_IS_CONTAINER(w)) {
                    GList* ch = gtk_container_get_children(GTK_CONTAINER(w));
                    for (GList* p = ch; p != nullptr && !isLowFreq; p = p->next) {
                        inspect(GTK_WIDGET(p->data));
                    }
                    g_list_free(ch);
                }
            };
            inspect(GTK_WIDGET(it));
            if (isLowFreq) {
                gtk_widget_set_no_show_all(GTK_WIDGET(it), hideLowFreq);
                gtk_widget_set_visible(GTK_WIDGET(it), !hideLowFreq);
            }
        }
    }
    if (this->topPillRevealer) {
        gtk_widget_queue_resize(this->topPillRevealer);
    }
}

void MainWindow::notifyToolColorChanged() {
    syncToolbarForToolState(true);
    syncWin32ImmersiveDarkTitleBar(this->window, this->darkMode);
}

void MainWindow::syncToolbarForToolState(bool animate) {
    if (!this->control || !this->control->getToolHandler()) {
        return;
    }
    ToolHandler* th = this->control->getToolHandler();
    const ToolType actType = th->getToolType();
    const ToolType tbType = th->getToolbarToolType();

    const bool isEraser = (actType == TOOL_ERASER) || (tbType == TOOL_ERASER);
    const bool isTextContext =
            (actType == TOOL_TEXT) || (this->xournal && this->xournal->getTextEditor() != nullptr);
    const bool isHighlighterPalette =
            (actType == TOOL_HIGHLIGHTER) ||
            (actType != TOOL_PEN && tbType == TOOL_HIGHLIGHTER) ||
            (actType == TOOL_HAND && tbType != TOOL_PEN && th->getLastWritingToolType() == TOOL_HIGHLIGHTER);

    const bool flatHl = !this->control->getSettings() || this->control->getSettings()->isHighlighterFlatCap();
    const int nextModeInt = isHighlighterPalette ? (flatHl ? 2 : 1) : 0;
    if (this->toolbar) {
        const bool modeChanged = (nextModeInt != this->lastSyncedPaletteMode);
        this->lastSyncedPaletteMode = nextModeInt;
        this->toolbar->setHighlighterPaletteMode(isHighlighterPalette, animate && modeChanged, flatHl);
    }

    // Dynamic context slot reuse:
    // - Eraser keeps tool-size visible (rendered as hollow circular eraser rings)
    // - Text / active TextEditor swaps tool-size out and shows compact font selector inline
    const int nextHideSizes = isTextContext ? 1 : 0;
    if (nextHideSizes != this->lastSyncedHideSizes) {
        this->lastSyncedHideSizes = nextHideSizes;
        auto hasActionName = [](GtkToolItem* it, const char* targetName) -> bool {
            if (!it || GTK_IS_SEPARATOR_TOOL_ITEM(it)) {
                return false;
            }
            std::function<bool(GtkWidget*)> check = [&](GtkWidget* w) -> bool {
                if (!w) {
                    return false;
                }
                if (GTK_IS_ACTIONABLE(w)) {
                    const char* name = gtk_actionable_get_action_name(GTK_ACTIONABLE(w));
                    if (name && std::strcmp(name, targetName) == 0) {
                        return true;
                    }
                }
                if (GTK_IS_CONTAINER(w)) {
                    GList* ch = gtk_container_get_children(GTK_CONTAINER(w));
                    bool hit = false;
                    for (GList* p = ch; p != nullptr && !hit; p = p->next) {
                        hit = check(GTK_WIDGET(p->data));
                    }
                    g_list_free(ch);
                    return hit;
                }
                return false;
            };
            return check(GTK_WIDGET(it));
        };

        for (int idx: {1, 8, 9, 10, 11}) {
            if (idx >= TOOLBAR_DEFINITIONS_LEN || !this->toolbarWidgets[idx]) {
                continue;
            }
            GtkToolbar* tb = GTK_TOOLBAR(this->toolbarWidgets[idx].get());
            const int n = gtk_toolbar_get_n_items(tb);
            for (int i = 0; i < n; ++i) {
                GtkToolItem* it = gtk_toolbar_get_nth_item(tb, i);
                if (!it) {
                    continue;
                }
                if (hasActionName(it, "win.tool-size")) {
                    gtk_widget_set_no_show_all(GTK_WIDGET(it), TRUE);
                    if (isTextContext) {
                        gtk_widget_hide(GTK_WIDGET(it));
                    } else {
                        gtk_widget_show(GTK_WIDGET(it));
                    }
                } else if (hasActionName(it, "win.select-font")) {
                    gtk_widget_set_no_show_all(GTK_WIDGET(it), TRUE);
                    if (isTextContext) {
                        gtk_widget_show(GTK_WIDGET(it));
                    } else {
                        gtk_widget_hide(GTK_WIDGET(it));
                    }
                }
            }
        }
        if (this->topPillRevealer) {
            gtk_widget_queue_resize(this->topPillRevealer);
        }
        if (this->floatingToolbox) {
            this->floatingToolbox->flagRecalculateSizeRequired();
        }
    }
    if (this->translatePopover) {
        this->translatePopover->syncInkPadEraserMode(isEraser);
    }
    (void)isEraser;

    // Line-drawing mode state is now shown directly on the toolbar icon without a floating banner over paper titles.
    if (this->drawModeBadgeBtn) {
        gtk_widget_hide(this->drawModeBadgeBtn);
    }

    ToolButton::queueRepaintThicknessButtons();
    ToolButton::queueRepaintStationeryIcons();
    syncInsertToolsButtonState();
    for (auto& anim: this->toolbarAnimators) {
        anim->queueRedraw();
    }
    syncFavoritePenSelection();
}

void MainWindow::setMenubarVisible(bool visible) {
    gtk_application_window_set_show_menubar(GTK_APPLICATION_WINDOW(this->getWindow()), FALSE);
    if (this->appMenubarRevealer) {
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->appMenubarRevealer), visible);
    }
    updateSearchCardOffset();
}

void MainWindow::setMaximized(bool maximized) { this->maximized = maximized; }

auto MainWindow::isMaximized() const -> bool { return this->maximized; }

void MainWindow::updateTrueFullscreenState() {
    const bool wantTrueFs = this->focusMode || this->gtkFullscreenRequested;
#ifdef _WIN32
    if (!this->window || !gtk_widget_get_realized(this->window)) {
        return;
    }
    GdkWindow* gdkWin = gtk_widget_get_window(this->window);
    if (!gdkWin || !GDK_IS_WIN32_WINDOW(gdkWin)) {
        return;
    }
    HWND hwnd = gdk_win32_window_get_impl_hwnd(gdkWin);
    if (!hwnd) {
        return;
    }
    if (wantTrueFs == this->win32TrueFullscreen) {
        syncWin32WindowCornerPreference(hwnd);
        return;
    }

    if (wantTrueFs) {
        this->savedBeforeFsZoomed = (IsZoomed(hwnd) != FALSE);
        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        if (GetWindowPlacement(hwnd, &wp)) {
            this->savedBeforeFsLeft = wp.rcNormalPosition.left;
            this->savedBeforeFsTop = wp.rcNormalPosition.top;
            this->savedBeforeFsWidth = wp.rcNormalPosition.right - wp.rcNormalPosition.left;
            this->savedBeforeFsHeight = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
        } else {
            RECT rc{};
            if (GetWindowRect(hwnd, &rc)) {
                this->savedBeforeFsLeft = rc.left;
                this->savedBeforeFsTop = rc.top;
                this->savedBeforeFsWidth = rc.right - rc.left;
                this->savedBeforeFsHeight = rc.bottom - rc.top;
            }
        }

        this->win32TrueFullscreen = true;
        syncWin32WindowCornerPreference(hwnd);

        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            startSupersetWindowTransition(this->windowAnimHwnd, this, hwnd, mi.rcMonitor, /*useMax=*/false,
                                          /*useRestore=*/false, Win32SnapZone::Maximize, this->darkMode,
                                          isReduceMotionEnabled(), 200);
        }
    } else {
        this->win32TrueFullscreen = false;
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(mon, &mi);
        if (this->savedBeforeFsZoomed) {
            WINDOWPLACEMENT wp{};
            wp.length = sizeof(wp);
            if (GetWindowPlacement(hwnd, &wp)) {
                wp.rcNormalPosition.left = this->savedBeforeFsLeft;
                wp.rcNormalPosition.top = this->savedBeforeFsTop;
                wp.rcNormalPosition.right = this->savedBeforeFsLeft + std::max(400, this->savedBeforeFsWidth);
                wp.rcNormalPosition.bottom = this->savedBeforeFsTop + std::max(300, this->savedBeforeFsHeight);
                SetWindowPlacement(hwnd, &wp);
            }
            this->currentSnapZone = Win32SnapZone::Maximize;
            startSupersetWindowTransition(this->windowAnimHwnd, this, hwnd, mi.rcWork, /*useMax=*/true,
                                          /*useRestore=*/false, Win32SnapZone::Maximize, this->darkMode,
                                          isReduceMotionEnabled(), 200);
        } else {
            RECT target{this->savedBeforeFsLeft, this->savedBeforeFsTop,
                        this->savedBeforeFsLeft + std::max(400, this->savedBeforeFsWidth),
                        this->savedBeforeFsTop + std::max(300, this->savedBeforeFsHeight)};
            this->currentSnapZone = Win32SnapZone::None;
            startSupersetWindowTransition(this->windowAnimHwnd, this, hwnd, target, /*useMax=*/false,
                                          /*useRestore=*/true, Win32SnapZone::None, this->darkMode,
                                          isReduceMotionEnabled(), 200);
        }
    }
#else
    if (wantTrueFs) {
        gtk_window_fullscreen(GTK_WINDOW(this->getWindow()));
    } else {
        gtk_window_unfullscreen(GTK_WINDOW(this->getWindow()));
    }
#endif
}

auto MainWindow::setFullscreen(bool enabled) -> void {
    this->gtkFullscreenRequested = enabled;
    updateTrueFullscreenState();
}

auto MainWindow::isDarkTheme() const -> bool { return this->darkMode; }

auto MainWindow::getXournal() const -> XournalView* { return xournal.get(); }

auto MainWindow::windowMaximizedCallback(GObject* window, GParamSpec*, MainWindow* win) -> void {
    win->setMaximized(gtk_window_is_maximized(GTK_WINDOW(window)));
    win->refreshWinMaximizeGlyph();
}

void MainWindow::toolbarSelected(const std::string& id) {
    const auto& toolbars = toolbar->getModel()->getToolbars();
    auto it = std::find_if(toolbars.begin(), toolbars.end(), [&](const auto& d) { return d->getId() == id; });
    toolbarSelected(it == toolbars.end() ? nullptr : it->get());
}

void MainWindow::toolbarSelected(ToolbarData* d) {
    if (!d || this->selectedToolbar == d) {
        return;
    }

    Settings* settings = control->getSettings();
    settings->setSelectedToolbar(d->getId());

    this->clearToolbar();
    this->loadToolbar(d);
}

auto MainWindow::clearToolbar() -> const ToolbarData* {
    if (this->insertToolsPopover && GTK_IS_WIDGET(this->insertToolsPopover)) {
        gtk_popover_popdown(GTK_POPOVER(this->insertToolsPopover));
        gtk_popover_set_relative_to(GTK_POPOVER(this->insertToolsPopover), nullptr);
        gtk_widget_destroy(this->insertToolsPopover);
        g_object_unref(this->insertToolsPopover);
        this->insertToolsPopover = nullptr;
    }
    if (this->insertToolsToolItem && GTK_IS_WIDGET(this->insertToolsToolItem)) {
        GtkWidget* parent = gtk_widget_get_parent(this->insertToolsToolItem);
        if (parent && GTK_IS_CONTAINER(parent)) {
            gtk_container_remove(GTK_CONTAINER(parent), this->insertToolsToolItem);
        }
        this->insertToolsToolItem = nullptr;
        this->insertToolsBtn = nullptr;
        this->insertToolsIconArea = nullptr;
    }
    if (this->selectedToolbar != nullptr) {
        for (size_t i = 0; i < TOOLBAR_DEFINITIONS_LEN; i++) {
            ToolMenuHandler::unloadToolbar(this->toolbarWidgets[i].get());
        }

        this->toolbar->freeDynamicToolbarItems();
    }
    return std::exchange(this->selectedToolbar, nullptr);
}

void MainWindow::ensureModernToolbarInsertMenu() {
    if (!this->selectedToolbar || this->selectedToolbar->getId() != "Modern Studio" || !this->toolbarWidgets[1]) {
        return;
    }
    GtkToolbar* tb = GTK_TOOLBAR(this->toolbarWidgets[1].get());
    auto matchesToolAction = [](GtkToolItem* it, int& outToolVal, std::string& outActionName) -> bool {
        outToolVal = -1;
        outActionName.clear();
        if (!it || GTK_IS_SEPARATOR_TOOL_ITEM(it)) return false;
        std::function<bool(GtkWidget*)> find = [&](GtkWidget* w) -> bool {
            if (!w) return false;
            if (GTK_IS_ACTIONABLE(w)) {
                const char* name = gtk_actionable_get_action_name(GTK_ACTIONABLE(w));
                if (name) {
                    outActionName = name;
                    if (std::strstr(name, "select-tool") != nullptr || std::strstr(name, "SELECT_TOOL") != nullptr) {
                        if (GVariant* target = gtk_actionable_get_action_target_value(GTK_ACTIONABLE(w))) {
                            if (g_variant_is_of_type(target, G_VARIANT_TYPE_UINT64)) {
                                outToolVal = static_cast<int>(g_variant_get_uint64(target));
                            } else if (g_variant_is_of_type(target, G_VARIANT_TYPE_INT32)) {
                                outToolVal = g_variant_get_int32(target);
                            }
                        }
                    }
                    return true;
                }
            }
            if (GTK_IS_CONTAINER(w)) {
                GList* ch = gtk_container_get_children(GTK_CONTAINER(w));
                bool hit = false;
                for (GList* p = ch; p != nullptr && !hit; p = p->next) {
                    hit = find(GTK_WIDGET(p->data));
                }
                g_list_free(ch);
                return hit;
            }
            return false;
        };
        return find(GTK_WIDGET(it));
    };

    // Hide low-frequency standalone buttons (backward-compatible with cached user toolbar.ini)
    const int nItems = gtk_toolbar_get_n_items(tb);
    int insertPos = -1;
    for (int i = 0; i < nItems; ++i) {
        GtkToolItem* it = gtk_toolbar_get_nth_item(tb, i);
        if (!it) continue;
        if (this->insertToolsToolItem && GTK_WIDGET(it) == this->insertToolsToolItem) {
            continue;
        }
        int tv = -1;
        std::string actName;
        if (matchesToolAction(it, tv, actName)) {
            if (tv == static_cast<int>(TOOL_IMAGE) || tv == static_cast<int>(TOOL_TEXT) ||
                tv == static_cast<int>(TOOL_HAND) || tv == static_cast<int>(TOOL_LATEX)) {
                if (tv == static_cast<int>(TOOL_TEXT)) {
                    insertPos = i + 1;
                } else {
                    gtk_widget_set_no_show_all(GTK_WIDGET(it), TRUE);
                    gtk_widget_hide(GTK_WIDGET(it));
                }
            }
        } else if (GTK_IS_SEPARATOR_TOOL_ITEM(it) && insertPos < 0 && i > 0) {
            insertPos = i;
        }
    }
    if (this->insertToolsToolItem) {
        syncInsertToolsButtonState();
        return;
    }

    GtkToolItem* toolItem = gtk_tool_item_new();
    GtkWidget* btn = gtk_button_new();
    gtk_widget_set_name(btn, "btnStudioInsertTools");
    gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(btn, FALSE);
    gtk_widget_set_tooltip_text(btn, "插入与工具：图片 / LaTeX 公式 / 框选 OCR / 尺规 / 抓手");
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "linear-cmd-btn");
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "studio-insert-tools-btn");

    GtkWidget* area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, 26, 26);
    auto onInsertIconDraw = +[](GtkWidget* w, cairo_t* cr, gpointer sp) -> gboolean {
        auto* self = static_cast<MainWindow*>(sp);
        const double ww = gtk_widget_get_allocated_width(w);
        const double hh = gtk_widget_get_allocated_height(w);
        const double sc = (std::min(ww, hh) * 0.80) / 24.0;
        const bool dark = self && self->darkMode;
        bool active = false;
        if (self && self->control && self->control->getToolHandler()) {
            const ToolType tt = self->control->getToolHandler()->getToolType();
            active = (tt == TOOL_IMAGE || tt == TOOL_LATEX || tt == TOOL_HAND ||
                      self->control->getGeometryTool() != nullptr);
        }
        cairo_save(cr);
        cairo_translate(cr, (ww - 24.0 * sc) * 0.5, (hh - 24.0 * sc) * 0.5);
        cairo_scale(cr, sc, sc);
        if (active) {
            cairo_set_source_rgb(cr, dark ? 0x99 / 255.0 : 0x29 / 255.0,
                                 dark ? 0xBC / 255.0 : 0x5F / 255.0, dark ? 1.0 : 0xCF / 255.0);
        } else if (dark) {
            cairo_set_source_rgba(cr, 0xD2 / 255.0, 0xDC / 255.0, 0xEC / 255.0, 0.94);
        } else {
            cairo_set_source_rgba(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0, 0.94);
        }
        cairo_set_line_width(cr, 1.8);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        cairo_arc(cr, 12.0, 12.0, 8.6, 0.0, 2.0 * M_PI);
        cairo_stroke(cr);
        cairo_move_to(cr, 8.2, 12.0); cairo_line_to(cr, 15.8, 12.0);
        cairo_move_to(cr, 12.0, 8.2); cairo_line_to(cr, 12.0, 15.8);
        cairo_stroke(cr);
        cairo_restore(cr);
        return FALSE;
    };
    g_signal_connect(area, "draw", G_CALLBACK(onInsertIconDraw), this);
    gtk_container_add(GTK_CONTAINER(btn), area);
    gtk_container_add(GTK_CONTAINER(toolItem), btn);

    GtkWidget* pop = gtk_popover_new(btn);
    g_object_ref_sink(pop);
    gtk_popover_set_position(GTK_POPOVER(pop), GTK_POS_BOTTOM);
    gtk_style_context_add_class(gtk_widget_get_style_context(pop), "highlighter-opacity-popover");
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_widget_set_size_request(box, 208, -1);
    gtk_widget_set_margin_start(box, 8);
    gtk_widget_set_margin_end(box, 8);
    gtk_widget_set_margin_top(box, 8);
    gtk_widget_set_margin_bottom(box, 8);

    auto addRow = [&](const char* label, const char* hint, GCallback cb) {
        GtkWidget* rb = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(rb), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(rb, FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(rb), "shape-picker-row");
        GtkWidget* hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* tl = gtk_label_new(label);
        gtk_label_set_xalign(GTK_LABEL(tl), 0.0f);
        gtk_box_pack_start(GTK_BOX(hb), tl, TRUE, TRUE, 0);
        if (hint && *hint) {
            GtkWidget* hl = gtk_label_new(hint);
            gtk_style_context_add_class(gtk_widget_get_style_context(hl), "hl-opacity-sub");
            gtk_box_pack_end(GTK_BOX(hb), hl, FALSE, FALSE, 0);
        }
        gtk_container_add(GTK_CONTAINER(rb), hb);
        g_signal_connect(rb, "clicked", cb, this);
        gtk_box_pack_start(GTK_BOX(box), rb, FALSE, FALSE, 0);
    };

    GtkWidget* hdr1 = gtk_label_new("插入内容");
    gtk_label_set_xalign(GTK_LABEL(hdr1), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(hdr1), "hl-opacity-title");
    gtk_box_pack_start(GTK_BOX(box), hdr1, FALSE, FALSE, 0);

    addRow("插入参考图片", "垫图",
           G_CALLBACK(+[](GtkButton*, gpointer p) {
               auto* self = static_cast<MainWindow*>(p);
               if (self->insertToolsPopover) gtk_popover_popdown(GTK_POPOVER(self->insertToolsPopover));
               if (self->control && self->control->getToolHandler()) {
                   self->control->selectTool(TOOL_IMAGE);
                   self->showQuickToolToast("点击画布放置参考图片", Color{0xFF295FCFU}, false);
               }
           }));
    addRow("插入 LaTeX 公式", "∑",
           G_CALLBACK(+[](GtkButton*, gpointer p) {
               auto* self = static_cast<MainWindow*>(p);
               if (self->insertToolsPopover) gtk_popover_popdown(GTK_POPOVER(self->insertToolsPopover));
               if (self->control && self->control->getToolHandler()) {
                   self->control->selectTool(TOOL_LATEX);
                   self->showQuickToolToast("点击画布插入 LaTeX 公式", Color{0xFF295FCFU}, false);
               }
           }));
    addRow("框选 OCR 提取文字", "Ctrl+Shift+O",
           G_CALLBACK(+[](GtkButton*, gpointer p) {
               auto* self = static_cast<MainWindow*>(p);
               if (self->insertToolsPopover) gtk_popover_popdown(GTK_POPOVER(self->insertToolsPopover));
               self->startOcrRegionCaptureMode();
           }));

    gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 3);
    GtkWidget* hdr2 = gtk_label_new("尺规与视图");
    gtk_label_set_xalign(GTK_LABEL(hdr2), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(hdr2), "hl-opacity-title");
    gtk_box_pack_start(GTK_BOX(box), hdr2, FALSE, FALSE, 0);

    addRow("三角板", "开关",
           G_CALLBACK(+[](GtkButton*, gpointer p) {
               auto* self = static_cast<MainWindow*>(p);
               if (self->insertToolsPopover) gtk_popover_popdown(GTK_POPOVER(self->insertToolsPopover));
               if (self->control && self->control->getActionDatabase()) {
                   auto* db = self->control->getActionDatabase();
                   GVariant* st = g_action_get_state(G_ACTION(db->getAction(Action::SETSQUARE).get()));
                   const bool on = st && g_variant_get_boolean(st);
                   if (st) g_variant_unref(st);
                   db->fireChangeActionState(Action::SETSQUARE, !on);
               }
           }));
    addRow("圆规", "开关",
           G_CALLBACK(+[](GtkButton*, gpointer p) {
               auto* self = static_cast<MainWindow*>(p);
               if (self->insertToolsPopover) gtk_popover_popdown(GTK_POPOVER(self->insertToolsPopover));
               if (self->control && self->control->getActionDatabase()) {
                   auto* db = self->control->getActionDatabase();
                   GVariant* st = g_action_get_state(G_ACTION(db->getAction(Action::COMPASS).get()));
                   const bool on = st && g_variant_get_boolean(st);
                   if (st) g_variant_unref(st);
                   db->fireChangeActionState(Action::COMPASS, !on);
               }
           }));
    addRow("抓手平移模式", "按住空格",
           G_CALLBACK(+[](GtkButton*, gpointer p) {
               auto* self = static_cast<MainWindow*>(p);
               if (self->insertToolsPopover) gtk_popover_popdown(GTK_POPOVER(self->insertToolsPopover));
               if (self->control) {
                   self->control->selectTool(TOOL_HAND);
                   self->showQuickToolToast("抓手模式（日常按住空格也可临时平移）", Color{0xFF295FCFU}, false);
               }
           }));

    gtk_container_add(GTK_CONTAINER(pop), box);
    gtk_widget_show_all(box);

    auto onInsertBtnClick = +[](GtkButton*, gpointer p) {
        auto* self = static_cast<MainWindow*>(p);
        if (self->insertToolsPopover) {
            gtk_popover_popup(GTK_POPOVER(self->insertToolsPopover));
        }
    };
    g_signal_connect(btn, "clicked", G_CALLBACK(onInsertBtnClick), this);

    gtk_toolbar_insert(tb, toolItem, insertPos >= 0 ? insertPos : -1);
    gtk_widget_show_all(GTK_WIDGET(toolItem));

    this->insertToolsToolItem = GTK_WIDGET(toolItem);
    this->insertToolsBtn = btn;
    this->insertToolsPopover = pop;
    this->insertToolsIconArea = area;
    syncInsertToolsButtonState();
}

void MainWindow::syncInsertToolsButtonState() {
    if (!this->insertToolsBtn || !this->control || !this->control->getToolHandler()) {
        return;
    }
    const ToolType tt = this->control->getToolHandler()->getToolType();
    const bool active =
            (tt == TOOL_IMAGE || tt == TOOL_LATEX || tt == TOOL_HAND || this->control->getGeometryTool() != nullptr);
    GtkStyleContext* sc = gtk_widget_get_style_context(this->insertToolsBtn);
    if (active) {
        gtk_style_context_add_class(sc, "active");
    } else {
        gtk_style_context_remove_class(sc, "active");
    }
    if (this->insertToolsIconArea) {
        gtk_widget_queue_draw(this->insertToolsIconArea);
    }
}

void MainWindow::loadToolbar(ToolbarData* d) {
    this->selectedToolbar = d;

    for (size_t i = 0; i < TOOLBAR_DEFINITIONS_LEN; i++) {
        this->toolbar->load(d, this->toolbarWidgets[i].get(), TOOLBAR_DEFINITIONS[i].propName,
                            TOOLBAR_DEFINITIONS[i].horizontal);
    }

    this->floatingToolbox->flagRecalculateSizeRequired();
    updateTopPillVisibility();
    if (this->toolbarWidgets[0] && d) {
        gtk_widget_set_visible(this->toolbarWidgets[0].get(),
                               d->getId() != "Modern Studio" && control->getSettings()->isToolbarVisible());
    }
    ensureModernToolbarInsertMenu();
    applyTopPillScaleTier(this->pillScaleTier);
    this->lastSyncedPaletteMode = -1;
    this->lastSyncedHideSizes = -1;
    syncToolbarForToolState(false);
}

void MainWindow::reloadToolbars() {
    ToolbarData* d = getSelectedToolbar();
    this->clearToolbar();
    this->toolbarSelected(d);
}

auto MainWindow::getSelectedToolbar() const -> ToolbarData* { return this->selectedToolbar; }

auto MainWindow::getToolbarWidgets() const -> const ToolbarWidgetArray& { return toolbarWidgets; }

auto MainWindow::getToolbarName(GtkToolbar* toolbar) const -> const char* {
    for (size_t i = 0; i < TOOLBAR_DEFINITIONS_LEN; i++) {
        if (static_cast<void*>(this->toolbarWidgets[i].get()) == static_cast<void*>(toolbar)) {
            return TOOLBAR_DEFINITIONS[i].propName;
        }
    }

    return "";
}

void MainWindow::setDynamicallyGeneratedSubmenuDisabled(bool disabled) { menubar->setDisabled(disabled); }

void MainWindow::updateToolbarMenu() {
    menubar->getToolbarSelectionSubmenu().update(toolbar.get(), this->selectedToolbar);
}

void MainWindow::createToolbar() {
    auto id = control->getSettings()->getSelectedToolbar();
    const auto& toolbars = toolbar->getModel()->getToolbars();
    auto exists = std::any_of(toolbars.begin(), toolbars.end(), [&](const auto& d) { return d->getId() == id; });
    if (!exists) {
        id = "Modern Studio";
    }
    toolbarSelected(id);

    this->control->getScheduler()->unblockRerenderZoom();
}

void MainWindow::updatePageNumbers(size_t page, size_t pagecount, size_t pdfpage) {
    toolbar->setPageInfo(page, pagecount, pdfpage);
    if (this->floatingHud) {
        this->floatingHud->updatePageInfo(page, pagecount);
    }
    if (this->lbSidebarPageCount) {
        std::string txt = "共 " + std::to_string(pagecount) + " 页";
        gtk_label_set_text(GTK_LABEL(this->lbSidebarPageCount), txt.c_str());
        gtk_widget_set_no_show_all(this->lbSidebarPageCount, TRUE);
        gtk_widget_hide(this->lbSidebarPageCount);
    }
}

auto MainWindow::getMenubar() const -> Menubar* { return menubar.get(); }

void MainWindow::show(GtkWindow* parent) { gtk_window_present(GTK_WINDOW(this->window)); }

void MainWindow::setUndoDescription(const string& description) {
    menubar->setUndoDescription(description);
    refreshUndoRedoGlyphs();
}

void MainWindow::setRedoDescription(const string& description) {
    menubar->setRedoDescription(description);
    refreshUndoRedoGlyphs();
}

auto MainWindow::getToolbarModel() const -> ToolbarModel* { return this->toolbar->getModel(); }

auto MainWindow::getToolMenuHandler() const -> ToolMenuHandler* { return this->toolbar.get(); }

namespace {
std::string& gRawMainCssTemplate() {
    static std::string raw;
    return raw;
}
GtkCssProvider*& gAppCssProvider() {
    static GtkCssProvider* prov = nullptr;
    return prov;
}
double& gLastCssUiScale() {
    static double s = -1.0;
    return s;
}

std::string scaleCssPxValues(const std::string& css, double ratio, double uiScale) {
    if (std::fabs(ratio - 1.0) < 0.01) {
        return css;
    }
    const double minReadableFontPx = 9.5;
    std::string out;
    out.reserve(css.size() + css.size() / 8);
    const size_t n = css.size();
    size_t i = 0;
    while (i < n) {
        const char c = css[i];
        if ((c >= '0' && c <= '9') ||
            (c == '.' && i + 1 < n && css[i + 1] >= '0' && css[i + 1] <= '9')) {
            // Avoid transforming numbers inside identifiers (e.g. #h2px, foo-2px),
            // while still scaling unary negative CSS values (e.g. margin: -8px).
            const bool prevIsDashInIdent =
                    (i > 0 && css[i - 1] == '-') &&
                    (i >= 2 && (std::isalnum(static_cast<unsigned char>(css[i - 2])) || css[i - 2] == '_' ||
                                css[i - 2] == '-'));
            const bool prevIsIdent = (i > 0) &&
                                     (std::isalnum(static_cast<unsigned char>(css[i - 1])) || css[i - 1] == '_' ||
                                      css[i - 1] == '#' || prevIsDashInIdent);
            if (!prevIsIdent) {
                size_t j = i;
                bool hasDot = false;
                while (j < n && ((css[j] >= '0' && css[j] <= '9') || (css[j] == '.' && !hasDot))) {
                    if (css[j] == '.') hasDot = true;
                    ++j;
                }
                if (j + 2 <= n && css[j] == 'p' && css[j + 1] == 'x' &&
                    (j + 2 == n || !std::isalnum(static_cast<unsigned char>(css[j + 2])))) {
                    const double val = std::strtod(css.substr(i, j - i).c_str(), nullptr);
                    if (val > 1.2 && val < 900.0) {
                        bool isFontSize = false;
                        size_t colon = css.rfind(':', i);
                        size_t semi = css.rfind(';', i);
                        size_t brace = css.rfind('{', i);
                        if (colon != std::string::npos && (semi == std::string::npos || colon > semi) &&
                            (brace == std::string::npos || colon > brace)) {
                            size_t k = colon;
                            while (k > 0 && std::isspace(static_cast<unsigned char>(css[k - 1]))) --k;
                            if (k >= 9 && css.compare(k - 9, 9, "font-size") == 0) {
                                isFontSize = true;
                            }
                        }
                        double scaled = std::max(1.0, val * ratio);
                        if (isFontSize) {
                            scaled = std::max(minReadableFontPx, scaled);
                        }
                        char buf[32];
                        if (hasDot || scaled < 10.0) {
                            std::snprintf(buf, sizeof(buf), "%.1fpx", scaled);
                        } else {
                            std::snprintf(buf, sizeof(buf), "%dpx", static_cast<int>(std::lround(scaled)));
                        }
                        out += buf;
                        i = j + 2;
                        continue;
                    }
                    out.append(css, i, (j + 2) - i);
                    i = j + 2;
                    continue;
                }
            }
        }
        out.push_back(c);
        ++i;
    }
    return out;
}
}  // namespace

void MainWindow::reloadScaledMainCSS(double uiScale) {
    auto& raw = gRawMainCssTemplate();
    if (raw.empty()) {
        return;
    }
    auto& prov = gAppCssProvider();
    if (!prov) {
        prov = gtk_css_provider_new();
        gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(prov),
                                                  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }
    const double clampedScale = std::clamp(uiScale, 0.85, 3.50);
    if (std::fabs(gLastCssUiScale() - clampedScale) < 0.01) {
        return;
    }
    gLastCssUiScale() = clampedScale;
    // Calibrate to 1.0x baseline so 100% and 125% DPI scale monotonically without font-size inversion.
    const std::string scaledCss = scaleCssPxValues(raw, clampedScale, clampedScale);
    gtk_css_provider_load_from_data(prov, scaledCss.c_str(), static_cast<gssize>(scaledCss.size()), nullptr);
}

void MainWindow::applyDynamicCssForDpi(double uiScale) {
    this->appliedUiDpiScale = uiScale;
    reloadScaledMainCSS(uiScale);
}

void MainWindow::handleDpiChanged() {
    const double uiScale = StudioDpi::getUiDpiScale(this->window);
    applyDynamicCssForDpi(uiScale);
    const int ctrlW = StudioDpi::dp(this->headerCompactTier >= 2 ? 32.0 : 43.0, this->window);
    const int ctrlH = StudioDpi::dp(43.0, this->window);
    if (this->winMinBtn) gtk_widget_set_size_request(this->winMinBtn, ctrlW, ctrlH);
    if (this->winMaxBtn) gtk_widget_set_size_request(this->winMaxBtn, ctrlW, ctrlH);
    if (this->winCloseBtn) gtk_widget_set_size_request(this->winCloseBtn, ctrlW, ctrlH);
    if (this->toolToastDot) {
        gtk_widget_set_size_request(this->toolToastDot, StudioDpi::dp(20.0, this->window),
                                    StudioDpi::dp(20.0, this->window));
    }
    if (this->drawModeBadgeIcon) {
        gtk_widget_set_size_request(this->drawModeBadgeIcon, StudioDpi::dp(20.0, this->window),
                                    StudioDpi::dp(18.0, this->window));
    }
    if (this->floatingExitFocusBtn) {
        gtk_widget_set_margin_top(this->floatingExitFocusBtn, StudioDpi::dp(16.0, this->window));
        gtk_widget_set_margin_end(this->floatingExitFocusBtn, StudioDpi::dp(20.0, this->window));
    }
    const int miniIconSz = StudioDpi::dp(15.0, this->window);
    for (GtkWidget* mb: {this->miniBtnPen, this->miniBtnHl, this->miniBtnEraser}) {
        if (mb && GTK_IS_BIN(mb)) {
            if (GtkWidget* ch = gtk_bin_get_child(GTK_BIN(mb)); ch && GTK_IS_IMAGE(ch)) {
                gtk_image_set_pixel_size(GTK_IMAGE(ch), miniIconSz);
            }
        }
    }
    const int swBtnSz = StudioDpi::dp(23.0, this->window);
    const int swAreaSz = StudioDpi::dp(18.0, this->window);
    for (int i = 0; i < 3; ++i) {
        if (this->miniColorBtns[i]) gtk_widget_set_size_request(this->miniColorBtns[i], swBtnSz, swBtnSz);
        if (this->miniColorAreas[i]) gtk_widget_set_size_request(this->miniColorAreas[i], swAreaSz, swAreaSz);
    }
    applyHeaderModeSegLayoutForTier(this->modeSegTier);
    updateSearchCardOffset();
    if (this->floatingHud) {
        this->floatingHud->refreshForDpiAndWidth(this->winXournal ? gtk_widget_get_allocated_width(this->winXournal)
                                                                    : -1);
    }
    if (this->pdfFloatingToolBox) {
        this->pdfFloatingToolBox->refreshDpiMetrics();
    }
    if (this->translatePopover) {
        this->translatePopover->refreshDpiMetrics();
    }
    setDPI();
    if (this->xournal) {
        this->xournal->layoutPages();
    }
    if (this->window) {
        gtk_widget_queue_resize(this->window);
    }
}

void MainWindow::loadMainCSS(GladeSearchpath* gladeSearchPath, const gchar* cssFilename) {
    auto filepath = gladeSearchPath->findFile("", cssFilename);
    gchar* contents = nullptr;
    gsize len = 0;
    if (g_file_get_contents(char_cast(filepath.u8string().c_str()), &contents, &len, nullptr) && contents) {
        gRawMainCssTemplate().assign(contents, len);
        g_free(contents);
        gLastCssUiScale() = -1.0;
        reloadScaledMainCSS(StudioDpi::getUiDpiScale(nullptr));
        return;
    }
    xoj::util::GObjectSPtr<GtkCssProvider> provider(gtk_css_provider_new(), xoj::util::adopt);
    gtk_css_provider_load_from_path(provider.get(), char_cast(filepath.u8string().c_str()), nullptr);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(provider.get()),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}

PdfFloatingToolbox* MainWindow::getPdfToolbox() const { return this->pdfFloatingToolBox.get(); }

FloatingToolbox* MainWindow::getFloatingToolbox() const { return this->floatingToolbox.get(); }

FloatingHud* MainWindow::getFloatingHud() const { return this->floatingHud.get(); }

AcademicTranslatePopover* MainWindow::getTranslatePopover() const { return this->translatePopover.get(); }

void MainWindow::releaseSpacePan() {
    if (!this->spacePanHeld) {
        return;
    }
    this->spacePanHeld = false;
    this->spacePanUsedDrag = false;
    if (this->xournal && this->xournal->getCursor()) {
        this->xournal->getCursor()->updateCursor();
    }
}

void MainWindow::startAiRegionCaptureMode() {
    if (this->xournal && this->xournal->getLayout()) {
        this->xournal->getLayout()->cancelSmoothScroll();
    }
    releaseSpacePan();
    if (this->control && this->control->isEyedropperActive()) {
        this->control->cancelEyedropper();
    }
    this->regionCaptureIntent = RegionCaptureIntent::VisionAsk;
    if (this->btnHeaderAi) {
        gtk_style_context_add_class(gtk_widget_get_style_context(this->btnHeaderAi), "ai-capture-active");
        gtk_widget_queue_draw(this->btnHeaderAi);
    }
    if (this->btnHeaderOcr) {
        gtk_style_context_remove_class(gtk_widget_get_style_context(this->btnHeaderOcr), "ai-capture-active");
        gtk_widget_queue_draw(this->btnHeaderOcr);
    }
    if (this->xournal && this->xournal->getWidget()) {
        if (GdkWindow* gw = gtk_widget_get_window(this->xournal->getWidget())) {
            GdkCursor* cur = gdk_cursor_new_from_name(gtk_widget_get_display(this->xournal->getWidget()), "crosshair");
            gdk_window_set_cursor(gw, cur);
            if (cur) g_object_unref(cur);
        }
    }
    showQuickToolToast("框选公式、图表或手写区域提问（Esc 取消）", Color{0xFF295FCFU}, false);
}

void MainWindow::startOcrRegionCaptureMode() {
    if (this->xournal && this->xournal->getLayout()) {
        this->xournal->getLayout()->cancelSmoothScroll();
    }
    releaseSpacePan();
    if (this->control && this->control->isEyedropperActive()) {
        this->control->cancelEyedropper();
    }
    this->regionCaptureIntent = RegionCaptureIntent::Ocr;
    if (this->btnHeaderOcr) {
        gtk_style_context_add_class(gtk_widget_get_style_context(this->btnHeaderOcr), "ai-capture-active");
        gtk_widget_queue_draw(this->btnHeaderOcr);
    }
    if (this->btnHeaderAi) {
        gtk_style_context_remove_class(gtk_widget_get_style_context(this->btnHeaderAi), "ai-capture-active");
        gtk_widget_queue_draw(this->btnHeaderAi);
    }
    if (this->xournal && this->xournal->getWidget()) {
        if (GdkWindow* gw = gtk_widget_get_window(this->xournal->getWidget())) {
            GdkCursor* cur = gdk_cursor_new_from_name(gtk_widget_get_display(this->xournal->getWidget()), "crosshair");
            gdk_window_set_cursor(gw, cur);
            if (cur) g_object_unref(cur);
        }
    }
    showQuickToolToast("框选扫描件、图片或手写笔记提取文字（Esc 取消）", Color{0xFF295FCFU}, false);
}

void MainWindow::cancelAiRegionCaptureMode() {
    if (this->xournal) {
        for (const auto& pv: this->xournal->getViewPages()) {
            if (pv) {
                pv->cancelAltVisionSelection();
            }
        }
    }
    if (this->regionCaptureIntent == RegionCaptureIntent::None) {
        return;
    }
    this->regionCaptureIntent = RegionCaptureIntent::None;
    if (this->btnHeaderAi) {
        gtk_style_context_remove_class(gtk_widget_get_style_context(this->btnHeaderAi), "ai-capture-active");
        gtk_widget_queue_draw(this->btnHeaderAi);
    }
    if (this->btnHeaderOcr) {
        gtk_style_context_remove_class(gtk_widget_get_style_context(this->btnHeaderOcr), "ai-capture-active");
        gtk_widget_queue_draw(this->btnHeaderOcr);
    }
    if (this->xournal && this->xournal->getCursor()) {
        this->xournal->getCursor()->updateCursor();
    }
}

void MainWindow::refreshAnnotationsSidebar() {
    if (this->control && this->control->getSidebar()) {
        this->control->getSidebar()->refreshAnnotationsTab();
    }
}

void MainWindow::showJumpBackChip(size_t fromPageIdx) {
    this->jumpBackTargetPage = fromPageIdx;
    if (this->floatingHud) {
        this->floatingHud->showJumpBack(fromPageIdx);
    }
}

void MainWindow::initTargetPulseOverlay(GtkOverlay* overlay) {
    if (!overlay || this->targetPulseArea) {
        return;
    }
    this->targetPulseArea = gtk_drawing_area_new();
    gtk_widget_set_name(this->targetPulseArea, "targetPulseArea");
    gtk_widget_set_halign(this->targetPulseArea, GTK_ALIGN_FILL);
    gtk_widget_set_valign(this->targetPulseArea, GTK_ALIGN_FILL);
    gtk_widget_set_can_focus(this->targetPulseArea, FALSE);
    g_signal_connect(
            this->targetPulseArea, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer selfPtr) -> gboolean {
                auto* self = static_cast<MainWindow*>(selfPtr);
                if (!self || self->targetPulseTickId == 0 || !self->xournal || !self->xournal->getWidget()) {
                    return FALSE;
                }
                const double elapsedMs =
                        static_cast<double>(g_get_monotonic_time() - self->targetPulseStartUs) / 1000.0;
                const double sec = std::max(0.0, elapsedMs / 1000.0);
                const double t = std::clamp(elapsedMs / 650.0, 0.0, 1.0);
                const double alpha = (elapsedMs < 90.0)
                                             ? (elapsedMs / 90.0)
                                             : ((elapsedMs < 360.0) ? 1.0 : std::clamp(1.0 - (elapsedMs - 360.0) / 290.0, 0.0, 1.0));
                if (alpha <= 0.01) {
                    return FALSE;
                }
                XojPageView* pv = self->xournal->getViewFor(self->targetPulsePageIdx);
                ScrollHandling* sh = self->xournal->getScrollHandling();
                GtkWidget* sw = gtk_widget_get_ancestor(self->xournal->getWidget(), GTK_TYPE_SCROLLED_WINDOW);
                if (!pv || !sh || !sw) {
                    return FALSE;
                }
                const double zoom = self->xournal->getZoom();
                const auto scroll = sh->getPosition();
                const auto pagePix = pv->getPixelPosition();
                const int vx1 = pagePix.x - static_cast<int>(std::lround(scroll.x)) +
                                static_cast<int>(std::lround(self->targetPulseX1 * zoom));
                const int vy1 = pagePix.y - static_cast<int>(std::lround(scroll.y)) +
                                static_cast<int>(std::lround(self->targetPulseY1 * zoom));
                const int vx2 = pagePix.x - static_cast<int>(std::lround(scroll.x)) +
                                static_cast<int>(std::lround(self->targetPulseX2 * zoom));
                const int vy2 = pagePix.y - static_cast<int>(std::lround(scroll.y)) +
                                static_cast<int>(std::lround(self->targetPulseY2 * zoom));
                int ox = vx1;
                int oy = vy1;
                if (!gtk_widget_translate_coordinates(sw, w, vx1, vy1, &ox, &oy)) {
                    return FALSE;
                }
                // Camera viewfinder snap-focus: 7dp outer frame springs inward to 2dp with ~0.9dp micro-lock bounce
                const double snap = StudioSpring::sample(sec, StudioSpring::Pop);
                const double startPad = StudioDpi::dp(7.0, self->window);
                const double restPad = StudioDpi::dp(2.0, self->window);
                const double expand = std::max(0.5, startPad + (restPad - startPad) * snap);
                (void)t;
                const double rx = ox - expand;
                const double ry = oy - expand;
                const double rw = std::max(12.0, static_cast<double>(vx2 - vx1) + expand * 2.0);
                const double rh = std::max(12.0, static_cast<double>(vy2 - vy1) + expand * 2.0);
                const double rad = 6.0;
                cairo_new_sub_path(cr);
                cairo_arc(cr, rx + rw - rad, ry + rad, rad, -M_PI * 0.5, 0.0);
                cairo_arc(cr, rx + rw - rad, ry + rh - rad, rad, 0.0, M_PI * 0.5);
                cairo_arc(cr, rx + rad, ry + rh - rad, rad, M_PI * 0.5, M_PI);
                cairo_arc(cr, rx + rad, ry + rad, rad, M_PI, M_PI * 1.5);
                cairo_close_path(cr);
                cairo_set_source_rgba(cr, 0.16, 0.37, 0.81, 0.14 * alpha);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0.16, 0.37, 0.81, 0.85 * alpha);
                cairo_set_line_width(cr, 2.2);
                cairo_stroke(cr);
                return FALSE;
            }),
            this);
    gtk_widget_set_no_show_all(this->targetPulseArea, TRUE);
    gtk_widget_hide(this->targetPulseArea);
    gtk_overlay_add_overlay(overlay, this->targetPulseArea);
    gtk_overlay_set_overlay_pass_through(overlay, this->targetPulseArea, TRUE);
}

void MainWindow::stopTargetPulse() {
    if (this->targetPulseTickId != 0) {
        if (this->targetPulseArea && GTK_IS_WIDGET(this->targetPulseArea) &&
            !gtk_widget_in_destruction(this->targetPulseArea)) {
            gtk_widget_remove_tick_callback(this->targetPulseArea, this->targetPulseTickId);
        }
        this->targetPulseTickId = 0;
    }
}

void MainWindow::stopModeSegAnimations() {
    if (this->modeSegAnimTickId != 0) {
        if (this->modeSegmentArea && GTK_IS_WIDGET(this->modeSegmentArea) &&
            !gtk_widget_in_destruction(this->modeSegmentArea)) {
            gtk_widget_remove_tick_callback(this->modeSegmentArea, this->modeSegAnimTickId);
        }
        this->modeSegAnimTickId = 0;
    }
    if (this->modeSegTempInkTickId != 0) {
        if (this->modeSegmentArea && GTK_IS_WIDGET(this->modeSegmentArea) &&
            !gtk_widget_in_destruction(this->modeSegmentArea)) {
            gtk_widget_remove_tick_callback(this->modeSegmentArea, this->modeSegTempInkTickId);
        }
        this->modeSegTempInkTickId = 0;
    }
    if (this->modeSegTempInkHoldTimerId != 0) {
        g_source_remove(this->modeSegTempInkHoldTimerId);
        this->modeSegTempInkHoldTimerId = 0;
    }
}

void MainWindow::stopLassoAiAnim() {
    if (this->lassoAiAnimTickId != 0) {
        if (this->lassoAiPillBox && GTK_IS_WIDGET(this->lassoAiPillBox) &&
            !gtk_widget_in_destruction(this->lassoAiPillBox)) {
            gtk_widget_remove_tick_callback(this->lassoAiPillBox, this->lassoAiAnimTickId);
        }
        this->lassoAiAnimTickId = 0;
    }
}

void MainWindow::initLassoAiPill(GtkOverlay* overlay) {
    if (!overlay || this->lassoAiPillBox) {
        return;
    }
    this->lassoAiPillBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4.0, this->window));
    gtk_widget_set_name(this->lassoAiPillBox, "lassoAiPillBox");
    gtk_widget_set_app_paintable(this->lassoAiPillBox, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->lassoAiPillBox), "modern-pdf-sel-pill");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->lassoAiPillBox), "lasso-ai-pill");
    g_signal_connect(this->lassoAiPillBox, "draw",
                     G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer sp) -> gboolean {
                         auto* self = static_cast<MainWindow*>(sp);
                         const double ww = gtk_widget_get_allocated_width(w);
                         const double hh = gtk_widget_get_allocated_height(w);
                         if (ww <= 8.0 || hh <= 8.0) return FALSE;
                         const bool dark = self && self->darkMode;
                         const double pad = 4.0;
                         const double rw = ww - pad * 2.0;
                         const double rh = hh - pad * 2.0;
                         cairo_save(cr);
                         for (int i = 3; i >= 1; --i) {
                             const double spR = static_cast<double>(i);
                             drawRoundedBoxPath(cr, pad - spR * 0.55, pad + spR * 0.55, rw + spR * 1.1, rh + spR * 0.7,
                                                12.0 + spR * 0.4);
                             cairo_set_source_rgba(cr, dark ? 0.0 : 0.059, dark ? 0.0 : 0.090, dark ? 0.0 : 0.165,
                                                   (dark ? 0.14 : 0.045) / i);
                             cairo_fill(cr);
                         }
                         drawRoundedBoxPath(cr, pad, pad - 1.0, rw, rh, 12.0);
                         if (dark) {
                             cairo_set_source_rgba(cr, 0x22 / 255.0, 0x28 / 255.0, 0x34 / 255.0, 0.99);
                         } else {
                             cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.99);
                         }
                         cairo_fill_preserve(cr);
                         cairo_set_source_rgba(cr, dark ? 1.0 : 0xD3 / 255.0, dark ? 1.0 : 0xDC / 255.0,
                                               dark ? 1.0 : 0xE8 / 255.0, dark ? 0.14 : 1.0);
                         cairo_set_line_width(cr, 1.0);
                         cairo_stroke(cr);
                         cairo_restore(cr);
                         return FALSE;
                     }),
                     this);

    auto makePillBtn = [&](const char* label, const char* cssClass, const char* tooltip, int mode) {
        GtkWidget* b = gtk_button_new_with_label(label);
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_widget_set_tooltip_text(b, tooltip);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), cssClass);
        g_object_set_data(G_OBJECT(b), "lasso-ai-mode", GINT_TO_POINTER(mode));
        g_signal_connect(b, "clicked",
                         G_CALLBACK(+[](GtkButton* btn, gpointer sp) {
                             auto* self = static_cast<MainWindow*>(sp);
                             const int m = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "lasso-ai-mode"));
                             self->triggerLassoAiAction(m);
                         }),
                         this);
        return b;
    };

    enum class LassoCtxGlyph {
        ColorWheel = 0,
        StrokeWeight,
        ImageOpacity,
        Duplicate,
        ArrangeMenu,
        Trash
    };

    auto makeCtxBtn = [&](LassoCtxGlyph glyph, const char* tooltip, GCallback cb) {
        GtkWidget* b = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_widget_set_size_request(b, 28, 28);
        gtk_widget_set_tooltip_text(b, tooltip);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), "pdf-sel-action-btn");
        GtkWidget* area = gtk_drawing_area_new();
        gtk_widget_set_size_request(area, 18, 18);
        g_object_set_data(G_OBJECT(area), "lasso-glyph", GINT_TO_POINTER(static_cast<int>(glyph)));
        auto onDrawGlyph = +[](GtkWidget* w, cairo_t* cr, gpointer sp) -> gboolean {
                    auto* mw = static_cast<MainWindow*>(sp);
                    const auto g = static_cast<LassoCtxGlyph>(
                            GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "lasso-glyph")));
                    const bool dark = mw && mw->darkMode;
                    const double ww = gtk_widget_get_allocated_width(w);
                    const double hh = gtk_widget_get_allocated_height(w);
                    const double sc = std::min(ww, hh) / 18.0;
                    cairo_save(cr);
                    cairo_translate(cr, (ww - 18.0 * sc) * 0.5, (hh - 18.0 * sc) * 0.5);
                    cairo_scale(cr, sc, sc);
                    cairo_set_line_width(cr, 1.65);
                    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                    auto setFg = [&]() {
                        if (dark) {
                            cairo_set_source_rgb(cr, 0xCC / 255.0, 0xD5 / 255.0, 0xE3 / 255.0);
                        } else {
                            cairo_set_source_rgb(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0);
                        }
                    };
                    setFg();
                    switch (g) {
                        case LassoCtxGlyph::ColorWheel: {
                            Color curCol(dark ? 0xFF99BCFFU : 0xFF295FCFU);
                            if (mw && mw->control && mw->control->getToolHandler()) {
                                curCol = mw->control->getToolHandler()->getColor();
                            }
                            cairo_arc(cr, 9.0, 9.0, 6.8, 0.0, 2.0 * M_PI);
                            cairo_stroke(cr);
                            cairo_set_source_rgb(cr, curCol.red / 255.0, curCol.green / 255.0, curCol.blue / 255.0);
                            cairo_arc(cr, 9.0, 9.0, 4.1, 0.0, 2.0 * M_PI);
                            cairo_fill(cr);
                            break;
                        }
                        case LassoCtxGlyph::StrokeWeight:
                            cairo_set_line_width(cr, 1.2);
                            cairo_move_to(cr, 3.0, 4.5);
                            cairo_line_to(cr, 15.0, 4.5);
                            cairo_stroke(cr);
                            cairo_set_line_width(cr, 2.0);
                            cairo_move_to(cr, 3.0, 9.0);
                            cairo_line_to(cr, 15.0, 9.0);
                            cairo_stroke(cr);
                            cairo_set_line_width(cr, 2.9);
                            cairo_move_to(cr, 3.0, 13.7);
                            cairo_line_to(cr, 15.0, 13.7);
                            cairo_stroke(cr);
                            break;
                        case LassoCtxGlyph::ImageOpacity:
                            cairo_arc(cr, 9.0, 9.0, 6.2, 0.0, 2.0 * M_PI);
                            cairo_stroke(cr);
                            cairo_arc(cr, 9.0, 9.0, 6.2, M_PI * 0.5, M_PI * 1.5);
                            cairo_close_path(cr);
                            cairo_fill(cr);
                            break;
                        case LassoCtxGlyph::Duplicate:
                            drawRoundedBoxPath(cr, 6.2, 6.2, 8.6, 8.6, 1.8);
                            cairo_stroke(cr);
                            cairo_move_to(cr, 11.8, 4.8);
                            cairo_line_to(cr, 11.8, 4.2);
                            cairo_arc_negative(cr, 10.2, 4.2, 1.6, 0.0, -M_PI * 0.5);
                            cairo_line_to(cr, 4.8, 2.6);
                            cairo_arc_negative(cr, 4.8, 4.2, 1.6, -M_PI * 0.5, M_PI);
                            cairo_line_to(cr, 3.2, 10.2);
                            cairo_arc_negative(cr, 4.8, 10.2, 1.6, M_PI, M_PI * 0.5);
                            cairo_stroke(cr);
                            break;
                        case LassoCtxGlyph::ArrangeMenu:
                            // Clean 2x2 flip/layer arrange glyph on 18x18 grid
                            cairo_move_to(cr, 9.0, 3.0);
                            cairo_line_to(cr, 9.0, 15.0);
                            cairo_move_to(cr, 6.2, 5.2);
                            cairo_line_to(cr, 2.8, 12.2);
                            cairo_line_to(cr, 6.2, 12.2);
                            cairo_close_path(cr);
                            cairo_fill(cr);
                            cairo_move_to(cr, 11.8, 5.2);
                            cairo_line_to(cr, 15.2, 12.2);
                            cairo_line_to(cr, 11.8, 12.2);
                            cairo_close_path(cr);
                            cairo_stroke(cr);
                            cairo_move_to(cr, 11.8, 14.5);
                            cairo_line_to(cr, 15.2, 14.5);
                            cairo_stroke(cr);
                            break;
                        case LassoCtxGlyph::Trash:
                            if (dark) {
                                cairo_set_source_rgb(cr, 0xF2 / 255.0, 0x7D / 255.0, 0x7D / 255.0);
                            } else {
                                cairo_set_source_rgb(cr, 0xDC / 255.0, 0x4C / 255.0, 0x4C / 255.0);
                            }
                            cairo_move_to(cr, 3.4, 5.2);
                            cairo_line_to(cr, 14.6, 5.2);
                            cairo_move_to(cr, 6.8, 5.2);
                            cairo_line_to(cr, 7.2, 3.0);
                            cairo_line_to(cr, 10.8, 3.0);
                            cairo_line_to(cr, 11.2, 5.2);
                            cairo_move_to(cr, 4.8, 5.4);
                            cairo_line_to(cr, 5.4, 14.6);
                            cairo_line_to(cr, 12.6, 14.6);
                            cairo_line_to(cr, 13.2, 5.4);
                            cairo_move_to(cr, 7.8, 8.2);
                            cairo_line_to(cr, 7.8, 12.0);
                            cairo_move_to(cr, 10.2, 8.2);
                            cairo_line_to(cr, 10.2, 12.0);
                            cairo_stroke(cr);
                            break;
                    }
                    cairo_restore(cr);
                    return FALSE;
                };
        g_signal_connect(area, "draw", G_CALLBACK(onDrawGlyph), this);
        gtk_container_add(GTK_CONTAINER(b), area);
        g_signal_connect(b, "clicked", cb, this);
        return b;
    };

    // Art/creator context actions: unified 18x18 monochrome vector icons
    gtk_box_pack_start(GTK_BOX(this->lassoAiPillBox),
                       makeCtxBtn(LassoCtxGlyph::ColorWheel, "修改选区颜色",
                                  G_CALLBACK(+[](GtkButton*, gpointer sp) {
                                      auto* self = static_cast<MainWindow*>(sp);
                                      if (self->control) {
                                          self->control->showColorChooserDialog();
                                      }
                                  })),
                       FALSE, FALSE, 0);
    auto onStrokeWeightClicked = +[](GtkButton* btn, gpointer sp) {
        auto* self = static_cast<MainWindow*>(sp);
        if (!self || !self->control || !self->control->getToolHandler()) return;
        EditSelection* sel = self->xournal ? self->xournal->getSelection() : nullptr;
        if (!sel) return;

        GtkWidget* pop = gtk_popover_new(GTK_WIDGET(btn));
        gtk_style_context_add_class(gtk_widget_get_style_context(pop), "highlighter-opacity-popover");
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_set_size_request(box, 212, -1);
        gtk_widget_set_margin_start(box, 10);
        gtk_widget_set_margin_end(box, 10);
        gtk_widget_set_margin_top(box, 8);
        gtk_widget_set_margin_bottom(box, 8);

        GtkWidget* relTitle = gtk_label_new("等比缩放线宽（保留粗细层次）");
        gtk_label_set_xalign(GTK_LABEL(relTitle), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(relTitle), "hl-opacity-title");
        gtk_box_pack_start(GTK_BOX(box), relTitle, FALSE, FALSE, 0);

        GtkWidget* relRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_box_set_homogeneous(GTK_BOX(relRow), TRUE);
        static constexpr std::array<std::pair<double, const char*>, 4> kFactors{{
                {0.75, "75%"},
                {0.90, "90%"},
                {1.15, "115%"},
                {1.35, "135%"},
        }};
        for (const auto& [factor, label]: kFactors) {
            GtkWidget* fb = gtk_button_new_with_label(label);
            gtk_button_set_relief(GTK_BUTTON(fb), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(fb, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(fb), "hl-opacity-chip");
            g_object_set_data(G_OBJECT(fb), "rel-factor-pct", GINT_TO_POINTER(static_cast<int>(std::lround(factor * 100.0))));
            auto onFactorClick = +[](GtkButton* b, gpointer mwPtr) {
                auto* mw = static_cast<MainWindow*>(mwPtr);
                if (!mw || !mw->control || !mw->xournal) return;
                EditSelection* s = mw->xournal->getSelection();
                if (!s) return;
                const int pct = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "rel-factor-pct"));
                if (auto undo = s->scaleStrokeWidthsRelative(static_cast<double>(pct) / 100.0)) {
                    if (auto* uh = mw->control->getUndoRedoHandler()) {
                        uh->addUndoAction(std::move(undo));
                    }
                }
            };
            g_signal_connect(fb, "clicked", G_CALLBACK(onFactorClick), self);
            gtk_box_pack_start(GTK_BOX(relRow), fb, TRUE, TRUE, 0);
        }
        gtk_box_pack_start(GTK_BOX(box), relRow, FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);

        GtkWidget* uniTitle = gtk_label_new("统一设为预设粗细");
        gtk_label_set_xalign(GTK_LABEL(uniTitle), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(uniTitle), "hl-opacity-sub");
        gtk_box_pack_start(GTK_BOX(box), uniTitle, FALSE, FALSE, 0);

        GtkWidget* uniRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_box_set_homogeneous(GTK_BOX(uniRow), TRUE);
        static constexpr std::array<std::pair<ToolSize, const char*>, 3> kUni{{
                {TOOL_SIZE_FINE, "细"},
                {TOOL_SIZE_MEDIUM, "中"},
                {TOOL_SIZE_THICK, "粗"},
        }};
        for (const auto& [sz, label]: kUni) {
            GtkWidget* ub = gtk_button_new_with_label(label);
            gtk_button_set_relief(GTK_BUTTON(ub), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(ub, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(ub), "hl-opacity-chip");
            g_object_set_data(G_OBJECT(ub), "uni-tool-sz", GINT_TO_POINTER(static_cast<int>(sz)));
            auto onUniClick = +[](GtkButton* b, gpointer mwPtr) {
                auto* mw = static_cast<MainWindow*>(mwPtr);
                if (!mw || !mw->control || !mw->control->getToolHandler() || !mw->xournal) return;
                EditSelection* s = mw->xournal->getSelection();
                ToolHandler* th = mw->control->getToolHandler();
                if (!s) return;
                const auto next = static_cast<ToolSize>(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "uni-tool-sz")));
                if (auto undo = s->setSize(th->getTool(TOOL_PEN).getThickness(next),
                                           th->getTool(TOOL_HIGHLIGHTER).getThickness(next),
                                           th->getTool(TOOL_ERASER).getThickness(next))) {
                    if (auto* uh = mw->control->getUndoRedoHandler()) {
                        uh->addUndoAction(std::move(undo));
                    }
                }
            };
            g_signal_connect(ub, "clicked", G_CALLBACK(onUniClick), self);
            gtk_box_pack_start(GTK_BOX(uniRow), ub, TRUE, TRUE, 0);
        }
        gtk_box_pack_start(GTK_BOX(box), uniRow, FALSE, FALSE, 0);

        gtk_container_add(GTK_CONTAINER(pop), box);
        gtk_widget_show_all(box);
        gtk_popover_popup(GTK_POPOVER(pop));
        g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
                             GtkWidget* pw = GTK_WIDGET(p);
                             g_object_ref(pw);
                             g_idle_add(
                                     +[](gpointer ud) -> gboolean {
                                         GtkWidget* w = GTK_WIDGET(ud);
                                         if (GTK_IS_POPOVER(w) && !gtk_widget_in_destruction(w)) {
                                             gtk_popover_set_relative_to(GTK_POPOVER(w), nullptr);
                                             gtk_widget_destroy(w);
                                         }
                                         g_object_unref(w);
                                         return G_SOURCE_REMOVE;
                                     },
                                     pw);
                         }),
                         nullptr);
    };
    gtk_box_pack_start(GTK_BOX(this->lassoAiPillBox),
                       makeCtxBtn(LassoCtxGlyph::StrokeWeight, "调整选区笔画粗细（等比缩放 / 统一档位）",
                                  G_CALLBACK(onStrokeWeightClicked)),
                       FALSE, FALSE, 0);
    auto onImgOpacityClicked = +[](GtkButton* btn, gpointer sp) {
        auto* self = static_cast<MainWindow*>(sp);
        EditSelection* sel = self->xournal ? self->xournal->getSelection() : nullptr;
        if (!sel || !sel->hasImage()) return;
        GtkWidget* pop = gtk_popover_new(GTK_WIDGET(btn));
        gtk_style_context_add_class(gtk_widget_get_style_context(pop), "highlighter-opacity-popover");
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_set_size_request(box, 190, -1);
        gtk_widget_set_margin_start(box, 10);
        gtk_widget_set_margin_end(box, 10);
        gtk_widget_set_margin_top(box, 8);
        gtk_widget_set_margin_bottom(box, 8);
        GtkWidget* lbl = gtk_label_new("图片不透明度");
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "hl-opacity-title");
        GtkWidget* sc = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 5.0, 100.0, 5.0);
        gtk_scale_set_draw_value(GTK_SCALE(sc), TRUE);
        gtk_widget_set_valign(sc, GTK_ALIGN_CENTER);
        gtk_style_context_add_class(gtk_widget_get_style_context(sc), "studio-slider");
        gtk_range_set_value(GTK_RANGE(sc), sel->getImageOpacity() * 100.0);

        struct ImgOpUndoCtx {
            MainWindow* mw = nullptr;
            EditSelection* targetSel = nullptr;
            ImageOpacityUndoAction* activeUndo = nullptr;
            std::shared_ptr<bool> alive = std::make_shared<bool>(true);
            bool dragging = false;

            void endMerge() {
                if (activeUndo) {
                    activeUndo->setOnDestroyCallback(nullptr);
                    activeUndo = nullptr;
                }
            }
        };
        auto* opCtx = new ImgOpUndoCtx{self, sel};
        auto onOpCtxDestroy = +[](gpointer p) {
            auto* c = static_cast<ImgOpUndoCtx*>(p);
            if (c->alive) {
                *c->alive = false;
            }
            c->endMerge();
            delete c;
        };
        g_object_set_data_full(G_OBJECT(pop), "img-op-undo-ctx", opCtx, onOpCtxDestroy);

        auto onPress = +[](GtkWidget*, GdkEventButton*, gpointer cp) -> gboolean {
            auto* c = static_cast<ImgOpUndoCtx*>(cp);
            c->dragging = true;
            c->endMerge();
            return FALSE;
        };
        auto onRelease = +[](GtkWidget*, GdkEventButton*, gpointer cp) -> gboolean {
            auto* c = static_cast<ImgOpUndoCtx*>(cp);
            c->dragging = false;
            c->endMerge();
            return FALSE;
        };
        auto onGrabBroken = +[](GtkWidget*, GdkEventGrabBroken*, gpointer cp) -> gboolean {
            auto* c = static_cast<ImgOpUndoCtx*>(cp);
            c->dragging = false;
            c->endMerge();
            return FALSE;
        };
        auto onValueChanged = +[](GtkRange* r, gpointer cp) {
            auto* c = static_cast<ImgOpUndoCtx*>(cp);
            if (!c->mw || c->mw->isDestroying || !c->mw->xournal || !c->mw->control) return;
            EditSelection* s = c->mw->xournal->getSelection();
            if (!s || s != c->targetSel) return;
            const double val = gtk_range_get_value(r) / 100.0;
            const auto oldOpacities = s->getImageOpacities();
            s->setImageOpacity(val);
            // Merge ONLY during an active pointer drag AND while this action stays at the top past any save point.
            if (auto* uh = c->mw->control->getUndoRedoHandler(); !oldOpacities.empty() && uh) {
                if (c->dragging && c->activeUndo &&
                    uh->tryMergeTopAction(c->activeUndo, [&]() { c->activeUndo->updateNewOpacity(val); })) {
                    // Merged atomically under UndoRedoHandler leaf lock.
                } else {
                    c->endMerge();
                    auto act = std::make_unique<ImageOpacityUndoAction>(s->getView()->getPage(), oldOpacities, val);
                    if (c->dragging) {
                        ImageOpacityUndoAction* rawPtr = act.get();
                        std::weak_ptr<bool> weakAlive = c->alive;
                        rawPtr->setOnDestroyCallback([c, weakAlive, rawPtr]() {
                            if (auto alive = weakAlive.lock(); alive && *alive && c->activeUndo == rawPtr) {
                                c->activeUndo = nullptr;
                            }
                        });
                        c->activeUndo = rawPtr;
                    }
                    uh->addUndoAction(std::move(act));
                }
            }
        };

        gtk_widget_add_events(sc, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK);
        g_signal_connect(sc, "button-press-event", G_CALLBACK(onPress), opCtx);
        g_signal_connect(sc, "button-release-event", G_CALLBACK(onRelease), opCtx);
        g_signal_connect(sc, "grab-broken-event", G_CALLBACK(onGrabBroken), opCtx);
        g_signal_connect(sc, "value-changed", G_CALLBACK(onValueChanged), opCtx);
        gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), sc, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(pop), box);
        gtk_widget_show_all(box);
        gtk_popover_popup(GTK_POPOVER(pop));
        g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
                             GtkWidget* pw = GTK_WIDGET(p);
                             g_object_ref(pw);
                             g_idle_add(
                                     +[](gpointer ud) -> gboolean {
                                         GtkWidget* w = GTK_WIDGET(ud);
                                         if (GTK_IS_POPOVER(w) && !gtk_widget_in_destruction(w)) {
                                             gtk_popover_set_relative_to(GTK_POPOVER(w), nullptr);
                                             gtk_widget_destroy(w);
                                         }
                                         g_object_unref(w);
                                         return G_SOURCE_REMOVE;
                                     },
                                     pw);
                         }),
                         nullptr);
    };
    GtkWidget* imgOpacityBtn = makeCtxBtn(LassoCtxGlyph::ImageOpacity, "调整参考图不透明度（垫底描图）",
                                          G_CALLBACK(onImgOpacityClicked));
    g_object_set_data(G_OBJECT(this->lassoAiPillBox), "lasso-img-opacity-btn", imgOpacityBtn);
    gtk_box_pack_start(GTK_BOX(this->lassoAiPillBox), imgOpacityBtn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->lassoAiPillBox),
                       makeCtxBtn(LassoCtxGlyph::Duplicate, "原地复制克隆",
                                  G_CALLBACK(+[](GtkButton*, gpointer sp) {
                                      auto* self = static_cast<MainWindow*>(sp);
                                      if (self->xournal && self->xournal->getSelection()) {
                                          self->xournal->getSelection()->copySelection();
                                      }
                                  })),
                       FALSE, FALSE, 0);
    auto onArrangeClicked = +[](GtkButton* btn, gpointer sp) {
        auto* self = static_cast<MainWindow*>(sp);
        if (!self || !self->xournal || !self->xournal->getSelection()) return;
        GtkWidget* pop = gtk_popover_new(GTK_WIDGET(btn));
        gtk_popover_set_position(GTK_POPOVER(pop), GTK_POS_TOP);
        gtk_style_context_add_class(gtk_widget_get_style_context(pop), "highlighter-opacity-popover");
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_set_size_request(box, 196, -1);
        gtk_widget_set_margin_start(box, 10);
        gtk_widget_set_margin_end(box, 10);
        gtk_widget_set_margin_top(box, 8);
        gtk_widget_set_margin_bottom(box, 8);

        GtkWidget* title = gtk_label_new("变换与层级排列");
        gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
        gtk_style_context_add_class(gtk_widget_get_style_context(title), "hl-opacity-title");
        gtk_box_pack_start(GTK_BOX(box), title, FALSE, FALSE, 0);

        GtkWidget* grid = gtk_grid_new();
        gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
        gtk_grid_set_column_spacing(GTK_GRID(grid), 4);
        gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);

        auto addCell = [&](int col, int row, const char* label, GCallback cb) {
            GtkWidget* cbBtn = gtk_button_new_with_label(label);
            gtk_button_set_relief(GTK_BUTTON(cbBtn), GTK_RELIEF_NONE);
            gtk_widget_set_can_focus(cbBtn, FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(cbBtn), "hl-opacity-chip");
            g_signal_connect(cbBtn, "clicked", cb, self);
            gtk_grid_attach(GTK_GRID(grid), cbBtn, col, row, 1, 1);
        };
        addCell(0, 0, "⇄ 水平翻转",
                G_CALLBACK(+[](GtkButton*, gpointer p) {
                    auto* mw = static_cast<MainWindow*>(p);
                    if (mw->xournal && mw->xournal->getSelection()) mw->xournal->getSelection()->flip(true);
                }));
        addCell(1, 0, "⇅ 垂直翻转",
                G_CALLBACK(+[](GtkButton*, gpointer p) {
                    auto* mw = static_cast<MainWindow*>(p);
                    if (mw->xournal && mw->xournal->getSelection()) mw->xournal->getSelection()->flip(false);
                }));
        addCell(0, 1, "⤒ 置于顶层",
                G_CALLBACK(+[](GtkButton*, gpointer p) {
                    auto* mw = static_cast<MainWindow*>(p);
                    if (mw->control) mw->control->reorderSelection(EditSelection::OrderChange::BringToFront);
                }));
        addCell(1, 1, "⤓ 置于底层",
                G_CALLBACK(+[](GtkButton*, gpointer p) {
                    auto* mw = static_cast<MainWindow*>(p);
                    if (mw->control) mw->control->reorderSelection(EditSelection::OrderChange::SendToBack);
                }));

        gtk_box_pack_start(GTK_BOX(box), grid, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(pop), box);
        gtk_widget_show_all(box);
        gtk_popover_popup(GTK_POPOVER(pop));
        g_signal_connect(pop, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
                             GtkWidget* pw = GTK_WIDGET(p);
                             g_object_ref(pw);
                             g_idle_add(
                                     +[](gpointer ud) -> gboolean {
                                         GtkWidget* w = GTK_WIDGET(ud);
                                         if (GTK_IS_POPOVER(w) && !gtk_widget_in_destruction(w)) {
                                             gtk_popover_set_relative_to(GTK_POPOVER(w), nullptr);
                                             gtk_widget_destroy(w);
                                         }
                                         g_object_unref(w);
                                         return G_SOURCE_REMOVE;
                                     },
                                     pw);
                         }),
                         nullptr);
    };
    gtk_box_pack_start(GTK_BOX(this->lassoAiPillBox),
                       makeCtxBtn(LassoCtxGlyph::ArrangeMenu, "变换与排列（翻转 / 置顶 / 置底）",
                                  G_CALLBACK(onArrangeClicked)),
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->lassoAiPillBox),
                       makeCtxBtn(LassoCtxGlyph::Trash, "删除选区 (Delete)",
                                  G_CALLBACK(+[](GtkButton*, gpointer sp) {
                                      auto* self = static_cast<MainWindow*>(sp);
                                      if (self->xournal) {
                                          self->xournal->deleteSelection();
                                      }
                                  })),
                       FALSE, FALSE, 0);

    GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_margin_top(sep, 6);
    gtk_widget_set_margin_bottom(sep, 6);
    gtk_box_pack_start(GTK_BOX(this->lassoAiPillBox), sep, FALSE, FALSE, 2);

    gtk_box_pack_start(GTK_BOX(this->lassoAiPillBox),
                       makePillBtn("⛶ OCR", "pdf-sel-action-btn", "忠实识别圈选手写与印刷文字", 3),
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->lassoAiPillBox),
                       makePillBtn("∑ 公式", "pdf-sel-action-btn", "识别圈选公式并提取 LaTeX", 1),
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->lassoAiPillBox),
                       makePillBtn("✦ 批改", "pdf-sel-ai-btn", "将题干与手写推导一并发送给 AI 检查步骤", 0),
                       FALSE, FALSE, 0);

    gtk_widget_show_all(this->lassoAiPillBox);
    gtk_widget_set_no_show_all(this->lassoAiPillBox, TRUE);
    gtk_widget_set_opacity(this->lassoAiPillBox, 0.0);
    gtk_widget_hide(this->lassoAiPillBox);
    gtk_overlay_add_overlay(overlay, this->lassoAiPillBox);
    gtk_overlay_set_overlay_pass_through(overlay, this->lassoAiPillBox, TRUE);
}

std::string MainWindow::captureLassoSelectionWithContextPng(EditSelection* sel, size_t& outPageIdx,
                                                            size_t& outPdfPageNr, XojPdfRectangle& outRect,
                                                            std::string& outFallbackText, bool tightCrop) {
    outPageIdx = 0;
    outPdfPageNr = npos;
    outRect = {0, 0, 0, 0};
    outFallbackText.clear();
    if (!sel || !sel->getView() || !this->control || !this->control->getDocument()) {
        return {};
    }
    PageRef page = sel->getSourcePage();
    if (!page) {
        return {};
    }
    Document* doc = this->control->getDocument();
    const auto r = sel->getRect();
    const double pageW = std::max(10.0, page->getWidth());
    const double pageH = std::max(10.0, page->getHeight());

    // OCR uses exact zero-bleed lasso bounds (never pulls outside pixels); grading expands upward for problem statement.
    double rx1 = 0.0;
    double ry1 = 0.0;
    double rx2 = 0.0;
    double ry2 = 0.0;
    if (tightCrop) {
        rx1 = std::clamp(r.x, 0.0, pageW);
        ry1 = std::clamp(r.y, 0.0, pageH);
        rx2 = std::clamp(r.x + std::max(0.0, r.width), 0.0, pageW);
        ry2 = std::clamp(r.y + std::max(0.0, r.height), 0.0, pageH);
        if (rx2 - rx1 < 2.0 || ry2 - ry1 < 2.0) {
            return {};
        }
    } else {
        rx1 = std::max(0.0, r.x - 36.0);
        ry1 = std::max(0.0, r.y - 52.0);
        rx2 = std::min(pageW, r.x + std::max(12.0, r.width) + 36.0);
        ry2 = std::min(pageH, r.y + std::max(12.0, r.height) + 20.0);
        if (rx2 - rx1 < 8.0 || ry2 - ry1 < 8.0) {
            return {};
        }
    }
    outRect = {rx1, ry1, rx2, ry2};

    std::string pngBytes;
    {
        std::shared_lock<Document> docLock(*doc);
        outPageIdx = doc->indexOf(page);
        outPdfPageNr = page->getPdfPageNr();
        auto pdfPg = (outPdfPageNr != npos) ? doc->getPdfPage(outPdfPageNr) : nullptr;

        const double selW = rx2 - rx1;
        const double selH = ry2 - ry1;
        const double maxDim = std::max({selW, selH, 1.0});
        const double maxPx = tightCrop ? 1152.0 : 1280.0;
        const double effScale = std::min(tightCrop ? 2.0 : 2.2, maxPx / maxDim);
        const int cropPxW = std::max(1, static_cast<int>(std::ceil(selW * effScale)));
        const int cropPxH = std::max(1, static_cast<int>(std::ceil(selH * effScale)));
        const int imgW = std::clamp(cropPxW, 32, static_cast<int>(maxPx));
        const int imgH = std::clamp(cropPxH, 32, static_cast<int>(maxPx));
        // Pad tiny selections strictly with white pixels so no outside page content leaks into OCR.
        const double padOffX = std::max(0.0, (imgW - selW * effScale) * 0.5);
        const double padOffY = std::max(0.0, (imgH - selH * effScale) * 0.5);

        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, imgW, imgH);
        if (cairo_surface_status(surf) == CAIRO_STATUS_SUCCESS) {
            cairo_t* cr = cairo_create(surf);
            cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
            cairo_paint(cr);
            cairo_save(cr);
            cairo_translate(cr, padOffX, padOffY);
            cairo_scale(cr, effScale, effScale);
            cairo_translate(cr, -rx1, -ry1);
            cairo_rectangle(cr, rx1, ry1, selW, selH);
            cairo_clip(cr);
            if (pdfPg) {
                pdfPg->render(cr);
                outFallbackText = pdfPg->selectText(outRect, XojPdfPageSelectionStyle::Area);
            }
            DocumentView localView;
            xoj::view::BackgroundFlags noPdf = {xoj::view::HIDE_PDF_BACKGROUND, xoj::view::SHOW_IMAGE_BACKGROUND,
                                                xoj::view::SHOW_RULING_BACKGROUND,
                                                xoj::view::DONT_FORCE_BACKGROUND_COLOR,
                                                xoj::view::USE_DOCUMENT_VISIBILITY};
            localView.drawPage(page, cr, true, noPdf);
            // Crucial: selected strokes live inside EditSelection while active, not yet committed back to Layer!
            sel->paintElementsOnly(cr, 1.0);
            cairo_restore(cr);
            cairo_destroy(cr);

            pngBytes = AcademicTranslate::DocumentContextExtractor::encodeSurfaceToFastImageBase64AndDestroy(
                    surf, tightCrop ? 90 : 86);
        } else {
            cairo_surface_destroy(surf);
        }
    }
    return pngBytes;
}

void MainWindow::triggerLassoAiAction(int mode) {
    if (!this->xournal || !this->translatePopover) {
        return;
    }
    EditSelection* sel = this->xournal->getSelection();
    if (!sel) {
        return;
    }
    size_t pageIdx = 0;
    size_t pdfPageNr = npos;
    XojPdfRectangle rect{0, 0, 0, 0};
    std::string fallbackText;
    const bool isOcrMode = (mode == 3);
    const std::string pngB64 = captureLassoSelectionWithContextPng(sel, pageIdx, pdfPageNr, rect, fallbackText, isOcrMode);
    if (pngB64.empty()) {
        showQuickToolToast("选区截图失败，请重试", Color{0xFFDC2626U}, false);
        return;
    }
    const auto r = sel->getRect();
    int ax = 160;
    int ay = 180;
    if (XojPageView* pv = sel->getView()) {
        const auto wp = pv->toWidgetCoordinates(xoj::util::Point<double>{r.x + r.width, r.y + r.height});
        ax = static_cast<int>(std::lround(wp.x));
        ay = static_cast<int>(std::lround(wp.y));
    }
    this->translatePopover->showVisionSelection(pageIdx, pdfPageNr, pngB64, fallbackText, rect, ax, ay, false, isOcrMode);
    if (isOcrMode) {
        return;
    }
    if (mode == 0) {
        this->translatePopover->sendAiUserPrompt(
                "请结合题干仔细检查我圈出的手写推导或解题步骤：若完全正确请简要肯定；若有错漏，请一针见血指出从哪一步开始出错、错因（如符号、等价代换条件、漏项）以及正确写法。",
                AcademicTranslate::AiTaskKind::VisionAsk, pngB64, "批改圈选的手写推导");
    } else if (mode == 1) {
        this->translatePopover->sendAiUserPrompt(
                "请准确识别圈选中的手写与印刷公式，给出干净的 LaTeX 源码（用 $$ 包裹公式块）及简要含义解析。",
                AcademicTranslate::AiTaskKind::VisionAsk, pngB64, "识别公式并提取 LaTeX");
    }
}

bool MainWindow::triggerVisionAskForPdfRect(size_t pageIdx, size_t pdfPageNr, const XojPdfRectangle& rect,
                                            const std::string& fallbackText, int wx, int wy) {
    if (!this->control || !this->translatePopover) {
        return false;
    }
    Document* doc = this->control->getDocument();
    if (!doc) {
        return false;
    }
    const double rx1 = std::min(rect.x1, rect.x2);
    const double ry1 = std::min(rect.y1, rect.y2);
    const double rx2 = std::max(rect.x1, rect.x2);
    const double ry2 = std::max(rect.y1, rect.y2);
    if ((rx2 - rx1) < 8.0 || (ry2 - ry1) < 8.0) {
        return false;
    }

    std::string pngBytes;
    {
        std::shared_lock<Document> docLock(*doc);
        if (pageIdx >= doc->getPageCount()) {
            return false;
        }
        PageRef page = doc->getPage(pageIdx);
        auto pdfPg = (pdfPageNr != npos) ? doc->getPdfPage(pdfPageNr) : nullptr;

        const double selW = rx2 - rx1;
        const double selH = ry2 - ry1;
        const double maxDim = std::max({selW, selH, 1.0});
        const double effScale = std::min(2.5, 1600.0 / maxDim);
        const int imgW = std::clamp(static_cast<int>(std::ceil(selW * effScale)), 32, 1600);
        const int imgH = std::clamp(static_cast<int>(std::ceil(selH * effScale)), 32, 1600);

        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, imgW, imgH);
        if (cairo_surface_status(surf) == CAIRO_STATUS_SUCCESS) {
            cairo_t* cr = cairo_create(surf);
            cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
            cairo_paint(cr);
            cairo_save(cr);
            cairo_scale(cr, effScale, effScale);
            cairo_translate(cr, -rx1, -ry1);
            cairo_rectangle(cr, rx1, ry1, selW, selH);
            cairo_clip(cr);
            if (pdfPg) {
                pdfPg->render(cr);
            }
            DocumentView localView;
            xoj::view::BackgroundFlags noPdf = {xoj::view::HIDE_PDF_BACKGROUND, xoj::view::SHOW_IMAGE_BACKGROUND,
                                                xoj::view::SHOW_RULING_BACKGROUND,
                                                xoj::view::DONT_FORCE_BACKGROUND_COLOR,
                                                xoj::view::USE_DOCUMENT_VISIBILITY};
            localView.drawPage(page, cr, true, noPdf);
            cairo_restore(cr);
            cairo_destroy(cr);

            cairo_surface_write_to_png_stream(
                    surf,
                    +[](void* closure, const unsigned char* data, unsigned int length) -> cairo_status_t {
                        static_cast<std::string*>(closure)->append(reinterpret_cast<const char*>(data), length);
                        return CAIRO_STATUS_SUCCESS;
                    },
                    &pngBytes);
        }
        cairo_surface_destroy(surf);
    }

    const std::string pngB64 = TranslateCrypto::base64Encode(pngBytes);
    if (pngB64.empty()) {
        return false;
    }
    this->translatePopover->showVisionSelection(pageIdx, pdfPageNr, pngB64, fallbackText, rect, wx, wy, false);
    return true;
}

void MainWindow::syncLassoAiActionBar() {
    if (!this->lassoAiPillBox || !this->canvasOverlayWidget || this->isDestroying) {
        return;
    }
    EditSelection* sel = this->xournal ? this->xournal->getSelection() : nullptr;
    const bool shouldShow = (sel != nullptr && !sel->isMoving() && !sel->isDeleting() && sel->getView() != nullptr &&
                             !this->rightAiClosingAnim &&
                             !(this->rightAiDrawerVisible && this->rightAiLayoutTier == RightAiLayoutTier::FullHeightSheet));
    if (shouldShow) {
        if (auto* imgBtn = GTK_WIDGET(g_object_get_data(G_OBJECT(this->lassoAiPillBox), "lasso-img-opacity-btn"))) {
            gtk_widget_set_visible(imgBtn, sel->hasImage());
        }
        XojPageView* pv = sel->getView();
        const auto r = sel->getRect();
        const auto wr = pv->toWidgetCoordinates(r);
        int cx = static_cast<int>(std::lround(wr.x + wr.width * 0.5));
        int cyTop = static_cast<int>(std::lround(wr.y));
        int cyBot = static_cast<int>(std::lround(wr.y + wr.height));
        if (this->winXournal && this->canvasOverlayWidget) {
            int tx = 0, ty = 0;
            if (gtk_widget_translate_coordinates(this->winXournal, GTK_WIDGET(this->canvasOverlayWidget), 0, 0, &tx, &ty)) {
                cx += tx;
                cyTop += ty;
                cyBot += ty;
            }
        }
        const bool wasHidden = !this->lassoAiVisible;
        const bool anchorMoved = (std::abs(cx - this->lassoAiAnchorX) >= 1) ||
                                 (std::abs(cyTop - this->lassoAiAnchorY) >= 1) ||
                                 (std::abs(cyBot - this->lassoAiAnchorBottomY) >= 1);
        if (wasHidden) {
            this->lassoAiLockedSide = 0;
        }
        this->lassoAiAnchorX = cx;
        this->lassoAiAnchorY = cyTop;
        this->lassoAiAnchorBottomY = cyBot;
        this->lassoAiVisible = true;
        gtk_overlay_set_overlay_pass_through(this->canvasOverlayWidget, this->lassoAiPillBox, FALSE);
        if (wasHidden || !this->lassoAiShowing) {
            this->lassoAiShowing = true;
            if (isReduceMotionEnabled() || !gtk_widget_get_mapped(this->window)) {
                stopLassoAiAnim();
                this->lassoAiOpacity = 1.0;
                this->lassoAiSlideProgress = 1.0;
                this->lassoAiLastOffsetPx = 0;
                gtk_widget_set_opacity(this->lassoAiPillBox, 1.0);
                gtk_widget_show(this->lassoAiPillBox);
            } else {
                stopLassoAiAnim();
                this->lassoAiFromOpacity = this->lassoAiOpacity;
                this->lassoAiSlideProgress = 0.0;
                this->lassoAiLastOffsetPx = 0;
                this->lassoAiAnimStartUs = g_get_monotonic_time();
                gtk_widget_show(this->lassoAiPillBox);
                this->lassoAiAnimTickId = gtk_widget_add_tick_callback(
                        this->lassoAiPillBox,
                        +[](GtkWidget* w, GdkFrameClock* clk, gpointer sp) -> gboolean {
                            auto* self = static_cast<MainWindow*>(sp);
                            const double ms =
                                    static_cast<double>(StudioSpring::frameTimeUs(clk) - self->lassoAiAnimStartUs) /
                                    1000.0;
                            const double sec = std::max(0.0, ms / 1000.0);
                            const double opT = std::clamp(ms / 110.0, 0.0, 1.0);
                            const double inv = 1.0 - opT;
                            const double opEase = 1.0 - inv * inv * inv;
                            self->lassoAiOpacity = self->lassoAiFromOpacity + (1.0 - self->lassoAiFromOpacity) * opEase;
                            self->lassoAiSlideProgress = StudioSpring::sample(sec, StudioSpring::Float);
                            gtk_widget_set_opacity(w, std::clamp(self->lassoAiOpacity, 0.0, 1.0));
                            const int dir = (self->lassoAiLockedSide > 0) ? -1 : 1;
                            const int offY = dir * static_cast<int>(
                                                           std::lround((1.0 - self->lassoAiSlideProgress) *
                                                                       StudioDpi::dp(6.0, self->window)));
                            if (self->canvasOverlayWidget && offY != self->lassoAiLastOffsetPx) {
                                gtk_widget_queue_allocate(GTK_WIDGET(self->canvasOverlayWidget));
                            }
                            if (ms >= 250.0) {
                                self->lassoAiOpacity = 1.0;
                                self->lassoAiSlideProgress = 1.0;
                                gtk_widget_set_opacity(w, 1.0);
                                if (self->canvasOverlayWidget && self->lassoAiLastOffsetPx != 0) {
                                    gtk_widget_queue_allocate(GTK_WIDGET(self->canvasOverlayWidget));
                                }
                                self->lassoAiAnimTickId = 0;
                                return G_SOURCE_REMOVE;
                            }
                            return G_SOURCE_CONTINUE;
                        },
                        this, nullptr);
            }
        }
        if (wasHidden || anchorMoved) {
            gtk_widget_queue_allocate(GTK_WIDGET(this->canvasOverlayWidget));
        }
    } else if (this->lassoAiVisible || this->lassoAiShowing) {
        this->lassoAiVisible = false;
        this->lassoAiShowing = false;
        this->lassoAiLockedSide = 0;
        gtk_overlay_set_overlay_pass_through(this->canvasOverlayWidget, this->lassoAiPillBox, TRUE);
        if (isReduceMotionEnabled() || !gtk_widget_get_mapped(this->window)) {
            stopLassoAiAnim();
            this->lassoAiOpacity = 0.0;
            gtk_widget_set_opacity(this->lassoAiPillBox, 0.0);
            gtk_widget_hide(this->lassoAiPillBox);
        } else {
            stopLassoAiAnim();
            this->lassoAiFromOpacity = this->lassoAiOpacity;
            this->lassoAiAnimStartUs = g_get_monotonic_time();
            this->lassoAiAnimTickId = gtk_widget_add_tick_callback(
                    this->lassoAiPillBox,
                    +[](GtkWidget* w, GdkFrameClock*, gpointer sp) -> gboolean {
                        auto* self = static_cast<MainWindow*>(sp);
                        const double ms = static_cast<double>(g_get_monotonic_time() - self->lassoAiAnimStartUs) / 1000.0;
                        const double rawT = std::clamp(ms / 95.0, 0.0, 1.0);
                        const double inv = 1.0 - rawT;
                        const double ease = 1.0 - inv * inv * inv;
                        self->lassoAiOpacity = self->lassoAiFromOpacity * (1.0 - ease);
                        gtk_widget_set_opacity(w, self->lassoAiOpacity);
                        if (rawT >= 1.0) {
                            self->lassoAiOpacity = 0.0;
                            self->lassoAiAnimTickId = 0;
                            gtk_widget_hide(w);
                            return G_SOURCE_REMOVE;
                        }
                        return G_SOURCE_CONTINUE;
                    },
                    this, nullptr);
        }
    }
}

void MainWindow::flashTargetRect(size_t pageIdx, const XojPdfRectangle& pdfRect) {
    if (!this->targetPulseArea || isReduceMotionEnabled()) {
        return;
    }
    this->targetPulsePageIdx = pageIdx;
    this->targetPulseX1 = std::min(pdfRect.x1, pdfRect.x2);
    this->targetPulseY1 = std::min(pdfRect.y1, pdfRect.y2);
    this->targetPulseX2 = std::max(pdfRect.x1, pdfRect.x2);
    this->targetPulseY2 = std::max(pdfRect.y1, pdfRect.y2);
    this->targetPulseStartUs = g_get_monotonic_time();
    if (this->targetPulseTickId != 0) {
        gtk_widget_remove_tick_callback(this->targetPulseArea, this->targetPulseTickId);
        this->targetPulseTickId = 0;
    }
    gtk_widget_show(this->targetPulseArea);
    this->targetPulseTickId = gtk_widget_add_tick_callback(
            this->targetPulseArea,
            +[](GtkWidget* w, GdkFrameClock*, gpointer p) -> gboolean {
                auto* self = static_cast<MainWindow*>(p);
                const double elapsedMs = static_cast<double>(g_get_monotonic_time() - self->targetPulseStartUs) / 1000.0;
                gtk_widget_queue_draw(w);
                if (elapsedMs >= 650.0) {
                    self->targetPulseTickId = 0;
                    gtk_widget_hide(w);
                    return G_SOURCE_REMOVE;
                }
                return G_SOURCE_CONTINUE;
            },
            this, nullptr);
}

void MainWindow::initFavoritePenCluster() {
    // Removed per user design review: keep top floating toolbar clean and airy, ending at color wheel.
    return;
}

#if 0
void MainWindow::initFavoritePenCluster_unused() {
    if (!this->topPillContainer || this->favPenCluster) {
        return;
    }
    this->favPenCluster = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_widget_set_valign(this->favPenCluster, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(this->favPenCluster), "fav-pen-cluster");
    gtk_style_context_add_class(gtk_widget_get_style_context(this->favPenCluster), "fav-paper-strip");

    // No leading separator needed inside the continuous shared sample-paper strip
    struct SlotCtx {
        MainWindow* win;
        size_t idx;
    };

    for (size_t i = 0; i < Settings::FAVORITE_PEN_COUNT; ++i) {
        GtkWidget* btn = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(btn, FALSE);
        gtk_widget_set_size_request(btn, 34, 30);
        gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), "fav-pen-slot");

        GtkWidget* area = gtk_drawing_area_new();
        gtk_widget_set_size_request(area, 28, 22);
        gtk_container_add(GTK_CONTAINER(btn), area);

        auto* drawCtx = new SlotCtx{this, i};
        auto drawSlot = +[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
            auto* c = static_cast<SlotCtx*>(p);
            if (!c->win->control || !c->win->control->getSettings()) {
                return FALSE;
            }
            const auto& preset = c->win->control->getSettings()->getFavoritePen(c->idx);
            const double ww = gtk_widget_get_allocated_width(w);
            const double hh = gtk_widget_get_allocated_height(w);
            const double r = ((preset.color >> 16) & 0xFFU) / 255.0;
            const double g = ((preset.color >> 8) & 0xFFU) / 255.0;
            const double b = (preset.color & 0xFFU) / 255.0;
            const bool isHl = (preset.toolType == static_cast<int>(TOOL_HIGHLIGHTER));
            const bool isLine = (preset.drawingType == static_cast<int>(DRAWING_TYPE_LINE));
            const double lum = 0.2126 * r + 0.7152 * g + 0.0722 * b;

            const double sx = ww / 28.0;
            const double sy = hh / 22.0;
            const double sm = std::min(sx, sy);

            // Left-to-right 220ms draw-in clip animation on active slot switch
            const auto animFracPtr = static_cast<const double*>(g_object_get_data(G_OBJECT(w), "draw-in-frac"));
            const double drawFrac = animFracPtr ? std::clamp(*animFracPtr, 0.0, 1.0) : 1.0;

            cairo_save(cr);
            if (drawFrac < 0.999) {
                cairo_rectangle(cr, 0.0, 0.0, ww * drawFrac, hh);
                cairo_clip(cr);
            }

            // Harmonious 28x22 calligraphic sample strokes with generous breathing room
            const int szIdx = std::clamp(preset.size, 0, 4);
            if (isHl) {
                static constexpr double kHlSampleWidths[5] = {3.6, 4.1, 4.6, 5.1, 5.6};
                const double alpha = std::clamp(preset.opacity / 100.0 + 0.14, 0.44, 0.78);
                const double lw = kHlSampleWidths[szIdx] * sm;

                auto traceHlPath = [&]() {
                    if (isLine) {
                        cairo_move_to(cr, 5.8 * sx, 15.5 * sy);
                        cairo_line_to(cr, 22.2 * sx, 6.2 * sy);
                    } else {
                        cairo_move_to(cr, 5.0 * sx, 15.6 * sy);
                        cairo_curve_to(cr, 9.6 * sx, 4.8 * sy, 17.8 * sx, 16.8 * sy, 23.0 * sx, 6.0 * sy);
                    }
                };

                // Subtle pigment edge on light inks (e.g. lemon yellow) so it stays crisp on light sample paper
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                if (lum > 0.70) {
                    traceHlPath();
                    cairo_set_line_width(cr, lw + 1.0 * sm);
                    cairo_set_source_rgba(cr, r * 0.76, g * 0.72, b * 0.45, alpha * 0.55);
                    cairo_stroke(cr);
                }
                traceHlPath();
                cairo_set_line_width(cr, lw);
                cairo_set_source_rgba(cr, r, g, b, alpha);
                cairo_stroke(cr);
            } else {
                static constexpr double kPenSampleWidths[5] = {1.45, 1.85, 2.30, 2.80, 3.30};
                const double lw = kPenSampleWidths[szIdx] * sm;
                cairo_set_line_width(cr, lw);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                if (preset.lineStyle == "dash") {
                    const double dashes[2] = {3.8, 2.8};
                    cairo_set_dash(cr, dashes, 2, 0.0);
                } else if (preset.lineStyle == "dot") {
                    const double dashes[2] = {0.8, 3.0};
                    cairo_set_dash(cr, dashes, 2, 0.0);
                } else if (preset.lineStyle == "dashdot") {
                    const double dashes[4] = {4.2, 2.2, 0.8, 2.2};
                    cairo_set_dash(cr, dashes, 4, 0.0);
                } else {
                    cairo_set_dash(cr, nullptr, 0, 0.0);
                }
                cairo_set_source_rgb(cr, r, g, b);
                if (isLine) {
                    cairo_move_to(cr, 5.8 * sx, 15.5 * sy);
                    cairo_line_to(cr, 22.2 * sx, 6.2 * sy);
                    cairo_stroke(cr);
                    cairo_set_dash(cr, nullptr, 0, 0.0);
                    cairo_arc(cr, 5.8 * sx, 15.5 * sy, 1.45 * sm, 0.0, 2.0 * M_PI);
                    cairo_arc(cr, 22.2 * sx, 6.2 * sy, 1.45 * sm, 0.0, 2.0 * M_PI);
                    cairo_fill(cr);
                } else {
                    cairo_move_to(cr, 5.0 * sx, 15.6 * sy);
                    cairo_curve_to(cr, 9.6 * sx, 4.8 * sy, 17.8 * sx, 16.8 * sy, 23.0 * sx, 6.0 * sy);
                    cairo_stroke(cr);
                }
            }
            cairo_restore(cr);

            // Short brand-blue indicator bar under active favorite pen slot
            if (static_cast<int>(c->idx) == c->win->activeFavoritePenSlot) {
                const double barW = 10.0;
                const double barH = 2.0;
                const double bx = (ww - barW) * 0.5;
                const double by = hh - barH - 0.2;
                drawRoundedBoxPath(cr, bx, by, barW, barH, barH * 0.5);
                cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
                cairo_fill(cr);
            }
            return FALSE;
        };
        g_signal_connect_data(
                area, "draw", G_CALLBACK(drawSlot), drawCtx,
                [](gpointer p, GClosure*) { delete static_cast<SlotCtx*>(p); }, GConnectFlags(0));

        g_signal_connect_data(
                btn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer p) {
                    auto* c = static_cast<SlotCtx*>(p);
                    if (c->win->favLongPressTriggered) {
                        c->win->favLongPressTriggered = false;
                        return;
                    }
                    c->win->applyFavoritePenSlot(c->idx);
                }),
                new SlotCtx{this, i}, [](gpointer p, GClosure*) { delete static_cast<SlotCtx*>(p); }, GConnectFlags(0));

        gtk_widget_add_events(btn, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK);
        auto onFavPress = +[](GtkWidget* widget, GdkEventButton* ev, gpointer p) -> gboolean {
            auto* c = static_cast<SlotCtx*>(p);
            if (!ev) {
                return FALSE;
            }
            if (ev->button == 3) {
                c->win->openFavoritePenEditor(c->idx, widget);
                return TRUE;
            }
            if (ev->button == 1) {
                c->win->favLongPressTriggered = false;
                c->win->favLongPressSlot = c->idx;
                if (c->win->favLongPressTimerId != 0) {
                    g_source_remove(c->win->favLongPressTimerId);
                }
                c->win->favLongPressTimerId = g_timeout_add(
                        420,
                        +[](gpointer wp) -> gboolean {
                            auto* w = static_cast<MainWindow*>(wp);
                            w->favLongPressTimerId = 0;
                            w->favLongPressTriggered = true;
                            if (w->favLongPressSlot < Settings::FAVORITE_PEN_COUNT &&
                                w->favPenBtns[w->favLongPressSlot]) {
                                w->openFavoritePenEditor(w->favLongPressSlot, w->favPenBtns[w->favLongPressSlot]);
                            }
                            return G_SOURCE_REMOVE;
                        },
                        c->win);
            }
            return FALSE;
        };
        auto onFavRelease = +[](GtkWidget*, GdkEventButton*, gpointer p) -> gboolean {
            auto* c = static_cast<SlotCtx*>(p);
            if (c->win->favLongPressTimerId != 0) {
                g_source_remove(c->win->favLongPressTimerId);
                c->win->favLongPressTimerId = 0;
            }
            return FALSE;
        };
        g_signal_connect_data(
                btn, "button-press-event", G_CALLBACK(onFavPress), new SlotCtx{this, i},
                [](gpointer p, GClosure*) { delete static_cast<SlotCtx*>(p); }, GConnectFlags(0));
        g_signal_connect_data(
                btn, "button-release-event", G_CALLBACK(onFavRelease), new SlotCtx{this, i},
                [](gpointer p, GClosure*) { delete static_cast<SlotCtx*>(p); }, GConnectFlags(0));

        this->favPenBtns[i] = btn;
        this->favPenAreas[i] = area;
        gtk_box_pack_start(GTK_BOX(this->favPenCluster), btn, FALSE, FALSE, 0);
    }

    gtk_widget_show_all(this->favPenCluster);
    gtk_box_pack_start(GTK_BOX(this->topPillContainer), this->favPenCluster, FALSE, FALSE, 0);
    gtk_box_reorder_child(GTK_BOX(this->topPillContainer), this->favPenCluster, 1);
    syncFavoritePenSelection();
}
#endif

void MainWindow::swapFavoritePenSlots(size_t a, size_t b) {
    if (!this->control || !this->control->getSettings() || a >= Settings::FAVORITE_PEN_COUNT ||
        b >= Settings::FAVORITE_PEN_COUNT || a == b) {
        return;
    }
    Settings* s = this->control->getSettings();
    auto pa = s->getFavoritePen(a);
    auto pb = s->getFavoritePen(b);
    s->setFavoritePen(a, pb);
    s->setFavoritePen(b, pa);
    syncFavoritePenSelection();
}

void MainWindow::openFavoritePenEditor(size_t idx, GtkWidget* anchorWidget) {
    if (!this->control || !this->control->getSettings() || !anchorWidget || idx >= Settings::FAVORITE_PEN_COUNT) {
        return;
    }
    GtkWidget* popover = gtk_popover_new(anchorWidget);
    gtk_popover_set_position(GTK_POPOVER(popover), GTK_POS_BOTTOM);
    gtk_style_context_add_class(gtk_widget_get_style_context(popover), "highlighter-opacity-popover");

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
    gtk_widget_set_size_request(root, 276, -1);
    gtk_widget_set_margin_start(root, 14);
    gtk_widget_set_margin_end(root, 14);
    gtk_widget_set_margin_top(root, 12);
    gtk_widget_set_margin_bottom(root, 12);

    struct EditorCtx {
        MainWindow* win;
        size_t idx;
        GtkWidget* popover;
        GtkWidget* btnPen;
        GtkWidget* btnHl;
        GtkWidget* opRow;
        GtkWidget* opScale;
        GtkWidget* opVal;
        GtkWidget* lineRow;
        GtkWidget* lineBtns[3]{};
        GtkWidget* colorRow;
        GtkWidget* sizeBtns[3]{};
        GtkWidget* chkStraight;
        std::function<void()> refreshUi;
        bool syncing = false;
    };
    auto* ctx = new EditorCtx{};
    ctx->win = this;
    ctx->idx = idx;
    ctx->popover = popover;

    GtkWidget* title = gtk_label_new(("编辑收藏笔 " + std::to_string(idx + 1)).c_str());
    gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "hl-opacity-title");
    gtk_box_pack_start(GTK_BOX(root), title, FALSE, FALSE, 0);

    // Pen vs Highlighter
    GtkWidget* typeRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_set_homogeneous(GTK_BOX(typeRow), TRUE);
    ctx->btnPen = gtk_button_new_with_label("钢笔");
    ctx->btnHl = gtk_button_new_with_label("荧光笔");
    gtk_button_set_relief(GTK_BUTTON(ctx->btnPen), GTK_RELIEF_NONE);
    gtk_button_set_relief(GTK_BUTTON(ctx->btnHl), GTK_RELIEF_NONE);
    gtk_style_context_add_class(gtk_widget_get_style_context(ctx->btnPen), "hl-opacity-chip");
    gtk_style_context_add_class(gtk_widget_get_style_context(ctx->btnHl), "hl-opacity-chip");
    gtk_box_pack_start(GTK_BOX(typeRow), ctx->btnPen, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(typeRow), ctx->btnHl, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(root), typeRow, FALSE, FALSE, 0);

    // Swatch row
    ctx->colorRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(root), ctx->colorRow, FALSE, FALSE, 0);

    // Size row (细 / 中 / 粗)
    GtkWidget* sizeRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_set_homogeneous(GTK_BOX(sizeRow), TRUE);
    static const int kSizes[3] = {static_cast<int>(TOOL_SIZE_FINE), static_cast<int>(TOOL_SIZE_MEDIUM),
                                  static_cast<int>(TOOL_SIZE_THICK)};
    static const char* kSizeNames[3] = {"细", "中", "粗"};
    for (int sIdx = 0; sIdx < 3; ++sIdx) {
        GtkWidget* sb = gtk_button_new_with_label(kSizeNames[sIdx]);
        gtk_button_set_relief(GTK_BUTTON(sb), GTK_RELIEF_NONE);
        gtk_style_context_add_class(gtk_widget_get_style_context(sb), "hl-opacity-chip");
        ctx->sizeBtns[sIdx] = sb;
        g_object_set_data(G_OBJECT(sb), "fav-size-val", GINT_TO_POINTER(kSizes[sIdx]));
        gtk_box_pack_start(GTK_BOX(sizeRow), sb, TRUE, TRUE, 0);
    }
    gtk_box_pack_start(GTK_BOX(root), sizeRow, FALSE, FALSE, 0);

    // Highlighter opacity row
    ctx->opRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* opLbl = gtk_label_new("透明度");
    ctx->opScale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 20.0, 70.0, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(ctx->opScale), FALSE);
    gtk_widget_set_hexpand(ctx->opScale, TRUE);
    ctx->opVal = gtk_label_new("40%");
    gtk_box_pack_start(GTK_BOX(ctx->opRow), opLbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(ctx->opRow), ctx->opScale, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(ctx->opRow), ctx->opVal, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), ctx->opRow, FALSE, FALSE, 0);

    // Line style row (for pen)
    ctx->lineRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_set_homogeneous(GTK_BOX(ctx->lineRow), TRUE);
    static const char* kStyles[3] = {"plain", "dash", "dot"};
    static const char* kStyleLbls[3] = {"实线", "虚线", "点线"};
    for (int li = 0; li < 3; ++li) {
        GtkWidget* lb = gtk_button_new_with_label(kStyleLbls[li]);
        gtk_button_set_relief(GTK_BUTTON(lb), GTK_RELIEF_NONE);
        gtk_style_context_add_class(gtk_widget_get_style_context(lb), "hl-opacity-chip");
        ctx->lineBtns[li] = lb;
        g_object_set_data(G_OBJECT(lb), "fav-ls-val", const_cast<char*>(kStyles[li]));
        g_signal_connect(lb, "clicked",
                         G_CALLBACK(+[](GtkButton* b, gpointer p) {
                             auto* c = static_cast<EditorCtx*>(p);
                             auto pr = c->win->control->getSettings()->getFavoritePen(c->idx);
                             pr.lineStyle = static_cast<const char*>(g_object_get_data(G_OBJECT(b), "fav-ls-val"));
                             c->win->control->getSettings()->setFavoritePen(c->idx, pr);
                             c->win->syncFavoritePenSelection();
                             if (c->refreshUi) c->refreshUi();
                         }),
                         ctx);
        gtk_box_pack_start(GTK_BOX(ctx->lineRow), lb, TRUE, TRUE, 0);
    }
    gtk_box_pack_start(GTK_BOX(root), ctx->lineRow, FALSE, FALSE, 0);

    ctx->chkStraight = gtk_check_button_new_with_label("设为直线绘制");
    gtk_style_context_add_class(gtk_widget_get_style_context(ctx->chkStraight), "translate-cfg-chk");
    gtk_box_pack_start(GTK_BOX(root), ctx->chkStraight, FALSE, FALSE, 0);

    auto refreshUi = [ctx]() {
        ctx->syncing = true;
        const auto pr = ctx->win->control->getSettings()->getFavoritePen(ctx->idx);
        const bool isHl = (pr.toolType == static_cast<int>(TOOL_HIGHLIGHTER));
        if (isHl) {
            gtk_style_context_remove_class(gtk_widget_get_style_context(ctx->btnPen), "hl-chip-active");
            gtk_style_context_add_class(gtk_widget_get_style_context(ctx->btnHl), "hl-chip-active");
        } else {
            gtk_style_context_add_class(gtk_widget_get_style_context(ctx->btnPen), "hl-chip-active");
            gtk_style_context_remove_class(gtk_widget_get_style_context(ctx->btnHl), "hl-chip-active");
        }
        gtk_widget_set_visible(ctx->opRow, isHl);
        gtk_widget_set_visible(ctx->lineRow, !isHl);
        const int op = std::clamp(pr.opacity, 20, 70);
        gtk_range_set_value(GTK_RANGE(ctx->opScale), op);
        gtk_label_set_text(GTK_LABEL(ctx->opVal), (std::to_string(op) + "%").c_str());
        for (int si = 0; si < 3; ++si) {
            GtkStyleContext* sc = gtk_widget_get_style_context(ctx->sizeBtns[si]);
            if (pr.size == kSizes[si] || (si == 0 && pr.size < kSizes[1]) || (si == 2 && pr.size > kSizes[1])) {
                gtk_style_context_add_class(sc, "hl-chip-active");
            } else {
                gtk_style_context_remove_class(sc, "hl-chip-active");
            }
        }
        for (int li = 0; li < 3; ++li) {
            if (!ctx->lineBtns[li]) continue;
            GtkStyleContext* lsc = gtk_widget_get_style_context(ctx->lineBtns[li]);
            const std::string curLs = pr.lineStyle.empty() ? "plain" : pr.lineStyle;
            if (curLs == kStyles[li]) {
                gtk_style_context_add_class(lsc, "hl-chip-active");
            } else {
                gtk_style_context_remove_class(lsc, "hl-chip-active");
            }
        }
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ctx->chkStraight),
                                     pr.drawingType == static_cast<int>(DRAWING_TYPE_LINE));

        // Rebuild 6 color swatches matching tool family
        GList* ch = gtk_container_get_children(GTK_CONTAINER(ctx->colorRow));
        for (GList* it = ch; it != nullptr; it = it->next) {
            gtk_widget_destroy(GTK_WIDGET(it->data));
        }
        g_list_free(ch);

        const uint32_t curCol = pr.color | 0xFF000000U;
        static const uint32_t kPenColors[6] = {0xFF222F40U, 0xFF295FCFU, 0xFFD64942U,
                                               0xFF248A5CU, 0xFFD97706U, 0xFF7C3AEDU};
        for (int ci = 0; ci < 6; ++ci) {
            const uint32_t col = isHl ? (static_cast<uint32_t>(ToolHandler::HIGHLIGHTER_SWATCHES[ci].color) | 0xFF000000U)
                                      : kPenColors[ci];
            const bool isSelCol = (col == curCol);
            GtkWidget* cb = gtk_button_new();
            gtk_button_set_relief(GTK_BUTTON(cb), GTK_RELIEF_NONE);
            gtk_widget_set_size_request(cb, 32, 32);
            GtkWidget* dot = gtk_drawing_area_new();
            gtk_widget_set_size_request(dot, 24, 24);
            g_object_set_data(G_OBJECT(dot), "fav-sw-col", GUINT_TO_POINTER(col));
            g_object_set_data(G_OBJECT(dot), "fav-sw-sel", GINT_TO_POINTER(isSelCol ? 1 : 0));
            g_signal_connect(dot, "draw",
                             G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer) -> gboolean {
                                 const uint32_t cv = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(w), "fav-sw-col"));
                                 const bool selected =
                                         GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "fav-sw-sel")) != 0;
                                 const double ww = gtk_widget_get_allocated_width(w);
                                 const double hh = gtk_widget_get_allocated_height(w);
                                 if (selected) {
                                     cairo_arc(cr, ww * 0.5, hh * 0.5, 10.6, 0.0, 2.0 * M_PI);
                                     cairo_set_source_rgb(cr, 0.161, 0.373, 0.812);  // #295FCF
                                     cairo_set_line_width(cr, 2.2);
                                     cairo_stroke(cr);
                                 }
                                 cairo_arc(cr, ww * 0.5, hh * 0.5, selected ? 7.8 : 8.5, 0.0, 2.0 * M_PI);
                                 cairo_set_source_rgb(cr, ((cv >> 16) & 0xFFU) / 255.0,
                                                      ((cv >> 8) & 0xFFU) / 255.0, (cv & 0xFFU) / 255.0);
                                 cairo_fill_preserve(cr);
                                 cairo_set_source_rgba(cr, 0.1, 0.14, 0.22, 0.24);
                                 cairo_set_line_width(cr, 1.0);
                                 cairo_stroke(cr);
                                 return FALSE;
                             }),
                             nullptr);
            gtk_container_add(GTK_CONTAINER(cb), dot);
            g_object_set_data(G_OBJECT(cb), "fav-sw-col", GUINT_TO_POINTER(col));
            g_signal_connect(cb, "clicked",
                             G_CALLBACK(+[](GtkButton* b, gpointer p) {
                                 auto* c = static_cast<EditorCtx*>(p);
                                 const uint32_t nc = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(b), "fav-sw-col"));
                                 auto pCur = c->win->control->getSettings()->getFavoritePen(c->idx);
                                 pCur.color = nc;
                                 c->win->control->getSettings()->setFavoritePen(c->idx, pCur);
                                 c->win->syncFavoritePenSelection();
                                 if (c->refreshUi) c->refreshUi();
                             }),
                             ctx);
            gtk_box_pack_start(GTK_BOX(ctx->colorRow), cb, TRUE, TRUE, 0);
        }
        gtk_widget_show_all(ctx->colorRow);
        ctx->syncing = false;
    };
    ctx->refreshUi = refreshUi;

    g_signal_connect_data(
            ctx->btnPen, "clicked",
            G_CALLBACK(+[](GtkButton*, gpointer p) {
                auto* c = static_cast<EditorCtx*>(p);
                auto pr = c->win->control->getSettings()->getFavoritePen(c->idx);
                pr.toolType = static_cast<int>(TOOL_PEN);
                pr.opacity = 100;
                pr.color = 0xFF222F40U;
                pr.label = "钢笔";
                c->win->control->getSettings()->setFavoritePen(c->idx, pr);
                c->win->syncFavoritePenSelection();
                if (c->refreshUi) c->refreshUi();
            }),
            ctx, nullptr, GConnectFlags(0));
    g_signal_connect(ctx->btnHl, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer p) {
                         auto* c = static_cast<EditorCtx*>(p);
                         auto pr = c->win->control->getSettings()->getFavoritePen(c->idx);
                         pr.toolType = static_cast<int>(TOOL_HIGHLIGHTER);
                         pr.opacity = 40;
                         pr.color = 0xFFFFDC33U;
                         pr.label = "荧光笔";
                         c->win->control->getSettings()->setFavoritePen(c->idx, pr);
                         c->win->syncFavoritePenSelection();
                         if (c->refreshUi) c->refreshUi();
                     }),
                     ctx);
    for (int si = 0; si < 3; ++si) {
        g_signal_connect(ctx->sizeBtns[si], "clicked",
                         G_CALLBACK(+[](GtkButton* b, gpointer p) {
                             auto* c = static_cast<EditorCtx*>(p);
                             auto pr = c->win->control->getSettings()->getFavoritePen(c->idx);
                             pr.size = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "fav-size-val"));
                             c->win->control->getSettings()->setFavoritePen(c->idx, pr);
                             c->win->syncFavoritePenSelection();
                             if (c->refreshUi) c->refreshUi();
                         }),
                         ctx);
    }
    g_signal_connect(ctx->opScale, "value-changed",
                     G_CALLBACK(+[](GtkRange* rg, gpointer p) {
                         auto* c = static_cast<EditorCtx*>(p);
                         if (c->syncing) return;
                         const int op = static_cast<int>(std::lround(gtk_range_get_value(rg)));
                         gtk_label_set_text(GTK_LABEL(c->opVal), (std::to_string(op) + "%").c_str());
                         auto pr = c->win->control->getSettings()->getFavoritePen(c->idx);
                         pr.opacity = op;
                         c->win->control->getSettings()->setFavoritePen(c->idx, pr);
                         c->win->syncFavoritePenSelection();
                     }),
                     ctx);
    g_signal_connect(ctx->chkStraight, "toggled",
                     G_CALLBACK(+[](GtkToggleButton* tb, gpointer p) {
                         auto* c = static_cast<EditorCtx*>(p);
                         if (c->syncing) return;
                         auto pr = c->win->control->getSettings()->getFavoritePen(c->idx);
                         pr.drawingType = gtk_toggle_button_get_active(tb)
                                                  ? static_cast<int>(DRAWING_TYPE_LINE)
                                                  : static_cast<int>(DRAWING_TYPE_DEFAULT);
                         c->win->control->getSettings()->setFavoritePen(c->idx, pr);
                         c->win->syncFavoritePenSelection();
                     }),
                     ctx);

    // Quick actions row: save current / reorder left-right / reset defaults
    GtkWidget* actRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    GtkWidget* btnSaveCur = gtk_button_new_with_label("存入当前");
    gtk_button_set_relief(GTK_BUTTON(btnSaveCur), GTK_RELIEF_NONE);
    gtk_style_context_add_class(gtk_widget_get_style_context(btnSaveCur), "hl-opacity-chip");
    g_signal_connect(btnSaveCur, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer p) {
                         auto* c = static_cast<EditorCtx*>(p);
                         c->win->saveCurrentToFavoritePenSlot(c->idx);
                         gtk_popover_popdown(GTK_POPOVER(c->popover));
                     }),
                     ctx);
    gtk_box_pack_start(GTK_BOX(actRow), btnSaveCur, TRUE, TRUE, 0);

    if (idx > 0) {
        GtkWidget* bL = gtk_button_new_with_label("← 左移");
        gtk_button_set_relief(GTK_BUTTON(bL), GTK_RELIEF_NONE);
        gtk_style_context_add_class(gtk_widget_get_style_context(bL), "hl-opacity-chip");
        g_signal_connect(bL, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer p) {
                             auto* c = static_cast<EditorCtx*>(p);
                             c->win->swapFavoritePenSlots(c->idx, c->idx - 1);
                             gtk_popover_popdown(GTK_POPOVER(c->popover));
                         }),
                         ctx);
        gtk_box_pack_start(GTK_BOX(actRow), bL, FALSE, FALSE, 0);
    }
    if (idx + 1 < Settings::FAVORITE_PEN_COUNT) {
        GtkWidget* bR = gtk_button_new_with_label("右移 →");
        gtk_button_set_relief(GTK_BUTTON(bR), GTK_RELIEF_NONE);
        gtk_style_context_add_class(gtk_widget_get_style_context(bR), "hl-opacity-chip");
        g_signal_connect(bR, "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer p) {
                             auto* c = static_cast<EditorCtx*>(p);
                             c->win->swapFavoritePenSlots(c->idx, c->idx + 1);
                             gtk_popover_popdown(GTK_POPOVER(c->popover));
                         }),
                         ctx);
        gtk_box_pack_start(GTK_BOX(actRow), bR, FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(root), actRow, FALSE, FALSE, 0);

    GtkWidget* btnReset = gtk_button_new_with_label("恢复 4 支默认收藏笔");
    gtk_button_set_relief(GTK_BUTTON(btnReset), GTK_RELIEF_NONE);
    gtk_style_context_add_class(gtk_widget_get_style_context(btnReset), "hl-opacity-chip");
    g_signal_connect(btnReset, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer p) {
                         auto* c = static_cast<EditorCtx*>(p);
                         c->win->control->getSettings()->resetFavoritePenDefaults();
                         c->win->control->getSettings()->save();
                         c->win->syncFavoritePenSelection();
                         gtk_popover_popdown(GTK_POPOVER(c->popover));
                     }),
                     ctx);
    gtk_box_pack_start(GTK_BOX(root), btnReset, FALSE, FALSE, 0);

    g_signal_connect_data(
            popover, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer p) { delete static_cast<EditorCtx*>(p); }), ctx,
            nullptr, GConnectFlags(0));

    gtk_container_add(GTK_CONTAINER(popover), root);
    refreshUi();
    gtk_widget_show_all(root);
    gtk_popover_popup(GTK_POPOVER(popover));
}

void MainWindow::applyFavoritePenSlot(size_t idx) {
    if (!this->control || !this->control->getSettings() || !this->control->getToolHandler()) {
        return;
    }
    if (isReaderMode()) {
        setWorkspaceMode(WorkspaceMode::Handwriting, false, false, true);
    }
    const auto& preset = this->control->getSettings()->getFavoritePen(idx);
    ToolHandler* th = this->control->getToolHandler();
    const ToolType tt = (preset.toolType == static_cast<int>(TOOL_HIGHLIGHTER)) ? TOOL_HIGHLIGHTER : TOOL_PEN;
    th->selectTool(tt);
    if (tt == TOOL_HIGHLIGHTER) {
        th->setHighlighterOpacityPercent(std::clamp(preset.opacity, 20, 70), false);
    }
    th->setColor(Color(preset.color), true);
    th->setSize(static_cast<ToolSize>(std::clamp(preset.size, 0, 4)));
    th->setLineStyle(StrokeStyle::parseStyle(preset.lineStyle));
    th->setDrawingType(static_cast<DrawingType>(preset.drawingType));
    if (Settings* s = this->control->getSettings()) {
        s->transactionStart();
        s->setPenPressureCurve(
                static_cast<Settings::PenPressureCurve>(std::clamp(preset.pressureCurve, 0, 3)));
        struct StabCfg {
            StrokeStabilizer::AveragingMethod method;
            double sigma;
            size_t bufSize;
        };
        static constexpr StabCfg kStabPresets[4] = {
                {StrokeStabilizer::AveragingMethod::NONE, 0.5, 20},
                {StrokeStabilizer::AveragingMethod::VELOCITY_GAUSSIAN, 0.35, 10},
                {StrokeStabilizer::AveragingMethod::VELOCITY_GAUSSIAN, 0.60, 16},
                {StrokeStabilizer::AveragingMethod::VELOCITY_GAUSSIAN, 1.05, 24},
        };
        const auto& st = kStabPresets[std::clamp(preset.stabilizerPreset, 0, 3)];
        s->setStabilizerAveragingMethod(st.method);
        s->setStabilizerSigma(st.sigma);
        s->setStabilizerBuffersize(st.bufSize);
        s->transactionEnd();
    }
    this->activeFavoritePenSlot = static_cast<int>(idx);
    if (!isReduceMotionEnabled() && this->favPenAreas[idx]) {
        if (this->favPenTickIds[idx] != 0) {
            gtk_widget_remove_tick_callback(this->favPenAreas[idx], this->favPenTickIds[idx]);
            this->favPenTickIds[idx] = 0;
        }
        auto* fracPtr = new double(0.0);
        g_object_set_data_full(G_OBJECT(this->favPenAreas[idx]), "draw-in-frac", fracPtr,
                               [](gpointer p) { delete static_cast<double*>(p); });
        struct FavAnimCtx {
            MainWindow* self;
            size_t slot;
            gint64 startUs;
        };
        auto* animCtx = new FavAnimCtx{this, idx, g_get_monotonic_time()};
        auto onFavTick = +[](GtkWidget* w, GdkFrameClock*, gpointer p) -> gboolean {
            auto* c = static_cast<FavAnimCtx*>(p);
            const double t =
                    std::clamp(static_cast<double>(g_get_monotonic_time() - c->startUs) / 220000.0, 0.0, 1.0);
            const double inv = 1.0 - t;
            const double frac = 1.0 - inv * inv * inv;
            if (auto* f = static_cast<double*>(g_object_get_data(G_OBJECT(w), "draw-in-frac"))) {
                *f = frac;
            }
            gtk_widget_queue_draw(w);
            if (t >= 1.0) {
                g_object_set_data(G_OBJECT(w), "draw-in-frac", nullptr);
                if (c->self && !c->self->isDestroying && c->slot < 4) {
                    c->self->favPenTickIds[c->slot] = 0;
                }
                return G_SOURCE_REMOVE;
            }
            return G_SOURCE_CONTINUE;
        };
        auto onFavDestroy = +[](gpointer p) { delete static_cast<FavAnimCtx*>(p); };
        this->favPenTickIds[idx] = gtk_widget_add_tick_callback(this->favPenAreas[idx], onFavTick, animCtx, onFavDestroy);
    }
    th->fireToolChanged();
    syncToolbarForToolState(true);
}

void MainWindow::saveCurrentToFavoritePenSlot(size_t idx) {
    if (!this->control || !this->control->getSettings() || !this->control->getToolHandler()) {
        return;
    }
    ToolHandler* th = this->control->getToolHandler();
    ToolType tt = th->getToolbarToolType();
    if (tt != TOOL_PEN && tt != TOOL_HIGHLIGHTER) {
        tt = th->getLastWritingToolType();
        if (tt != TOOL_PEN && tt != TOOL_HIGHLIGHTER) {
            tt = TOOL_PEN;
        }
    }
    Settings::FavoritePenPreset preset;
    preset.toolType = static_cast<int>(tt);
    preset.color = static_cast<uint32_t>(th->getTool(tt).getColor()) | 0xFF000000U;
    preset.size = static_cast<int>(th->getTool(tt).getSize());
    preset.opacity = (tt == TOOL_HIGHLIGHTER) ? th->getHighlighterOpacityPercent() : 100;
    preset.lineStyle = StrokeStyle::formatStyle(th->getTool(tt).getLineStyle());
    preset.drawingType = static_cast<int>(th->getTool(tt).getDrawingType());
    if (Settings* s = this->control->getSettings()) {
        preset.pressureCurve = static_cast<int>(s->getPenPressureCurve());
        int stabIdx = 0;
        if (s->getStabilizerAveragingMethod() != StrokeStabilizer::AveragingMethod::NONE) {
            const double sig = s->getStabilizerSigma();
            stabIdx = (sig < 0.48) ? 1 : ((sig < 0.82) ? 2 : 3);
        }
        preset.stabilizerPreset = stabIdx;
    }
    const char* sizeLbl = (preset.size <= 1) ? "细" : ((preset.size == 2) ? "中" : "粗");
    preset.label = std::string(tt == TOOL_HIGHLIGHTER ? "荧光笔" : "钢笔") + " · " + sizeLbl;
    this->control->getSettings()->setFavoritePen(idx, preset);
    this->activeFavoritePenSlot = static_cast<int>(idx);
    syncFavoritePenSelection();
}

void MainWindow::syncFavoritePenSelection() {
    if (!this->control || !this->control->getSettings() || !this->control->getToolHandler()) {
        return;
    }
    Settings* s = this->control->getSettings();
    ToolHandler* th = this->control->getToolHandler();
    const ToolType curType = th->getToolbarToolType();
    const uint32_t curColor = static_cast<uint32_t>(th->getColorMaskAlpha()) & 0x00FFFFFFU;
    const int curSize = static_cast<int>(th->getSize(SelectedTool::toolbar));
    const int curOp = (curType == TOOL_HIGHLIGHTER) ? th->getHighlighterOpacityPercent() : 100;
    const int curDraw = static_cast<int>(th->getDrawingType(SelectedTool::toolbar));
    const bool isWriting = (curType == TOOL_PEN || curType == TOOL_HIGHLIGHTER);

    const std::string curLineStyle = isWriting ? StrokeStyle::formatStyle(th->getTool(curType).getLineStyle()) : "";
    const int curCurve = static_cast<int>(s->getPenPressureCurve());
    int curStab = 0;
    if (s->getStabilizerAveragingMethod() != StrokeStabilizer::AveragingMethod::NONE) {
        const double sig = s->getStabilizerSigma();
        curStab = (sig < 0.48) ? 1 : ((sig < 0.82) ? 2 : 3);
    }

    // Clear active favorite highlight once user manually tweaks any pen property (incl. lineStyle/curve/stabilizer).
    if (this->activeFavoritePenSlot >= 0 &&
        static_cast<size_t>(this->activeFavoritePenSlot) < Settings::FAVORITE_PEN_COUNT) {
        const auto& activePr = s->getFavoritePen(static_cast<size_t>(this->activeFavoritePenSlot));
        const bool opMatch = (curType != TOOL_HIGHLIGHTER) ||
                             (std::abs(std::clamp(activePr.opacity, 20, 70) - curOp) <= 1);
        const std::string presetLine = activePr.lineStyle.empty() ? "plain" : activePr.lineStyle;
        const bool stillMatches = isWriting && (activePr.toolType == static_cast<int>(curType)) &&
                                  ((activePr.color & 0x00FFFFFFU) == curColor) && (activePr.size == curSize) &&
                                  (activePr.drawingType == curDraw) && opMatch && (presetLine == curLineStyle) &&
                                  (std::clamp(activePr.pressureCurve, 0, 3) == curCurve) &&
                                  (std::clamp(activePr.stabilizerPreset, 0, 3) == curStab);
        if (!stillMatches) {
            this->activeFavoritePenSlot = -1;
        }
    }

    for (size_t i = 0; i < Settings::FAVORITE_PEN_COUNT; ++i) {
        if (!this->favPenBtns[i]) {
            continue;
        }
        const auto& preset = s->getFavoritePen(i);
        std::string tip = "收藏笔 " + std::to_string(i + 1) + " · " + preset.label;
        if (preset.toolType == static_cast<int>(TOOL_HIGHLIGHTER)) {
            tip += " (" + std::to_string(std::clamp(preset.opacity, 20, 70)) + "%)";
        }
        tip += "\n左键切换 · 右键/长按编辑与排序";
        gtk_widget_set_tooltip_text(this->favPenBtns[i], tip.c_str());

        const bool isSlotActive = (static_cast<int>(i) == this->activeFavoritePenSlot);
        GtkStyleContext* sc = gtk_widget_get_style_context(this->favPenBtns[i]);
        if (isSlotActive) {
            gtk_style_context_add_class(sc, "active");
        } else {
            gtk_style_context_remove_class(sc, "active");
        }
        if (this->favPenAreas[i]) {
            gtk_widget_queue_draw(this->favPenAreas[i]);
        }
    }
}

void MainWindow::setReaderMode(bool enabled, bool fromStylusAutoWake) {
    releaseSpacePan();
    setWorkspaceMode(enabled ? WorkspaceMode::Reading : WorkspaceMode::Handwriting, fromStylusAutoWake, false, true);
}

void MainWindow::toggleReaderMode() {
    setWorkspaceMode(this->workspaceMode == WorkspaceMode::Reading ? WorkspaceMode::Handwriting
                                                                   : WorkspaceMode::Reading,
                     false, false, true);
}

bool MainWindow::isRecentWin32TouchpadWheel() noexcept {
#ifdef _WIN32
    const gint64 lastUs = g_lastWin32TouchpadWheelUs.load(std::memory_order_relaxed);
    if (lastUs <= 0) {
        return false;
    }
    return (g_get_monotonic_time() - lastUs) < 180000;
#else
    return false;
#endif
}

void MainWindow::togglePenEraserShortcut() {
    if (!this->control || !this->control->getToolHandler()) {
        return;
    }
    if (isReaderMode()) {
        const ToolType curr = getSmartInkToolType();
        const ToolType next = (curr == TOOL_ERASER) ? getLastSmartInkDrawTool() : TOOL_ERASER;
        setSmartInkToolType(next);
        revealMiniInkBarBriefly();
        return;
    }
    ToolHandler* th = this->control->getToolHandler();
    const ToolType curr = th->getToolType();
    ToolType next = TOOL_ERASER;
    if (curr == TOOL_ERASER) {
        next = th->getLastWritingToolType();
        if (next != TOOL_PEN && next != TOOL_HIGHLIGHTER) {
            next = TOOL_PEN;
        }
    }
    if (this->control->getActionDatabase()) {
        this->control->getActionDatabase()->fireChangeActionState(Action::SELECT_TOOL, next);
    }
    if (this->translatePopover) {
        this->translatePopover->syncInkPadEraserMode(next == TOOL_ERASER);
    }
}

void MainWindow::setSmartInkToolType(ToolType type) {
    if (type != TOOL_PEN && type != TOOL_HIGHLIGHTER && type != TOOL_ERASER) {
        return;
    }
    const bool toolChanged = (this->smartInkToolType != type);
    const ToolType prevDrawTool = this->lastSmartInkDrawTool;
    this->smartInkToolType = type;
    if (type == TOOL_PEN || type == TOOL_HIGHLIGHTER) {
        this->lastSmartInkDrawTool = type;
    }
    if (this->translatePopover) {
        this->translatePopover->syncInkPadEraserMode(type == TOOL_ERASER);
    }
    const int newIdx = (type == TOOL_HIGHLIGHTER) ? 1 : ((type == TOOL_ERASER) ? 2 : 0);
    if (!isReduceMotionEnabled() && this->miniInkBarBox) {
        if (toolChanged) {
            triggerMiniToolPop(newIdx, 3.0);
        }
        if (prevDrawTool != this->lastSmartInkDrawTool) {
            this->miniSwatchMorphSpring.retarget(this->lastSmartInkDrawTool == TOOL_HIGHLIGHTER ? 1.0 : 0.0);
            for (int i = 0; i < 3; ++i) {
                this->miniSwatchScale[i].retarget(1.0);
                this->miniSwatchScale[i].impulse(2.0 + i * 0.25, 9.5);
            }
            ensureMiniBarInnerTick();
        } else if (toolChanged) {
            ensureMiniBarInnerTick();
        }
    } else if (this->miniInkBarBox) {
        this->miniSwatchMorphSpring.snap(this->lastSmartInkDrawTool == TOOL_HIGHLIGHTER ? 1.0 : 0.0);
        gtk_widget_queue_draw(this->miniInkBarBox);
    }
    this->lastMiniActiveToolIdx = newIdx;
    refreshMiniInkBarUi();
    if (this->control && this->control->getCursor()) {
        this->control->getCursor()->updateCursor();
    }
}

void MainWindow::setHighlighterFlatCapMode(bool flatCap) {
    if (!this->control || !this->control->getSettings()) {
        return;
    }
    this->control->getSettings()->setHighlighterFlatCap(flatCap);
    this->lastSyncedPaletteMode = -1;
    syncToolbarForToolState(true);
    ToolButton::queueRepaintThicknessButtons();
    if (!isReduceMotionEnabled() && this->miniInkBarBox) {
        const int capIdx = flatCap ? 0 : 1;
        this->miniCapScale[capIdx].retarget(1.0);
        this->miniCapScale[capIdx].impulse(2.8, 9.5);
        this->miniSwatchMorphSpring.retarget((this->lastSmartInkDrawTool == TOOL_HIGHLIGHTER && flatCap) ? 1.0 : 0.0);
        ensureMiniBarInnerTick();
    }
    refreshMiniInkBarUi();
    if (auto* cursor = this->control->getCursor()) {
        cursor->updateCursor();
    }
}

void MainWindow::revealMiniInkBarBriefly() {
    if (!isReaderMode() || !this->miniInkEventBox) {
        return;
    }
    refreshMiniInkBarUi();
    startMiniInkAnim(1.0, 0.0, 240.0);
    notifySmartInkStrokeEnd();
}

void MainWindow::stopMiniInkAnim() {
    if (this->miniInkAnimTickId != 0) {
        if (this->miniInkEventBox && GTK_IS_WIDGET(this->miniInkEventBox) &&
            !gtk_widget_in_destruction(this->miniInkEventBox)) {
            gtk_widget_remove_tick_callback(this->miniInkEventBox, this->miniInkAnimTickId);
        }
        this->miniInkAnimTickId = 0;
    }
}

void MainWindow::stopMiniBarInnerAnim() {
    if (this->miniBarInnerTickId != 0) {
        if (this->miniInkBarBox && GTK_IS_WIDGET(this->miniInkBarBox) &&
            !gtk_widget_in_destruction(this->miniInkBarBox)) {
            gtk_widget_remove_tick_callback(this->miniInkBarBox, this->miniBarInnerTickId);
        }
        this->miniBarInnerTickId = 0;
    }
}

void MainWindow::triggerMiniToolPop(int idx, double impulseVel) {
    if (idx < 0 || idx >= 3 || isReduceMotionEnabled() || !this->miniInkBarBox) {
        return;
    }
    this->miniToolScale[idx].retarget(1.0);
    this->miniToolScale[idx].impulse(impulseVel, 10.5);
    this->miniToolLift[idx].retarget(1.0);
    this->miniToolLift[idx].impulse(4.5, 14.0);
    for (int i = 0; i < 3; ++i) {
        if (i != idx) {
            this->miniToolLift[i].retarget(0.0);
        }
    }
    ensureMiniBarInnerTick();
}

void MainWindow::ensureMiniBarInnerTick() {
    if (!this->miniInkBarBox || this->miniBarInnerTickId != 0 || isReduceMotionEnabled()) {
        return;
    }
    this->miniBarInnerLastUs = 0;
    this->miniBarInnerTickId = gtk_widget_add_tick_callback(
            this->miniInkBarBox,
            +[](GtkWidget* w, GdkFrameClock* clk, gpointer p) -> gboolean {
                auto* self = static_cast<MainWindow*>(p);
                if (self->isReduceMotionEnabled()) {
                    if (self->miniPillPrimed) {
                        self->miniPillCenterX.snap(self->miniPillCenterX.target);
                        self->miniPillWidth.snap(self->miniPillWidth.target);
                    }
                    for (int i = 0; i < 3; ++i) {
                        self->miniToolPressed[i] = false;
                        self->miniToolScale[i].snap(1.0);
                        self->miniToolLift[i].snap(i == self->lastMiniActiveToolIdx ? 1.0 : 0.0);
                        self->miniSwatchScale[i].snap(1.0);
                    }
                    for (int i = 0; i < 2; ++i) {
                        self->miniCapScale[i].snap(1.0);
                    }
                    self->miniSwatchMorphSpring.snap(self->lastSmartInkDrawTool == TOOL_HIGHLIGHTER ? 1.0 : 0.0);
                    self->miniBarInnerTickId = 0;
                    gtk_widget_queue_draw(w);
                    return G_SOURCE_REMOVE;
                }
                const double dt = StudioSpring::computeDt(self->miniBarInnerLastUs, clk);
                if (dt <= 0.0) {
                    return G_SOURCE_CONTINUE;
                }
                bool allSettled = true;
                if (self->miniPillPrimed) {
                    self->miniPillCenterX.step(dt, StudioSpring::Glide);
                    self->miniPillWidth.step(dt, StudioSpring::Glide);
                    if (!self->miniPillCenterX.settled(0.10, 2.5) || !self->miniPillWidth.settled(0.12, 3.0)) {
                        allSettled = false;
                    }
                }
                for (int i = 0; i < 3; ++i) {
                    self->miniToolScale[i].step(dt, self->miniToolPressed[i] ? StudioSpring::Settle : StudioSpring::Pop);
                    self->miniToolLift[i].step(dt, StudioSpring::Pop);
                    if (!self->miniToolScale[i].settled(0.002, 0.03) ||
                        !self->miniToolLift[i].settled(0.002, 0.03)) {
                        allSettled = false;
                    }
                    if (self->miniToolAreas[i]) {
                        gtk_widget_queue_draw(self->miniToolAreas[i]);
                    }
                }
                for (int i = 0; i < 2; ++i) {
                    self->miniCapScale[i].step(dt, StudioSpring::Pop);
                    if (!self->miniCapScale[i].settled(0.002, 0.03)) {
                        allSettled = false;
                    }
                }
                if (self->miniHlRectArea) gtk_widget_queue_draw(self->miniHlRectArea);
                if (self->miniHlRoundArea) gtk_widget_queue_draw(self->miniHlRoundArea);

                self->miniSwatchMorphSpring.step(dt, StudioSpring::Glide);
                if (!self->miniSwatchMorphSpring.settled(0.002, 0.03)) {
                    allSettled = false;
                }
                for (int i = 0; i < 3; ++i) {
                    self->miniSwatchScale[i].step(dt, StudioSpring::Pop);
                    if (!self->miniSwatchScale[i].settled(0.002, 0.03)) {
                        allSettled = false;
                    }
                    if (self->miniColorAreas[i]) {
                        gtk_widget_queue_draw(self->miniColorAreas[i]);
                    }
                }
                gtk_widget_queue_draw(w);
                if (allSettled) {
                    if (self->miniPillPrimed) {
                        self->miniPillCenterX.snap(self->miniPillCenterX.target);
                        self->miniPillWidth.snap(self->miniPillWidth.target);
                    }
                    for (int i = 0; i < 3; ++i) {
                        self->miniToolScale[i].snap(self->miniToolScale[i].target);
                        self->miniToolLift[i].snap(self->miniToolLift[i].target);
                        self->miniSwatchScale[i].snap(self->miniSwatchScale[i].target);
                    }
                    for (int i = 0; i < 2; ++i) {
                        self->miniCapScale[i].snap(self->miniCapScale[i].target);
                    }
                    self->miniSwatchMorphSpring.snap(self->miniSwatchMorphSpring.target);
                    self->miniBarInnerTickId = 0;
                    return G_SOURCE_REMOVE;
                }
                return G_SOURCE_CONTINUE;
            },
            this, nullptr);
}

void MainWindow::startMiniInkAnim(double targetOpacity, double targetMarginTop, double durationMs) {
    (void)targetMarginTop;
    if (!this->miniInkEventBox || !this->canvasOverlayWidget) {
        return;
    }

    const bool showing = (targetOpacity > 0.01);
    const int dropPx = StudioDpi::dp(13.0, this->window);

    if (isReduceMotionEnabled() || durationMs <= 0.0) {
        stopMiniInkAnim();
        stopMiniBarInnerAnim();
        if (this->miniPillPrimed) {
            this->miniPillCenterX.snap(this->miniPillCenterX.target);
            this->miniPillWidth.snap(this->miniPillWidth.target);
        }
        for (int i = 0; i < 3; ++i) {
            this->miniToolPressed[i] = false;
            this->miniToolScale[i].snap(1.0);
            this->miniToolLift[i].snap(i == this->lastMiniActiveToolIdx ? 1.0 : 0.0);
            this->miniSwatchScale[i].snap(1.0);
        }
        for (int i = 0; i < 2; ++i) {
            this->miniCapScale[i].snap(1.0);
        }
        this->miniSwatchMorphSpring.snap(this->lastSmartInkDrawTool == TOOL_HIGHLIGHTER ? 1.0 : 0.0);
        this->miniInkOpacity = targetOpacity;
        this->miniInkTargetOpacity = targetOpacity;
        this->miniInkSlideSpring.snap(0.0);
        this->lastAllocatedMiniInkOffset = 0;
        if (gtk_widget_get_realized(this->miniInkEventBox)) {
            gtk_widget_set_opacity(this->miniInkEventBox, targetOpacity);
        }
        if (!showing) {
            this->miniInkVisible = false;
            gtk_overlay_set_overlay_pass_through(this->canvasOverlayWidget, this->miniInkEventBox, TRUE);
            gtk_widget_hide(this->miniInkEventBox);
        } else {
            this->miniInkVisible = true;
            gtk_overlay_set_overlay_pass_through(this->canvasOverlayWidget, this->miniInkEventBox, FALSE);
            gtk_widget_show(this->miniInkEventBox);
        }
        gtk_widget_queue_allocate(GTK_WIDGET(this->canvasOverlayWidget));
        return;
    }

    // Already visible & showing -> subtle tactile bounce impulse ("duang" feedback on consecutive strokes)
    if (showing && this->miniInkVisible && this->miniInkTargetOpacity > 0.5) {
        this->miniInkTargetOpacity = 1.0;
        this->miniInkSlideSpring.retarget(0.0);
        this->miniInkSlideSpring.impulse(StudioDpi::dp(38.0, this->window), StudioDpi::dp(90.0, this->window));
        if (this->miniInkAnimTickId != 0) {
            return;
        }
    } else {
        stopMiniInkAnim();
        if (showing && !this->miniInkVisible) {
            this->miniInkOpacity = 0.0;
            this->miniInkSlideSpring.snap(-static_cast<double>(dropPx));
            this->lastAllocatedMiniInkOffset = -dropPx;
            gtk_widget_set_opacity(this->miniInkEventBox, 0.0);
            gtk_widget_show(this->miniInkEventBox);
            this->miniInkVisible = true;
            gtk_widget_queue_allocate(GTK_WIDGET(this->canvasOverlayWidget));
        }
        if (showing) {
            this->miniInkSlideSpring.retarget(0.0);
            this->miniInkSlideSpring.impulse(StudioDpi::dp(65.0, this->window), StudioDpi::dp(180.0, this->window));
        } else {
            this->miniInkHideFromOffset = this->miniInkSlideSpring.x;
            this->miniInkHideTargetOffset = -static_cast<double>(StudioDpi::dp(8.0, this->window));
        }
    }

    gtk_overlay_set_overlay_pass_through(this->canvasOverlayWidget, this->miniInkEventBox, !showing);
    this->miniInkStartOpacity = this->miniInkOpacity;
    this->miniInkTargetOpacity = targetOpacity;
    this->miniInkLastFrameUs = 0;
    this->miniInkAnimStartUs = g_get_monotonic_time();
    this->miniInkAnimDurationMs = showing ? 320.0 : 150.0;

    this->miniInkAnimTickId = gtk_widget_add_tick_callback(
            this->miniInkEventBox,
            +[](GtkWidget* w, GdkFrameClock* clk, gpointer p) -> gboolean {
                auto* self = static_cast<MainWindow*>(p);
                const double dt = StudioSpring::computeDt(self->miniInkLastFrameUs, clk);
                const double elapsedMs =
                        static_cast<double>(StudioSpring::frameTimeUs(clk) - self->miniInkAnimStartUs) / 1000.0;
                const bool isShowing = self->miniInkTargetOpacity > 0.01;
                if (isShowing) {
                    const double opT = std::clamp(elapsedMs / 105.0, 0.0, 1.0);
                    const double opInv = 1.0 - opT;
                    const double opEase = 1.0 - opInv * opInv * opInv;
                    self->miniInkOpacity = std::clamp(
                            self->miniInkStartOpacity + (self->miniInkTargetOpacity - self->miniInkStartOpacity) * opEase,
                            0.0, 1.0);
                    if (dt > 0.0) {
                        self->miniInkSlideSpring.step(dt, StudioSpring::Pop);
                    }
                    gtk_widget_set_opacity(w, self->miniInkOpacity);
                    const int nextOff = static_cast<int>(std::lround(self->miniInkSlideSpring.x));
                    if (self->canvasOverlayWidget && nextOff != self->lastAllocatedMiniInkOffset) {
                        self->lastAllocatedMiniInkOffset = nextOff;
                        gtk_widget_queue_allocate(GTK_WIDGET(self->canvasOverlayWidget));
                    }
                    if (opT >= 1.0 && self->miniInkSlideSpring.settled(0.15, 3.0)) {
                        self->miniInkOpacity = 1.0;
                        self->miniInkSlideSpring.snap(0.0);
                        self->lastAllocatedMiniInkOffset = 0;
                        gtk_widget_set_opacity(w, 1.0);
                        if (self->canvasOverlayWidget) {
                            gtk_widget_queue_allocate(GTK_WIDGET(self->canvasOverlayWidget));
                        }
                        self->miniInkAnimTickId = 0;
                        return G_SOURCE_REMOVE;
                    }
                    return G_SOURCE_CONTINUE;
                }

                const double rawT = std::clamp(elapsedMs / std::max(1.0, self->miniInkAnimDurationMs), 0.0, 1.0);
                const double inv = 1.0 - rawT;
                const double ease = 1.0 - inv * inv * inv;
                self->miniInkOpacity = std::clamp(
                        self->miniInkStartOpacity + (self->miniInkTargetOpacity - self->miniInkStartOpacity) * ease,
                        0.0, 1.0);
                const double offVal =
                        self->miniInkHideFromOffset + (self->miniInkHideTargetOffset - self->miniInkHideFromOffset) * ease;
                self->miniInkSlideSpring.snap(offVal);
                gtk_widget_set_opacity(w, self->miniInkOpacity);
                const int nextOff = static_cast<int>(std::lround(offVal));
                if (self->canvasOverlayWidget && nextOff != self->lastAllocatedMiniInkOffset) {
                    self->lastAllocatedMiniInkOffset = nextOff;
                    gtk_widget_queue_allocate(GTK_WIDGET(self->canvasOverlayWidget));
                }
                if (rawT >= 1.0) {
                    self->miniInkOpacity = 0.0;
                    self->miniInkSlideSpring.snap(0.0);
                    self->lastAllocatedMiniInkOffset = 0;
                    gtk_widget_set_opacity(w, 0.0);
                    self->miniInkAnimTickId = 0;
                    self->miniInkVisible = false;
                    if (self->canvasOverlayWidget) {
                        gtk_overlay_set_overlay_pass_through(self->canvasOverlayWidget, w, TRUE);
                        gtk_widget_queue_allocate(GTK_WIDGET(self->canvasOverlayWidget));
                    }
                    gtk_widget_hide(w);
                    return G_SOURCE_REMOVE;
                }
                return G_SOURCE_CONTINUE;
            },
            this, nullptr);
}

void MainWindow::notifySmartInkStrokeStart() {
    if (!isReaderMode() || !this->miniInkEventBox) {
        return;
    }
    this->miniInkStrokeActive = true;
    if (this->miniInkAutoHideTimerId != 0) {
        g_source_remove(this->miniInkAutoHideTimerId);
        this->miniInkAutoHideTimerId = 0;
    }
    setModeSegTempInkActive(true);
    refreshMiniInkBarUi();
    startMiniInkAnim(1.0, 0.0, 240.0);
    const int activeIdx = (this->smartInkToolType == TOOL_HIGHLIGHTER)
                                  ? 1
                                  : ((this->smartInkToolType == TOOL_ERASER) ? 2 : 0);
    triggerMiniToolPop(activeIdx, 2.5);
}

void MainWindow::notifySmartInkStrokeEnd() {
    this->miniInkStrokeActive = false;
    setModeSegTempInkActive(false);
    if (!isReaderMode() || !this->miniInkEventBox) {
        return;
    }
    if (this->miniInkAutoHideTimerId != 0) {
        g_source_remove(this->miniInkAutoHideTimerId);
        this->miniInkAutoHideTimerId = 0;
    }
    this->miniInkAutoHideTimerId = g_timeout_add(
            2500,
            +[](gpointer p) -> gboolean {
                auto* self = static_cast<MainWindow*>(p);
                self->miniInkAutoHideTimerId = 0;
                if (!self->miniInkStrokeActive && !self->miniInkHovered) {
                    self->hideMiniInkBar(false);
                }
                return G_SOURCE_REMOVE;
            },
            this);
}

void MainWindow::hideMiniInkBar(bool immediate) {
    if (this->miniInkAutoHideTimerId != 0) {
        g_source_remove(this->miniInkAutoHideTimerId);
        this->miniInkAutoHideTimerId = 0;
    }
    if (!this->miniInkEventBox || (!this->miniInkVisible && !immediate)) {
        return;
    }
    startMiniInkAnim(0.0, 8.0, immediate ? 0.0 : 180.0);
}

void MainWindow::refreshMiniInkBarUi() {
    if (!this->miniInkEventBox || !this->control || !this->control->getToolHandler()) {
        return;
    }
    auto syncActive = [](GtkWidget* btn, bool on) {
        if (!btn) return;
        GtkStyleContext* sc = gtk_widget_get_style_context(btn);
        if (on) gtk_style_context_add_class(sc, "active");
        else gtk_style_context_remove_class(sc, "active");
    };
    syncActive(this->miniBtnPen, this->smartInkToolType == TOOL_PEN);
    syncActive(this->miniBtnHl, this->smartInkToolType == TOOL_HIGHLIGHTER);
    syncActive(this->miniBtnEraser, this->smartInkToolType == TOOL_ERASER);
    const bool showHlCaps = (this->lastSmartInkDrawTool == TOOL_HIGHLIGHTER);
    if (this->miniHlCapRevealer) {
        gtk_revealer_set_transition_duration(GTK_REVEALER(this->miniHlCapRevealer),
                                             isReduceMotionEnabled() ? 0 : 140);
        gtk_revealer_set_reveal_child(GTK_REVEALER(this->miniHlCapRevealer), showHlCaps);
    } else if (this->miniHlCapBox) {
        gtk_widget_set_visible(this->miniHlCapBox, showHlCaps);
    }
    const bool flatHl = !this->control->getSettings() || this->control->getSettings()->isHighlighterFlatCap();
    syncActive(this->miniBtnHlRect, flatHl);
    syncActive(this->miniBtnHlRound, !flatHl);
    if (this->miniHlRectArea) {
        gtk_widget_queue_draw(this->miniHlRectArea);
    }
    if (this->miniHlRoundArea) {
        gtk_widget_queue_draw(this->miniHlRoundArea);
    }
    for (int i = 0; i < 3; ++i) {
        if (this->miniColorAreas[i]) {
            gtk_widget_queue_draw(this->miniColorAreas[i]);
        }
    }
}

void MainWindow::initMiniInkBar(GtkOverlay* overlay) {
    if (!overlay || this->miniInkEventBox) {
        return;
    }
    this->miniInkEventBox = gtk_event_box_new();
    gtk_widget_set_name(this->miniInkEventBox, "miniInkFloatingBar");
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(this->miniInkEventBox), FALSE);
    gtk_widget_set_halign(this->miniInkEventBox, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(this->miniInkEventBox, GTK_ALIGN_START);
    // Positioned strictly via canvasOverlay "get-child-position" for zero-reflow StudioSpring drop-in
    gtk_widget_set_margin_top(this->miniInkEventBox, 0);
    gtk_widget_add_events(this->miniInkEventBox, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);

    g_signal_connect(this->miniInkEventBox, "enter-notify-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventCrossing*, gpointer p) -> gboolean {
                         auto* self = static_cast<MainWindow*>(p);
                         self->miniInkHovered = true;
                         if (self->miniInkAutoHideTimerId != 0) {
                             g_source_remove(self->miniInkAutoHideTimerId);
                             self->miniInkAutoHideTimerId = 0;
                         }
                         return FALSE;
                     }),
                     this);
    g_signal_connect(this->miniInkEventBox, "leave-notify-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventCrossing* ev, gpointer p) -> gboolean {
                         if (ev && ev->detail == GDK_NOTIFY_INFERIOR) {
                             return FALSE;
                         }
                         auto* self = static_cast<MainWindow*>(p);
                         self->miniInkHovered = false;
                         if (!self->miniInkStrokeActive && self->miniInkVisible) {
                             self->notifySmartInkStrokeEnd();
                         }
                         return FALSE;
                     }),
                     this);
    g_signal_connect(this->miniInkEventBox, "destroy",
                     G_CALLBACK(+[](GtkWidget*, gpointer p) {
                         auto* self = static_cast<MainWindow*>(p);
                         if (self->miniInkAutoHideTimerId != 0) {
                             g_source_remove(self->miniInkAutoHideTimerId);
                             self->miniInkAutoHideTimerId = 0;
                         }
                         self->miniInkAnimTickId = 0;
                         self->miniBarInnerTickId = 0;
                         self->miniInkEventBox = nullptr;
                         self->miniInkBarBox = nullptr;
                         self->miniBtnPen = nullptr;
                         self->miniBtnHl = nullptr;
                         self->miniBtnEraser = nullptr;
                         for (int i = 0; i < 3; ++i) {
                             self->miniToolAreas[i] = nullptr;
                             self->miniColorBtns[i] = nullptr;
                             self->miniColorAreas[i] = nullptr;
                             self->miniToolPressed[i] = false;
                         }
                         self->miniHlCapRevealer = nullptr;
                         self->miniHlCapBox = nullptr;
                         self->miniBtnHlRect = nullptr;
                         self->miniBtnHlRound = nullptr;
                         self->miniHlRectArea = nullptr;
                         self->miniHlRoundArea = nullptr;
                         self->miniPillPrimed = false;
                     }),
                     this);

    GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(4.0, this->window));
    this->miniInkBarBox = bar;
    gtk_style_context_add_class(gtk_widget_get_style_context(bar), "mini-ink-floating-bar");

    // Liquid StudioSpring::Glide sliding capsule + bottom accent bar behind active SmartInk tool
    g_signal_connect(
            bar, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
                auto* self = static_cast<MainWindow*>(p);
                GtkWidget* activeBtn = (self->smartInkToolType == TOOL_HIGHLIGHTER)
                                               ? self->miniBtnHl
                                               : ((self->smartInkToolType == TOOL_ERASER) ? self->miniBtnEraser
                                                                                          : self->miniBtnPen);
                if (!activeBtn || !gtk_widget_get_mapped(activeBtn)) {
                    return FALSE;
                }
                GtkAllocation alloc{};
                gtk_widget_get_allocation(activeBtn, &alloc);
                int tx = 0;
                int ty = 0;
                if (alloc.width <= 4 || alloc.height <= 4 ||
                    !gtk_widget_translate_coordinates(activeBtn, w, 0, 0, &tx, &ty)) {
                    return FALSE;
                }
                const double targetCx = tx + alloc.width * 0.5;
                const double targetW = static_cast<double>(alloc.width);
                if (!self->miniPillPrimed || self->isReduceMotionEnabled()) {
                    self->miniPillCenterX.snap(targetCx);
                    self->miniPillWidth.snap(targetW);
                    self->miniPillPrimed = true;
                } else {
                    const bool changed = std::abs(self->miniPillCenterX.target - targetCx) > 0.4 ||
                                         std::abs(self->miniPillWidth.target - targetW) > 0.4;
                    self->miniPillCenterX.retarget(targetCx);
                    self->miniPillWidth.retarget(targetW);
                    if (changed) {
                        self->ensureMiniBarInnerTick();
                    }
                }
                const double baseW = std::max(16.0, self->miniPillWidth.x);
                const double speed = std::abs(self->miniPillCenterX.v) / std::max(baseW, 12.0);
                const double energy = self->isReduceMotionEnabled() ? 0.0 : std::tanh(speed / 12.0);
                const double extraW = std::min(baseW * 0.14, 9.0) * energy;
                const double drawW = baseW + extraW;
                const double drawH = alloc.height * (1.0 - 0.04 * energy);
                const double drawX = self->miniPillCenterX.x - drawW * 0.5;
                const double drawY = ty + (alloc.height - drawH) * 0.5;

                cairo_save(cr);
                drawRoundedBoxPath(cr, drawX, drawY, drawW, drawH, 10.0);
                if (self->darkMode) {
                    cairo_set_source_rgba(cr, 0.278, 0.482, 0.918, 0.28);
                } else {
                    cairo_set_source_rgba(cr, 0xE7 / 255.0, 0xEF / 255.0, 0xFF / 255.0, 1.0);
                }
                cairo_fill(cr);

                const double barW = std::min(18.0, std::max(12.0, baseW * 0.42)) + extraW * 0.45;
                const double barH = 2.4;
                const double barX = self->miniPillCenterX.x - barW * 0.5;
                const double barY = drawY + drawH - barH - 2.5;
                drawRoundedBoxPath(cr, barX, barY, barW, barH, barH * 0.5);
                if (self->smartInkToolType == TOOL_HIGHLIGHTER && self->control && self->control->getToolHandler()) {
                    const uint32_t hlCol =
                            static_cast<uint32_t>(self->control->getToolHandler()->getTool(TOOL_HIGHLIGHTER).getColor());
                    cairo_set_source_rgba(cr, ((hlCol >> 16) & 0xFFU) / 255.0, ((hlCol >> 8) & 0xFFU) / 255.0,
                                          (hlCol & 0xFFU) / 255.0, 0.95);
                } else if (self->darkMode) {
                    cairo_set_source_rgba(cr, 0x7A / 255.0, 0xA7 / 255.0, 1.0, 0.96);
                } else {
                    cairo_set_source_rgba(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0, 0.96);
                }
                cairo_fill(cr);
                cairo_restore(cr);
                return FALSE;
            }),
            this);

    auto makeToolBtn = [&](int idx, const char* tooltip, ToolType tt) {
        GtkWidget* b = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_widget_set_tooltip_text(b, tooltip);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), "mini-ink-tool-btn");

        GtkWidget* area = gtk_drawing_area_new();
        gtk_widget_set_size_request(area, StudioDpi::dp(22.0, this->window), StudioDpi::dp(22.0, this->window));
        this->miniToolAreas[idx] = area;
        g_object_set_data(G_OBJECT(area), "mini-tool-idx", GINT_TO_POINTER(idx));
        g_signal_connect(
                area, "draw",
                G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
                    auto* self = static_cast<MainWindow*>(p);
                    const int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "mini-tool-idx"));
                    const ToolType type = (i == 1) ? TOOL_HIGHLIGHTER : ((i == 2) ? TOOL_ERASER : TOOL_PEN);
                    const bool active = (self->smartInkToolType == type);
                    const bool dark = self->darkMode;
                    const double ww = gtk_widget_get_allocated_width(w);
                    const double hh = gtk_widget_get_allocated_height(w);
                    const double sc = std::min(ww, hh) / 24.0;
                    const double liftVal = StudioSpring::softClamp(self->miniToolLift[i].x, -0.25, 1.35, 0.25);
                    const double popScale = std::clamp(self->miniToolScale[i].x, 0.80, 1.24);
                    const double pressSinkY = (1.0 - std::min(1.0, popScale)) * 7.0;
                    const double liftY = -1.3 * liftVal + pressSinkY;
                    const double tiltRad = (i == 0 || i == 1)
                                                   ? std::clamp(self->miniToolLift[i].v * 0.0085, -0.075, 0.075)
                                                   : 0.0;

                    auto setFg = [&]() {
                        if (active) {
                            if (dark) cairo_set_source_rgb(cr, 0x99 / 255.0, 0xBC / 255.0, 1.0);
                            else cairo_set_source_rgb(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0);
                        } else if (dark) {
                            cairo_set_source_rgb(cr, 0xCC / 255.0, 0xD5 / 255.0, 0xE3 / 255.0);
                        } else {
                            cairo_set_source_rgb(cr, 0x3F / 255.0, 0x51 / 255.0, 0x6A / 255.0);
                        }
                    };

                    cairo_save(cr);
                    cairo_translate(cr, ww * 0.5, hh * 0.54 + liftY);
                    if (std::abs(tiltRad) > 0.0005) cairo_rotate(cr, tiltRad);
                    cairo_scale(cr, popScale, popScale);
                    cairo_translate(cr, -12.0 * sc, -13.0 * sc);
                    cairo_scale(cr, sc, sc);
                    cairo_set_line_width(cr, 1.85);
                    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

                    if (i == 0) {
                        uint32_t penCol = 0xFF222F40U;
                        if (self->control && self->control->getToolHandler()) {
                            penCol = static_cast<uint32_t>(
                                    self->control->getToolHandler()->getTool(TOOL_PEN).getColor());
                        }
                        setFg();
                        cairo_move_to(cr, 12.0, 2.2);
                        cairo_line_to(cr, 19.0, 11.2);
                        cairo_line_to(cr, 16.2, 16.2);
                        cairo_line_to(cr, 7.8, 16.2);
                        cairo_line_to(cr, 5.0, 11.2);
                        cairo_close_path(cr);
                        cairo_stroke(cr);
                        cairo_move_to(cr, 12.0, 2.5);
                        cairo_line_to(cr, 12.0, 9.5);
                        cairo_stroke(cr);
                        cairo_arc(cr, 12.0, 10.9, 1.55, 0.0, 2.0 * M_PI);
                        cairo_fill(cr);
                        drawRoundedBoxPath(cr, 6.4, 18.0, 11.2, 3.4, 1.5);
                        cairo_set_source_rgb(cr, ((penCol >> 16) & 0xFFU) / 255.0, ((penCol >> 8) & 0xFFU) / 255.0,
                                             (penCol & 0xFFU) / 255.0);
                        cairo_fill(cr);
                    } else if (i == 1) {
                        uint32_t hlCol = 0xFFFFDC33U;
                        if (self->control && self->control->getToolHandler()) {
                            hlCol = static_cast<uint32_t>(
                                    self->control->getToolHandler()->getTool(TOOL_HIGHLIGHTER).getColor());
                        }
                        const bool flatTip = !self->control || !self->control->getSettings() ||
                                             self->control->getSettings()->isHighlighterFlatCap();
                        const double hr = ((hlCol >> 16) & 0xFFU) / 255.0;
                        const double hg = ((hlCol >> 8) & 0xFFU) / 255.0;
                        const double hb = (hlCol & 0xFFU) / 255.0;
                        if (flatTip) {
                            cairo_move_to(cr, 7.8, 8.8);
                            cairo_line_to(cr, 7.8, 4.8);
                            cairo_line_to(cr, 16.2, 2.2);
                            cairo_line_to(cr, 16.2, 8.8);
                            cairo_close_path(cr);
                        } else {
                            cairo_move_to(cr, 7.8, 8.8);
                            cairo_line_to(cr, 7.8, 6.4);
                            cairo_arc(cr, 12.0, 6.4, 4.2, M_PI, 2.0 * M_PI);
                            cairo_line_to(cr, 16.2, 8.8);
                            cairo_close_path(cr);
                        }
                        cairo_set_source_rgba(cr, hr, hg, hb, 0.94);
                        cairo_fill_preserve(cr);
                        setFg();
                        cairo_stroke(cr);
                        drawRoundedBoxPath(cr, 5.6, 8.8, 12.8, 8.6, 2.2);
                        cairo_set_source_rgba(cr, hr, hg, hb, 0.16);
                        cairo_fill_preserve(cr);
                        setFg();
                        cairo_stroke(cr);
                        drawRoundedBoxPath(cr, 5.6, 19.0, 12.8, 3.2, 1.5);
                        cairo_set_source_rgb(cr, hr, hg, hb);
                        cairo_fill(cr);
                    } else {
                        cairo_save(cr);
                        drawRoundedBoxPath(cr, 5.4, 3.0, 13.2, 15.6, 2.8);
                        cairo_clip(cr);
                        if (dark) cairo_set_source_rgba(cr, 0x99 / 255.0, 0xBC / 255.0, 1.0, active ? 0.22 : 0.10);
                        else cairo_set_source_rgba(cr, 0x29 / 255.0, 0x5F / 255.0, 0xCF / 255.0, active ? 0.14 : 0.07);
                        cairo_rectangle(cr, 5.4, 10.8, 13.2, 7.8);
                        cairo_fill(cr);
                        cairo_restore(cr);
                        setFg();
                        drawRoundedBoxPath(cr, 5.4, 3.0, 13.2, 15.6, 2.8);
                        cairo_stroke(cr);
                        cairo_move_to(cr, 5.4, 10.8);
                        cairo_line_to(cr, 18.6, 10.8);
                        cairo_stroke(cr);
                        cairo_move_to(cr, 3.8, 21.0);
                        cairo_line_to(cr, 20.2, 21.0);
                        cairo_stroke(cr);
                    }
                    cairo_restore(cr);
                    return FALSE;
                }),
                this);
        gtk_container_add(GTK_CONTAINER(b), area);
        gtk_widget_add_events(b, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_LEAVE_NOTIFY_MASK);
        g_object_set_data(G_OBJECT(b), "mini-tool-type", GINT_TO_POINTER(static_cast<int>(tt)));
        g_object_set_data(G_OBJECT(b), "mini-tool-idx", GINT_TO_POINTER(idx));
        // Switch immediately on button-press so slight stylus jitter never drops tool switch;
        // re-clicking (or right-clicking) the active Highlighter button toggles flat/round tip shape.
        g_signal_connect(b, "button-press-event",
                         G_CALLBACK(+[](GtkWidget* w, GdkEventButton* ev, gpointer p) -> gboolean {
                             if (!ev) return FALSE;
                             auto* self = static_cast<MainWindow*>(p);
                             const auto type = static_cast<ToolType>(
                                     GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "mini-tool-type")));
                             const int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "mini-tool-idx"));
                             if (i >= 0 && i < 3 && !self->isReduceMotionEnabled()) {
                                 self->miniToolPressed[i] = true;
                                 self->miniToolScale[i].retarget(0.85);
                                 self->ensureMiniBarInnerTick();
                             }
                             if (type == TOOL_HIGHLIGHTER &&
                                 (ev->button == 3 ||
                                  (ev->button == 1 && self->smartInkToolType == TOOL_HIGHLIGHTER))) {
                                 const bool curFlat = !self->control || !self->control->getSettings() ||
                                                      self->control->getSettings()->isHighlighterFlatCap();
                                 self->setHighlighterFlatCapMode(!curFlat);
                                 self->setSmartInkToolType(TOOL_HIGHLIGHTER);
                                 if (!self->miniInkStrokeActive) {
                                     self->notifySmartInkStrokeEnd();
                                 }
                                 return TRUE;
                             }
                             if (ev->button == 1) {
                                 self->setSmartInkToolType(type);
                                 if (!self->miniInkStrokeActive) {
                                     self->notifySmartInkStrokeEnd();
                                 }
                                 return TRUE;
                             }
                             return FALSE;
                         }),
                         this);
        g_signal_connect(b, "button-release-event",
                         G_CALLBACK(+[](GtkWidget* w, GdkEventButton*, gpointer p) -> gboolean {
                             auto* self = static_cast<MainWindow*>(p);
                             const int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "mini-tool-idx"));
                             if (i >= 0 && i < 3) {
                                 const bool wasP = self->miniToolPressed[i];
                                 self->miniToolPressed[i] = false;
                                 if (!self->isReduceMotionEnabled()) {
                                     self->miniToolScale[i].retarget(1.0);
                                     if (wasP) self->miniToolScale[i].impulse(2.8, 10.0);
                                     self->ensureMiniBarInnerTick();
                                 }
                             }
                             return FALSE;
                         }),
                         this);
        g_signal_connect(b, "leave-notify-event",
                         G_CALLBACK(+[](GtkWidget* w, GdkEventCrossing*, gpointer p) -> gboolean {
                             auto* self = static_cast<MainWindow*>(p);
                             const int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "mini-tool-idx"));
                             if (i >= 0 && i < 3 && self->miniToolPressed[i]) {
                                 self->miniToolPressed[i] = false;
                                 self->miniToolScale[i].retarget(1.0);
                                 self->ensureMiniBarInnerTick();
                             }
                             return FALSE;
                         }),
                         this);
        g_signal_connect(b, "grab-broken-event",
                         G_CALLBACK(+[](GtkWidget* w, GdkEventGrabBroken*, gpointer p) -> gboolean {
                             auto* self = static_cast<MainWindow*>(p);
                             const int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "mini-tool-idx"));
                             if (i >= 0 && i < 3 && self->miniToolPressed[i]) {
                                 self->miniToolPressed[i] = false;
                                 self->miniToolScale[i].retarget(1.0);
                                 self->ensureMiniBarInnerTick();
                             }
                             return FALSE;
                         }),
                         this);
        g_signal_connect(b, "clicked",
                         G_CALLBACK(+[](GtkButton* btn, gpointer p) {
                             auto* self = static_cast<MainWindow*>(p);
                             const auto type = static_cast<ToolType>(
                                     GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "mini-tool-type")));
                             self->setSmartInkToolType(type);
                             if (!self->miniInkStrokeActive) {
                                 self->notifySmartInkStrokeEnd();
                             }
                         }),
                         this);
        return b;
    };

    this->miniBtnPen = makeToolBtn(0, "临时钢笔", TOOL_PEN);
    this->miniBtnHl = makeToolBtn(1, "临时荧光笔（再次点击或右键切换长方形/圆形笔头）", TOOL_HIGHLIGHTER);
    this->miniBtnEraser = makeToolBtn(2, "临时橡皮擦", TOOL_ERASER);
    this->miniToolLift[0].snap(1.0);
    this->miniSwatchMorphSpring.snap(this->lastSmartInkDrawTool == TOOL_HIGHLIGHTER ? 1.0 : 0.0);
    gtk_box_pack_start(GTK_BOX(bar), this->miniBtnPen, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), this->miniBtnHl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), this->miniBtnEraser, FALSE, FALSE, 0);

    GtkWidget* sep1 = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_margin_top(sep1, StudioDpi::dp(6.0, this->window));
    gtk_widget_set_margin_bottom(sep1, StudioDpi::dp(6.0, this->window));
    gtk_widget_set_margin_start(sep1, StudioDpi::dp(2.0, this->window));
    gtk_widget_set_margin_end(sep1, StudioDpi::dp(2.0, this->window));
    gtk_box_pack_start(GTK_BOX(bar), sep1, FALSE, FALSE, 0);

    // Inline Highlighter tip-shape picker wrapped in horizontal GtkRevealer (140ms smooth slide)
    // so color swatches never teleport sideways when toggling Pen <-> Highlighter.
    this->miniHlCapRevealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(this->miniHlCapRevealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_RIGHT);
    gtk_revealer_set_transition_duration(GTK_REVEALER(this->miniHlCapRevealer), 140);
    gtk_revealer_set_reveal_child(GTK_REVEALER(this->miniHlCapRevealer), FALSE);
    this->miniHlCapBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, StudioDpi::dp(3.0, this->window));

    auto makeCapBtn = [&](bool isFlat, const char* tooltip, GtkWidget*& outArea) {
        GtkWidget* cb = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(cb), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(cb, FALSE);
        gtk_widget_set_tooltip_text(cb, tooltip);
        gtk_style_context_add_class(gtk_widget_get_style_context(cb), "mini-ink-cap-btn");
        outArea = gtk_drawing_area_new();
        gtk_widget_set_size_request(outArea, StudioDpi::dp(18.0, this->window), StudioDpi::dp(18.0, this->window));
        gtk_container_add(GTK_CONTAINER(cb), outArea);
        g_object_set_data(G_OBJECT(outArea), "cap-is-flat", GINT_TO_POINTER(isFlat ? 1 : 0));
        g_signal_connect(outArea, "draw",
                         G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
                             auto* self = static_cast<MainWindow*>(p);
                             const bool flat =
                                     GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "cap-is-flat")) != 0;
                             uint32_t col = 0xFFFFDC33U;
                             if (self->control && self->control->getToolHandler()) {
                                 col = static_cast<uint32_t>(
                                               self->control->getToolHandler()->getTool(TOOL_HIGHLIGHTER).getColor()) |
                                       0xFF000000U;
                             }
                             const double r = ((col >> 16) & 0xFFU) / 255.0;
                             const double g = ((col >> 8) & 0xFFU) / 255.0;
                             const double bl = (col & 0xFFU) / 255.0;
                             const double ww = gtk_widget_get_allocated_width(w);
                             const double hh = gtk_widget_get_allocated_height(w);
                             const double cx = ww * 0.5;
                             const double cy = hh * 0.5;
                             const double s = std::min(ww, hh) / 20.0;
                             const double capSc = std::clamp(self->miniCapScale[flat ? 0 : 1].x, 0.82, 1.24);
                             cairo_save(cr);
                             cairo_translate(cr, cx, cy);
                             cairo_scale(cr, capSc, capSc);
                             cairo_translate(cr, -cx, -cy);
                             if (flat) {
                                 cairo_rectangle(cr, cx - 7.0 * s, cy - 4.0 * s, 14.0 * s, 8.0 * s);
                                 cairo_set_source_rgba(cr, r, g, bl, 0.90);
                                 cairo_fill_preserve(cr);
                                 cairo_set_source_rgba(cr, 0.14, 0.20, 0.29, 0.36);
                                 cairo_set_line_width(cr, 1.0 * s);
                                 cairo_stroke(cr);
                             } else {
                                 cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                                 cairo_set_line_width(cr, 6.8 * s);
                                 cairo_move_to(cr, cx - 4.0 * s, cy);
                                 cairo_line_to(cr, cx + 4.0 * s, cy);
                                 cairo_set_source_rgba(cr, r, g, bl, 0.90);
                                 cairo_stroke(cr);
                                 cairo_set_line_width(cr, 0.95 * s);
                                 cairo_set_source_rgba(cr, 0.14, 0.20, 0.29, 0.30);
                                 cairo_new_sub_path(cr);
                                 cairo_arc(cr, cx + 4.0 * s, cy, 3.4 * s, -M_PI * 0.5, M_PI * 0.5);
                                 cairo_line_to(cr, cx - 4.0 * s, cy + 3.4 * s);
                                 cairo_arc(cr, cx - 4.0 * s, cy, 3.4 * s, M_PI * 0.5, M_PI * 1.5);
                                 cairo_close_path(cr);
                                 cairo_stroke(cr);
                             }
                             cairo_restore(cr);
                             return FALSE;
                         }),
                         this);
        g_object_set_data(G_OBJECT(cb), "cap-is-flat", GINT_TO_POINTER(isFlat ? 1 : 0));
        g_signal_connect(cb, "button-press-event",
                         G_CALLBACK(+[](GtkWidget* w, GdkEventButton* ev, gpointer p) -> gboolean {
                             if (ev && ev->button == 1) {
                                 auto* self = static_cast<MainWindow*>(p);
                                 const bool flat =
                                         GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "cap-is-flat")) != 0;
                                 self->setHighlighterFlatCapMode(flat);
                                 self->setSmartInkToolType(TOOL_HIGHLIGHTER);
                                 if (!self->miniInkStrokeActive) {
                                     self->notifySmartInkStrokeEnd();
                                 }
                                 return TRUE;
                             }
                             return FALSE;
                         }),
                         this);
        g_signal_connect(cb, "clicked",
                         G_CALLBACK(+[](GtkButton* btn, gpointer p) {
                             auto* self = static_cast<MainWindow*>(p);
                             const bool flat =
                                     GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "cap-is-flat")) != 0;
                             self->setHighlighterFlatCapMode(flat);
                             self->setSmartInkToolType(TOOL_HIGHLIGHTER);
                             if (!self->miniInkStrokeActive) {
                                 self->notifySmartInkStrokeEnd();
                             }
                         }),
                         this);
        gtk_widget_show_all(cb);
        return cb;
    };

    this->miniBtnHlRect = makeCapBtn(true, "长方形荧光笔（平头色带 · 横划自动规整）", this->miniHlRectArea);
    this->miniBtnHlRound = makeCapBtn(false, "圆形荧光笔（圆头笔尖 · 自由圆滑轨迹）", this->miniHlRoundArea);
    GtkWidget* sepCap = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_margin_top(sepCap, StudioDpi::dp(6.0, this->window));
    gtk_widget_set_margin_bottom(sepCap, StudioDpi::dp(6.0, this->window));
    gtk_widget_set_margin_start(sepCap, StudioDpi::dp(2.0, this->window));
    gtk_widget_set_margin_end(sepCap, StudioDpi::dp(2.0, this->window));
    gtk_widget_show(sepCap);
    gtk_box_pack_start(GTK_BOX(this->miniHlCapBox), this->miniBtnHlRect, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->miniHlCapBox), this->miniBtnHlRound, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(this->miniHlCapBox), sepCap, FALSE, FALSE, 0);
    gtk_widget_show_all(this->miniHlCapBox);
    gtk_container_add(GTK_CONTAINER(this->miniHlCapRevealer), this->miniHlCapBox);
    gtk_box_pack_start(GTK_BOX(bar), this->miniHlCapRevealer, FALSE, FALSE, 0);

    static const uint32_t kMiniPenColors[3] = {0xFF222F40U, 0xFF295FCFU, 0xFFD64942U};
    static const uint32_t kMiniHlColors[3] = {0xFFFFDC33U, 0xFFFF994DU, 0xFF48D996U};
    struct SwatchCtx {
        MainWindow* win;
        int idx;
    };
    for (int i = 0; i < 3; ++i) {
        GtkWidget* b = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(b, FALSE);
        gtk_widget_set_size_request(b, StudioDpi::dp(23.0, this->window), StudioDpi::dp(23.0, this->window));
        gtk_style_context_add_class(gtk_widget_get_style_context(b), "mini-ink-swatch-btn");
        GtkWidget* area = gtk_drawing_area_new();
        gtk_widget_set_size_request(area, StudioDpi::dp(18.0, this->window), StudioDpi::dp(18.0, this->window));
        gtk_container_add(GTK_CONTAINER(b), area);
        this->miniColorBtns[i] = b;
        this->miniColorAreas[i] = area;

        auto* sctx = new SwatchCtx{this, i};
        g_signal_connect_data(
                area, "draw",
                G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer p) -> gboolean {
                    auto* c = static_cast<SwatchCtx*>(p);
                    if (!c->win->control || !c->win->control->getToolHandler()) {
                        return FALSE;
                    }
                    const bool isHl = (c->win->lastSmartInkDrawTool == TOOL_HIGHLIGHTER);
                    const uint32_t col = isHl ? kMiniHlColors[c->idx] : kMiniPenColors[c->idx];
                    const uint32_t activeCol =
                            static_cast<uint32_t>(c->win->control->getToolHandler()
                                                          ->getTool(c->win->lastSmartInkDrawTool)
                                                          .getColor()) |
                            0xFF000000U;
                    const bool sel = (col == activeCol) && (c->win->smartInkToolType != TOOL_ERASER);
                    const double ww = gtk_widget_get_allocated_width(w);
                    const double hh = gtk_widget_get_allocated_height(w);
                    const double cx = ww * 0.5;
                    const double cy = hh * 0.5;
                    const double s = std::min(ww, hh) / 22.0;
                    const double r = ((col >> 16) & 0xFFU) / 255.0;
                    const double g = ((col >> 8) & 0xFFU) / 255.0;
                    const double bl = (col & 0xFFU) / 255.0;

                    const bool flatHl = !c->win->control->getSettings() ||
                                        c->win->control->getSettings()->isHighlighterFlatCap();
                    const double swScale = std::clamp(c->win->miniSwatchScale[c->idx].x, 0.80, 1.26);
                    const double m = std::clamp(c->win->miniSwatchMorphSpring.x, 0.0, 1.0);
                    const double baseW = (14.4 - 1.2 * m) * swScale * s;
                    const double baseH = (14.4 - 4.8 * m) * swScale * s;
                    const double ringPad = 2.1 * s;
                    const double rad = (flatHl && isHl) ? (baseH * (0.5 - 0.36 * m)) : (baseH * 0.5);
                    cairo_save(cr);
                    if (sel) {
                        drawRoundedBoxPath(cr, cx - baseW * 0.5 - ringPad, cy - baseH * 0.5 - ringPad,
                                           baseW + ringPad * 2.0, baseH + ringPad * 2.0, rad + ringPad * 0.7);
                        cairo_set_source_rgb(cr, 0.161, 0.373, 0.812);
                        cairo_set_line_width(cr, 1.85 * s);
                        cairo_stroke(cr);
                    }
                    drawRoundedBoxPath(cr, cx - baseW * 0.5, cy - baseH * 0.5, baseW, baseH, rad);
                    cairo_set_source_rgb(cr, r, g, bl);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgba(cr, 0.1, 0.14, 0.22, 0.22);
                    cairo_set_line_width(cr, 0.9 * s);
                    cairo_stroke(cr);
                    cairo_restore(cr);
                    return FALSE;
                }),
                sctx, [](gpointer p, GClosure*) { delete static_cast<SwatchCtx*>(p); }, GConnectFlags(0));

        g_object_set_data(G_OBJECT(b), "mini-sw-idx", GINT_TO_POINTER(i));
        g_signal_connect(b, "clicked",
                         G_CALLBACK(+[](GtkButton* btn, gpointer p) {
                             auto* self = static_cast<MainWindow*>(p);
                             if (!self->control || !self->control->getToolHandler()) return;
                             const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "mini-sw-idx"));
                             const ToolType dt = self->lastSmartInkDrawTool;
                             const uint32_t col =
                                     (dt == TOOL_HIGHLIGHTER) ? kMiniHlColors[idx] : kMiniPenColors[idx];
                             self->control->getToolHandler()->getTool(dt).setColor(Color(col));
                             if (!self->isReduceMotionEnabled()) {
                                 self->miniSwatchScale[idx].retarget(1.0);
                                 self->miniSwatchScale[idx].impulse(2.8, 9.5);
                                 self->ensureMiniBarInnerTick();
                             }
                             self->setSmartInkToolType(dt);
                             if (!self->miniInkStrokeActive) {
                                 self->notifySmartInkStrokeEnd();
                             }
                         }),
                         this);
        gtk_box_pack_start(GTK_BOX(bar), b, FALSE, FALSE, 0);
    }

    GtkWidget* sep2 = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_margin_top(sep2, StudioDpi::dp(6.0, this->window));
    gtk_widget_set_margin_bottom(sep2, StudioDpi::dp(6.0, this->window));
    gtk_widget_set_margin_start(sep2, StudioDpi::dp(2.0, this->window));
    gtk_widget_set_margin_end(sep2, StudioDpi::dp(2.0, this->window));
    gtk_box_pack_start(GTK_BOX(bar), sep2, FALSE, FALSE, 0);

    GtkWidget* btnMore = gtk_button_new_with_label("⋯");
    gtk_button_set_relief(GTK_BUTTON(btnMore), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(btnMore, FALSE);
    gtk_widget_set_tooltip_text(btnMore, "展开完整手写工具栏并进入手写模式");
    gtk_style_context_add_class(gtk_widget_get_style_context(btnMore), "mini-ink-tool-btn");
    g_signal_connect(btnMore, "clicked",
                     G_CALLBACK(+[](GtkButton*, gpointer p) {
                         auto* self = static_cast<MainWindow*>(p);
                         self->hideMiniInkBar(true);
                         self->setWorkspaceMode(WorkspaceMode::Handwriting, false, false, true);
                     }),
                     this);
    gtk_box_pack_start(GTK_BOX(bar), btnMore, FALSE, FALSE, 0);

    gtk_widget_show_all(bar);
    gtk_container_add(GTK_CONTAINER(this->miniInkEventBox), bar);
    gtk_overlay_add_overlay(overlay, this->miniInkEventBox);
    gtk_overlay_set_overlay_pass_through(overlay, this->miniInkEventBox, TRUE);
    // Keep miniInkFloatingBar below rightAiOverlayBox in Z-order if right AI overlay exists
    if (this->rightAiOverlayBox && gtk_widget_get_parent(this->rightAiOverlayBox) == GTK_WIDGET(overlay)) {
        gtk_overlay_reorder_overlay(overlay, this->rightAiOverlayBox, -1);
    }
    gtk_widget_set_opacity(this->miniInkEventBox, 0.0);
    gtk_widget_set_no_show_all(this->miniInkEventBox, TRUE);
    gtk_widget_hide(this->miniInkEventBox);
    refreshMiniInkBarUi();
}

namespace {
double evalCubicBezierMode(double t, double x1, double y1, double x2, double y2) {
    t = std::clamp(t, 0.0, 1.0);
    auto sampleX = [&](double u) {
        const double inv = 1.0 - u;
        return 3.0 * inv * inv * u * x1 + 3.0 * inv * u * u * x2 + u * u * u;
    };
    auto sampleDX = [&](double u) {
        const double inv = 1.0 - u;
        return 3.0 * inv * inv * x1 + 6.0 * inv * u * (x2 - x1) + 3.0 * u * u * (1.0 - x2);
    };
    auto sampleY = [&](double u) {
        const double inv = 1.0 - u;
        return 3.0 * inv * inv * u * y1 + 3.0 * inv * u * u * y2 + u * u * u;
    };
    double u = t;
    for (int i = 0; i < 6; ++i) {
        const double err = sampleX(u) - t;
        const double dx = sampleDX(u);
        if (std::fabs(dx) < 1e-6) break;
        u = std::clamp(u - err / dx, 0.0, 1.0);
    }
    return sampleY(u);
}

void roundedRectPathMode(cairo_t* cr, double x, double y, double w, double h, double r) {
    const double rad = std::min(r, std::min(w, h) * 0.5);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rad, y + rad, rad, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - rad, y + h - rad, rad, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + rad, y + h - rad, rad, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + rad, y + rad, rad, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

void drawOpenBookGlyph(cairo_t* cr, double cx, double cy, double size) {
    const double s = size / 24.0;
    cairo_save(cr);
    cairo_translate(cr, cx - size * 0.5, cy - size * 0.5);
    cairo_scale(cr, s, s);
    cairo_set_line_width(cr, 1.85);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    // Left page
    cairo_move_to(cr, 12.0, 6.0);
    cairo_curve_to(cr, 8.6, 4.0, 5.2, 3.8, 2.2, 5.0);
    cairo_line_to(cr, 2.2, 19.0);
    cairo_curve_to(cr, 5.2, 17.6, 8.6, 17.8, 12.0, 20.0);
    // Right page
    cairo_curve_to(cr, 15.4, 17.8, 18.8, 17.6, 21.8, 19.0);
    cairo_line_to(cr, 21.8, 5.0);
    cairo_curve_to(cr, 18.8, 3.8, 15.4, 4.0, 12.0, 6.0);
    // Spine
    cairo_move_to(cr, 12.0, 6.0);
    cairo_line_to(cr, 12.0, 20.0);
    cairo_stroke(cr);
    cairo_restore(cr);
}

void drawTiltedPenGlyph(cairo_t* cr, double cx, double cy, double size) {
    const double s = size / 24.0;
    cairo_save(cr);
    cairo_translate(cr, cx - size * 0.5, cy - size * 0.5);
    cairo_scale(cr, s, s);
    cairo_set_line_width(cr, 1.85);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 4.2, 15.8);
    cairo_line_to(cr, 15.8, 4.2);
    cairo_curve_to(cr, 17.4, 2.6, 19.6, 2.6, 20.6, 3.6);
    cairo_curve_to(cr, 21.6, 4.6, 21.6, 6.8, 19.8, 8.4);
    cairo_line_to(cr, 8.2, 19.8);
    cairo_line_to(cr, 3.0, 21.0);
    cairo_close_path(cr);
    cairo_move_to(cr, 14.0, 6.0);
    cairo_line_to(cr, 18.0, 10.0);
    cairo_stroke(cr);
    cairo_restore(cr);
}
}  // namespace

void MainWindow::refreshModeSegment() {
    if (this->modeSegmentArea) {
        gtk_widget_queue_draw(this->modeSegmentArea);
    }
}

void MainWindow::applyHeaderModeSegLayoutForTier(int tier) {
    this->modeSegTier = tier;
    if (this->modeSegmentArea) {
        const double baseW = (tier >= 2) ? 74.0 : ((tier == 1) ? 148.0 : 166.0);
        const double baseH = (tier == 0) ? 34.0 : 32.0;
        gtk_widget_set_size_request(this->modeSegmentArea, StudioDpi::dp(baseW, this->window),
                                    StudioDpi::dp(baseH, this->window));
        gtk_widget_queue_draw(this->modeSegmentArea);
    }
    if (this->modeSegmentEventBox) {
        const double m = (tier >= 2) ? 4.0 : ((tier == 1) ? 7.0 : 11.0);
        gtk_widget_set_margin_start(this->modeSegmentEventBox, StudioDpi::dp(m, this->window));
    }
    if (this->headerModeSep) {
        const double m = (tier >= 2) ? 4.0 : ((tier == 1) ? 7.0 : 11.0);
        gtk_widget_set_size_request(this->headerModeSep, 1, StudioDpi::dp(14.0, this->window));
        gtk_widget_set_margin_start(this->headerModeSep, StudioDpi::dp(m, this->window));
        gtk_widget_set_margin_end(this->headerModeSep, StudioDpi::dp(m, this->window));
        gtk_widget_queue_draw(this->headerModeSep);
    }
}

void MainWindow::startModeSegSliderAnim(double target, bool immediate) {
    if (!this->modeSegmentArea) {
        this->modeSegProgress = target;
        this->modeSegSpring.snap(target);
        return;
    }
    this->modeSegAnimTarget = target;
    if (immediate || isReduceMotionEnabled()) {
        if (this->modeSegAnimTickId != 0) {
            gtk_widget_remove_tick_callback(this->modeSegmentArea, this->modeSegAnimTickId);
            this->modeSegAnimTickId = 0;
        }
        this->modeSegProgress = target;
        this->modeSegSpring.snap(target);
        gtk_widget_queue_draw(this->modeSegmentArea);
        return;
    }
    // Preserve live velocity when rapidly toggled mid-flight (Ctrl+R / clicks)
    this->modeSegSpring.retarget(target);
    if (this->modeSegSpring.settled(0.001, 0.025)) {
        this->modeSegProgress = target;
        this->modeSegSpring.snap(target);
        gtk_widget_queue_draw(this->modeSegmentArea);
        return;
    }
    if (this->modeSegAnimTickId == 0) {
        this->modeSegLastFrameUs = 0;
        auto onTick = +[](GtkWidget* w, GdkFrameClock* clk, gpointer p) -> gboolean {
            auto* self = static_cast<MainWindow*>(p);
            const double dt = StudioSpring::computeDt(self->modeSegLastFrameUs, clk);
            if (dt <= 0.0) {
                return G_SOURCE_CONTINUE;
            }
            self->modeSegSpring.step(dt, StudioSpring::Glide);
            self->modeSegProgress = self->modeSegSpring.x;
            gtk_widget_queue_draw(w);
            if (self->modeSegSpring.settled(0.001, 0.025)) {
                self->modeSegSpring.snap(self->modeSegSpring.target);
                self->modeSegProgress = self->modeSegSpring.target;
                self->modeSegAnimTickId = 0;
                return G_SOURCE_REMOVE;
            }
            return G_SOURCE_CONTINUE;
        };
        this->modeSegAnimTickId = gtk_widget_add_tick_callback(this->modeSegmentArea, onTick, this, nullptr);
    }
}

void MainWindow::setModeSegTempInkActive(bool active) {
    if (!this->modeSegmentArea || !GTK_IS_WIDGET(this->modeSegmentArea) ||
        gtk_widget_in_destruction(this->modeSegmentArea)) {
        return;
    }
    if (this->modeSegTempInkHoldTimerId != 0) {
        g_source_remove(this->modeSegTempInkHoldTimerId);
        this->modeSegTempInkHoldTimerId = 0;
    }
    if (active) {
        if (!isReaderMode()) {
            return;
        }
        // Unconditionally cancel any in-flight glow fade-out so a new stroke never gets erased mid-stroke
        if (this->modeSegTempInkTickId != 0) {
            gtk_widget_remove_tick_callback(this->modeSegmentArea, this->modeSegTempInkTickId);
            this->modeSegTempInkTickId = 0;
        }
        const bool freshStroke = (this->modeSegTempInkGlow <= 0.01);
        this->modeSegTempInkGlow = 1.0;
        if (!isReduceMotionEnabled()) {
            this->modeSegTempInkPop.retarget(1.0);
            this->modeSegTempInkPop.impulse(freshStroke ? 3.4 : 2.2, 10.0);
            this->modeSegTempInkLastUs = 0;
            this->modeSegTempInkPulseStartUs = g_get_monotonic_time();
            this->modeSegTempInkPulse = 0.01;
            auto onPulseTick = +[](GtkWidget* w, GdkFrameClock* clk, gpointer sp) -> gboolean {
                auto* win = static_cast<MainWindow*>(sp);
                if (win->isReduceMotionEnabled() || !win->isReaderMode()) {
                    win->modeSegTempInkPulse = 0.0;
                    win->modeSegTempInkPop.snap(1.0);
                    win->modeSegTempInkTickId = 0;
                    gtk_widget_queue_draw(w);
                    return G_SOURCE_REMOVE;
                }
                const double dt = StudioSpring::computeDt(win->modeSegTempInkLastUs, clk);
                if (dt > 0.0) {
                    win->modeSegTempInkPop.step(dt, StudioSpring::Pop);
                }
                const double sec = std::max(
                        0.0, static_cast<double>(StudioSpring::frameTimeUs(clk) - win->modeSegTempInkPulseStartUs) /
                                     1000000.0);
                win->modeSegTempInkPulse = (sec >= 0.28) ? 0.0 : std::max(0.0, 1.0 - sec / 0.28);
                gtk_widget_queue_draw(w);
                if (sec >= 0.28 && win->modeSegTempInkPop.settled(0.002, 0.03)) {
                    win->modeSegTempInkPulse = 0.0;
                    win->modeSegTempInkPop.snap(1.0);
                    win->modeSegTempInkTickId = 0;
                    return G_SOURCE_REMOVE;
                }
                return G_SOURCE_CONTINUE;
            };
            this->modeSegTempInkTickId =
                    gtk_widget_add_tick_callback(this->modeSegmentArea, onPulseTick, this, nullptr);
        } else {
            this->modeSegTempInkPop.snap(1.0);
            gtk_widget_queue_draw(this->modeSegmentArea);
        }
        return;
    }
    if (this->modeSegTempInkTickId != 0) {
        gtk_widget_remove_tick_callback(this->modeSegmentArea, this->modeSegTempInkTickId);
        this->modeSegTempInkTickId = 0;
    }
    this->modeSegTempInkPulse = 0.0;
    this->modeSegTempInkPop.snap(1.0);
    if (this->modeSegTempInkGlow <= 0.01) {
        gtk_widget_queue_draw(this->modeSegmentArea);
        return;
    }
    if (isReduceMotionEnabled() || !isReaderMode()) {
        this->modeSegTempInkGlow = 0.0;
        gtk_widget_queue_draw(this->modeSegmentArea);
        return;
    }
    gtk_widget_queue_draw(this->modeSegmentArea);
    this->modeSegTempInkHoldTimerId = g_timeout_add(
            750,
            +[](gpointer p) -> gboolean {
                auto* self = static_cast<MainWindow*>(p);
                self->modeSegTempInkHoldTimerId = 0;
                if (!self->modeSegmentArea || self->miniInkStrokeActive) {
                    return G_SOURCE_REMOVE;
                }
                if (self->modeSegTempInkTickId != 0) {
                    gtk_widget_remove_tick_callback(self->modeSegmentArea, self->modeSegTempInkTickId);
                    self->modeSegTempInkTickId = 0;
                }
                self->modeSegTempInkGlowFrom = self->modeSegTempInkGlow;
                self->modeSegTempInkStartUs = g_get_monotonic_time();
                auto onGlowTick = +[](GtkWidget* w, GdkFrameClock*, gpointer sp) -> gboolean {
                    auto* win = static_cast<MainWindow*>(sp);
                    const double ms = static_cast<double>(g_get_monotonic_time() - win->modeSegTempInkStartUs) / 1000.0;
                    const double rawT = std::clamp(ms / 180.0, 0.0, 1.0);
                    win->modeSegTempInkGlow = win->modeSegTempInkGlowFrom * (1.0 - rawT);
                    gtk_widget_queue_draw(w);
                    if (rawT >= 1.0) {
                        win->modeSegTempInkGlow = 0.0;
                        win->modeSegTempInkTickId = 0;
                        return G_SOURCE_REMOVE;
                    }
                    return G_SOURCE_CONTINUE;
                };
                self->modeSegTempInkTickId =
                        gtk_widget_add_tick_callback(self->modeSegmentArea, onGlowTick, self, nullptr);
                return G_SOURCE_REMOVE;
            },
            this);
}

void MainWindow::stopTopPillSlideAnim() {
    if (this->topPillAnimTickId != 0) {
        if (this->topPillShelf && GTK_IS_WIDGET(this->topPillShelf) &&
            !gtk_widget_in_destruction(this->topPillShelf)) {
            gtk_widget_remove_tick_callback(this->topPillShelf, this->topPillAnimTickId);
        }
        this->topPillAnimTickId = 0;
    }
}

void MainWindow::startTopPillSlideAnim(bool show, bool immediate) {
    if (!this->topPillShelf || !this->canvasOverlayWidget) {
        return;
    }
    this->topPillTargetVisible = show;
    stopTopPillSlideAnim();

    const double targetOpacity = show ? 1.0 : 0.0;
    if (immediate) {
        this->topPillAnimOpacity = targetOpacity;
        this->topPillSlideOffsetPx = 0.0;
        this->lastAllocatedTopPillOffset = 0;
        if (gtk_widget_get_realized(this->topPillShelf)) {
            gtk_widget_set_opacity(this->topPillShelf, targetOpacity);
        }
        gtk_overlay_set_overlay_pass_through(this->canvasOverlayWidget, this->topPillShelf, !show);
        gtk_widget_set_visible(this->topPillShelf, show);
        gtk_widget_queue_allocate(GTK_WIDGET(this->canvasOverlayWidget));
        return;
    }

    const int dropStart = -StudioDpi::dp(9.0, this->window);
    if (show && !gtk_widget_get_visible(this->topPillShelf)) {
        this->topPillAnimOpacity = 0.0;
        this->topPillSlideOffsetPx = dropStart;
        this->lastAllocatedTopPillOffset = dropStart;
        gtk_widget_set_opacity(this->topPillShelf, 0.0);
        gtk_widget_show(this->topPillShelf);
        gtk_widget_queue_allocate(GTK_WIDGET(this->canvasOverlayWidget));
    }
    gtk_overlay_set_overlay_pass_through(this->canvasOverlayWidget, this->topPillShelf, !show);

    if (std::fabs(this->topPillAnimOpacity - targetOpacity) < 0.01 &&
        std::abs(this->lastAllocatedTopPillOffset) == 0) {
        this->topPillAnimOpacity = targetOpacity;
        this->topPillSlideOffsetPx = 0.0;
        this->lastAllocatedTopPillOffset = 0;
        gtk_widget_set_opacity(this->topPillShelf, targetOpacity);
        if (!show) {
            gtk_widget_hide(this->topPillShelf);
        }
        return;
    }

    this->topPillFromOpacity = this->topPillAnimOpacity;
    this->topPillTargetOpacity = targetOpacity;
    // Preserve interrupted vertical offset for smooth reversal on rapid Ctrl+R toggles
    this->topPillFromMargin = this->topPillSlideOffsetPx;
    // Reading -> Handwriting: 40ms stagger then Float drop-in; Handwriting -> Reading: crisp 125ms monotonic exit
    this->topPillAnimDelayMs = (show && this->topPillAnimOpacity < 0.05) ? 40.0 : 0.0;
    this->topPillAnimDurationMs = show ? 260.0 : 125.0;
    this->topPillAnimStartUs = g_get_monotonic_time();

    auto onPillTick = +[](GtkWidget* w, GdkFrameClock* clk, gpointer p) -> gboolean {
        auto* self = static_cast<MainWindow*>(p);
        const double elapsedMs =
                static_cast<double>(StudioSpring::frameTimeUs(clk) - self->topPillAnimStartUs) / 1000.0;
        if (elapsedMs < self->topPillAnimDelayMs) {
            return G_SOURCE_CONTINUE;
        }
        const double localMs = elapsedMs - self->topPillAnimDelayMs;
        const double sec = std::max(0.0, localMs / 1000.0);
        if (self->topPillTargetVisible) {
            const double opT = std::clamp(localMs / 110.0, 0.0, 1.0);
            const double opInv = 1.0 - opT;
            const double opEase = 1.0 - opInv * opInv * opInv;
            self->topPillAnimOpacity =
                    self->topPillFromOpacity + (self->topPillTargetOpacity - self->topPillFromOpacity) * opEase;
            const double drop = StudioSpring::sample(sec, StudioSpring::Float);
            self->topPillSlideOffsetPx = self->topPillFromMargin * (1.0 - drop);
        } else {
            const double rawT = std::clamp(localMs / self->topPillAnimDurationMs, 0.0, 1.0);
            const double ease = rawT * rawT * (3.0 - 2.0 * rawT);
            self->topPillAnimOpacity =
                    self->topPillFromOpacity + (self->topPillTargetOpacity - self->topPillFromOpacity) * ease;
            const double hideTarget = -static_cast<double>(StudioDpi::dp(5.0, self->window));
            self->topPillSlideOffsetPx = self->topPillFromMargin + (hideTarget - self->topPillFromMargin) * ease;
        }
        gtk_widget_set_opacity(w, std::clamp(self->topPillAnimOpacity, 0.0, 1.0));
        const int nextOff = static_cast<int>(std::lround(self->topPillSlideOffsetPx));
        if (self->canvasOverlayWidget && nextOff != self->lastAllocatedTopPillOffset) {
            self->lastAllocatedTopPillOffset = nextOff;
            gtk_widget_queue_allocate(GTK_WIDGET(self->canvasOverlayWidget));
        }
        if (localMs >= self->topPillAnimDurationMs) {
            self->topPillAnimOpacity = self->topPillTargetOpacity;
            self->topPillSlideOffsetPx = 0.0;
            self->lastAllocatedTopPillOffset = 0;
            gtk_widget_set_opacity(w, self->topPillTargetOpacity);
            if (self->canvasOverlayWidget) {
                gtk_widget_queue_allocate(GTK_WIDGET(self->canvasOverlayWidget));
            }
            self->topPillAnimTickId = 0;
            if (!self->topPillTargetVisible) {
                gtk_widget_hide(w);
                if (self->canvasOverlayWidget) {
                    gtk_overlay_set_overlay_pass_through(self->canvasOverlayWidget, w, TRUE);
                }
            }
            return G_SOURCE_REMOVE;
        }
        return G_SOURCE_CONTINUE;
    };
    this->topPillAnimTickId = gtk_widget_add_tick_callback(this->topPillShelf, onPillTick, this, nullptr);
}

gboolean MainWindow::onModeSegmentDraw(GtkWidget* widget, cairo_t* cr, gpointer userData) {
    auto* self = static_cast<MainWindow*>(userData);
    const double w = gtk_widget_get_allocated_width(widget);
    const double h = gtk_widget_get_allocated_height(widget);
    if (w < 20.0 || h < 16.0) {
        return FALSE;
    }
    const bool dark = self->darkMode;
    const double uiS = StudioDpi::getUiDpiScale(widget);
    const bool compactIconOnly = (self->modeSegTier >= 2) || (w < 92.0 * uiS);
    const double pad = 2.5 * uiS;
    const double thumbW = (w - pad * 2.0) * 0.5;
    const double thumbH = h - pad * 2.0;
    const double p = std::clamp(self->modeSegProgress, 0.0, 1.0);
    const double rawP = self->modeSegProgress;
    const double energy = self->isReduceMotionEnabled() ? 0.0 : std::tanh(std::abs(self->modeSegSpring.v) / 8.0);
    const double stretchW = thumbW * 0.065 * energy;
    const double drawThumbW = thumbW + stretchW;
    const double drawThumbH = thumbH * (1.0 - 0.02 * energy);
    const double rawThumbX = pad + rawP * thumbW;
    const double thumbX = StudioSpring::softClamp(rawThumbX, pad, pad + thumbW, 1.6 * uiS) - stretchW * 0.5;
    const double thumbY = pad + (thumbH - drawThumbH) * 0.5;

    // Track pill background (#CAD5E4 light / #263040 dark)
    roundedRectPathMode(cr, 0.0, 0.0, w, h, 9.5 * uiS);
    if (dark) {
        cairo_set_source_rgb(cr, 0x26 / 255.0, 0x30 / 255.0, 0x40 / 255.0);
    } else {
        cairo_set_source_rgb(cr, 0xCA / 255.0, 0xD5 / 255.0, 0xE4 / 255.0);
    }
    cairo_fill(cr);

    // Subtle elevation shadow under sliding white thumb
    roundedRectPathMode(cr, thumbX, thumbY + 0.8 * uiS, drawThumbW, drawThumbH, 7.4 * uiS);
    if (dark) {
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.30);
    } else {
        cairo_set_source_rgba(cr, 30.0 / 255.0, 54.0 / 255.0, 82.0 / 255.0, 0.12);
    }
    cairo_fill(cr);

    // Sliding active thumb (liquid Glide spring with soft-clamped overshoot)
    roundedRectPathMode(cr, thumbX, thumbY, drawThumbW, drawThumbH, 7.4 * uiS);
    if (dark) {
        cairo_set_source_rgb(cr, 0x3B / 255.0, 0x46 / 255.0, 0x5B / 255.0);
    } else {
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    }
    cairo_fill(cr);

    auto lerp = [](double a, double b, double t) { return a + (b - a) * t; };
    auto setMixedColor = [&](double activeWeight, bool hovered) {
        double r0, g0, b0, r1, g1, b1;
        if (dark) {
            r0 = (hovered ? 0xD8 : 0xA2) / 255.0;
            g0 = (hovered ? 0xE4 : 0xB1) / 255.0;
            b0 = (hovered ? 0xFA : 0xC8) / 255.0;
            r1 = 0x99 / 255.0;
            g1 = 0xBC / 255.0;
            b1 = 0xFF / 255.0;
        } else {
            r0 = (hovered ? 0x20 : 0x3F) / 255.0;
            g0 = (hovered ? 0x32 : 0x51) / 255.0;
            b0 = (hovered ? 0x4A : 0x6A) / 255.0;
            r1 = 0x29 / 255.0;
            g1 = 0x5F / 255.0;
            b1 = 0xCF / 255.0;
        }
        cairo_set_source_rgb(cr, lerp(r0, r1, activeWeight), lerp(g0, g1, activeWeight), lerp(b0, b1, activeWeight));
    };

    const bool isReadOnly = self->control && self->control->getSettings() &&
                            self->control->getSettings()->getReaderPenBehavior() == ReaderPenBehavior::ReadOnly;
    const double iconSz = 16.0 * uiS;
    const double gap = 5.2 * uiS;

    PangoLayout* layout = nullptr;
    PangoFontDescription* fontDesc = nullptr;
    if (!compactIconOnly) {
        layout = pango_cairo_create_layout(cr);
        fontDesc = pango_font_description_from_string("Segoe UI, Microsoft YaHei UI");
        pango_font_description_set_absolute_size(fontDesc, 12.6 * uiS * PANGO_SCALE);
        pango_font_description_set_weight(fontDesc, PANGO_WEIGHT_SEMIBOLD);
        pango_layout_set_font_description(layout, fontDesc);
    }

    auto drawHalf = [&](int side, const char* label, double activeWeight, double iconGlow) {
        const double segX = pad + side * thumbW;
        const double segMidX = segX + thumbW * 0.5;
        const double segMidY = h * 0.5;
        const bool hovered = (self->modeSegHoverSide == side);

        // Always reserve SEMIBOLD width so icon + text never jitter at slider midpoint
        double textW = 0.0;
        double textH = 0.0;
        if (layout) {
            pango_font_description_set_weight(fontDesc, PANGO_WEIGHT_SEMIBOLD);
            pango_layout_set_font_description(layout, fontDesc);
            pango_layout_set_text(layout, label, -1);
            int pw = 0;
            int ph = 0;
            pango_layout_get_pixel_size(layout, &pw, &ph);
            textW = static_cast<double>(pw);
            textH = static_cast<double>(ph);
            pango_font_description_set_weight(
                    fontDesc, (activeWeight > 0.5) ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_MEDIUM);
            pango_layout_set_font_description(layout, fontDesc);
        }

        const double totalW = compactIconOnly ? iconSz : (iconSz + gap + textW);
        const double startX = segMidX - totalW * 0.5;
        const double iconCx = startX + iconSz * 0.5;

        // Soft blue glow halo + one-shot expanding pulse behind pen icon during SmartInk stroke in Reading mode
        if (side == 1 && iconGlow > 0.01 && activeWeight < 0.5) {
            cairo_arc(cr, iconCx, segMidY, 9.0 * uiS, 0.0, 2.0 * M_PI);
            if (dark) {
                cairo_set_source_rgba(cr, 0x7A / 255.0, 0xA7 / 255.0, 1.0, 0.18 * iconGlow);
            } else {
                cairo_set_source_rgba(cr, 0x19 / 255.0, 0x56 / 255.0, 0xC3 / 255.0, 0.13 * iconGlow);
            }
            cairo_fill(cr);
            if (self->modeSegTempInkPulse > 0.01) {
                const double pt = 1.0 - self->modeSegTempInkPulse;
                cairo_arc(cr, iconCx, segMidY, (9.0 + pt * 5.2) * uiS, 0.0, 2.0 * M_PI);
                cairo_set_source_rgba(cr, dark ? 0x7A / 255.0 : 0x29 / 255.0,
                                      dark ? 0xA7 / 255.0 : 0x5F / 255.0,
                                      dark ? 1.0 : 0xCF / 255.0, 0.36 * self->modeSegTempInkPulse);
                cairo_set_line_width(cr, 1.4 * uiS);
                cairo_stroke(cr);
            }
        }

        const double effectiveIconWeight = std::max(activeWeight, (side == 1) ? iconGlow : 0.0);
        setMixedColor(effectiveIconWeight, hovered);
        if (side == 0) {
            drawOpenBookGlyph(cr, iconCx, segMidY, iconSz);
            // Clear lock badge on top-right corner of book icon when ReadOnly lock is enabled
            if (isReadOnly) {
                const double lx = iconCx + 4.8 * uiS;
                const double ly = segMidY - 3.8 * uiS;
                // Halo cutout matching thumb/track background under left side
                cairo_set_line_width(cr, 2.0 * uiS);
                const double bgR = dark ? lerp(0x26 / 255.0, 0x3B / 255.0, activeWeight)
                                        : lerp(0xCA / 255.0, 1.0, activeWeight);
                const double bgG = dark ? lerp(0x30 / 255.0, 0x46 / 255.0, activeWeight)
                                        : lerp(0xD5 / 255.0, 1.0, activeWeight);
                const double bgB = dark ? lerp(0x40 / 255.0, 0x5B / 255.0, activeWeight)
                                        : lerp(0xE4 / 255.0, 1.0, activeWeight);
                cairo_set_source_rgb(cr, bgR, bgG, bgB);
                roundedRectPathMode(cr, lx - 3.2 * uiS, ly - 1.5 * uiS, 6.4 * uiS, 5.0 * uiS, 1.2 * uiS);
                cairo_fill_preserve(cr);
                cairo_stroke(cr);
                cairo_arc(cr, lx, ly - 1.5 * uiS, 1.9 * uiS, M_PI, 2.0 * M_PI);
                cairo_stroke(cr);

                // High-contrast accent lock glyph (amber-orange on light, bright gold on dark) so it pops cleanly
                if (dark) {
                    cairo_set_source_rgb(cr, 0xF5 / 255.0, 0xB9 / 255.0, 0x42 / 255.0);
                } else {
                    cairo_set_source_rgb(cr, 0xD9 / 255.0, 0x6B / 255.0, 0x00 / 255.0);
                }
                roundedRectPathMode(cr, lx - 3.0 * uiS, ly - 1.4 * uiS, 6.0 * uiS, 4.7 * uiS, 1.1 * uiS);
                cairo_fill(cr);
                cairo_set_line_width(cr, 1.25 * uiS);
                cairo_arc(cr, lx, ly - 1.4 * uiS, 1.75 * uiS, M_PI, 2.0 * M_PI);
                cairo_stroke(cr);
            }
        } else {
            const bool popActive = (self->workspaceMode == WorkspaceMode::Reading) &&
                                   std::abs(self->modeSegTempInkPop.x - 1.0) > 0.002;
            if (popActive) {
                const double sc = std::clamp(self->modeSegTempInkPop.x, 0.88, 1.20);
                const double tilt = std::clamp((self->modeSegTempInkPop.x - 1.0) * -0.95, -0.16, 0.12);
                cairo_save(cr);
                cairo_translate(cr, iconCx, segMidY);
                cairo_rotate(cr, tilt);
                cairo_scale(cr, sc, sc);
                cairo_translate(cr, -iconCx, -segMidY);
                drawTiltedPenGlyph(cr, iconCx, segMidY, iconSz);
                cairo_restore(cr);
            } else {
                drawTiltedPenGlyph(cr, iconCx, segMidY, iconSz);
            }
        }

        if (layout) {
            setMixedColor(activeWeight, hovered);
            cairo_move_to(cr, startX + iconSz + gap, segMidY - textH * 0.5 - 0.5);
            pango_cairo_show_layout(cr, layout);
        }
    };

    drawHalf(0, "阅读", 1.0 - p, 0.0);
    drawHalf(1, "手写", p, (self->workspaceMode == WorkspaceMode::Reading) ? self->modeSegTempInkGlow : 0.0);

    if (fontDesc) {
        pango_font_description_free(fontDesc);
    }
    if (layout) {
        g_object_unref(layout);
    }
    return FALSE;
}

void MainWindow::setWorkspaceMode(WorkspaceMode mode, bool fromStylusAutoWake, bool silentToast, bool persistForFile) {
    (void)fromStylusAutoWake;
    releaseSpacePan();
    const bool enabled = (mode == WorkspaceMode::Reading);
    const bool immediate = silentToast || isReduceMotionEnabled() || !this->window || !gtk_widget_get_mapped(this->window);
    const bool unchanged = (this->workspaceMode == mode);
    this->workspaceMode = mode;
    this->currentInputIntent = InputIntent::Idle;

    if (persistForFile && this->control && this->control->getDocument()) {
        Document* doc = this->control->getDocument();
        doc->lock_shared();
        const fs::path effPath = !doc->getFilepath().empty() ? doc->getFilepath() : doc->getPdfFilepath();
        doc->unlock_shared();
        if (!effPath.empty()) {
            const auto u8 = effPath.u8string();
            AcademicTranslate::LocalAcademicStore::instance().saveFileWorkspaceMode(
                    std::string(char_cast(u8)), static_cast<int>(mode));
        }
    }

    startModeSegSliderAnim(enabled ? 0.0 : 1.0, immediate);
    if (unchanged) {
        if (!enabled) {
            hideMiniInkBar(true);
            setModeSegTempInkActive(false);
        }
        updateTopPillVisibility();
        updateFloatingExitFocusVisibility();
        updateSearchCardOffset();
        return;
    }

    // 0 ms immediate tool switch so writing/selecting never waits for animations
    if (this->translatePopover) {
        this->translatePopover->hideIfUnpinned();
    }
    if (this->searchBarRevealer && gtk_revealer_get_reveal_child(GTK_REVEALER(this->searchBarRevealer)) &&
        this->control && this->control->getSearchBar()) {
        GtkWidget* entry = get("searchTextField");
        const char* txt = entry ? gtk_entry_get_text(GTK_ENTRY(entry)) : nullptr;
        if (!txt || *txt == '\0') {
            this->control->getSearchBar()->showSearchBar(false);
        }
    }
    ToolHandler* th = this->control ? this->control->getToolHandler() : nullptr;
    if (enabled) {
        if (th) {
            this->toolBeforeReaderMode = static_cast<int>(th->getToolbarToolType());
            this->penDrawingTypeBeforeReader = static_cast<int>(th->getTool(TOOL_PEN).getDrawingType());
            this->hlDrawingTypeBeforeReader = static_cast<int>(th->getTool(TOOL_HIGHLIGHTER).getDrawingType());
            th->selectTool(TOOL_SELECT_PDF_TEXT_LINEAR);
            th->fireToolChanged();
        }
        if (this->drawModeBadgeBtn) {
            gtk_widget_hide(this->drawModeBadgeBtn);
        }
        startTopPillSlideAnim(false, immediate);
        if (this->floatingHud) {
            if (immediate) {
                this->floatingHud->notifyActivity();
            } else {
                this->floatingHud->transitionForWorkspaceMode(true);
            }
        }
        updateFloatingExitFocusVisibility();
        updateSearchCardOffset();
    } else {
        hideMiniInkBar(true);
        setModeSegTempInkActive(false);
        if (this->focusMode && this->pillExitFocusRevealer) {
            gtk_revealer_set_reveal_child(GTK_REVEALER(this->pillExitFocusRevealer), TRUE);
        }
        if (this->pdfFloatingToolBox) {
            this->pdfFloatingToolBox->userCancelSelection();
        }
        if (th) {
            ToolType restore = static_cast<ToolType>(this->toolBeforeReaderMode);
            if (restore != TOOL_ERASER && !ToolHandler::isHandwritingOrDrawingTool(restore) &&
                restore != TOOL_SELECT_RECT && restore != TOOL_SELECT_REGION &&
                restore != TOOL_SELECT_MULTILAYER_RECT && restore != TOOL_SELECT_MULTILAYER_REGION &&
                restore != TOOL_SELECT_OBJECT && restore != TOOL_TEXT && restore != TOOL_IMAGE &&
                restore != TOOL_LATEX && restore != TOOL_HAND) {
                restore = th->getLastWritingToolType();
            }
            th->selectTool(restore);
            th->getTool(TOOL_PEN).setDrawingType(static_cast<DrawingType>(this->penDrawingTypeBeforeReader));
            th->getTool(TOOL_HIGHLIGHTER).setDrawingType(static_cast<DrawingType>(this->hlDrawingTypeBeforeReader));
            th->fireToolChanged();
        }
        startTopPillSlideAnim(isTopPillVisible(), immediate);
        if (this->floatingHud) {
            if (!immediate) {
                this->floatingHud->transitionForWorkspaceMode(false);
            }
        }
        updateFloatingExitFocusVisibility();
        updateSearchCardOffset();
        syncToolbarForToolState(true);
    }
}

void MainWindow::setDPI() const {
    if (auto dpi = this->getControl()->getSettings()->getDisplayDpi(); dpi == -1) {
        const double effDpi = StudioDpi::getMonitorEffectiveDpi(this->window);
        this->getControl()->getZoomControl()->setZoom100Value(effDpi / Util::DPI_NORMALIZATION_FACTOR);
    } else {
        this->getControl()->getZoomControl()->setZoom100Value(dpi / Util::DPI_NORMALIZATION_FACTOR);
    }
}
