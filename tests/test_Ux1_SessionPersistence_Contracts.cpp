#include "TestFramework.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"

#include <algorithm>
#include <cstddef>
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
            files[key] = std::string(bytes);
            return true;
        };
        io.remove = [this](std::string_view rel_path) -> bool {
            return files.erase(std::string(rel_path)) > std::size_t{0};
        };
        return io;
    }
};

std::string replace_lf_with_crlf(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 32);
    for (char c : input) {
        if (c == '\n') {
            out.push_back('\r');
        }
        out.push_back(c);
    }
    return out;
}

}  // namespace

TEST(Ux1Session, ParseManifest_AliasEscapesControlBytesBinaryBoolAndLockTokens) {
    // Part A: alias escapes, raw control bytes, malformed escapes, and duplicate alias lines.
    {
        // Arrange
        std::string manifest = "format_version=1\n";
        for (std::size_t i = 1; i <= 12; ++i) {
            manifest += "opened." + std::to_string(i) + ".path=C:\\\\Docs\\\\F" +
                        std::to_string(i) + ".md\n";
        }
        manifest += "opened.1.alias=\\\\n\n";
        manifest += "opened.2.alias=\\\\\\n\n";
        manifest += "opened.3.alias=Tab\\tHere\n";
        manifest += "opened.4.alias=Cr\\rHere\n";
        manifest += "opened.5.alias=Raw\r\r\n";
        manifest += "opened.6.alias=Ctrl\x01\x1F\n";
        manifest += "opened.7.alias=Del\x7F\n";
        manifest += "opened.8.alias=Dangling\\\n";
        manifest += "opened.9.alias=Bad\\q\n";
        manifest += "opened.10.alias=a\\=b\n";
        manifest += "opened.11.alias=a=b\n";
        manifest += "opened.12.alias=Bad\\q\n";
        manifest += "opened.12.alias=Ignored\n";

        const std::vector<std::string> expected_aliases = {
            "\\n",
            "",
            "",
            "",
            "",
            "",
            "",
            "",
            "",
            "a=b",
            "a=b",
            "",
        };

        // Act
        const ManifestParseResult parsed = parse_manifest(manifest);

        // Assert
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK_EQ(parsed.warnings.size(), std::size_t{10});
        REQUIRE(parsed.snapshot.opened_notes.size() == std::size_t{12});
        for (std::size_t i = 0; i < expected_aliases.size(); ++i) {
            CHECK_EQ(parsed.snapshot.opened_notes[i].id, static_cast<NoteId>(i + 1));
            CHECK_EQ(parsed.snapshot.opened_notes[i].display_path,
                     "C:\\Docs\\F" + std::to_string(i + 1) + ".md");
            CHECK_EQ(parsed.snapshot.opened_notes[i].display_alias, expected_aliases[i]);
        }
    }

    // Part B: main.left_panel_collapsed accepts strictly "true"/"false" (matching other booleans).
    {
        // Arrange
        const std::vector<std::string_view> invalid_bools = {
            "1", "0", "TRUE", "FALSE", " true", "true ", "",
        };

        for (std::string_view token : invalid_bools) {
            const std::string manifest =
                "format_version=1\nmain.left_panel_collapsed=" + std::string(token) + "\n";

            // Act
            const ManifestParseResult parsed = parse_manifest(manifest);

            // Assert
            CHECK_EQ(parsed.status, ManifestStatus::Ok);
            CHECK_EQ(parsed.warnings.size(), std::size_t{1});
            CHECK_EQ(parsed.snapshot.main_window.left_panel_collapsed, false);
        }
    }

    // Part C: explicit "unlocked", invalid lock_mode tokens, temp.<n>.alias, and orphan coexistence.
    {
        // Arrange
        const std::string valid_manifest =
            "format_version=1\n"
            "temp.1.title=T.md\n"
            "temp.1.lock_mode=unlocked\n"
            "opened.2.path=C:\\\\Docs\\\\A.md\n"
            "opened.2.lock_mode=unlocked\n"
            "opened.2.alias=\n";

        // Act
        const ManifestParseResult valid_parsed = parse_manifest(valid_manifest);
        const std::string serialized = serialize_manifest(valid_parsed.snapshot);

        // Assert
        CHECK_EQ(valid_parsed.status, ManifestStatus::Ok);
        CHECK(valid_parsed.warnings.empty());
        REQUIRE(valid_parsed.snapshot.temp_notes.size() == std::size_t{1});
        CHECK_EQ(valid_parsed.snapshot.temp_notes[0].lock_mode, NoteLockMode::Unlocked);
        REQUIRE(valid_parsed.snapshot.opened_notes.size() == std::size_t{1});
        CHECK_EQ(valid_parsed.snapshot.opened_notes[0].lock_mode, NoteLockMode::Unlocked);
        CHECK(valid_parsed.snapshot.opened_notes[0].display_alias.empty());
        CHECK(serialized.find("lock_mode=") == std::string::npos);
        CHECK(serialized.find("alias=") == std::string::npos);

        const std::vector<std::string_view> invalid_lock_tokens = {
            "", "Unlocked", "view_only ", "0", "1", "2",
        };
        for (std::string_view token : invalid_lock_tokens) {
            const std::string temp_manifest =
                "format_version=1\ntemp.1.title=T.md\ntemp.1.lock_mode=" + std::string(token) +
                "\n";
            const ManifestParseResult temp_parsed = parse_manifest(temp_manifest);
            CHECK_EQ(temp_parsed.status, ManifestStatus::Ok);
            CHECK_EQ(temp_parsed.warnings.size(), std::size_t{1});
            REQUIRE(temp_parsed.snapshot.temp_notes.size() == std::size_t{1});
            CHECK_EQ(temp_parsed.snapshot.temp_notes[0].lock_mode, NoteLockMode::Unlocked);

            const std::string opened_manifest =
                "format_version=1\nopened.2.path=C:\\\\Docs\\\\A.md\nopened.2.lock_mode=" +
                std::string(token) + "\n";
            const ManifestParseResult opened_parsed = parse_manifest(opened_manifest);
            CHECK_EQ(opened_parsed.status, ManifestStatus::Ok);
            CHECK_EQ(opened_parsed.warnings.size(), std::size_t{1});
            REQUIRE(opened_parsed.snapshot.opened_notes.size() == std::size_t{1});
            CHECK_EQ(opened_parsed.snapshot.opened_notes[0].lock_mode, NoteLockMode::Unlocked);
        }

        const std::string forbidden_temp_alias_manifest =
            "format_version=1\ntemp.1.title=T.md\ntemp.1.alias=Forbidden\n";
        const ManifestParseResult forbidden_parsed = parse_manifest(forbidden_temp_alias_manifest);
        CHECK_EQ(forbidden_parsed.status, ManifestStatus::Ok);
        CHECK_EQ(forbidden_parsed.warnings.size(), std::size_t{1});
        REQUIRE(forbidden_parsed.snapshot.temp_notes.size() == std::size_t{1});
        CHECK(forbidden_parsed.snapshot.temp_notes[0].display_alias.empty());

        const std::string orphan_manifest =
            "format_version=1\n"
            "temp.5.lock_mode=read_only\n"
            "opened.5.path=C:\\\\Docs\\\\Five.md\n";
        const ManifestParseResult orphan_parsed = parse_manifest(orphan_manifest);
        CHECK_EQ(orphan_parsed.status, ManifestStatus::Ok);
        CHECK_EQ(orphan_parsed.warnings.size(), std::size_t{1});
        CHECK(orphan_parsed.snapshot.temp_notes.empty());
        REQUIRE(orphan_parsed.snapshot.opened_notes.size() == std::size_t{1});
        const OpenedNoteEntry expected_five{NoteId{5}, "C:\\Docs\\Five.md", "",
                                            NoteLockMode::Unlocked};
        CHECK(orphan_parsed.snapshot.opened_notes[0] == expected_five);
    }
}

