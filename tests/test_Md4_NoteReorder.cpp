#include "TestFramework.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"

#include <cstddef>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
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

std::vector<NoteId> ids_of_kind(const NoteStore& store, NoteKind kind) {
    std::vector<NoteId> out;
    for (const NoteRecord& rec : store.notes()) {
        if (rec.kind == kind) {
            out.push_back(rec.id);
        }
    }
    return out;
}

}  // namespace

TEST(Md4_NoteReorder, ForwardBackwardClampingAndSectionIsolation) {
    NoteStore store;
    const NoteId t1 = store.create_temporary_note();
    const NoteId o1 = store.open_note("C:\\Notes\\a.md", "", "# A\r\n").note_id;
    const NoteId t2 = store.create_temporary_note();
    const NoteId o2 = store.open_note("C:\\Notes\\b.md", "", "# B\r\n").note_id;
    const NoteId t3 = store.create_temporary_note();
    const NoteId o3 = store.open_note("C:\\Notes\\c.md", "", "# C\r\n").note_id;

    REQUIRE(t1 != kInvalidNoteId && t2 != kInvalidNoteId && t3 != kInvalidNoteId);
    REQUIRE(o1 != kInvalidNoteId && o2 != kInvalidNoteId && o3 != kInvalidNoteId);

    std::vector<NoteEvent> events;
    const SubscriptionId sub = store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });
    REQUIRE(sub != kInvalidSubscriptionId);

    // Move Temporary t1 forward to index 2 (last slot): [t2, t3, t1]; Opened order untouched.
    CHECK(store.reorder_note(t1, 2));
    CHECK(ids_of_kind(store, NoteKind::Temporary) == (std::vector<NoteId>{t2, t3, t1}));
    CHECK(ids_of_kind(store, NoteKind::Opened) == (std::vector<NoteId>{o1, o2, o3}));
    REQUIRE(events.size() == 1u);
    CHECK_EQ(events.back().kind, NoteEventKind::NoteListReordered);
    CHECK_EQ(events.back().note_id, t1);

    // Move Temporary t1 backward to index 0 (first slot): [t1, t2, t3].
    CHECK(store.reorder_note(t1, 0));
    CHECK(ids_of_kind(store, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));
    CHECK(ids_of_kind(store, NoteKind::Opened) == (std::vector<NoteId>{o1, o2, o3}));
    REQUIRE(events.size() == 2u);
    CHECK_EQ(events.back().kind, NoteEventKind::NoteListReordered);
    CHECK_EQ(events.back().note_id, t1);

    // Move Opened o1 past end (out-of-range index clamps safely to kind_count - 1 = 2): [o2, o3, o1].
    CHECK(store.reorder_note(o1, std::numeric_limits<std::size_t>::max()));
    CHECK(ids_of_kind(store, NoteKind::Opened) == (std::vector<NoteId>{o2, o3, o1}));
    CHECK(ids_of_kind(store, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));
    REQUIRE(events.size() == 3u);
    CHECK_EQ(events.back().kind, NoteEventKind::NoteListReordered);
    CHECK_EQ(events.back().note_id, o1);

    // Move Opened o3 to index 0: [o3, o2, o1].
    CHECK(store.reorder_note(o3, 0));
    CHECK(ids_of_kind(store, NoteKind::Opened) == (std::vector<NoteId>{o3, o2, o1}));
    CHECK(ids_of_kind(store, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));
    REQUIRE(events.size() == 4u);
    CHECK_EQ(events.back().kind, NoteEventKind::NoteListReordered);
    CHECK_EQ(events.back().note_id, o3);

    store.unsubscribe(sub);
}

TEST(Md4_NoteReorder, UnknownIdSingleItemAndNoOpReturnFalseWithZeroEvents) {
    NoteStore store;
    const NoteId t1 = store.create_temporary_note();
    const NoteId o1 = store.open_note("C:\\Notes\\only.md", "", "only").note_id;

    std::vector<NoteEvent> events;
    const SubscriptionId sub = store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });
    REQUIRE(sub != kInvalidSubscriptionId);

    // Invalid and unknown IDs emit zero events.
    CHECK(!store.reorder_note(kInvalidNoteId, 0));
    CHECK(!store.reorder_note(999999u, 0));
    CHECK(events.empty());

    // Sections with <= 1 note return false and emit zero events.
    CHECK(!store.reorder_note(t1, 0));
    CHECK(!store.reorder_note(t1, 5));
    CHECK(!store.reorder_note(o1, 0));
    CHECK(!store.reorder_note(o1, 3));
    CHECK(events.empty());

    // Add a second temp note; moving to its own current index (or clamped same index) is a no-op.
    const NoteId t2 = store.create_temporary_note();
    events.clear();

    CHECK(!store.reorder_note(t1, 0));
    CHECK(!store.reorder_note(t2, 1));
    CHECK(!store.reorder_note(t2, 99));  // Clamps to 1 == current index -> no-op.
    CHECK(events.empty());

    store.unsubscribe(sub);
}

