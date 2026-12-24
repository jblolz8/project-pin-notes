#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "TestFramework.hpp"
#include "core/LayoutModel.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/Theme.hpp"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

namespace {

namespace core = pin_notes::core;
namespace platform = pin_notes::platform;
namespace ui = pin_notes::ui;

constexpr COLORREF kSentinelMagenta = RGB(255, 0, 255);
constexpr COLORREF kSentinelPenColor = RGB(0, 255, 0);

std::uint32_t pack_bgra(COLORREF c) noexcept {
    return static_cast<std::uint32_t>((DWORD{GetRValue(c)} << 16) | (DWORD{GetGValue(c)} << 8) |
                                      DWORD{GetBValue(c)});
}

class OffscreenSurface {
public:
    OffscreenSurface(int width, int height) noexcept
        : width_(width), height_(height) {
        if (width_ <= 0 || height_ <= 0) {
            return;
        }

        dc_.reset(::CreateCompatibleDC(nullptr));
        if (!dc_) {
            return;
        }

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width_;
        bmi.bmiHeader.biHeight = -height_;  // top-down 32bpp BGRA DIB
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* raw_bits = nullptr;
        bitmap_.reset(
            ::CreateDIBSection(dc_.get(), &bmi, DIB_RGB_COLORS, &raw_bits, nullptr, 0));
        if (!bitmap_ || raw_bits == nullptr) {
            return;
        }

        pixels_ = static_cast<std::uint32_t*>(raw_bits);
        old_bmp_ = ::SelectObject(dc_.get(), bitmap_.get());
    }

    ~OffscreenSurface() noexcept {
        if (dc_ && old_bmp_ != nullptr) {
            ::SelectObject(dc_.get(), old_bmp_);
            old_bmp_ = nullptr;
        }
    }

    OffscreenSurface(const OffscreenSurface&) = delete;
    OffscreenSurface& operator=(const OffscreenSurface&) = delete;
    OffscreenSurface(OffscreenSurface&&) = delete;
    OffscreenSurface& operator=(OffscreenSurface&&) = delete;

    bool valid() const noexcept {
        return static_cast<bool>(dc_) && static_cast<bool>(bitmap_) && pixels_ != nullptr &&
               old_bmp_ != nullptr;
    }

    HDC dc() const noexcept { return dc_.get(); }
    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }
    const std::uint32_t* pixels() const noexcept { return pixels_; }

    std::size_t pixel_count() const noexcept {
        return static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_);
    }

    void flush() const noexcept {
        ::GdiFlush();
    }

    void fill_sentinel(COLORREF c) noexcept {
        if (!valid()) {
            return;
        }
        ::GdiFlush();
        std::fill_n(pixels_, pixel_count(), pack_bgra(c));
    }

    COLORREF pixel_rgb(int x, int y) const noexcept {
        const std::uint32_t bgra =
            pixels_[static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
                    static_cast<std::size_t>(x)] &
            0x00FFFFFFu;
        const BYTE r = static_cast<BYTE>((bgra >> 16) & 0xFFu);
        const BYTE g = static_cast<BYTE>((bgra >> 8) & 0xFFu);
        const BYTE b = static_cast<BYTE>(bgra & 0xFFu);
        return RGB(r, g, b);
    }

private:
    int width_ = 0;
    int height_ = 0;
    platform::UniqueMemoryDc dc_{};
    platform::UniqueGdiObject<HBITMAP> bitmap_{};
    std::uint32_t* pixels_ = nullptr;
    HGDIOBJ old_bmp_ = nullptr;
};

class ScopedPenSelect {
public:
    ScopedPenSelect(HDC dc, HPEN pen) noexcept
        : dc_(dc), old_(dc != nullptr ? ::SelectObject(dc, pen) : nullptr) {}

    ~ScopedPenSelect() noexcept {
        if (dc_ != nullptr && old_ != nullptr) {
            ::SelectObject(dc_, old_);
            old_ = nullptr;
        }
    }

    ScopedPenSelect(const ScopedPenSelect&) = delete;
    ScopedPenSelect& operator=(const ScopedPenSelect&) = delete;

private:
    HDC dc_ = nullptr;
    HGDIOBJ old_ = nullptr;
};

