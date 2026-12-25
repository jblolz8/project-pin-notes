#include "ui/BorderlessChrome.hpp"

#include <cstdint>
#include <limits>

namespace pin_notes::ui {

LRESULT chrome_hit_zone_to_win32(core::ChromeHitZone zone) noexcept {
    switch (zone) {
        case core::ChromeHitZone::None:
            return HTNOWHERE;
        case core::ChromeHitZone::Client:
            return HTCLIENT;
        case core::ChromeHitZone::Caption:
            return HTCAPTION;
        case core::ChromeHitZone::Left:
            return HTLEFT;
        case core::ChromeHitZone::Right:
            return HTRIGHT;
        case core::ChromeHitZone::Top:
            return HTTOP;
        case core::ChromeHitZone::Bottom:
            return HTBOTTOM;
        case core::ChromeHitZone::TopLeft:
            return HTTOPLEFT;
        case core::ChromeHitZone::TopRight:
            return HTTOPRIGHT;
        case core::ChromeHitZone::BottomLeft:
            return HTBOTTOMLEFT;
        case core::ChromeHitZone::BottomRight:
            return HTBOTTOMRIGHT;
    }
    return HTNOWHERE;
}

LRESULT handle_nc_calc_size(HWND hwnd, WPARAM wparam, LPARAM lparam) noexcept {
    if (wparam == TRUE && lparam != 0 && hwnd != nullptr && ::IsWindow(hwnd) != FALSE) {
        if (::IsZoomed(hwnd) != FALSE) {
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
            HMONITOR mon = ::MonitorFromRect(&params->rgrc[0], MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (mon != nullptr && ::GetMonitorInfoW(mon, &mi) != FALSE) {
                params->rgrc[0] = mi.rcWork;
            }
        }
        return static_cast<LRESULT>(WVR_REDRAW);
    }
    return 0;
}

LRESULT handle_nc_hit_test(HWND hwnd,
                           LPARAM lparam,
                           const core::ChromeHitConfig& config,
                           std::span<const core::RectPx> interactive_caption_rects) noexcept {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return HTNOWHERE;
    }

    // Signed 16-bit extraction preserves negative coordinates on secondary monitors.
    const int screen_x = static_cast<int>(static_cast<short>(LOWORD(lparam)));
    const int screen_y = static_cast<int>(static_cast<short>(HIWORD(lparam)));

    core::SizePx win_size{};
    core::PointPx local_pt{};

    // When maximized with WS_THICKFRAME, outer GetWindowRect overhangs the work area by the
    // invisible frame border while interactive_caption_rects are client-relative; align to client.
    if (config.maximized && ::IsZoomed(hwnd) != FALSE) {
        RECT cr{};
        POINT pt{screen_x, screen_y};
        if (::GetClientRect(hwnd, &cr) == FALSE || ::ScreenToClient(hwnd, &pt) == FALSE) {
            return HTNOWHERE;
        }
        win_size = core::SizePx{
            static_cast<int>(cr.right - cr.left),
            static_cast<int>(cr.bottom - cr.top),
        };
        local_pt = core::PointPx{
            static_cast<int>(pt.x),
            static_cast<int>(pt.y),
        };
    } else {
        RECT wr{};
        if (::GetWindowRect(hwnd, &wr) == FALSE) {
            return HTNOWHERE;
        }
        win_size = core::SizePx{
            static_cast<int>(wr.right - wr.left),
            static_cast<int>(wr.bottom - wr.top),
        };
        local_pt = core::PointPx{
            screen_x - static_cast<int>(wr.left),
            screen_y - static_cast<int>(wr.top),
        };
    }

    const core::ChromeHitZone zone =
        core::hit_test_chrome(win_size, local_pt, config, interactive_caption_rects);
    return chrome_hit_zone_to_win32(zone);
}

void handle_dpi_changed(HWND hwnd, LPARAM lparam) noexcept {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE || lparam == 0) {
        return;
    }

    const auto* suggested = reinterpret_cast<const RECT*>(lparam);
    const std::int64_t width =
        static_cast<std::int64_t>(suggested->right) - static_cast<std::int64_t>(suggested->left);
    const std::int64_t height =
        static_cast<std::int64_t>(suggested->bottom) - static_cast<std::int64_t>(suggested->top);
    if (width <= 0 || height <= 0 ||
        width > static_cast<std::int64_t>(std::numeric_limits<int>::max()) ||
        height > static_cast<std::int64_t>(std::numeric_limits<int>::max())) {
        return;
    }

    ::SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                   static_cast<int>(width), static_cast<int>(height),
                   SWP_NOZORDER | SWP_NOACTIVATE);
}

core::WindowBounds capture_normal_window_bounds(HWND hwnd) noexcept {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return core::WindowBounds{};
    }

    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    if (::GetWindowPlacement(hwnd, &wp) == FALSE) {
        return core::WindowBounds{};
    }

    RECT normal_rc = wp.rcNormalPosition;
    if ((::GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) == 0) {
        // GetWindowPlacement returns workspace coordinates for non-WS_EX_TOOLWINDOW
        // top-level windows, whereas CreateWindowExW expects screen coordinates.
        HMONITOR mon = ::MonitorFromRect(&normal_rc, MONITOR_DEFAULTTONEAREST);
        if (mon == nullptr) {
            mon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        }
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon != nullptr && ::GetMonitorInfoW(mon, &mi) != FALSE) {
            const LONG dx = mi.rcWork.left - mi.rcMonitor.left;
            const LONG dy = mi.rcWork.top - mi.rcMonitor.top;
            normal_rc.left += dx;
            normal_rc.right += dx;
            normal_rc.top += dy;
            normal_rc.bottom += dy;
        }
    }

    return core::WindowBounds{
        static_cast<int>(normal_rc.left),
        static_cast<int>(normal_rc.top),
        static_cast<int>(normal_rc.right - normal_rc.left),
        static_cast<int>(normal_rc.bottom - normal_rc.top),
    };
}

float get_window_dpi_scale(HWND hwnd) noexcept {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return 1.0f;
    }

    const UINT dpi = ::GetDpiForWindow(hwnd);
    if (dpi == 0) {
        return 1.0f;
    }
    return static_cast<float>(dpi) / 96.0f;
}

}  // namespace pin_notes::ui
