#include "TestFramework.hpp"
#include "core/SessionPersistence.hpp"

#include <cstddef>
#include <cstdint>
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
    std::vector<std::string> read_log;
    std::vector<std::string> write_log;
    std::vector<std::string> remove_log;
    std::string fail_write_path;

    SessionIO make_io() {
        SessionIO io;
        io.read_bytes = [this](std::string_view rel_path) -> std::optional<std::string> {
            const std::string key(rel_path);
            read_log.push_back(key);
            const auto it = files.find(key);
            if (it == files.end()) {
                return std::nullopt;
            }
            return it->second;
        };
        io.write_atomic = [this](std::string_view rel_path, std::string_view bytes) -> bool {
            const std::string key(rel_path);
            write_log.push_back(key);
            if (!fail_write_path.empty() && key == fail_write_path) {
                return false;
            }
            files[key] = std::string(bytes);
            return true;
        };
        io.remove = [this](std::string_view rel_path) -> bool {
            const std::string key(rel_path);
            remove_log.push_back(key);
            return files.erase(key) > 0;
        };
        return io;
    }
};

NoteRecord make_temp_note(NoteId id,
                          std::string_view title,
                          std::string_view body,
                          bool has_utf8_bom = false,
                          LineEnding line_ending = LineEnding::Crlf) {
    NoteRecord note;
    note.id = id;
    note.kind = NoteKind::Temporary;
    note.title = std::string(title);
    note.body = std::string(body);
    note.has_utf8_bom = has_utf8_bom;
    note.line_ending = line_ending;
    return note;
}

PopOutWindowState make_popout(NoteId note_id, LayerMode layer) {
    PopOutWindowState state;
    state.note_id = note_id;
    state.layer = layer;
    return state;
}

bool has_warning_containing(const std::vector<std::string>& warnings,
                            std::string_view token_a,
                            std::string_view token_b) {
    for (const std::string& warning : warnings) {
        if (warning.find(token_a) != std::string::npos &&
            warning.find(token_b) != std::string::npos) {
            return true;
        }
    }
    return false;
}

}  // namespace

TEST(SessionPersistence, SaveSession_RejectsInvalidKindIdsCollisionsAndManifestWriteFailure) {
    MemoryFs fs;
    const std::string prior_manifest = "format_version=1\nnext_note_id=2\n";
    fs.files[std::string(kSessionManifestRelPath)] = prior_manifest;
    SessionIO io = fs.make_io();

    SessionSnapshot base_snap;
    base_snap.format_version = kSessionFormatVersion;
    base_snap.next_note_id = 10;
    base_snap.temp_notes.push_back(make_temp_note(1, "One.md", "body\n", false, LineEnding::Lf));
    base_snap.opened_notes.push_back(OpenedNoteEntry{4, "C:\\Docs\\Four.md"});

    std::vector<SessionSnapshot> invalid_cases;
    invalid_cases.reserve(8);

    {
        SessionSnapshot bad = base_snap;
        bad.format_version = 0;
        invalid_cases.push_back(bad);
    }
    {
        SessionSnapshot bad = base_snap;
        bad.format_version = std::numeric_limits<std::uint32_t>::max();
        invalid_cases.push_back(bad);
    }
    {
        SessionSnapshot bad = base_snap;
        bad.temp_notes[0].kind = NoteKind::Opened;
        invalid_cases.push_back(bad);
    }
    {
        SessionSnapshot bad = base_snap;
        bad.temp_notes[0].id = kInvalidNoteId;
        invalid_cases.push_back(bad);
    }
    {
        SessionSnapshot bad = base_snap;
        bad.temp_notes.push_back(make_temp_note(1, "Dup.md", "dup\n", false, LineEnding::Lf));
        invalid_cases.push_back(bad);
    }
    {
        SessionSnapshot bad = base_snap;
        bad.opened_notes[0].id = kInvalidNoteId;
        invalid_cases.push_back(bad);
    }
    {
        SessionSnapshot bad = base_snap;
        bad.opened_notes.push_back(OpenedNoteEntry{4, "C:\\Docs\\DupFour.md"});
        invalid_cases.push_back(bad);
    }
    {
        SessionSnapshot bad = base_snap;
        bad.opened_notes[0].id = 1;
        invalid_cases.push_back(bad);
    }

    for (const SessionSnapshot& invalid_snap : invalid_cases) {
        fs.write_log.clear();
        const SessionSaveResult res = save_session(io, invalid_snap);
        CHECK(!res.ok);
        CHECK(!res.error.empty());
        CHECK(fs.write_log.empty());
        CHECK_EQ(fs.files[std::string(kSessionManifestRelPath)], prior_manifest);
    }

    // Case 9: manifest write fails after temp note write succeeds.
    fs.fail_write_path = std::string(kSessionManifestRelPath);
    fs.write_log.clear();
    const SessionSaveResult manifest_fail = save_session(io, base_snap);
    CHECK(!manifest_fail.ok);
    CHECK(!manifest_fail.error.empty());
    REQUIRE(fs.write_log.size() == 2);
    CHECK_EQ(fs.write_log[0], std::string("temp/1.md"));
    CHECK_EQ(fs.write_log[1], std::string("session.ini"));
    CHECK_EQ(fs.files[std::string(kSessionManifestRelPath)], prior_manifest);
}

