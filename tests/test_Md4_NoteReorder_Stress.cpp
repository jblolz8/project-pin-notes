#include "TestFramework.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SearchEngine.hpp"
#include "core/SessionPersistence.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace pin_notes::core;

namespace {

struct MemoryFs {
    std::map<std::string, std::string> files;

    SessionIO make_io() {
        SessionIO io;
        io.read_bytes = [this](std::string_view rel_path) -> std::optional<std::string> {
            const auto it = files.find(std::string(rel_path));
            if (it == files.end()) {
                return std::nullopt;
            }
            return it->second;
        };
        io.write_atomic = [this](std::string_view rel_path, std::string_view bytes) -> bool {
            files[std::string(rel_path)] = std::string(bytes);
            return true;
        };
        io.remove = [this](std::string_view rel_path) -> bool {
            return files.erase(std::string(rel_path)) > 0;
        };
        return io;
    }
};

std::vector<NoteId> all_ids(const NoteStore& store) {
    std::vector<NoteId> out;
    out.reserve(store.notes().size());
    for (const NoteRecord& rec : store.notes()) {
        out.push_back(rec.id);
    }
    return out;
}

std::vector<NoteId> ids_of_kind(const NoteStore& store, NoteKind kind) {
    std::vector<NoteId> out;
    for (const NoteRecord& rec : store.notes()) {
        if (rec.kind == kind) {
            out.push_back(rec.id);
        }
    }
    return out;
}

std::vector<std::pair<std::size_t, NoteId>> kind_slots(const NoteStore& store, NoteKind kind) {
    std::vector<std::pair<std::size_t, NoteId>> out;
    const auto& records = store.notes();
    for (std::size_t i = 0; i < records.size(); ++i) {
        if (records[i].kind == kind) {
            out.emplace_back(i, records[i].id);
        }
    }
    return out;
}

bool events_equal(const std::vector<NoteEvent>& lhs, const std::vector<NoteEvent>& rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (std::size_t i = 0; i < lhs.size(); ++i) {
        if (lhs[i].kind != rhs[i].kind || lhs[i].note_id != rhs[i].note_id) {
            return false;
        }
    }
    return true;
}

std::uint64_t fnv1a_64(std::string_view bytes) noexcept {
    std::uint64_t hash = 14695981039346656037ULL;
    for (char ch : bytes) {
        hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(ch));
        hash *= 1099511628211ULL;
    }
    return hash;
}

struct RecordFingerprint {
    NoteId id = kInvalidNoteId;
    std::uint64_t content_revision = 0;
    SyncFlags sync{};
    NoteLockMode lock_mode = NoteLockMode::Unlocked;
    std::string display_alias;
    bool has_utf8_bom = false;
    LineEnding line_ending = LineEnding::Crlf;
    std::uint64_t body_hash = 0;

    bool operator==(const RecordFingerprint&) const = default;
};

std::map<NoteId, RecordFingerprint> fingerprint_map(const NoteStore& store) {
    std::map<NoteId, RecordFingerprint> out;
    for (const NoteRecord& rec : store.notes()) {
        out.emplace(rec.id,
                    RecordFingerprint{rec.id, rec.content_revision, rec.sync, rec.lock_mode,
                                      rec.display_alias, rec.has_utf8_bom, rec.line_ending,
                                      fnv1a_64(rec.body)});
    }
    return out;
}

SessionSnapshot build_snapshot(const NoteStore& store, NoteId active_note_id) {
    SessionSnapshot snap{};
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = store.next_note_id();
    snap.active_note_id = active_note_id;
    for (const NoteRecord& rec : store.notes()) {
        if (rec.kind == NoteKind::Temporary) {
            snap.temp_notes.push_back(rec);
        } else {
            snap.opened_notes.push_back(
                OpenedNoteEntry{rec.id, rec.display_path, rec.display_alias, rec.lock_mode});
        }
    }
    return snap;
}

