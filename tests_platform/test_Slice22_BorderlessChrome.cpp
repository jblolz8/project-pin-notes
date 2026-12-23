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
    CHECK_EQ(calc_ret, static_cast<LRESULT>(0));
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
        CHECK_EQ(ret, static_cast<LRESULT>(0));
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