TEST(SessionPersistence, LoadSession_IsReadOnlyScopedToTempPathsAndPreservesNextIdFloor) {
    // Part 1: read-only behavior across non-Ok statuses.
    {
        MemoryFs fs;
        SessionIO io = fs.make_io();

        const SessionLoadResult missing_res = load_session(io);
        CHECK_EQ(missing_res.status, SessionLoadStatus::NotFound);
        CHECK(fs.write_log.empty());
        CHECK(fs.remove_log.empty());

        fs.files["session.ini"] = "format_version=1\n\xFF";
        const SessionLoadResult corrupt_res = load_session(io);
        CHECK_EQ(corrupt_res.status, SessionLoadStatus::Corrupt);
        CHECK(fs.write_log.empty());
        CHECK(fs.remove_log.empty());

        fs.files["session.ini"] = "format_version=2\nnext_note_id=5\n";
        const SessionLoadResult future_res = load_session(io);
        CHECK_EQ(future_res.status, SessionLoadStatus::UnsupportedVersion);
        CHECK(fs.write_log.empty());
        CHECK(fs.remove_log.empty());
    }

    // Part 2: scoped reads, preserved active_note_id, and preserved next_note_id floor.
    {
        MemoryFs fs;
        fs.files["session.ini"] =
            "format_version=1\n"
            "next_note_id=1\n"
            "active_note_id=4\n"
            "temp.order=10,3\n"
            "temp.10.title=Gone.md\n"
            "temp.3.title=Alive.md\n"
            "opened.order=4\n"
            "opened.4.path=C:\\\\Docs\\\\ReadMe.md\n";
        fs.files["temp/3.md"] = "alive\n";

        SessionIO io = fs.make_io();
        const SessionLoadResult res = load_session(io);
        CHECK_EQ(res.status, SessionLoadStatus::Ok);
        CHECK(!res.warnings.empty());
        CHECK(fs.write_log.empty());
        CHECK(fs.remove_log.empty());

        REQUIRE(res.snapshot.temp_notes.size() == 1);
        CHECK_EQ(res.snapshot.temp_notes[0].id, NoteId{3});
        REQUIRE(res.snapshot.opened_notes.size() == 1);
        CHECK_EQ(res.snapshot.opened_notes[0].id, NoteId{4});
        CHECK_EQ(res.snapshot.active_note_id, NoteId{4});
        CHECK_EQ(res.snapshot.next_note_id, NoteId{11});

        REQUIRE(fs.read_log.size() == 3);
        CHECK_EQ(fs.read_log[0], std::string("session.ini"));
        CHECK_EQ(fs.read_log[1], std::string("temp/10.md"));
        CHECK_EQ(fs.read_log[2], std::string("temp/3.md"));
    }
}

