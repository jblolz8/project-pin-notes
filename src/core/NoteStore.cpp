#include "core/NoteStore.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <utility>

namespace pin_notes::core {

namespace {

bool equals_ascii_icase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (ascii_tolower(a[i]) != ascii_tolower(b[i])) {
            return false;
        }
    }
    return true;
}

// Parses "Untitled <N>.md" (case-insensitive prefix/suffix, N >= 1 without leading zeros).
// Returns std::nullopt if not matching or if N > max_relevant.
std::optional<std::size_t> parse_untitled_index(std::string_view title,
                                                std::size_t max_relevant) noexcept {
    constexpr std::string_view kPrefix = "Untitled ";
    constexpr std::string_view kSuffix = ".md";
    if (title.size() <= kPrefix.size() + kSuffix.size()) {
        return std::nullopt;
    }
    if (!equals_ascii_icase(title.substr(0, kPrefix.size()), kPrefix) ||
        !equals_ascii_icase(title.substr(title.size() - kSuffix.size()), kSuffix)) {
        return std::nullopt;
    }

    const std::string_view digits =
        title.substr(kPrefix.size(), title.size() - kPrefix.size() - kSuffix.size());
    if (digits.empty() || digits[0] == '0') {
        return std::nullopt;
    }

    std::size_t value = 0;
    const char* const begin = digits.data();
    const char* const end = begin + digits.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end || value == 0 || value > max_relevant) {
        return std::nullopt;
    }
    return value;
}

std::string_view strip_leading_utf8_boms(std::string_view text) noexcept {
    while (true) {
        const BomSplitResult split = split_utf8_bom(text);
        if (!split.has_bom) {
            return split.body;
        }
        text = split.body;
    }
}

std::string_view strip_trailing_slashes(std::string_view path) noexcept {
    while (!path.empty() && (path.back() == '\\' || path.back() == '/')) {
        path.remove_suffix(1);
    }
    return path;
}

NoteFormat record_effective_format(const NoteRecord& rec) noexcept {
    if (rec.kind == NoteKind::Temporary) {
        return detect_note_format(rec.kind, rec.title);
    }
    const std::string_view name =
        rec.display_path.empty() ? std::string_view(rec.title) : std::string_view(rec.display_path);
    return detect_note_format(rec.kind, strip_trailing_slashes(name));
}

std::string resolve_canonical_key(std::string_view display_path, std::string_view canonical_key) {
    const std::string_view clean_key = strip_leading_utf8_boms(canonical_key);
    if (is_blank_utf8(clean_key)) {
        return canonicalize_windows_path_key_utf8(strip_leading_utf8_boms(display_path));
    }
    return canonicalize_windows_path_key_utf8(clean_key);
}

}  // namespace

NoteDisplayTitle format_note_display_title(const NoteRecord& note) {
    if (note.kind == NoteKind::Opened && !note.display_alias.empty()) {
        return NoteDisplayTitle{note.display_alias, "(" + note.title + ")"};
    }
    return NoteDisplayTitle{note.title, {}};
}

std::string format_note_full_display_title(const NoteRecord& note) {
    NoteDisplayTitle parts = format_note_display_title(note);
    if (parts.secondary.empty()) {
        return parts.primary;
    }
    std::string out;
    out.reserve(parts.primary.size() + 1 + parts.secondary.size());
    out.append(parts.primary);
    out.push_back(' ');
    out.append(parts.secondary);
    return out;
}

NoteId NoteStore::create_first_launch_default() {
    return create_temporary_note();
}