bool rects_equal(const RECT& a, const RECT& b) noexcept {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

void check_rect_eq(pin_notes::test::TestContext& _ctx, const RECT& actual, const RECT& expected) {
    CHECK_EQ(actual.left, expected.left);
    CHECK_EQ(actual.top, expected.top);
    CHECK_EQ(actual.right, expected.right);
    CHECK_EQ(actual.bottom, expected.bottom);
}

void check_rect_dip_eq(pin_notes::test::TestContext& _ctx,
                       const core::RectDip& actual,
                       const core::RectDip& expected) {
    CHECK_EQ(actual.x, expected.x);
    CHECK_EQ(actual.y, expected.y);
    CHECK_EQ(actual.width, expected.width);
    CHECK_EQ(actual.height, expected.height);
}

void check_color_eq(pin_notes::test::TestContext& _ctx, COLORREF actual, COLORREF expected) {
    CHECK_EQ(static_cast<int>(GetRValue(actual)), static_cast<int>(GetRValue(expected)));
    CHECK_EQ(static_cast<int>(GetGValue(actual)), static_cast<int>(GetGValue(expected)));
    CHECK_EQ(static_cast<int>(GetBValue(actual)), static_cast<int>(GetBValue(expected)));
}

void shift_non_empty(core::RectDip& r, float inset) noexcept {
    if (!r.empty()) {
        r.x += inset;
        r.y += inset;
    }
}

bool all_pixels_match(const OffscreenSurface& surface, COLORREF color) noexcept {
    const std::uint32_t expected = pack_bgra(color);
    const std::uint32_t* data = surface.pixels();
    const std::size_t count = surface.pixel_count();
    for (std::size_t i = 0; i < count; ++i) {
        if ((data[i] & 0x00FFFFFFu) != expected) {
            return false;
        }
    }
    return true;
}

bool outside_rect_matches(const OffscreenSurface& surface,
                          const RECT& rc,
                          COLORREF sentinel) noexcept {
    const std::uint32_t expected = pack_bgra(sentinel);
    const std::uint32_t* data = surface.pixels();
    const int w = surface.width();
    const int h = surface.height();
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom) {
                continue;
            }
            const std::uint32_t px =
                data[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                     static_cast<std::size_t>(x)] &
                0x00FFFFFFu;
            if (px != expected) {
                return false;
            }
        }
    }
    return true;
}

bool margin_ring_matches(const OffscreenSurface& surface,
                         const RECT& rc,
                         COLORREF sentinel) noexcept {
    for (int x = rc.left - 1; x <= rc.right; ++x) {
        if (surface.pixel_rgb(x, rc.top - 1) != sentinel ||
            surface.pixel_rgb(x, rc.bottom) != sentinel) {
            return false;
        }
    }
    for (int y = rc.top; y < rc.bottom; ++y) {
        if (surface.pixel_rgb(rc.left - 1, y) != sentinel ||
            surface.pixel_rgb(rc.right, y) != sentinel) {
            return false;
        }
    }
    return true;
}

void check_bevel_8x8(pin_notes::test::TestContext& _ctx,
                     const OffscreenSurface& surface,
                     const RECT& rc,
                     bool sunken,
                     const ui::ThemePalette& pal) {
    const COLORREF outer_tl = sunken ? pal.shadow : pal.highlight;
    const COLORREF inner_tl = sunken ? pal.dark_shadow : pal.chrome_face;
    const COLORREF outer_br = sunken ? pal.highlight : pal.dark_shadow;
    const COLORREF inner_br = sunken ? pal.chrome_face : pal.shadow;

    // Outer TL ring.
    check_color_eq(_ctx, surface.pixel_rgb(rc.left, rc.top), outer_tl);
    check_color_eq(_ctx, surface.pixel_rgb(rc.right - 2, rc.top), outer_tl);
    check_color_eq(_ctx, surface.pixel_rgb(rc.left, rc.bottom - 2), outer_tl);

    // Inner TL ring.
    check_color_eq(_ctx, surface.pixel_rgb(rc.left + 1, rc.top + 1), inner_tl);
    check_color_eq(_ctx, surface.pixel_rgb(rc.right - 3, rc.top + 1), inner_tl);
    check_color_eq(_ctx, surface.pixel_rgb(rc.left + 1, rc.bottom - 3), inner_tl);

    // Outer BR ring.
    check_color_eq(_ctx, surface.pixel_rgb(rc.right - 1, rc.bottom - 1), outer_br);
    check_color_eq(_ctx, surface.pixel_rgb(rc.right - 1, rc.top), outer_br);
    check_color_eq(_ctx, surface.pixel_rgb(rc.left, rc.bottom - 1), outer_br);

    // Inner BR ring.
    check_color_eq(_ctx, surface.pixel_rgb(rc.right - 2, rc.bottom - 2), inner_br);
    check_color_eq(_ctx, surface.pixel_rgb(rc.right - 2, rc.top + 1), inner_br);
    check_color_eq(_ctx, surface.pixel_rgb(rc.left + 1, rc.bottom - 2), inner_br);

    // Interior and 1px outer margin remain untouched sentinel.
    check_color_eq(_ctx, surface.pixel_rgb(rc.left + 3, rc.top + 3), kSentinelMagenta);
    CHECK(margin_ring_matches(surface, rc, kSentinelMagenta));
}

void check_bevel_2x2(pin_notes::test::TestContext& _ctx,
                     const OffscreenSurface& surface,
                     const RECT& rc,
                     bool sunken,
                     const ui::ThemePalette& pal) {
    const COLORREF outer_tl = sunken ? pal.shadow : pal.highlight;
    const COLORREF outer_br = sunken ? pal.highlight : pal.dark_shadow;

    check_color_eq(_ctx, surface.pixel_rgb(rc.left, rc.top), outer_tl);
    check_color_eq(_ctx, surface.pixel_rgb(rc.right - 1, rc.top), outer_br);
    check_color_eq(_ctx, surface.pixel_rgb(rc.right - 1, rc.bottom - 1), outer_br);
    check_color_eq(_ctx, surface.pixel_rgb(rc.left, rc.bottom - 1), outer_br);
    CHECK(margin_ring_matches(surface, rc, kSentinelMagenta));
}