TEST(SessionPersistence, ParseManifest_OmittedOrderUsesAppearanceAndPartialOrderRecoversUnlisted) {
    const std::string entries =
        "temp.9.title=Nine.md\n"
        "temp.2.title=Two.md\n"
        "temp.5.title=Five.md\n"
        "opened.12.path=C:\\\\Docs\\\\Twelve.md\n"
        "opened.4.path=C:\\\\Docs\\\\Four.md\n"
        "popout.12.layer=always_on_top\n"
        "popout.2.layer=desktop_pinned\n";

    // Case 1: omitted *.order lines follow appearance order cleanly without warnings.
    {
        const ManifestParseResult res = parse_manifest("format_version=1\n" + entries);
        CHECK_EQ(res.status, ManifestStatus::Ok);
        CHECK(res.warnings.empty());

        REQUIRE(res.snapshot.temp_notes.size() == 3);
        CHECK_EQ(res.snapshot.temp_notes[0].id, NoteId{9});
        CHECK_EQ(res.snapshot.temp_notes[1].id, NoteId{2});
        CHECK_EQ(res.snapshot.temp_notes[2].id, NoteId{5});

        REQUIRE(res.snapshot.opened_notes.size() == 2);
        CHECK_EQ(res.snapshot.opened_notes[0].id, NoteId{12});
        CHECK_EQ(res.snapshot.opened_notes[1].id, NoteId{4});

        REQUIRE(res.snapshot.popouts.size() == 2);
        CHECK_EQ(res.snapshot.popouts[0].note_id, NoteId{12});
        CHECK_EQ(res.snapshot.popouts[1].note_id, NoteId{2});
    }

    // Case 2: partial/stale *.order lines recover unlisted entries and emit diagnostics.
    {
        const std::string partial_manifest =
            "format_version=1\n"
            "temp.order=5,99\n"
            "opened.order=4\n"
            "popout.order=2,77\n" +
            entries;
        const ManifestParseResult res = parse_manifest(partial_manifest);
        CHECK_EQ(res.status, ManifestStatus::Ok);

        REQUIRE(res.snapshot.temp_notes.size() == 3);
        CHECK_EQ(res.snapshot.temp_notes[0].id, NoteId{5});
        CHECK_EQ(res.snapshot.temp_notes[1].id, NoteId{9});
        CHECK_EQ(res.snapshot.temp_notes[2].id, NoteId{2});

        REQUIRE(res.snapshot.opened_notes.size() == 2);
        CHECK_EQ(res.snapshot.opened_notes[0].id, NoteId{4});
        CHECK_EQ(res.snapshot.opened_notes[1].id, NoteId{12});

        REQUIRE(res.snapshot.popouts.size() == 2);
        CHECK_EQ(res.snapshot.popouts[0].note_id, NoteId{2});
        CHECK_EQ(res.snapshot.popouts[1].note_id, NoteId{12});

        CHECK(res.warnings.size() >= std::size_t{6});
        CHECK(has_warning_containing(res.warnings, "temp", "99"));
        CHECK(has_warning_containing(res.warnings, "temp", "9"));
        CHECK(has_warning_containing(res.warnings, "temp", "2"));
        CHECK(has_warning_containing(res.warnings, "opened", "12"));
        CHECK(has_warning_containing(res.warnings, "popout", "77"));
        CHECK(has_warning_containing(res.warnings, "popout", "12"));
    }

    // Case 3: explicitly empty temp.order= with entries recovers entry with a warning.
    {
        const ManifestParseResult res = parse_manifest(
            "format_version=1\n"
            "temp.order=\n"
            "temp.3.title=Three.md\n");
        CHECK_EQ(res.status, ManifestStatus::Ok);
        REQUIRE(res.snapshot.temp_notes.size() == 1);
        CHECK_EQ(res.snapshot.temp_notes[0].id, NoteId{3});
        CHECK(!res.warnings.empty());
    }
}

TEST(SessionPersistence, EmptySnapshotCanonicalIdempotencyAndTransientScrub) {
    // Case 1: empty default snapshot saves only session.ini and reloads canonically.
    {
        MemoryFs fs;
        SessionIO io = fs.make_io();
        SessionSnapshot empty;

        const SessionSaveResult save_res = save_session(io, empty);
        REQUIRE(save_res.ok);
        REQUIRE(fs.write_log.size() == 1);
        CHECK_EQ(fs.write_log[0], std::string("session.ini"));

        const SessionLoadResult load_res = load_session(io);
        CHECK_EQ(load_res.status, SessionLoadStatus::Ok);
        CHECK(load_res.warnings.empty());
        CHECK_EQ(load_res.snapshot.format_version, kSessionFormatVersion);
        CHECK_EQ(load_res.snapshot.next_note_id, NoteId{1});
        CHECK_EQ(load_res.snapshot.active_note_id, kInvalidNoteId);
        CHECK((load_res.snapshot.main_window == MainWindowState{}));
        CHECK(load_res.snapshot.temp_notes.empty());
        CHECK(load_res.snapshot.opened_notes.empty());
        CHECK(load_res.snapshot.popouts.empty());
        CHECK_EQ(serialize_manifest(load_res.snapshot), fs.files["session.ini"]);
    }

    // Case 2: transient runtime fields on Temporary notes are scrubbed on reload.
    {
        MemoryFs fs;
        SessionIO io = fs.make_io();
        SessionSnapshot snap;
        snap.next_note_id = 10;
        snap.active_note_id = 5;

        NoteRecord dirty_temp = make_temp_note(5, "Scratch.md", "hi\r\n", false, LineEnding::Crlf);
        dirty_temp.display_path = "C:\\stale.md";
        dirty_temp.canonical_key = "c:\\stale.md";
        dirty_temp.sync = SyncFlags{true, true, true};
        dirty_temp.content_revision = 42;
        snap.temp_notes.push_back(dirty_temp);

        const SessionSaveResult save_res = save_session(io, snap);
        REQUIRE(save_res.ok);

        const SessionLoadResult load_res = load_session(io);
        CHECK_EQ(load_res.status, SessionLoadStatus::Ok);
        CHECK(load_res.warnings.empty());
        REQUIRE(load_res.snapshot.temp_notes.size() == 1);

        const NoteRecord& reloaded = load_res.snapshot.temp_notes[0];
        CHECK_EQ(reloaded.kind, NoteKind::Temporary);
        CHECK(reloaded.display_path.empty());
        CHECK(reloaded.canonical_key.empty());
        CHECK((reloaded.sync == SyncFlags{}));
        CHECK_EQ(reloaded.content_revision, std::uint64_t{0});
        CHECK_EQ(reloaded.body, std::string("hi\r\n"));
        CHECK(!reloaded.has_utf8_bom);
        CHECK_EQ(reloaded.line_ending, LineEnding::Crlf);
        CHECK_EQ(serialize_manifest(load_res.snapshot), fs.files["session.ini"]);
    }
}

