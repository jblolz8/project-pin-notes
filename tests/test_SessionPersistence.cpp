#include "TestFramework.hpp"
#include "core/SessionPersistence.hpp"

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
    std::vector<std::string> write_log;
    std::vector<std::string> remove_log;
    std::string fail_write_path;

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

std::string replace_lf_with_crlf(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 32);
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '\n' && (i == 0 || input[i - 1] != '\r')) {
            out.append("\r\n");
        } else {
            out.push_back(input[i]);
        }
    }
    return out;
}

}  // namespace

TEST(SessionPersistence, ManifestRoundTripFullSnapshotAndEscaping) {
    SessionSnapshot snap;
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = 42;
    snap.active_note_id = 10;
    snap.main_window.visible = false;
    snap.main_window.layer = LayerMode::DesktopPinned;
    snap.main_window.bounds = WindowBounds{-1920, -40, 1280, 720};
    snap.main_window.chapters_collapsed = true;

    NoteRecord t1;
    t1.id = 7;
    t1.kind = NoteKind::Temporary;
    t1.title = "Key=Val\\Slash\tTab\nLF\rCR \xF0\x9F\x93\x8C Caf\xC3\xA9.md";
    snap.temp_notes.push_back(t1);

    NoteRecord t2;
    t2.id = 2;
    t2.kind = NoteKind::Temporary;
    t2.title = "Untitled 1.md";
    snap.temp_notes.push_back(t2);

    snap.opened_notes.push_back(
        OpenedNoteEntry{10, "C:\\Users\\Alice\\My=Notes\\\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\\todo.md"});
    snap.opened_notes.push_back(OpenedNoteEntry{4, "\\\\Server\\Share\\plain.txt"});

    snap.popouts.push_back(PopOutWindowState{2, LayerMode::AlwaysOnTop, WindowBounds{-400, 120, 500, 420}, true});
    snap.popouts.push_back(PopOutWindowState{10, LayerMode::Normal, WindowBounds{300, 200, 640, 480}, false});
    snap.popouts.push_back(PopOutWindowState{7, LayerMode::DesktopPinned, WindowBounds{50, 60, 400, 300}, true});

    const std::string encoded = serialize_manifest(snap);
    CHECK(!encoded.empty());
    CHECK(is_valid_utf8(encoded));

    const ManifestParseResult parsed = parse_manifest(encoded);
    CHECK_EQ(parsed.status, ManifestStatus::Ok);
    CHECK(parsed.warnings.empty());
    CHECK_EQ(parsed.snapshot.format_version, std::uint32_t{1});
    CHECK_EQ(parsed.snapshot.next_note_id, NoteId{42});
    CHECK_EQ(parsed.snapshot.active_note_id, NoteId{10});
    CHECK(parsed.snapshot.main_window == snap.main_window);

    REQUIRE(parsed.snapshot.temp_notes.size() == 2);
    CHECK_EQ(parsed.snapshot.temp_notes[0].id, NoteId{7});
    CHECK_EQ(parsed.snapshot.temp_notes[0].title, t1.title);
    CHECK_EQ(parsed.snapshot.temp_notes[1].id, NoteId{2});
    CHECK_EQ(parsed.snapshot.temp_notes[1].title, t2.title);

    REQUIRE(parsed.snapshot.opened_notes.size() == 2);
    CHECK_EQ(parsed.snapshot.opened_notes[0].id, NoteId{10});
    CHECK_EQ(parsed.snapshot.opened_notes[0].display_path, snap.opened_notes[0].display_path);
    CHECK_EQ(parsed.snapshot.opened_notes[1].id, NoteId{4});
    CHECK_EQ(parsed.snapshot.opened_notes[1].display_path, snap.opened_notes[1].display_path);

    REQUIRE(parsed.snapshot.popouts.size() == 3);
    CHECK(parsed.snapshot.popouts[0] == snap.popouts[0]);
    CHECK(parsed.snapshot.popouts[1] == snap.popouts[1]);
    CHECK(parsed.snapshot.popouts[2] == snap.popouts[2]);
}