void NoteStore::restore_session(NoteId snapshot_next_note_id,
                                std::vector<NoteRecord> restored_notes) {
    constexpr NoteId kMaxNoteId = std::numeric_limits<NoteId>::max();

    notes_.clear();
    NoteId min_next = std::max<NoteId>(1, snapshot_next_note_id);
    bool exhausted = false;

    for (auto& rec : restored_notes) {
        if (rec.id == kInvalidNoteId || find_mutable(rec.id) != nullptr) {
            continue;
        }
        if (!is_valid_utf8(rec.body) || !is_valid_utf8(rec.title)) {
            continue;
        }

        const BomSplitResult bom = split_utf8_bom(rec.body);
        if (bom.has_bom) {
            rec.has_utf8_bom = true;
            rec.body = std::string(bom.body);
        }
        rec.line_ending = detect_line_ending(rec.body);
        if (!is_valid_lock_mode(rec.lock_mode)) {
            rec.lock_mode = NoteLockMode::Unlocked;
        }

        if (rec.kind == NoteKind::Opened) {
            if (!is_valid_utf8(rec.display_path) || !is_valid_utf8(rec.canonical_key)) {
                continue;
            }
            const std::string_view clean_display = strip_leading_utf8_boms(rec.display_path);
            if (is_blank_utf8(clean_display)) {
                continue;
            }
            if (clean_display.size() != rec.display_path.size()) {
                rec.display_path = std::string(clean_display);
            }
            rec.canonical_key = resolve_canonical_key(rec.display_path, rec.canonical_key);
            if (rec.canonical_key.empty() ||
                find_by_resolved_key(rec.canonical_key) != nullptr) {
                continue;
            }
            const std::string_view clean_title = split_utf8_bom(rec.title).body;
            if (is_blank_utf8(clean_title)) {
                rec.title = extract_filename_utf8(rec.display_path);
                if (rec.title.empty()) {
                    rec.title = rec.display_path;
                }
            } else if (clean_title.size() != rec.title.size()) {
                rec.title = std::string(clean_title);
            }
            if (!rec.display_alias.empty()) {
                const auto normalized = normalize_display_alias(rec.display_alias);
                if (!normalized.has_value() || normalized->empty()) {
                    rec.display_alias.clear();
                } else if (normalized->size() != rec.display_alias.size()) {
                    rec.display_alias = std::string(*normalized);
                }
            }
        } else {
            rec.display_path.clear();
            rec.canonical_key.clear();
            rec.display_alias.clear();
            rec.sync = SyncFlags{};
            const std::string_view clean_title = split_utf8_bom(rec.title).body;
            if (is_blank_utf8(clean_title)) {
                rec.title.clear();  // Allocated in second pass after all explicit titles are loaded.
            } else if (clean_title.size() != rec.title.size()) {
                rec.title = std::string(clean_title);
            }
        }

        if (rec.id == kMaxNoteId) {
            min_next = kMaxNoteId;
            exhausted = true;
        } else if (rec.id + 1 > min_next) {
            min_next = rec.id + 1;
        }
        notes_.push_back(std::move(rec));
    }

    for (auto& rec : notes_) {
        if (rec.kind == NoteKind::Temporary && rec.title.empty()) {
            rec.title = allocate_next_untitled_title();
        }
    }

    next_note_id_ = min_next;
    note_id_exhausted_ = exhausted;
}

NoteId NoteStore::create_temporary_note() {
    const NoteId id = allocate_note_id();
    if (id == kInvalidNoteId) {
        return kInvalidNoteId;
    }

    NoteRecord rec;
    rec.id = id;
    rec.kind = NoteKind::Temporary;
    rec.title = allocate_next_untitled_title();
    rec.has_utf8_bom = false;
    rec.line_ending = LineEnding::Crlf;
    rec.sync = SyncFlags{};
    rec.content_revision = 0;

    notes_.push_back(std::move(rec));
    emit(NoteEvent{NoteEventKind::NoteAdded, id});
    return id;
}

bool NoteStore::rename_temporary_note(NoteId id, std::string_view new_title) {
    NoteRecord* rec = find_mutable(id);
    if (rec == nullptr || rec->kind != NoteKind::Temporary) {
        return false;
    }
    if (!is_valid_utf8(new_title)) {
        return false;
    }
    const std::string_view clean_title = split_utf8_bom(new_title).body;
    if (is_blank_utf8(clean_title)) {
        return false;
    }

    rec->title.assign(clean_title);
    emit(NoteEvent{NoteEventKind::NoteMetadataChanged, id});
    return true;
}

bool NoteStore::delete_temporary_note(NoteId id) {
    const auto it = std::find_if(notes_.begin(), notes_.end(),
                                 [id](const NoteRecord& rec) { return rec.id == id; });
    if (it == notes_.end() || it->kind != NoteKind::Temporary) {
        return false;
    }

    notes_.erase(it);
    emit(NoteEvent{NoteEventKind::NoteDeleted, id});
    return true;
}

