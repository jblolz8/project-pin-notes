#include "TestFramework.hpp"
#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "ui/BorderlessChrome.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <span>

namespace {

using pin_notes::core::ChromeHitConfig;
using pin_notes::core::PointPx;
using pin_notes::core::RectPx;
using pin_notes::core::SizePx;
using pin_notes::core::WindowBounds;
using pin_notes::ui::capture_normal_window_bounds;
using pin_notes::ui::chrome_hit_zone_to_win32;
using pin_notes::ui::get_window_dpi_scale;
using pin_notes::ui::handle_dpi_changed;
using pin_notes::ui::handle_nc_calc_size;
using pin_notes::ui::handle_nc_hit_test;

constexpr wchar_t kWindowClassName[] = L"PinNotesSlice22ChromeTestClass";

bool ensure_window_class_registered() noexcept {
    static const bool registered = []() noexcept {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &::DefWindowProcW;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = kWindowClassName;
        if (::RegisterClassExW(&wc) != 0) {
            return true;
        }
        return ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }();
    return registered;
}

class ScopedHiddenWindow {
public:
    ScopedHiddenWindow(int x, int y, int width, int height, DWORD style = WS_POPUP) noexcept {
        if (!ensure_window_class_registered()) {
            return;
        }
        hwnd_ = ::CreateWindowExW(
            0,
            kWindowClassName,
            L"",
            style & ~static_cast<DWORD>(WS_VISIBLE),
            x,
            y,
            width,
            height,
            nullptr,
            nullptr,
            ::GetModuleHandleW(nullptr),
            nullptr);
    }

    ~ScopedHiddenWindow() {
        destroy();
    }

    ScopedHiddenWindow(const ScopedHiddenWindow&) = delete;
    ScopedHiddenWindow& operator=(const ScopedHiddenWindow&) = delete;
    ScopedHiddenWindow(ScopedHiddenWindow&&) = delete;
    ScopedHiddenWindow& operator=(ScopedHiddenWindow&&) = delete;

    HWND hwnd() const noexcept {
        return hwnd_;
    }

