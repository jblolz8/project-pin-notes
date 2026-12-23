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

}  // namespace

TEST(SessionPersistence, ManifestHeaderVersionFramingAndOverflowBounds) {
    struct HeaderCase {
        std::string input;
        ManifestStatus expected;
    };

    const std::vector<HeaderCase> cases = {
        {"", ManifestStatus::InvalidManifest},
        {"\xEF\xBB\xBF", ManifestStatus::InvalidManifest},
        {"\xEF\xBB\xBF\xEF\xBB\xBF" "format_version=1\n", ManifestStatus::InvalidManifest},
        {"\xEF\xBB\xBF" "format_version=1\n\xE2\x82", ManifestStatus::InvalidUtf8},
        {"format_version=4294967296\n", ManifestStatus::InvalidManifest},
        {"format_version=4294967297\n", ManifestStatus::InvalidManifest},
        {"format_version=4294967295\n", ManifestStatus::UnsupportedVersion},
        {"format_version=+1\n", ManifestStatus::InvalidManifest},
        {"format_version=-1\n", ManifestStatus::InvalidManifest},
        {"format_version=1 \n", ManifestStatus::InvalidManifest},
        {"format_version= 1\n", ManifestStatus::InvalidManifest},
        {std::string("format_version=1\0extra\n", 23), ManifestStatus::InvalidManifest},
        {"format_version=2\nformat_version=1\n", ManifestStatus::InvalidManifest},
        {"format_version=1\r\r\n", ManifestStatus::InvalidManifest},
        {"format_version=1\rnext_note_id=5", ManifestStatus::InvalidManifest},
        {"format_version=1", ManifestStatus::Ok},
    };

    for (const auto& row : cases) {
        CHECK_EQ(parse_manifest(row.input).status, row.expected);
    }

    const ManifestParseResult res = parse_manifest("format_version=1");
    CHECK_EQ(res.status, ManifestStatus::Ok);
    CHECK(res.warnings.empty());
    CHECK_EQ(res.snapshot.format_version, std::uint32_t{1});
    CHECK_EQ(res.snapshot.next_note_id, NoteId{1});
    CHECK_EQ(res.snapshot.active_note_id, kInvalidNoteId);
}

TEST(SessionPersistence, ManifestNumericIdBoundsAndKeyEdgeCases) {
    // Part A: main.bounds exact integer limits vs invalid shapes/overflows.
    struct ValidBoundsCase {
        const char* raw;
        WindowBounds expected;
    };

    const ValidBoundsCase valid_bounds_cases[] = {
        {"-2147483648,-2147483648,1,1",
         WindowBounds{std::numeric_limits<int>::min(), std::numeric_limits<int>::min(), 1, 1}},
        {"2147483647,2147483647,2147483647,2147483647",
         WindowBounds{std::numeric_limits<int>::max(), std::numeric_limits<int>::max(),
                      std::numeric_limits<int>::max(), std::numeric_limits<int>::max()}},
    };

    for (const auto& row : valid_bounds_cases) {
        const std::string manifest = std::string("format_version=1\nmain.bounds=") + row.raw + "\n";
        const ManifestParseResult parsed = parse_manifest(manifest);
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK(parsed.warnings.empty());
        CHECK((parsed.snapshot.main_window.bounds == row.expected));
    }

    const char* const invalid_bounds_cases[] = {
        "10,20,300,0",
        "10,20,300,-1",
        "2147483648,0,100,100",
        "-2147483649,0,100,100",
        "0,0,2147483648,100",
        "10,20,300",
        "10,20,300,400,500",
        "10,20,300,400,",
        " 10,20,300,400",
    };

    const WindowBounds default_bounds{100, 100, 960, 640};
    for (const char* raw : invalid_bounds_cases) {
        const std::string manifest = std::string("format_version=1\nmain.bounds=") + raw + "\n";
        const ManifestParseResult parsed = parse_manifest(manifest);
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK(!parsed.warnings.empty());
        CHECK((parsed.snapshot.main_window.bounds == default_bounds));
    }

    // Part B: NoteId overflow, negative wrap, malformed key shapes, leading-zero alias.
    const std::string key_manifest =
        "format_version=1\n"
        "next_note_id=18446744073709551616\n"
        "active_note_id=-1\n"
        "=value_without_key\n"
        "temp..title=NoId.md\n"
        "temp.-1.title=Neg.md\n"
        "temp.+1.title=Plus.md\n"
        "temp.18446744073709551616.title=WrapZero.md\n"
        "temp.18446744073709551617.title=WrapOne.md\n"
        "temp.1.title.extra=BadKey.md\n"
        "temp.1.=EmptyField.md\n"
        "temp.01.title=First.md\n"
        "temp.1.title=Second.md\n";

    const ManifestParseResult res = parse_manifest(key_manifest);
    CHECK_EQ(res.status, ManifestStatus::Ok);
    CHECK(!res.warnings.empty());
    REQUIRE(res.snapshot.temp_notes.size() == std::size_t{1});
    CHECK_EQ(res.snapshot.temp_notes[0].id, NoteId{1});
    CHECK_EQ(res.snapshot.temp_notes[0].title, std::string("First.md"));
    CHECK_EQ(res.snapshot.active_note_id, kInvalidNoteId);
    CHECK_EQ(res.snapshot.next_note_id, NoteId{2});

    const ManifestParseResult active_overflow =
        parse_manifest("format_version=1\nactive_note_id=18446744073709551616\n");
    CHECK_EQ(active_overflow.status, ManifestStatus::Ok);
    CHECK(!active_overflow.warnings.empty());
    CHECK_EQ(active_overflow.snapshot.active_note_id, kInvalidNoteId);
}