NoteRecord make_temp_record(NoteId id,
                            std::string title,
                            std::string body,
                            NoteLockMode lock_mode = NoteLockMode::Unlocked) {
    NoteRecord rec;
    rec.id = id;
    rec.kind = NoteKind::Temporary;
    rec.title = std::move(title);
    rec.body = std::move(body);
    rec.lock_mode = lock_mode;
    return rec;
}

NoteRecord make_opened_record(NoteId id,
                              std::string display_path,
                              std::string body,
                              std::string display_alias = {},
                              NoteLockMode lock_mode = NoteLockMode::Unlocked) {
    NoteRecord rec;
    rec.id = id;
    rec.kind = NoteKind::Opened;
    rec.display_path = std::move(display_path);
    rec.body = std::move(body);
    rec.display_alias = std::move(display_alias);
    rec.lock_mode = lock_mode;
    return rec;
}

std::vector<NoteRecord> make_interleaved_seed(std::size_t pairs) {
    constexpr NoteLockMode kModes[3] = {
        NoteLockMode::Unlocked,
        NoteLockMode::ViewOnly,
        NoteLockMode::ReadOnly,
    };

    std::vector<NoteRecord> seed;
    seed.reserve(pairs * 2u);
    for (std::size_t i = 0; i < pairs; ++i) {
        const std::size_t ordinal = i + 1u;
        const NoteId temp_id = static_cast<NoteId>(2u * i + 1u);
        const NoteId opened_id = static_cast<NoteId>(2u * i + 2u);

        std::string temp_body;
        if (i % 3u == 0u) {
            temp_body = "\xEF\xBB\xBFtemp body " + std::to_string(ordinal) + "\r\n";
        } else if (i % 3u == 1u) {
            temp_body = "temp body " + std::to_string(ordinal) + "\n";
        } else {
            temp_body = "temp body " + std::to_string(ordinal) + "\r\n";
        }
        seed.push_back(make_temp_record(temp_id, "Temp Note " + std::to_string(ordinal) + ".md",
                                        std::move(temp_body), kModes[i % 3u]));

        std::string opened_body;
        if (i % 3u == 0u) {
            opened_body = "\xEF\xBB\xBFopened body " + std::to_string(ordinal) + "\n";
        } else if (i % 3u == 1u) {
            opened_body = "opened body " + std::to_string(ordinal) + "\r\n";
        } else {
            opened_body = "opened body " + std::to_string(ordinal) + "\nline2\r\n";
        }
        const std::string alias =
            (i % 2u == 0u) ? std::string{} : ("Alias " + std::to_string(ordinal));
        seed.push_back(make_opened_record(opened_id,
                                          "C:\\Soak\\note_" + std::to_string(ordinal) + ".md",
                                          std::move(opened_body), alias, kModes[(i + 1u) % 3u]));
    }
    return seed;
}

}  // namespace