    void destroy() noexcept {
        if (hwnd_ != nullptr) {
            ::DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
    }

private:
    HWND hwnd_ = nullptr;
};

LPARAM pack_screen_point(int x, int y) noexcept {
    const auto lx = static_cast<std::uint16_t>(static_cast<std::int16_t>(x));
    const auto ly = static_cast<std::uint16_t>(static_cast<std::int16_t>(y));
    const std::uint32_t packed =
        static_cast<std::uint32_t>(lx) | (static_cast<std::uint32_t>(ly) << 16U);
    return static_cast<LPARAM>(static_cast<std::uintptr_t>(packed));
}

bool rects_equal(const RECT& a, const RECT& b) noexcept {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

int scale_dip_clamped(int dip, float dpi_scale, int clamp_max) noexcept {
    const long scaled = std::lround(static_cast<double>(dip) * static_cast<double>(dpi_scale));
    return static_cast<int>(std::clamp(scaled, 1L, static_cast<long>(clamp_max)));
}

constexpr wchar_t kNcCalcSpyClassName[] = L"PinNotesSlice22ChromeNcCalcSpyClass";

struct NcCalcSpyState {
    int calc_true_calls = 0;
    int wvr_redraw_count = 0;
    int non_wvr_count = 0;
    LRESULT last_ret = 0;
    RECT last_out_rgrc0{};
    bool last_rgrc1_preserved = true;
    bool last_rgrc2_preserved = true;

    void reset() noexcept {
        *this = NcCalcSpyState{};
    }
};

LRESULT CALLBACK nc_calc_spy_wnd_proc(HWND hwnd,
                                      UINT msg,
                                      WPARAM wparam,
                                      LPARAM lparam) noexcept {
    if (msg == WM_NCCALCSIZE) {
        auto* state = reinterpret_cast<NcCalcSpyState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (wparam == TRUE && lparam != 0) {
            const auto* params = reinterpret_cast<const NCCALCSIZE_PARAMS*>(lparam);
            const RECT saved_rgrc1 = params->rgrc[1];
            const RECT saved_rgrc2 = params->rgrc[2];
            const LRESULT ret = handle_nc_calc_size(hwnd, wparam, lparam);
            if (state != nullptr) {
                ++state->calc_true_calls;
                if (ret == static_cast<LRESULT>(WVR_REDRAW)) {
                    ++state->wvr_redraw_count;
                } else {
                    ++state->non_wvr_count;
                }
                state->last_ret = ret;
                state->last_out_rgrc0 = params->rgrc[0];
                state->last_rgrc1_preserved = rects_equal(params->rgrc[1], saved_rgrc1);
                state->last_rgrc2_preserved = rects_equal(params->rgrc[2], saved_rgrc2);
            }
            return ret;
        }
        if (wparam == FALSE) {
            return handle_nc_calc_size(hwnd, wparam, lparam);
        }
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

bool ensure_nc_calc_spy_class_registered() noexcept {
    static const bool registered = []() noexcept {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &nc_calc_spy_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = kNcCalcSpyClassName;
        if (::RegisterClassExW(&wc) != 0) {
            return true;
        }
        return ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }();
    return registered;
}

class ScopedNcCalcSpyWindow {
public:
    ScopedNcCalcSpyWindow(int x, int y, int width, int height, DWORD style = WS_POPUP) noexcept {
        if (!ensure_nc_calc_spy_class_registered()) {
            return;
        }
        hwnd_ = ::CreateWindowExW(
            0,
            kNcCalcSpyClassName,
            L"",
            style & ~static_cast<DWORD>(WS_VISIBLE),
            x,
            y,
            width,
            height,
            nullptr,
            nullptr,
            ::GetModuleHandleW(nullptr),
            nullptr);
        if (hwnd_ != nullptr) {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state_));
        }
    }

    ~ScopedNcCalcSpyWindow() {
        destroy();
    }

    ScopedNcCalcSpyWindow(const ScopedNcCalcSpyWindow&) = delete;
    ScopedNcCalcSpyWindow& operator=(const ScopedNcCalcSpyWindow&) = delete;
    ScopedNcCalcSpyWindow(ScopedNcCalcSpyWindow&&) = delete;
    ScopedNcCalcSpyWindow& operator=(ScopedNcCalcSpyWindow&&) = delete;

    HWND hwnd() const noexcept {
        return hwnd_;
    }

    NcCalcSpyState& spy() noexcept {
        return state_;
    }

    const NcCalcSpyState& spy() const noexcept {
        return state_;
    }

    void destroy() noexcept {
        if (hwnd_ != nullptr) {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            ::DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
    }

private:
    NcCalcSpyState state_{};
    HWND hwnd_ = nullptr;
};

}  // namespace

TEST(BorderlessChrome,
     MaximizedHiddenWindow_ClampsNcCalcSizeToWorkAreaCapturesNormalBoundsAndDestroyedHwndSafe) {
    // Arrange: hidden popup window with distinct rcNormalPosition and WS_MAXIMIZE style bit.
    ScopedHiddenWindow win{20, 20, 800, 600};
    REQUIRE(win.hwnd() != nullptr);

    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    REQUIRE(::GetWindowPlacement(win.hwnd(), &wp) != FALSE);
    wp.flags = 0;
    wp.showCmd = SW_HIDE;
    wp.rcNormalPosition = RECT{140L, 130L, 640L, 470L};
    REQUIRE(::SetWindowPlacement(win.hwnd(), &wp) != FALSE);

    const LONG_PTR style = ::GetWindowLongPtrW(win.hwnd(), GWL_STYLE);
    ::SetWindowLongPtrW(win.hwnd(), GWL_STYLE, style | WS_MAXIMIZE);

    RECT wr{};
    REQUIRE(::GetWindowRect(win.hwnd(), &wr) != FALSE);
    WINDOWPLACEMENT wp_actual{};
    wp_actual.length = sizeof(wp_actual);
    REQUIRE(::GetWindowPlacement(win.hwnd(), &wp_actual) != FALSE);

    if (rects_equal(wr, wp_actual.rcNormalPosition)) {
        // Move window rect while WS_MAXIMIZE stays set so rcNormalPosition remains distinct.
        REQUIRE(::SetWindowPos(win.hwnd(), nullptr, 20, 20, 800, 600,
                               SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
        REQUIRE(::GetWindowRect(win.hwnd(), &wr) != FALSE);
        wp_actual = WINDOWPLACEMENT{};
        wp_actual.length = sizeof(wp_actual);
        REQUIRE(::GetWindowPlacement(win.hwnd(), &wp_actual) != FALSE);
    }

    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);
    REQUIRE(::IsZoomed(win.hwnd()) != FALSE);
    REQUIRE(!rects_equal(wr, wp_actual.rcNormalPosition));

    HMONITOR mon = ::MonitorFromWindow(win.hwnd(), MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    REQUIRE(mon != nullptr);
    REQUIRE(::GetMonitorInfoW(mon, &mi) != FALSE);

    // Act & Assert: WM_NCCALCSIZE with wparam == TRUE clamps rgrc[0] to monitor work area.
    NCCALCSIZE_PARAMS params{};
    params.rgrc[0] = RECT{
        mi.rcMonitor.left - 8L,
        mi.rcMonitor.top - 8L,
        mi.rcMonitor.right + 8L,
        mi.rcMonitor.bottom + 8L,
    };
    const LRESULT calc_ret =
        handle_nc_calc_size(win.hwnd(), TRUE, reinterpret_cast<LPARAM>(&params));
    CHECK_EQ(calc_ret, static_cast<LRESULT>(WVR_REDRAW));
    CHECK_EQ(params.rgrc[0].left, mi.rcWork.left);
    CHECK_EQ(params.rgrc[0].top, mi.rcWork.top);
    CHECK_EQ(params.rgrc[0].right, mi.rcWork.right);
    CHECK_EQ(params.rgrc[0].bottom, mi.rcWork.bottom);

    // Act & Assert: WM_NCCALCSIZE with wparam == FALSE leaves the RECT untouched.
    RECT untouched_rect{-1L, -2L, 300L, 400L};
    const LRESULT false_ret =
        handle_nc_calc_size(win.hwnd(), FALSE, reinterpret_cast<LPARAM>(&untouched_rect));
    CHECK_EQ(false_ret, static_cast<LRESULT>(0));
    CHECK_EQ(untouched_rect.left, -1L);
    CHECK_EQ(untouched_rect.top, -2L);
    CHECK_EQ(untouched_rect.right, 300L);
    CHECK_EQ(untouched_rect.bottom, 400L);

    // Act & Assert: normal bounds come strictly from GetWindowPlacement::rcNormalPosition.
    const WindowBounds captured = capture_normal_window_bounds(win.hwnd());
    CHECK_EQ(captured.x, static_cast<int>(wp_actual.rcNormalPosition.left));
    CHECK_EQ(captured.y, static_cast<int>(wp_actual.rcNormalPosition.top));
    CHECK_EQ(captured.width,
             static_cast<int>(wp_actual.rcNormalPosition.right - wp_actual.rcNormalPosition.left));
    CHECK_EQ(captured.height,
             static_cast<int>(wp_actual.rcNormalPosition.bottom - wp_actual.rcNormalPosition.top));
    const WindowBounds window_rect_bounds{
        static_cast<int>(wr.left),
        static_cast<int>(wr.top),
        static_cast<int>(wr.right - wr.left),
        static_cast<int>(wr.bottom - wr.top),
    };
    CHECK(captured != window_rect_bounds);
    CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);

    // Act & Assert: destroyed HWND safety across chrome helpers.
    ScopedHiddenWindow temp{100, 100, 320, 240};
    REQUIRE(temp.hwnd() != nullptr);
    const HWND dead = temp.hwnd();
    temp.destroy();
    REQUIRE(::IsWindow(dead) == FALSE);

    CHECK_EQ(handle_nc_hit_test(dead, pack_screen_point(120, 120), ChromeHitConfig{}),
             static_cast<LRESULT>(HTNOWHERE));

    NCCALCSIZE_PARAMS dead_params{};
    dead_params.rgrc[0] = RECT{11L, 22L, 333L, 444L};
    CHECK_EQ(handle_nc_calc_size(dead, TRUE, reinterpret_cast<LPARAM>(&dead_params)),
             static_cast<LRESULT>(0));
    CHECK_EQ(dead_params.rgrc[0].left, 11L);
    CHECK_EQ(dead_params.rgrc[0].top, 22L);
    CHECK_EQ(dead_params.rgrc[0].right, 333L);
    CHECK_EQ(dead_params.rgrc[0].bottom, 444L);

    const WindowBounds dead_bounds = capture_normal_window_bounds(dead);
    const WindowBounds default_bounds{};
    CHECK_EQ(dead_bounds.x, default_bounds.x);
    CHECK_EQ(dead_bounds.y, default_bounds.y);
    CHECK_EQ(dead_bounds.width, default_bounds.width);
    CHECK_EQ(dead_bounds.height, default_bounds.height);
    CHECK_EQ(get_window_dpi_scale(dead), 1.0f);
}

TEST(BorderlessChrome, HandleDpiChanged_InvertedRectsAndDestroyedHwnd_NoOp) {
    // Arrange
    ScopedHiddenWindow win{160, 140, 520, 380};
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);

    RECT before{};
    REQUIRE(::GetWindowRect(win.hwnd(), &before) != FALSE);

    const std::array<RECT, 3> inverted_rects = {{
        RECT{500L, 400L, 200L, 100L},  // inverted both
        RECT{200L, 100L, 500L, 50L},   // inverted height only
        RECT{500L, 100L, 200L, 400L},  // inverted width only
    }};

    // Act & Assert: inverted suggested rects must leave window rect untouched.
    for (const RECT& bad_rect : inverted_rects) {
        handle_dpi_changed(win.hwnd(), reinterpret_cast<LPARAM>(&bad_rect));

        RECT after{};
        REQUIRE(::GetWindowRect(win.hwnd(), &after) != FALSE);
        CHECK_EQ(after.left, before.left);
        CHECK_EQ(after.top, before.top);
        CHECK_EQ(after.right, before.right);
        CHECK_EQ(after.bottom, before.bottom);
        CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);
    }

    // Act & Assert: destroyed HWND must be a safe no-op.
    ScopedHiddenWindow temp{100, 100, 320, 240};
    REQUIRE(temp.hwnd() != nullptr);
    const HWND dead_hwnd = temp.hwnd();
    temp.destroy();
    REQUIRE(::IsWindow(dead_hwnd) == FALSE);

    const RECT valid_rect{180L, 160L, 700L, 540L};
    handle_dpi_changed(dead_hwnd, reinterpret_cast<LPARAM>(&valid_rect));
    CHECK_EQ(::IsWindow(dead_hwnd), FALSE);
}

TEST(BorderlessChrome, HandleDpiChanged_ZeroAreaAndSignedOverflowRects_NoOp) {
    // Arrange
    ScopedHiddenWindow win{160, 140, 520, 380};
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);