TEST(SessionPersistence, ManifestEscapeAndAdversarialStringPayloads) {
    // Part A: Lossless serialize_manifest -> parse_manifest round-trip.
    const std::vector<std::string> titles = {
        "",
        "\\n\\r\\t\\=\\\\",
        "\\",
        "\\\\",
        "%s%n%x 100% Normal <script>{{tpl}}</script> \"q\" 'a'",
        std::string("nul\0mid", 7),
        "a=b=c",
    };

    SessionSnapshot snap;
    snap.format_version = kSessionFormatVersion;
    for (std::size_t i = 0; i < titles.size(); ++i) {
        NoteRecord rec;
        rec.id = static_cast<NoteId>(i + 1);
        rec.kind = NoteKind::Temporary;
        rec.title = titles[i];
        snap.temp_notes.push_back(rec);
    }

    const std::string encoded = serialize_manifest(snap);
    const ManifestParseResult parsed = parse_manifest(encoded);
    CHECK_EQ(parsed.status, ManifestStatus::Ok);
    CHECK(parsed.warnings.empty());
    REQUIRE(parsed.snapshot.temp_notes.size() == titles.size());
    for (std::size_t i = 0; i < titles.size(); ++i) {
        CHECK_EQ(parsed.snapshot.temp_notes[i].id, static_cast<NoteId>(i + 1));
        CHECK_EQ(parsed.snapshot.temp_notes[i].title, titles[i]);
    }
    CHECK_EQ(parsed.snapshot.temp_notes[5].title.size(), std::size_t{7});

    // Part B: Hand-crafted raw manifest escape boundaries.
    const std::string raw_escapes =
        "format_version=1\n"
        "temp.1.title=even\\\\\\\\\n"
        "temp.2.title=odd\\\\\\\n"
        "temp.3.title=lit\\\\q\n"
        "temp.4.title=hex\\x41\n"
        "temp.5.title=unescaped=eq=val\n"
        "temp.6.title=bad\\q\n"
        "temp.6.title=recovered.md\n"
        "temp.7.title=\n";

    const ManifestParseResult escape_res = parse_manifest(raw_escapes);
    CHECK_EQ(escape_res.status, ManifestStatus::Ok);
    CHECK(!escape_res.warnings.empty());

    struct ExpectedTemp {
        NoteId id;
        std::string title;
    };
    const std::vector<ExpectedTemp> expected_temps = {
        {NoteId{1}, std::string("even\\\\")},
        {NoteId{3}, std::string("lit\\q")},
        {NoteId{5}, std::string("unescaped=eq=val")},
        {NoteId{6}, std::string("recovered.md")},
        {NoteId{7}, std::string("")},
    };
    REQUIRE(escape_res.snapshot.temp_notes.size() == expected_temps.size());
    for (std::size_t i = 0; i < expected_temps.size(); ++i) {
        CHECK_EQ(escape_res.snapshot.temp_notes[i].id, expected_temps[i].id);
        CHECK_EQ(escape_res.snapshot.temp_notes[i].title, expected_temps[i].title);
    }

    // Part C: opened.<id>.path degenerate canonical, Unicode-blank, UNC dedup & pop-out pruning.
    const std::string raw_paths =
        "format_version=1\n"
        "opened.order=1,2,3,4,5\n"
        "opened.1.path=.\n"
        "opened.2.path=.\\\\sub\\\\..\n"
        "opened.3.path=\xC2\xA0\xE3\x80\x80\n"
        "opened.4.path=\\\\\\\\Srv\\\\Share\\\\a\\\\..\\\\note.md\n"
        "opened.5.path=//srv/share/NOTE.MD\n"
        "popout.order=1,5\n"
        "popout.1.layer=always_on_top\n"
        "popout.5.layer=desktop_pinned\n";

    const ManifestParseResult path_res = parse_manifest(raw_paths);
    CHECK_EQ(path_res.status, ManifestStatus::Ok);
    CHECK(!path_res.warnings.empty());
    REQUIRE(path_res.snapshot.opened_notes.size() == std::size_t{1});
    CHECK_EQ(path_res.snapshot.opened_notes[0].id, NoteId{4});
    CHECK_EQ(path_res.snapshot.opened_notes[0].display_path,
             std::string("\\\\Srv\\Share\\a\\..\\note.md"));
    CHECK(path_res.snapshot.popouts.empty());
}