TEST(Ux1Session, SaveSession_InvalidAliasWithExistingTempNotes_ZeroWritesAndPreservesPriorFiles) {
    // Arrange
    MemoryFs fs;
    const SessionIO io = fs.make_io();

    NoteRecord base_temp;
    base_temp.id = NoteId{1};
    base_temp.kind = NoteKind::Temporary;
    base_temp.title = "Base.md";
    base_temp.body = "baseline\r\n";
    base_temp.lock_mode = NoteLockMode::Unlocked;

    SessionSnapshot baseline;
    baseline.format_version = kSessionFormatVersion;
    baseline.next_note_id = NoteId{11};
    baseline.active_note_id = NoteId{1};
    baseline.main_window.left_panel_collapsed = true;
    baseline.temp_notes.push_back(base_temp);
    baseline.opened_notes.push_back(
        OpenedNoteEntry{NoteId{10}, "C:\\Docs\\Base.md", "Base", NoteLockMode::ViewOnly});

    const SessionSaveResult seed_res = save_session(io, baseline);
    REQUIRE(seed_res.ok);

    const std::string manifest_key(kSessionManifestRelPath);
    const auto base_manifest_it = fs.files.find(manifest_key);
    const auto base_temp_it = fs.files.find("temp/1.md");
    REQUIRE(base_manifest_it != fs.files.end());
    REQUIRE(base_temp_it != fs.files.end());
    const std::string baseline_manifest = base_manifest_it->second;
    CHECK_EQ(base_temp_it->second, std::string("baseline\r\n"));

    fs.write_log.clear();

    struct InvalidAliasCase {
        std::string alias;
        SessionSaveError expected_error;
    };
    const std::vector<InvalidAliasCase> cases = {
        {"a\tb", SessionSaveError::InvalidArgument},
        {"a\rb", SessionSaveError::InvalidArgument},
        {"a\nb", SessionSaveError::InvalidArgument},
        {"a\x01" "b", SessionSaveError::InvalidArgument},
        {"a\x1F" "b", SessionSaveError::InvalidArgument},
        {"a\x7F" "b", SessionSaveError::InvalidArgument},
        {std::string("a\0b", 3), SessionSaveError::InvalidArgument},
        {"bad\xFF", SessionSaveError::InvalidUtf8},
        {"\xED\xA0\x80", SessionSaveError::InvalidUtf8},
    };

    SessionSnapshot mutated = baseline;
    mutated.temp_notes[0].body = "SHOULD_NOT_WRITE\r\n";

    for (const InvalidAliasCase& tc : cases) {
        mutated.opened_notes[0].display_alias = tc.alias;

        // Act
        const SessionSaveResult res = save_session(io, mutated);

        // Assert
        CHECK(!res.ok);
        CHECK_EQ(res.code, tc.expected_error);
        CHECK(fs.write_log.empty());

        const auto cur_temp_it = fs.files.find("temp/1.md");
        const auto cur_manifest_it = fs.files.find(manifest_key);
        REQUIRE(cur_temp_it != fs.files.end());
        REQUIRE(cur_manifest_it != fs.files.end());
        CHECK_EQ(cur_temp_it->second, std::string("baseline\r\n"));
        CHECK_EQ(cur_manifest_it->second, baseline_manifest);
    }
}

