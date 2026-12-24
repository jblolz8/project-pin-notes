#include "TestFramework.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SearchEngine.hpp"
#include "core/SessionPersistence.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace pin_notes::core;

namespace {

struct MemoryFs {
    std::map<std::string, std::string> files;
    std::vector<std::string> write_log;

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
            files[key] = std::string(bytes);
            return true;
        };
        io.remove = [this](std::string_view rel_path) -> bool {
            return files.erase(std::string(rel_path)) > 0;
        };
        return io;
    }
};

std::string format_ids(const std::vector<NoteId>& ids) {
    std::ostringstream oss;
    oss << "[";
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i > 0) {
            oss << ", ";
        }
        oss << ids[i];
    }
    oss << "]";
    return oss.str();
}

}  // namespace

TEST(Ux1, CoreSchemaTrailingDefaultsAndAggregateCompatibility) {
    CHECK_EQ(static_cast<std::uint8_t>(NoteLockMode::Unlocked), std::uint8_t{0});
    CHECK_EQ(static_cast<std::uint8_t>(NoteLockMode::ViewOnly), std::uint8_t{1});
    CHECK_EQ(static_cast<std::uint8_t>(NoteLockMode::ReadOnly), std::uint8_t{2});

    NoteRecord rec;
    CHECK_EQ(rec.lock_mode, NoteLockMode::Unlocked);
    CHECK(rec.display_alias.empty());

    // Existing 2-field aggregate init still compiles and defaults trailing fields.
    OpenedNoteEntry legacy_entry{7, "C:\\Docs\\ROADMAP.md"};
    CHECK_EQ(legacy_entry.id, NoteId{7});
    CHECK_EQ(legacy_entry.display_path, std::string("C:\\Docs\\ROADMAP.md"));
    CHECK(legacy_entry.display_alias.empty());
    CHECK_EQ(legacy_entry.lock_mode, NoteLockMode::Unlocked);

    OpenedNoteEntry full_entry{7, "C:\\Docs\\ROADMAP.md", "Voxel Reality", NoteLockMode::ViewOnly};
    CHECK_EQ(full_entry.display_alias, std::string("Voxel Reality"));
    CHECK_EQ(full_entry.lock_mode, NoteLockMode::ViewOnly);
    CHECK(!(legacy_entry == full_entry));

    // Existing 4-field aggregate init for MainWindowState still compiles and defaults left_panel_collapsed.
    MainWindowState legacy_main{false, LayerMode::AlwaysOnTop, WindowBounds{10, 20, 800, 600}, true};
    CHECK(!legacy_main.left_panel_collapsed);

    MainWindowState collapsed_main{false, LayerMode::AlwaysOnTop, WindowBounds{10, 20, 800, 600},
                                   true, true};
    CHECK(collapsed_main.left_panel_collapsed);
    CHECK(!(legacy_main == collapsed_main));
}

TEST(Ux1, DisplayTitleFormattingForTempAndOpenedNotes) {
    NoteRecord temp;
    temp.id = 1;
    temp.kind = NoteKind::Temporary;
    temp.title = "Untitled 1.md";
    temp.display_alias = "IgnoredOnTemp";

    const NoteDisplayTitle temp_fmt = format_note_display_title(temp);
    CHECK((temp_fmt == NoteDisplayTitle{"Untitled 1.md", ""}));
    CHECK_EQ(format_note_full_display_title(temp), std::string("Untitled 1.md"));

    NoteRecord opened_plain;
    opened_plain.id = 2;
    opened_plain.kind = NoteKind::Opened;
    opened_plain.title = "ROADMAP.md";

    const NoteDisplayTitle plain_fmt = format_note_display_title(opened_plain);
    CHECK((plain_fmt == NoteDisplayTitle{"ROADMAP.md", ""}));
    CHECK_EQ(format_note_full_display_title(opened_plain), std::string("ROADMAP.md"));

    NoteRecord opened_aliased = opened_plain;
    opened_aliased.display_alias = "Voxel Reality";

    const NoteDisplayTitle aliased_fmt = format_note_display_title(opened_aliased);
    CHECK((aliased_fmt == NoteDisplayTitle{"Voxel Reality", "(ROADMAP.md)"}));
    CHECK_EQ(format_note_full_display_title(opened_aliased),
             std::string("Voxel Reality (ROADMAP.md)"));
}

