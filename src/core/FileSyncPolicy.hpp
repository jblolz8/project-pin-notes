#pragma once

#include "core/NoteTypes.hpp"
#include "core/TextUtils.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace pin_notes::core {

inline constexpr std::uint64_t kDefaultSelfWriteTtlMs = 2000;

enum class ExternalFileEvent {
    Modified,
    Deleted,
    Reappeared,
};

enum class SyncAction {
    Ignore,
    AutoReload,
    SetExternalChangePending,
    MarkMissing,
    ClearMissingAndAutoReload,
    ClearMissingAndSetConflict,
};

// Authoritative state-machine output; callers should commit next_flags as a whole
// (e.g., via NoteStore::set_sync_flags) rather than partial flag mutators.
struct SyncDecision {
    SyncAction action = SyncAction::Ignore;
    SyncFlags next_flags{};

    constexpr bool operator==(const SyncDecision&) const noexcept = default;
};

// Pure state-machine transition for external filesystem events on an Opened Note.
//
// Truth-table contract:
// - Modified:
//   * self_write_suppressed && !current.missing -> {Ignore, current}
//   * current.missing && !current.dirty         -> {ClearMissingAndAutoReload, {false, false, false}}
//   * current.missing && current.dirty          -> {ClearMissingAndSetConflict, {true, false, true}}
//   * !current.missing && !current.dirty        -> {AutoReload, {false, false, false}}
//   * !current.missing && current.dirty         -> {SetExternalChangePending, {true, false, true}}
// - Deleted:
//   * Never suppressed by self-write tokens.
//   * Next flags are always {current.dirty, true, false}.
//   * Idempotent: returns {Ignore, next} if current == next; otherwise {MarkMissing, next}.
// - Reappeared:
//   * self_write_suppressed && !current.missing -> {Ignore, current}
//   * Otherwise, !current.dirty                 -> {ClearMissingAndAutoReload, {false, false, false}}
//   * Otherwise, current.dirty                  -> {ClearMissingAndSetConflict, {true, false, true}}
SyncDecision evaluate_external_event(SyncFlags current,
                                     ExternalFileEvent event,
                                     bool self_write_suppressed) noexcept;

// Hash-verified, overflow-safe TTL tracker suppressing Pin Notes' own atomic saves and
// View Mode checkbox write-backs without ever dropping concurrent external edits.
// Path inputs may be raw or canonical UTF-8 Windows/POSIX paths; leading UTF-8 BOMs are stripped
// and keys are canonicalized internally.
class SelfWriteTracker {
public:
    void record_self_write(std::string_view canonical_key,
                           std::uint64_t content_hash,
                           std::uint64_t now_ms,
                           std::uint64_t ttl_ms = kDefaultSelfWriteTtlMs);

    bool should_suppress(std::string_view canonical_key,
                         std::optional<std::uint64_t> disk_content_hash,
                         std::uint64_t now_ms) const;

    void clear(std::string_view canonical_key);
    std::size_t prune_expired(std::uint64_t now_ms);

    std::size_t size() const noexcept;
    bool empty() const noexcept;

private:
    struct Entry {
        std::uint64_t expires_at_ms = 0;
        std::uint64_t content_hash = 0;
    };

    friend SyncDecision evaluate_watcher_event(SelfWriteTracker& tracker,
                                               std::string_view canonical_key,
                                               SyncFlags current,
                                               ExternalFileEvent event,
                                               std::optional<std::uint64_t> disk_content_hash,
                                               std::uint64_t now_ms);

    std::unordered_map<std::string, Entry> entries_;
};

// Evaluates a filesystem watcher event against the SelfWriteTracker and state machine:
// - On Deleted: clears any self-write token for canonical_key and delegates with suppressed = false.
// - On Modified/Reappeared: evicts an expired token for canonical_key on access, invalidates an
//   active token on concrete disk_content_hash mismatch (preserving it across transient
//   std::nullopt reads), checks hash-verified suppression, and delegates to evaluate_external_event.
SyncDecision evaluate_watcher_event(SelfWriteTracker& tracker,
                                    std::string_view canonical_key,
                                    SyncFlags current,
                                    ExternalFileEvent event,
                                    std::optional<std::uint64_t> disk_content_hash,
                                    std::uint64_t now_ms);

}  // namespace pin_notes::core