TEST(Md4_NoteReorder, InterleavedSlotsMidCallbackIdempotencyAndSearchStability) {
    // Arrange
    NoteStore store;
    const NoteId t1 = store.create_temporary_note();
    REQUIRE(store.rename_temporary_note(t1, "shared 1.md"));
    const NoteId o1 =
        store.open_note("C:\\Notes\\shared_a.md", "", "\xEF\xBB\xBFline1\nline2\n").note_id;
    const NoteId t2 = store.create_temporary_note();
    REQUIRE(store.rename_temporary_note(t2, "shared 2.md"));
    const NoteId o2 = store.open_note("C:\\Notes\\shared_b.md", "", "body b").note_id;
    const NoteId t3 = store.create_temporary_note();
    REQUIRE(store.rename_temporary_note(t3, "shared 3.md"));
    const NoteId o3 = store.open_note("C:\\Notes\\shared_c.md", "", "body c").note_id;

    REQUIRE(t1 != kInvalidNoteId && t2 != kInvalidNoteId && t3 != kInvalidNoteId);
    REQUIRE(o1 != kInvalidNoteId && o2 != kInvalidNoteId && o3 != kInvalidNoteId);

    const NoteRecord* initial_o1 = store.find(o1);
    REQUIRE(initial_o1 != nullptr);
    const std::string o1_title = initial_o1->title;
    const std::string o1_display_path = initial_o1->display_path;
    const std::string o1_canonical_key = initial_o1->canonical_key;
    CHECK(initial_o1->has_utf8_bom);
    CHECK_EQ(initial_o1->line_ending, LineEnding::Lf);

    const std::vector<std::pair<std::size_t, NoteId>> expected_opened_slots = {
        {1u, o1},
        {3u, o2},
        {5u, o3},
    };

    std::vector<NoteEvent> events;
    std::vector<NoteId> main_mid_ids;
    std::vector<NoteId> once_mid_ids;
    std::size_t once_callback_count = 0;

    const SubscriptionId sub_main = store.subscribe([&](const NoteEvent& ev) {
        if (ev.kind == NoteEventKind::NoteListReordered) {
            main_mid_ids = all_ids(store);
        }
        events.push_back(ev);
    });
    SubscriptionId sub_once = kInvalidSubscriptionId;
    sub_once = store.subscribe([&](const NoteEvent& ev) {
        if (ev.kind == NoteEventKind::NoteListReordered) {
            ++once_callback_count;
            once_mid_ids = all_ids(store);
            store.unsubscribe(sub_once);
        }
    });
    REQUIRE(sub_main != kInvalidSubscriptionId);
    REQUIRE(sub_once != kInvalidSubscriptionId);

    // Act & Assert: move t1 to last Temporary slot while Opened slots remain pinned.
    const std::vector<NoteId> after_first_move{t2, o1, t3, o2, t1, o3};
    CHECK(store.reorder_note(t1, 2u));
    CHECK(main_mid_ids == after_first_move);
    CHECK(once_mid_ids == after_first_move);
    CHECK(all_ids(store) == after_first_move);
    CHECK(kind_slots(store, NoteKind::Opened) == expected_opened_slots);
    const std::size_t expected_one = 1u;
    CHECK_EQ(once_callback_count, expected_one);
    REQUIRE(events.size() == 1u);
    CHECK_EQ(events[0].kind, NoteEventKind::NoteListReordered);
    CHECK_EQ(events[0].note_id, t1);

    const NoteRecord* after_o1 = store.find(o1);
    REQUIRE(after_o1 != nullptr);
    CHECK(after_o1->has_utf8_bom);
    CHECK_EQ(after_o1->line_ending, LineEnding::Lf);
    CHECK_EQ(after_o1->title, o1_title);
    CHECK_EQ(after_o1->display_path, o1_display_path);
    CHECK_EQ(after_o1->canonical_key, o1_canonical_key);

    // Repeating the same target is idempotent and emits zero events.
    CHECK(!store.reorder_note(t1, 2u));
    CHECK_EQ(events.size(), expected_one);
    CHECK_EQ(once_callback_count, expected_one);
    CHECK(all_ids(store) == after_first_move);

    // Middle-index moves keep Opened slots fixed and never re-invoke unsubscribed sub_once.
    const std::vector<NoteId> after_second_move{t2, o1, t1, o2, t3, o3};
    CHECK(store.reorder_note(t1, 1u));
    CHECK(main_mid_ids == after_second_move);
    CHECK(all_ids(store) == after_second_move);
    CHECK(kind_slots(store, NoteKind::Opened) == expected_opened_slots);
    CHECK_EQ(once_callback_count, expected_one);

    const std::vector<NoteId> after_third_move{t1, o1, t2, o2, t3, o3};
    CHECK(store.reorder_note(t2, 1u));
    CHECK(main_mid_ids == after_third_move);
    CHECK(all_ids(store) == after_third_move);
    CHECK(kind_slots(store, NoteKind::Opened) == expected_opened_slots);
    CHECK_EQ(once_callback_count, expected_one);
    const std::size_t expected_three = 3u;
    CHECK_EQ(events.size(), expected_three);

    // Empty query and equal-rank multi-match query preserve the resulting raw order.
    const std::vector<NoteId> empty_results = search_notes(store.notes(), "");
    const std::vector<NoteId> shared_results = search_notes(store.notes(), "shared");
    CHECK(empty_results == after_third_move);
    CHECK(shared_results == after_third_move);

    store.unsubscribe(sub_main);
}