TEST(SessionPersistence, FaultOnTempAndManifestThenDelete_RecoversWithoutRecyclingId) {
    MemoryFs fs;
    SessionIO io = fs.make_io();

    // Step 1: persist valid baseline v1.
    SessionSnapshot v1;
    v1.next_note_id = 6;
    v1.active_note_id = 5;
    v1.temp_notes.push_back(make_temp_note(1, "One.md", "v1-1\n", false, LineEnding::Lf));
    v1.temp_notes.push_back(make_temp_note(5, "Five.md", "v1-5\r\n", false, LineEnding::Crlf));
    v1.opened_notes.push_back(OpenedNoteEntry{3, "C:\\a.md"});
    v1.popouts.push_back(make_popout(5, LayerMode::AlwaysOnTop));
    v1.popouts.push_back(make_popout(3, LayerMode::Normal));

    const SessionSaveResult save_v1 = save_session(io, v1);
    REQUIRE(save_v1.ok);
    const std::string manifest_v1 = fs.files["session.ini"];

    // Step 2: fail while writing new temp/6.md.
    SessionSnapshot v2 = v1;
    v2.next_note_id = 7;
    v2.active_note_id = 6;
    v2.temp_notes[0].body = "v2-1\n";
    v2.temp_notes[1] = make_temp_note(6, "Six.md", "v2-6\n", false, LineEnding::Lf);

    fs.fail_write_path = "temp/6.md";
    const SessionSaveResult fail_temp = save_session(io, v2);
    CHECK(!fail_temp.ok);
    CHECK_EQ(fs.files["session.ini"], manifest_v1);
    CHECK(fs.files.find("temp/6.md") == fs.files.end());

    // Step 3: fail while writing session.ini.
    fs.fail_write_path = "session.ini";
    const SessionSaveResult fail_manifest = save_session(io, v2);
    CHECK(!fail_manifest.ok);
    CHECK(!fail_manifest.error.empty());
    CHECK_EQ(fs.files["session.ini"], manifest_v1);

    // Step 4: simulate crash mid-delete of temp/5.md while session.ini is still manifest_v1.
    fs.fail_write_path.clear();
    CHECK(delete_temp_note_file(io, 5).ok);

    // Step 5: reload recovers valid entries without recycling id 5.
    const SessionLoadResult recovered = load_session(io);
    CHECK_EQ(recovered.status, SessionLoadStatus::Ok);
    CHECK(!recovered.warnings.empty());
    REQUIRE(recovered.snapshot.temp_notes.size() == 1);
    CHECK_EQ(recovered.snapshot.temp_notes[0].id, NoteId{1});
    CHECK_EQ(recovered.snapshot.temp_notes[0].body, std::string("v2-1\n"));
    REQUIRE(recovered.snapshot.opened_notes.size() == 1);
    CHECK_EQ(recovered.snapshot.opened_notes[0].id, NoteId{3});
    REQUIRE(recovered.snapshot.popouts.size() == 1);
    CHECK_EQ(recovered.snapshot.popouts[0].note_id, NoteId{3});
    CHECK_EQ(recovered.snapshot.active_note_id, kInvalidNoteId);
    CHECK_EQ(recovered.snapshot.next_note_id, NoteId{6});

    // Step 6 & 7: add new temp note using recovered next_note_id (6), save, and reload cleanly.
    SessionSnapshot v3 = recovered.snapshot;
    const NoteId allocated_id = recovered.snapshot.next_note_id;
    v3.temp_notes.push_back(
        make_temp_note(allocated_id, "NewSix.md", "v3-6\n", false, LineEnding::Lf));
    v3.active_note_id = allocated_id;
    v3.next_note_id = allocated_id + 1;

    const SessionSaveResult save_v3 = save_session(io, v3);
    REQUIRE(save_v3.ok);

    const SessionLoadResult final_load = load_session(io);
    CHECK_EQ(final_load.status, SessionLoadStatus::Ok);
    CHECK(final_load.warnings.empty());
    REQUIRE(final_load.snapshot.temp_notes.size() == 2);
    CHECK_EQ(final_load.snapshot.temp_notes[0].id, NoteId{1});
    CHECK_EQ(final_load.snapshot.temp_notes[0].body, std::string("v2-1\n"));
    CHECK_EQ(final_load.snapshot.temp_notes[1].id, NoteId{6});
    CHECK_EQ(final_load.snapshot.temp_notes[1].body, std::string("v3-6\n"));
    REQUIRE(final_load.snapshot.opened_notes.size() == 1);
    CHECK_EQ(final_load.snapshot.opened_notes[0].id, NoteId{3});
    REQUIRE(final_load.snapshot.popouts.size() == 1);
    CHECK_EQ(final_load.snapshot.popouts[0].note_id, NoteId{3});
    CHECK_EQ(final_load.snapshot.next_note_id, NoteId{7});
}