TEST(Ux1Session, LoadSession_OrphansCrossKindCollisionDuplicatePathAndEscapeRoundTrip) {
    // Part A: orphan temp I/O isolation, cross-kind ID collision, and duplicate canonical path.
    {
        // Arrange
        MemoryFs fs;
        fs.files["temp/5.md"] = "orphan_should_not_read\r\n";
        fs.files["temp/1.md"] = "baseline\r\n";
        fs.files["temp/3.md"] = "bad\xFF";
        fs.files["temp/9.md"] = "nine\r\n";
        fs.files[std::string(kSessionManifestRelPath)] =
            "format_version=1\n"
            "next_note_id=1\n"
            "active_note_id=2\n"
            "main.left_panel_collapsed=true\n"
            "temp.order=5,1,2,3,9\n"
            "temp.5.lock_mode=read_only\n"
            "temp.1.title=One.md\n"
            "temp.1.lock_mode=view_only\n"
            "temp.2.title=Missing.md\n"
            "temp.2.lock_mode=read_only\n"
            "temp.3.title=Corrupt.md\n"
            "temp.3.lock_mode=view_only\n"
            "temp.9.title=Collide.md\n"
            "opened.order=7,9,10,11\n"
            "opened.7.alias=Ghost\n"
            "opened.7.lock_mode=read_only\n"
            "opened.9.path=C:\\\\Docs\\\\Nine.md\n"
            "opened.9.alias=ShouldDrop\n"
            "opened.9.lock_mode=read_only\n"
            "opened.10.path=C:\\\\Docs\\\\Ten.md\n"
            "opened.10.alias=Ten\n"
            "opened.10.lock_mode=read_only\n"
            "opened.11.path=c:/docs/ten.md\n"
            "opened.11.alias=DupAlias\n"
            "opened.11.lock_mode=view_only\n"
            "popout.order=5,7,2,3,10,11\n"
            "popout.5.layer=normal\n"
            "popout.7.layer=normal\n"
            "popout.2.layer=normal\n"
            "popout.3.layer=normal\n"
            "popout.10.layer=normal\n"
            "popout.11.layer=normal\n";

        const SessionIO io = fs.make_io();

        // Act
        const SessionLoadResult loaded = load_session(io);

        // Assert
        CHECK_EQ(loaded.status, SessionLoadStatus::Ok);
        CHECK(std::find(fs.read_log.begin(), fs.read_log.end(), "temp/5.md") == fs.read_log.end());

        REQUIRE(loaded.snapshot.temp_notes.size() == std::size_t{2});
        CHECK_EQ(loaded.snapshot.temp_notes[0].id, NoteId{1});
        CHECK_EQ(loaded.snapshot.temp_notes[0].lock_mode, NoteLockMode::ViewOnly);
        CHECK_EQ(loaded.snapshot.temp_notes[0].body, std::string("baseline\r\n"));
        CHECK_EQ(loaded.snapshot.temp_notes[1].id, NoteId{9});
        CHECK_EQ(loaded.snapshot.temp_notes[1].lock_mode, NoteLockMode::Unlocked);
        CHECK_EQ(loaded.snapshot.temp_notes[1].body, std::string("nine\r\n"));

        REQUIRE(loaded.snapshot.opened_notes.size() == std::size_t{1});
        const OpenedNoteEntry expected_ten{NoteId{10}, "C:\\Docs\\Ten.md", "Ten",
                                           NoteLockMode::ReadOnly};
        CHECK(loaded.snapshot.opened_notes[0] == expected_ten);

        REQUIRE(loaded.snapshot.popouts.size() == std::size_t{1});
        CHECK_EQ(loaded.snapshot.popouts[0].note_id, NoteId{10});
        CHECK_EQ(loaded.snapshot.active_note_id, kInvalidNoteId);
        CHECK_EQ(loaded.snapshot.main_window.left_panel_collapsed, true);
        CHECK_EQ(loaded.snapshot.next_note_id, NoteId{11});

        MemoryFs fresh_fs;
        const SessionIO fresh_io = fresh_fs.make_io();
        const SessionSaveResult fresh_save = save_session(fresh_io, loaded.snapshot);
        REQUIRE(fresh_save.ok);

        const SessionLoadResult reloaded = load_session(fresh_io);
        CHECK_EQ(reloaded.status, SessionLoadStatus::Ok);
        CHECK(reloaded.warnings.empty());
        const auto fresh_manifest_it = fresh_fs.files.find(std::string(kSessionManifestRelPath));
        REQUIRE(fresh_manifest_it != fresh_fs.files.end());
        CHECK_EQ(serialize_manifest(reloaded.snapshot), fresh_manifest_it->second);
    }

    // Part B: literal escape round-trip across CRLF+BOM and lock_mode unlock omission.
    {
        // Arrange
        MemoryFs fs;
        const SessionIO io = fs.make_io();

        SessionSnapshot snap;
        snap.format_version = kSessionFormatVersion;
        snap.next_note_id = NoteId{5};
        snap.active_note_id = NoteId{1};
        snap.opened_notes = {
            OpenedNoteEntry{NoteId{1}, "C:\\Docs\\E1.md", "a\\nb\\rc\\td\\=e\\\\",
                            NoteLockMode::Unlocked},
            OpenedNoteEntry{NoteId{2}, "C:\\Docs\\E2.md", "end\\", NoteLockMode::Unlocked},
            OpenedNoteEntry{NoteId{3}, "C:\\Docs\\E3.md", "k=v", NoteLockMode::Unlocked},
            OpenedNoteEntry{NoteId{4}, "C:\\Docs\\E4.md", "Caf\xC3\xA9 \xF0\x9F\x93\x8C",
                            NoteLockMode::Unlocked},
        };

        // Act
        const SessionSaveResult save_res = save_session(io, snap);
        REQUIRE(save_res.ok);

        const std::string manifest_key(kSessionManifestRelPath);
        const auto manifest_it = fs.files.find(manifest_key);
        REQUIRE(manifest_it != fs.files.end());
        const std::string canonical_lf = manifest_it->second;
        CHECK(canonical_lf.find("opened.1.lock_mode=") == std::string::npos);

        const std::string bom_crlf = "\xEF\xBB\xBF" + replace_lf_with_crlf(canonical_lf);
        const ManifestParseResult reparsed = parse_manifest(bom_crlf);

        // Assert
        CHECK_EQ(reparsed.status, ManifestStatus::Ok);
        CHECK(reparsed.warnings.empty());
        REQUIRE(reparsed.snapshot.opened_notes.size() == snap.opened_notes.size());
        for (std::size_t i = 0; i < snap.opened_notes.size(); ++i) {
            CHECK(reparsed.snapshot.opened_notes[i] == snap.opened_notes[i]);
        }
        CHECK_EQ(serialize_manifest(reparsed.snapshot), canonical_lf);

        SessionSnapshot view_snap = reparsed.snapshot;
        view_snap.opened_notes[0].lock_mode = NoteLockMode::ViewOnly;
        const SessionSaveResult view_save = save_session(io, view_snap);
        REQUIRE(view_save.ok);
        const auto view_manifest_it = fs.files.find(manifest_key);
        REQUIRE(view_manifest_it != fs.files.end());
        CHECK(view_manifest_it->second.find("opened.1.lock_mode=view_only\n") !=
              std::string::npos);

        const SessionLoadResult view_loaded = load_session(io);
        CHECK_EQ(view_loaded.status, SessionLoadStatus::Ok);
        CHECK(view_loaded.warnings.empty());
        REQUIRE(view_loaded.snapshot.opened_notes.size() == std::size_t{4});
        CHECK_EQ(view_loaded.snapshot.opened_notes[0].lock_mode, NoteLockMode::ViewOnly);

        SessionSnapshot unlock_snap = view_loaded.snapshot;
        unlock_snap.opened_notes[0].lock_mode = NoteLockMode::Unlocked;
        const SessionSaveResult unlock_save = save_session(io, unlock_snap);
        REQUIRE(unlock_save.ok);
        const auto unlock_manifest_it = fs.files.find(manifest_key);
        REQUIRE(unlock_manifest_it != fs.files.end());
        CHECK(unlock_manifest_it->second.find("opened.1.lock_mode=") == std::string::npos);

        const SessionLoadResult unlock_loaded = load_session(io);
        CHECK_EQ(unlock_loaded.status, SessionLoadStatus::Ok);
        CHECK(unlock_loaded.warnings.empty());
        REQUIRE(unlock_loaded.snapshot.opened_notes.size() == std::size_t{4});
        CHECK_EQ(unlock_loaded.snapshot.opened_notes[0].lock_mode, NoteLockMode::Unlocked);
    }
}

