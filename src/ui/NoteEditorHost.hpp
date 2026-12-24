#pragma once

#include "core/NoteTypes.hpp"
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

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace pin_notes::ui {

inline constexpr std::uint16_t kDefaultEditorControlId = 1001;
inline constexpr std::uint32_t kDefaultEditorMaxChars = 16u * 1024u * 1024u;

// Invoked only when user-driven RICHEDIT50W edits change the note's normalized text.
// Returns the updated NoteRecord::content_revision (or 0 if caller calls acknowledge_revision
// or updates synchronously via NoteStore observers).
using EditCallback =
    std::function<std::uint64_t(core::NoteId note_id, std::string restored_utf8_body)>;

// Empty-Note Auto-Edit Policy (PRODUCT_SPEC.md §2.2 & §5.1):
// Empty or whitespace-only .md/.txt notes open in Edit Mode; non-empty notes open in View Mode.
bool should_default_to_edit_mode(std::string_view bom_free_body) noexcept;

// RAII host for a child RICHEDIT50W plain-text editor control enforcing ADR-0004 line-ending
// preservation, LineEnding::Mixed no-rewrite guard, and self-echo suppression.
// Threading/lifetime invariants:
// - Must be created, used, and destroyed on the same STA UI thread (acquires ScopedStaCom).
// - When non-null, font_loader passed to create() is borrowed and must outlive NoteEditorHost.
// - Theme is copied by value into NoteEditorHost so callers may pass temporary Theme instances.
class NoteEditorHost {
public:
    NoteEditorHost() noexcept = default;
    ~NoteEditorHost() noexcept;

    NoteEditorHost(const NoteEditorHost&) = delete;
    NoteEditorHost& operator=(const NoteEditorHost&) = delete;
    NoteEditorHost(NoteEditorHost&&) = delete;
    NoteEditorHost& operator=(NoteEditorHost&&) = delete;

    bool create(HWND parent_hwnd,
                const FontLoader* font_loader,
                const Theme* theme = &default_win98_theme(),
                float dpi_scale = 1.0f,
                std::uint16_t control_id = kDefaultEditorControlId,
                bool monospace = false);

    void destroy() noexcept;

    HWND hwnd() const noexcept;
    bool is_created() const noexcept;
    std::uint16_t control_id() const noexcept;

    void set_bounds(const RECT& bounds) noexcept;
    void refresh_formatting_rect() noexcept;
    void set_visible(bool visible) noexcept;
    bool is_visible() const noexcept;
    void focus() noexcept;

    void set_dpi_scale(float dpi_scale) noexcept;
    float dpi_scale() const noexcept;
    void set_theme(const Theme* theme) noexcept;
    void set_monospace(bool monospace) noexcept;
    void refresh_font() noexcept;
    HFONT font_handle() const noexcept;

    bool undo() noexcept;
    bool redo() noexcept;
    bool can_undo() const noexcept;
    bool can_redo() const noexcept;

    // Fallibly reads the current bare-'\r' UTF-8 text from RICHEDIT50W via EM_GETTEXTEX(GT_DEFAULT).
    // Returns std::nullopt if the control is uncreated, Win32 readback fails, or UTF-16 is invalid
    // (e.g. lone surrogate), allowing callers to distinguish errors from genuinely empty notes.
    std::optional<std::string> try_read_cr_text_utf8() const;

    // Convenience wrapper returning empty string if try_read_cr_text_utf8() fails.
    std::string read_cr_text_utf8() const;

    void set_edit_callback(EditCallback callback);
    void acknowledge_revision(core::NoteId note_id, std::uint64_t revision) noexcept;

    // Binds a NoteRecord into the editor. If rec.id and rec.content_revision already match the
    // loaded snapshot, acts as a safe no-op preserving caret and undo stack across View<->Edit.
    bool load_note(const core::NoteRecord& rec);

    // Synchronizes external/peer NoteStore changes into the editor while suppressing self-echoes
    // and preserving/clamping the existing caret/selection.
    bool sync_from_store(const core::NoteRecord& rec);

    // Clears editor contents and unbinds any active note without emitting on_user_edit.
    void clear_note() noexcept;

    // Handles parent WM_COMMAND notifications; returns true iff a genuine user edit was processed.
    bool handle_command(WPARAM wparam, LPARAM lparam);

    core::NoteId loaded_note_id() const noexcept;
    std::uint64_t loaded_revision() const noexcept;
    core::LineEnding loaded_line_ending() const noexcept;

private:
    bool set_editor_text_wide(const std::wstring& wide_text) noexcept;
    void apply_font_and_theme() noexcept;
    void apply_formatting_rect() noexcept;

    // Destruction order invariant: hwnd_ is destroyed in destroy() BEFORE font_, msftedit_module_,
    // and STA COM teardown (sta_com_).
    platform::ScopedStaCom sta_com_{};
    platform::UniqueHModule msftedit_module_{};
    platform::UniqueGdiObject<HFONT> font_{};
    HWND hwnd_ = nullptr;
    std::uint16_t control_id_ = kDefaultEditorControlId;
    const FontLoader* font_loader_ = nullptr;
    Theme theme_ = default_win98_theme();
    float dpi_scale_ = 1.0f;
    bool monospace_ = false;

    core::NoteId loaded_note_id_ = core::kInvalidNoteId;
    std::uint64_t loaded_revision_ = 0;
    core::LineEnding loaded_line_ending_ = core::LineEnding::Crlf;
    std::string loaded_cr_text_;
    std::uint64_t snapshot_generation_ = 0;
    mutable std::wstring read_wide_scratch_;

    bool suppress_change_ = false;
    bool dispatching_user_edit_ = false;
    core::NoteId dispatched_note_id_ = core::kInvalidNoteId;
    std::uint64_t dispatched_generation_ = 0;
    EditCallback on_user_edit_{};
};

}  // namespace pin_notes::ui