void verify_gradient_case(pin_notes::test::TestContext& _ctx,
                          OffscreenSurface& surface,
                          HPEN sentinel_pen,
                          int width,
                          COLORREF left_color,
                          COLORREF right_color) {
    const RECT rc{2, 2, 2 + width, surface.height() - 2};

    surface.fill_sentinel(kSentinelMagenta);
    ui::fill_horizontal_gradient(surface.dc(), rc, left_color, right_color);
    surface.flush();
    CHECK(::GetCurrentObject(surface.dc(), OBJ_PEN) == sentinel_pen);

    // Zero bleed anywhere outside target RECT.
    CHECK(outside_rect_matches(surface, rc, kSentinelMagenta));

    // Endpoint exactness.
    check_color_eq(_ctx, surface.pixel_rgb(rc.left, rc.top), left_color);
    if (width >= 2) {
        check_color_eq(_ctx, surface.pixel_rgb(rc.right - 1, rc.top), right_color);
    }

    const int r_dir =
        (static_cast<int>(GetRValue(right_color)) >= static_cast<int>(GetRValue(left_color))) ? 1
                                                                                              : -1;
    const int g_dir =
        (static_cast<int>(GetGValue(right_color)) >= static_cast<int>(GetGValue(left_color))) ? 1
                                                                                              : -1;
    const int b_dir =
        (static_cast<int>(GetBValue(right_color)) >= static_cast<int>(GetBValue(left_color))) ? 1
                                                                                              : -1;

    bool any_sentinel_inside = false;
    bool monotonic_ok = true;
    bool rows_identical = true;

    COLORREF prev_px = surface.pixel_rgb(rc.left, rc.top);
    for (int x = rc.left; x < rc.right; ++x) {
        const COLORREF col_px = surface.pixel_rgb(x, rc.top);
        if (col_px == kSentinelMagenta) {
            any_sentinel_inside = true;
        }
        if (x > rc.left) {
            const int dr = static_cast<int>(GetRValue(col_px)) - static_cast<int>(GetRValue(prev_px));
            const int dg = static_cast<int>(GetGValue(col_px)) - static_cast<int>(GetGValue(prev_px));
            const int db = static_cast<int>(GetBValue(col_px)) - static_cast<int>(GetBValue(prev_px));
            if (dr * r_dir < 0 || dg * g_dir < 0 || db * b_dir < 0) {
                monotonic_ok = false;
            }
        }
        for (int y = rc.top + 1; y < rc.bottom; ++y) {
            const COLORREF row_px = surface.pixel_rgb(x, y);
            if (row_px == kSentinelMagenta) {
                any_sentinel_inside = true;
            }
            if (row_px != col_px) {
                rows_identical = false;
            }
        }
        prev_px = col_px;
    }

    CHECK(!any_sentinel_inside);
    CHECK(monotonic_ok);
    CHECK(rows_identical);

    // Determinism across two independent passes: bit-identical DIB bytes.
    std::vector<std::uint32_t> pass1(surface.pixel_count());
    std::memcpy(pass1.data(), surface.pixels(), surface.pixel_count() * sizeof(std::uint32_t));

    surface.fill_sentinel(kSentinelMagenta);
    ui::fill_horizontal_gradient(surface.dc(), rc, left_color, right_color);
    surface.flush();
    CHECK(::GetCurrentObject(surface.dc(), OBJ_PEN) == sentinel_pen);
    CHECK(std::memcmp(pass1.data(), surface.pixels(),
                      surface.pixel_count() * sizeof(std::uint32_t)) == 0);
}

void check_visible_rect(pin_notes::test::TestContext& _ctx,
                        const core::RectDip& dip,
                        float scale,
                        std::vector<RECT>& out_rects) {
    if (dip.empty()) {
        return;
    }
    const RECT rc = ui::to_win_rect(dip, scale);
    CHECK(rc.right >= rc.left);
    CHECK(rc.bottom >= rc.top);
    CHECK(rc.left >= 0);
    CHECK(rc.top >= 0);
    out_rects.push_back(rc);
}

void check_horizontal_seam(pin_notes::test::TestContext& _ctx,
                           const core::RectDip& left,
                           const core::RectDip& right,
                           float scale,
                           bool is_integer_width) {
    const float dip_delta = std::fabs((left.x + left.width) - right.x);
    CHECK(dip_delta <= 0.001f);

    const RECT left_rc = ui::to_win_rect(left, scale);
    const RECT right_rc = ui::to_win_rect(right, scale);
    if (is_integer_width) {
        CHECK_EQ(left_rc.right, right_rc.left);
    } else {
        CHECK(std::abs(left_rc.right - right_rc.left) <= 1);
    }
}