TEST(Ux1Session, ParseManifest_SpaceBeforeBomAndInterleavedBomAlias_StripsAndClears) {
    // Arrange
    struct AliasNormCase {
        std::string raw_alias;
        std::string expected_alias;
        std::size_t expected_warnings;
    };
    const std::vector<AliasNormCase> cases = {
        {"  \xEF\xBB\xBF  ", "", std::size_t{0}},
        {"  \xEF\xBB\xBF\xEF\xBB\xBF\xC2\xA0  ", "", std::size_t{0}},
        {"\xEF\xBB\xBF   \xEF\xBB\xBF\xC2\xA0\xE3\x80\x80  ", "", std::size_t{0}},
        {"  \xEF\xBB\xBF  Alias  ", "Alias", std::size_t{0}},
        {"\xEF\xBB\xBF   \xEF\xBB\xBF  Alias  ", "Alias", std::size_t{0}},
        {std::string("\xEF\xBB\xBF\0", 4), "", std::size_t{1}},
    };

    for (const AliasNormCase& tc : cases) {
        std::string manifest =
            "format_version=1\nopened.1.path=C:\\\\Docs\\\\A.md\nopened.1.alias=";
        manifest.append(tc.raw_alias);
        manifest.push_back('\n');

        // Act
        const ManifestParseResult parsed = parse_manifest(manifest);

        // Assert
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK_EQ(parsed.warnings.size(), tc.expected_warnings);
        CHECK_EQ(parsed.snapshot.opened_notes.size(), std::size_t{1});
        if (parsed.snapshot.opened_notes.size() == std::size_t{1}) {
            CHECK_EQ(parsed.snapshot.opened_notes[0].display_alias, tc.expected_alias);
        }
    }
}