TEST(SessionPersistence, ManifestAcceptsCrlfLfAndOptionalUtf8Bom) {
    SessionSnapshot snap;
    snap.next_note_id = 5;
    snap.active_note_id = 3;
    NoteRecord temp;
    temp.id = 3;
    temp.kind = NoteKind::Temporary;
    temp.title = "Notes.md";
    snap.temp_notes.push_back(temp);

    const std::string lf_manifest = serialize_manifest(snap);
    const std::string crlf_with_bom = join_utf8_bom(replace_lf_with_crlf(lf_manifest), true);

    const ManifestParseResult parsed = parse_manifest(crlf_with_bom);
    CHECK_EQ(parsed.status, ManifestStatus::Ok);
    CHECK(parsed.warnings.empty());
    CHECK_EQ(parsed.snapshot.active_note_id, NoteId{3});
    REQUIRE(parsed.snapshot.temp_notes.size() == 1);
    CHECK_EQ(parsed.snapshot.temp_notes[0].title, std::string("Notes.md"));
}

TEST(SessionPersistence, ManifestRejectsInvalidUtf8AndVersionErrors) {
    CHECK_EQ(parse_manifest("format_version=1\ntemp.1.title=bad\xFF").status,
             ManifestStatus::InvalidUtf8);
    CHECK_EQ(parse_manifest("next_note_id=5\n").status, ManifestStatus::InvalidManifest);
    CHECK_EQ(parse_manifest("format_version=0\n").status, ManifestStatus::InvalidManifest);
    CHECK_EQ(parse_manifest("format_version=abc\n").status, ManifestStatus::InvalidManifest);
    CHECK_EQ(parse_manifest("format_version=1\nformat_version=1\n").status,
             ManifestStatus::InvalidManifest);

    const ManifestParseResult future =
        parse_manifest("format_version=2\nfuture.setting=opaque\n");
    CHECK_EQ(future.status, ManifestStatus::UnsupportedVersion);

    const ManifestParseResult far_future = parse_manifest("format_version=99\n");
    CHECK_EQ(far_future.status, ManifestStatus::UnsupportedVersion);
}

TEST(SessionPersistence, ManifestPartialCorruptionAndOrphanResilience) {
    const std::string corrupt =
        "format_version=1\n"
        "next_note_id=not_a_number\n"
        "active_note_id=2\n"
        "malformed_line_without_equals\n"
        "unknown.key=ignored\n"
        "main.visible=maybe\n"
        "main.layer=floating_invalid\n"
        "main.bounds=10,20,0,400\n"
        "main.chapters_collapsed=true\n"
        "temp.order=2,0,abc,2,5\n"
        "temp.0.title=ZeroId.md\n"
        "temp.2.title=First.md\n"
        "temp.2.title=DuplicateIgnored.md\n"
        "temp.5.title=DanglingEscape\\\n"
        "temp.6.title=BadEscape\\q\n"
        "opened.order=2,8\n"
        "opened.2.path=C:\\\\Docs\\\\CollisionWithTemp.md\n"
        "opened.8.path=C:\\\\Docs\\\\Valid.md\n"
        "popout.order=2,2,777,8\n"
        "popout.2.layer=always_on_top\n"
        "popout.2.bounds=100,100,-5,300\n"
        "popout.2.chapters_collapsed=true\n"
        "popout.777.layer=desktop_pinned\n"
        "popout.777.bounds=10,10,300,200\n"
        "popout.8.layer=desktop_pinned\n"
        "popout.8.bounds=50,60,400,350\n";

    const ManifestParseResult parsed = parse_manifest(corrupt);
    CHECK_EQ(parsed.status, ManifestStatus::Ok);
    CHECK(!parsed.warnings.empty());

    // Invalid main window fields fell back to defaults, valid field preserved.
    CHECK(parsed.snapshot.main_window.visible);
    CHECK_EQ(parsed.snapshot.main_window.layer, LayerMode::Normal);
    CHECK((parsed.snapshot.main_window.bounds == WindowBounds{100, 100, 960, 640}));
    CHECK(parsed.snapshot.main_window.chapters_collapsed);

    // Valid temp note 2 preserved (first occurrence), invalid/corrupt temp notes skipped.
    REQUIRE(parsed.snapshot.temp_notes.size() == 1);
    CHECK_EQ(parsed.snapshot.temp_notes[0].id, NoteId{2});
    CHECK_EQ(parsed.snapshot.temp_notes[0].title, std::string("First.md"));

    // Cross-kind duplicate opened.2 skipped; opened.8 preserved.
    REQUIRE(parsed.snapshot.opened_notes.size() == 1);
    CHECK_EQ(parsed.snapshot.opened_notes[0].id, NoteId{8});
    CHECK_EQ(parsed.snapshot.opened_notes[0].display_path, std::string("C:\\Docs\\Valid.md"));

    // Popouts: 2 deduplicated with fallback bounds, 777 dropped as orphan, 8 preserved.
    REQUIRE(parsed.snapshot.popouts.size() == 2);
    CHECK_EQ(parsed.snapshot.popouts[0].note_id, NoteId{2});
    CHECK_EQ(parsed.snapshot.popouts[0].layer, LayerMode::AlwaysOnTop);
    CHECK((parsed.snapshot.popouts[0].bounds == WindowBounds{160, 160, 520, 480}));
    CHECK(parsed.snapshot.popouts[0].chapters_collapsed);
    CHECK_EQ(parsed.snapshot.popouts[1].note_id, NoteId{8});
    CHECK_EQ(parsed.snapshot.popouts[1].layer, LayerMode::DesktopPinned);
    CHECK((parsed.snapshot.popouts[1].bounds == WindowBounds{50, 60, 400, 350}));

    // next_note_id was invalid so it clamped strictly above max loaded ID (8) -> 9.
    CHECK_EQ(parsed.snapshot.next_note_id, NoteId{9});
}