    RECT before{};
    REQUIRE(::GetWindowRect(win.hwnd(), &before) != FALSE);

    const std::array<RECT, 6> degenerate_rects = {{
        RECT{300L, 250L, 300L, 250L},                        // 0x0 zero-area
        RECT{300L, 250L, 300L, 450L},                        // 0x200 zero-width
        RECT{300L, 250L, 600L, 250L},                        // 300x0 zero-height
        RECT{2000000000L, 100L, -2000000000L, 400L},         // signed 32-bit width overflow
        RECT{100L, 2000000000L, 400L, -2000000000L},         // signed 32-bit height overflow
        RECT{std::numeric_limits<LONG>::min(), 0L, 100L, 100L},  // width > INT_MAX overflow
    }};

    // Act & Assert: every degenerate/overflowing rect must be rejected without moving the window.
    for (const RECT& bad_rect : degenerate_rects) {
        handle_dpi_changed(win.hwnd(), reinterpret_cast<LPARAM>(&bad_rect));

        RECT after{};
        REQUIRE(::GetWindowRect(win.hwnd(), &after) != FALSE);
        CHECK_EQ(after.left, before.left);
        CHECK_EQ(after.top, before.top);
        CHECK_EQ(after.right, before.right);
        CHECK_EQ(after.bottom, before.bottom);
        CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);
    }
}

TEST(BorderlessChrome, OriginStraddlingMultiDpiHitTestSweepAndSigned16BitExtremes) {
    // Arrange: straddle all four quadrants around (0, 0).
    ScopedHiddenWindow win{-160, -120, 320, 240};
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::SetWindowPos(win.hwnd(), nullptr, -160, -120, 320, 240,
                           SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);

    RECT wr{};
    REQUIRE(::GetWindowRect(win.hwnd(), &wr) != FALSE);
    REQUIRE(wr.left == -160L && wr.top == -120L && wr.right == 160L && wr.bottom == 120L);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);

    const SizePx win_size{320, 240};
    const ChromeHitConfig base_cfg{6, 32, 1.0f, false};

    // Act & Assert: direct exclusive out-of-bounds checks.
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(-161, -120), base_cfg),
             static_cast<LRESULT>(HTNOWHERE));
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(-160, -121), base_cfg),
             static_cast<LRESULT>(HTNOWHERE));
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(160, -120), base_cfg),
             static_cast<LRESULT>(HTNOWHERE));
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(-160, 120), base_cfg),
             static_cast<LRESULT>(HTNOWHERE));
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(160, 120), base_cfg),
             static_cast<LRESULT>(HTNOWHERE));

    // Act & Assert: exact inclusive corner checks.
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(-160, -120), base_cfg),
             static_cast<LRESULT>(HTTOPLEFT));
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(159, -120), base_cfg),
             static_cast<LRESULT>(HTTOPRIGHT));
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(-160, 119), base_cfg),
             static_cast<LRESULT>(HTBOTTOMLEFT));
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(159, 119), base_cfg),
             static_cast<LRESULT>(HTBOTTOMRIGHT));

    // Act & Assert: (0, 0) sign-wrap seam checks.
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(-1, -1), base_cfg),
             static_cast<LRESULT>(HTCLIENT));
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(0, -1), base_cfg),
             static_cast<LRESULT>(HTCLIENT));
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(-1, -120), base_cfg),
             static_cast<LRESULT>(HTTOP));
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(0, -120), base_cfg),
             static_cast<LRESULT>(HTTOP));
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(-1, -100), base_cfg),
             static_cast<LRESULT>(HTCAPTION));
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(0, -100), base_cfg),
             static_cast<LRESULT>(HTCAPTION));

    // Full oracle sweep across all 8 Windows DPI scales and maximized states with 2 caption buttons.
    const std::array<float, 8> dpi_scales = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.25f, 2.5f, 3.0f};
    const std::array<RectPx, 2> buttons = {{
        RectPx{148, 4, 24, 24},  // spans screen_x = 0 (wr.left = -160)
        RectPx{286, 4, 28, 24},  // near wr.right
    }};
    const std::span<const RectPx> button_span{buttons};

    const int left = static_cast<int>(wr.left);
    const int top = static_cast<int>(wr.top);
    const int right = static_cast<int>(wr.right);
    const int bottom = static_cast<int>(wr.bottom);

    constexpr int kShortMin = static_cast<int>(std::numeric_limits<short>::min());
    constexpr int kShortMax = static_cast<int>(std::numeric_limits<short>::max());
    const std::array<PointPx, 4> extremes = {{
        PointPx{kShortMin, kShortMin},
        PointPx{kShortMin, kShortMax},
        PointPx{kShortMax, kShortMin},
        PointPx{kShortMax, kShortMax},
    }};

    const std::array<int, 4> seam_sx = {-2, -1, 0, 1};
    const std::array<int, 7> seam_sy = {-120, -100, -2, -1, 0, 1, 119};
    const std::array<int, 12> caption_seam_sx = {
        -160, -159, -12, -1, 0, 11, 12, 125, 126, 153, 154, 159};

    int mismatches = 0;
    constexpr int kMaxReportedMismatches = 16;

    for (const float dpi_scale : dpi_scales) {
        const int border_px = scale_dip_clamped(6, dpi_scale, win_size.width);
        const int caption_px = scale_dip_clamped(32, dpi_scale, win_size.height);

        const std::array<int, 8> seam_lx = {
            0, 1, border_px - 1, border_px, win_size.width - border_px - 1,
            win_size.width - border_px, win_size.width - 2, win_size.width - 1};
        const std::array<int, 11> seam_ly = {
            0, 1, border_px - 1, border_px, caption_px - 1, caption_px, caption_px + 1,
            win_size.height - border_px - 1, win_size.height - border_px,
            win_size.height - 2, win_size.height - 1};

        for (const bool maximized : {false, true}) {
            const ChromeHitConfig cfg{6, 32, dpi_scale, maximized};

            auto check_point = [&](int sx, int sy) {
                const LRESULT actual =
                    handle_nc_hit_test(win.hwnd(), pack_screen_point(sx, sy), cfg, button_span);
                const LRESULT expected = chrome_hit_zone_to_win32(
                    pin_notes::core::hit_test_chrome(
                        win_size, PointPx{sx - left, sy - top}, cfg, button_span));
                if (actual != expected) {
                    if (mismatches < kMaxReportedMismatches) {
                        CHECK_EQ(actual, expected);
                    }
                    ++mismatches;
                }
            };

            // Outer 1px ring.
            for (int sx = left - 1; sx <= right; ++sx) {
                check_point(sx, top - 1);
                check_point(sx, bottom);
            }
            for (int sy = top; sy < bottom; ++sy) {
                check_point(left - 1, sy);
                check_point(right, sy);
            }

            // Inner perimeter.
            for (int sx = left; sx < right; ++sx) {
                check_point(sx, top);
                check_point(sx, bottom - 1);
            }
            for (int sy = top + 1; sy < bottom - 1; ++sy) {
                check_point(left, sy);
                check_point(right - 1, sy);
            }

            // Border, caption, and corner seam grid.
            for (const int lx : seam_lx) {
                for (const int ly : seam_ly) {
                    check_point(left + lx, top + ly);
                }
            }

            // Sign-wrap seam around screen origin (0, 0).
            for (const int sx : seam_sx) {
                for (const int sy : seam_sy) {
                    check_point(sx, sy);
                }
            }

            // Caption-to-client seam across button spans.
            for (int dy = -1; dy <= 1; ++dy) {
                const int sy = top + caption_px + dy;
                for (const int sx : caption_seam_sx) {
                    check_point(sx, sy);
                }
            }

            // Interactive button interiors and edges.
            for (const RectPx& btn : buttons) {
                const std::array<int, 5> bx = {
                    btn.x - 1, btn.x, btn.x + btn.width / 2, btn.x + btn.width - 1,
                    btn.x + btn.width};
                const std::array<int, 5> by = {
                    btn.y - 1, btn.y, btn.y + btn.height / 2, btn.y + btn.height - 1,
                    btn.y + btn.height};
                for (const int lx : bx) {
                    for (const int ly : by) {
                        check_point(left + lx, top + ly);
                    }
                }
            }

            // All 4 signed 16-bit coordinate extremes must return HTNOWHERE and match oracle.
            for (const PointPx& extreme : extremes) {
                const LRESULT actual = handle_nc_hit_test(
                    win.hwnd(), pack_screen_point(extreme.x, extreme.y), cfg, button_span);
                const LRESULT expected = chrome_hit_zone_to_win32(
                    pin_notes::core::hit_test_chrome(
                        win_size, PointPx{extreme.x - left, extreme.y - top}, cfg, button_span));
                CHECK_EQ(actual, static_cast<LRESULT>(HTNOWHERE));
                CHECK_EQ(actual, expected);
            }
        }
    }

    CHECK_EQ(mismatches, 0);
    CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);
}

