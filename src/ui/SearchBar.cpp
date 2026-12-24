#include "ui/SearchBar.hpp"

#include "platform/Utf8Win32.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace pin_notes::ui {

namespace {

enum class CharClass : std::uint8_t {
    Whitespace,
    Word,
    Punctuation,
};

bool is_search_whitespace(wchar_t c) noexcept {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'\v' || c == L'\f' ||
           c == 0x00A0 || c == 0x3000;
}

bool is_unicode_punct(wchar_t c) noexcept {
    // Common Unicode punctuation ranges (General Punctuation, CJK punctuation, fullwidth punct).
    return (c >= 0x2000 && c <= 0x206F) || (c >= 0x3001 && c <= 0x303F) ||
           (c >= 0xFF01 && c <= 0xFF0F) || (c >= 0xFF1A && c <= 0xFF20) ||
           (c >= 0xFF3B && c <= 0xFF40) || (c >= 0xFF5B && c <= 0xFF65);
}

CharClass classify_char(wchar_t c) noexcept {
    if (is_search_whitespace(c)) {
        return CharClass::Whitespace;
    }
    if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') ||
        c == L'_') {
        return CharClass::Word;
    }
    if (static_cast<unsigned int>(c) >= 0x80u && !is_unicode_punct(c)) {
        return CharClass::Word;
    }
    return CharClass::Punctuation;
}

constexpr bool is_high_surrogate(wchar_t c) noexcept {
    return c >= wchar_t{0xD800} && c <= wchar_t{0xDBFF};
}

constexpr bool is_low_surrogate(wchar_t c) noexcept {
    return c >= wchar_t{0xDC00} && c <= wchar_t{0xDFFF};
}

constexpr bool is_mid_surrogate_pair(std::wstring_view text, std::size_t pos) noexcept {
    return pos > 0 && pos < text.size() && is_high_surrogate(text[pos - 1]) &&
           is_low_surrogate(text[pos]);
}

void sanitize_utf16_surrogates_in_place(std::wstring& text) noexcept {
    for (std::size_t i = 0; i < text.size(); ++i) {
        const wchar_t c = text[i];
        if (is_high_surrogate(c)) {
            if (i + 1 < text.size() && is_low_surrogate(text[i + 1])) {
                ++i;
            } else {
                text[i] = wchar_t{0xFFFD};
            }
        } else if (is_low_surrogate(c)) {
            text[i] = wchar_t{0xFFFD};
        }
    }
}

float sanitize_dpi(float dpi_scale) noexcept {
    if (!std::isfinite(dpi_scale) || dpi_scale <= 0.0f) {
        return 1.0f;
    }
    return std::clamp(dpi_scale, 0.25f, 16.0f);
}

bool is_empty_rect(const RECT& rc) noexcept {
    return rc.right <= rc.left || rc.bottom <= rc.top;
}

bool pt_in_rect(const RECT& rc, int x, int y) noexcept {
    return !is_empty_rect(rc) && x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom;
}

std::wstring read_edit_text(HWND hwnd) {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return {};
    }
    const int len = ::GetWindowTextLengthW(hwnd);
    if (len <= 0) {
        return {};
    }
    std::wstring buf(static_cast<std::size_t>(len) + 1u, L'\0');
    const int got = ::GetWindowTextW(hwnd, buf.data(), len + 1);
    buf.resize(static_cast<std::size_t>(std::max(0, got)));
    return buf;
}

}  // namespace

std::size_t prev_word_start(std::wstring_view text, std::size_t caret) noexcept {
    std::size_t pos = std::min(caret, text.size());
    if (is_mid_surrogate_pair(text, pos)) {
        ++pos;
    }
    if (pos == 0) {
        return 0;
    }
    while (pos > 0 && classify_char(text[pos - 1]) == CharClass::Whitespace) {
        --pos;
    }
    if (pos == 0) {
        return 0;
    }
    const CharClass target = classify_char(text[pos - 1]);
    while (pos > 0 && classify_char(text[pos - 1]) == target) {
        --pos;
    }
    if (is_mid_surrogate_pair(text, pos)) {
        --pos;
    }
    return pos;
}

