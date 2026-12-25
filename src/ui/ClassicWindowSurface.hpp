#pragma once

#include "core/LayoutModel.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/FontLoader.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>

#include <array>
#include <string_view>

namespace pin_notes::platform {
struct FileWatcherStatus;
}  // namespace pin_notes::platform

namespace pin_notes::ui {

// Returned by ClassicWindowSurface font rebuild helpers so callers (e.g. MainWindow) can push
// updated HFONT handles to child controls (WM_SETFONT) before the superseded HFONT is destroyed.
// Callers with child controls must bind the return value to a named local across WM_SETFONT.
struct [[nodiscard]] GdiFontUpdate {
    bool font_ui_updated = false;
    bool font_ui_bold_updated = false;
    platform::UniqueGdiObject<HFONT> retired_font_ui{};
};

// Maps FileWatcherStatus to the canonical warning banner copy (over-cap takes precedence).
std::wstring_view format_watcher_warning(const platform::FileWatcherStatus& status) noexcept;

// Flat, non-virtual value member shared by MainWindow and PopOutWindow owning the Win98 GDI
// brush/pen/font pack, DPI-aware titlebar icon, 32bpp DIB back-buffer, ID2D1DCRenderTarget,
// and classic Win98 title-bar painter.
class ClassicWindowSurface {
public:
    static constexpr int kMaxBackBufferDimPx = 16384;

    ClassicWindowSurface() noexcept = default;
    ~ClassicWindowSurface() noexcept;

    ClassicWindowSurface(const ClassicWindowSurface&) = delete;
    ClassicWindowSurface& operator=(const ClassicWindowSurface&) = delete;
    ClassicWindowSurface(ClassicWindowSurface&&) = delete;
    ClassicWindowSurface& operator=(ClassicWindowSurface&&) = delete;

    // Rebuilds GDI brushes, pens, and UI fonts for `dpi_scale`. Preserves existing valid handles
    // if any GDI allocation fails (never overwrites live HFONT/HBRUSH/HPEN with null).
    GdiFontUpdate rebuild_gdi_resources(const Theme& theme,
                                        const FontLoader& font_loader,
                                        float dpi_scale) noexcept;

    // Applies pre-created UI font handles with strict null-guard preservation.
    GdiFontUpdate apply_rebuilt_fonts(platform::UniqueGdiObject<HFONT> new_ui,
                                      platform::UniqueGdiObject<HFONT> new_bold) noexcept;

    // DPI-aware titlebar icon management (fallback icon is non-owning LR_SHARED/system HICON).
    void set_fallback_small_icon(HICON icon) noexcept { fallback_small_icon_ = icon; }
    void reload_titlebar_icon(HINSTANCE instance, float dpi_scale) noexcept;
    HICON effective_titlebar_icon() const noexcept {
        return titlebar_icon_ ? titlebar_icon_.get() : fallback_small_icon_;
    }
    HICON fallback_small_icon() const noexcept { return fallback_small_icon_; }
    int titlebar_icon_px() const noexcept { return titlebar_icon_px_; }

    // 32bpp top-down DIB back-buffer + Direct2D DC render target lifecycle.
    ID2D1DCRenderTarget* ensure_dc_render_target(ID2D1Factory* factory) noexcept;
    void reset_dc_render_target() noexcept { dc_rt_.reset(); }
    ID2D1DCRenderTarget* dc_render_target() const noexcept { return dc_rt_.get(); }

    bool ensure_back_buffer(HDC ref_dc, int width, int height) noexcept;
    void trim_back_buffer_if_oversized(int client_width,
                                       int client_height,
                                       int slack_px = 256) noexcept;
    void release_back_buffer() noexcept;
    void release_all_render_resources() noexcept;

    // Shared classic Win98 title-bar painter (gradient, icon, ellipsized caption, 6 buttons).
    void paint_title_bar(HDC dc,
                         const core::RectDip& title_bar_dip,
                         float scale,
                         bool active,
                         bool zoomed,
                         std::wstring_view caption,
                         const std::array<ClassicCaptionButtonSpec, 6>& caption_buttons,
                         int pressed_title_button,
                         const ThemePalette& pal) const noexcept;

    HDC back_dc() const noexcept { return back_dc_.get(); }
    bool has_back_buffer() const noexcept {
        return static_cast<bool>(back_dib_) && static_cast<bool>(back_dc_) &&
               back_old_bmp_ != nullptr;
    }
    int back_width() const noexcept { return back_width_; }
    int back_height() const noexcept { return back_height_; }

    HBRUSH brush_chrome() const noexcept { return brush_chrome_.get(); }
    HBRUSH brush_surface() const noexcept { return brush_surface_.get(); }
    HBRUSH brush_list_bg() const noexcept { return brush_list_bg_.get(); }
    HBRUSH brush_sel_bg() const noexcept { return brush_sel_bg_.get(); }
    HPEN pen_hi() const noexcept { return pen_hi_.get(); }
    HPEN pen_face() const noexcept { return pen_face_.get(); }
    HPEN pen_sh() const noexcept { return pen_sh_.get(); }
    HPEN pen_dark() const noexcept { return pen_dark_.get(); }
    HPEN pen_frame_dark() const noexcept { return pen_frame_dark_.get(); }
    HFONT font_ui() const noexcept { return font_ui_.get(); }
    HFONT font_ui_bold() const noexcept { return font_ui_bold_.get(); }

private:
    HICON fallback_small_icon_ = nullptr;
    platform::UniqueHIcon titlebar_icon_{};
    int titlebar_icon_px_ = 16;

    platform::UniqueComPtr<ID2D1DCRenderTarget> dc_rt_{};
    platform::UniqueMemoryDc back_dc_{};
    platform::UniqueGdiObject<HBITMAP> back_dib_{};
    HGDIOBJ back_old_bmp_ = nullptr;
    int back_width_ = 0;
    int back_height_ = 0;

    platform::UniqueGdiObject<HBRUSH> brush_chrome_{};
    platform::UniqueGdiObject<HBRUSH> brush_surface_{};
    platform::UniqueGdiObject<HBRUSH> brush_list_bg_{};
    platform::UniqueGdiObject<HBRUSH> brush_sel_bg_{};
    platform::UniqueGdiObject<HPEN> pen_hi_{};
    platform::UniqueGdiObject<HPEN> pen_face_{};
    platform::UniqueGdiObject<HPEN> pen_sh_{};
    platform::UniqueGdiObject<HPEN> pen_dark_{};
    platform::UniqueGdiObject<HPEN> pen_frame_dark_{};
    platform::UniqueGdiObject<HFONT> font_ui_{};
    platform::UniqueGdiObject<HFONT> font_ui_bold_{};
};

}  // namespace pin_notes::ui
