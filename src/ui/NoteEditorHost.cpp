#include "ui/NoteEditorHost.hpp"

#include "core/TextUtils.hpp"
#include "platform/Utf8Win32.hpp"

#include <richedit.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace pin_notes::ui {

namespace {

class ScopedBoolGuard {
public:
    explicit ScopedBoolGuard(bool& flag) noexcept : flag_(flag), prev_(flag) {
        flag_ = true;
    }

    ~ScopedBoolGuard() noexcept {
        flag_ = prev_;
    }

    ScopedBoolGuard(const ScopedBoolGuard&) = delete;
    ScopedBoolGuard& operator=(const ScopedBoolGuard&) = delete;

private:
    bool& flag_;
    bool prev_;
};

class ScopedDispatchContext {
public:
    ScopedDispatchContext(bool& dispatching_flag,
                          core::NoteId& dispatched_note_id,
                          std::uint64_t& dispatched_generation,
                          core::NoteId active_note_id,
                          std::uint64_t active_generation) noexcept
        : flag_(dispatching_flag),
          prev_flag_(dispatching_flag),
          note_id_(dispatched_note_id),
          prev_note_id_(dispatched_note_id),
          generation_(dispatched_generation),
          prev_generation_(dispatched_generation) {
        flag_ = true;
        note_id_ = active_note_id;
        generation_ = active_generation;
    }

    ~ScopedDispatchContext() noexcept {
        flag_ = prev_flag_;
        note_id_ = prev_note_id_;
        generation_ = prev_generation_;
    }

    ScopedDispatchContext(const ScopedDispatchContext&) = delete;
    ScopedDispatchContext& operator=(const ScopedDispatchContext&) = delete;

private:
    bool& flag_;
    bool prev_flag_;
    core::NoteId& note_id_;
    core::NoteId prev_note_id_;
    std::uint64_t& generation_;
    std::uint64_t prev_generation_;
};

constexpr float kMinEditorDpiScale = 0.25f;
constexpr float kMaxEditorDpiScale = 16.0f;

float sanitize_dpi_scale(float dpi_scale) noexcept {
    if (!std::isfinite(dpi_scale) || dpi_scale <= 0.0f) {
        return 1.0f;
    }
    return std::clamp(dpi_scale, kMinEditorDpiScale, kMaxEditorDpiScale);
}

float sanitize_font_dip(float candidate) noexcept {
    return (std::isfinite(candidate) && candidate >= kMinBaseBodyFontDip) ? candidate
                                                                          : kMinBaseBodyFontDip;
}

// Matches MarkdownRenderer::build_layout font-size resolution across View <-> Edit mode toggles.
float resolve_editor_font_dip(const FontLoader* font_loader,
                              const Theme& theme,
                              bool monospace) noexcept {
    const float theme_dip = sanitize_font_dip(
        monospace ? theme.typography.code_dip : theme.typography.base_body_dip);
    const float loader_dip =
        (font_loader != nullptr) ? sanitize_font_dip(font_loader->base_body_font_dip())
                                 : kMinBaseBodyFontDip;
    return std::max({kMinBaseBodyFontDip, theme_dip, loader_dip});
}

LRESULT query_text_length_utf16(HWND hwnd) noexcept {
    GETTEXTLENGTHEX gtl{};
    gtl.flags = GTL_DEFAULT | GTL_NUMCHARS;
    gtl.codepage = 1200;  // UTF-16LE
    return ::SendMessageW(hwnd, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&gtl), 0);
}

std::string_view slice_before_first_nul(std::string_view text) noexcept {
    const std::size_t nul_pos = text.find('\0');
    return (nul_pos == std::string_view::npos) ? text : text.substr(0, nul_pos);
}