std::size_t next_word_end(std::wstring_view text, std::size_t caret) noexcept {
    std::size_t pos = std::min(caret, text.size());
    if (is_mid_surrogate_pair(text, pos)) {
        --pos;
    }
    if (pos >= text.size()) {
        return text.size();
    }
    while (pos < text.size() && classify_char(text[pos]) == CharClass::Whitespace) {
        ++pos;
    }
    if (pos >= text.size()) {
        return text.size();
    }
    const CharClass target = classify_char(text[pos]);
    while (pos < text.size() && classify_char(text[pos]) == target) {
        ++pos;
    }
    if (is_mid_surrogate_pair(text, pos)) {
        ++pos;
    }
    return pos;
}

SearchBar::~SearchBar() noexcept {
    destroy();
}

bool SearchBar::create(HWND parent_hwnd,
                       HINSTANCE instance,
                       const Theme* theme,
                       float dpi_scale,
                       std::uint16_t control_id) {
    destroy();
    if (parent_hwnd == nullptr || ::IsWindow(parent_hwnd) == FALSE) {
        return false;
    }

    parent_hwnd_ = parent_hwnd;
    theme_ = (theme != nullptr) ? theme : &default_win98_theme();
    dpi_scale_ = sanitize_dpi(dpi_scale);
    control_id_ = control_id;

    HINSTANCE hinst = (instance != nullptr) ? instance : ::GetModuleHandleW(nullptr);
    edit_hwnd_ = ::CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL,
        0, 0, 100, 18, parent_hwnd_,
        reinterpret_cast<HMENU>(static_cast<std::uintptr_t>(control_id_)),
        hinst, nullptr);
    if (edit_hwnd_ == nullptr) {
        parent_hwnd_ = nullptr;
        return false;
    }

    ::SetWindowLongPtrW(edit_hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    orig_proc_ = reinterpret_cast<WNDPROC>(::SetWindowLongPtrW(
        edit_hwnd_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&SearchBar::edit_subclass_proc)));
    return true;
}

void SearchBar::destroy() noexcept {
    cancel_clear_press();
    if (edit_hwnd_ != nullptr) {
        HWND edit = edit_hwnd_;
        WNDPROC orig = orig_proc_;
        edit_hwnd_ = nullptr;
        orig_proc_ = nullptr;
        if (::IsWindow(edit) != FALSE) {
            if (orig != nullptr) {
                ::SetWindowLongPtrW(edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig));
            }
            ::SetWindowLongPtrW(edit, GWLP_USERDATA, 0);
            ::DestroyWindow(edit);
        }
    }
    parent_hwnd_ = nullptr;
    orig_proc_ = nullptr;
    font_ = nullptr;
    visible_ = false;
    focused_ = false;
    pressed_clear_ = false;
    query_utf8_.clear();
    well_rect_px_ = RECT{};
    icon_rect_px_ = RECT{};
    edit_rect_px_ = RECT{};
    clear_btn_rect_px_ = RECT{};
}

void SearchBar::set_callbacks(SearchBarCallbacks callbacks) {
    callbacks_ = std::move(callbacks);
}