TEST(BorderlessChrome, SeededMultiMonitorDpiPingPong_ExactPlacementAndZeroDrift) {
    // Arrange
    ScopedHiddenWindow win{160, 140, 480, 320};
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);

    std::mt19937_64 rng(0x4450495F50494E47ULL);
    const std::array<float, 5> dpi_scales = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f};
    const RECT canonical{160L, 140L, 640L, 460L};

    std::uniform_int_distribution<LONG> pos_x_dist(0L, 800L);
    std::uniform_int_distribution<LONG> pos_y_dist(0L, 600L);
    std::uniform_int_distribution<LONG> neg_x_dist(-1920L, -200L);
    std::uniform_int_distribution<LONG> neg_y_dist(-1080L, -100L);
    std::uniform_int_distribution<LONG> base_w_dist(260L, 520L);
    std::uniform_int_distribution<LONG> base_h_dist(180L, 380L);
    std::uniform_int_distribution<std::size_t> scale_idx_dist(0U, dpi_scales.size() - 1U);
    std::uniform_int_distribution<int> inv_mode_dist(0, 2);

    bool use_secondary = false;

    // Act & Assert: 250 deterministic ping-pong cycles with inverted injections and canonical snaps.
    for (int step = 1; step <= 250; ++step) {
        if (step % 17 == 0) {
            RECT before{};
            REQUIRE(::GetWindowRect(win.hwnd(), &before) != FALSE);

            RECT inverted{};
            const int inv_mode = inv_mode_dist(rng);
            if (inv_mode == 0) {
                inverted = RECT{300L, 200L, 100L, 400L};  // inverted width
            } else if (inv_mode == 1) {
                inverted = RECT{100L, 400L, 350L, 200L};  // inverted height
            } else {
                inverted = RECT{500L, 420L, 120L, 90L};  // inverted both
            }

            handle_dpi_changed(win.hwnd(), reinterpret_cast<LPARAM>(&inverted));

            RECT after{};
            REQUIRE(::GetWindowRect(win.hwnd(), &after) != FALSE);
            CHECK_EQ(after.left, before.left);
            CHECK_EQ(after.top, before.top);
            CHECK_EQ(after.right, before.right);
            CHECK_EQ(after.bottom, before.bottom);
            CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);
            continue;
        }

        RECT suggested{};
        const bool is_canonical = (step % 10 == 0);
        if (is_canonical) {
            suggested = canonical;
        } else {
            const float scale = dpi_scales[scale_idx_dist(rng)];
            const LONG scaled_w = static_cast<LONG>(std::max(
                260L,
                std::lround(static_cast<double>(base_w_dist(rng)) * static_cast<double>(scale))));
            const LONG scaled_h = static_cast<LONG>(std::max(
                180L,
                std::lround(static_cast<double>(base_h_dist(rng)) * static_cast<double>(scale))));

            const LONG x = use_secondary ? neg_x_dist(rng) : pos_x_dist(rng);
            const LONG y = use_secondary ? neg_y_dist(rng) : pos_y_dist(rng);
            use_secondary = !use_secondary;

            suggested = RECT{x, y, x + scaled_w, y + scaled_h};
        }

        handle_dpi_changed(win.hwnd(), reinterpret_cast<LPARAM>(&suggested));

        RECT actual{};
        REQUIRE(::GetWindowRect(win.hwnd(), &actual) != FALSE);
        CHECK_EQ(actual.left, suggested.left);
        CHECK_EQ(actual.top, suggested.top);
        CHECK_EQ(actual.right, suggested.right);
        CHECK_EQ(actual.bottom, suggested.bottom);

        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        REQUIRE(::GetWindowPlacement(win.hwnd(), &wp) != FALSE);

        const WindowBounds normal_bounds = capture_normal_window_bounds(win.hwnd());
        CHECK_EQ(normal_bounds.x, static_cast<int>(wp.rcNormalPosition.left));
        CHECK_EQ(normal_bounds.y, static_cast<int>(wp.rcNormalPosition.top));
        CHECK_EQ(normal_bounds.width,
                 static_cast<int>(wp.rcNormalPosition.right - wp.rcNormalPosition.left));
        CHECK_EQ(normal_bounds.height,
                 static_cast<int>(wp.rcNormalPosition.bottom - wp.rcNormalPosition.top));
        CHECK_EQ(normal_bounds.width, static_cast<int>(suggested.right - suggested.left));
        CHECK_EQ(normal_bounds.height, static_cast<int>(suggested.bottom - suggested.top));
        CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);
    }

    const float dpi_scale = get_window_dpi_scale(win.hwnd());
    const UINT raw_dpi = ::GetDpiForWindow(win.hwnd());
    const float expected_dpi_scale =
        (raw_dpi != 0U) ? (static_cast<float>(raw_dpi) / 96.0f) : 1.0f;
    CHECK(std::isfinite(dpi_scale));
    CHECK_EQ(dpi_scale, expected_dpi_scale);
    CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);
}