// Zero-allocation equivalence check matching core::restore_from_cr(cr_text, target) == raw_body
// so synchronous self-echo suppression never deep-copies the document on every keystroke while
// still distinguishing raw CRLF vs. LF mismatches on identical bare-'\r' text.
bool equals_restored_from_cr(std::string_view raw_body,
                             std::string_view cr_text,
                             core::LineEnding target) noexcept {
    const std::string_view eol = (target == core::LineEnding::Lf) ? "\n" : "\r\n";
    std::size_t raw_idx = 0;
    const std::size_t n = cr_text.size();
    for (std::size_t i = 0; i < n; ++i) {
        const char c = cr_text[i];
        if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < n && cr_text[i + 1] == '\n') {
                ++i;
            }
            if (raw_body.size() - raw_idx < eol.size()) {
                return false;
            }
            if (raw_body.compare(raw_idx, eol.size(), eol) != 0) {
                return false;
            }
            raw_idx += eol.size();
        } else {
            if (raw_idx >= raw_body.size() || raw_body[raw_idx] != c) {
                return false;
            }
            ++raw_idx;
        }
    }
    return raw_idx == raw_body.size();
}

}  // namespace

bool should_default_to_edit_mode(std::string_view bom_free_body) noexcept {
    return core::is_blank_utf8(bom_free_body);
}

NoteEditorHost::~NoteEditorHost() noexcept {
    destroy();
}

bool NoteEditorHost::create(HWND parent_hwnd,
                            const FontLoader* font_loader,
                            const Theme* theme,
                            float dpi_scale,
                            std::uint16_t control_id,
                            bool monospace) {
    destroy();

    if (parent_hwnd == nullptr || ::IsWindow(parent_hwnd) == FALSE) {
        return false;
    }

    // Ensure STA COM is initialized on the UI thread before hosting RICHEDIT50W:
    // Msftedit.dll dereferences thread COM/TSF state when destroying the last RichEdit window
    // after multi-script/CJK/emoji edits.
    platform::ScopedStaCom com_guard{};
    if (!com_guard.init()) {
        return false;
    }

    platform::UniqueHModule module(::LoadLibraryW(L"Msftedit.dll"));
    if (!module) {
        return false;
    }

    const DWORD style = WS_CHILD | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN |
                        ES_NOHIDESEL;
    HWND child = ::CreateWindowExW(
        0, MSFTEDIT_CLASS, L"", style, 0, 0, 0, 0, parent_hwnd,
        reinterpret_cast<HMENU>(static_cast<std::uintptr_t>(control_id)),
        ::GetModuleHandleW(nullptr), nullptr);
    if (child == nullptr) {
        return false;
    }

    sta_com_ = std::move(com_guard);
    msftedit_module_ = std::move(module);
    hwnd_ = child;
    control_id_ = control_id;
    font_loader_ = font_loader;
    theme_ = (theme != nullptr) ? *theme : default_win98_theme();
    dpi_scale_ = sanitize_dpi_scale(dpi_scale);
    monospace_ = monospace;

    {
        ScopedBoolGuard guard(suppress_change_);
        ::SendMessageW(
            hwnd_, EM_SETTEXTMODE,
            static_cast<WPARAM>(TM_PLAINTEXT | TM_MULTILEVELUNDO | TM_MULTICODEPAGE), 0);
        ::SendMessageW(hwnd_, EM_EXLIMITTEXT, 0, static_cast<LPARAM>(kDefaultEditorMaxChars));
        ::SendMessageW(hwnd_, EM_SETTARGETDEVICE, 0, 0);
        ::SendMessageW(hwnd_, EM_SETEVENTMASK, 0, static_cast<LPARAM>(ENM_CHANGE));
        apply_font_and_theme();
        apply_formatting_rect();
    }

    return true;
}

void NoteEditorHost::destroy() noexcept {
    ScopedBoolGuard guard(suppress_change_);
    if (hwnd_ != nullptr) {
        if (::IsWindow(hwnd_) != FALSE) {
            ::DestroyWindow(hwnd_);
        }
        hwnd_ = nullptr;
    }
    font_.reset();
    // Never unload Msftedit.dll or tear down STA COM while executing synchronously inside an
    // EN_CHANGE callback dispatched by Msftedit.dll (would unmap code still on the call stack).
    // Subsequent destroy()/create()/destructor outside dispatch releases them cleanly.
    if (!dispatching_user_edit_) {
        msftedit_module_.reset();
        sta_com_.reset();
    }
    loaded_note_id_ = core::kInvalidNoteId;
    loaded_revision_ = 0;
    loaded_line_ending_ = core::LineEnding::Crlf;
    loaded_cr_text_.clear();
    read_wide_scratch_.clear();
    read_wide_scratch_.shrink_to_fit();
    ++snapshot_generation_;
}