TEST(SessionPersistence, TempNotePathsAndAtomicHelpers) {
    CHECK_EQ(temp_note_rel_path(kInvalidNoteId), std::string(""));
    CHECK_EQ(temp_note_rel_path(1), std::string("temp/1.md"));
    CHECK_EQ(temp_note_rel_path(999), std::string("temp/999.md"));

    MemoryFs fs;
    SessionIO io = fs.make_io();

    NoteRecord bom_crlf;
    bom_crlf.id = 4;
    bom_crlf.kind = NoteKind::Temporary;
    bom_crlf.title = "Illegal:Name*?.md";
    bom_crlf.body = "# Header\r\nLine 2\r\n";
    bom_crlf.has_utf8_bom = true;
    const SessionSaveResult r_bom = save_temp_note(io, bom_crlf);
    CHECK(r_bom.ok);
    CHECK_EQ(r_bom.code, SessionSaveError::None);
    CHECK(r_bom.error.empty());
    CHECK_EQ(fs.files["temp/4.md"], std::string("\xEF\xBB\xBF# Header\r\nLine 2\r\n"));

    NoteRecord lf_note;
    lf_note.id = 5;
    lf_note.kind = NoteKind::Temporary;
    lf_note.body = "a\nb\n";
    lf_note.has_utf8_bom = false;
    const SessionSaveResult r_lf = save_temp_note(io, lf_note);
    CHECK(r_lf.ok);
    CHECK_EQ(r_lf.code, SessionSaveError::None);
    CHECK_EQ(fs.files["temp/5.md"], std::string("a\nb\n"));

    // Validation rejections must not write anything and must report exact SessionSaveError codes.
    const std::size_t writes_before = fs.write_log.size();
    SessionIO empty_io;
    const SessionSaveResult r_missing_cb = save_temp_note(empty_io, bom_crlf);
    CHECK(!r_missing_cb.ok);
    CHECK_EQ(r_missing_cb.code, SessionSaveError::MissingCallback);
    CHECK(!r_missing_cb.error.empty());

    NoteRecord opened_note = bom_crlf;
    opened_note.kind = NoteKind::Opened;
    const SessionSaveResult r_opened = save_temp_note(io, opened_note);
    CHECK(!r_opened.ok);
    CHECK_EQ(r_opened.code, SessionSaveError::InvalidArgument);
    CHECK(!r_opened.error.empty());

    NoteRecord zero_id = bom_crlf;
    zero_id.id = kInvalidNoteId;
    const SessionSaveResult r_zero = save_temp_note(io, zero_id);
    CHECK(!r_zero.ok);
    CHECK_EQ(r_zero.code, SessionSaveError::InvalidArgument);
    CHECK(!r_zero.error.empty());

    NoteRecord bad_utf8 = bom_crlf;
    bad_utf8.body = "bad\x80";
    const SessionSaveResult r_bad_utf8 = save_temp_note(io, bad_utf8);
    CHECK(!r_bad_utf8.ok);
    CHECK_EQ(r_bad_utf8.code, SessionSaveError::InvalidUtf8);
    CHECK(!r_bad_utf8.error.empty());
    CHECK_EQ(fs.write_log.size(), writes_before);

    // Delete helper validation and execution.
    const SessionSaveResult d_missing_cb = delete_temp_note_file(empty_io, 4);
    CHECK(!d_missing_cb.ok);
    CHECK_EQ(d_missing_cb.code, SessionSaveError::MissingCallback);
    CHECK(!d_missing_cb.error.empty());

    const SessionSaveResult d_invalid_id = delete_temp_note_file(io, kInvalidNoteId);
    CHECK(!d_invalid_id.ok);
    CHECK_EQ(d_invalid_id.code, SessionSaveError::InvalidArgument);
    CHECK(!d_invalid_id.error.empty());

    const SessionSaveResult d_ok = delete_temp_note_file(io, 4);
    CHECK(d_ok.ok);
    CHECK_EQ(d_ok.code, SessionSaveError::None);
    CHECK(fs.files.find("temp/4.md") == fs.files.end());

    const SessionSaveResult d_missing_file = delete_temp_note_file(io, 4);
    CHECK(!d_missing_file.ok);
    CHECK_EQ(d_missing_file.code, SessionSaveError::IoFailed);
    CHECK(!d_missing_file.error.empty());
}

