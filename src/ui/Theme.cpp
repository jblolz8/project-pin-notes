#include "ui/Theme.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace pin_notes::ui {

namespace {

void shift_non_empty_rect(core::RectDip& r, float inset) noexcept {
    if (!r.empty()) {
        r.x += inset;
        r.y += inset;
    }
}

}  // namespace

const Theme& default_win98_theme() noexcept {
    static const Theme kDefaultTheme{};
    return kDefaultTheme;
}

D2D1_COLOR_F to_d2d_color(COLORREF color) noexcept {
    return D2D1_COLOR_F{
        static_cast<float>(GetRValue(color)) / 255.0f,
        static_cast<float>(GetGValue(color)) / 255.0f,
        static_cast<float>(GetBValue(color)) / 255.0f,
        1.0f,
    };
}

Win98ChromeMetrics win98_chrome_metrics(bool maximized) noexcept {
    Win98ChromeMetrics m{};
    m.outer_inset_dip = maximized ? 0.0f : 5.0f;
    m.title_strip_dip = 22.0f;
    m.title_gap_dip = 2.0f;
    m.button_pad_dip = 2.0f;
    m.caption_height_dip = static_cast<int>(std::lround(m.outer_inset_dip + m.title_strip_dip));
    return m;
}

core::MainWindowLayout compute_win98_main_layout(core::SizeDip client_dip,
                                                 core::NoteFormat format,
                                                 core::ChaptersVisibility chapters,
                                                 bool maximized) noexcept {
    const Win98ChromeMetrics cm = win98_chrome_metrics(maximized);
    const float inset = cm.outer_inset_dip;
    const core::SizeDip inner_dip{
        std::max(0.0f, client_dip.width - inset * 2.0f),
        std::max(0.0f, client_dip.height - inset * 2.0f),
    };

    core::LayoutMetrics metrics{};
    metrics.title_bar_height = cm.title_strip_dip + cm.title_gap_dip;
    metrics.splitter_thickness = default_win98_theme().splitter_thickness_dip;

    core::MainWindowLayout layout =
        core::compute_main_layout(inner_dip, format, chapters, metrics);

    shift_non_empty_rect(layout.title_bar, inset);
    layout.title_bar.height = std::min(layout.title_bar.height, cm.title_strip_dip);
    shift_non_empty_rect(layout.left_panel, inset);
    shift_non_empty_rect(layout.left_splitter, inset);
    shift_non_empty_rect(layout.middle_panel, inset);
    shift_non_empty_rect(layout.chapters_splitter, inset);
    shift_non_empty_rect(layout.chapters_panel, inset);
    return layout;
}

core::PopOutWindowLayout compute_win98_popout_layout(core::SizeDip client_dip,
                                                     core::NoteFormat format,
                                                     core::ChaptersVisibility chapters,
                                                     bool maximized) noexcept {
    const Win98ChromeMetrics cm = win98_chrome_metrics(maximized);
    const float inset = cm.outer_inset_dip;
    const core::SizeDip inner_dip{
        std::max(0.0f, client_dip.width - inset * 2.0f),
        std::max(0.0f, client_dip.height - inset * 2.0f),
    };

    core::LayoutMetrics metrics{};
    metrics.title_bar_height = cm.title_strip_dip + cm.title_gap_dip;
    metrics.splitter_thickness = default_win98_theme().splitter_thickness_dip;

    core::PopOutWindowLayout layout =
        core::compute_popout_layout(inner_dip, format, chapters, metrics);

    shift_non_empty_rect(layout.title_bar, inset);
    layout.title_bar.height = std::min(layout.title_bar.height, cm.title_strip_dip);
    shift_non_empty_rect(layout.middle_panel, inset);
    shift_non_empty_rect(layout.chapters_splitter, inset);
    shift_non_empty_rect(layout.chapters_panel, inset);
    return layout;
}

int dip_to_px(float dip, float dpi_scale) noexcept {
    const double scaled = static_cast<double>(dip) * static_cast<double>(dpi_scale);
    if (!std::isfinite(scaled)) {
        return 0;
    }
    const double rounded = std::round(scaled);
    constexpr double kMinInt = static_cast<double>(std::numeric_limits<int>::min() + 1);
    constexpr double kMaxInt = static_cast<double>(std::numeric_limits<int>::max());
    if (rounded >= kMaxInt) {
        return std::numeric_limits<int>::max();
    }
    if (rounded <= kMinInt) {
        return std::numeric_limits<int>::min() + 1;
    }
    return static_cast<int>(rounded);
}