TEST(SessionPersistence, EditBomAndEol_PromoteTempToOpened_DeleteAndReAddLifecycle) {
    MemoryFs fs;
    SessionIO io = fs.make_io();

    // Step 1: save baseline with BOM+CRLF note 1, LF note 2, and popouts for both.
    SessionSnapshot baseline;
    baseline.next_note_id = 3;
    baseline.active_note_id = 1;
    baseline.temp_notes.push_back(
        make_temp_note(1, "First.md", "a\r\nb\r\n", true, LineEnding::Crlf));
    baseline.temp_notes.push_back(
        make_temp_note(2, "Second.md", "x\ny\n", false, LineEnding::Lf));
    baseline.popouts.push_back(make_popout(1, LayerMode::Normal));
    baseline.popouts.push_back(make_popout(2, LayerMode::AlwaysOnTop));

    const SessionSaveResult save_base = save_session(io, baseline);
    REQUIRE(save_base.ok);

    const SessionLoadResult s1 = load_session(io);
    CHECK_EQ(s1.status, SessionLoadStatus::Ok);
    CHECK(s1.warnings.empty());

    // Step 2: update note 1 in-place without calling save_session.
    const NoteRecord updated_1 = make_temp_note(1, "First.md", "a\nb\n", false, LineEnding::Lf);
    CHECK(save_temp_note(io, updated_1).ok);

    const SessionLoadResult s2 = load_session(io);
    CHECK_EQ(s2.status, SessionLoadStatus::Ok);
    CHECK(s2.warnings.empty());
    REQUIRE(s2.snapshot.temp_notes.size() == 2);
    CHECK_EQ(s2.snapshot.temp_notes[0].id, NoteId{1});
    CHECK(!s2.snapshot.temp_notes[0].has_utf8_bom);
    CHECK_EQ(s2.snapshot.temp_notes[0].line_ending, LineEnding::Lf);
    CHECK_EQ(s2.snapshot.temp_notes[0].body, std::string("a\nb\n"));
    CHECK_EQ(s2.snapshot.temp_notes[1].id, NoteId{2});
    CHECK(!s2.snapshot.temp_notes[1].has_utf8_bom);
    CHECK_EQ(s2.snapshot.temp_notes[1].line_ending, LineEnding::Lf);
    CHECK_EQ(s2.snapshot.temp_notes[1].body, std::string("x\ny\n"));
    REQUIRE(s2.snapshot.popouts.size() == 2);
    CHECK_EQ(s2.snapshot.popouts[0].note_id, NoteId{1});
    CHECK_EQ(s2.snapshot.popouts[0].layer, LayerMode::Normal);
    CHECK_EQ(s2.snapshot.popouts[1].note_id, NoteId{2});
    CHECK_EQ(s2.snapshot.popouts[1].layer, LayerMode::AlwaysOnTop);
    CHECK_EQ(s2.snapshot.active_note_id, NoteId{1});

    // Step 3: promote temp note 2 in-place to an opened note.
    SessionSnapshot promoted = s2.snapshot;
    promoted.temp_notes.erase(promoted.temp_notes.begin() + 1);
    promoted.opened_notes.push_back(OpenedNoteEntry{2, "D:\\Saved\\Second.md"});
    promoted.main_window.visible = false;
    promoted.active_note_id = 2;

    const SessionSaveResult save_promoted = save_session(io, promoted);
    CHECK(save_promoted.ok);
    CHECK(delete_temp_note_file(io, 2).ok);

    const SessionLoadResult s3 = load_session(io);
    CHECK_EQ(s3.status, SessionLoadStatus::Ok);
    CHECK(s3.warnings.empty());
    REQUIRE(s3.snapshot.temp_notes.size() == 1);
    CHECK_EQ(s3.snapshot.temp_notes[0].id, NoteId{1});
    REQUIRE(s3.snapshot.opened_notes.size() == 1);
    CHECK_EQ(s3.snapshot.opened_notes[0].id, NoteId{2});
    REQUIRE(s3.snapshot.popouts.size() == 2);
    CHECK_EQ(s3.snapshot.popouts[0].note_id, NoteId{1});
    CHECK_EQ(s3.snapshot.popouts[0].layer, LayerMode::Normal);
    CHECK_EQ(s3.snapshot.popouts[1].note_id, NoteId{2});
    CHECK_EQ(s3.snapshot.popouts[1].layer, LayerMode::AlwaysOnTop);
    CHECK(!s3.snapshot.main_window.visible);
    CHECK_EQ(s3.snapshot.active_note_id, NoteId{2});
    CHECK(fs.files.find("temp/2.md") == fs.files.end());

    // Step 4: delete temp note 1 and add new temp note 3 with Mixed line endings.
    SessionSnapshot s4_in = s3.snapshot;
    s4_in.temp_notes.clear();
    s4_in.popouts.erase(s4_in.popouts.begin());
    const NoteId new_id = s3.snapshot.next_note_id;
    s4_in.temp_notes.push_back(
        make_temp_note(new_id, "Third.md", "win\r\nunix\n", false, LineEnding::Mixed));
    s4_in.next_note_id = new_id + 1;

    const SessionSaveResult save_s4 = save_session(io, s4_in);
    CHECK(save_s4.ok);
    CHECK(delete_temp_note_file(io, 1).ok);

    const SessionLoadResult s4 = load_session(io);
    CHECK_EQ(s4.status, SessionLoadStatus::Ok);
    CHECK(s4.warnings.empty());
    REQUIRE(s4.snapshot.temp_notes.size() == 1);
    CHECK_EQ(s4.snapshot.temp_notes[0].id, NoteId{3});
    CHECK_EQ(s4.snapshot.temp_notes[0].line_ending, LineEnding::Mixed);
    REQUIRE(s4.snapshot.opened_notes.size() == 1);
    CHECK_EQ(s4.snapshot.opened_notes[0].id, NoteId{2});
    REQUIRE(s4.snapshot.popouts.size() == 1);
    CHECK_EQ(s4.snapshot.popouts[0].note_id, NoteId{2});
    CHECK_EQ(s4.snapshot.next_note_id, NoteId{4});
    CHECK(fs.files.find("temp/1.md") == fs.files.end());
    CHECK_EQ(serialize_manifest(s4.snapshot), fs.files["session.ini"]);
}