TEST(Ux1, SetLockModeAndCentralizedMutationEnforcement) {
    NoteStore store;
    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });

    const NoteId temp_id = store.create_temporary_note();
    CHECK(store.update_body(temp_id, "- [ ] temp task\r\n"));

    const auto opened = store.open_note("C:\\Docs\\ROADMAP.md", "", "- [ ] open task\r\n");
    REQUIRE(opened.ok);
    const NoteId open_id = opened.note_id;
    CHECK(store.set_display_alias(open_id, "Voxel Reality"));

    // Missing note and invalid enum bits rejected cleanly.
    const std::size_t events_before_invalid = events.size();
    CHECK(!store.set_lock_mode(999, NoteLockMode::ViewOnly));
    CHECK(!store.set_lock_mode(temp_id, static_cast<NoteLockMode>(99)));
    CHECK_EQ(events.size(), events_before_invalid);

    // No-op lock mode returns true with zero spurious events.
    CHECK(store.set_lock_mode(temp_id, NoteLockMode::Unlocked));
    CHECK_EQ(events.size(), events_before_invalid);

    // Switch both notes to ViewOnly -> emits NoteMetadataChanged.
    CHECK(store.set_lock_mode(temp_id, NoteLockMode::ViewOnly));
    CHECK_EQ(events.back().kind, NoteEventKind::NoteMetadataChanged);
    CHECK_EQ(events.back().note_id, temp_id);
    CHECK(store.set_lock_mode(open_id, NoteLockMode::ViewOnly));
    CHECK_EQ(events.back().kind, NoteEventKind::NoteMetadataChanged);
    CHECK_EQ(events.back().note_id, open_id);

    // update_body MUST fail under ViewOnly with zero mutation and zero events.
    const std::size_t events_before_viewonly_edit = events.size();
    const std::uint64_t temp_rev_before = store.find(temp_id)->content_revision;
    const std::uint64_t open_rev_before = store.find(open_id)->content_revision;
    CHECK(!store.update_body(temp_id, "blocked temp edit"));
    CHECK(!store.update_body(open_id, "blocked open edit"));
    CHECK_EQ(store.find(temp_id)->body, std::string("- [ ] temp task\r\n"));
    CHECK_EQ(store.find(temp_id)->content_revision, temp_rev_before);
    CHECK_EQ(store.find(open_id)->body, std::string("- [ ] open task\r\n"));
    CHECK_EQ(store.find(open_id)->content_revision, open_rev_before);
    CHECK(!store.find(open_id)->sync.dirty);
    CHECK_EQ(events.size(), events_before_viewonly_edit);

    // toggle_checkbox MUST succeed under ViewOnly (ADR-0003).
    const CheckboxToggleResult temp_toggle =
        store.toggle_checkbox(temp_id, store.find(temp_id)->content_revision, 3);
    CHECK(temp_toggle.patched);
    CHECK_EQ(temp_toggle.action, CheckboxWriteAction::PersistTempNote);
    CHECK_EQ(store.find(temp_id)->body, std::string("- [x] temp task\r\n"));

    const CheckboxToggleResult open_toggle =
        store.toggle_checkbox(open_id, store.find(open_id)->content_revision, 3);
    CHECK(open_toggle.patched);
    CHECK_EQ(open_toggle.action, CheckboxWriteAction::WriteOpenedNoteToDisk);
    CHECK_EQ(store.find(open_id)->body, std::string("- [x] open task\r\n"));

    // Switch both notes to ReadOnly.
    CHECK(store.set_lock_mode(temp_id, NoteLockMode::ReadOnly));
    CHECK(store.set_lock_mode(open_id, NoteLockMode::ReadOnly));

    const std::size_t events_before_ro = events.size();
    const std::uint64_t temp_ro_rev = store.find(temp_id)->content_revision;
    const std::uint64_t open_ro_rev = store.find(open_id)->content_revision;

    // Both update_body AND toggle_checkbox MUST fail under ReadOnly.
    CHECK(!store.update_body(temp_id, "blocked ro edit"));
    CHECK(!store.update_body(open_id, "blocked ro edit"));

    const CheckboxToggleResult temp_ro_toggle = store.toggle_checkbox(temp_id, temp_ro_rev, 3);
    CHECK(!temp_ro_toggle.patched);
    CHECK_EQ(temp_ro_toggle.action, CheckboxWriteAction::None);

    const CheckboxToggleResult open_ro_toggle = store.toggle_checkbox(open_id, open_ro_rev, 3);
    CHECK(!open_ro_toggle.patched);
    CHECK_EQ(open_ro_toggle.action, CheckboxWriteAction::None);

    CHECK_EQ(store.find(temp_id)->body, std::string("- [x] temp task\r\n"));
    CHECK_EQ(store.find(open_id)->body, std::string("- [x] open task\r\n"));
    CHECK_EQ(store.find(temp_id)->content_revision, temp_ro_rev);
    CHECK_EQ(store.find(open_id)->content_revision, open_ro_rev);
    CHECK_EQ(events.size(), events_before_ro);

    // apply_external_reload MUST succeed under ReadOnly and ViewOnly, preserving lock_mode and display_alias.
    CHECK(store.apply_external_reload(open_id, "- [ ] reloaded on disk\r\n"));
    const NoteRecord* reloaded = store.find(open_id);
    REQUIRE(reloaded != nullptr);
    CHECK_EQ(reloaded->body, std::string("- [ ] reloaded on disk\r\n"));
    CHECK_EQ(reloaded->lock_mode, NoteLockMode::ReadOnly);
    CHECK_EQ(reloaded->display_alias, std::string("Voxel Reality"));

    CHECK(store.set_lock_mode(open_id, NoteLockMode::ViewOnly));
    CHECK(store.apply_external_reload(open_id, "- [ ] reloaded viewonly\r\n"));
    CHECK_EQ(store.find(open_id)->lock_mode, NoteLockMode::ViewOnly);
    CHECK_EQ(store.find(open_id)->display_alias, std::string("Voxel Reality"));

    // commit_save_as preserves lock_mode and display_alias on Opened -> Opened rebind,
    // and preserves lock_mode (with empty alias) on Temporary -> Opened promotion.
    const SaveAsCommitResult rebind =
        store.commit_save_as(open_id, "C:\\Docs\\NEW_ROADMAP.md", "");
    CHECK(rebind.ok);
    const NoteRecord* rebound = store.find(open_id);
    REQUIRE(rebound != nullptr);
    CHECK_EQ(rebound->title, std::string("NEW_ROADMAP.md"));
    CHECK_EQ(rebound->lock_mode, NoteLockMode::ViewOnly);
    CHECK_EQ(rebound->display_alias, std::string("Voxel Reality"));

    const SaveAsCommitResult promoted =
        store.commit_save_as(temp_id, "C:\\Docs\\Promoted.md", "");
    CHECK(promoted.ok);
    const NoteRecord* prom_rec = store.find(temp_id);
    REQUIRE(prom_rec != nullptr);
    CHECK_EQ(prom_rec->title, std::string("Promoted.md"));
    CHECK_EQ(prom_rec->lock_mode, NoteLockMode::ReadOnly);
    CHECK(prom_rec->display_alias.empty());

    // Unlocking restores normal editing.
    CHECK(store.set_lock_mode(open_id, NoteLockMode::Unlocked));
    CHECK(store.update_body(open_id, "unlocked edit ok\r\n"));
    CHECK_EQ(store.find(open_id)->body, std::string("unlocked edit ok\r\n"));
    CHECK(store.find(open_id)->sync.dirty);
}