TEST(SessionPersistence, LoadSession_ExtremeTempFilePayloadsAndUtf8Rejections) {
    MemoryFs fs;
    fs.files["session.ini"] =
        "format_version=1\n"
        "next_note_id=1\n"
        "temp.order=1,2,3,4,5,6,10\n"
        "temp.1.title=BomOnly.md\n"
        "temp.2.title=BareCr.md\n"
        "temp.3.title=EmbeddedNul.md\n"
        "temp.4.title=BomBadUtf8.md\n"
        "temp.5.title=TruncUtf8.md\n"
        "temp.6.title=Surrogate.md\n"
        "temp.10.title=MissingHigh.md\n";
    fs.files["temp/1.md"] = "\xEF\xBB\xBF";
    fs.files["temp/2.md"] = "a\rb";
    fs.files["temp/3.md"] = std::string("a\0b\n", 4);
    fs.files["temp/4.md"] = "\xEF\xBB\xBF\xFF";
    fs.files["temp/5.md"] = "\xE2\x82";
    fs.files["temp/6.md"] = "\xED\xA0\x80";
    // temp/10.md intentionally absent.

    const SessionLoadResult loaded = load_session(fs.make_io());
    CHECK_EQ(loaded.status, SessionLoadStatus::Ok);
    CHECK(loaded.warnings.size() >= std::size_t{4});
    REQUIRE(loaded.snapshot.temp_notes.size() == std::size_t{3});

    CHECK_EQ(loaded.snapshot.temp_notes[0].id, NoteId{1});
    CHECK(loaded.snapshot.temp_notes[0].has_utf8_bom);
    CHECK_EQ(loaded.snapshot.temp_notes[0].body, std::string(""));
    CHECK_EQ(loaded.snapshot.temp_notes[0].line_ending, LineEnding::Crlf);

    CHECK_EQ(loaded.snapshot.temp_notes[1].id, NoteId{2});
    CHECK(!loaded.snapshot.temp_notes[1].has_utf8_bom);
    CHECK_EQ(loaded.snapshot.temp_notes[1].body, std::string("a\rb"));
    CHECK_EQ(loaded.snapshot.temp_notes[1].line_ending, LineEnding::Mixed);

    CHECK_EQ(loaded.snapshot.temp_notes[2].id, NoteId{3});
    CHECK(!loaded.snapshot.temp_notes[2].has_utf8_bom);
    CHECK_EQ(loaded.snapshot.temp_notes[2].body.size(), std::size_t{4});
    CHECK_EQ(loaded.snapshot.temp_notes[2].body, std::string("a\0b\n", 4));
    CHECK_EQ(loaded.snapshot.temp_notes[2].line_ending, LineEnding::Lf);

    CHECK_EQ(loaded.snapshot.next_note_id, NoteId{11});
}

