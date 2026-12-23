#include "core/LayoutModel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pin_notes::core {

namespace {

float sanitize_non_negative(float value) noexcept {
    return (std::isfinite(value) && value > 0.0f) ? value : 0.0f;
}

float sanitize_dpi_scale(float dpi_scale) noexcept {
    return (std::isfinite(dpi_scale) && dpi_scale > 0.0f) ? dpi_scale : 1.0f;
}

int scale_dip_to_px(int dip, float dpi_scale, int clamp_max) noexcept {
    if (dip <= 0 || clamp_max <= 0) {
        return 0;
    }
    const double scaled = std::round(static_cast<double>(dip) * static_cast<double>(dpi_scale));
    if (!std::isfinite(scaled) || scaled >= static_cast<double>(clamp_max)) {
        return clamp_max;
    }
    if (scaled < 1.0) {
        return 1;
    }
    return static_cast<int>(scaled);
}

bool contains_px(const RectPx& rect, PointPx pt) noexcept {
    if (rect.width <= 0 || rect.height <= 0) {
        return false;
    }
    const std::int64_t x0 = rect.x;
    const std::int64_t y0 = rect.y;
    const std::int64_t x1 = x0 + static_cast<std::int64_t>(rect.width);
    const std::int64_t y1 = y0 + static_cast<std::int64_t>(rect.height);
    return pt.x >= x0 && pt.x < x1 && pt.y >= y0 && pt.y < y1;
}

float safe_span_width(float start, float end) noexcept {
    if (end <= start) {
        return 0.0f;
    }
    float span = end - start;
    if (start + span > end) {
        span = std::nextafter(span, 0.0f);
    }
    return span > 0.0f ? span : 0.0f;
}

bool is_markdown_format(NoteFormat format) noexcept {
    switch (format) {
        case NoteFormat::Markdown:
            return true;
        case NoteFormat::PlainText:
            return false;
    }
    return false;
}

bool is_chapters_expanded(ChaptersVisibility chapters) noexcept {
    switch (chapters) {
        case ChaptersVisibility::Expanded:
            return true;
        case ChaptersVisibility::Collapsed:
            return false;
    }
    return false;
}

}  // namespace

ChromeHitZone hit_test_chrome(SizePx window_size,
                              PointPx local_pt,
                              const ChromeHitConfig& config,
                              std::span<const RectPx> interactive_caption_rects) noexcept {
    if (window_size.width <= 0 || window_size.height <= 0) {
        return ChromeHitZone::None;
    }
    if (local_pt.x < 0 || local_pt.y < 0 || local_pt.x >= window_size.width ||
        local_pt.y >= window_size.height) {
        return ChromeHitZone::None;
    }

    const float dpi = sanitize_dpi_scale(config.dpi_scale);
    const int max_dim = std::max(window_size.width, window_size.height);
    const int border_px = scale_dip_to_px(config.resize_border_dip, dpi, max_dim);
    const int caption_px = scale_dip_to_px(config.caption_height_dip, dpi, window_size.height);

    if (!config.maximized && border_px > 0) {
        const bool on_left = local_pt.x < border_px;
        const bool on_right = static_cast<std::int64_t>(local_pt.x) >=
                              static_cast<std::int64_t>(window_size.width) -
                                  static_cast<std::int64_t>(border_px);
        const bool on_top = local_pt.y < border_px;
        const bool on_bottom = static_cast<std::int64_t>(local_pt.y) >=
                               static_cast<std::int64_t>(window_size.height) -
                                   static_cast<std::int64_t>(border_px);

        if (on_top && on_left) {
            return ChromeHitZone::TopLeft;
        }
        if (on_top && on_right) {
            return ChromeHitZone::TopRight;
        }
        if (on_bottom && on_left) {
            return ChromeHitZone::BottomLeft;
        }
        if (on_bottom && on_right) {
            return ChromeHitZone::BottomRight;
        }
        if (on_left) {
            return ChromeHitZone::Left;
        }
        if (on_right) {
            return ChromeHitZone::Right;
        }
        if (on_top) {
            return ChromeHitZone::Top;
        }
        if (on_bottom) {
            return ChromeHitZone::Bottom;
        }
    }

    if (local_pt.y < caption_px) {
        for (const RectPx& rect : interactive_caption_rects) {
            if (contains_px(rect, local_pt)) {
                return ChromeHitZone::Client;
            }
        }
        return ChromeHitZone::Caption;
    }

    return ChromeHitZone::Client;
}