std::vector<RECT> run_seeded_layout_sweep(pin_notes::test::TestContext& _ctx, std::uint32_t seed) {
    struct SizeCase {
        core::SizeDip size;
        bool is_integer;
    };

    std::mt19937 rng{seed};
    std::uniform_int_distribution<int> w_int_dist(200, 3840);
    std::uniform_int_distribution<int> h_int_dist(16, 2160);
    std::uniform_real_distribution<float> w_flt_dist(200.0f, 3840.0f);
    std::uniform_real_distribution<float> h_flt_dist(16.0f, 2160.0f);

    std::vector<SizeCase> cases;
    cases.reserve(128);
    for (int i = 0; i < 64; ++i) {
        cases.push_back(
            SizeCase{core::SizeDip{static_cast<float>(w_int_dist(rng)),
                                   static_cast<float>(h_int_dist(rng))},
                     true});
    }
    for (int i = 0; i < 64; ++i) {
        cases.push_back(SizeCase{core::SizeDip{w_flt_dist(rng), h_flt_dist(rng)}, false});
    }

    constexpr std::array<float, 8> kDpiScales = {
        1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.25f, 2.5f, 3.0f,
    };

    std::vector<RECT> recorded;
    recorded.reserve(cases.size() * kDpiScales.size() * 8);

    std::size_t step_idx = 0;
    for (const SizeCase& sc : cases) {
        for (float scale : kDpiScales) {
            const bool maximized = (step_idx & 1u) != 0u;
            ++step_idx;

            const core::MainWindowLayout main_layout = ui::compute_win98_main_layout(
                sc.size, core::NoteFormat::Markdown, core::ChaptersVisibility::Expanded, maximized);

            check_visible_rect(_ctx, main_layout.title_bar, scale, recorded);
            check_visible_rect(_ctx, main_layout.left_panel, scale, recorded);
            check_visible_rect(_ctx, main_layout.left_splitter, scale, recorded);
            check_visible_rect(_ctx, main_layout.middle_panel, scale, recorded);
            check_visible_rect(_ctx, main_layout.chapters_splitter, scale, recorded);
            check_visible_rect(_ctx, main_layout.chapters_panel, scale, recorded);

            if (main_layout.show_left_panel) {
                check_horizontal_seam(_ctx, main_layout.left_panel, main_layout.left_splitter,
                                      scale, sc.is_integer);
                check_horizontal_seam(_ctx, main_layout.left_splitter, main_layout.middle_panel,
                                      scale, sc.is_integer);
            }
            if (main_layout.show_chapters_panel) {
                check_horizontal_seam(_ctx, main_layout.middle_panel,
                                      main_layout.chapters_splitter, scale, sc.is_integer);
                check_horizontal_seam(_ctx, main_layout.chapters_splitter,
                                      main_layout.chapters_panel, scale, sc.is_integer);
            }

            const core::PopOutWindowLayout popout_layout = ui::compute_win98_popout_layout(
                sc.size, core::NoteFormat::Markdown, core::ChaptersVisibility::Expanded, maximized);

            check_visible_rect(_ctx, popout_layout.title_bar, scale, recorded);
            check_visible_rect(_ctx, popout_layout.middle_panel, scale, recorded);
            check_visible_rect(_ctx, popout_layout.chapters_splitter, scale, recorded);
            check_visible_rect(_ctx, popout_layout.chapters_panel, scale, recorded);

            if (popout_layout.show_chapters_panel) {
                check_horizontal_seam(_ctx, popout_layout.middle_panel,
                                      popout_layout.chapters_splitter, scale, sc.is_integer);
                check_horizontal_seam(_ctx, popout_layout.chapters_splitter,
                                      popout_layout.chapters_panel, scale, sc.is_integer);
            }
        }
    }

    return recorded;
}

}  // namespace