OpenNoteResult NoteStore::open_note(std::string_view display_path,
                                    std::string_view canonical_key,
                                    std::string_view raw_utf8_bytes) {
    if (!is_valid_utf8(display_path) || !is_valid_utf8(canonical_key) ||
        !is_valid_utf8(raw_utf8_bytes)) {
        return OpenNoteResult{kInvalidNoteId, false, false};
    }

    const std::string_view clean_display = strip_leading_utf8_boms(display_path);
    if (is_blank_utf8(clean_display)) {
        return OpenNoteResult{kInvalidNoteId, false, false};
    }

    const std::string resolved_key = resolve_canonical_key(clean_display, canonical_key);
    if (resolved_key.empty()) {
        return OpenNoteResult{kInvalidNoteId, false, false};
    }

    if (const NoteRecord* existing = find_by_resolved_key(resolved_key); existing != nullptr) {
        return OpenNoteResult{existing->id, true, true};
    }

    const NoteId id = allocate_note_id();
    if (id == kInvalidNoteId) {
        return OpenNoteResult{kInvalidNoteId, false, false};
    }

    const BomSplitResult bom = split_utf8_bom(raw_utf8_bytes);

    NoteRecord rec;
    rec.id = id;
    rec.kind = NoteKind::Opened;
    rec.title = extract_filename_utf8(clean_display);
    if (rec.title.empty()) {
        rec.title = std::string(clean_display);
    }
    rec.display_path = std::string(clean_display);
    rec.canonical_key = resolved_key;
    rec.body = std::string(bom.body);
    rec.has_utf8_bom = bom.has_bom;
    rec.line_ending = detect_line_ending(bom.body);
    rec.sync = SyncFlags{};
    rec.content_revision = 0;

    notes_.push_back(std::move(rec));
    emit(NoteEvent{NoteEventKind::NoteAdded, id});
    return OpenNoteResult{id, false, true};
}

bool NoteStore::close_opened_note(NoteId id) {
    const auto it = std::find_if(notes_.begin(), notes_.end(),
                                 [id](const NoteRecord& rec) { return rec.id == id; });
    if (it == notes_.end() || it->kind != NoteKind::Opened) {
        return false;
    }

    notes_.erase(it);
    emit(NoteEvent{NoteEventKind::NoteClosed, id});
    return true;
}

bool NoteStore::set_lock_mode(NoteId id, NoteLockMode mode) {
    if (!is_valid_lock_mode(mode)) {
        return false;
    }
    NoteRecord* rec = find_mutable(id);
    if (rec == nullptr) {
        return false;
    }
    if (rec->lock_mode == mode) {
        return true;
    }
    rec->lock_mode = mode;
    emit(NoteEvent{NoteEventKind::NoteMetadataChanged, id});
    return true;
}

bool NoteStore::set_display_alias(NoteId id, std::string_view raw_alias) {
    NoteRecord* rec = find_mutable(id);
    if (rec == nullptr || rec->kind != NoteKind::Opened) {
        return false;
    }
    const auto normalized = normalize_display_alias(raw_alias);
    if (!normalized.has_value()) {
        return false;
    }
    if (rec->display_alias == *normalized) {
        return true;
    }
    std::string next_alias(*normalized);
    rec->display_alias = std::move(next_alias);
    emit(NoteEvent{NoteEventKind::NoteMetadataChanged, id});
    return true;
}

bool NoteStore::reorder_note(NoteId id, std::size_t target_index_within_kind) {
    const NoteRecord* found = find(id);
    if (found == nullptr) {
        return false;
    }
    const NoteKind kind = found->kind;

    std::vector<std::size_t> kind_positions;
    kind_positions.reserve(notes_.size());
    std::size_t current_kind_idx = 0;
    for (std::size_t i = 0; i < notes_.size(); ++i) {
        if (notes_[i].kind == kind) {
            if (notes_[i].id == id) {
                current_kind_idx = kind_positions.size();
            }
            kind_positions.push_back(i);
        }
    }

    if (kind_positions.size() <= 1u) {
        return false;
    }

    const std::size_t clamped_target =
        std::min(target_index_within_kind, kind_positions.size() - 1u);
    if (clamped_target == current_kind_idx) {
        return false;
    }

    NoteRecord moved = std::move(notes_[kind_positions[current_kind_idx]]);
    if (current_kind_idx < clamped_target) {
        for (std::size_t k = current_kind_idx; k < clamped_target; ++k) {
            notes_[kind_positions[k]] = std::move(notes_[kind_positions[k + 1u]]);
        }
    } else {
        for (std::size_t k = current_kind_idx; k > clamped_target; --k) {
            notes_[kind_positions[k]] = std::move(notes_[kind_positions[k - 1u]]);
        }
    }
    notes_[kind_positions[clamped_target]] = std::move(moved);

    emit(NoteEvent{NoteEventKind::NoteListReordered, id});
    return true;
}