TEST(Ux1, SetDisplayAliasValidationSanitizationAndEvents) {
    NoteStore store;
    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });

    const NoteId temp_id = store.create_temporary_note();
    const auto opened = store.open_note("C:\\Docs\\ROADMAP.md", "", "# Roadmap\r\n");
    REQUIRE(opened.ok);
    const NoteId open_id = opened.note_id;

    const std::size_t base_events = events.size();

    // Reject Temporary note and unknown id.
    CHECK(!store.set_display_alias(temp_id, "My Scratch"));
    CHECK(!store.set_display_alias(999, "Ghost"));
    CHECK(store.find(temp_id)->display_alias.empty());
    CHECK_EQ(events.size(), base_events);

    // Reject invalid UTF-8 and control bytes (NUL, CR, LF, TAB, 0x01, 0x1F, 0x7F).
    CHECK(!store.set_display_alias(open_id, "bad\xFF"));
    CHECK(!store.set_display_alias(open_id, "\xED\xA0\x80"));
    CHECK(!store.set_display_alias(open_id, std::string_view("a\0b", 3)));
    CHECK(!store.set_display_alias(open_id, "line1\nline2"));
    CHECK(!store.set_display_alias(open_id, "line1\rline2"));
    CHECK(!store.set_display_alias(open_id, "tab\there"));
    CHECK(!store.set_display_alias(open_id, "ctrl\x01" "char"));
    CHECK(!store.set_display_alias(open_id, "ctrl\x1F" "char"));
    CHECK(!store.set_display_alias(open_id, "del\x7F" "char"));
    CHECK(store.find(open_id)->display_alias.empty());
    CHECK_EQ(events.size(), base_events);

    // Strips leading BOM, trims ASCII spaces, preserves UTF-8 and filename rec->title.
    CHECK(store.set_display_alias(open_id, "\xEF\xBB\xBF  Voxel Caf\xC3\xA9 \xF0\x9F\x93\x8C  "));
    REQUIRE(store.find(open_id) != nullptr);
    CHECK_EQ(store.find(open_id)->display_alias,
             std::string("Voxel Caf\xC3\xA9 \xF0\x9F\x93\x8C"));
    CHECK_EQ(store.find(open_id)->title, std::string("ROADMAP.md"));
    CHECK_EQ(events.size(), base_events + 1);
    CHECK_EQ(events.back().kind, NoteEventKind::NoteMetadataChanged);
    CHECK_EQ(events.back().note_id, open_id);

    // No-op when normalized alias matches existing alias -> true, zero events.
    CHECK(store.set_display_alias(open_id, "   Voxel Caf\xC3\xA9 \xF0\x9F\x93\x8C "));
    CHECK_EQ(events.size(), base_events + 1);

    // Clearing via blank UTF-8 (spaces, NBSP, ideographic space, BOM+spaces, empty).
    CHECK(store.set_display_alias(open_id, "   \xC2\xA0\xE3\x80\x80  "));
    CHECK(store.find(open_id)->display_alias.empty());
    CHECK_EQ(events.size(), base_events + 2);
    CHECK_EQ(events.back().kind, NoteEventKind::NoteMetadataChanged);

    // Clearing an already-empty alias is a no-op with zero events.
    CHECK(store.set_display_alias(open_id, ""));
    CHECK(store.set_display_alias(open_id, "\xEF\xBB\xBF   "));
    CHECK_EQ(events.size(), base_events + 2);
}