void SearchBar::set_font(HFONT font) noexcept {
    font_ = font;
    if (edit_hwnd_ != nullptr && font_ != nullptr) {
        ::SendMessageW(edit_hwnd_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    }
}

void SearchBar::set_dpi_scale(float dpi_scale) noexcept {
    dpi_scale_ = sanitize_dpi(dpi_scale);
}

void SearchBar::set_key_state_hook(std::function<SHORT(int vk)> hook) {
    key_state_hook_ = std::move(hook);
}

SHORT SearchBar::query_key_state(int vk) const noexcept {
    if (key_state_hook_) {
        return key_state_hook_(vk);
    }
    return ::GetKeyState(vk);
}

void SearchBar::recompute_inner_rects() noexcept {
    if (!visible_ || is_empty_rect(well_rect_px_)) {
        icon_rect_px_ = RECT{};
        edit_rect_px_ = RECT{};
        clear_btn_rect_px_ = RECT{};
        return;
    }

    RECT inner = well_rect_px_;
    ::InflateRect(&inner, -2, -2);
    if (inner.right < inner.left) {
        inner.right = inner.left;
    }
    if (inner.bottom < inner.top) {
        inner.bottom = inner.top;
    }

    const int inner_h = static_cast<int>(inner.bottom - inner.top);
    const int pad_x = std::max(2, dip_to_px(2.0f, dpi_scale_));
    const int icon_w = std::min(std::max(12, dip_to_px(16.0f, dpi_scale_)),
                                static_cast<int>(inner.right - inner.left));

    const LONG icon_left = std::min<LONG>(inner.right, inner.left + pad_x);
    const LONG icon_right = std::min<LONG>(inner.right, icon_left + icon_w);
    icon_rect_px_ = RECT{icon_left, inner.top, icon_right, inner.bottom};

    int edit_left = std::min<LONG>(inner.right, icon_rect_px_.right + pad_x);
    int edit_right = std::max<LONG>(edit_left, inner.right - pad_x);

    if (!query_utf8_.empty()) {
        const int clear_side = std::min(inner_h, std::max(14, dip_to_px(16.0f, dpi_scale_)));
        const int clear_y = inner.top + (inner_h - clear_side) / 2;
        const int clear_right = inner.right - 1;
        const int clear_left = std::max<LONG>(edit_left, clear_right - clear_side);
        if (clear_right > clear_left && clear_side > 0) {
            clear_btn_rect_px_ = RECT{clear_left, clear_y, clear_right, clear_y + clear_side};
            edit_right = std::max<LONG>(edit_left, clear_btn_rect_px_.left - pad_x);
        } else {
            clear_btn_rect_px_ = RECT{};
        }
    } else {
        clear_btn_rect_px_ = RECT{};
    }

    const int edit_pad_y = std::max(1, dip_to_px(2.0f, dpi_scale_));
    const int edit_top = std::min<LONG>(inner.bottom, inner.top + edit_pad_y);
    const int edit_bottom = std::max<LONG>(edit_top, inner.bottom - edit_pad_y);
    edit_rect_px_ = RECT{edit_left, edit_top, edit_right, edit_bottom};
}

void SearchBar::sync_edit_bounds(HDWP* hdwp) noexcept {
    if (edit_hwnd_ == nullptr || ::IsWindow(edit_hwnd_) == FALSE) {
        return;
    }
    const bool show_edit = visible_ && !is_empty_rect(edit_rect_px_);
    const int ew = std::max<int>(0, static_cast<int>(edit_rect_px_.right - edit_rect_px_.left));
    const int eh = std::max<int>(0, static_cast<int>(edit_rect_px_.bottom - edit_rect_px_.top));
    const UINT flags = SWP_NOZORDER | SWP_NOACTIVATE |
                       (show_edit ? SWP_SHOWWINDOW : SWP_HIDEWINDOW);
    if (hdwp != nullptr && *hdwp != nullptr) {
        *hdwp = ::DeferWindowPos(*hdwp, edit_hwnd_, nullptr, edit_rect_px_.left,
                                 edit_rect_px_.top, ew, eh, flags);
    } else {
        ::SetWindowPos(edit_hwnd_, nullptr, edit_rect_px_.left, edit_rect_px_.top, ew, eh, flags);
    }
}

HDWP SearchBar::update_layout(const RECT& well_rect_px,
                              bool visible,
                              float dpi_scale,
                              HDWP hdwp) {
    dpi_scale_ = sanitize_dpi(dpi_scale);
    well_rect_px_ = well_rect_px;
    visible_ = visible && !is_empty_rect(well_rect_px_);
    recompute_inner_rects();
    if (!visible_ || is_empty_rect(clear_btn_rect_px_)) {
        cancel_clear_press();
    }
    sync_edit_bounds(hdwp != nullptr ? &hdwp : nullptr);
    return hdwp;
}

void SearchBar::draw_placeholder_text(HDC dc, const RECT& rc, HFONT font) const noexcept {
    if (dc == nullptr || is_empty_rect(rc)) {
        return;
    }
    HGDIOBJ old_font = (font != nullptr) ? ::SelectObject(dc, font) : nullptr;
    ::SetBkMode(dc, TRANSPARENT);
    ::SetTextColor(dc, theme_->palette.text_muted);
    RECT ph_rc = rc;
    ph_rc.left += dip_to_px(2.0f, dpi_scale_);
    if (ph_rc.right > ph_rc.left) {
        ::DrawTextW(dc, L"Search...", 9, &ph_rc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    if (old_font != nullptr) {
        ::SelectObject(dc, old_font);
    }
}

void SearchBar::paint_well(HDC dc,
                           HBRUSH brush_list_bg,
                           HBRUSH brush_chrome,
                           HPEN pen_hi,
                           HPEN pen_face,
                           HPEN pen_sh,
                           HPEN pen_dark,
                           HFONT font_ui) const noexcept {
    if (dc == nullptr || !visible_ || is_empty_rect(well_rect_px_)) {
        return;
    }

    const ThemePalette& pal = theme_->palette;
    ::FillRect(dc, &well_rect_px_, brush_list_bg);
    draw_bevel(dc, well_rect_px_, true, pen_hi, pen_face, pen_sh, pen_dark);

    if (!is_empty_rect(icon_rect_px_)) {
        draw_pixel_icon(dc, icon_rect_px_, ClassicIcon::Search, pal.text_muted, dpi_scale_);
    }

    if (query_utf8_.empty() && !focused_ && !is_empty_rect(edit_rect_px_)) {
        draw_placeholder_text(dc, edit_rect_px_, font_ui);
    }

    if (!query_utf8_.empty() && !is_empty_rect(clear_btn_rect_px_)) {
        if (pressed_clear_) {
            ::FillRect(dc, &clear_btn_rect_px_, brush_chrome);
            draw_bevel(dc, clear_btn_rect_px_, true, pen_hi, pen_face, pen_sh, pen_dark);
        }
        RECT glyph_rc = clear_btn_rect_px_;
        if (pressed_clear_) {
            ::OffsetRect(&glyph_rc, 1, 1);
        }
        draw_classic_caption_glyph(dc, glyph_rc, ClassicCaptionGlyph::Close, pal.text_muted,
                                   dpi_scale_);
    }
}

void SearchBar::sync_query_from_edit(bool notify) {
    const bool had_query = !query_utf8_.empty();
    std::wstring text_w = read_edit_text(edit_hwnd_);
    sanitize_utf16_surrogates_in_place(text_w);
    if (auto u8 = platform::wide_to_utf8(text_w); u8.has_value()) {
        query_utf8_ = std::move(*u8);
    } else {
        query_utf8_.clear();
    }

    const bool has_now = !query_utf8_.empty();
    if (!has_now) {
        cancel_clear_press();
    }
    if (had_query != has_now) {
        recompute_inner_rects();
        sync_edit_bounds(nullptr);
    }
    if (parent_hwnd_ != nullptr && !is_empty_rect(well_rect_px_)) {
        ::InvalidateRect(parent_hwnd_, &well_rect_px_, FALSE);
    }
    if (notify && callbacks_.on_query_changed) {
        callbacks_.on_query_changed(query_utf8_);
    }
}

bool SearchBar::handle_command(WPARAM wparam, LPARAM /*lparam*/) {
    if (LOWORD(wparam) != control_id_ || edit_hwnd_ == nullptr) {
        return false;
    }
    const UINT notify = HIWORD(wparam);
    if (notify == EN_CHANGE) {
        sync_query_from_edit(true);
        return true;
    }
    if (notify == EN_SETFOCUS || notify == EN_KILLFOCUS) {
        focused_ = (notify == EN_SETFOCUS);
        ::InvalidateRect(edit_hwnd_, nullptr, TRUE);
        if (parent_hwnd_ != nullptr && !is_empty_rect(well_rect_px_)) {
            ::InvalidateRect(parent_hwnd_, &well_rect_px_, FALSE);
        }
        return true;
    }
    return false;
}

bool SearchBar::hit_clear_button(int x_px, int y_px) const noexcept {
    return visible_ && !query_utf8_.empty() && pt_in_rect(clear_btn_rect_px_, x_px, y_px);
}

bool SearchBar::handle_lbutton_down(int x_px, int y_px) {
    if (!visible_ || !pt_in_rect(well_rect_px_, x_px, y_px)) {
        return false;
    }
    if (hit_clear_button(x_px, y_px)) {
        pressed_clear_ = true;
        if (parent_hwnd_ != nullptr) {
            ::SetCapture(parent_hwnd_);
            ::InvalidateRect(parent_hwnd_, &well_rect_px_, FALSE);
        }
        return true;
    }
    if (edit_hwnd_ != nullptr) {
        ::SetFocus(edit_hwnd_);
    }
    return true;
}

bool SearchBar::handle_lbutton_up(int x_px, int y_px) {
    if (!pressed_clear_) {
        return false;
    }
    pressed_clear_ = false;
    if (parent_hwnd_ != nullptr && ::GetCapture() == parent_hwnd_) {
        ::ReleaseCapture();
    }
    if (hit_clear_button(x_px, y_px)) {
        clear();
        if (edit_hwnd_ != nullptr) {
            ::SetFocus(edit_hwnd_);
        }
    } else if (parent_hwnd_ != nullptr && !is_empty_rect(well_rect_px_)) {
        ::InvalidateRect(parent_hwnd_, &well_rect_px_, FALSE);
    }
    return true;
}

void SearchBar::handle_capture_changed() noexcept {
    pressed_clear_ = false;
}

void SearchBar::focus_and_select_all() noexcept {
    if (edit_hwnd_ == nullptr) {
        return;
    }
    ::SetFocus(edit_hwnd_);
    ::SendMessageW(edit_hwnd_, EM_SETSEL, 0, -1);
}

void SearchBar::cancel_clear_press() noexcept {
    const bool was_pressed = pressed_clear_;
    pressed_clear_ = false;
    if (was_pressed && parent_hwnd_ != nullptr && ::GetCapture() == parent_hwnd_) {
        ::ReleaseCapture();
    }
}

void SearchBar::clear() {
    cancel_clear_press();
    if (edit_hwnd_ != nullptr && ::IsWindow(edit_hwnd_) != FALSE) {
        if (::GetWindowTextLengthW(edit_hwnd_) > 0) {
            ::SetWindowTextW(edit_hwnd_, L"");
            // Ensure query state & callback stay synchronized even if parent didn't route EN_CHANGE.
            if (!query_utf8_.empty()) {
                sync_query_from_edit(true);
            }
            return;
        }
    }
    if (!query_utf8_.empty()) {
        query_utf8_.clear();
        recompute_inner_rects();
        sync_edit_bounds(nullptr);
        if (parent_hwnd_ != nullptr && !is_empty_rect(well_rect_px_)) {
            ::InvalidateRect(parent_hwnd_, &well_rect_px_, FALSE);
        }
        if (callbacks_.on_query_changed) {
            callbacks_.on_query_changed(query_utf8_);
        }
    }
}

void SearchBar::perform_word_delete(bool backward) {
    if (edit_hwnd_ == nullptr) {
        return;
    }
    const std::wstring text = read_edit_text(edit_hwnd_);
    DWORD sel_start_dw = 0;
    DWORD sel_end_dw = 0;
    ::SendMessageW(edit_hwnd_, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start_dw),
                   reinterpret_cast<LPARAM>(&sel_end_dw));
    std::size_t sel_start = std::min<std::size_t>(sel_start_dw, text.size());
    std::size_t sel_end = std::min<std::size_t>(sel_end_dw, text.size());
    if (sel_start > sel_end) {
        std::swap(sel_start, sel_end);
    }
    if (sel_start != sel_end) {
        if (is_mid_surrogate_pair(text, sel_start)) {
            --sel_start;
        }
        if (is_mid_surrogate_pair(text, sel_end)) {
            ++sel_end;
        }
        ::SendMessageW(edit_hwnd_, EM_SETSEL, static_cast<WPARAM>(sel_start),
                       static_cast<LPARAM>(sel_end));
        ::SendMessageW(edit_hwnd_, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
        return;
    }

    std::size_t caret = sel_start;
    if (backward) {
        if (is_mid_surrogate_pair(text, caret)) {
            ++caret;
        }
        if (caret == 0) {
            return;
        }
        const std::size_t start = prev_word_start(text, caret);
        ::SendMessageW(edit_hwnd_, EM_SETSEL, static_cast<WPARAM>(start),
                       static_cast<LPARAM>(caret));
        ::SendMessageW(edit_hwnd_, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
    } else {
        if (is_mid_surrogate_pair(text, caret)) {
            --caret;
        }
        if (caret >= text.size()) {
            return;
        }
        const std::size_t end = next_word_end(text, caret);
        ::SendMessageW(edit_hwnd_, EM_SETSEL, static_cast<WPARAM>(caret), static_cast<LPARAM>(end));
        ::SendMessageW(edit_hwnd_, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
    }
}

LRESULT CALLBACK SearchBar::edit_subclass_proc(HWND hwnd,
                                               UINT msg,
                                               WPARAM wparam,
                                               LPARAM lparam) {
    auto* self = reinterpret_cast<SearchBar*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self != nullptr) {
        return self->handle_edit_message(hwnd, msg, wparam, lparam);
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT SearchBar::handle_edit_message(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    WNDPROC orig = orig_proc_;

    if (msg == WM_NCDESTROY) {
        edit_hwnd_ = nullptr;
        orig_proc_ = nullptr;
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (orig != nullptr) {
            ::SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig));
            return ::CallWindowProcW(orig, hwnd, msg, wparam, lparam);
        }
        return ::DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    if (msg == WM_KEYDOWN) {
        const bool ctrl = (query_key_state(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (query_key_state(VK_MENU) & 0x8000) != 0;
        const bool shift = (query_key_state(VK_SHIFT) & 0x8000) != 0;

        if (ctrl && !alt && !shift && wparam == 'A') {
            ::SendMessageW(hwnd, EM_SETSEL, 0, -1);
            return 0;
        }
        if (ctrl && !alt && wparam == VK_BACK) {
            perform_word_delete(true);
            return 0;
        }
        if (ctrl && !alt && wparam == VK_DELETE) {
            perform_word_delete(false);
            return 0;
        }
        if (!ctrl && !alt && wparam == VK_ESCAPE) {
            if (!query_utf8_.empty() || ::GetWindowTextLengthW(hwnd) > 0) {
                clear();
            } else if (callbacks_.on_escape_to_note) {
                callbacks_.on_escape_to_note();
            }
            return 0;
        }
        if (!ctrl && !alt && wparam == VK_UP) {
            if (callbacks_.on_navigate) {
                callbacks_.on_navigate(-1);
            }
            return 0;
        }
        if (!ctrl && !alt && wparam == VK_DOWN) {
            if (callbacks_.on_navigate) {
                callbacks_.on_navigate(+1);
            }
            return 0;
        }
        if (!ctrl && !alt && wparam == VK_RETURN) {
            if (callbacks_.on_activate_selected) {
                callbacks_.on_activate_selected();
            }
            return 0;
        }
    }

    if (msg == WM_CHAR) {
        // Suppress control chars / single-line EDIT beep for Ctrl+A (0x01), Ctrl+Backspace (0x7F),
        // Escape (0x1B), and Enter (0x0D).
        if (wparam == 0x01 || wparam == 0x7F || wparam == VK_ESCAPE || wparam == VK_RETURN) {
            return 0;
        }
    }

    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
        focused_ = (msg == WM_SETFOCUS);
        const LRESULT res = (orig != nullptr)
                                ? ::CallWindowProcW(orig, hwnd, msg, wparam, lparam)
                                : ::DefWindowProcW(hwnd, msg, wparam, lparam);
        ::InvalidateRect(hwnd, nullptr, TRUE);
        if (parent_hwnd_ != nullptr && !is_empty_rect(well_rect_px_)) {
            ::InvalidateRect(parent_hwnd_, &well_rect_px_, FALSE);
        }
        return res;
    }

    if (msg == WM_PAINT) {
        const LRESULT res = (orig != nullptr)
                                ? ::CallWindowProcW(orig, hwnd, msg, wparam, lparam)
                                : ::DefWindowProcW(hwnd, msg, wparam, lparam);
        if (!focused_ && ::GetWindowTextLengthW(hwnd) == 0) {
            if (HDC dc = ::GetDC(hwnd); dc != nullptr) {
                RECT cr{};
                if (::GetClientRect(hwnd, &cr) != FALSE && !is_empty_rect(cr)) {
                    draw_placeholder_text(dc, cr, font_);
                }
                ::ReleaseDC(hwnd, dc);
            }
        }
        return res;
    }

    if (orig != nullptr) {
        return ::CallWindowProcW(orig, hwnd, msg, wparam, lparam);
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

}  // namespace pin_notes::ui
