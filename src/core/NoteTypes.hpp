#pragma once

#include <array>
#include <cstddef>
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

// Per-note edit protection (enforced in NoteStore):
// - Unlocked: all edits permitted.
// - ViewOnly: update_body rejected; Markdown toggle_checkbox permitted (ADR-0003).
// - ReadOnly: both update_body and toggle_checkbox rejected.
enum class NoteLockMode : std::uint8_t {
    Unlocked = 0,
    ViewOnly = 1,
    ReadOnly = 2,
};

constexpr bool is_valid_lock_mode(NoteLockMode mode) noexcept {
    return mode == NoteLockMode::Unlocked || mode == NoteLockMode::ViewOnly ||
           mode == NoteLockMode::ReadOnly;
}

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
    NoteLockMode lock_mode = NoteLockMode::Unlocked;
    // Invariant: Opened notes only; normalized BOM/space-trimmed valid UTF-8 with zero ASCII
    // control bytes (via normalize_display_alias). Always empty on Temporary notes.
    std::string display_alias{};
};

struct OpenedNoteEntry {
    NoteId id = kInvalidNoteId;
    std::string display_path{};
    std::string display_alias{};
    NoteLockMode lock_mode = NoteLockMode::Unlocked;

    bool operator==(const OpenedNoteEntry&) const = default;
};

inline constexpr int kDefaultLeftPanelWidthDip = 240;
inline constexpr int kMinLeftPanelWidthDip = 140;
inline constexpr int kMaxLeftPanelWidthDip = 420;

inline constexpr int kDefaultChaptersPanelWidthDip = 220;
inline constexpr int kMinChaptersPanelWidthDip = 140;
inline constexpr int kMaxChaptersPanelWidthDip = 380;

inline constexpr int kDefaultViewerFontSizeDip = 12;
inline constexpr std::array<int, 6> kViewerFontSizePresetsDip = {12, 13, 14, 16, 18, 20};

// Clamps raw_dip to [12, 20] and snaps to the nearest preset in kViewerFontSizePresetsDip.
// Exact midpoints (15, 17, 19) tie-break consistently downward (14, 16, 18).
constexpr int normalize_viewer_font_size_dip(int raw_dip) noexcept {
    if (raw_dip <= kViewerFontSizePresetsDip.front()) {
        return kViewerFontSizePresetsDip.front();
    }
    if (raw_dip >= kViewerFontSizePresetsDip.back()) {
        return kViewerFontSizePresetsDip.back();
    }
    int best = kViewerFontSizePresetsDip.front();
    int best_dist = raw_dip - best;
    for (std::size_t i = 1; i < kViewerFontSizePresetsDip.size(); ++i) {
        const int preset = kViewerFontSizePresetsDip[i];
        const int dist = (raw_dip >= preset) ? (raw_dip - preset) : (preset - raw_dip);
        if (dist < best_dist) {
            best = preset;
            best_dist = dist;
        }
    }
    return best;
}

// Steps current_dip by delta preset slots within kViewerFontSizePresetsDip, clamping at [12, 20].
constexpr int step_viewer_font_size_dip(int current_dip, int delta) noexcept {
    const int normalized = normalize_viewer_font_size_dip(current_dip);
    std::size_t idx = 0;
    for (std::size_t i = 0; i < kViewerFontSizePresetsDip.size(); ++i) {
        if (kViewerFontSizePresetsDip[i] == normalized) {
            idx = i;
            break;
        }
    }
    if (delta > 0) {
        const std::size_t max_steps = (kViewerFontSizePresetsDip.size() - 1u) - idx;
        const std::size_t steps =
            (static_cast<std::size_t>(delta) > max_steps) ? max_steps
                                                          : static_cast<std::size_t>(delta);
        idx += steps;
    } else if (delta < 0) {
        const std::size_t mag = static_cast<std::size_t>(0u - static_cast<unsigned int>(delta));
        idx = (mag >= idx) ? 0u : (idx - mag);
    }
    return kViewerFontSizePresetsDip[idx];
}

constexpr int clamp_left_panel_width_dip(int w) noexcept {
    if (w < kMinLeftPanelWidthDip) {
        return kMinLeftPanelWidthDip;
    }
    if (w > kMaxLeftPanelWidthDip) {
        return kMaxLeftPanelWidthDip;
    }
    return w;
}

constexpr int clamp_chapters_panel_width_dip(int w) noexcept {
    if (w < kMinChaptersPanelWidthDip) {
        return kMinChaptersPanelWidthDip;
    }
    if (w > kMaxChaptersPanelWidthDip) {
        return kMaxChaptersPanelWidthDip;
    }
    return w;
}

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
    bool left_panel_collapsed = false;
    int left_panel_width_dip = kDefaultLeftPanelWidthDip;
    int chapters_panel_width_dip = kDefaultChaptersPanelWidthDip;

    constexpr bool operator==(const MainWindowState&) const noexcept = default;
};

struct PopOutWindowState {
    NoteId note_id = kInvalidNoteId;
    LayerMode layer = LayerMode::Normal;
    WindowBounds bounds{160, 160, 520, 480};
    bool chapters_collapsed = false;
    int chapters_panel_width_dip = kDefaultChaptersPanelWidthDip;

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
    int viewer_font_size_dip = kDefaultViewerFontSizeDip;
};

}  // namespace pin_notes::core