MainWindowLayout compute_main_layout(SizeDip client_size,
                                     NoteFormat format,
                                     ChaptersVisibility chapters,
                                     const LayoutMetrics& metrics) noexcept {
    MainWindowLayout layout{};

    const bool is_markdown = is_markdown_format(format);
    const bool chapters_expanded = is_chapters_expanded(chapters);

    const float width = sanitize_non_negative(client_size.width);
    const float height = sanitize_non_negative(client_size.height);
    const float title_h = std::min(sanitize_non_negative(metrics.title_bar_height), height);
    const float content_y = title_h;
    const float content_h = safe_span_width(content_y, height);
    const float left_w = sanitize_non_negative(metrics.left_panel_width);
    const float chapters_w = sanitize_non_negative(metrics.chapters_panel_width);
    const float min_mid_w = sanitize_non_negative(metrics.min_middle_width);
    const float split_w = sanitize_non_negative(metrics.splitter_thickness);

    layout.title_bar = RectDip{0.0f, 0.0f, width, title_h};

    const double w_d = static_cast<double>(width);
    const double left_total_d = static_cast<double>(left_w) + static_cast<double>(split_w);
    const double chapters_total_d = static_cast<double>(chapters_w) + static_cast<double>(split_w);
    const double min_mid_d = static_cast<double>(min_mid_w);

    bool show_left = (left_w > 0.0f) && (w_d >= left_total_d + min_mid_d);
    float x1 = show_left ? left_w : 0.0f;
    float x2 = show_left ? static_cast<float>(left_total_d) : 0.0f;
    if (show_left && (x2 > width || safe_span_width(x2, width) < min_mid_w)) {
        show_left = false;
        x1 = 0.0f;
        x2 = 0.0f;
    }

    const bool left_collapsed_for_width = (left_w > 0.0f) && !show_left;
    bool show_chapters = is_markdown && chapters_expanded && (chapters_w > 0.0f) &&
                         !left_collapsed_for_width &&
                         (w_d - static_cast<double>(x2) >= chapters_total_d + min_mid_d);
    float x4 = show_chapters ? static_cast<float>(w_d - static_cast<double>(chapters_w)) : width;
    float x3 = show_chapters ? static_cast<float>(w_d - chapters_total_d) : width;
    float chap_w = show_chapters ? safe_span_width(x4, width) : 0.0f;
    float mid_w = safe_span_width(x2, x3);
    if (show_chapters &&
        (x3 < x2 || x4 < x3 || x4 > width || chap_w <= 0.0f || mid_w < min_mid_w)) {
        show_chapters = false;
        x3 = width;
        x4 = width;
        chap_w = 0.0f;
        mid_w = safe_span_width(x2, width);
    }

    layout.show_left_panel = show_left;
    layout.show_chapters_panel = show_chapters;

    if (show_left) {
        layout.left_panel = RectDip{0.0f, content_y, x1, content_h};
        const float left_split_w = safe_span_width(x1, x2);
        if (left_split_w > 0.0f) {
            layout.left_splitter = RectDip{x1, content_y, left_split_w, content_h};
        }
    }

    layout.middle_panel = RectDip{x2, content_y, mid_w, content_h};

    if (show_chapters) {
        const float chap_split_w = safe_span_width(x3, x4);
        if (chap_split_w > 0.0f) {
            layout.chapters_splitter = RectDip{x3, content_y, chap_split_w, content_h};
        }
        layout.chapters_panel = RectDip{x4, content_y, chap_w, content_h};
    }

    return layout;
}

PopOutWindowLayout compute_popout_layout(SizeDip client_size,
                                         NoteFormat format,
                                         ChaptersVisibility chapters,
                                         const LayoutMetrics& metrics) noexcept {
    LayoutMetrics popout_metrics = metrics;
    popout_metrics.left_panel_width = 0.0f;
    const MainWindowLayout main =
        compute_main_layout(client_size, format, chapters, popout_metrics);
    return PopOutWindowLayout{
        main.title_bar,
        main.middle_panel,
        main.chapters_splitter,
        main.chapters_panel,
        main.show_chapters_panel,
    };
}

}  // namespace pin_notes::core