TEST(SessionPersistence, SaveSessionWritesTempBeforeManifestAndFaultInjectionAtomicity) {
    MemoryFs fs;
    const std::string prior_manifest = "format_version=1\nnext_note_id=2\n";
    fs.files[std::string(kSessionManifestRelPath)] = prior_manifest;

    SessionSnapshot snap;
    snap.next_note_id = 10;
    NoteRecord n1;
    n1.id = 1;
    n1.kind = NoteKind::Temporary;
    n1.title = "One.md";
    n1.body = "one\r\n";
    NoteRecord n2;
    n2.id = 5;
    n2.kind = NoteKind::Temporary;
    n2.title = "Five.md";
    n2.body = "five\n";
    snap.temp_notes = {n1, n2};

    // Fault injection: second temp note fails -> session.ini MUST remain untouched.
    fs.fail_write_path = "temp/5.md";
    SessionIO io = fs.make_io();
    const SessionSaveResult failed = save_session(io, snap);
    CHECK(!failed.ok);
    CHECK(!failed.error.empty());
    CHECK_EQ(fs.files[std::string(kSessionManifestRelPath)], prior_manifest);

    // Clear fault: temp notes must be written strictly before session.ini.
    fs.fail_write_path.clear();
    fs.write_log.clear();
    const SessionSaveResult ok = save_session(io, snap);
    CHECK(ok.ok);
    CHECK(ok.error.empty());
    REQUIRE(fs.write_log.size() == 3);
    CHECK_EQ(fs.write_log[0], std::string("temp/1.md"));
    CHECK_EQ(fs.write_log[1], std::string("temp/5.md"));
    CHECK_EQ(fs.write_log[2], std::string("session.ini"));

    // Upfront validation rejections perform zero writes.
    fs.write_log.clear();
    SessionIO no_write;
    CHECK(!save_session(no_write, snap).ok);

    SessionSnapshot bad_ver = snap;
    bad_ver.format_version = 2;
    CHECK(!save_session(io, bad_ver).ok);

    SessionSnapshot bad_title = snap;
    bad_title.temp_notes[0].title = "bad\xFF";
    CHECK(!save_session(io, bad_title).ok);

    SessionSnapshot bad_body = snap;
    bad_body.temp_notes[1].body = "bad\xFE";
    CHECK(!save_session(io, bad_body).ok);

    SessionSnapshot bad_opened = snap;
    bad_opened.opened_notes.push_back(OpenedNoteEntry{9, "C:\\bad\xFF.md"});
    CHECK(!save_session(io, bad_opened).ok);

    CHECK(fs.write_log.empty());
}

TEST(SessionPersistence, LoadSessionStatusCodesForMissingCorruptAndFutureManifests) {
    SessionIO empty_io;
    CHECK_EQ(load_session(empty_io).status, SessionLoadStatus::IoError);

    MemoryFs fs;
    SessionIO io = fs.make_io();
    CHECK_EQ(load_session(io).status, SessionLoadStatus::NotFound);

    fs.files["session.ini"] = "format_version=1\nbad\xFF";
    CHECK_EQ(load_session(io).status, SessionLoadStatus::Corrupt);

    fs.files["session.ini"] = "next_note_id=5\n";
    CHECK_EQ(load_session(io).status, SessionLoadStatus::Corrupt);

    fs.files["session.ini"] = "format_version=2\nnext_note_id=5\n";
    CHECK_EQ(load_session(io).status, SessionLoadStatus::UnsupportedVersion);
}