TEST(Ux1, RestoreSessionSanitizesAliasAndLockMode) {
    NoteStore store;

    NoteRecord temp_note;
    temp_note.id = 1;
    temp_note.kind = NoteKind::Temporary;
    temp_note.title = "Temp.md";
    temp_note.body = "hello\r\n";
    temp_note.lock_mode = NoteLockMode::ViewOnly;
    temp_note.display_alias = "ShouldBeCleared";

    NoteRecord temp_bad_lock;
    temp_bad_lock.id = 2;
    temp_bad_lock.kind = NoteKind::Temporary;
    temp_bad_lock.title = "Temp2.md";
    temp_bad_lock.lock_mode = static_cast<NoteLockMode>(77);

    NoteRecord opened_clean_alias;
    opened_clean_alias.id = 3;
    opened_clean_alias.kind = NoteKind::Opened;
    opened_clean_alias.display_path = "C:\\Docs\\A.md";
    opened_clean_alias.lock_mode = NoteLockMode::ReadOnly;
    opened_clean_alias.display_alias = "\xEF\xBB\xBF  Trimmed Alias  ";

    NoteRecord opened_bad_utf8_alias;
    opened_bad_utf8_alias.id = 4;
    opened_bad_utf8_alias.kind = NoteKind::Opened;
    opened_bad_utf8_alias.display_path = "C:\\Docs\\B.md";
    opened_bad_utf8_alias.display_alias = "bad\xFF";
    opened_bad_utf8_alias.lock_mode = static_cast<NoteLockMode>(255);

    NoteRecord opened_ctrl_alias;
    opened_ctrl_alias.id = 5;
    opened_ctrl_alias.kind = NoteKind::Opened;
    opened_ctrl_alias.display_path = "C:\\Docs\\C.md";
    opened_ctrl_alias.display_alias = "bad\nalias";

    NoteRecord opened_blank_alias;
    opened_blank_alias.id = 6;
    opened_blank_alias.kind = NoteKind::Opened;
    opened_blank_alias.display_path = "C:\\Docs\\D.md";
    opened_blank_alias.display_alias = "  \xC2\xA0 ";

    store.restore_session(10, {temp_note, temp_bad_lock, opened_clean_alias,
                               opened_bad_utf8_alias, opened_ctrl_alias, opened_blank_alias});

    REQUIRE(store.find(1) != nullptr);
    CHECK_EQ(store.find(1)->lock_mode, NoteLockMode::ViewOnly);
    CHECK(store.find(1)->display_alias.empty());

    REQUIRE(store.find(2) != nullptr);
    CHECK_EQ(store.find(2)->lock_mode, NoteLockMode::Unlocked);

    REQUIRE(store.find(3) != nullptr);
    CHECK_EQ(store.find(3)->lock_mode, NoteLockMode::ReadOnly);
    CHECK_EQ(store.find(3)->display_alias, std::string("Trimmed Alias"));

    REQUIRE(store.find(4) != nullptr);
    CHECK_EQ(store.find(4)->lock_mode, NoteLockMode::Unlocked);
    CHECK(store.find(4)->display_alias.empty());

    REQUIRE(store.find(5) != nullptr);
    CHECK(store.find(5)->display_alias.empty());

    REQUIRE(store.find(6) != nullptr);
    CHECK(store.find(6)->display_alias.empty());
}