TEST(Ux1Session, SerializeManifest_UnnormalizedAliasCanonicalIdempotency) {
    // Arrange
    MemoryFs fs;
    const SessionIO io = fs.make_io();

    NoteRecord temp;
    temp.id = NoteId{1};
    temp.kind = NoteKind::Temporary;
    temp.title = "T.md";
    temp.body = "b\r\n";
    temp.display_alias = "ShouldNeverPersist";
    temp.lock_mode = NoteLockMode::Unlocked;

    SessionSnapshot snap;
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = NoteId{4};
    snap.active_note_id = NoteId{2};
    snap.main_window.left_panel_collapsed = false;
    snap.temp_notes.push_back(temp);
    snap.opened_notes.push_back(
        OpenedNoteEntry{NoteId{2}, "C:\\Docs\\A.md", "\xEF\xBB\xBF  Trimmed Alias  ",
                        NoteLockMode::ViewOnly});
    snap.opened_notes.push_back(
        OpenedNoteEntry{NoteId{3}, "C:\\Docs\\B.md", "   \xC2\xA0\xE3\x80\x80  ",
                        NoteLockMode::Unlocked});

    // Act
    const SessionSaveResult save_res = save_session(io, snap);
    REQUIRE(save_res.ok);
    const SessionLoadResult loaded = load_session(io);

    // Assert
    const auto manifest_it = fs.files.find(std::string(kSessionManifestRelPath));
    REQUIRE(manifest_it != fs.files.end());
    const std::string& manifest = manifest_it->second;

    CHECK_EQ(save_res.code, SessionSaveError::None);
    CHECK(manifest.find("main.left_panel_collapsed=false\n") != std::string::npos);
    CHECK(manifest.find("temp.1.alias=") == std::string::npos);
    CHECK(manifest.find("opened.3.alias=") == std::string::npos);
    CHECK(manifest.find("opened.2.alias=\xEF\xBB\xBF  Trimmed Alias  ") == std::string::npos);

    CHECK_EQ(loaded.status, SessionLoadStatus::Ok);
    CHECK(loaded.warnings.empty());
    REQUIRE(loaded.snapshot.opened_notes.size() == std::size_t{2});
    CHECK_EQ(loaded.snapshot.opened_notes[0].display_alias, std::string("Trimmed Alias"));
    CHECK(loaded.snapshot.opened_notes[1].display_alias.empty());
    CHECK_EQ(serialize_manifest(loaded.snapshot), manifest);
}