bool NoteStore::update_body(NoteId id, std::string_view new_bom_free_utf8) {
    NoteRecord* rec = find_mutable(id);
    if (rec == nullptr || rec->lock_mode != NoteLockMode::Unlocked ||
        !is_valid_utf8(new_bom_free_utf8)) {
        return false;
    }

    const std::string_view clean_body = split_utf8_bom(new_bom_free_utf8).body;
    rec->body.assign(clean_body);
    rec->line_ending = detect_line_ending(rec->body);
    ++rec->content_revision;

    if (rec->kind == NoteKind::Opened) {
        rec->sync.dirty = true;
    } else {
        rec->sync.dirty = false;
    }

    emit(NoteEvent{NoteEventKind::NoteContentChanged, id});
    return true;
}

bool NoteStore::mark_saved(NoteId id) {
    NoteRecord* rec = find_mutable(id);
    if (rec == nullptr || rec->kind != NoteKind::Opened) {
        return false;
    }
    rec->sync = SyncFlags{};
    emit(NoteEvent{NoteEventKind::NoteSyncChanged, id});
    return true;
}

bool NoteStore::apply_external_reload(NoteId id, std::string_view raw_utf8_bytes) {
    NoteRecord* rec = find_mutable(id);
    if (rec == nullptr || rec->kind != NoteKind::Opened || !is_valid_utf8(raw_utf8_bytes)) {
        return false;
    }

    const BomSplitResult bom = split_utf8_bom(raw_utf8_bytes);
    rec->body.assign(bom.body);
    rec->has_utf8_bom = bom.has_bom;
    rec->line_ending = detect_line_ending(bom.body);
    rec->sync = SyncFlags{};
    ++rec->content_revision;

    emit(NoteEvent{NoteEventKind::NoteReloaded, id});
    return true;
}

bool NoteStore::mark_missing(NoteId id) {
    NoteRecord* rec = find_mutable(id);
    if (rec == nullptr || rec->kind != NoteKind::Opened) {
        return false;
    }
    rec->sync.missing = true;
    emit(NoteEvent{NoteEventKind::NoteSyncChanged, id});
    return true;
}

bool NoteStore::mark_external_change_pending(NoteId id) {
    NoteRecord* rec = find_mutable(id);
    if (rec == nullptr || rec->kind != NoteKind::Opened) {
        return false;
    }
    rec->sync.external_change_pending = true;
    emit(NoteEvent{NoteEventKind::NoteSyncChanged, id});
    return true;
}

bool NoteStore::clear_missing_and_mark_conflict(NoteId id) {
    NoteRecord* rec = find_mutable(id);
    if (rec == nullptr || rec->kind != NoteKind::Opened) {
        return false;
    }
    rec->sync.missing = false;
    rec->sync.external_change_pending = true;
    emit(NoteEvent{NoteEventKind::NoteSyncChanged, id});
    return true;
}

bool NoteStore::set_sync_flags(NoteId id, SyncFlags flags) {
    NoteRecord* rec = find_mutable(id);
    if (rec == nullptr || rec->kind != NoteKind::Opened) {
        return false;
    }
    rec->sync = flags;
    emit(NoteEvent{NoteEventKind::NoteSyncChanged, id});
    return true;
}

std::optional<NoteId> NoteStore::preview_save_as_collision(NoteId source_id,
                                                           std::string_view canonical_key) const {
    const NoteRecord* existing = find_by_canonical_key(canonical_key);
    if (existing != nullptr && existing->id != source_id) {
        return existing->id;
    }
    return std::nullopt;
}