TEST(SessionPersistence, ParseAndLoad_LeadingUtf8BomOpenedPathsParityAndCascade) {
    const std::string manifest =
        "format_version=1\n"
        "next_note_id=10\n"
        "active_note_id=3\n"
        "opened.order=1,2,3,4\n"
        "opened.1.path=\xEF\xBB\xBF\n"
        "opened.2.path=\xEF\xBB\xBF\xEF\xBB\xBF   \t \n"
        "opened.3.path=\xEF\xBB\xBF" "C:\\\\Docs\\\\Note.md\n"
        "opened.4.path=c:/docs/note.md\n"
        "popout.order=1,2,3,4\n"
        "popout.1.layer=normal\n"
        "popout.2.layer=always_on_top\n"
        "popout.3.layer=desktop_pinned\n"
        "popout.4.layer=normal\n";

    const ManifestParseResult parsed = parse_manifest(manifest);
    CHECK_EQ(parsed.status, ManifestStatus::Ok);
    CHECK(parsed.warnings.size() >= std::size_t{6});

    REQUIRE(parsed.snapshot.opened_notes.size() == std::size_t{1});
    CHECK_EQ(parsed.snapshot.opened_notes[0].id, NoteId{3});
    CHECK_EQ(parsed.snapshot.opened_notes[0].display_path, std::string("C:\\Docs\\Note.md"));

    REQUIRE(parsed.snapshot.popouts.size() == std::size_t{1});
    CHECK_EQ(parsed.snapshot.popouts[0].note_id, NoteId{3});
    CHECK_EQ(parsed.snapshot.popouts[0].layer, LayerMode::DesktopPinned);
    CHECK_EQ(parsed.snapshot.active_note_id, NoteId{3});

    MemoryFs fs;
    fs.files[std::string(kSessionManifestRelPath)] = manifest;
    const SessionLoadResult loaded = load_session(fs.make_io());
    CHECK_EQ(loaded.status, SessionLoadStatus::Ok);
    REQUIRE(loaded.snapshot.opened_notes.size() == std::size_t{1});
    CHECK_EQ(loaded.snapshot.opened_notes[0].id, NoteId{3});
    CHECK_EQ(loaded.snapshot.opened_notes[0].display_path, std::string("C:\\Docs\\Note.md"));
    REQUIRE(loaded.snapshot.popouts.size() == std::size_t{1});
    CHECK_EQ(loaded.snapshot.popouts[0].note_id, NoteId{3});
    CHECK_EQ(loaded.snapshot.active_note_id, NoteId{3});
}