TEST(Ux1Session, SaveSession_InvalidLockMode_RejectsUpfrontWithZeroWrites) {
    MemoryFs fs;
    const SessionIO io = fs.make_io();

    NoteRecord temp;
    temp.id = NoteId{1};
    temp.kind = NoteKind::Temporary;
    temp.title = "Temp.md";
    temp.body = "temp body\r\n";
    temp.lock_mode = NoteLockMode::Unlocked;

    SessionSnapshot base;
    base.format_version = kSessionFormatVersion;
    base.next_note_id = NoteId{3};
    base.active_note_id = NoteId{1};
    base.temp_notes.push_back(temp);
    base.opened_notes.push_back(
        OpenedNoteEntry{NoteId{2}, "C:\\Docs\\A.md", "Alias", NoteLockMode::ViewOnly});

    // Case 1: Invalid lock_mode on a Temporary note -> rejected before any disk write.
    SessionSnapshot bad_temp = base;
    bad_temp.temp_notes[0].lock_mode = static_cast<NoteLockMode>(99);
    const SessionSaveResult temp_res = save_session(io, bad_temp);
    CHECK(!temp_res.ok);
    CHECK_EQ(temp_res.code, SessionSaveError::InvalidArgument);
    CHECK(fs.write_log.empty());
    CHECK(fs.files.empty());

    // Case 2: Invalid lock_mode on an Opened note -> rejected before writing temp/1.md or session.ini.
    SessionSnapshot bad_opened = base;
    bad_opened.opened_notes[0].lock_mode = static_cast<NoteLockMode>(99);
    const SessionSaveResult opened_res = save_session(io, bad_opened);
    CHECK(!opened_res.ok);
    CHECK_EQ(opened_res.code, SessionSaveError::InvalidArgument);
    CHECK(fs.write_log.empty());
    CHECK(fs.files.empty());
}