SaveAsCommitResult NoteStore::commit_save_as(NoteId source_id,
                                             std::string_view display_path,
                                             std::string_view canonical_key) {
    const NoteRecord* source_check = find(source_id);
    if (source_check == nullptr) {
        return SaveAsCommitResult{};
    }
    if (!is_valid_utf8(display_path) || !is_valid_utf8(canonical_key)) {
        return SaveAsCommitResult{};
    }
    const std::string_view clean_display = strip_leading_utf8_boms(display_path);
    if (is_blank_utf8(clean_display)) {
        return SaveAsCommitResult{};
    }

    std::string resolved_key = resolve_canonical_key(clean_display, canonical_key);
    if (resolved_key.empty()) {
        return SaveAsCommitResult{};
    }

    // Materialize owning copies before any vector erasure in case inputs alias records in notes_.
    std::string display_copy(clean_display);
    std::string new_title = extract_filename_utf8(display_copy);
    if (new_title.empty()) {
        new_title = display_copy;
    }

    const bool was_temporary = (source_check->kind == NoteKind::Temporary);
    const NoteFormat old_format = record_effective_format(*source_check);
    const NoteFormat new_format =
        detect_note_format(NoteKind::Opened, strip_trailing_slashes(display_copy));
    const bool format_changed = (old_format != new_format);

    NoteId evicted_id = kInvalidNoteId;
    const auto collision_it = std::find_if(notes_.begin(), notes_.end(), [&](const NoteRecord& r) {
        return r.kind == NoteKind::Opened && r.id != source_id && r.canonical_key == resolved_key;
    });
    if (collision_it != notes_.end()) {
        evicted_id = collision_it->id;
        notes_.erase(collision_it);
    }

    // Re-lookup source_id after potential vector erasure.
    NoteRecord* source = find_mutable(source_id);
    if (source == nullptr) {
        return SaveAsCommitResult{};
    }

    source->kind = NoteKind::Opened;
    source->title = std::move(new_title);
    source->display_path = std::move(display_copy);
    source->canonical_key = std::move(resolved_key);
    if (was_temporary) {
        source->display_alias.clear();
    }
    source->sync = SyncFlags{};

    if (evicted_id != kInvalidNoteId) {
        emit(NoteEvent{NoteEventKind::NoteClosed, evicted_id});
    }
    if (find(source_id) != nullptr) {
        emit(NoteEvent{NoteEventKind::NoteMetadataChanged, source_id});
    }

    return SaveAsCommitResult{
        true,
        source_id,
        evicted_id,
        format_changed,
        was_temporary ? source_id : kInvalidNoteId,
    };
}

CheckboxToggleResult NoteStore::toggle_checkbox(NoteId id,
                                                std::uint64_t expected_revision,
                                                std::size_t mark_offset) {
    NoteRecord* rec = find_mutable(id);
    if (rec == nullptr || rec->lock_mode == NoteLockMode::ReadOnly) {
        return CheckboxToggleResult{false, CheckboxWriteAction::None};
    }
    if (record_effective_format(*rec) == NoteFormat::PlainText) {
        return CheckboxToggleResult{false, CheckboxWriteAction::None};
    }
    if (rec->content_revision != expected_revision) {
        return CheckboxToggleResult{false, CheckboxWriteAction::None};
    }
    if (!patch_task_checkbox(rec->body, mark_offset)) {
        return CheckboxToggleResult{false, CheckboxWriteAction::None};
    }

    ++rec->content_revision;

    CheckboxWriteAction action = CheckboxWriteAction::None;
    if (rec->kind == NoteKind::Temporary) {
        action = CheckboxWriteAction::PersistTempNote;
    } else if (rec->sync.is_clean() && !rec->sync.external_change_pending) {
        action = CheckboxWriteAction::WriteOpenedNoteToDisk;
    } else if (!rec->sync.dirty && (rec->sync.missing || rec->sync.external_change_pending)) {
        rec->sync.dirty = true;
        action = CheckboxWriteAction::None;
    } else {
        action = CheckboxWriteAction::None;
    }

    emit(NoteEvent{NoteEventKind::NoteContentChanged, id});
    return CheckboxToggleResult{true, action};
}

SubscriptionId NoteStore::subscribe(std::function<void(const NoteEvent&)> listener) {
    if (!listener) {
        return kInvalidSubscriptionId;
    }
    const SubscriptionId id = next_subscription_id_++;
    listeners_.push_back(ListenerEntry{id, true, std::move(listener)});
    return id;
}

void NoteStore::unsubscribe(SubscriptionId id) {
    if (id == kInvalidSubscriptionId) {
        return;
    }
    for (auto& entry : listeners_) {
        if (entry.id == id) {
            entry.active = false;
            break;
        }
    }
    if (dispatch_depth_ == 0) {
        compact_listeners();
    }
}

const NoteRecord* NoteStore::find(NoteId id) const noexcept {
    if (id == kInvalidNoteId) {
        return nullptr;
    }
    for (const auto& rec : notes_) {
        if (rec.id == id) {
            return &rec;
        }
    }
    return nullptr;
}

