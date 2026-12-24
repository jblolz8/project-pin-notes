#pragma once

#include "core/NoteTypes.hpp"
#include "core/TextUtils.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pin_notes::core {

using SubscriptionId = std::uint64_t;
inline constexpr SubscriptionId kInvalidSubscriptionId = 0;

enum class NoteEventKind {
    NoteAdded,
    NoteDeleted,
    NoteClosed,
    NoteContentChanged,
    NoteMetadataChanged,
    NoteSyncChanged,
    NoteReloaded,
    NoteListReordered,
};

struct NoteEvent {
    NoteEventKind kind = NoteEventKind::NoteAdded;
    NoteId note_id = kInvalidNoteId;
};

struct OpenNoteResult {
    NoteId note_id = kInvalidNoteId;
    bool already_open = false;
    bool ok = false;
};

struct SaveAsCommitResult {
    bool ok = false;
    NoteId surviving_id = kInvalidNoteId;
    NoteId evicted_id = kInvalidNoteId;
    bool format_changed = false;
    NoteId obsolete_temp_file_id = kInvalidNoteId;
};

enum class CheckboxWriteAction {
    None,
    PersistTempNote,
    WriteOpenedNoteToDisk,
};

struct CheckboxToggleResult {
    bool patched = false;
    CheckboxWriteAction action = CheckboxWriteAction::None;
};

struct NoteDisplayTitle {
    std::string primary;
    std::string secondary;

    bool operator==(const NoteDisplayTitle&) const = default;
};

// Formats display title parts while preserving NoteRecord::title as the real filename.
NoteDisplayTitle format_note_display_title(const NoteRecord& note);

// Formats full display title ("<alias> (<title>)" for aliased Opened notes, else "<title>").
std::string format_note_full_display_title(const NoteRecord& note);

class NoteStore {
public:
    NoteStore() = default;
    NoteStore(const NoteStore&) = delete;
    NoteStore& operator=(const NoteStore&) = delete;
    NoteStore(NoteStore&&) = default;
    NoteStore& operator=(NoteStore&&) = default;
    ~NoteStore() = default;

    // Initialization & Session Restore
    NoteId create_first_launch_default();
    // Silently replaces all store state without emitting observer events.
    void restore_session(NoteId snapshot_next_note_id, std::vector<NoteRecord> restored_notes);

    // Temporary Notes
    NoteId create_temporary_note();
    bool rename_temporary_note(NoteId id, std::string_view new_title);
    bool delete_temporary_note(NoteId id);

    // Opened Notes & Content/Sync Mutations
    OpenNoteResult open_note(std::string_view display_path,
                             std::string_view canonical_key,
                             std::string_view raw_utf8_bytes);
    bool close_opened_note(NoteId id);
    // Sets per-note edit protection (valid for both Temporary and Opened notes).
    bool set_lock_mode(NoteId id, NoteLockMode mode);
    // Sets or clears optional display alias (Opened notes only; rejects invalid UTF-8/control chars).
    bool set_display_alias(NoteId id, std::string_view raw_alias);
    // Moves `id` in-place strictly among records of the same NoteKind (clamps target index to
    // kind_count - 1; returns false and emits zero events if unknown, <= 1 note, or unchanged).
    bool reorder_note(NoteId id, std::size_t target_index_within_kind);
    // Replaces note body when lock_mode == NoteLockMode::Unlocked (rejected under ViewOnly/ReadOnly).
    // Validates UTF-8 and strips any leading UTF-8 BOM while preserving has_utf8_bom.
    bool update_body(NoteId id, std::string_view new_bom_free_utf8);
    bool mark_saved(NoteId id);
    bool apply_external_reload(NoteId id, std::string_view raw_utf8_bytes);
    bool mark_missing(NoteId id);
    bool mark_external_change_pending(NoteId id);
    bool clear_missing_and_mark_conflict(NoteId id);
    bool set_sync_flags(NoteId id, SyncFlags flags);

    // Two-Phase Save As
    std::optional<NoteId> preview_save_as_collision(NoteId source_id,
                                                    std::string_view canonical_key) const;
    SaveAsCommitResult commit_save_as(NoteId source_id,
                                      std::string_view display_path,
                                      std::string_view canonical_key);

    // View Mode Checkbox Toggling (ADR-0003: permitted on Markdown notes under Unlocked/ViewOnly,
    // rejected under ReadOnly or PlainText).
    CheckboxToggleResult toggle_checkbox(NoteId id,
                                         std::uint64_t expected_revision,
                                         std::size_t mark_offset);

    // Re-Entrancy-Safe Observer Bus (null listener returns kInvalidSubscriptionId).
    SubscriptionId subscribe(std::function<void(const NoteEvent&)> listener);
    void unsubscribe(SubscriptionId id);

    // Read Queries (returned pointers/references may be invalidated by subsequent mutations).
    const NoteRecord* find(NoteId id) const noexcept;
    const NoteRecord* find_by_canonical_key(std::string_view canonical_key) const;
    const std::vector<NoteRecord>& notes() const noexcept;
    bool has_dirty_opened_notes() const noexcept;
    NoteId next_note_id() const noexcept;
    std::optional<NoteFormat> effective_format(NoteId id) const noexcept;

private:
    struct ListenerEntry {
        SubscriptionId id = kInvalidSubscriptionId;
        bool active = true;
        std::function<void(const NoteEvent&)> callback;
    };

    NoteRecord* find_mutable(NoteId id) noexcept;
    const NoteRecord* find_by_resolved_key(std::string_view resolved_key) const noexcept;
    NoteId allocate_note_id() noexcept;
    std::string allocate_next_untitled_title() const;
    void emit(NoteEvent event);
    void compact_listeners();

    NoteId next_note_id_ = 1;
    bool note_id_exhausted_ = false;
    std::vector<NoteRecord> notes_;
    SubscriptionId next_subscription_id_ = 1;
    std::vector<ListenerEntry> listeners_;
    std::size_t dispatch_depth_ = 0;
};

}  // namespace pin_notes::core