TEST(Ux1Session, ParseAndSerializeManifest_NbspIdeographicSpaceAndBomOnlyAlias_Clears) {
    const std::string blank_bom_inputs[] = {
        "\xC2\xA0\xEF\xBB\xBF\xE3\x80\x80",
        "\xC2\xA0\xEF\xBB\xBF",
        "  \xC2\xA0\xEF\xBB\xBF  ",
    };

    for (const std::string& raw : blank_bom_inputs) {
        std::string manifest =
            "format_version=1\nopened.1.path=C:\\\\Docs\\\\A.md\nopened.1.alias=";
        manifest.append(raw);
        manifest.push_back('\n');

        const ManifestParseResult parsed = parse_manifest(manifest);
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK(parsed.warnings.empty());
        REQUIRE(parsed.snapshot.opened_notes.size() == std::size_t{1});
        CHECK(parsed.snapshot.opened_notes[0].display_alias.empty());

        SessionSnapshot snap;
        snap.format_version = kSessionFormatVersion;
        snap.next_note_id = NoteId{2};
        snap.opened_notes.push_back(
            OpenedNoteEntry{NoteId{1}, "C:\\Docs\\A.md", raw, NoteLockMode::Unlocked});
        const std::string serialized = serialize_manifest(snap);
        CHECK(serialized.find("opened.1.alias=") == std::string::npos);
        const ManifestParseResult reparsed = parse_manifest(serialized);
        CHECK_EQ(reparsed.status, ManifestStatus::Ok);
        CHECK(reparsed.warnings.empty());
        CHECK_EQ(serialize_manifest(reparsed.snapshot), serialized);
    }

    // Outer NBSP/U+3000 around visible text must still round-trip verbatim.
    const std::string preserved = "\xC2\xA0Tag\xE3\x80\x80";
    const ManifestParseResult kept = parse_manifest(
        "format_version=1\nopened.1.path=C:\\\\Docs\\\\A.md\nopened.1.alias=" + preserved + "\n");
    CHECK_EQ(kept.status, ManifestStatus::Ok);
    CHECK(kept.warnings.empty());
    REQUIRE(kept.snapshot.opened_notes.size() == std::size_t{1});
    CHECK_EQ(kept.snapshot.opened_notes[0].display_alias, preserved);
}

TEST(Ux1Session, ParseManifest_MalformedOpenedPathRecovery_PreservesOutOfOrderAliasAndLockMode) {
    const std::string manifest =
        "format_version=1\n"
        "opened.1.alias=SavedAlias\n"
        "opened.1.lock_mode=view_only\n"
        "opened.1.path=Bad\\q\n"
        "opened.1.path=C:\\\\Docs\\\\Recovered.md\n";

    const ManifestParseResult parsed = parse_manifest(manifest);
    CHECK_EQ(parsed.status, ManifestStatus::Ok);
    CHECK_EQ(parsed.warnings.size(), std::size_t{1});
    REQUIRE(parsed.snapshot.opened_notes.size() == std::size_t{1});
    const OpenedNoteEntry expected{NoteId{1}, "C:\\Docs\\Recovered.md", "SavedAlias",
                                   NoteLockMode::ViewOnly};
    CHECK(parsed.snapshot.opened_notes[0] == expected);
}