TEST(SessionPersistence, OutOfOrderAndPartialManifest_RepairsCascadesThenReSavesClean) {
    MemoryFs fs;
    fs.files["session.ini"] =
        "format_version=1\n"
        "next_note_id=1\n"
        "active_note_id=2\n"
        "temp.order=15,99\n"
        "temp.8.title=Recovered.md\n"
        "temp.15.title=MissingHighId.md\n"
        "temp.12.title=CorruptEscape\\q\n"
        "opened.order=5,2\n"
        "opened.2.path=C:\\\\Docs\\\\Shared.MD\n"
        "opened.5.path=c:/docs/./shared.md\n"
        "opened.12.path=C:\\\\Docs\\\\FreedId.md\n"
        "popout.order=\n"
        "popout.12.bounds=10,20,400,300\n"
        "popout.5.layer=desktop_pinned\n"
        "popout.2.layer=always_on_top\n"
        "popout.15.layer=always_on_top\n"
        "popout.12.layer=always_on_top\n"
        "popout.8.chapters_collapsed=true\n";
    fs.files["temp/8.md"] = "ok\n";
    // temp/15.md intentionally absent.

    SessionIO io = fs.make_io();

    // Step 1: Load and verify cascading repairs.
    const SessionLoadResult loaded_1 = load_session(io);
    CHECK_EQ(loaded_1.status, SessionLoadStatus::Ok);
    CHECK(!loaded_1.warnings.empty());

    REQUIRE(loaded_1.snapshot.temp_notes.size() == std::size_t{1});
    CHECK_EQ(loaded_1.snapshot.temp_notes[0].id, NoteId{8});
    CHECK_EQ(loaded_1.snapshot.temp_notes[0].body, std::string("ok\n"));

    REQUIRE(loaded_1.snapshot.opened_notes.size() == std::size_t{2});
    CHECK_EQ(loaded_1.snapshot.opened_notes[0].id, NoteId{5});
    CHECK_EQ(loaded_1.snapshot.opened_notes[0].display_path, std::string("c:/docs/./shared.md"));
    CHECK_EQ(loaded_1.snapshot.opened_notes[1].id, NoteId{12});
    CHECK_EQ(loaded_1.snapshot.opened_notes[1].display_path, std::string("C:\\Docs\\FreedId.md"));

    REQUIRE(loaded_1.snapshot.popouts.size() == std::size_t{3});
    CHECK_EQ(loaded_1.snapshot.popouts[0].note_id, NoteId{12});
    CHECK_EQ(loaded_1.snapshot.popouts[0].layer, LayerMode::AlwaysOnTop);
    CHECK((loaded_1.snapshot.popouts[0].bounds == WindowBounds{10, 20, 400, 300}));
    CHECK_EQ(loaded_1.snapshot.popouts[1].note_id, NoteId{5});
    CHECK_EQ(loaded_1.snapshot.popouts[1].layer, LayerMode::DesktopPinned);
    CHECK_EQ(loaded_1.snapshot.popouts[2].note_id, NoteId{8});
    CHECK(loaded_1.snapshot.popouts[2].chapters_collapsed);

    CHECK_EQ(loaded_1.snapshot.active_note_id, kInvalidNoteId);
    CHECK_EQ(loaded_1.snapshot.next_note_id, NoteId{16});

    // Step 2: Re-save repaired snapshot and capture canonical manifest.
    const SessionSaveResult saved = save_session(io, loaded_1.snapshot);
    REQUIRE(saved.ok);
    const std::string repaired_manifest = fs.files[std::string(kSessionManifestRelPath)];

    // Step 3: Reload repaired session and confirm zero warnings and stability.
    const SessionLoadResult loaded_2 = load_session(io);
    CHECK_EQ(loaded_2.status, SessionLoadStatus::Ok);
    CHECK(loaded_2.warnings.empty());
    CHECK_EQ(loaded_2.snapshot.active_note_id, kInvalidNoteId);
    CHECK_EQ(loaded_2.snapshot.next_note_id, NoteId{16});

    REQUIRE(loaded_2.snapshot.temp_notes.size() == std::size_t{1});
    CHECK_EQ(loaded_2.snapshot.temp_notes[0].id, NoteId{8});
    CHECK_EQ(loaded_2.snapshot.temp_notes[0].title, loaded_1.snapshot.temp_notes[0].title);
    CHECK_EQ(loaded_2.snapshot.temp_notes[0].body, loaded_1.snapshot.temp_notes[0].body);

    REQUIRE(loaded_2.snapshot.opened_notes.size() == std::size_t{2});
    CHECK_EQ(loaded_2.snapshot.opened_notes[0].id, NoteId{5});
    CHECK_EQ(loaded_2.snapshot.opened_notes[0].display_path,
             loaded_1.snapshot.opened_notes[0].display_path);
    CHECK_EQ(loaded_2.snapshot.opened_notes[1].id, NoteId{12});
    CHECK_EQ(loaded_2.snapshot.opened_notes[1].display_path,
             loaded_1.snapshot.opened_notes[1].display_path);

    REQUIRE(loaded_2.snapshot.popouts.size() == std::size_t{3});
    CHECK((loaded_2.snapshot.popouts[0] == loaded_1.snapshot.popouts[0]));
    CHECK((loaded_2.snapshot.popouts[1] == loaded_1.snapshot.popouts[1]));
    CHECK((loaded_2.snapshot.popouts[2] == loaded_1.snapshot.popouts[2]));

    CHECK_EQ(serialize_manifest(loaded_2.snapshot), repaired_manifest);
}