TEST(SessionPersistence, FullSaveLoadRoundTripPreservesOrderBomAndLineEndings) {
    MemoryFs fs;
    SessionIO io = fs.make_io();

    SessionSnapshot snap;
    snap.format_version = 1;
    snap.next_note_id = 25;
    snap.active_note_id = 11;
    snap.main_window.visible = false;
    snap.main_window.layer = LayerMode::AlwaysOnTop;
    snap.main_window.bounds = WindowBounds{-800, 100, 1024, 700};
    snap.main_window.chapters_collapsed = true;

    NoteRecord crlf_bom;
    crlf_bom.id = 11;
    crlf_bom.kind = NoteKind::Temporary;
    crlf_bom.title = "BOM CRLF.md";
    crlf_bom.body = "# One\r\n- [ ] Task\r\n";
    crlf_bom.has_utf8_bom = true;
    crlf_bom.line_ending = LineEnding::Crlf;

    NoteRecord lf_plain;
    lf_plain.id = 3;
    lf_plain.kind = NoteKind::Temporary;
    lf_plain.title = "LF Only.md";
    lf_plain.body = "line1\nline2\n";
    lf_plain.has_utf8_bom = false;
    lf_plain.line_ending = LineEnding::Lf;

    NoteRecord mixed_note;
    mixed_note.id = 19;
    mixed_note.kind = NoteKind::Temporary;
    mixed_note.title = "Mixed.md";
    mixed_note.body = "win\r\nunix\nend";
    mixed_note.has_utf8_bom = false;
    mixed_note.line_ending = LineEnding::Mixed;

    NoteRecord empty_note;
    empty_note.id = 2;
    empty_note.kind = NoteKind::Temporary;
    empty_note.title = "Empty.md";
    empty_note.body = "";
    empty_note.has_utf8_bom = false;
    empty_note.line_ending = LineEnding::Crlf;

    snap.temp_notes = {crlf_bom, lf_plain, mixed_note, empty_note};
    snap.opened_notes = {
        OpenedNoteEntry{20, "D:\\Work\\Spec.md"},
        OpenedNoteEntry{6, "D:\\Work\\readme.txt"},
    };
    snap.popouts = {
        PopOutWindowState{19, LayerMode::DesktopPinned, WindowBounds{10, 20, 400, 300}, true},
        PopOutWindowState{20, LayerMode::Normal, WindowBounds{420, 20, 500, 450}, false},
    };

    const SessionSaveResult saved = save_session(io, snap);
    REQUIRE(saved.ok);

    const SessionLoadResult loaded = load_session(io);
    CHECK_EQ(loaded.status, SessionLoadStatus::Ok);
    CHECK(loaded.warnings.empty());
    CHECK_EQ(loaded.snapshot.format_version, std::uint32_t{1});
    CHECK_EQ(loaded.snapshot.next_note_id, NoteId{25});
    CHECK_EQ(loaded.snapshot.active_note_id, NoteId{11});
    CHECK(loaded.snapshot.main_window == snap.main_window);

    REQUIRE(loaded.snapshot.temp_notes.size() == 4);
    for (std::size_t i = 0; i < snap.temp_notes.size(); ++i) {
        CHECK_EQ(loaded.snapshot.temp_notes[i].id, snap.temp_notes[i].id);
        CHECK_EQ(loaded.snapshot.temp_notes[i].kind, NoteKind::Temporary);
        CHECK_EQ(loaded.snapshot.temp_notes[i].title, snap.temp_notes[i].title);
        CHECK_EQ(loaded.snapshot.temp_notes[i].body, snap.temp_notes[i].body);
        CHECK_EQ(loaded.snapshot.temp_notes[i].has_utf8_bom, snap.temp_notes[i].has_utf8_bom);
        CHECK_EQ(loaded.snapshot.temp_notes[i].line_ending, snap.temp_notes[i].line_ending);
    }

    REQUIRE(loaded.snapshot.opened_notes.size() == 2);
    CHECK_EQ(loaded.snapshot.opened_notes[0].id, NoteId{20});
    CHECK_EQ(loaded.snapshot.opened_notes[0].display_path, std::string("D:\\Work\\Spec.md"));
    CHECK_EQ(loaded.snapshot.opened_notes[1].id, NoteId{6});
    CHECK_EQ(loaded.snapshot.opened_notes[1].display_path, std::string("D:\\Work\\readme.txt"));

    REQUIRE(loaded.snapshot.popouts.size() == 2);
    CHECK(loaded.snapshot.popouts[0] == snap.popouts[0]);
    CHECK(loaded.snapshot.popouts[1] == snap.popouts[1]);
}

