#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pin_notes::core {

using NoteId = std::uint64_t;
inline constexpr NoteId kInvalidNoteId = 0;

enum class NoteKind {
    Temporary,
    Opened,
};

enum class NoteFormat {
    Markdown,
    PlainText,
};

enum class ChaptersVisibility {
    Expanded,
    Collapsed,
};

enum class LayerMode {
    Normal,
    AlwaysOnTop,
    DesktopPinned,
};

enum class LineEnding {
    Crlf,
    Lf,
    Mixed,
};

struct SyncFlags {
    bool dirty = false;
    bool missing = false;
    bool external_change_pending = false;

    constexpr bool is_clean() const noexcept {
        return !dirty && !missing;
    }

    constexpr bool operator==(const SyncFlags&) const noexcept = default;
};

struct NoteRecord {
    NoteId id = kInvalidNoteId;
    NoteKind kind = NoteKind::Temporary;
    std::string title;
    std::string display_path;
    std::string canonical_key;
    // Invariant: strictly BOM-free valid UTF-8 with original CRLF/LF/Mixed line endings preserved.
    std::string body;
    bool has_utf8_bom = false;
    LineEnding line_ending = LineEnding::Crlf;
    SyncFlags sync{};
    std::uint64_t content_revision = 0;
};

struct OpenedNoteEntry {
    NoteId id = kInvalidNoteId;
    std::string display_path;
};

struct WindowBounds {
    int x = 100;
    int y = 100;
    int width = 960;
    int height = 640;

    constexpr bool operator==(const WindowBounds&) const noexcept = default;
};

struct MainWindowState {
    bool visible = true;
    LayerMode layer = LayerMode::Normal;
    WindowBounds bounds{};
    bool chapters_collapsed = false;

    constexpr bool operator==(const MainWindowState&) const noexcept = default;
};

struct PopOutWindowState {
    NoteId note_id = kInvalidNoteId;
    LayerMode layer = LayerMode::Normal;
    WindowBounds bounds{160, 160, 520, 480};
    bool chapters_collapsed = false;

    constexpr bool operator==(const PopOutWindowState&) const noexcept = default;
};

struct SessionSnapshot {
    std::uint32_t format_version = 1;
    NoteId next_note_id = 1;
    NoteId active_note_id = kInvalidNoteId;
    std::vector<NoteRecord> temp_notes;
    std::vector<OpenedNoteEntry> opened_notes;
    MainWindowState main_window{};
    std::vector<PopOutWindowState> popouts;
};

}  // namespace pin_notes::core
