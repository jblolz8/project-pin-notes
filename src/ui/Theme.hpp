#pragma once

#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace pin_notes::ui {

inline constexpr float kMinBaseBodyFontDip = 12.0f;
inline constexpr float kNotePagePaddingXDip = 16.0f;
inline constexpr float kNotePagePaddingYDip = 12.0f;

// Shared viewer/editor font-size sanitization & custom-theme floor resolution.
inline float sanitize_font_dip(float candidate,
                               float min_dip = kMinBaseBodyFontDip) noexcept {
    return (std::isfinite(candidate) && candidate >= min_dip) ? candidate : min_dip;
}

inline float resolve_effective_font_dip(float theme_dip,
                                        float loader_dip,
                                        float min_dip = kMinBaseBodyFontDip) noexcept {
    const float safe_theme = sanitize_font_dip(theme_dip, min_dip);
    const float safe_loader = sanitize_font_dip(loader_dip, min_dip);
    return (std::max)(min_dip, (std::max)(safe_theme, safe_loader));
}

// Default user-facing warning and policy-blocked dialog copy constants.
inline constexpr std::wstring_view kDefaultWatcherCapWarningText =
    L"Live file sync limit reached (62 folders max). Some opened notes will not auto-reload "
    L"until reloaded manually.";
inline constexpr std::wstring_view kDefaultWatcherOfflineWarningText =
    L"Some watched folders are currently unavailable. External edits will not auto-reload "
    L"until folder access is restored.";
inline constexpr std::wstring_view kDefaultStartupPolicyBlockedTitle =
    L"Pin Notes — Run on Startup";
inline constexpr std::wstring_view kDefaultStartupPolicyBlockedMessage =
    L"Windows policy prevented updating the Run on Startup registry entry. Your startup "
    L"setting was not changed.";

// Data-driven 100%-opaque palette tokens (default: authentic eXperience11 Windows Classic).
struct ThemePalette {
    COLORREF chrome_face = RGB(212, 208, 200);           // #D4D0C8 3D face
    COLORREF highlight = RGB(255, 255, 255);             // #FFFFFF raised highlight
    COLORREF shadow = RGB(128, 128, 128);                // #808080 3D shadow
    COLORREF dark_shadow = RGB(0, 0, 0);                 // #000000 3D dark shadow (controls/wells)
    COLORREF frame_outer_shadow = RGB(64, 64, 64);       // #404040 Classic outer window frame BR

    COLORREF title_active_left = RGB(10, 36, 106);       // #0A246A active caption start
    COLORREF title_active_right = RGB(166, 202, 240);    // #A6CAF0 active caption end
    COLORREF title_inactive_left = RGB(128, 128, 128);   // #808080 inactive caption start
    COLORREF title_inactive_right = RGB(192, 192, 192);  // #C0C0C0 inactive caption end
    COLORREF title_text = RGB(255, 255, 255);            // #FFFFFF active caption text
    COLORREF title_inactive_text = RGB(212, 208, 200);   // #D4D0C8 inactive caption text

    COLORREF surface = RGB(255, 255, 255);               // #FFFFFF document/editor well
    COLORREF panel_bg = RGB(212, 208, 200);              // #D4D0C8 sidebar/chrome surface
    COLORREF list_bg = RGB(255, 255, 255);               // #FFFFFF list/search control well
    COLORREF text_primary = RGB(0, 0, 0);                // #000000 primary body/UI text
    COLORREF text_muted = RGB(96, 96, 96);               // #606060 secondary/muted text
    COLORREF text_checked = RGB(122, 122, 122);          // #7A7A7A checked task dimmed text

    COLORREF selection_bg = RGB(10, 36, 106);            // #0A246A classic highlight blue
    COLORREF selection_text = RGB(255, 255, 255);        // #FFFFFF text on selection_bg
    COLORREF hyperlink = RGB(0, 0, 238);                 // #0000EE classic hyperlink blue
    COLORREF hyperlink_checked = RGB(110, 127, 168);     // #6E7FA8 checked task dimmed hyperlink

    COLORREF code_well_bg = RGB(244, 242, 236);          // #F4F2EC fenced code well
    COLORREF code_well_border = RGB(160, 160, 160);      // #A0A0A0 subtle code well border
    COLORREF code_header_bg = RGB(228, 224, 216);        // #E4E0D8 fenced code header bar
    COLORREF code_header_bg_dimmed = RGB(236, 233, 226); // #ECE9E2 dimmed code header bar
    COLORREF inline_code_bg = RGB(239, 236, 228);        // #EFECE4 inline code pill fill
    COLORREF inline_code_border = RGB(207, 203, 192);    // #CFCBC0 inline code pill border
    COLORREF blockquote_bar = RGB(128, 128, 128);        // #808080 blockquote accent stripe
    COLORREF blockquote_bg = RGB(247, 245, 240);         // #F7F5F0 subtle blockquote fill
    COLORREF rule_line = RGB(128, 128, 128);             // #808080 horizontal rule