TEST(Ux1, SessionPersistenceRoundTripAndDefaultOmission) {
    MemoryFs fs;
    SessionIO io = fs.make_io();

    SessionSnapshot snap;
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = 20;
    snap.active_note_id = 11;
    snap.main_window.left_panel_collapsed = true;
    snap.main_window.chapters_collapsed = true;

    NoteRecord t1;
    t1.id = 1;
    t1.kind = NoteKind::Temporary;
    t1.title = "DefaultUnlocked.md";
    t1.body = "u\r\n";
    t1.lock_mode = NoteLockMode::Unlocked;

    NoteRecord t2;
    t2.id = 2;
    t2.kind = NoteKind::Temporary;
    t2.title = "ViewLocked.md";
    t2.body = "v\r\n";
    t2.lock_mode = NoteLockMode::ViewOnly;

    NoteRecord t3;
    t3.id = 3;
    t3.kind = NoteKind::Temporary;
    t3.title = "ReadLocked.md";
    t3.body = "r\r\n";
    t3.lock_mode = NoteLockMode::ReadOnly;
    snap.temp_notes = {t1, t2, t3};

    snap.opened_notes = {
        OpenedNoteEntry{10, "C:\\Docs\\Plain.md", "", NoteLockMode::Unlocked},
        OpenedNoteEntry{11, "C:\\Docs\\ROADMAP.md", "Voxel=Reality\\v1 %s %n",
                        NoteLockMode::ViewOnly},
        OpenedNoteEntry{12, "C:\\Docs\\Spec.md", "Caf\xC3\xA9 Spec", NoteLockMode::ReadOnly},
    };

    const SessionSaveResult saved = save_session(io, snap);
    REQUIRE(saved.ok);

    const std::string& manifest = fs.files["session.ini"];
    CHECK(manifest.find("main.left_panel_collapsed=true\n") != std::string::npos);
    CHECK(manifest.find("temp.1.lock_mode=") == std::string::npos);
    CHECK(manifest.find("temp.2.lock_mode=view_only\n") != std::string::npos);
    CHECK(manifest.find("temp.3.lock_mode=read_only\n") != std::string::npos);
    CHECK(manifest.find("opened.10.alias=") == std::string::npos);
    CHECK(manifest.find("opened.10.lock_mode=") == std::string::npos);
    CHECK(manifest.find("opened.11.alias=Voxel\\=Reality\\\\v1 %s %n\n") != std::string::npos);
    CHECK(manifest.find("opened.11.lock_mode=view_only\n") != std::string::npos);
    CHECK(manifest.find("opened.12.alias=Caf\xC3\xA9 Spec\n") != std::string::npos);
    CHECK(manifest.find("opened.12.lock_mode=read_only\n") != std::string::npos);

    const SessionLoadResult loaded = load_session(io);
    CHECK_EQ(loaded.status, SessionLoadStatus::Ok);
    CHECK(loaded.warnings.empty());
    CHECK(loaded.snapshot.main_window == snap.main_window);
    CHECK(loaded.snapshot.main_window.left_panel_collapsed);

    REQUIRE(loaded.snapshot.temp_notes.size() == std::size_t{3});
    CHECK_EQ(loaded.snapshot.temp_notes[0].lock_mode, NoteLockMode::Unlocked);
    CHECK_EQ(loaded.snapshot.temp_notes[1].lock_mode, NoteLockMode::ViewOnly);
    CHECK_EQ(loaded.snapshot.temp_notes[2].lock_mode, NoteLockMode::ReadOnly);

    REQUIRE(loaded.snapshot.opened_notes.size() == std::size_t{3});
    CHECK(loaded.snapshot.opened_notes[0] == snap.opened_notes[0]);
    CHECK(loaded.snapshot.opened_notes[1] == snap.opened_notes[1]);
    CHECK(loaded.snapshot.opened_notes[2] == snap.opened_notes[2]);

    // Canonical idempotency.
    CHECK_EQ(serialize_manifest(loaded.snapshot), manifest);
}