HWND NoteEditorHost::hwnd() const noexcept {
    return is_created() ? hwnd_ : nullptr;
}

bool NoteEditorHost::is_created() const noexcept {
    return hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE;
}

std::uint16_t NoteEditorHost::control_id() const noexcept {
    return control_id_;
}

void NoteEditorHost::set_bounds(const RECT& bounds) noexcept {
    if (!is_created()) {
        return;
    }
    const int x = static_cast<int>(bounds.left);
    const int y = static_cast<int>(bounds.top);
    const std::int64_t raw_w =
        static_cast<std::int64_t>(bounds.right) - static_cast<std::int64_t>(bounds.left);
    const std::int64_t raw_h =
        static_cast<std::int64_t>(bounds.bottom) - static_cast<std::int64_t>(bounds.top);
    const int w = static_cast<int>(std::clamp<std::int64_t>(
        raw_w, 0, static_cast<std::int64_t>(std::numeric_limits<int>::max())));
    const int h = static_cast<int>(std::clamp<std::int64_t>(
        raw_h, 0, static_cast<std::int64_t>(std::numeric_limits<int>::max())));
    ::SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    apply_formatting_rect();
}

void NoteEditorHost::refresh_formatting_rect() noexcept {
    apply_formatting_rect();
}

void NoteEditorHost::set_visible(bool visible) noexcept {
    if (!is_created()) {
        return;
    }
    ::ShowWindow(hwnd_, visible ? SW_SHOWNA : SW_HIDE);
}

bool NoteEditorHost::is_visible() const noexcept {
    if (!is_created()) {
        return false;
    }
    return (::GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_VISIBLE) != 0;
}

void NoteEditorHost::focus() noexcept {
    if (is_created()) {
        ::SetFocus(hwnd_);
    }
}

void NoteEditorHost::set_dpi_scale(float dpi_scale) noexcept {
    dpi_scale_ = sanitize_dpi_scale(dpi_scale);
    if (is_created()) {
        apply_font_and_theme();
        apply_formatting_rect();
    }
}

float NoteEditorHost::dpi_scale() const noexcept {
    return dpi_scale_;
}

void NoteEditorHost::set_theme(const Theme* theme) noexcept {
    theme_ = (theme != nullptr) ? *theme : default_win98_theme();
    if (is_created()) {
        apply_font_and_theme();
        apply_formatting_rect();
    }
}

void NoteEditorHost::set_monospace(bool monospace) noexcept {
    if (monospace_ == monospace) {
        return;
    }
    monospace_ = monospace;
    if (is_created()) {
        apply_font_and_theme();
        apply_formatting_rect();
    }
}

HFONT NoteEditorHost::font_handle() const noexcept {
    return font_.get();
}

bool NoteEditorHost::undo() noexcept {
    return is_created() && ::SendMessageW(hwnd_, EM_UNDO, 0, 0) != 0;
}

bool NoteEditorHost::redo() noexcept {
    return is_created() && ::SendMessageW(hwnd_, EM_REDO, 0, 0) != 0;
}

bool NoteEditorHost::can_undo() const noexcept {
    return is_created() && ::SendMessageW(hwnd_, EM_CANUNDO, 0, 0) != 0;
}

bool NoteEditorHost::can_redo() const noexcept {
    return is_created() && ::SendMessageW(hwnd_, EM_CANREDO, 0, 0) != 0;
}