TEST(Md4_NoteReorder, PreservesMetadataRevisionsSyncFlagsLockModeAndAlias) {
    NoteStore store;
    const NoteId o1 = store.open_note("C:\\Notes\\first.md", "", "# First\r\n").note_id;
    const NoteId o2 = store.open_note("C:\\Notes\\second.md", "", "# Second\n").note_id;
    REQUIRE(store.update_body(o1, "# First Edited\r\n"));
    REQUIRE(store.mark_missing(o1));
    REQUIRE(store.set_display_alias(o1, "Pinned Spec"));
    REQUIRE(store.set_lock_mode(o1, NoteLockMode::ViewOnly));
    REQUIRE(store.set_lock_mode(o2, NoteLockMode::ReadOnly));

    const NoteRecord before_o1 = *store.find(o1);
    const NoteRecord before_o2 = *store.find(o2);

    CHECK(store.reorder_note(o1, 1));
    CHECK(ids_of_kind(store, NoteKind::Opened) == (std::vector<NoteId>{o2, o1}));

    const NoteRecord* after_o1 = store.find(o1);
    const NoteRecord* after_o2 = store.find(o2);
    REQUIRE(after_o1 != nullptr && after_o2 != nullptr);

    CHECK_EQ(after_o1->id, before_o1.id);
    CHECK_EQ(after_o1->content_revision, before_o1.content_revision);
    CHECK_EQ(after_o1->sync.dirty, before_o1.sync.dirty);
    CHECK_EQ(after_o1->sync.missing, before_o1.sync.missing);
    CHECK_EQ(after_o1->sync.external_change_pending, before_o1.sync.external_change_pending);
    CHECK_EQ(after_o1->lock_mode, NoteLockMode::ViewOnly);
    CHECK_EQ(after_o1->display_alias, std::string("Pinned Spec"));
    CHECK_EQ(after_o1->body, before_o1.body);

    CHECK_EQ(after_o2->id, before_o2.id);
    CHECK_EQ(after_o2->content_revision, before_o2.content_revision);
    CHECK_EQ(after_o2->lock_mode, NoteLockMode::ReadOnly);
    CHECK_EQ(after_o2->body, before_o2.body);
}

TEST(Md4_NoteReorder, SessionPersistenceRoundTripsReorderedTempAndOpenedOrder) {
    NoteStore store;
    const NoteId t1 = store.create_temporary_note();
    const NoteId t2 = store.create_temporary_note();
    const NoteId t3 = store.create_temporary_note();
    REQUIRE(store.rename_temporary_note(t1, "Alpha.md"));
    REQUIRE(store.rename_temporary_note(t2, "Beta.md"));
    REQUIRE(store.rename_temporary_note(t3, "Gamma.md"));
    REQUIRE(store.update_body(t1, "A"));
    REQUIRE(store.update_body(t2, "B"));
    REQUIRE(store.update_body(t3, "C"));

    const NoteId o1 = store.open_note("C:\\Docs\\one.md", "", "1").note_id;
    const NoteId o2 = store.open_note("C:\\Docs\\two.md", "", "2").note_id;
    const NoteId o3 = store.open_note("C:\\Docs\\three.md", "", "3").note_id;

    // Reorder both sections: Temp -> [t3, t1, t2], Opened -> [o2, o3, o1].
    REQUIRE(store.reorder_note(t3, 0));
    REQUIRE(store.reorder_note(o1, 2));

    SessionSnapshot snap{};
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = store.next_note_id();
    snap.active_note_id = t1;
    for (const NoteRecord& rec : store.notes()) {
        if (rec.kind == NoteKind::Temporary) {
            snap.temp_notes.push_back(rec);
        } else {
            snap.opened_notes.push_back(
                OpenedNoteEntry{rec.id, rec.display_path, rec.display_alias, rec.lock_mode});
        }
    }

    MemoryFs fs;
    const SessionIO io = fs.make_io();
    const SessionSaveResult saved = save_session(io, snap);
    REQUIRE(saved.ok);

    const std::string& manifest = fs.files.at(std::string(kSessionManifestRelPath));
    CHECK(manifest.find("format_version=1\n") != std::string::npos);
    CHECK(manifest.find("temp.order=" + std::to_string(t3) + "," + std::to_string(t1) + "," +
                        std::to_string(t2) + "\n") != std::string::npos);
    CHECK(manifest.find("opened.order=" + std::to_string(o2) + "," + std::to_string(o3) + "," +
                        std::to_string(o1) + "\n") != std::string::npos);

    const SessionLoadResult loaded = load_session(io);
    REQUIRE(loaded.status == SessionLoadStatus::Ok);
    CHECK(loaded.warnings.empty());
    REQUIRE(loaded.snapshot.temp_notes.size() == 3u);
    REQUIRE(loaded.snapshot.opened_notes.size() == 3u);

    CHECK_EQ(loaded.snapshot.temp_notes[0].id, t3);
    CHECK_EQ(loaded.snapshot.temp_notes[1].id, t1);
    CHECK_EQ(loaded.snapshot.temp_notes[2].id, t2);
    CHECK_EQ(loaded.snapshot.opened_notes[0].id, o2);
    CHECK_EQ(loaded.snapshot.opened_notes[1].id, o3);
    CHECK_EQ(loaded.snapshot.opened_notes[2].id, o1);
}