TEST(Md4_NoteReorder, EmptyStoreAndMaxNoteIdBoundaries) {
    // Arrange: empty store
    NoteStore empty_store;
    std::vector<NoteEvent> empty_events;
    const SubscriptionId empty_sub =
        empty_store.subscribe([&](const NoteEvent& ev) { empty_events.push_back(ev); });
    REQUIRE(empty_sub != kInvalidSubscriptionId);

    constexpr NoteId kMaxNoteId = std::numeric_limits<NoteId>::max();
    constexpr NoteId kNearMaxNoteId = kMaxNoteId - 1u;
    constexpr std::size_t kMaxIndex = std::numeric_limits<std::size_t>::max();

    // Act & Assert: empty store rejects all IDs with zero events.
    CHECK(!empty_store.reorder_note(kInvalidNoteId, 0u));
    CHECK(!empty_store.reorder_note(1u, 0u));
    CHECK(!empty_store.reorder_note(kMaxNoteId, kMaxIndex));
    CHECK(empty_events.empty());
    CHECK(empty_store.notes().empty());
    empty_store.unsubscribe(empty_sub);

    // Arrange: hydrated boundary NoteIds near UINT64_MAX
    NoteStore store;
    constexpr NoteId kOpenedId = 10u;
    std::vector<NoteRecord> seed;
    seed.push_back(make_temp_record(kNearMaxNoteId, "Near Max.md", "near max"));
    seed.push_back(make_opened_record(kOpenedId, "C:\\Docs\\doc.md", "\xEF\xBB\xBF" "doc\n"));
    seed.push_back(make_temp_record(kMaxNoteId, "Max.md", "max"));
    store.restore_session(kMaxNoteId, std::move(seed));

    const NoteRecord* opened = store.find(kOpenedId);
    REQUIRE(opened != nullptr);
    CHECK(opened->has_utf8_bom);
    CHECK_EQ(opened->line_ending, LineEnding::Lf);

    std::vector<NoteEvent> events;
    const SubscriptionId sub = store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });
    REQUIRE(sub != kInvalidSubscriptionId);

    // Act & Assert: reorder near-max ID forward, clamp SIZE_MAX as no-op, then move back.
    const std::vector<NoteId> swapped_temp{kMaxNoteId, kNearMaxNoteId};
    CHECK(store.reorder_note(kNearMaxNoteId, 1u));
    CHECK(ids_of_kind(store, NoteKind::Temporary) == swapped_temp);
    REQUIRE(events.size() == 1u);
    CHECK_EQ(events[0].kind, NoteEventKind::NoteListReordered);
    CHECK_EQ(events[0].note_id, kNearMaxNoteId);

    CHECK(!store.reorder_note(kNearMaxNoteId, kMaxIndex));
    CHECK(ids_of_kind(store, NoteKind::Temporary) == swapped_temp);
    const std::size_t expected_one = 1u;
    CHECK_EQ(events.size(), expected_one);

    const std::vector<NoteId> restored_temp{kNearMaxNoteId, kMaxNoteId};
    CHECK(store.reorder_note(kNearMaxNoteId, 0u));
    CHECK(ids_of_kind(store, NoteKind::Temporary) == restored_temp);
    REQUIRE(events.size() == 2u);
    CHECK_EQ(events[1].kind, NoteEventKind::NoteListReordered);
    CHECK_EQ(events[1].note_id, kNearMaxNoteId);

    store.unsubscribe(sub);
}