std::optional<std::string> NoteEditorHost::try_read_cr_text_utf8() const {
    if (!is_created()) {
        return std::nullopt;
    }

    const LRESULT raw_len = query_text_length_utf16(hwnd_);
    if (raw_len < 0) {
        return std::nullopt;
    }
    if (raw_len == 0) {
        return std::string{};
    }

    const std::size_t char_count = static_cast<std::size_t>(raw_len);
    const std::size_t max_wchars =
        static_cast<std::size_t>(std::numeric_limits<DWORD>::max()) / sizeof(wchar_t);
    if (char_count >= max_wchars) {
        return std::nullopt;
    }

    read_wide_scratch_.resize(char_count + 1u);
    GETTEXTEX gt{};
    gt.cb = static_cast<DWORD>(read_wide_scratch_.size() * sizeof(wchar_t));
    gt.flags = GT_DEFAULT;  // Strictly GT_DEFAULT (NEVER GT_USECRLF) to keep bare '\r'.
    gt.codepage = 1200;     // UTF-16LE
    gt.lpDefaultChar = nullptr;
    gt.lpUsedDefChar = nullptr;

    const LRESULT copied = ::SendMessageW(
        hwnd_, EM_GETTEXTEX, reinterpret_cast<WPARAM>(&gt),
        reinterpret_cast<LPARAM>(read_wide_scratch_.data()));
    // raw_len > 0 guarantees a non-empty buffer; copied <= 0 indicates a Win32 readback failure.
    if (copied <= 0) {
        return std::nullopt;
    }

    const std::size_t actual = std::min<std::size_t>(static_cast<std::size_t>(copied), char_count);
    return platform::wide_to_utf8(std::wstring_view(read_wide_scratch_.data(), actual));
}

std::string NoteEditorHost::read_cr_text_utf8() const {
    if (auto text = try_read_cr_text_utf8(); text.has_value()) {
        return std::move(*text);
    }
    return {};
}

void NoteEditorHost::set_edit_callback(EditCallback callback) {
    on_user_edit_ = std::move(callback);
}

void NoteEditorHost::acknowledge_revision(core::NoteId note_id, std::uint64_t revision) noexcept {
    if (note_id != core::kInvalidNoteId && note_id == loaded_note_id_) {
        loaded_revision_ = revision;
        ++snapshot_generation_;
    }
}

bool NoteEditorHost::load_note(const core::NoteRecord& rec) {
    if (!is_created() || rec.id == core::kInvalidNoteId) {
        return false;
    }

    if (rec.id == loaded_note_id_ && rec.content_revision == loaded_revision_) {
        return true;
    }

    std::string cr_text = core::normalize_to_cr(slice_before_first_nul(rec.body));
    auto wide = platform::utf8_to_wide(cr_text);
    if (!wide.has_value()) {
        return false;
    }

    {
        ScopedBoolGuard guard(suppress_change_);
        if (!set_editor_text_wide(*wide)) {
            return false;
        }
        ::SendMessageW(hwnd_, EM_EMPTYUNDOBUFFER, 0, 0);
        CHARRANGE top{0, 0};
        ::SendMessageW(hwnd_, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&top));
        ::SendMessageW(hwnd_, EM_SCROLLCARET, 0, 0);
        apply_formatting_rect();
    }

    loaded_note_id_ = rec.id;
    loaded_revision_ = rec.content_revision;
    loaded_line_ending_ = rec.line_ending;
    // Refresh from RichEdit's canonicalized buffer (e.g. U+2028 -> '\v', U+2029 -> '\r') so
    // unchanged-content checks never false-dirty on spurious EN_CHANGE notifications.
    if (auto canonical = try_read_cr_text_utf8(); canonical.has_value()) {
        loaded_cr_text_ = std::move(*canonical);
    } else {
        loaded_cr_text_ = std::move(cr_text);
    }
    ++snapshot_generation_;
    return true;
}