    COLORREF banner_warning_bg = RGB(255, 255, 225);     // #FFFFE1 classic Win98 InfoTip yellow
    COLORREF banner_warning_border = RGB(128, 128, 128); // #808080 banner border
    COLORREF banner_warning_text = RGB(0, 0, 0);         // #000000 banner text
    COLORREF banner_error_bg = RGB(255, 232, 232);       // #FFE8E8 missing/error banner fill
    COLORREF banner_error_text = RGB(128, 0, 0);         // #800000 missing/error banner text
    COLORREF checkbox_check = RGB(0, 0, 128);            // #000080 task checkbox mark
    COLORREF lock_view_only_ink = RGB(10, 36, 106);      // #0A246A open padlock (View-Only)
    COLORREF lock_read_only_ink = RGB(128, 0, 0);        // #800000 closed padlock (Read-Only)
    COLORREF scrollbar_track_bg = RGB(236, 234, 228);    // #ECEAE4 classic scrollbar track fill
};

struct TypographyMetrics {
    float base_body_dip = kMinBaseBodyFontDip;  // 12px minimum/default base body size
    float code_dip = kMinBaseBodyFontDip;       // 12px fenced code & plain .txt size
    float inline_code_dip = 11.0f;              // 11px inline backtick code pill size
    float ui_chrome_dip = 12.0f;                // Compact Win98 title bar / chrome controls
    std::array<float, 6> heading_dips = {18.0f, 16.0f, 14.0f, 13.0f, 12.0f, 12.0f};

    constexpr float heading_dip(int level) const noexcept {
        if (level <= 1) {
            return heading_dips[0];
        }
        if (level >= 6) {
            return heading_dips[5];
        }
        return heading_dips[static_cast<std::size_t>(level - 1)];
    }
};

struct Theme {
    ThemePalette palette{};
    TypographyMetrics typography{};
    float splitter_thickness_dip = 3.0f;
};

struct Win98ChromeMetrics {
    float outer_inset_dip = 4.0f;   // 2px Classic outer frame + 2px #D4D0C8 gutter (0 when maximized)
    float title_strip_dip = 18.0f;  // Authentic eXperience11 Classic 18px title strip
    float title_gap_dip = 1.0f;     // Thin 1px #D4D0C8 separator between title bar and sunken panels
    float button_pad_dip = 2.0f;    // Inner button padding (4 + 2 = 6px >= 6px resize border at 100% DPI)
    int caption_height_dip = 22;    // Total caption height from window top (restored: 4+18, maximized: 18)
};

// Returns the immutable default 100%-opaque Windows 98 Classic theme.
const Theme& default_win98_theme() noexcept;

// Converts a Win32 COLORREF to a 100%-opaque Direct2D color (a = 1.0f).
D2D1_COLOR_F to_d2d_color(COLORREF color) noexcept;

// Returns Win98 outer frame/gutter/caption geometry metrics for restored vs maximized windows.
Win98ChromeMetrics win98_chrome_metrics(bool maximized) noexcept;

// Computes 3-panel Main Window geometry with Win98 outer frame inset, delegating to core::compute_main_layout.
core::MainWindowLayout compute_win98_main_layout(
    core::SizeDip client_dip,
    core::NoteFormat format,
    core::ChaptersVisibility chapters,
    bool maximized,
    bool left_panel_collapsed = false,
    float left_panel_width_dip = static_cast<float>(core::kDefaultLeftPanelWidthDip),
    float chapters_panel_width_dip = static_cast<float>(core::kDefaultChaptersPanelWidthDip)) noexcept;

// Computes 2-panel Pop-Out Window geometry with Win98 outer frame inset, delegating to core::compute_popout_layout.
core::PopOutWindowLayout compute_win98_popout_layout(
    core::SizeDip client_dip,
    core::NoteFormat format,
    core::ChaptersVisibility chapters,
    bool maximized,
    float chapters_panel_width_dip = static_cast<float>(core::kDefaultChaptersPanelWidthDip)) noexcept;

// Coordinate conversion helpers between client DIPs and physical Win32 pixels.
int dip_to_px(float dip, float dpi_scale) noexcept;
RECT to_win_rect(const core::RectDip& r, float dpi_scale) noexcept;
RECT to_win_rect(const core::RectPx& r) noexcept;

inline constexpr float kSplitterHitWidthDip = 6.0f;