TEST(SessionPersistence, LoadSessionSkipsMissingOrCorruptTempFilesAndDeduplicatesOpened) {
    MemoryFs fs;
    fs.files["session.ini"] =
        "format_version=1\n"
        "next_note_id=10\n"
        "active_note_id=2\n"
        "temp.order=1,2,3\n"
        "temp.1.title=Good.md\n"
        "temp.2.title=MissingFile.md\n"
        "temp.3.title=InvalidUtf8File.md\n"
        "opened.order=4,5,6\n"
        "opened.4.path=C:\\\\Docs\\\\Todo.MD\n"
        "opened.5.path=c:/docs/./todo.md\n"
        "opened.6.path=   \t  \n"
        "popout.order=1,2,5\n"
        "popout.1.layer=normal\n"
        "popout.2.layer=desktop_pinned\n"
        "popout.5.layer=always_on_top\n";
    fs.files["temp/1.md"] = "valid content\n";
    // temp/2.md intentionally missing
    fs.files["temp/3.md"] = "corrupt\xFF" "bytes";

    SessionIO io = fs.make_io();
    const SessionLoadResult loaded = load_session(io);
    CHECK_EQ(loaded.status, SessionLoadStatus::Ok);
    CHECK(!loaded.warnings.empty());

    // Only temp note 1 survives; 2 (missing) and 3 (invalid UTF-8) are skipped cleanly.
    REQUIRE(loaded.snapshot.temp_notes.size() == 1);
    CHECK_EQ(loaded.snapshot.temp_notes[0].id, NoteId{1});
    CHECK_EQ(loaded.snapshot.temp_notes[0].body, std::string("valid content\n"));
    CHECK_EQ(loaded.snapshot.temp_notes[0].line_ending, LineEnding::Lf);

    // Opened notes: 4 preserved (first occurrence), 5 deduplicated, 6 blank dropped.
    REQUIRE(loaded.snapshot.opened_notes.size() == 1);
    CHECK_EQ(loaded.snapshot.opened_notes[0].id, NoteId{4});
    CHECK_EQ(loaded.snapshot.opened_notes[0].display_path, std::string("C:\\Docs\\Todo.MD"));

    // Popouts for skipped temp 2 and deduplicated opened 5 are pruned; popout 1 remains.
    REQUIRE(loaded.snapshot.popouts.size() == 1);
    CHECK_EQ(loaded.snapshot.popouts[0].note_id, NoteId{1});

    // active_note_id pointed to skipped temp 2 -> cleared cleanly.
    CHECK_EQ(loaded.snapshot.active_note_id, kInvalidNoteId);
}

TEST(SessionPersistence, NextNoteIdClampingAndUint64MaxSaturation) {
    // Low next_note_id clamped strictly above max loaded ID.
    {
        MemoryFs fs;
        fs.files["session.ini"] =
            "format_version=1\n"
            "next_note_id=3\n"
            "temp.12.title=Twelve.md\n";
        fs.files["temp/12.md"] = "hello";
        const SessionLoadResult loaded = load_session(fs.make_io());
        CHECK_EQ(loaded.status, SessionLoadStatus::Ok);
        CHECK_EQ(loaded.snapshot.next_note_id, NoteId{13});
    }

    // Equal next_note_id clamped strictly above max loaded ID.
    {
        const ManifestParseResult parsed = parse_manifest(
            "format_version=1\n"
            "next_note_id=12\n"
            "opened.12.path=C:\\\\a.md\n");
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK_EQ(parsed.snapshot.next_note_id, NoteId{13});
    }

    // UINT64_MAX saturates cleanly without wrapping to 0.
    {
        const NoteId max_id = std::numeric_limits<NoteId>::max();
        const std::string max_str = std::to_string(max_id);
        MemoryFs fs;
        fs.files["session.ini"] =
            "format_version=1\n"
            "next_note_id=1\n"
            "temp." + max_str + ".title=Max.md\n";
        fs.files["temp/" + max_str + ".md"] = "at limit";

        const SessionLoadResult loaded = load_session(fs.make_io());
        CHECK_EQ(loaded.status, SessionLoadStatus::Ok);
        CHECK_EQ(loaded.snapshot.next_note_id, max_id);
        CHECK(loaded.snapshot.next_note_id != kInvalidNoteId);
    }
}