TEST(Md4_NoteReorder, DeleteClosePromoteAndCanonicalSessionRestoreRoundTrip) {
    // Arrange: seed interleaved [t1, o1, t2, o2, t3, o3] via restore_session so t1 carries BOM+CRLF.
    constexpr NoteId t1 = 1u;
    constexpr NoteId o1 = 2u;
    constexpr NoteId t2 = 3u;
    constexpr NoteId o2 = 4u;
    constexpr NoteId t3 = 5u;
    constexpr NoteId o3 = 6u;

    NoteStore store;
    std::vector<NoteRecord> seed;
    seed.push_back(
        make_temp_record(t1, "Untitled 1.md", "\xEF\xBB\xBFhello\r\n", NoteLockMode::ViewOnly));
    seed.push_back(make_opened_record(o1, "C:\\Docs\\one.md", "line1\nline2\n", "Spec A",
                                      NoteLockMode::ReadOnly));
    seed.push_back(make_temp_record(t2, "Untitled 2.md", "second temp"));
    seed.push_back(make_opened_record(o2, "C:\\Docs\\two.md", "second opened"));
    seed.push_back(make_temp_record(t3, "Gamma.md", "gamma temp"));
    seed.push_back(make_opened_record(o3, "C:\\Docs\\target.md", "existing target"));
    store.restore_session(7u, std::move(seed));

    const NoteRecord* initial_t1 = store.find(t1);
    const NoteRecord* initial_o1 = store.find(o1);
    REQUIRE(initial_t1 != nullptr && initial_o1 != nullptr);
    CHECK(initial_t1->has_utf8_bom);
    CHECK_EQ(initial_t1->line_ending, LineEnding::Crlf);
    CHECK_EQ(initial_t1->lock_mode, NoteLockMode::ViewOnly);
    CHECK_EQ(initial_o1->line_ending, LineEnding::Lf);
    CHECK_EQ(initial_o1->display_alias, std::string("Spec A"));
    CHECK_EQ(initial_o1->lock_mode, NoteLockMode::ReadOnly);

    // Act: reorder both sections, delete t2, close o2, create t4, promote t1 over o3, reorder t1.
    REQUIRE(store.reorder_note(t3, 0u));
    CHECK(ids_of_kind(store, NoteKind::Temporary) == (std::vector<NoteId>{t3, t1, t2}));
    REQUIRE(store.reorder_note(o1, 2u));
    CHECK(ids_of_kind(store, NoteKind::Opened) == (std::vector<NoteId>{o2, o3, o1}));

    REQUIRE(store.delete_temporary_note(t2));
    REQUIRE(store.close_opened_note(o2));

    const NoteId t4 = store.create_temporary_note();
    REQUIRE(t4 != kInvalidNoteId);
    CHECK(t4 != t2);
    const NoteRecord* rec_t4 = store.find(t4);
    REQUIRE(rec_t4 != nullptr);
    CHECK_EQ(rec_t4->title, std::string("Untitled 2.md"));
    CHECK(ids_of_kind(store, NoteKind::Temporary) == (std::vector<NoteId>{t3, t1, t4}));
    CHECK(ids_of_kind(store, NoteKind::Opened) == (std::vector<NoteId>{o3, o1}));

    const SaveAsCommitResult promote = store.commit_save_as(t1, "C:\\Docs\\target.md", "");
    REQUIRE(promote.ok);
    CHECK_EQ(promote.surviving_id, t1);
    CHECK_EQ(promote.evicted_id, o3);
    CHECK_EQ(promote.obsolete_temp_file_id, t1);
    CHECK(ids_of_kind(store, NoteKind::Temporary) == (std::vector<NoteId>{t3, t4}));
    CHECK(ids_of_kind(store, NoteKind::Opened) == (std::vector<NoteId>{t1, o1}));

    const NoteRecord* promoted_t1 = store.find(t1);
    REQUIRE(promoted_t1 != nullptr);
    CHECK_EQ(promoted_t1->lock_mode, NoteLockMode::ViewOnly);
    CHECK(promoted_t1->has_utf8_bom);
    CHECK_EQ(promoted_t1->line_ending, LineEnding::Crlf);
    CHECK(promoted_t1->display_alias.empty());

    REQUIRE(store.reorder_note(t1, 1u));
    CHECK(ids_of_kind(store, NoteKind::Opened) == (std::vector<NoteId>{o1, t1}));
    REQUIRE(store.reorder_note(t1, 0u));
    CHECK(ids_of_kind(store, NoteKind::Opened) == (std::vector<NoteId>{t1, o1}));

    // Save 1 -> Load -> Silent restore_session -> Save 2 canonical byte-for-byte comparison.
    MemoryFs fs1;
    const SessionIO io1 = fs1.make_io();
    const SessionSnapshot snap1 = build_snapshot(store, t1);
    const SessionSaveResult saved1 = save_session(io1, snap1);
    REQUIRE(saved1.ok);

    const SessionLoadResult loaded = load_session(io1);
    REQUIRE(loaded.status == SessionLoadStatus::Ok);
    CHECK(loaded.warnings.empty());
    REQUIRE(loaded.snapshot.temp_notes.size() == 2u);
    REQUIRE(loaded.snapshot.opened_notes.size() == 2u);
    CHECK_EQ(loaded.snapshot.temp_notes[0].id, t3);
    CHECK_EQ(loaded.snapshot.temp_notes[1].id, t4);
    CHECK_EQ(loaded.snapshot.opened_notes[0].id, t1);
    CHECK_EQ(loaded.snapshot.opened_notes[1].id, o1);

    std::vector<NoteRecord> restored_records;
    restored_records.reserve(loaded.snapshot.temp_notes.size() +
                             loaded.snapshot.opened_notes.size());
    for (const NoteRecord& temp : loaded.snapshot.temp_notes) {
        restored_records.push_back(temp);
    }
    for (const OpenedNoteEntry& entry : loaded.snapshot.opened_notes) {
        restored_records.push_back(make_opened_record(entry.id, entry.display_path, {},
                                                      entry.display_alias, entry.lock_mode));
    }

    NoteStore store2;
    std::vector<NoteEvent> restore_events;
    const SubscriptionId sub2 =
        store2.subscribe([&](const NoteEvent& ev) { restore_events.push_back(ev); });
    REQUIRE(sub2 != kInvalidSubscriptionId);

    store2.restore_session(loaded.snapshot.next_note_id, std::move(restored_records));
    CHECK(restore_events.empty());
    CHECK(ids_of_kind(store2, NoteKind::Temporary) == (std::vector<NoteId>{t3, t4}));
    CHECK(ids_of_kind(store2, NoteKind::Opened) == (std::vector<NoteId>{t1, o1}));
    CHECK(store2.find(t1) != nullptr);
    const NoteRecord* restored_o1 = store2.find(o1);
    REQUIRE(restored_o1 != nullptr);
    CHECK_EQ(restored_o1->display_alias, std::string("Spec A"));
    CHECK_EQ(restored_o1->lock_mode, NoteLockMode::ReadOnly);

    MemoryFs fs2;
    const SessionIO io2 = fs2.make_io();
    const SessionSnapshot snap2 = build_snapshot(store2, t1);
    const SessionSaveResult saved2 = save_session(io2, snap2);
    REQUIRE(saved2.ok);

    const std::string manifest_key(kSessionManifestRelPath);
    CHECK_EQ(fs1.files.at(manifest_key), fs2.files.at(manifest_key));

    store2.unsubscribe(sub2);
}