TEST(SessionPersistence, ParseAndLoad_FatalManifestWarningsAndEmptyCanonicalPathAccuracy) {
    // Part A: Fatal parse_manifest exits emit non-empty accurate warnings and propagate via load_session.
    {
        const ManifestParseResult bad_utf8 = parse_manifest("format_version=1\n\xFF");
        CHECK_EQ(bad_utf8.status, ManifestStatus::InvalidUtf8);
        REQUIRE(!bad_utf8.warnings.empty());
        CHECK(bad_utf8.warnings[0].find("UTF-8") != std::string::npos);

        const ManifestParseResult missing_ver = parse_manifest("next_note_id=5\n");
        CHECK_EQ(missing_ver.status, ManifestStatus::InvalidManifest);
        REQUIRE(!missing_ver.warnings.empty());
        CHECK(missing_ver.warnings[0].find("missing") != std::string::npos);

        const ManifestParseResult zero_ver = parse_manifest("format_version=0\n");
        CHECK_EQ(zero_ver.status, ManifestStatus::InvalidManifest);
        REQUIRE(!zero_ver.warnings.empty());
        CHECK(zero_ver.warnings[0].find("invalid") != std::string::npos);

        const ManifestParseResult dup_ver =
            parse_manifest("format_version=1\nformat_version=1\n");
        CHECK_EQ(dup_ver.status, ManifestStatus::InvalidManifest);
        REQUIRE(!dup_ver.warnings.empty());
        CHECK(dup_ver.warnings[0].find("duplicate") != std::string::npos);

        const ManifestParseResult future_ver = parse_manifest("format_version=2\n");
        CHECK_EQ(future_ver.status, ManifestStatus::UnsupportedVersion);
        REQUIRE(!future_ver.warnings.empty());
        CHECK(future_ver.warnings[0].find("2") != std::string::npos);

        MemoryFs fs;
        fs.files[std::string(kSessionManifestRelPath)] = "format_version=7\n";
        const SessionLoadResult load_future = load_session(fs.make_io());
        CHECK_EQ(load_future.status, SessionLoadStatus::UnsupportedVersion);
        REQUIRE(!load_future.warnings.empty());
        CHECK(load_future.warnings[0].find("7") != std::string::npos);

        fs.files[std::string(kSessionManifestRelPath)] = "format_version=bad\n";
        const SessionLoadResult load_corrupt = load_session(fs.make_io());
        CHECK_EQ(load_corrupt.status, SessionLoadStatus::Corrupt);
        REQUIRE(!load_corrupt.warnings.empty());
    }

    // Part B: Degenerate path resolving to empty canonical key emits empty-canonical warning (not Duplicate).
    {
        const ManifestParseResult parsed = parse_manifest(
            "format_version=1\n"
            "opened.1.path=.\\\\sub\\\\..\n");
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK(parsed.snapshot.opened_notes.empty());
        REQUIRE(parsed.warnings.size() == std::size_t{1});
        CHECK(parsed.warnings[0].find("empty canonical path") != std::string::npos);
        CHECK(parsed.warnings[0].find("Duplicate") == std::string::npos);
    }
}

TEST(SessionPersistence, ParseManifest_MalformedSubkeysAndInvalidPopOutScalarFallback) {
    const std::string manifest =
        "format_version=1\n"
        "temp.1.title=Ok.md\n"
        "temp.1.path=wrong.md\n"
        "opened.1.title=wrong.md\n"
        "popout.1.layer=floating\n"
        "popout.1.chapters_collapsed=yes\n"
        "popout.1=no_field\n"
        "popout.0.layer=normal\n"
        "popout.1.bogus=true\n";

    const ManifestParseResult parsed = parse_manifest(manifest);
    CHECK_EQ(parsed.status, ManifestStatus::Ok);
    CHECK_EQ(parsed.warnings.size(), std::size_t{7});

    REQUIRE(parsed.snapshot.temp_notes.size() == std::size_t{1});
    CHECK_EQ(parsed.snapshot.temp_notes[0].id, NoteId{1});
    CHECK_EQ(parsed.snapshot.temp_notes[0].title, std::string("Ok.md"));
    CHECK(parsed.snapshot.opened_notes.empty());

    REQUIRE(parsed.snapshot.popouts.size() == std::size_t{1});
    CHECK_EQ(parsed.snapshot.popouts[0].note_id, NoteId{1});
    CHECK_EQ(parsed.snapshot.popouts[0].layer, LayerMode::Normal);
    CHECK((parsed.snapshot.popouts[0].bounds == WindowBounds{160, 160, 520, 480}));
    CHECK(!parsed.snapshot.popouts[0].chapters_collapsed);
}