TEST(SessionPersistence, ParseManifest_DuplicateScalarOrderAndPopOutFieldsKeepFirstOccurrence) {
    const std::string manifest =
        "format_version=1\n"
        "next_note_id=50\n"
        "next_note_id=99\n"
        "active_note_id=1\n"
        "active_note_id=2\n"
        "main.visible=false\n"
        "main.visible=true\n"
        "main.layer=desktop_pinned\n"
        "main.layer=always_on_top\n"
        "main.bounds=10,20,640,480\n"
        "main.bounds=99,99,900,700\n"
        "main.chapters_collapsed=true\n"
        "main.chapters_collapsed=false\n"
        "temp.order=2,1\n"
        "temp.order=1,2\n"
        "temp.1.title=One.md\n"
        "temp.2.title=Two.md\n"
        "opened.order=4,3\n"
        "opened.order=3,4\n"
        "opened.3.path=C:\\\\Docs\\\\Three.md\n"
        "opened.4.path=C:\\\\Docs\\\\Four.md\n"
        "popout.order=2,1\n"
        "popout.order=1,2\n"
        "popout.1.layer=always_on_top\n"
        "popout.1.layer=normal\n"
        "popout.1.bounds=15,25,300,200\n"
        "popout.1.bounds=80,80,500,500\n"
        "popout.1.chapters_collapsed=true\n"
        "popout.1.chapters_collapsed=false\n"
        "popout.2.layer=desktop_pinned\n";

    const ManifestParseResult parsed = parse_manifest(manifest);
    CHECK_EQ(parsed.status, ManifestStatus::Ok);
    // 6 scalar duplicates + 3 *.order duplicates + 3 popout.1.* field duplicates = 12 warnings.
    CHECK_EQ(parsed.warnings.size(), std::size_t{12});

    CHECK_EQ(parsed.snapshot.next_note_id, NoteId{50});
    CHECK_EQ(parsed.snapshot.active_note_id, NoteId{1});
    CHECK(!parsed.snapshot.main_window.visible);
    CHECK_EQ(parsed.snapshot.main_window.layer, LayerMode::DesktopPinned);
    CHECK((parsed.snapshot.main_window.bounds == WindowBounds{10, 20, 640, 480}));
    CHECK(parsed.snapshot.main_window.chapters_collapsed);

    REQUIRE(parsed.snapshot.temp_notes.size() == std::size_t{2});
    CHECK_EQ(parsed.snapshot.temp_notes[0].id, NoteId{2});
    CHECK_EQ(parsed.snapshot.temp_notes[1].id, NoteId{1});

    REQUIRE(parsed.snapshot.opened_notes.size() == std::size_t{2});
    CHECK_EQ(parsed.snapshot.opened_notes[0].id, NoteId{4});
    CHECK_EQ(parsed.snapshot.opened_notes[1].id, NoteId{3});

    REQUIRE(parsed.snapshot.popouts.size() == std::size_t{2});
    CHECK_EQ(parsed.snapshot.popouts[0].note_id, NoteId{2});
    CHECK_EQ(parsed.snapshot.popouts[0].layer, LayerMode::DesktopPinned);
    CHECK_EQ(parsed.snapshot.popouts[1].note_id, NoteId{1});
    CHECK_EQ(parsed.snapshot.popouts[1].layer, LayerMode::AlwaysOnTop);
    CHECK((parsed.snapshot.popouts[1].bounds == WindowBounds{15, 25, 300, 200}));
    CHECK(parsed.snapshot.popouts[1].chapters_collapsed);
}