TEST(Ux1, SessionPersistenceBackwardCompatibilityOrphansAndValidation) {
    // 1. Old v1 manifest without new keys loads cleanly with zero warnings and defaults.
    {
        const std::string legacy_manifest =
            "format_version=1\n"
            "next_note_id=5\n"
            "active_note_id=2\n"
            "main.visible=true\n"
            "main.layer=normal\n"
            "main.bounds=100,100,960,640\n"
            "main.chapters_collapsed=false\n"
            "temp.order=1\n"
            "temp.1.title=Scratch.md\n"
            "opened.order=2\n"
            "opened.2.path=C:\\\\Docs\\\\Old.md\n";

        const ManifestParseResult parsed = parse_manifest(legacy_manifest);
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK(parsed.warnings.empty());
        CHECK(!parsed.snapshot.main_window.left_panel_collapsed);
        REQUIRE(parsed.snapshot.temp_notes.size() == std::size_t{1});
        CHECK_EQ(parsed.snapshot.temp_notes[0].lock_mode, NoteLockMode::Unlocked);
        REQUIRE(parsed.snapshot.opened_notes.size() == std::size_t{1});
        CHECK_EQ(parsed.snapshot.opened_notes[0].lock_mode, NoteLockMode::Unlocked);
        CHECK(parsed.snapshot.opened_notes[0].display_alias.empty());
    }

    // 2. Orphans, unknown values, duplicates, out-of-order subkeys, and malformed alias sanitization.
    {
        const std::string raw =
            "format_version=1\n"
            "next_note_id=1\n"
            "active_note_id=7\n"
            "main.left_panel_collapsed=false\n"
            "main.left_panel_collapsed=true\n"
            "temp.5.lock_mode=read_only\n"             // Orphan temp missing .title -> dropped
            "temp.1.lock_mode=view_only\n"             // Lock before title -> valid!
            "temp.1.lock_mode=read_only\n"             // Duplicate -> keep first (view_only)
            "temp.1.title=ValidTemp.md\n"
            "temp.2.title=BadLockTemp.md\n"
            "temp.2.lock_mode=super_locked\n"          // Unknown value -> warn & default Unlocked
            "temp.1.path=forbidden.md\n"               // Still rejected
            "opened.7.alias=OrphanAlias\n"             // Orphan opened missing .path -> dropped
            "opened.8.lock_mode=read_only\n"           // Orphan opened missing .path -> dropped
            "opened.3.alias=\xEF\xBB\xBF  Clean Alias  \n"  // Alias before path -> valid!
            "opened.3.alias=SecondAliasIgnored\n"      // Duplicate -> keep first
            "opened.3.lock_mode=read_only\n"
            "opened.3.path=C:\\\\Docs\\\\Three.md\n"
            "opened.4.path=C:\\\\Docs\\\\Four.md\n"
            "opened.4.alias=Bad\\nNewline\n"           // Control char after unescape -> warn & clear
            "opened.4.lock_mode=invalid_mode\n"        // Unknown -> warn & default Unlocked
            "opened.4.title=forbidden.md\n"            // Still rejected
            "popout.order=5,7,3\n"
            "popout.5.layer=always_on_top\n"
            "popout.7.layer=desktop_pinned\n"
            "popout.3.layer=normal\n";

        const ManifestParseResult parsed = parse_manifest(raw);
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK(parsed.warnings.size() >= std::size_t{9});
        CHECK(!parsed.snapshot.main_window.left_panel_collapsed);
        CHECK_EQ(parsed.snapshot.active_note_id, kInvalidNoteId);  // 7 was orphan -> cleared

        REQUIRE(parsed.snapshot.temp_notes.size() == std::size_t{2});
        CHECK_EQ(parsed.snapshot.temp_notes[0].id, NoteId{1});
        CHECK_EQ(parsed.snapshot.temp_notes[0].lock_mode, NoteLockMode::ViewOnly);
        CHECK_EQ(parsed.snapshot.temp_notes[1].id, NoteId{2});
        CHECK_EQ(parsed.snapshot.temp_notes[1].lock_mode, NoteLockMode::Unlocked);

        REQUIRE(parsed.snapshot.opened_notes.size() == std::size_t{2});
        CHECK_EQ(parsed.snapshot.opened_notes[0].id, NoteId{3});
        CHECK_EQ(parsed.snapshot.opened_notes[0].display_alias, std::string("Clean Alias"));
        CHECK_EQ(parsed.snapshot.opened_notes[0].lock_mode, NoteLockMode::ReadOnly);
        CHECK_EQ(parsed.snapshot.opened_notes[1].id, NoteId{4});
        CHECK(parsed.snapshot.opened_notes[1].display_alias.empty());
        CHECK_EQ(parsed.snapshot.opened_notes[1].lock_mode, NoteLockMode::Unlocked);

        // Only popout for valid opened note 3 survives; orphans 5 and 7 pruned.
        REQUIRE(parsed.snapshot.popouts.size() == std::size_t{1});
        CHECK_EQ(parsed.snapshot.popouts[0].note_id, NoteId{3});
        CHECK_EQ(parsed.snapshot.next_note_id, NoteId{5});
    }

    // 3. save_session upfront validation rejects invalid UTF-8 and control chars in display_alias with zero writes.
    {
        MemoryFs fs;
        SessionIO io = fs.make_io();

        SessionSnapshot bad_utf8;
        bad_utf8.opened_notes.push_back(OpenedNoteEntry{1, "C:\\Docs\\A.md", "bad\xFF"});
        const SessionSaveResult r_utf8 = save_session(io, bad_utf8);
        CHECK(!r_utf8.ok);
        CHECK_EQ(r_utf8.code, SessionSaveError::InvalidUtf8);
        CHECK(fs.write_log.empty());

        SessionSnapshot bad_ctrl;
        bad_ctrl.opened_notes.push_back(OpenedNoteEntry{1, "C:\\Docs\\A.md", "line1\nline2"});
        const SessionSaveResult r_ctrl = save_session(io, bad_ctrl);
        CHECK(!r_ctrl.ok);
        CHECK_EQ(r_ctrl.code, SessionSaveError::InvalidArgument);
        CHECK(fs.write_log.empty());

        SessionSnapshot bad_nul;
        bad_nul.opened_notes.push_back(
            OpenedNoteEntry{1, "C:\\Docs\\A.md", std::string("a\0b", 3)});
        const SessionSaveResult r_nul = save_session(io, bad_nul);
        CHECK(!r_nul.ok);
        CHECK_EQ(r_nul.code, SessionSaveError::InvalidArgument);
        CHECK(fs.write_log.empty());
    }
}