RECT to_win_rect(const core::RectDip& r, float dpi_scale) noexcept {
    const int left = dip_to_px(r.x, dpi_scale);
    const int top = dip_to_px(r.y, dpi_scale);
    const int right = dip_to_px(r.x + r.width, dpi_scale);
    const int bottom = dip_to_px(r.y + r.height, dpi_scale);
    return RECT{left, top, right, bottom};
}

RECT to_win_rect(const core::RectPx& r) noexcept {
    return RECT{r.x, r.y, r.x + r.width, r.y + r.height};
}

void draw_bevel(HDC dc,
                const RECT& rc,
                bool sunken,
                HPEN pen_hi,
                HPEN pen_face,
                HPEN pen_sh,
                HPEN pen_dark) noexcept {
    if (dc == nullptr || rc.right - rc.left < 2 || rc.bottom - rc.top < 2) {
        return;
    }

    // Authentic Win98 3D bevel polarity:
    //  - EDGE_SUNKEN: outer TL=#808080, inner TL=#000000, outer BR=#FFFFFF, inner BR=#D4D0C8
    //  - EDGE_RAISED: outer TL=#FFFFFF, inner TL=#D4D0C8, outer BR=#000000, inner BR=#808080
    HGDIOBJ old_pen = ::SelectObject(dc, sunken ? pen_sh : pen_hi);
    ::MoveToEx(dc, rc.left, rc.bottom - 1, nullptr);
    ::LineTo(dc, rc.left, rc.top);
    ::LineTo(dc, rc.right - 1, rc.top);

    ::SelectObject(dc, sunken ? pen_hi : pen_dark);
    ::MoveToEx(dc, rc.right - 1, rc.top, nullptr);
    ::LineTo(dc, rc.right - 1, rc.bottom - 1);
    ::LineTo(dc, rc.left - 1, rc.bottom - 1);

    if (rc.right - rc.left >= 4 && rc.bottom - rc.top >= 4) {
        ::SelectObject(dc, sunken ? pen_dark : pen_face);
        ::MoveToEx(dc, rc.left + 1, rc.bottom - 2, nullptr);
        ::LineTo(dc, rc.left + 1, rc.top + 1);
        ::LineTo(dc, rc.right - 2, rc.top + 1);

        ::SelectObject(dc, sunken ? pen_face : pen_sh);
        ::MoveToEx(dc, rc.right - 2, rc.top + 1, nullptr);
        ::LineTo(dc, rc.right - 2, rc.bottom - 2);
        ::LineTo(dc, rc.left, rc.bottom - 2);
    }

    ::SelectObject(dc, old_pen);
}

void fill_horizontal_gradient(HDC dc,
                              const RECT& rc,
                              COLORREF left_color,
                              COLORREF right_color) noexcept {
    const int width = static_cast<int>(rc.right - rc.left);
    if (dc == nullptr || width <= 0 || rc.bottom <= rc.top) {
        return;
    }

    const int steps = std::min(width, 64);
    const int denom = std::max(1, steps - 1);
    HBRUSH dc_brush = static_cast<HBRUSH>(::GetStockObject(DC_BRUSH));

    const int r0 = GetRValue(left_color);
    const int g0 = GetGValue(left_color);
    const int b0 = GetBValue(left_color);
    const int r1 = GetRValue(right_color);
    const int g1 = GetGValue(right_color);
    const int b1 = GetBValue(right_color);

    for (int i = 0; i < steps; ++i) {
        const int x0 = rc.left + (i * width) / steps;
        const int x1 = rc.left + ((i + 1) * width) / steps;
        if (x1 <= x0) {
            continue;
        }
        const BYTE r = static_cast<BYTE>(r0 + ((r1 - r0) * i) / denom);
        const BYTE g = static_cast<BYTE>(g0 + ((g1 - g0) * i) / denom);
        const BYTE b = static_cast<BYTE>(b0 + ((b1 - b0) * i) / denom);
        ::SetDCBrushColor(dc, RGB(r, g, b));
        const RECT band{x0, rc.top, x1, rc.bottom};
        ::FillRect(dc, &band, dc_brush);
    }
}

}  // namespace pin_notes::ui