TEST(Slice31_Theme, CoreDefaultsExactCollapseThresholdsDegeneratesAndColorBytes) {
    // Core LayoutMetrics defaults remain untouched.
    const core::LayoutMetrics defaults{};
    CHECK_EQ(defaults.title_bar_height, 32.0f);
    CHECK_EQ(defaults.left_panel_width, 240.0f);
    CHECK_EQ(defaults.chapters_panel_width, 220.0f);
    CHECK_EQ(defaults.min_middle_width, 280.0f);
    CHECK_EQ(defaults.splitter_thickness, 2.0f);

    // Restored Win98 chrome clears the 6px resize border.
    const ui::Theme& theme = ui::default_win98_theme();
    const ui::Win98ChromeMetrics restored_cm = ui::win98_chrome_metrics(false);
    CHECK(restored_cm.outer_inset_dip + restored_cm.button_pad_dip >= 6.0f);
    CHECK_EQ(theme.splitter_thickness_dip, 3.0f);
    CHECK_EQ(theme.window_opacity, 1.0f);

    // Typography heading_dip clamping.
    for (int level : {INT_MIN, -1, 0, 1}) {
        CHECK_EQ(theme.typography.heading_dip(level), 28.0f);
    }
    for (int level : {6, 7, INT_MAX}) {
        CHECK_EQ(theme.typography.heading_dip(level), 16.0f);
    }

    // to_d2d_color ignores high byte, preserves BGR -> RGB ordering, and sweeps all 3 channels.
    const D2D1_COLOR_F masked = ui::to_d2d_color(COLORREF{0x80112233});
    CHECK_EQ(masked.r, static_cast<float>(0x33) / 255.0f);
    CHECK_EQ(masked.g, static_cast<float>(0x22) / 255.0f);
    CHECK_EQ(masked.b, static_cast<float>(0x11) / 255.0f);
    CHECK_EQ(masked.a, 1.0f);

    const D2D1_COLOR_F invalid_color = ui::to_d2d_color(CLR_INVALID);
    CHECK_EQ(invalid_color.r, 1.0f);
    CHECK_EQ(invalid_color.g, 1.0f);
    CHECK_EQ(invalid_color.b, 1.0f);
    CHECK_EQ(invalid_color.a, 1.0f);

    for (int byte = 0; byte <= 255; ++byte) {
        const auto check_channel = [&](COLORREF c, int er, int eg, int eb) {
            const D2D1_COLOR_F d2d = ui::to_d2d_color(c);
            CHECK_EQ(d2d.a, 1.0f);
            CHECK(d2d.r >= 0.0f && d2d.r <= 1.0f);
            CHECK(d2d.g >= 0.0f && d2d.g <= 1.0f);
            CHECK(d2d.b >= 0.0f && d2d.b <= 1.0f);
            CHECK_EQ(std::lround(d2d.r * 255.0f), static_cast<long>(er));
            CHECK_EQ(std::lround(d2d.g * 255.0f), static_cast<long>(eg));
            CHECK_EQ(std::lround(d2d.b * 255.0f), static_cast<long>(eb));
        };
        check_channel(RGB(byte, 0, 0), byte, 0, 0);
        check_channel(RGB(0, byte, 0), 0, byte, 0);
        check_channel(RGB(0, 0, byte), 0, 0, byte);
    }

    // Parity with shifted core::compute_main_layout / core::compute_popout_layout.
    core::LayoutMetrics win98_metrics{};
    win98_metrics.title_bar_height = 19.0f;
    win98_metrics.splitter_thickness = 3.0f;
    const core::SizeDip client{960.0f, 640.0f};

    for (bool maximized : {false, true}) {
        const float inset = ui::win98_chrome_metrics(maximized).outer_inset_dip;
        const core::SizeDip inner{client.width - inset * 2.0f, client.height - inset * 2.0f};

        core::MainWindowLayout expected_main = core::compute_main_layout(
            inner, core::NoteFormat::Markdown, core::ChaptersVisibility::Expanded, win98_metrics);
        shift_non_empty(expected_main.title_bar, inset);
        expected_main.title_bar.height = std::min(expected_main.title_bar.height, 18.0f);
        shift_non_empty(expected_main.left_panel, inset);
        shift_non_empty(expected_main.left_splitter, inset);
        shift_non_empty(expected_main.middle_panel, inset);
        shift_non_empty(expected_main.chapters_splitter, inset);
        shift_non_empty(expected_main.chapters_panel, inset);

        const core::MainWindowLayout actual_main = ui::compute_win98_main_layout(
            client, core::NoteFormat::Markdown, core::ChaptersVisibility::Expanded, maximized);
        CHECK_EQ(actual_main.show_left_panel, expected_main.show_left_panel);
        CHECK_EQ(actual_main.show_chapters_panel, expected_main.show_chapters_panel);
        check_rect_dip_eq(_ctx, actual_main.title_bar, expected_main.title_bar);
        check_rect_dip_eq(_ctx, actual_main.left_panel, expected_main.left_panel);
        check_rect_dip_eq(_ctx, actual_main.left_splitter, expected_main.left_splitter);
        check_rect_dip_eq(_ctx, actual_main.middle_panel, expected_main.middle_panel);
        check_rect_dip_eq(_ctx, actual_main.chapters_splitter, expected_main.chapters_splitter);
        check_rect_dip_eq(_ctx, actual_main.chapters_panel, expected_main.chapters_panel);
        CHECK_EQ(actual_main.title_bar.height, 18.0f);
        CHECK_EQ(actual_main.title_bar.y + actual_main.title_bar.height + 1.0f,
                 actual_main.middle_panel.y);

        core::PopOutWindowLayout expected_popout = core::compute_popout_layout(
            inner, core::NoteFormat::Markdown, core::ChaptersVisibility::Expanded, win98_metrics);
        shift_non_empty(expected_popout.title_bar, inset);
        expected_popout.title_bar.height = std::min(expected_popout.title_bar.height, 18.0f);
        shift_non_empty(expected_popout.middle_panel, inset);
        shift_non_empty(expected_popout.chapters_splitter, inset);
        shift_non_empty(expected_popout.chapters_panel, inset);

        const core::PopOutWindowLayout actual_popout = ui::compute_win98_popout_layout(
            client, core::NoteFormat::Markdown, core::ChaptersVisibility::Expanded, maximized);
        CHECK_EQ(actual_popout.show_chapters_panel, expected_popout.show_chapters_panel);
        check_rect_dip_eq(_ctx, actual_popout.title_bar, expected_popout.title_bar);
        check_rect_dip_eq(_ctx, actual_popout.middle_panel, expected_popout.middle_panel);
        check_rect_dip_eq(_ctx, actual_popout.chapters_splitter, expected_popout.chapters_splitter);
        check_rect_dip_eq(_ctx, actual_popout.chapters_panel, expected_popout.chapters_panel);
        CHECK_EQ(actual_popout.title_bar.height, 18.0f);
        CHECK_EQ(actual_popout.title_bar.y + actual_popout.title_bar.height + 1.0f,
                 actual_popout.middle_panel.y);
    }

    // Exact eXperience11 Classic splitter = 3.0f collapse thresholds (.md, Expanded, height 400.0f).
    const auto main_at = [](float w, bool maximized) {
        return ui::compute_win98_main_layout(core::SizeDip{w, 400.0f}, core::NoteFormat::Markdown,
                                             core::ChaptersVisibility::Expanded, maximized);
    };
    const auto popout_at = [](float w, bool maximized) {
        return ui::compute_win98_popout_layout(core::SizeDip{w, 400.0f}, core::NoteFormat::Markdown,
                                               core::ChaptersVisibility::Expanded, maximized);
    };

    // Main restored (inset=4 -> 2*4=8): 530 vs 531 and 753 vs 754.
    CHECK(!main_at(530.0f, false).show_left_panel);
    {
        const core::MainWindowLayout m = main_at(531.0f, false);
        CHECK(m.show_left_panel);
        CHECK_EQ(m.left_splitter.width, 3.0f);
        CHECK_EQ(m.middle_panel.width, 280.0f);
        CHECK(!m.show_chapters_panel);
    }
    CHECK(!main_at(753.0f, false).show_chapters_panel);
    {
        const core::MainWindowLayout m = main_at(754.0f, false);
        CHECK(m.show_chapters_panel);
        CHECK_EQ(m.chapters_splitter.width, 3.0f);
        CHECK_EQ(m.chapters_panel.width, 220.0f);
    }

    // Main maximized (inset=0): 522 vs 523 and 745 vs 746.
    CHECK(!main_at(522.0f, true).show_left_panel);
    {
        const core::MainWindowLayout m = main_at(523.0f, true);
        CHECK(m.show_left_panel);
        CHECK_EQ(m.left_splitter.width, 3.0f);
        CHECK_EQ(m.middle_panel.width, 280.0f);
        CHECK(!m.show_chapters_panel);
    }
    CHECK(!main_at(745.0f, true).show_chapters_panel);
    {
        const core::MainWindowLayout m = main_at(746.0f, true);
        CHECK(m.show_chapters_panel);
        CHECK_EQ(m.chapters_splitter.width, 3.0f);
        CHECK_EQ(m.chapters_panel.width, 220.0f);
    }

    // Pop-Out restored (inset=4 -> 2*4=8): 510 vs 511.
    CHECK(!popout_at(510.0f, false).show_chapters_panel);
    {
        const core::PopOutWindowLayout p = popout_at(511.0f, false);
        CHECK(p.show_chapters_panel);
        CHECK_EQ(p.chapters_splitter.width, 3.0f);
        CHECK_EQ(p.middle_panel.width, 280.0f);
    }

    // Pop-Out maximized (inset=0): 502 vs 503.
    CHECK(!popout_at(502.0f, true).show_chapters_panel);
    {
        const core::PopOutWindowLayout p = popout_at(503.0f, true);
        CHECK(p.show_chapters_panel);
        CHECK_EQ(p.chapters_splitter.width, 3.0f);
        CHECK_EQ(p.middle_panel.width, 280.0f);
    }

    // Degenerate SizeDip inputs on restored Main (inset=4, title_bar_height=19).
    struct DegenerateCase {
        core::SizeDip size;
        float expected_empty_mid_y;
    };
    const std::array<DegenerateCase, 7> kDegenerates = {{
        {core::SizeDip{0.0f, 0.0f}, 0.0f},
        {core::SizeDip{-10.0f, -20.0f}, 0.0f},
        {core::SizeDip{std::numeric_limits<float>::quiet_NaN(), 400.0f}, 19.0f},
        {core::SizeDip{std::numeric_limits<float>::infinity(), 400.0f}, 19.0f},
        {core::SizeDip{6.0f, 6.0f}, 0.0f},
        {core::SizeDip{8.0f, 8.0f}, 0.0f},
        {core::SizeDip{8.0f, 9.0f}, 1.0f},
    }};
    for (const DegenerateCase& dc : kDegenerates) {
        const core::MainWindowLayout m = ui::compute_win98_main_layout(
            dc.size, core::NoteFormat::Markdown, core::ChaptersVisibility::Expanded, false);
        CHECK(!m.show_left_panel);
        CHECK(!m.show_chapters_panel);
        CHECK(m.title_bar.empty());
        CHECK(m.left_panel.empty());
        CHECK(m.left_splitter.empty());
        CHECK(m.middle_panel.empty());
        CHECK(m.chapters_splitter.empty());
        CHECK(m.chapters_panel.empty());
        CHECK_EQ(m.title_bar.x, 0.0f);
        CHECK_EQ(m.title_bar.y, 0.0f);
        check_rect_dip_eq(_ctx, m.left_panel, core::RectDip{0.0f, 0.0f, 0.0f, 0.0f});
        check_rect_dip_eq(_ctx, m.left_splitter, core::RectDip{0.0f, 0.0f, 0.0f, 0.0f});
        check_rect_dip_eq(_ctx, m.chapters_splitter, core::RectDip{0.0f, 0.0f, 0.0f, 0.0f});
        check_rect_dip_eq(_ctx, m.chapters_panel, core::RectDip{0.0f, 0.0f, 0.0f, 0.0f});
        CHECK_EQ(m.middle_panel.x, 0.0f);
        CHECK_EQ(m.middle_panel.y, dc.expected_empty_mid_y);
    }

    {
        const core::MainWindowLayout m9 = ui::compute_win98_main_layout(
            core::SizeDip{9.0f, 9.0f}, core::NoteFormat::Markdown,
            core::ChaptersVisibility::Expanded, false);
        check_rect_dip_eq(_ctx, m9.title_bar, core::RectDip{4.0f, 4.0f, 1.0f, 1.0f});
        CHECK(m9.middle_panel.empty());
    }
    {
        const core::MainWindowLayout m28 = ui::compute_win98_main_layout(
            core::SizeDip{9.0f, 28.0f}, core::NoteFormat::Markdown,
            core::ChaptersVisibility::Expanded, false);
        check_rect_dip_eq(_ctx, m28.title_bar, core::RectDip{4.0f, 4.0f, 1.0f, 18.0f});
        check_rect_dip_eq(_ctx, m28.middle_panel, core::RectDip{4.0f, 23.0f, 1.0f, 1.0f});
    }

    // Exact finite dip_to_px and to_win_rect conversions.
    CHECK_EQ(ui::dip_to_px(10.0f, 1.25f), 13);
    CHECK_EQ(ui::dip_to_px(10.0f, 1.5f), 15);
    check_rect_eq(_ctx, ui::to_win_rect(core::RectDip{4.0f, 4.0f, 100.0f, 18.0f}, 1.5f),
                  RECT{6, 6, 156, 33});
    check_rect_eq(_ctx, ui::to_win_rect(core::RectPx{10, 20, 30, 40}), RECT{10, 20, 40, 60});
}

