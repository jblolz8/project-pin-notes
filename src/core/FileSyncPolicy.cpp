#include "core/FileSyncPolicy.hpp"

#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace pin_notes::core {

namespace {

constexpr std::uint64_t saturating_add_u64(std::uint64_t a, std::uint64_t b) noexcept {
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    return (a > kMax - b) ? kMax : (a + b);
}

std::string normalize_tracker_key(std::string_view key) {
    while (true) {
        const BomSplitResult split = split_utf8_bom(key);
        if (!split.has_bom) {
            break;
        }
        key = split.body;
    }
    if (is_blank_utf8(key)) {
        return {};
    }
    return canonicalize_windows_path_key_utf8(key);
}

}  // namespace

SyncDecision evaluate_external_event(SyncFlags current,
                                     ExternalFileEvent event,
                                     bool self_write_suppressed) noexcept {
    switch (event) {
        case ExternalFileEvent::Modified:
            if (self_write_suppressed && !current.missing) {
                return SyncDecision{SyncAction::Ignore, current};
            }
            if (current.missing) {
                if (!current.dirty) {
                    return SyncDecision{SyncAction::ClearMissingAndAutoReload,
                                        SyncFlags{false, false, false}};
                }
                return SyncDecision{SyncAction::ClearMissingAndSetConflict,
                                    SyncFlags{true, false, true}};
            }
            if (!current.dirty) {
                return SyncDecision{SyncAction::AutoReload, SyncFlags{false, false, false}};
            }
            return SyncDecision{SyncAction::SetExternalChangePending,
                                SyncFlags{true, false, true}};

        case ExternalFileEvent::Deleted: {
            const SyncFlags next{current.dirty, true, false};
            if (current == next) {
                return SyncDecision{SyncAction::Ignore, next};
            }
            return SyncDecision{SyncAction::MarkMissing, next};
        }

        case ExternalFileEvent::Reappeared:
            if (self_write_suppressed && !current.missing) {
                return SyncDecision{SyncAction::Ignore, current};
            }
            if (!current.dirty) {
                return SyncDecision{SyncAction::ClearMissingAndAutoReload,
                                    SyncFlags{false, false, false}};
            }
            return SyncDecision{SyncAction::ClearMissingAndSetConflict,
                                SyncFlags{true, false, true}};
    }
    return SyncDecision{SyncAction::Ignore, current};
}

void SelfWriteTracker::record_self_write(std::string_view canonical_key,
                                         std::uint64_t content_hash,
                                         std::uint64_t now_ms,
                                         std::uint64_t ttl_ms) {
    std::string key = normalize_tracker_key(canonical_key);
    if (key.empty()) {
        return;
    }
    entries_.insert_or_assign(std::move(key),
                              Entry{saturating_add_u64(now_ms, ttl_ms), content_hash});
}

bool SelfWriteTracker::should_suppress(std::string_view canonical_key,
                                       std::optional<std::uint64_t> disk_content_hash,
                                       std::uint64_t now_ms) const {
    const std::string key = normalize_tracker_key(canonical_key);
    if (key.empty()) {
        return false;
    }
    const auto it = entries_.find(key);
    if (it == entries_.end()) {
        return false;
    }
    if (now_ms > it->second.expires_at_ms) {
        return false;
    }
    return disk_content_hash.has_value() && *disk_content_hash == it->second.content_hash;
}

void SelfWriteTracker::clear(std::string_view canonical_key) {
    const std::string key = normalize_tracker_key(canonical_key);
    if (key.empty()) {
        return;
    }
    entries_.erase(key);
}

std::size_t SelfWriteTracker::prune_expired(std::uint64_t now_ms) {
    return std::erase_if(entries_, [now_ms](const auto& kv) noexcept {
        return now_ms > kv.second.expires_at_ms;
    });
}

std::size_t SelfWriteTracker::size() const noexcept {
    return entries_.size();
}

bool SelfWriteTracker::empty() const noexcept {
    return entries_.empty();
}

SyncDecision evaluate_watcher_event(SelfWriteTracker& tracker,
                                    std::string_view canonical_key,
                                    SyncFlags current,
                                    ExternalFileEvent event,
                                    std::optional<std::uint64_t> disk_content_hash,
                                    std::uint64_t now_ms) {
    const std::string key = normalize_tracker_key(canonical_key);
    if (event == ExternalFileEvent::Deleted) {
        if (!key.empty()) {
            tracker.entries_.erase(key);
        }
        return evaluate_external_event(current, event, false);
    }

    bool suppressed = false;
    if (!key.empty()) {
        const auto it = tracker.entries_.find(key);
        if (it != tracker.entries_.end()) {
            if (now_ms > it->second.expires_at_ms) {
                tracker.entries_.erase(it);
            } else if (disk_content_hash.has_value()) {
                if (*disk_content_hash == it->second.content_hash) {
                    suppressed = true;
                } else {
                    tracker.entries_.erase(it);
                }
            }
        }
    }
    return evaluate_external_event(current, event, suppressed);
}

}  // namespace pin_notes::core