TEST(BorderlessChrome, HandleNcCalcSize_MaximizedUsesMonitorFromProposedRect) {
    // Arrange: hidden maximized window on primary monitor.
    ScopedHiddenWindow win{40, 40, 600, 420, WS_POPUP | WS_THICKFRAME | WS_MAXIMIZE};
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);
    REQUIRE(::IsZoomed(win.hwnd()) != FALSE);

    // Probe every attached monitor (if multi-monitor, targets a non-current monitor too;
    // on single-monitor systems, still verifies MonitorFromRect(&params.rgrc[0]) resolution).
    struct MonitorProbe {
        RECT proposed{};
        RECT expected_work{};
    };
    std::array<MonitorProbe, 8> probes{};
    std::size_t probe_count = 0;

    struct EnumCtx {
        MonitorProbe* out = nullptr;
        std::size_t* count = nullptr;
        std::size_t max_count = 0;
    } enum_ctx{probes.data(), &probe_count, probes.size()};

    ::EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR hmon, HDC, LPRECT, LPARAM data) -> BOOL {
            auto* ctx = reinterpret_cast<EnumCtx*>(data);
            if (*ctx->count >= ctx->max_count) {
                return FALSE;
            }
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (::GetMonitorInfoW(hmon, &mi) != FALSE) {
                ctx->out[*ctx->count].proposed = RECT{
                    mi.rcMonitor.left - 8L,
                    mi.rcMonitor.top - 8L,
                    mi.rcMonitor.right + 8L,
                    mi.rcMonitor.bottom + 8L,
                };
                ctx->out[*ctx->count].expected_work = mi.rcWork;
                ++(*ctx->count);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&enum_ctx));
    REQUIRE(probe_count > 0);

    for (std::size_t i = 0; i < probe_count; ++i) {
        NCCALCSIZE_PARAMS params{};
        params.rgrc[0] = probes[i].proposed;
        const LRESULT ret =
            handle_nc_calc_size(win.hwnd(), TRUE, reinterpret_cast<LPARAM>(&params));
        CHECK_EQ(ret, static_cast<LRESULT>(WVR_REDRAW));
        CHECK_EQ(params.rgrc[0].left, probes[i].expected_work.left);
        CHECK_EQ(params.rgrc[0].top, probes[i].expected_work.top);
        CHECK_EQ(params.rgrc[0].right, probes[i].expected_work.right);
        CHECK_EQ(params.rgrc[0].bottom, probes[i].expected_work.bottom);
    }
    CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);
}

TEST(BorderlessChrome, HandleNcHitTest_ZoomedThickFrameAlignsWithClientCaptionButtons) {
    // Arrange: hidden WS_POPUP | WS_THICKFRAME window with WS_MAXIMIZE set.
    ScopedHiddenWindow win{
        60, 60, 800, 500, WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_MAXIMIZE};
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);
    REQUIRE(::IsZoomed(win.hwnd()) != FALSE);

    RECT cr{};
    REQUIRE(::GetClientRect(win.hwnd(), &cr) != FALSE);
    const int client_w = static_cast<int>(cr.right - cr.left);
    REQUIRE(client_w >= 200);

    // Interactive close button positioned in client coordinates near top-right.
    const RectPx close_btn{client_w - 32, 4, 28, 24};
    const std::array<RectPx, 1> buttons = {{close_btn}};
    const ChromeHitConfig cfg{6, 32, 1.0f, true};

    // Click inside close button (mapped ClientToScreen) MUST return HTCLIENT, not HTCAPTION.
    POINT btn_pt{close_btn.x + 2, close_btn.y + 2};
    REQUIRE(::ClientToScreen(win.hwnd(), &btn_pt) != FALSE);
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(btn_pt.x, btn_pt.y), cfg, buttons),
             static_cast<LRESULT>(HTCLIENT));

    // Top-left client pixel (0, 0) mapped ClientToScreen MUST return HTCAPTION (not HTTOPLEFT).
    POINT cap_pt{0, 0};
    REQUIRE(::ClientToScreen(win.hwnd(), &cap_pt) != FALSE);
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(cap_pt.x, cap_pt.y), cfg, buttons),
             static_cast<LRESULT>(HTCAPTION));

    // Pixel just left of the button inside the caption bar returns HTCAPTION.
    POINT left_of_btn{close_btn.x - 4, close_btn.y + 4};
    REQUIRE(::ClientToScreen(win.hwnd(), &left_of_btn) != FALSE);
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(left_of_btn.x, left_of_btn.y), cfg,
                                buttons),
             static_cast<LRESULT>(HTCAPTION));

    CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);
}