bool NoteEditorHost::sync_from_store(const core::NoteRecord& rec) {
    if (!is_created() || loaded_note_id_ == core::kInvalidNoteId || rec.id != loaded_note_id_) {
        return false;
    }

    if (rec.content_revision == loaded_revision_) {
        return false;
    }

    // Suppress synchronous NoteStore observer self-echo strictly when the notification targets
    // the exact note and generation currently being dispatched with identical restored bytes.
    // Preserves loaded_line_ending_ on true self-echoes across transient single-line edits,
    // while allowing re-entrant cross-note switches, same-text EOL flips, and intervening updates.
    if (dispatching_user_edit_ && rec.id == dispatched_note_id_ &&
        snapshot_generation_ == dispatched_generation_ &&
        equals_restored_from_cr(rec.body, loaded_cr_text_, loaded_line_ending_)) {
        loaded_revision_ = rec.content_revision;
        return false;
    }

    std::string cr_text = core::normalize_to_cr(slice_before_first_nul(rec.body));
    auto wide = platform::utf8_to_wide(cr_text);
    if (!wide.has_value()) {
        return false;
    }

    CHARRANGE old_sel{0, 0};
    ::SendMessageW(hwnd_, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&old_sel));

    {
        ScopedBoolGuard guard(suppress_change_);
        if (!set_editor_text_wide(*wide)) {
            return false;
        }
        ::SendMessageW(hwnd_, EM_EMPTYUNDOBUFFER, 0, 0);
        const LRESULT new_len = query_text_length_utf16(hwnd_);
        const LONG max_cp =
            (new_len > 0)
                ? static_cast<LONG>(std::min<LRESULT>(
                      new_len, static_cast<LRESULT>(std::numeric_limits<LONG>::max())))
                : 0;
        CHARRANGE clamped{
            std::clamp<LONG>(old_sel.cpMin, 0, max_cp),
            std::clamp<LONG>(old_sel.cpMax, 0, max_cp),
        };
        ::SendMessageW(hwnd_, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&clamped));
        apply_formatting_rect();
    }

    loaded_revision_ = rec.content_revision;
    loaded_line_ending_ = rec.line_ending;
    if (auto canonical = try_read_cr_text_utf8(); canonical.has_value()) {
        loaded_cr_text_ = std::move(*canonical);
    } else {
        loaded_cr_text_ = std::move(cr_text);
    }
    ++snapshot_generation_;
    return true;
}

void NoteEditorHost::clear_note() noexcept {
    loaded_note_id_ = core::kInvalidNoteId;
    loaded_revision_ = 0;
    loaded_line_ending_ = core::LineEnding::Crlf;
    loaded_cr_text_.clear();
    read_wide_scratch_.clear();
    read_wide_scratch_.shrink_to_fit();
    ++snapshot_generation_;

    if (!is_created()) {
        return;
    }

    ScopedBoolGuard guard(suppress_change_);
    const std::wstring empty_text;
    set_editor_text_wide(empty_text);
    ::SendMessageW(hwnd_, EM_EMPTYUNDOBUFFER, 0, 0);
    CHARRANGE top{0, 0};
    ::SendMessageW(hwnd_, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&top));
}

bool NoteEditorHost::handle_command(WPARAM wparam, LPARAM lparam) {
    if (!is_created()) {
        return false;
    }
    if (HIWORD(wparam) != EN_CHANGE || LOWORD(wparam) != control_id_ ||
        reinterpret_cast<HWND>(lparam) != hwnd_) {
        return false;
    }
    if (suppress_change_ || loaded_note_id_ == core::kInvalidNoteId) {
        return false;
    }

    auto current_opt = try_read_cr_text_utf8();
    if (!current_opt.has_value()) {
        return false;
    }

    std::string current_cr_text = std::move(*current_opt);
    // CRITICAL LineEnding::Mixed & false-dirty guard: never emit edits when content is unchanged.
    if (current_cr_text == loaded_cr_text_) {
        return false;
    }

    std::string restored = core::restore_from_cr(current_cr_text, loaded_line_ending_);
    loaded_cr_text_ = std::move(current_cr_text);
    const core::NoteId edited_note_id = loaded_note_id_;

    if (on_user_edit_) {
        EditCallback callback = on_user_edit_;
        const std::uint64_t dispatch_generation = ++snapshot_generation_;
        ScopedDispatchContext dispatch_guard(
            dispatching_user_edit_, dispatched_note_id_, dispatched_generation_,
            edited_note_id, dispatch_generation);
        const std::uint64_t new_revision = callback(edited_note_id, std::move(restored));
        // Only apply the returned revision if no re-entrant load_note/sync_from_store/clear_note
        // or acknowledge_revision superseded the snapshot during callback execution.
        if (new_revision != 0 && is_created() && loaded_note_id_ == edited_note_id &&
            snapshot_generation_ == dispatch_generation) {
            loaded_revision_ = new_revision;
        }
    }

    return true;
}

core::NoteId NoteEditorHost::loaded_note_id() const noexcept {
    return loaded_note_id_;
}

std::uint64_t NoteEditorHost::loaded_revision() const noexcept {
    return loaded_revision_;
}

core::LineEnding NoteEditorHost::loaded_line_ending() const noexcept {
    return loaded_line_ending_;
}