TEST(SessionPersistence, ParseManifest_CharacterizationSeenPrecedenceAndWireFormat) {
    // 1. Exact format_version=1 wire format characterization for a complete snapshot.
    SessionSnapshot snap;
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = 10;
    snap.active_note_id = 3;
    snap.main_window.visible = true;
    snap.main_window.layer = LayerMode::Normal;
    snap.main_window.bounds = WindowBounds{10, 20, 900, 600};
    snap.main_window.chapters_collapsed = false;
    snap.main_window.left_panel_collapsed = true;
    snap.main_window.left_panel_width_dip = 260;
    snap.main_window.chapters_panel_width_dip = 230;
    snap.viewer_font_size_dip = 16;

    NoteRecord temp = make_temp_note(1, "Scratch.md", "body");
    temp.lock_mode = NoteLockMode::ViewOnly;
    snap.temp_notes.push_back(temp);
    snap.opened_notes.push_back(
        OpenedNoteEntry{3, "C:\\Docs\\Note.md", "My Note", NoteLockMode::ReadOnly});
    PopOutWindowState pop{};
    pop.note_id = 3;
    pop.layer = LayerMode::AlwaysOnTop;
    pop.bounds = WindowBounds{40, 50, 500, 400};
    pop.chapters_collapsed = true;
    pop.chapters_panel_width_dip = 210;
    snap.popouts.push_back(pop);

    const std::string expected_wire =
        "format_version=1\n"
        "next_note_id=10\n"
        "active_note_id=3\n"
        "main.visible=true\n"
        "main.layer=normal\n"
        "main.bounds=10,20,900,600\n"
        "main.chapters_collapsed=false\n"
        "main.left_panel_collapsed=true\n"
        "main.left_panel_width=260\n"
        "main.chapters_panel_width=230\n"
        "viewer.font_size_dip=16\n"
        "temp.order=1\n"
        "temp.1.title=Scratch.md\n"
        "temp.1.lock_mode=view_only\n"
        "opened.order=3\n"
        "opened.3.path=C:\\\\Docs\\\\Note.md\n"
        "opened.3.alias=My Note\n"
        "opened.3.lock_mode=read_only\n"
        "popout.order=3\n"
        "popout.3.layer=always_on_top\n"
        "popout.3.bounds=40,50,500,400\n"
        "popout.3.chapters_collapsed=true\n"
        "popout.3.chapters_panel_width=210\n";
    CHECK_EQ(serialize_manifest(snap), expected_wire);

    // 2. Seen-flag & malformed-key precedence:
    // - Malformed escape on temp.<id>.title / opened.<id>.path does NOT mark seen, so a following
    //   valid line recovers the entity.
    // - Invalid values on scalar/optional/popout fields DO mark seen, so a following valid line
    //   is treated as a duplicate and ignored.
    const std::string tricky =
        "format_version=1\n"
        "main.left_panel_collapsed=bogus\n"
        "main.left_panel_collapsed=true\n"
        "temp.badkey=1\n"
        "temp.1.unknown_field=1\n"
        "temp.1.title=Bad\\qEscape\n"
        "temp.1.title=Recovered.md\n"
        "temp.1.title=SecondIgnored.md\n"
        "temp.1.lock_mode=bogus_lock\n"
        "temp.1.lock_mode=read_only\n"
        "temp.2.lock_mode=view_only\n"
        "opened.badkey=1\n"
        "opened.3.unknown_field=1\n"
        "opened.3.path=Bad\\qPath\n"
        "opened.3.path=C:\\\\Docs\\\\Recovered.md\n"
        "opened.3.path=C:\\\\Docs\\\\SecondIgnored.md\n"
        "opened.3.alias=Bad\\qAlias\n"
        "opened.3.alias=IgnoredAlias\n"
        "opened.3.lock_mode=bogus_lock\n"
        "opened.3.lock_mode=view_only\n"
        "opened.4.alias=OrphanAlias\n"
        "popout.badkey=1\n"
        "popout.0.badfield=1\n"
        "popout.3.badfield=1\n"
        "popout.3.layer=bogus_layer\n"
        "popout.3.layer=always_on_top\n";

    const ManifestParseResult parsed = parse_manifest(tricky);
    CHECK_EQ(parsed.status, ManifestStatus::Ok);
    CHECK(!parsed.snapshot.main_window.left_panel_collapsed);  // First invalid kept default; second ignored.

    REQUIRE(parsed.snapshot.temp_notes.size() == std::size_t{1});
    CHECK_EQ(parsed.snapshot.temp_notes[0].id, NoteId{1});
    CHECK_EQ(parsed.snapshot.temp_notes[0].title, std::string("Recovered.md"));
    CHECK_EQ(parsed.snapshot.temp_notes[0].lock_mode, NoteLockMode::Unlocked);

    REQUIRE(parsed.snapshot.opened_notes.size() == std::size_t{1});
    CHECK_EQ(parsed.snapshot.opened_notes[0].id, NoteId{3});
    CHECK_EQ(parsed.snapshot.opened_notes[0].display_path, std::string("C:\\Docs\\Recovered.md"));
    CHECK(parsed.snapshot.opened_notes[0].display_alias.empty());
    CHECK_EQ(parsed.snapshot.opened_notes[0].lock_mode, NoteLockMode::Unlocked);

    REQUIRE(parsed.snapshot.popouts.size() == std::size_t{1});
    CHECK_EQ(parsed.snapshot.popouts[0].note_id, NoteId{3});
    CHECK_EQ(parsed.snapshot.popouts[0].layer, LayerMode::Normal);

    CHECK(has_warning_containing(parsed.warnings, "unknown temp key", "temp.badkey"));
    CHECK(has_warning_containing(parsed.warnings, "unknown temp key", "temp.1.unknown_field"));
    CHECK(has_warning_containing(parsed.warnings, "unknown opened key", "opened.badkey"));
    CHECK(has_warning_containing(parsed.warnings, "unknown opened key", "opened.3.unknown_field"));
    CHECK(has_warning_containing(parsed.warnings, "unknown popout key", "popout.badkey"));
    CHECK(has_warning_containing(parsed.warnings, "invalid popout note id", "popout.0.badfield"));
    CHECK(has_warning_containing(parsed.warnings, "unknown popout field", "popout.3.badfield"));
    CHECK(has_warning_containing(parsed.warnings, "incomplete temp note id 2", "missing required title"));
    CHECK(has_warning_containing(parsed.warnings, "incomplete opened note id 4", "missing required path"));
}