TEST(BorderlessChrome, CaptureNormalWindowBounds_MinimizedHiddenWindowReturnsRcNormalPosition) {
    // Arrange: hidden window with known rcNormalPosition, then WS_MINIMIZE set and moved offscreen.
    ScopedHiddenWindow win{120, 110, 540, 390, WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX};
    REQUIRE(win.hwnd() != nullptr);

    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    REQUIRE(::GetWindowPlacement(win.hwnd(), &wp) != FALSE);
    wp.flags = 0;
    wp.showCmd = SW_HIDE;
    wp.rcNormalPosition = RECT{175L, 145L, 715L, 535L};
    REQUIRE(::SetWindowPlacement(win.hwnd(), &wp) != FALSE);

    const LONG_PTR style = ::GetWindowLongPtrW(win.hwnd(), GWL_STYLE);
    ::SetWindowLongPtrW(win.hwnd(), GWL_STYLE, style | WS_MINIMIZE);
    REQUIRE(::SetWindowPos(win.hwnd(), nullptr, -32000, -32000, 160, 28,
                           SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    REQUIRE(::IsIconic(win.hwnd()) != FALSE);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);

    WINDOWPLACEMENT wp_after{};
    wp_after.length = sizeof(wp_after);
    REQUIRE(::GetWindowPlacement(win.hwnd(), &wp_after) != FALSE);

    // Act & Assert: capture_normal_window_bounds returns rcNormalPosition, not the minimized rect.
    const WindowBounds bounds = capture_normal_window_bounds(win.hwnd());
    CHECK_EQ(bounds.x, static_cast<int>(wp_after.rcNormalPosition.left));
    CHECK_EQ(bounds.y, static_cast<int>(wp_after.rcNormalPosition.top));
    CHECK_EQ(bounds.width,
             static_cast<int>(wp_after.rcNormalPosition.right - wp_after.rcNormalPosition.left));
    CHECK_EQ(bounds.height,
             static_cast<int>(wp_after.rcNormalPosition.bottom - wp_after.rcNormalPosition.top));
    CHECK(bounds.x != -32000);
    CHECK(bounds.width > 200);
    CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);
}

TEST(BorderlessChrome, HandleNcCalcSize_ReturnsWvrRedrawForLiveHwndAndZeroForInvalidOrFalse) {
    // Live restored HWND: wparam == TRUE returns WVR_REDRAW without altering rgrc[0].
    ScopedHiddenWindow win{150, 130, 500, 360, WS_POPUP | WS_THICKFRAME};
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);
    REQUIRE(::IsZoomed(win.hwnd()) == FALSE);

    NCCALCSIZE_PARAMS live_params{};
    live_params.rgrc[0] = RECT{150L, 130L, 650L, 490L};
    CHECK_EQ(handle_nc_calc_size(win.hwnd(), TRUE, reinterpret_cast<LPARAM>(&live_params)),
             static_cast<LRESULT>(WVR_REDRAW));
    CHECK_EQ(live_params.rgrc[0].left, 150L);
    CHECK_EQ(live_params.rgrc[0].top, 130L);
    CHECK_EQ(live_params.rgrc[0].right, 650L);
    CHECK_EQ(live_params.rgrc[0].bottom, 490L);

    // wparam == FALSE and null lparam / null HWND / dead HWND must return 0.
    RECT raw_rect{10L, 20L, 300L, 400L};
    CHECK_EQ(handle_nc_calc_size(win.hwnd(), FALSE, reinterpret_cast<LPARAM>(&raw_rect)),
             static_cast<LRESULT>(0));
    CHECK(rects_equal(raw_rect, RECT{10L, 20L, 300L, 400L}));
    CHECK_EQ(handle_nc_calc_size(win.hwnd(), TRUE, 0), static_cast<LRESULT>(0));
    CHECK_EQ(handle_nc_calc_size(nullptr, TRUE, reinterpret_cast<LPARAM>(&live_params)),
             static_cast<LRESULT>(0));

    // Live maximized HWND must also return 0 (never WVR_REDRAW) for wparam == FALSE or lparam == 0.
    ScopedHiddenWindow max_win{40, 40, 800, 600,
                               WS_POPUP | WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MAXIMIZE};
    REQUIRE(max_win.hwnd() != nullptr);
    REQUIRE(::IsZoomed(max_win.hwnd()) != FALSE);
    REQUIRE(::IsWindowVisible(max_win.hwnd()) == FALSE);
    RECT max_raw_rect{15L, 25L, 415L, 325L};
    CHECK_EQ(handle_nc_calc_size(max_win.hwnd(), FALSE, reinterpret_cast<LPARAM>(&max_raw_rect)),
             static_cast<LRESULT>(0));
    CHECK(rects_equal(max_raw_rect, RECT{15L, 25L, 415L, 325L}));
    CHECK_EQ(handle_nc_calc_size(max_win.hwnd(), TRUE, 0), static_cast<LRESULT>(0));

    ScopedHiddenWindow doomed{100, 100, 300, 200};
    REQUIRE(doomed.hwnd() != nullptr);
    const HWND dead_hwnd = doomed.hwnd();
    doomed.destroy();
    REQUIRE(::IsWindow(dead_hwnd) == FALSE);

    NCCALCSIZE_PARAMS dead_params{};
    dead_params.rgrc[0] = RECT{7L, 8L, 107L, 208L};
    CHECK_EQ(handle_nc_calc_size(dead_hwnd, TRUE, reinterpret_cast<LPARAM>(&dead_params)),
             static_cast<LRESULT>(0));
    CHECK_EQ(dead_params.rgrc[0].left, 7L);
    CHECK_EQ(dead_params.rgrc[0].top, 8L);
    CHECK_EQ(dead_params.rgrc[0].right, 107L);
    CHECK_EQ(dead_params.rgrc[0].bottom, 208L);
}

TEST(BorderlessChrome,
     HandleNcCalcSize_DegenerateMaximizedRectsSecondarySentinelsAndMinimizedState) {
    // Sub-case A: maximized hidden window with degenerate rgrc[0] probes and untouched sentinels.
    ScopedHiddenWindow win{40, 40, 800, 600,
                           WS_POPUP | WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MAXIMIZE};
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::IsZoomed(win.hwnd()) != FALSE);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);

    HMONITOR mon = ::MonitorFromWindow(win.hwnd(), MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    REQUIRE(mon != nullptr);
    REQUIRE(::GetMonitorInfoW(mon, &mi) != FALSE);

    const std::array<RECT, 4> probes = {{
        RECT{mi.rcMonitor.left - 8L, mi.rcMonitor.top - 8L,
             mi.rcMonitor.right + 8L, mi.rcMonitor.bottom + 8L},
        RECT{0L, 0L, 0L, 0L},
        RECT{600L, 500L, 100L, 50L},
        RECT{-32000L, -32000L, -31000L, -31200L},
    }};
    const RECT sentinel_rgrc1{11L, 22L, 333L, 444L};
    const RECT sentinel_rgrc2{55L, 66L, 777L, 888L};

    for (const RECT& probe : probes) {
        HMONITOR probe_mon = ::MonitorFromRect(&probe, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi_expected{};
        mi_expected.cbSize = sizeof(mi_expected);
        REQUIRE(probe_mon != nullptr);
        REQUIRE(::GetMonitorInfoW(probe_mon, &mi_expected) != FALSE);

        WINDOWPOS wp_sentinel{};
        wp_sentinel.x = 42;

        NCCALCSIZE_PARAMS params{};
        params.rgrc[0] = probe;
        params.rgrc[1] = sentinel_rgrc1;
        params.rgrc[2] = sentinel_rgrc2;
        params.lppos = &wp_sentinel;

        const LRESULT ret =
            handle_nc_calc_size(win.hwnd(), TRUE, reinterpret_cast<LPARAM>(&params));
        CHECK_EQ(ret, static_cast<LRESULT>(WVR_REDRAW));
        CHECK(rects_equal(params.rgrc[0], mi_expected.rcWork));
        CHECK(rects_equal(params.rgrc[1], sentinel_rgrc1));
        CHECK(rects_equal(params.rgrc[2], sentinel_rgrc2));
        CHECK(params.lppos == &wp_sentinel);
        CHECK_EQ(wp_sentinel.x, 42);
    }
    CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);

    // Sub-case B: minimized/iconic hidden window must leave all three rgrc entries untouched.
    ScopedHiddenWindow min_win{120, 110, 400, 300,
                               WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MINIMIZE};
    REQUIRE(min_win.hwnd() != nullptr);
    REQUIRE(::IsIconic(min_win.hwnd()) != FALSE);
    REQUIRE(::IsZoomed(min_win.hwnd()) == FALSE);

    const RECT min_rgrc0{-32000L, -32000L, -31840L, -31972L};
    NCCALCSIZE_PARAMS min_params{};
    min_params.rgrc[0] = min_rgrc0;
    min_params.rgrc[1] = sentinel_rgrc1;
    min_params.rgrc[2] = sentinel_rgrc2;

    const LRESULT min_ret =
        handle_nc_calc_size(min_win.hwnd(), TRUE, reinterpret_cast<LPARAM>(&min_params));
    CHECK_EQ(min_ret, static_cast<LRESULT>(WVR_REDRAW));
    CHECK(rects_equal(min_params.rgrc[0], min_rgrc0));
    CHECK(rects_equal(min_params.rgrc[1], sentinel_rgrc1));
    CHECK(rects_equal(min_params.rgrc[2], sentinel_rgrc2));
    CHECK_EQ(::IsWindowVisible(min_win.hwnd()), FALSE);
}