// Computes a pixel-aligned hit rect centered on `splitter_dip` with ~kSplitterHitWidthDip grab
// width, clamped strictly within `[min_left_px, max_right_px]` so adjacent panel inner content
// and scrollbars are never overlapped at any DPI.
RECT compute_splitter_hit_rect_px(const core::RectDip& splitter_dip,
                                  float dpi_scale,
                                  int min_left_px,
                                  int max_right_px) noexcept;

// Computes the clamped panel width (in DIP) during a horizontal splitter drag.
// `sign` is +1.0f for a left-docked panel (growing right) and -1.0f for a right-docked panel
// (growing left).
int compute_splitter_drag_width_dip(int client_width_px,
                                    float dpi_scale,
                                    bool maximized,
                                    int start_x_px,
                                    int current_x_px,
                                    int start_width_dip,
                                    float sign,
                                    float other_panel_plus_splitter_dip,
                                    int min_width_dip,
                                    int max_width_dip) noexcept;

enum class ClassicCaptionGlyph {
    Minimize,
    Maximize,
    Restore,
    Close,
};

enum class ClassicIcon : std::uint8_t {
    LayerNormal,
    LayerTop,
    LayerDesktop,
    Search,
    EditPencil,
    ViewPage,
    LeftPanel,
    Chapters,
    LockOpen,
    LockClosed,
};

struct ClassicCaptionButtonSpec {
    core::RectPx rect{};
    bool active = false;
};

// Computes pixel-aligned Win98 Classic title-bar buttons in canonical order:
//   [0]=LayerNormal, [1]=LayerTop, [2]=LayerDesktop, [3]=Minimize, [4]=Maximize, [5]=Close.
// All 6 buttons are uniform 16x14 DIP icon buttons; ensures restored buttons stay strictly clear
// of HTTOP/HTRIGHT resize borders across DPI scales.
std::array<ClassicCaptionButtonSpec, 6> compute_win98_caption_buttons(
    const core::RectDip& title_bar_dip,
    core::SizePx client_px,
    float dpi_scale,
    bool maximized,
    int resize_border_dip,
    core::LayerMode requested_layer) noexcept;

// Paints all 6 Win98 Classic title-bar buttons (3 Layer Mode icons + Minimize/Maximize/Close).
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
                                 HPEN pen_dark) noexcept;

// Returns canonical hover tooltip text for title-bar button slot index 0..5.
std::wstring_view win98_caption_button_tooltip(std::size_t index,
                                               bool zoomed,
                                               std::wstring_view close_text) noexcept;

// Authentic Win98 2px 3D bevel drawing (EDGE_SUNKEN when sunken == true, EDGE_RAISED otherwise).
void draw_bevel(HDC dc,
                const RECT& rc,
                bool sunken,
                HPEN pen_hi,
                HPEN pen_face,
                HPEN pen_sh,
                HPEN pen_dark) noexcept;

// Authentic eXperience11 Windows Classic outer raised window frame bevel
// (outer TL #D4D0C8, inner TL #FFFFFF, inner BR #808080, outer BR #404040).
void draw_classic_window_frame(HDC dc,
                               const RECT& rc,
                               HPEN pen_face,
                               HPEN pen_hi,
                               HPEN pen_sh,
                               HPEN pen_frame_dark) noexcept;

// Draws a subtle classic Win98 etched vertical splitter grip inside `rc`.
void draw_win98_splitter_grip(HDC dc,
                              const RECT& rc,
                              HPEN pen_hi,
                              HPEN pen_sh) noexcept;

// Draws pixel-crisp Windows Classic vector caption glyphs (no font characters) inside `rc`.
void draw_classic_caption_glyph(HDC dc,
                                const RECT& rc,
                                ClassicCaptionGlyph glyph,
                                COLORREF color,
                                float dpi_scale = 1.0f) noexcept;

// Zero-alloc pixel-crisp Classic icon renderer using DC_BRUSH + integer pixel step centered and
// strictly clipped inside `rc`.
void draw_pixel_icon(HDC dc,
                     const RECT& rc,
                     ClassicIcon icon,
                     COLORREF primary_ink,
                     float dpi_scale,
                     COLORREF accent_color = RGB(10, 36, 106)) noexcept;

// Stepped horizontal gradient fill for classic Win98 active/inactive title bars.
void fill_horizontal_gradient(HDC dc,
                              const RECT& rc,
                              COLORREF left_color,
                              COLORREF right_color) noexcept;

// Draws a note's formatted display title (primary + optional muted secondary + Dirty/Missing
// suffixes) into `rc` via core::format_note_display_title, preserving DC font and text color.
void draw_note_display_title(HDC dc,
                             const RECT& rc,
                             const core::NoteRecord* rec,
                             HFONT primary_font,
                             HFONT secondary_font,
                             COLORREF primary_ink,
                             COLORREF secondary_ink,
                             std::wstring_view empty_fallback = L"(No Note Selected)") noexcept;

}  // namespace pin_notes::ui