TEST(Ux1, SearchEngineRanksDisplayAliasAtTitlePriority) {
    NoteRecord body_only;
    body_only.id = 1;
    body_only.kind = NoteKind::Temporary;
    body_only.title = "Notes.md";
    body_only.body = "voxel roadmap discussion";

    NoteRecord partial_title_only;
    partial_title_only.id = 2;
    partial_title_only.kind = NoteKind::Opened;
    partial_title_only.title = "ROADMAP.md";
    partial_title_only.body = "voxel engine notes";

    NoteRecord alias_plus_filename;
    alias_plus_filename.id = 3;
    alias_plus_filename.kind = NoteKind::Opened;
    alias_plus_filename.title = "ROADMAP.md";
    alias_plus_filename.display_alias = "Voxel Reality";
    alias_plus_filename.body = "milestones";

    NoteRecord alias_only_hit;
    alias_only_hit.id = 4;
    alias_only_hit.kind = NoteKind::Opened;
    alias_only_hit.title = "plan.md";
    alias_only_hit.display_alias = "Voxel Notes";
    alias_only_hit.body = "roadmap details";

    // Multi-token AND across alias + filename:
    //   id 3: "voxel" (alias) + "roadmap" (title) -> 2 title_hits (Rank 0)
    //   id 2: "roadmap" (title) + "voxel" (body)  -> 1 title_hit  (Rank 1)
    //   id 4: "voxel" (alias) + "roadmap" (body)  -> 1 title_hit  (Rank 1, after id 2 by stable sort)
    //   id 1: body-only                           -> 0 title_hits (Rank 2)
    const std::vector<NoteRecord> notes = {body_only, partial_title_only, alias_plus_filename,
                                           alias_only_hit};
    CHECK_EQ(format_ids(search_notes(notes, "voxel roadmap")), std::string("[3, 2, 4, 1]"));

    // Single-token alias hit ranks strictly above body-only hit.
    const std::vector<NoteRecord> single_notes = {body_only, alias_only_hit};
    CHECK_EQ(format_ids(search_notes(single_notes, "VOXEL")), std::string("[4, 1]"));

    // Token appearing in BOTH title and alias must NOT double-count title_hits.
    NoteRecord dup_token_note;
    dup_token_note.id = 10;
    dup_token_note.kind = NoteKind::Opened;
    dup_token_note.title = "alpha.md";
    dup_token_note.display_alias = "alpha project";
    dup_token_note.body = "beta";

    NoteRecord two_distinct_hits;
    two_distinct_hits.id = 11;
    two_distinct_hits.kind = NoteKind::Opened;
    two_distinct_hits.title = "beta.md";
    two_distinct_hits.display_alias = "alpha";
    two_distinct_hits.body = "";

    const std::vector<NoteRecord> nodup_notes = {dup_token_note, two_distinct_hits};
    CHECK_EQ(format_ids(search_notes(nodup_notes, "alpha beta")), std::string("[11, 10]"));
}
