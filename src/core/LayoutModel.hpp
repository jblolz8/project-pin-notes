#pragma once

#include "core/NoteTypes.hpp"

#include <span>

namespace pin_notes::core {

// Physical pixel types for borderless chrome hit-testing (WM_NCHITTEST).
struct PointPx {
    int x = 0;
    int y = 0;

    constexpr bool operator==(const PointPx&) const noexcept = default;
};

struct SizePx {
    int width = 0;
    int height = 0;

    constexpr bool operator==(const SizePx&) const noexcept = default;
};

struct RectPx {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    constexpr bool empty() const noexcept {
        return width <= 0 || height <= 0;
    }

    constexpr bool operator==(const RectPx&) const noexcept = default;
};

// Client DIP types for 3-panel Main Window and 2-panel Pop-Out Window layout.
struct SizeDip {
    float width = 0.0f;
    float height = 0.0f;

    constexpr bool operator==(const SizeDip&) const noexcept = default;
};

struct RectDip {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;

    constexpr bool empty() const noexcept {
        return width <= 0.0f || height <= 0.0f;
    }

    constexpr bool operator==(const RectDip&) const noexcept = default;
};

enum class ChromeHitZone {
    None,
    Client,
    Caption,
    Left,
    Right,
    Top,
    Bottom,
    TopLeft,
    TopRight,
    BottomLeft,
    BottomRight,
};

struct ChromeHitConfig {
    int resize_border_dip = 6;
    int caption_height_dip = 32;
    float dpi_scale = 1.0f;
    bool maximized = false;
};

struct LayoutMetrics {
    float title_bar_height = 32.0f;
    float left_panel_width = 240.0f;
    float chapters_panel_width = 220.0f;
    float min_middle_width = 280.0f;
    float splitter_thickness = 2.0f;
};

struct MainWindowLayout {
    RectDip title_bar{};
    RectDip left_panel{};
    RectDip left_splitter{};
    RectDip middle_panel{};
    RectDip chapters_splitter{};
    RectDip chapters_panel{};
    bool show_left_panel = false;
    bool show_chapters_panel = false;

    constexpr bool operator==(const MainWindowLayout&) const noexcept = default;
};

struct PopOutWindowLayout {
    RectDip title_bar{};
    RectDip middle_panel{};
    RectDip chapters_splitter{};
    RectDip chapters_panel{};
    bool show_chapters_panel = false;

    constexpr bool operator==(const PopOutWindowLayout&) const noexcept = default;
};

// Pure borderless chrome hit-test in physical window-local pixels.
ChromeHitZone hit_test_chrome(SizePx window_size,
                              PointPx local_pt,
                              const ChromeHitConfig& config = {},
                              std::span<const RectPx> interactive_caption_rects = {}) noexcept;

// Computes 3-panel Main Window geometry in client DIPs.
// Chapters Panel is omitted whenever format != NoteFormat::Markdown,
// chapters != ChaptersVisibility::Expanded, or width is insufficient.
MainWindowLayout compute_main_layout(SizeDip client_size,
                                     NoteFormat format,
                                     ChaptersVisibility chapters,
                                     const LayoutMetrics& metrics = {}) noexcept;

// Computes 2-panel Pop-Out Window geometry in client DIPs (Middle + optional .md Chapters Panel).
PopOutWindowLayout compute_popout_layout(SizeDip client_size,
                                         NoteFormat format,
                                         ChaptersVisibility chapters,
                                         const LayoutMetrics& metrics = {}) noexcept;

}  // namespace pin_notes::core