bool NoteEditorHost::set_editor_text_wide(const std::wstring& wide_text) noexcept {
    if (!is_created()) {
        return false;
    }
    SETTEXTEX st{};
    st.flags = ST_DEFAULT;
    st.codepage = 1200;  // UTF-16LE
    const LRESULT copied = ::SendMessageW(
        hwnd_, EM_SETTEXTEX, reinterpret_cast<WPARAM>(&st),
        reinterpret_cast<LPARAM>(wide_text.c_str()));
    return (copied > 0) || (copied == 0 && wide_text.empty());
}

void NoteEditorHost::apply_font_and_theme() noexcept {
    if (!is_created()) {
        return;
    }

    ScopedBoolGuard guard(suppress_change_);

    const float size_dip = resolve_editor_font_dip(font_loader_, theme_, monospace_);
    platform::UniqueGdiObject<HFONT> new_font{};
    if (font_loader_ != nullptr) {
        new_font = font_loader_->create_gdi_font(monospace_, size_dip, dpi_scale_, FW_MEDIUM, false);
    } else {
        FontLoader fallback_loader{};
        new_font =
            fallback_loader.create_gdi_font(monospace_, size_dip, dpi_scale_, FW_MEDIUM, false);
    }

    if (new_font) {
        ::SendMessageW(hwnd_, WM_SETFONT, reinterpret_cast<WPARAM>(new_font.get()),
                       MAKELPARAM(TRUE, 0));
        font_ = std::move(new_font);
    }

    ::SendMessageW(hwnd_, EM_SETBKGNDCOLOR, 0, static_cast<LPARAM>(theme_.palette.surface));

    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR;
    cf.dwEffects = 0;  // Clear CFE_AUTOCOLOR so explicit Win98 text_primary is honored.
    cf.crTextColor = theme_.palette.text_primary;
    ::SendMessageW(hwnd_, EM_SETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&cf));
}

void NoteEditorHost::apply_formatting_rect() noexcept {
    if (!is_created()) {
        return;
    }

    const int pad_x = std::max(0, dip_to_px(kNotePagePaddingXDip, dpi_scale_));
    const int pad_y = std::max(0, dip_to_px(kNotePagePaddingYDip, dpi_scale_));

    ScopedBoolGuard guard(suppress_change_);

    // Bounded re-application: on narrow widths, EM_SETRECT can cause RICHEDIT50W to wrap text
    // and toggle WS_VSCROLL, shrinking GetClientRect while retaining pre-scrollbar insets
    // (producing an inverted EM_GETRECT unless re-applied against the updated client rect).
    constexpr int kMaxPasses = 3;
    for (int pass = 0; pass < kMaxPasses; ++pass) {
        RECT client{};
        if (::GetClientRect(hwnd_, &client) == FALSE) {
            return;
        }

        const int cw = static_cast<int>(client.right - client.left);
        const int ch = static_cast<int>(client.bottom - client.top);
        if (cw <= 0 || ch <= 0) {
            return;
        }

        // Clamp safely when the client rect is narrower/shorter than 2 * pad so RICHEDIT50W
        // never receives an inverted formatting rectangle.
        const int eff_pad_x = std::min(pad_x, std::max(0, (cw - 1) / 2));
        const int eff_pad_y = std::min(pad_y, std::max(0, (ch - 1) / 2));

        RECT fmt_rc{
            client.left + eff_pad_x,
            client.top + eff_pad_y,
            std::max<LONG>(client.left + eff_pad_x + 1, client.right - eff_pad_x),
            std::max<LONG>(client.top + eff_pad_y + 1, client.bottom - eff_pad_y),
        };

        RECT cur_rc{};
        ::SendMessageW(hwnd_, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&cur_rc));
        if (cur_rc.left == fmt_rc.left && cur_rc.top == fmt_rc.top &&
            cur_rc.right == fmt_rc.right && cur_rc.bottom == fmt_rc.bottom) {
            break;
        }

        ::SendMessageW(hwnd_, EM_SETRECT, 0, reinterpret_cast<LPARAM>(&fmt_rc));

        RECT post_client{};
        if (::GetClientRect(hwnd_, &post_client) == FALSE) {
            return;
        }
        if (post_client.left == client.left && post_client.top == client.top &&
            post_client.right == client.right && post_client.bottom == client.bottom) {
            break;
        }
    }
}

}  // namespace pin_notes::ui
