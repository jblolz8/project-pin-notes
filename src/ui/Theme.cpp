#include "ui/Theme.hpp"

#include "core/NoteStore.hpp"
#include "platform/Utf8Win32.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

namespace pin_notes::ui {

namespace {

void shift_non_empty_rect(core::RectDip& r, float inset) noexcept {
    if (!r.empty()) {
        r.x += inset;
        r.y += inset;
    }
}

float clamp_panel_width_dip(float width_dip, int min_dip, int max_dip, int default_dip) noexcept {
    if (!std::isfinite(width_dip)) {
        return static_cast<float>(default_dip);
    }
    return std::clamp(width_dip, static_cast<float>(min_dip), static_cast<float>(max_dip));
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
    m.outer_inset_dip = maximized ? 0.0f : 4.0f;
    m.title_strip_dip = 18.0f;
    m.title_gap_dip = 1.0f;
    m.button_pad_dip = 2.0f;
    m.caption_height_dip = static_cast<int>(std::lround(m.outer_inset_dip + m.title_strip_dip));
    return m;
}

core::MainWindowLayout compute_win98_main_layout(core::SizeDip client_dip,
                                                 core::NoteFormat format,
                                                 core::ChaptersVisibility chapters,
                                                 bool maximized,
                                                 bool left_panel_collapsed,
                                                 float left_panel_width_dip,
                                                 float chapters_panel_width_dip) noexcept {
    const Win98ChromeMetrics cm = win98_chrome_metrics(maximized);
    const float inset = cm.outer_inset_dip;
    const core::SizeDip inner_dip{
        std::max(0.0f, client_dip.width - inset * 2.0f),
        std::max(0.0f, client_dip.height - inset * 2.0f),
    };

    core::LayoutMetrics metrics{};
    metrics.title_bar_height = cm.title_strip_dip + cm.title_gap_dip;
    metrics.splitter_thickness = default_win98_theme().splitter_thickness_dip;
    metrics.left_panel_width =
        left_panel_collapsed
            ? 0.0f
            : clamp_panel_width_dip(left_panel_width_dip, core::kMinLeftPanelWidthDip,
                                    core::kMaxLeftPanelWidthDip, core::kDefaultLeftPanelWidthDip);
    metrics.chapters_panel_width = clamp_panel_width_dip(
        chapters_panel_width_dip, core::kMinChaptersPanelWidthDip, core::kMaxChaptersPanelWidthDip,
        core::kDefaultChaptersPanelWidthDip);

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
                                                     bool maximized,
                                                     float chapters_panel_width_dip) noexcept {
    const Win98ChromeMetrics cm = win98_chrome_metrics(maximized);
    const float inset = cm.outer_inset_dip;
    const core::SizeDip inner_dip{
        std::max(0.0f, client_dip.width - inset * 2.0f),
        std::max(0.0f, client_dip.height - inset * 2.0f),
    };

    core::LayoutMetrics metrics{};
    metrics.title_bar_height = cm.title_strip_dip + cm.title_gap_dip;
    metrics.splitter_thickness = default_win98_theme().splitter_thickness_dip;
    metrics.chapters_panel_width = clamp_panel_width_dip(
        chapters_panel_width_dip, core::kMinChaptersPanelWidthDip, core::kMaxChaptersPanelWidthDip,
        core::kDefaultChaptersPanelWidthDip);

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

RECT compute_splitter_hit_rect_px(const core::RectDip& splitter_dip,
                                  float dpi_scale,
                                  int min_left_px,
                                  int max_right_px) noexcept {
    if (splitter_dip.empty() || !std::isfinite(dpi_scale) || dpi_scale <= 0.0f ||
        max_right_px <= min_left_px) {
        return RECT{};
    }
    const float center_x = splitter_dip.x + splitter_dip.width * 0.5f;
    const core::RectDip hit_dip{
        center_x - kSplitterHitWidthDip * 0.5f,
        splitter_dip.y,
        kSplitterHitWidthDip,
        splitter_dip.height,
    };
    RECT rc = to_win_rect(hit_dip, dpi_scale);
    rc.left = std::clamp<LONG>(rc.left, static_cast<LONG>(min_left_px),
                               static_cast<LONG>(max_right_px));
    rc.right = std::clamp<LONG>(rc.right, rc.left, static_cast<LONG>(max_right_px));
    return rc;
}

int compute_splitter_drag_width_dip(int client_width_px,
                                    float dpi_scale,
                                    bool maximized,
                                    int start_x_px,
                                    int current_x_px,
                                    int start_width_dip,
                                    float sign,
                                    float other_panel_plus_splitter_dip,
                                    int min_width_dip,
                                    int max_width_dip) noexcept {
    const int lo = std::min(min_width_dip, max_width_dip);
    const int hi = std::max(min_width_dip, max_width_dip);
    if (client_width_px <= 0 || !std::isfinite(dpi_scale) || dpi_scale <= 0.0f ||
        !std::isfinite(sign)) {
        return std::clamp(start_width_dip, lo, hi);
    }
    const double scale = static_cast<double>(dpi_scale);
    const Win98ChromeMetrics cm = win98_chrome_metrics(maximized);
    const double inner_w_dip =
        std::max(0.0, static_cast<double>(client_width_px) / scale -
                          static_cast<double>(cm.outer_inset_dip) * 2.0);
    const double split_w = static_cast<double>(default_win98_theme().splitter_thickness_dip);
    const double min_mid_w = static_cast<double>(core::LayoutMetrics{}.min_middle_width);
    const double other_w =
        (std::isfinite(other_panel_plus_splitter_dip) && other_panel_plus_splitter_dip > 0.0f)
            ? static_cast<double>(other_panel_plus_splitter_dip)
            : 0.0;
    const double raw_max_avail = inner_w_dip - min_mid_w - split_w - other_w;
    const double lo_d = static_cast<double>(lo);
    const double hi_d = static_cast<double>(hi);
    const double max_allowed_d = std::isfinite(raw_max_avail)
                                     ? std::clamp(std::floor(raw_max_avail), lo_d, hi_d)
                                     : ((raw_max_avail > 0.0) ? hi_d : lo_d);
    const int max_allowed = static_cast<int>(max_allowed_d);

    const double delta_px =
        static_cast<double>(current_x_px) - static_cast<double>(start_x_px);
    const double delta_dip = delta_px / scale;
    const double raw_candidate =
        static_cast<double>(start_width_dip) + static_cast<double>(sign) * delta_dip;
    if (!std::isfinite(raw_candidate)) {
        if (std::isnan(raw_candidate)) {
            return std::clamp(start_width_dip, lo, max_allowed);
        }
        return (raw_candidate > 0.0) ? max_allowed : lo;
    }
    const double clamped_candidate = std::clamp(std::round(raw_candidate), lo_d, max_allowed_d);
    return static_cast<int>(clamped_candidate);
}

std::array<ClassicCaptionButtonSpec, 6> compute_win98_caption_buttons(
    const core::RectDip& title_bar_dip,
    core::SizePx client_px,
    float dpi_scale,
    bool maximized,
    int resize_border_dip,
    core::LayerMode requested_layer) noexcept {
    std::array<ClassicCaptionButtonSpec, 6> buttons{};
    const float scale = (std::isfinite(dpi_scale) && dpi_scale > 0.0f) ? dpi_scale : 1.0f;
    const Win98ChromeMetrics cm = win98_chrome_metrics(maximized);

    const RECT title_rc = to_win_rect(title_bar_dip, scale);
    const std::int64_t title_top64 = static_cast<std::int64_t>(title_rc.top);
    const std::int64_t title_bottom64 = static_cast<std::int64_t>(title_rc.bottom);
    const std::int64_t title_h64 = std::max<std::int64_t>(0, title_bottom64 - title_top64);
    constexpr std::int64_t kMaxInt = static_cast<std::int64_t>((std::numeric_limits<int>::max)());
    const int title_top = static_cast<int>(title_rc.top);
    const int title_bottom = static_cast<int>(title_rc.bottom);
    const int title_h = static_cast<int>(std::min(title_h64, kMaxInt));
    const int pad = std::max(1, dip_to_px(cm.button_pad_dip, scale));
    const int max_btn_h = std::max(0, title_h - 2);
    const int btn_h = (max_btn_h > 0) ? std::min(max_btn_h, std::max(10, dip_to_px(14.0f, scale)))
                                      : 0;
    const int sys_w = std::max(12, dip_to_px(16.0f, scale));
    const int close_gap = std::max(2, dip_to_px(2.0f, scale));
    const int layer_gap = std::max(1, dip_to_px(1.0f, scale));
    const int layer_group_gap = std::max(4, dip_to_px(4.0f, scale));

    // Match core::hit_test_chrome's resize border thickness so restored caption buttons
    // never overlap HTTOP / HTRIGHT on fractional DPI scales (125%, 175%, 225%, 275%, etc.).
    const int max_dim = std::max(client_px.width, client_px.height);
    int border_px = 0;
    if (!maximized && resize_border_dip > 0 && max_dim > 0) {
        const int scaled_border = dip_to_px(static_cast<float>(resize_border_dip), scale);
        border_px = std::clamp(scaled_border, 1, max_dim);
    }

    int by = title_top + (title_h - btn_h + 1) / 2;
    if (!maximized && border_px > 0) {
        const int max_by = std::max(title_top, title_bottom - btn_h);
        by = std::min(std::max(by, border_px), max_by);
    }

    int cursor_x = static_cast<int>(title_rc.right) - pad;
    if (!maximized && border_px > 0 && client_px.width > 0) {
        cursor_x = std::min(cursor_x, client_px.width - border_px);
    }

    auto place_right = [&](std::size_t idx, int w, bool active, int gap_after) noexcept {
        cursor_x -= w;
        buttons[idx] = ClassicCaptionButtonSpec{
            core::RectPx{cursor_x, by, w, btn_h},
            active,
        };
        cursor_x -= gap_after;
    };

    place_right(5, sys_w, false, close_gap);                                        // Close
    place_right(4, sys_w, false, 0);                                                // Maximize
    place_right(3, sys_w, false, layer_group_gap);                                  // Minimize
    place_right(2, sys_w, requested_layer == core::LayerMode::DesktopPinned, layer_gap);
    place_right(1, sys_w, requested_layer == core::LayerMode::AlwaysOnTop, layer_gap);
    place_right(0, sys_w, requested_layer == core::LayerMode::Normal, 0);

    return buttons;
}

std::wstring_view win98_caption_button_tooltip(std::size_t index,
                                               bool zoomed,
                                               std::wstring_view close_text) noexcept {
    switch (index) {
        case 0:
            return L"Layer: Normal (Ctrl+Shift+L)";
        case 1:
            return L"Layer: Always on Top (Ctrl+Shift+L)";
        case 2:
            return L"Layer: Desktop-Pinned (Ctrl+Shift+L)";
        case 3:
            return L"Minimize";
        case 4:
            return zoomed ? L"Restore" : L"Maximize";
        case 5:
            return close_text;
        default:
            return {};
    }
}

void paint_win98_caption_buttons(HDC dc,
                                 const std::array<ClassicCaptionButtonSpec, 6>& buttons,
                                 int pressed_index,
                                 bool zoomed,
                                 float dpi_scale,
                                 const ThemePalette& palette,
                                 HBRUSH brush_chrome,
                                 HPEN pen_hi,
                                 HPEN pen_face,
                                 HPEN pen_sh,
                                 HPEN pen_dark) noexcept {
    if (dc == nullptr) {
        return;
    }

    for (std::size_t i = 0; i < buttons.size(); ++i) {
        const ClassicCaptionButtonSpec& btn = buttons[i];
        const RECT brc = to_win_rect(btn.rect);
        if (brc.right <= brc.left || brc.bottom <= brc.top) {
            continue;
        }
        const bool is_pressed = (pressed_index == static_cast<int>(i)) || btn.active;
        ::FillRect(dc, &brc, brush_chrome);
        draw_bevel(dc, brc, is_pressed, pen_hi, pen_face, pen_sh, pen_dark);

        RECT lrc = brc;
        if (is_pressed) {
            ::OffsetRect(&lrc, 1, 1);
        }

        switch (i) {
            case 0:
            case 1:
            case 2: {
                const RECT inner{lrc.left + 2, lrc.top + 2, lrc.right - 2, lrc.bottom - 2};
                const ClassicIcon icon = (i == 0) ? ClassicIcon::LayerNormal
                                       : (i == 1) ? ClassicIcon::LayerTop
                                                  : ClassicIcon::LayerDesktop;
                draw_pixel_icon(dc, inner, icon, palette.text_primary, dpi_scale,
                                palette.title_active_left);
                break;
            }
            case 3:
                draw_classic_caption_glyph(dc, lrc, ClassicCaptionGlyph::Minimize,
                                           palette.text_primary, dpi_scale);
                break;
            case 4:
                draw_classic_caption_glyph(
                    dc, lrc, zoomed ? ClassicCaptionGlyph::Restore : ClassicCaptionGlyph::Maximize,
                    palette.text_primary, dpi_scale);
                break;
            case 5:
                draw_classic_caption_glyph(dc, lrc, ClassicCaptionGlyph::Close,
                                           palette.text_primary, dpi_scale);
                break;
            default:
                break;
        }
    }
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

void draw_classic_window_frame(HDC dc,
                               const RECT& rc,
                               HPEN pen_face,
                               HPEN pen_hi,
                               HPEN pen_sh,
                               HPEN pen_frame_dark) noexcept {
    // Classic eXperience11 outer window frame polarity:
    //  outer TL=#D4D0C8, inner TL=#FFFFFF, inner BR=#808080, outer BR=#404040.
    draw_bevel(dc, rc, false, pen_face, pen_hi, pen_sh, pen_frame_dark);
}

void draw_win98_splitter_grip(HDC dc,
                              const RECT& rc,
                              HPEN pen_hi,
                              HPEN pen_sh) noexcept {
    if (dc == nullptr || rc.right - rc.left < 2 || rc.bottom - rc.top < 6) {
        return;
    }
    const int cx = static_cast<int>(rc.left) + static_cast<int>(rc.right - rc.left) / 2;
    const int x_sh = std::max<int>(static_cast<int>(rc.left), cx - 1);
    const int x_hi = std::min<int>(static_cast<int>(rc.right) - 1, x_sh + 1);
    const int y0 = static_cast<int>(rc.top) + 2;
    const int y1 = static_cast<int>(rc.bottom) - 2;
    if (y1 <= y0) {
        return;
    }

    HGDIOBJ old_pen = ::SelectObject(dc, pen_sh);
    ::MoveToEx(dc, x_sh, y0, nullptr);
    ::LineTo(dc, x_sh, y1);
    if (x_hi != x_sh) {
        ::SelectObject(dc, pen_hi);
        ::MoveToEx(dc, x_hi, y0, nullptr);
        ::LineTo(dc, x_hi, y1);
    }
    ::SelectObject(dc, old_pen);
}

void draw_classic_caption_glyph(HDC dc,
                                const RECT& rc,
                                ClassicCaptionGlyph glyph,
                                COLORREF color,
                                float dpi_scale) noexcept {
    if (dc == nullptr) {
        return;
    }
    const int inner_l = static_cast<int>(rc.left) + 2;
    const int inner_t = static_cast<int>(rc.top) + 2;
    const int inner_r = static_cast<int>(rc.right) - 2;
    const int inner_b = static_cast<int>(rc.bottom) - 2;
    const int iw = inner_r - inner_l;
    const int ih = inner_b - inner_t;
    if (iw <= 0 || ih <= 0) {
        return;
    }

    const float scale = (std::isfinite(dpi_scale) && dpi_scale > 0.0f) ? dpi_scale : 1.0f;
    const int max_u = std::clamp(std::min(iw / 8, ih / 7), 1,
                                 std::numeric_limits<int>::max() / 16);
    const int u = std::clamp(dip_to_px(1.0f, scale), 1, max_u);

    HBRUSH dc_brush = static_cast<HBRUSH>(::GetStockObject(DC_BRUSH));
    const COLORREF prev_color = ::SetDCBrushColor(dc, color);

    auto fill_clipped = [&](int x0, int y0, int x1, int y1) noexcept {
        RECT r{
            std::clamp(x0, inner_l, inner_r),
            std::clamp(y0, inner_t, inner_b),
            std::clamp(x1, inner_l, inner_r),
            std::clamp(y1, inner_t, inner_b),
        };
        if (r.right > r.left && r.bottom > r.top) {
            ::FillRect(dc, &r, dc_brush);
        }
    };

    switch (glyph) {
        case ClassicCaptionGlyph::Minimize: {
            const int w = std::min(iw, 6 * u);
            const int h = std::min(ih, 2 * u);
            const int x = inner_l + (iw - w) / 2;
            const int y = std::max(inner_t, inner_b - h - u);
            fill_clipped(x, y, x + w, y + h);
            break;
        }
        case ClassicCaptionGlyph::Maximize: {
            const int w = std::min(iw, 9 * u);
            const int h = std::min(ih, 8 * u);
            const int x = inner_l + (iw - w) / 2;
            const int y = inner_t + (ih - h) / 2;
            fill_clipped(x, y, x + w, y + 2 * u);           // Thick top bar
            fill_clipped(x, y + h - u, x + w, y + h);       // Bottom border
            fill_clipped(x, y, x + u, y + h);               // Left border
            fill_clipped(x + w - u, y, x + w, y + h);       // Right border
            break;
        }
        case ClassicCaptionGlyph::Restore: {
            const int fw = std::min(iw, 6 * u);
            const int fh = std::min(ih, 6 * u);
            const int off = std::min(2 * u, std::max(1, std::min(iw - fw, ih - fh)));
            const int total_w = fw + off;
            const int total_h = fh + off;
            const int fx = inner_l + (iw - total_w) / 2;
            const int by = inner_t + (ih - total_h) / 2;
            const int bx = fx + off;
            const int fy = by + off;

            // Back window (only non-occluded top-right segments).
            fill_clipped(bx, by, bx + fw, by + 2 * u);            // Back top bar
            fill_clipped(bx + fw - u, by, bx + fw, by + fh);      // Back right edge
            fill_clipped(fx + fw, by + fh - u, bx + fw, by + fh); // Back bottom stub
            fill_clipped(bx, by, bx + u, fy);                     // Back left stub

            // Front window (full hollow box with thick top bar).
            fill_clipped(fx, fy, fx + fw, fy + 2 * u);            // Front top bar
            fill_clipped(fx, fy + fh - u, fx + fw, fy + fh);      // Front bottom border
            fill_clipped(fx, fy, fx + u, fy + fh);                // Front left border
            fill_clipped(fx + fw - u, fy, fx + fw, fy + fh);      // Front right border
            break;
        }
        case ClassicCaptionGlyph::Close: {
            const int gw = 8 * u;
            const int gh = 7 * u;
            const int x = inner_l + (iw - gw) / 2;
            const int y = inner_t + (ih - gh) / 2;
            for (int row = 0; row < 7; ++row) {
                const int ry = y + row * u;
                fill_clipped(x + row * u, ry, x + (row + 2) * u, ry + u);
                fill_clipped(x + (6 - row) * u, ry, x + (8 - row) * u, ry + u);
            }
            break;
        }
    }

    ::SetDCBrushColor(dc, prev_color);
}

void draw_pixel_icon(HDC dc,
                     const RECT& rc,
                     ClassicIcon icon,
                     COLORREF primary_ink,
                     float dpi_scale,
                     COLORREF accent_color) noexcept {
    if (dc == nullptr) {
        return;
    }
    const std::int64_t rw64 = static_cast<std::int64_t>(rc.right) - static_cast<std::int64_t>(rc.left);
    const std::int64_t rh64 = static_cast<std::int64_t>(rc.bottom) - static_cast<std::int64_t>(rc.top);
    if (rw64 <= 0 || rh64 <= 0) {
        return;
    }
    constexpr std::int64_t kMaxInt = static_cast<std::int64_t>((std::numeric_limits<int>::max)());
    const int rw = static_cast<int>(std::min(rw64, kMaxInt));
    const int rh = static_cast<int>(std::min(rh64, kMaxInt));

    static constexpr const char* kLayerNormal[9] = {
        "...######.",
        "...#....#.",
        ".######.#.",
        ".#....#.#.",
        ".#....###.",
        ".#....#...",
        ".######...",
        "..........",
        "..........",
    };
    static constexpr const char* kLayerTop[9] = {
        ".########.",
        "..........",
        "....##....",
        "...####...",
        "..######..",
        "....##....",
        "....##....",
        "....##....",
        "..........",
    };
    static constexpr const char* kLayerDesktop[9] = {
        ".########.",
        ".#bbbbbb#.",
        ".#b....b#.",
        ".#b....b#.",
        ".########.",
        "....##....",
        "..######..",
        "..........",
        "..........",
    };
    static constexpr const char* kSearch[12] = {
        "............",
        "...####.....",
        "..#....#....",
        ".#......#...",
        ".#......#...",
        ".#......#...",
        "..#....#....",
        "...####.#...",
        "........##..",
        ".........##.",
        "..........#.",
        "............",
    };
    static constexpr const char* kEditPencil[12] = {
        "............",
        "........##..",
        ".......####.",
        "......##.##.",
        ".....##.##..",
        "....##.##...",
        "...##.##....",
        "..##.##.....",
        "..####......",
        ".###........",
        ".##.........",
        "............",
    };
    static constexpr const char* kViewPage[12] = {
        "..#######...",
        "..#.....##..",
        "..#.##...#..",
        "..#......#..",
        "..#.####.#..",
        "..#......#..",
        "..#.####.#..",
        "..#......#..",
        "..#.##...#..",
        "..#......#..",
        "..########..",
        "............",
    };
    static constexpr const char* kLeftPanel[12] = {
        "............",
        ".##########.",
        ".#bb#.....#.",
        ".#bb#..#..#.",
        ".#bb#.#...#.",
        ".#bb#..#..#.",
        ".#bb#.....#.",
        ".#bb#.....#.",
        ".#bb#.....#.",
        ".##########.",
        "............",
        "............",
    };
    static constexpr const char* kChapters[12] = {
        "............",
        ".#########..",
        ".#########..",
        "............",
        "...#######..",
        "...#######..",
        "............",
        ".....#####..",
        ".....#####..",
        "............",
        "...#######..",
        "............",
    };
    static constexpr const char* kLockOpen[10] = {
        "....####..",
        "...#....#.",
        "........#.",
        ".########.",
        ".#......#.",
        ".#..##..#.",
        ".#......#.",
        ".########.",
        "..........",
        "..........",
    };
    static constexpr const char* kLockClosed[10] = {
        "...####...",
        "..#....#..",
        "..#....#..",
        ".########.",
        ".###..###.",
        ".###..###.",
        ".########.",
        ".########.",
        "..........",
        "..........",
    };

    const char* const* rows = nullptr;
    int grid_w = 0;
    int grid_h = 0;
    switch (icon) {
        case ClassicIcon::LayerNormal:
            rows = kLayerNormal;
            grid_w = 10;
            grid_h = 9;
            break;
        case ClassicIcon::LayerTop:
            rows = kLayerTop;
            grid_w = 10;
            grid_h = 9;
            break;
        case ClassicIcon::LayerDesktop:
            rows = kLayerDesktop;
            grid_w = 10;
            grid_h = 9;
            break;
        case ClassicIcon::Search:
            rows = kSearch;
            grid_w = 12;
            grid_h = 12;
            break;
        case ClassicIcon::EditPencil:
            rows = kEditPencil;
            grid_w = 12;
            grid_h = 12;
            break;
        case ClassicIcon::ViewPage:
            rows = kViewPage;
            grid_w = 12;
            grid_h = 12;
            break;
        case ClassicIcon::LeftPanel:
            rows = kLeftPanel;
            grid_w = 12;
            grid_h = 12;
            break;
        case ClassicIcon::Chapters:
            rows = kChapters;
            grid_w = 12;
            grid_h = 12;
            break;
        case ClassicIcon::LockOpen:
            rows = kLockOpen;
            grid_w = 10;
            grid_h = 10;
            break;
        case ClassicIcon::LockClosed:
            rows = kLockClosed;
            grid_w = 10;
            grid_h = 10;
            break;
    }
    if (rows == nullptr || grid_w <= 0 || grid_h <= 0) {
        return;
    }

    const float scale = (std::isfinite(dpi_scale) && dpi_scale > 0.0f) ? dpi_scale : 1.0f;
    const int max_u = std::clamp(std::min(rw / grid_w, rh / grid_h), 1,
                                 std::numeric_limits<int>::max() / 16);
    const int u = std::clamp(dip_to_px(1.0f, scale), 1, max_u);

    const int draw_w = grid_w * u;
    const int draw_h = grid_h * u;
    const int origin_x = static_cast<int>(rc.left) + (rw - draw_w) / 2;
    const int origin_y = static_cast<int>(rc.top) + (rh - draw_h) / 2;

    HBRUSH dc_brush = static_cast<HBRUSH>(::GetStockObject(DC_BRUSH));
    const COLORREF prev_color = ::SetDCBrushColor(dc, primary_ink);
    COLORREF active_color = primary_ink;

    for (int y = 0; y < grid_h; ++y) {
        const int py0 = std::clamp(origin_y + y * u, static_cast<int>(rc.top),
                                   static_cast<int>(rc.bottom));
        const int py1 = std::clamp(origin_y + (y + 1) * u, static_cast<int>(rc.top),
                                   static_cast<int>(rc.bottom));
        if (py1 <= py0) {
            continue;
        }
        const char* row = rows[y];
        int x = 0;
        while (x < grid_w) {
            const char ch = row[x];
            if (ch != '#' && ch != 'b') {
                ++x;
                continue;
            }
            int run_end = x + 1;
            while (run_end < grid_w && row[run_end] == ch) {
                ++run_end;
            }
            const COLORREF target_color = (ch == 'b') ? accent_color : primary_ink;
            if (target_color != active_color) {
                ::SetDCBrushColor(dc, target_color);
                active_color = target_color;
            }
            const int px0 = std::clamp(origin_x + x * u, static_cast<int>(rc.left),
                                       static_cast<int>(rc.right));
            const int px1 = std::clamp(origin_x + run_end * u, static_cast<int>(rc.left),
                                       static_cast<int>(rc.right));
            if (px1 > px0) {
                const RECT fill_rc{px0, py0, px1, py1};
                ::FillRect(dc, &fill_rc, dc_brush);
            }
            x = run_end;
        }
    }

    ::SetDCBrushColor(dc, prev_color);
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

void draw_note_display_title(HDC dc,
                             const RECT& rc,
                             const core::NoteRecord* rec,
                             HFONT primary_font,
                             HFONT secondary_font,
                             COLORREF primary_ink,
                             COLORREF secondary_ink,
                             std::wstring_view empty_fallback) noexcept {
    if (dc == nullptr || rc.right <= rc.left || rc.bottom <= rc.top) {
        return;
    }

    std::wstring primary_w;
    std::wstring secondary_w;
    std::wstring suffix_w;
    if (rec != nullptr) {
        const core::NoteDisplayTitle parts = core::format_note_display_title(*rec);
        if (auto conv = platform::utf8_to_wide(parts.primary); conv.has_value() && !conv->empty()) {
            primary_w = std::move(*conv);
        } else {
            primary_w = L"Untitled";
        }
        if (!parts.secondary.empty()) {
            if (auto conv_sec = platform::utf8_to_wide(parts.secondary);
                conv_sec.has_value() && !conv_sec->empty()) {
                secondary_w.reserve(conv_sec->size() + 1u);
                secondary_w.push_back(L' ');
                secondary_w.append(*conv_sec);
            }
        }
        if (rec->sync.dirty) {
            suffix_w += L" *";
        }
        if (rec->sync.missing) {
            suffix_w += L" [Missing]";
        }
    } else {
        primary_w.assign(empty_fallback);
    }

    HGDIOBJ prev_font =
        (primary_font != nullptr) ? ::SelectObject(dc, primary_font) : nullptr;
    const COLORREF prev_color = ::SetTextColor(dc, primary_ink);
    constexpr UINT kDrawFlags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;

    if (secondary_w.empty()) {
        RECT draw_rc = rc;
        if (suffix_w.empty()) {
            ::DrawTextW(dc, primary_w.c_str(), static_cast<int>(primary_w.size()), &draw_rc,
                        kDrawFlags);
        } else {
            std::wstring full_w;
            full_w.reserve(primary_w.size() + suffix_w.size());
            full_w.append(primary_w);
            full_w.append(suffix_w);
            ::DrawTextW(dc, full_w.c_str(), static_cast<int>(full_w.size()), &draw_rc, kDrawFlags);
        }
    } else {
        SIZE suf_sz{};
        if (!suffix_w.empty()) {
            ::GetTextExtentPoint32W(dc, suffix_w.c_str(), static_cast<int>(suffix_w.size()),
                                    &suf_sz);
        }
        const int avail_w = static_cast<int>(rc.right - rc.left);
        const int reserve_suf_w =
            (!suffix_w.empty() && avail_w > static_cast<int>(suf_sz.cx) + 16)
                ? static_cast<int>(suf_sz.cx)
                : 0;
        const LONG body_right = rc.right - reserve_suf_w;

        SIZE pri_sz{};
        ::GetTextExtentPoint32W(dc, primary_w.c_str(), static_cast<int>(primary_w.size()), &pri_sz);
        RECT pri_rc{rc.left, rc.top, body_right, rc.bottom};
        ::DrawTextW(dc, primary_w.c_str(), static_cast<int>(primary_w.size()), &pri_rc, kDrawFlags);

        LONG cursor_x = std::min<LONG>(body_right, rc.left + pri_sz.cx);
        if (cursor_x < body_right) {
            if (secondary_font != nullptr && secondary_font != primary_font) {
                ::SelectObject(dc, secondary_font);
            }
            ::SetTextColor(dc, secondary_ink);
            SIZE sec_sz{};
            ::GetTextExtentPoint32W(dc, secondary_w.c_str(), static_cast<int>(secondary_w.size()),
                                    &sec_sz);
            RECT sec_rc{cursor_x, rc.top, body_right, rc.bottom};
            ::DrawTextW(dc, secondary_w.c_str(), static_cast<int>(secondary_w.size()), &sec_rc,
                        kDrawFlags);
            cursor_x = std::min<LONG>(body_right, cursor_x + sec_sz.cx);
            if (primary_font != nullptr && secondary_font != primary_font) {
                ::SelectObject(dc, primary_font);
            }
            ::SetTextColor(dc, primary_ink);
        }
        if (!suffix_w.empty() && cursor_x < rc.right) {
            RECT suf_rc{cursor_x, rc.top, rc.right, rc.bottom};
            ::DrawTextW(dc, suffix_w.c_str(), static_cast<int>(suffix_w.size()), &suf_rc,
                        kDrawFlags);
        }
    }

    ::SetTextColor(dc, prev_color);
    if (prev_font != nullptr) {
        ::SelectObject(dc, prev_font);
    }
}

}  // namespace pin_notes::ui