TEST(Md4_NoteReorder, InterleavedMicroSoakDeterminismAndPersistence) {
    // Arrange: two identically seeded stores with 64 strictly interleaved notes (32 Temp + 32
    // Opened).
    constexpr std::size_t kInitialPairs = 32u;
    constexpr std::size_t kMaxRecords = 128u;
    constexpr int kTotalSteps = 1200;
    constexpr NoteLockMode kModes[3] = {
        NoteLockMode::Unlocked,
        NoteLockMode::ViewOnly,
        NoteLockMode::ReadOnly,
    };

    NoteStore store_a;
    NoteStore store_b;
    store_a.restore_session(65u, make_interleaved_seed(kInitialPairs));
    store_b.restore_session(65u, make_interleaved_seed(kInitialPairs));
    REQUIRE(store_a.notes().size() == 64u);
    REQUIRE(store_b.notes().size() == 64u);
    REQUIRE(store_a.next_note_id() == 65u);
    REQUIRE(store_b.next_note_id() == 65u);

    std::vector<NoteEvent> events_a;
    std::vector<NoteEvent> events_b;
    const SubscriptionId sub_a =
        store_a.subscribe([&](const NoteEvent& ev) { events_a.push_back(ev); });
    const SubscriptionId sub_b =
        store_b.subscribe([&](const NoteEvent& ev) { events_b.push_back(ev); });
    REQUIRE(sub_a != kInvalidSubscriptionId);
    REQUIRE(sub_b != kInvalidSubscriptionId);

    std::mt19937 rng(0xD4001337u);
    std::uniform_int_distribution<int> op_dist(0, 99);
    std::uniform_int_distribution<int> target_bucket_dist(0, 5);
    std::uniform_int_distribution<int> mode_dist(0, 2);
    std::size_t next_open_seq = kInitialPairs + 1u;

    // Act & Assert
    for (int step = 0; step < kTotalSteps; ++step) {
        const int op = op_dist(rng);

        if (op < 70) {
            const auto& notes_a = store_a.notes();
            std::uniform_int_distribution<std::size_t> note_dist(0u, notes_a.size() - 1u);
            const std::size_t chosen_idx = note_dist(rng);
            const NoteId chosen_id = notes_a[chosen_idx].id;
            const NoteKind chosen_kind = notes_a[chosen_idx].kind;
            const NoteKind opposite_kind =
                (chosen_kind == NoteKind::Temporary) ? NoteKind::Opened : NoteKind::Temporary;

            std::size_t kind_count = 0u;
            std::size_t current_kind_idx = 0u;
            for (const NoteRecord& rec : notes_a) {
                if (rec.kind == chosen_kind) {
                    if (rec.id == chosen_id) {
                        current_kind_idx = kind_count;
                    }
                    ++kind_count;
                }
            }
            REQUIRE(kind_count >= 2u);

            std::size_t target = 0u;
            switch (target_bucket_dist(rng)) {
                case 0:
                    target = 0u;
                    break;
                case 1:
                    target = kind_count - 1u;
                    break;
                case 2:
                    target = kind_count;
                    break;
                case 3:
                    target = std::numeric_limits<std::size_t>::max();
                    break;
                case 4:
                    target = current_kind_idx;
                    break;
                default: {
                    std::uniform_int_distribution<std::size_t> in_range_dist(0u, kind_count - 1u);
                    target = in_range_dist(rng);
                    break;
                }
            }

            const std::vector<std::pair<std::size_t, NoteId>> before_opp =
                kind_slots(store_a, opposite_kind);
            const std::vector<NoteId> before_ids = all_ids(store_a);
            const std::map<NoteId, RecordFingerprint> before_fp = fingerprint_map(store_a);
            const std::size_t before_event_count = events_a.size();

            const bool moved_a = store_a.reorder_note(chosen_id, target);
            const bool moved_b = store_b.reorder_note(chosen_id, target);
            CHECK_EQ(moved_a, moved_b);
            CHECK(kind_slots(store_a, opposite_kind) == before_opp);

            if (!moved_a) {
                CHECK_EQ(events_a.size(), before_event_count);
                CHECK(all_ids(store_a) == before_ids);
            } else {
                const std::size_t expected_event_count = before_event_count + 1u;
                REQUIRE(events_a.size() == expected_event_count);
                CHECK_EQ(events_a.back().kind, NoteEventKind::NoteListReordered);
                CHECK_EQ(events_a.back().note_id, chosen_id);
                CHECK(fingerprint_map(store_a) == before_fp);
            }
        } else if (op < 78 && store_a.notes().size() < kMaxRecords) {
            const NoteId new_a = store_a.create_temporary_note();
            const NoteId new_b = store_b.create_temporary_note();
            CHECK(new_a != kInvalidNoteId);
            CHECK_EQ(new_a, new_b);
        } else if (op < 86 && store_a.notes().size() < kMaxRecords) {
            const std::string path =
                "C:\\Soak\\added_" + std::to_string(next_open_seq++) + ".md";
            const std::string body =
                (step % 2 == 0) ? "\xEF\xBB\xBF" "added\n" : "added\r\n";
            const OpenNoteResult open_a = store_a.open_note(path, "", body);
            const OpenNoteResult open_b = store_b.open_note(path, "", body);
            CHECK(open_a.ok && open_b.ok);
            CHECK(!open_a.already_open && !open_b.already_open);
            CHECK_EQ(open_a.note_id, open_b.note_id);
        } else if (op < 93) {
            const auto& notes_a = store_a.notes();
            std::uniform_int_distribution<std::size_t> note_dist(0u, notes_a.size() - 1u);
            const NoteId chosen_id = notes_a[note_dist(rng)].id;
            const std::string body =
                "upd_" + std::to_string(step) + ((step % 2 == 0) ? "\n" : "\r\n");
            const bool upd_a = store_a.update_body(chosen_id, body);
            const bool upd_b = store_b.update_body(chosen_id, body);
            CHECK_EQ(upd_a, upd_b);
        } else {
            const auto& notes_a = store_a.notes();
            std::uniform_int_distribution<std::size_t> note_dist(0u, notes_a.size() - 1u);
            const NoteId chosen_id = notes_a[note_dist(rng)].id;
            const NoteLockMode mode = kModes[mode_dist(rng)];
            const bool lock_a = store_a.set_lock_mode(chosen_id, mode);
            const bool lock_b = store_b.set_lock_mode(chosen_id, mode);
            CHECK_EQ(lock_a, lock_b);
        }

        if ((step + 1) % 100 == 0) {
            CHECK(all_ids(store_a) == all_ids(store_b));
            CHECK_EQ(store_a.next_note_id(), store_b.next_note_id());
            CHECK(events_equal(events_a, events_b));
        }
    }

    CHECK_EQ(store_a.notes().size(), kMaxRecords);
    CHECK(all_ids(store_a) == all_ids(store_b));
    CHECK_EQ(store_a.next_note_id(), store_b.next_note_id());
    CHECK(events_equal(events_a, events_b));

    // Persistence and search order consistency at exit.
    MemoryFs fs;
    const SessionIO io = fs.make_io();
    const SessionSnapshot snap = build_snapshot(store_a, store_a.notes().front().id);
    const SessionSaveResult saved = save_session(io, snap);
    REQUIRE(saved.ok);

    const SessionLoadResult loaded = load_session(io);
    REQUIRE(loaded.status == SessionLoadStatus::Ok);
    CHECK(loaded.warnings.empty());

    std::vector<NoteId> loaded_temp_ids;
    loaded_temp_ids.reserve(loaded.snapshot.temp_notes.size());
    for (const NoteRecord& rec : loaded.snapshot.temp_notes) {
        loaded_temp_ids.push_back(rec.id);
    }
    std::vector<NoteId> loaded_opened_ids;
    loaded_opened_ids.reserve(loaded.snapshot.opened_notes.size());
    for (const OpenedNoteEntry& entry : loaded.snapshot.opened_notes) {
        loaded_opened_ids.push_back(entry.id);
    }

    CHECK(loaded_temp_ids == ids_of_kind(store_a, NoteKind::Temporary));
    CHECK(loaded_opened_ids == ids_of_kind(store_a, NoteKind::Opened));
    const std::vector<NoteId> search_all = search_notes(store_a.notes(), "");
    CHECK(search_all == all_ids(store_a));

    store_a.unsubscribe(sub_a);
    store_b.unsubscribe(sub_b);
}