TEST(Slice31_Theme, MultiDpiSeededLayoutsWatertightAndDeterministic) {
    constexpr std::uint32_t kSeed = 0x3174E3u;
    const std::vector<RECT> pass1 = run_seeded_layout_sweep(_ctx, kSeed);
    const std::vector<RECT> pass2 = run_seeded_layout_sweep(_ctx, kSeed);

    REQUIRE(pass1.size() == pass2.size());
    std::size_t mismatches = 0;
    for (std::size_t i = 0; i < pass1.size(); ++i) {
        if (!rects_equal(pass1[i], pass2[i])) {
            ++mismatches;
        }
    }
    CHECK_EQ(mismatches, std::size_t{0});
}

TEST(Slice31_Theme, DrawBevelAndHorizontalGradientPolarityGaplessZeroBleedAndZeroGdiLeak) {
    const ui::ThemePalette& pal = ui::default_win98_theme().palette;

    OffscreenSurface surface(140, 32);
    REQUIRE(surface.valid());
    surface.fill_sentinel(kSentinelMagenta);

    platform::UniqueGdiObject<HPEN> pen_hi(::CreatePen(PS_SOLID, 1, pal.highlight));
    platform::UniqueGdiObject<HPEN> pen_face(::CreatePen(PS_SOLID, 1, pal.chrome_face));
    platform::UniqueGdiObject<HPEN> pen_sh(::CreatePen(PS_SOLID, 1, pal.shadow));
    platform::UniqueGdiObject<HPEN> pen_dark(::CreatePen(PS_SOLID, 1, pal.dark_shadow));
    platform::UniqueGdiObject<HPEN> pen_sentinel(::CreatePen(PS_SOLID, 1, kSentinelPenColor));
    REQUIRE(static_cast<bool>(pen_hi));
    REQUIRE(static_cast<bool>(pen_face));
    REQUIRE(static_cast<bool>(pen_sh));
    REQUIRE(static_cast<bool>(pen_dark));
    REQUIRE(static_cast<bool>(pen_sentinel));

    ScopedPenSelect select_sentinel(surface.dc(), pen_sentinel.get());

    // Null DC and degenerate/inverted RECTs must be no-ops.
    // Note: 1px-wide/tall rects are degenerate for draw_bevel (< 2px) but valid for fill_horizontal_gradient.
    const std::array<RECT, 5> kBevelDegenerateRects = {{
        RECT{0, 0, 0, 0},
        RECT{2, 2, 3, 10},
        RECT{2, 2, 10, 3},
        RECT{10, 2, 5, 10},
        RECT{2, 10, 10, 5},
    }};
    const std::array<RECT, 5> kGradientDegenerateRects = {{
        RECT{0, 0, 0, 0},
        RECT{2, 2, 2, 10},
        RECT{2, 2, 10, 2},
        RECT{10, 2, 5, 10},
        RECT{2, 10, 10, 5},
    }};
    ui::draw_bevel(nullptr, RECT{2, 2, 10, 10}, true, pen_hi.get(), pen_face.get(), pen_sh.get(),
                   pen_dark.get());
    ui::fill_horizontal_gradient(nullptr, RECT{2, 2, 10, 10}, pal.title_active_left,
                                 pal.title_active_right);
    for (const RECT& rc : kBevelDegenerateRects) {
        ui::draw_bevel(surface.dc(), rc, true, pen_hi.get(), pen_face.get(), pen_sh.get(),
                       pen_dark.get());
        ui::draw_bevel(surface.dc(), rc, false, pen_hi.get(), pen_face.get(), pen_sh.get(),
                       pen_dark.get());
        CHECK(::GetCurrentObject(surface.dc(), OBJ_PEN) == pen_sentinel.get());
    }
    for (const RECT& rc : kGradientDegenerateRects) {
        ui::fill_horizontal_gradient(surface.dc(), rc, pal.title_active_left,
                                     pal.title_active_right);
        CHECK(::GetCurrentObject(surface.dc(), OBJ_PEN) == pen_sentinel.get());
    }
    surface.flush();
    CHECK(all_pixels_match(surface, kSentinelMagenta));

    // draw_bevel at 8x8 and 2x2 for sunken and raised polarities.
    const RECT sunken_8x8{2, 2, 10, 10};
    const RECT raised_8x8{14, 2, 22, 10};
    const RECT sunken_2x2{26, 2, 28, 4};
    const RECT raised_2x2{32, 2, 34, 4};

    ui::draw_bevel(surface.dc(), sunken_8x8, true, pen_hi.get(), pen_face.get(), pen_sh.get(),
                   pen_dark.get());
    CHECK(::GetCurrentObject(surface.dc(), OBJ_PEN) == pen_sentinel.get());
    ui::draw_bevel(surface.dc(), raised_8x8, false, pen_hi.get(), pen_face.get(), pen_sh.get(),
                   pen_dark.get());
    CHECK(::GetCurrentObject(surface.dc(), OBJ_PEN) == pen_sentinel.get());
    ui::draw_bevel(surface.dc(), sunken_2x2, true, pen_hi.get(), pen_face.get(), pen_sh.get(),
                   pen_dark.get());
    CHECK(::GetCurrentObject(surface.dc(), OBJ_PEN) == pen_sentinel.get());
    ui::draw_bevel(surface.dc(), raised_2x2, false, pen_hi.get(), pen_face.get(), pen_sh.get(),
                   pen_dark.get());
    CHECK(::GetCurrentObject(surface.dc(), OBJ_PEN) == pen_sentinel.get());

    surface.flush();
    check_bevel_8x8(_ctx, surface, sunken_8x8, true, pal);
    check_bevel_8x8(_ctx, surface, raised_8x8, false, pal);
    check_bevel_2x2(_ctx, surface, sunken_2x2, true, pal);
    check_bevel_2x2(_ctx, surface, raised_2x2, false, pal);

    // Horizontal gradient sweeps across narrow, boundary, and wide surfaces.
    struct GradientPair {
        COLORREF left;
        COLORREF right;
    };
    const std::array<GradientPair, 3> kPairs = {{
        {pal.title_active_left, pal.title_active_right},
        {pal.title_inactive_left, pal.title_inactive_right},
        {RGB(255, 255, 255), RGB(0, 0, 0)},
    }};

    OffscreenSurface grad_surface(200, 12);
    REQUIRE(grad_surface.valid());
    ScopedPenSelect select_grad_sentinel(grad_surface.dc(), pen_sentinel.get());

    constexpr std::array<int, 7> kNarrowWidths = {1, 2, 3, 63, 64, 65, 129};
    for (int width : kNarrowWidths) {
        for (const GradientPair& pair : kPairs) {
            verify_gradient_case(_ctx, grad_surface, pen_sentinel.get(), width, pair.left,
                                 pair.right);
        }
    }

    OffscreenSurface wide_surface(3844, 6);
    REQUIRE(wide_surface.valid());
    ScopedPenSelect select_wide_sentinel(wide_surface.dc(), pen_sentinel.get());

    constexpr std::array<int, 2> kWideWidths = {1920, 3840};
    for (int width : kWideWidths) {
        for (const GradientPair& pair : kPairs) {
            verify_gradient_case(_ctx, wide_surface, pen_sentinel.get(), width, pair.left,
                                 pair.right);
        }
    }

    // Warm up one pass, then verify zero GDI object leaks over 100 bevel + 100 gradient calls.
    ui::draw_bevel(surface.dc(), sunken_8x8, true, pen_hi.get(), pen_face.get(), pen_sh.get(),
                   pen_dark.get());
    ui::fill_horizontal_gradient(surface.dc(), RECT{40, 2, 120, 20}, pal.title_active_left,
                                 pal.title_active_right);
    surface.flush();

    const DWORD gdi_before = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    CHECK(gdi_before > 0);
    for (int i = 0; i < 100; ++i) {
        ui::draw_bevel(surface.dc(), sunken_8x8, (i % 2) == 0, pen_hi.get(), pen_face.get(),
                       pen_sh.get(), pen_dark.get());
        ui::fill_horizontal_gradient(surface.dc(), RECT{40, 2, 120, 20}, pal.title_active_left,
                                     pal.title_active_right);
    }
    surface.flush();
    const DWORD gdi_after = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    CHECK_EQ(gdi_after, gdi_before);
}

TEST(Slice31_Theme, DipToPxNonFiniteAndOverflowSanitization) {
    CHECK_EQ(ui::dip_to_px(std::numeric_limits<float>::quiet_NaN(), 1.0f), 0);
    CHECK_EQ(ui::dip_to_px(std::numeric_limits<float>::infinity(), 1.0f), 0);
    CHECK_EQ(ui::dip_to_px(-std::numeric_limits<float>::infinity(), 1.0f), 0);
    CHECK_EQ(ui::dip_to_px(16.0f, std::numeric_limits<float>::quiet_NaN()), 0);
    CHECK(ui::dip_to_px(1e10f, 1.0f) > 0);
    CHECK(ui::dip_to_px(-1e10f, 1.0f) < 0);
}