TEST(BorderlessChrome, LiveWndProcResizeMaximizeRestore_SyncsNcCalcSizeClientRectAndHitTest) {
    // Arrange
    ScopedNcCalcSpyWindow win{200, 180, 480, 320,
                              WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
                                  WS_SYSMENU};
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);

    // Step 1: SWP_FRAMECHANGED produces a zero-border client rect matching GetWindowRect.
    win.spy().reset();
    REQUIRE(::SetWindowPos(win.hwnd(), nullptr, 0, 0, 0, 0,
                           SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                               SWP_FRAMECHANGED) != FALSE);
    CHECK(win.spy().calc_true_calls >= 1);
    CHECK_EQ(win.spy().non_wvr_count, 0);
    CHECK_EQ(win.spy().wvr_redraw_count, win.spy().calc_true_calls);

    RECT wr_step1{};
    RECT cr_step1{};
    REQUIRE(::GetWindowRect(win.hwnd(), &wr_step1) != FALSE);
    REQUIRE(::GetClientRect(win.hwnd(), &cr_step1) != FALSE);
    POINT client_tl{cr_step1.left, cr_step1.top};
    POINT client_br{cr_step1.right, cr_step1.bottom};
    REQUIRE(::ClientToScreen(win.hwnd(), &client_tl) != FALSE);
    REQUIRE(::ClientToScreen(win.hwnd(), &client_br) != FALSE);
    const RECT client_screen_step1{client_tl.x, client_tl.y, client_br.x, client_br.y};
    CHECK(rects_equal(client_screen_step1, wr_step1));

    // Step 2: Top-left origin-shifting resize crossing (0, 0).
    win.spy().reset();
    REQUIRE(::SetWindowPos(win.hwnd(), nullptr, -20, -15, 520, 415,
                           SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    CHECK(win.spy().calc_true_calls >= 1);
    CHECK_EQ(win.spy().non_wvr_count, 0);
    CHECK(win.spy().last_rgrc1_preserved);
    CHECK(win.spy().last_rgrc2_preserved);

    RECT wr_resized{};
    RECT cr_resized{};
    REQUIRE(::GetWindowRect(win.hwnd(), &wr_resized) != FALSE);
    REQUIRE(::GetClientRect(win.hwnd(), &cr_resized) != FALSE);
    CHECK(rects_equal(wr_resized, RECT{-20L, -15L, 500L, 400L}));
    CHECK(rects_equal(cr_resized, RECT{0L, 0L, 520L, 415L}));

    POINT origin_pt{0, 0};
    REQUIRE(::ClientToScreen(win.hwnd(), &origin_pt) != FALSE);
    CHECK_EQ(origin_pt.x, -20L);
    CHECK_EQ(origin_pt.y, -15L);

    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(-20, -15),
                                ChromeHitConfig{6, 32, 1.0f, false}),
             static_cast<LRESULT>(HTTOPLEFT));

    const WindowBounds norm_before_max = capture_normal_window_bounds(win.hwnd());

    // Step 3: Live maximize with +/-8px overhang clamps client rect to monitor work area.
    HMONITOR mon = ::MonitorFromWindow(win.hwnd(), MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    REQUIRE(mon != nullptr);
    REQUIRE(::GetMonitorInfoW(mon, &mi) != FALSE);

    win.spy().reset();
    const LONG_PTR normal_style = ::GetWindowLongPtrW(win.hwnd(), GWL_STYLE);
    ::SetWindowLongPtrW(win.hwnd(), GWL_STYLE, normal_style | WS_MAXIMIZE);
    REQUIRE(::SetWindowPos(win.hwnd(), nullptr,
                           static_cast<int>(mi.rcMonitor.left - 8L),
                           static_cast<int>(mi.rcMonitor.top - 8L),
                           static_cast<int>((mi.rcMonitor.right - mi.rcMonitor.left) + 16L),
                           static_cast<int>((mi.rcMonitor.bottom - mi.rcMonitor.top) + 16L),
                           SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED) != FALSE);

    CHECK(::IsZoomed(win.hwnd()) != FALSE);
    CHECK(win.spy().calc_true_calls >= 1);
    CHECK_EQ(win.spy().non_wvr_count, 0);
    CHECK(rects_equal(win.spy().last_out_rgrc0, mi.rcWork));

    const LONG work_w = mi.rcWork.right - mi.rcWork.left;
    const LONG work_h = mi.rcWork.bottom - mi.rcWork.top;
    RECT cr_max{};
    REQUIRE(::GetClientRect(win.hwnd(), &cr_max) != FALSE);
    CHECK_EQ(cr_max.right - cr_max.left, work_w);
    CHECK_EQ(cr_max.bottom - cr_max.top, work_h);

    POINT max_origin{0, 0};
    REQUIRE(::ClientToScreen(win.hwnd(), &max_origin) != FALSE);
    CHECK_EQ(max_origin.x, mi.rcWork.left);
    CHECK_EQ(max_origin.y, mi.rcWork.top);

    CHECK(capture_normal_window_bounds(win.hwnd()) == norm_before_max);

    const RectPx close_btn{static_cast<int>(work_w) - 32, 4, 28, 24};
    const std::array<RectPx, 1> buttons = {{close_btn}};
    const ChromeHitConfig max_cfg{6, 32, 1.0f, true};

    CHECK_EQ(handle_nc_hit_test(win.hwnd(),
                                pack_screen_point(static_cast<int>(max_origin.x),
                                                  static_cast<int>(max_origin.y)),
                                max_cfg, buttons),
             static_cast<LRESULT>(HTCAPTION));

    POINT btn_pt{close_btn.x + 2, close_btn.y + 2};
    REQUIRE(::ClientToScreen(win.hwnd(), &btn_pt) != FALSE);
    CHECK_EQ(handle_nc_hit_test(win.hwnd(),
                                pack_screen_point(static_cast<int>(btn_pt.x),
                                                  static_cast<int>(btn_pt.y)),
                                max_cfg, buttons),
             static_cast<LRESULT>(HTCLIENT));

    // Step 4: Live restore returns exact resized geometry, normal bounds, and HTTOPLEFT hit-test.
    win.spy().reset();
    ::SetWindowLongPtrW(win.hwnd(), GWL_STYLE, normal_style & ~static_cast<LONG_PTR>(WS_MAXIMIZE));
    REQUIRE(::SetWindowPos(win.hwnd(), nullptr,
                           static_cast<int>(wr_resized.left),
                           static_cast<int>(wr_resized.top),
                           static_cast<int>(wr_resized.right - wr_resized.left),
                           static_cast<int>(wr_resized.bottom - wr_resized.top),
                           SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED) != FALSE);

    CHECK(::IsZoomed(win.hwnd()) == FALSE);
    CHECK(win.spy().calc_true_calls >= 1);
    CHECK_EQ(win.spy().non_wvr_count, 0);

    RECT cr_restored{};
    REQUIRE(::GetClientRect(win.hwnd(), &cr_restored) != FALSE);
    CHECK(rects_equal(cr_restored, RECT{0L, 0L, 520L, 415L}));
    CHECK(capture_normal_window_bounds(win.hwnd()) == norm_before_max);
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(-20, -15),
                                ChromeHitConfig{6, 32, 1.0f, false}),
             static_cast<LRESULT>(HTTOPLEFT));
    CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);
}