const NoteRecord* NoteStore::find_by_canonical_key(std::string_view canonical_key) const {
    if (canonical_key.empty() || !is_valid_utf8(canonical_key)) {
        return nullptr;
    }
    const std::string_view clean_key = strip_leading_utf8_boms(canonical_key);
    if (is_blank_utf8(clean_key)) {
        return nullptr;
    }
    const std::string resolved_key = canonicalize_windows_path_key_utf8(clean_key);
    if (resolved_key.empty()) {
        return nullptr;
    }
    return find_by_resolved_key(resolved_key);
}

const std::vector<NoteRecord>& NoteStore::notes() const noexcept {
    return notes_;
}

bool NoteStore::has_dirty_opened_notes() const noexcept {
    for (const auto& rec : notes_) {
        if (rec.kind == NoteKind::Opened && rec.sync.dirty) {
            return true;
        }
    }
    return false;
}

NoteId NoteStore::next_note_id() const noexcept {
    return next_note_id_;
}

std::optional<NoteFormat> NoteStore::effective_format(NoteId id) const noexcept {
    const NoteRecord* rec = find(id);
    if (rec == nullptr) {
        return std::nullopt;
    }
    return record_effective_format(*rec);
}

NoteRecord* NoteStore::find_mutable(NoteId id) noexcept {
    if (id == kInvalidNoteId) {
        return nullptr;
    }
    for (auto& rec : notes_) {
        if (rec.id == id) {
            return &rec;
        }
    }
    return nullptr;
}

const NoteRecord* NoteStore::find_by_resolved_key(std::string_view resolved_key) const noexcept {
    if (resolved_key.empty()) {
        return nullptr;
    }
    for (const auto& rec : notes_) {
        if (rec.kind == NoteKind::Opened && rec.canonical_key == resolved_key) {
            return &rec;
        }
    }
    return nullptr;
}

NoteId NoteStore::allocate_note_id() noexcept {
    constexpr NoteId kMaxNoteId = std::numeric_limits<NoteId>::max();
    if (note_id_exhausted_ || next_note_id_ == kInvalidNoteId) {
        return kInvalidNoteId;
    }
    const NoteId allocated = next_note_id_;
    if (allocated == kMaxNoteId) {
        note_id_exhausted_ = true;
    } else {
        ++next_note_id_;
    }
    return allocated;
}

std::string NoteStore::allocate_next_untitled_title() const {
    std::size_t temp_count = 0;
    for (const auto& rec : notes_) {
        if (rec.kind == NoteKind::Temporary) {
            ++temp_count;
        }
    }

    const std::size_t max_relevant = temp_count + 1;
    std::vector<bool> used(max_relevant + 1, false);
    for (const auto& rec : notes_) {
        if (rec.kind != NoteKind::Temporary) {
            continue;
        }
        if (const auto idx = parse_untitled_index(rec.title, max_relevant); idx.has_value()) {
            used[*idx] = true;
        }
    }

    std::size_t lowest = 1;
    while (lowest <= max_relevant && used[lowest]) {
        ++lowest;
    }
    return "Untitled " + std::to_string(lowest) + ".md";
}

void NoteStore::emit(NoteEvent event) {
    struct DispatchGuard {
        NoteStore& store;
        explicit DispatchGuard(NoteStore& s) noexcept : store(s) { ++store.dispatch_depth_; }
        ~DispatchGuard() {
            --store.dispatch_depth_;
            if (store.dispatch_depth_ == 0) {
                store.compact_listeners();
            }
        }
    };

    DispatchGuard guard(*this);
    // listeners_ is strictly append-only while dispatch_depth_ > 0, so index iteration over
    // wave_count is O(L), zero-allocation, and immune to vector reallocation on subscribe().
    const std::size_t wave_count = listeners_.size();
    for (std::size_t i = 0; i < wave_count; ++i) {
        if (!listeners_[i].active) {
            continue;
        }
        auto cb = listeners_[i].callback;
        if (cb) {
            cb(event);
        }
    }
}

void NoteStore::compact_listeners() {
    std::vector<std::function<void(const NoteEvent&)>> dead;
    std::size_t write = 0;
    for (std::size_t read = 0; read < listeners_.size(); ++read) {
        if (listeners_[read].active) {
            if (write != read) {
                listeners_[write] = std::move(listeners_[read]);
            }
            ++write;
        } else if (listeners_[read].callback) {
            dead.push_back(std::move(listeners_[read].callback));
        }
    }
    listeners_.resize(write);
    // dead destructs here after listeners_ is fully compacted and safe for re-entrant callbacks.
}

}  // namespace pin_notes::core
