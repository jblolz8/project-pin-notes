#pragma once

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

#include <string>
#include <string_view>

namespace pin_notes::ui {

// Zero-dependency Win98 classic hover InfoTip (#FFFFE1 fill, 1px #000000 border).
// Uses an unowned WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE popup so Desktop-Pinned
// owner windows never trap tooltips behind normal windows, and never steals focus.
class ClassicInfoTip {
public:
    static constexpr wchar_t kWindowClassName[] = L"PinNotesClassicInfoTipClass";
    static constexpr UINT_PTR kHoverTimerId = 1;
    static constexpr UINT kDefaultHoverDelayMs = 400;

    ClassicInfoTip() noexcept = default;
    ~ClassicInfoTip() noexcept;

    ClassicInfoTip(const ClassicInfoTip&) = delete;
    ClassicInfoTip& operator=(const ClassicInfoTip&) = delete;
    ClassicInfoTip(ClassicInfoTip&&) = delete;
    ClassicInfoTip& operator=(ClassicInfoTip&&) = delete;

    bool create(HINSTANCE instance,
                const FontLoader* font_loader,
                const Theme* theme = &default_win98_theme());
    void destroy() noexcept;

    // Updates hovered target; arms delay timer (or repositions immediately if already shown).
    // Empty text or zone_id < 0 hides immediately.
    void update_hover(HWND owner,
                      int zone_id,
                      const RECT& anchor_client_rc,
                      std::wstring_view text,
                      float dpi_scale);

    // Immediately positions and shows (or updates logical state if owner is hidden).
    void show_now(HWND owner,
                  int zone_id,
                  const RECT& anchor_client_rc,
                  std::wstring_view text,
                  float dpi_scale);

    void hide() noexcept;

    HWND hwnd() const noexcept { return hwnd_; }
    bool is_shown() const noexcept { return shown_; }
    bool is_visible() const noexcept { return hwnd_ != nullptr && ::IsWindowVisible(hwnd_) != FALSE; }
    bool is_timer_armed() const noexcept { return timer_armed_; }
    int active_zone_id() const noexcept { return active_zone_id_; }
    const std::wstring& current_text() const noexcept { return text_; }
    RECT popup_rect_screen() const noexcept { return popup_rect_screen_; }

    // Pure helper: places a tip_w x tip_h rect near anchor_screen, clamped inside work_area.
    static RECT compute_popup_rect(const RECT& anchor_screen,
                                   int tip_w,
                                   int tip_h,
                                   const RECT& work_area,
                                   int offset_px) noexcept;

    // Direct GDI paint helper for WM_PAINT and deterministic offscreen DIB tests.
    void paint_to_dc(HDC dc, const RECT& client_rc) const noexcept;

private:
    static LRESULT CALLBACK static_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    LRESULT wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

    void rebuild_gdi_resources(float dpi_scale) noexcept;
    void show_current_target() noexcept;
    void cancel_timer() noexcept;

    HWND hwnd_ = nullptr;
    HWND owner_hwnd_ = nullptr;
    const FontLoader* font_loader_ = nullptr;
    const Theme* theme_ = &default_win98_theme();

    float dpi_scale_ = 1.0f;
    float resource_dpi_scale_ = 0.0f;
    int active_zone_id_ = -1;
    RECT anchor_client_rc_{};
    RECT popup_rect_screen_{};
    std::wstring text_{};
    bool shown_ = false;
    bool timer_armed_ = false;

    platform::UniqueGdiObject<HBRUSH> brush_bg_{};
    platform::UniqueGdiObject<HBRUSH> brush_border_{};
    platform::UniqueGdiObject<HFONT> font_ui_{};
};

}  // namespace pin_notes::ui