TEST(BorderlessChrome, LiveNcCalcSize_CornerResizeStormReturnsWvrRedrawWithZeroDriftOrLeak) {
    // Warm up class registration and message queue before snapshotting GUI object baselines.
    {
        ScopedNcCalcSpyWindow warmup{100, 100, 320, 240,
                                     WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX};
        REQUIRE(warmup.hwnd() != nullptr);
        REQUIRE(::IsWindowVisible(warmup.hwnd()) == FALSE);
    }

    const HANDLE process = ::GetCurrentProcess();
    const DWORD baseline_user = ::GetGuiResources(process, GR_USEROBJECTS);
    const DWORD baseline_gdi = ::GetGuiResources(process, GR_GDIOBJECTS);

    {
        ScopedNcCalcSpyWindow win{300, 260, 520, 380,
                                  WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX};
        REQUIRE(win.hwnd() != nullptr);
        REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);
        win.spy().reset();

        int x = 300;
        int y = 260;
        int w = 520;
        int h = 380;

        std::mt19937_64 rng(0x5243324E4343414CULL);

        for (int i = 0; i < 500; ++i) {
            const int corner = i % 4;
            int nw = 240 + static_cast<int>(rng() % 560ULL);
            int nh = 180 + static_cast<int>(rng() % 420ULL);
            if (nw == w && nh == h) {
                nw = (nw < 790) ? (nw + 7) : (nw - 7);
            }

            int nx = x;
            int ny = y;
            if (corner == 0) {
                // TopLeft drag: pin (right, bottom).
                const int right = x + w;
                const int bottom = y + h;
                nx = right - nw;
                ny = bottom - nh;
            } else if (corner == 1) {
                // TopRight drag: pin (left, bottom).
                const int bottom = y + h;
                nx = x;
                ny = bottom - nh;
            } else if (corner == 2) {
                // BottomLeft drag: pin (right, top).
                const int right = x + w;
                nx = right - nw;
                ny = y;
            } else {
                // BottomRight drag: pin (left, top).
                nx = x;
                ny = y;
            }

            REQUIRE(::SetWindowPos(win.hwnd(), nullptr, nx, ny, nw, nh,
                                   SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);

            RECT wr{};
            RECT cr{};
            REQUIRE(::GetWindowRect(win.hwnd(), &wr) != FALSE);
            REQUIRE(::GetClientRect(win.hwnd(), &cr) != FALSE);
            CHECK(rects_equal(wr, RECT{static_cast<LONG>(nx), static_cast<LONG>(ny),
                                       static_cast<LONG>(nx + nw), static_cast<LONG>(ny + nh)}));
            CHECK(rects_equal(cr, RECT{0L, 0L, static_cast<LONG>(nw), static_cast<LONG>(nh)}));

            x = nx;
            y = ny;
            w = nw;
            h = nh;
        }

        CHECK(win.spy().calc_true_calls >= 500);
        CHECK_EQ(win.spy().non_wvr_count, 0);
        CHECK_EQ(win.spy().wvr_redraw_count, win.spy().calc_true_calls);

        // Final live WS_MAXIMIZE SWP_FRAMECHANGED step using monitor rcMonitor +/-8px overhang.
        HMONITOR mon = ::MonitorFromWindow(win.hwnd(), MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        REQUIRE(mon != nullptr);
        REQUIRE(::GetMonitorInfoW(mon, &mi) != FALSE);

        const int calls_before_max = win.spy().calc_true_calls;
        const LONG_PTR style = ::GetWindowLongPtrW(win.hwnd(), GWL_STYLE);
        ::SetWindowLongPtrW(win.hwnd(), GWL_STYLE, style | WS_MAXIMIZE);
        REQUIRE(::SetWindowPos(win.hwnd(), nullptr,
                               static_cast<int>(mi.rcMonitor.left - 8L),
                               static_cast<int>(mi.rcMonitor.top - 8L),
                               static_cast<int>((mi.rcMonitor.right - mi.rcMonitor.left) + 16L),
                               static_cast<int>((mi.rcMonitor.bottom - mi.rcMonitor.top) + 16L),
                               SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED) != FALSE);

        CHECK(win.spy().calc_true_calls > calls_before_max);
        CHECK_EQ(win.spy().non_wvr_count, 0);

        RECT cr_max{};
        REQUIRE(::GetClientRect(win.hwnd(), &cr_max) != FALSE);
        CHECK_EQ(cr_max.right - cr_max.left, mi.rcWork.right - mi.rcWork.left);
        CHECK_EQ(cr_max.bottom - cr_max.top, mi.rcWork.bottom - mi.rcWork.top);
        CHECK_EQ(::IsWindowVisible(win.hwnd()), FALSE);
    }

    CHECK_EQ(::GetGuiResources(process, GR_USEROBJECTS), baseline_user);
    CHECK_EQ(::GetGuiResources(process, GR_GDIOBJECTS), baseline_gdi);
}
