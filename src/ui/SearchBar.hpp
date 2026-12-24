#pragma once

#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace pin_notes::ui {

// Pure UTF-16 word-boundary helpers for Ctrl+Backspace / Ctrl+Delete in SearchBar.
std::size_t prev_word_start(std::wstring_view text, std::size_t caret) noexcept;
std::size_t next_word_end(std::wstring_view text, std::size_t caret) noexcept;

struct SearchBarCallbacks {
    std::function<void(std::string query_utf8)> on_query_changed;
    std::function<void(int delta)> on_navigate;
    std::function<void()> on_activate_selected;
    std::function<void()> on_escape_to_note;
};

// Subclassed Win32 EDIT search control wrapped in a classic Win98 sunken well with a left
// ClassicIcon::Search glyph, custom muted "Search..." placeholder (zero EM_SETCUEBANNER /
// Common Controls v6 dependency), and an inline clear 'x' button shown only when non-empty.
class SearchBar {
public:
    SearchBar() noexcept = default;
    ~SearchBar() noexcept;

    SearchBar(const SearchBar&) = delete;
    SearchBar& operator=(const SearchBar&) = delete;
    SearchBar(SearchBar&&) = delete;
    SearchBar& operator=(SearchBar&&) = delete;

    bool create(HWND parent_hwnd,
                HINSTANCE instance,
                const Theme* theme = &default_win98_theme(),
                float dpi_scale = 1.0f,
                std::uint16_t control_id = 1002);
    void destroy() noexcept;

    void set_callbacks(SearchBarCallbacks callbacks);
    void set_font(HFONT font) noexcept;
    void set_dpi_scale(float dpi_scale) noexcept;
    void set_key_state_hook(std::function<SHORT(int vk)> hook);

    // Positions child EDIT inside well_rect_px (via DeferWindowPos when hdwp != nullptr).
    HDWP update_layout(const RECT& well_rect_px,
                       bool visible,
                       float dpi_scale,
                       HDWP hdwp = nullptr);

    // Paints the sunken well, left Search icon, optional muted placeholder, and inline 'x' clear button.
    void paint_well(HDC dc,
                    HBRUSH brush_list_bg,
                    HBRUSH brush_chrome,
                    HPEN pen_hi,
                    HPEN pen_face,
                    HPEN pen_sh,
                    HPEN pen_dark,
                    HFONT font_ui) const noexcept;

    bool handle_command(WPARAM wparam, LPARAM lparam);
    bool handle_lbutton_down(int x_px, int y_px);
    bool handle_lbutton_up(int x_px, int y_px);
    void handle_capture_changed() noexcept;

    void focus_and_select_all() noexcept;
    void clear();

    bool hit_clear_button(int x_px, int y_px) const noexcept;
    HWND edit_hwnd() const noexcept { return edit_hwnd_; }
    const std::string& query_utf8() const noexcept { return query_utf8_; }
    bool has_query() const noexcept { return !query_utf8_.empty(); }
    const RECT& well_rect_px() const noexcept { return well_rect_px_; }
    const RECT& icon_rect_px() const noexcept { return icon_rect_px_; }
    const RECT& edit_rect_px() const noexcept { return edit_rect_px_; }
    const RECT& clear_button_rect_px() const noexcept { return clear_btn_rect_px_; }

private:
    static LRESULT CALLBACK edit_subclass_proc(HWND hwnd,
                                               UINT msg,
                                               WPARAM wparam,
                                               LPARAM lparam);
    LRESULT handle_edit_message(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

    void recompute_inner_rects() noexcept;
    void sync_edit_bounds(HDWP* hdwp) noexcept;
    void sync_query_from_edit(bool notify);
    void cancel_clear_press() noexcept;
    void draw_placeholder_text(HDC dc, const RECT& rc, HFONT font) const noexcept;
    void perform_word_delete(bool backward);
    SHORT query_key_state(int vk) const noexcept;

    HWND parent_hwnd_ = nullptr;
    HWND edit_hwnd_ = nullptr;
    WNDPROC orig_proc_ = nullptr;
    const Theme* theme_ = &default_win98_theme();
    HFONT font_ = nullptr;
    std::uint16_t control_id_ = 1002;
    float dpi_scale_ = 1.0f;

    bool visible_ = false;
    bool focused_ = false;
    bool pressed_clear_ = false;
    std::string query_utf8_{};

    RECT well_rect_px_{};
    RECT icon_rect_px_{};
    RECT edit_rect_px_{};
    RECT clear_btn_rect_px_{};

    SearchBarCallbacks callbacks_{};
    std::function<SHORT(int vk)> key_state_hook_{};
};

}  // namespace pin_notes::ui
