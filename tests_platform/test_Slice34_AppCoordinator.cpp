#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/FileSyncPolicy.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pin_notes::core::CheckboxWriteAction;
using pin_notes::core::LayerMode;
using pin_notes::core::LineEnding;
using pin_notes::core::NoteFormat;
using pin_notes::core::NoteId;
using pin_notes::core::NoteKind;
using pin_notes::core::NoteRecord;
using pin_notes::core::OpenedNoteEntry;
using pin_notes::core::PopOutWindowState;
using pin_notes::core::SessionSnapshot;
using pin_notes::core::kInvalidNoteId;
using pin_notes::platform::make_session_io;
using pin_notes::platform::read_file_bytes;
using pin_notes::platform::utf8_to_wide;
using pin_notes::platform::wide_to_utf8;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::OpenFileStatus;
using pin_notes::ui::SaveNoteStatus;

CoordinatorServices make_temp_services(const std::wstring& appdata_dir,
                                       std::uint64_t* clock_ms = nullptr) {
    CoordinatorServices svc{};
    svc.session_io = make_session_io(appdata_dir);
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\Test\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    if (clock_ms != nullptr) {
        svc.now_ms = [clock_ms]() { return *clock_ms; };
    }
    return svc;
}

}  // namespace

TEST(Slice34_Hydrate, PreservesOpenedNoteIdsAndActiveId) {
    ScopedTempDir tmp(L"S34_HydrateIds");
    REQUIRE(tmp.valid());

    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring md_path_w = docs + L"\\alpha.md";
    const std::wstring txt_path_w = docs + L"\\beta.txt";
    REQUIRE(write_file_bytes(md_path_w, "\xEF\xBB\xBF# Alpha\r\n- [ ] Task\r\n"));
    REQUIRE(write_file_bytes(txt_path_w, "Plain line 1\nPlain line 2\n"));

    const auto md_path_u8 = wide_to_utf8(md_path_w);
    const auto txt_path_u8 = wide_to_utf8(txt_path_w);
    REQUIRE(md_path_u8.has_value() && txt_path_u8.has_value());

    SessionSnapshot snap{};
    snap.next_note_id = 20;
    snap.active_note_id = 12;

    NoteRecord temp_rec{};
    temp_rec.id = 3;
    temp_rec.kind = NoteKind::Temporary;
    temp_rec.title = "Scratch.md";
    temp_rec.body = "Temp body";
    snap.temp_notes.push_back(temp_rec);

    snap.opened_notes.push_back(OpenedNoteEntry{7, *md_path_u8});
    snap.opened_notes.push_back(OpenedNoteEntry{12, *txt_path_u8});
    snap.popouts.push_back(PopOutWindowState{7, LayerMode::AlwaysOnTop, {10, 20, 400, 300}, true});
    snap.popouts.push_back(PopOutWindowState{999, LayerMode::Normal, {10, 20, 400, 300}, false});

    AppCoordinator coord{make_temp_services(appdata)};
    std::vector<std::string> warnings;
    coord.hydrate_session_notes(snap, &warnings);

    CHECK_EQ(coord.store().notes().size(), std::size_t{3});
    CHECK_EQ(coord.store().next_note_id(), NoteId{20});
    CHECK_EQ(coord.active_note_id(), NoteId{12});

    const NoteRecord* r3 = coord.store().find(3);
    const NoteRecord* r7 = coord.store().find(7);
    const NoteRecord* r12 = coord.store().find(12);
    REQUIRE(r3 != nullptr && r7 != nullptr && r12 != nullptr);

    CHECK_EQ(r3->kind, NoteKind::Temporary);
    CHECK_EQ(r3->title, std::string("Scratch.md"));
    CHECK_EQ(r3->body, std::string("Temp body"));

    CHECK_EQ(r7->kind, NoteKind::Opened);
    CHECK(r7->has_utf8_bom);
    CHECK_EQ(r7->line_ending, LineEnding::Crlf);
    CHECK_EQ(r7->body, std::string("# Alpha\r\n- [ ] Task\r\n"));
    CHECK(r7->sync.is_clean());

    CHECK_EQ(r12->kind, NoteKind::Opened);
    CHECK(!r12->has_utf8_bom);
    CHECK_EQ(r12->line_ending, LineEnding::Lf);
    CHECK_EQ(r12->body, std::string("Plain line 1\nPlain line 2\n"));
    const auto fmt12 = coord.store().effective_format(12);
    REQUIRE(fmt12.has_value());
    CHECK_EQ(*fmt12, NoteFormat::PlainText);

    // Popout state for existing ID 7 is preserved; orphaned ID 999 is pruned.
    REQUIRE(coord.pending_popout_states().size() == 1);
    CHECK_EQ(coord.pending_popout_states()[0].note_id, NoteId{7});
}

TEST(Slice34_Hydrate, MarksMissingFilesPrunesInvalidUtf8AndDeduplicates) {
    ScopedTempDir tmp(L"S34_HydrateEdge");
    REQUIRE(tmp.valid());

    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring valid_w = docs + L"\\valid.md";
    const std::wstring bad_utf8_w = docs + L"\\bad.md";
    const std::wstring missing_w = docs + L"\\gone.md";
    REQUIRE(write_file_bytes(valid_w, "Valid UTF-8"));
    REQUIRE(write_file_bytes(bad_utf8_w, std::string("\xFF\xFE\x80", 3)));

    const auto valid_u8 = wide_to_utf8(valid_w);
    const auto bad_u8 = wide_to_utf8(bad_utf8_w);
    const auto missing_u8 = wide_to_utf8(missing_w);
    REQUIRE(valid_u8.has_value() && bad_u8.has_value() && missing_u8.has_value());

    // Build an alternate-case / forward-slash duplicate of valid_u8.
    std::string dup_valid_u8 = *valid_u8;
    for (char& c : dup_valid_u8) {
        if (c == '\\') {
            c = '/';
        } else if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }

    SessionSnapshot snap{};
    snap.next_note_id = 15;
    snap.active_note_id = 5;  // points to pruned invalid UTF-8 note
    snap.opened_notes.push_back(OpenedNoteEntry{4, *valid_u8});
    snap.opened_notes.push_back(OpenedNoteEntry{5, *bad_u8});
    snap.opened_notes.push_back(OpenedNoteEntry{6, *missing_u8});
    snap.opened_notes.push_back(OpenedNoteEntry{8, dup_valid_u8});

    AppCoordinator coord{make_temp_services(appdata)};
    std::vector<std::string> warnings;
    coord.hydrate_session_notes(snap, &warnings);

    CHECK_EQ(coord.store().notes().size(), std::size_t{2});
    CHECK(coord.store().find(4) != nullptr);
    CHECK(coord.store().find(5) == nullptr);
    CHECK(coord.store().find(8) == nullptr);

    const NoteRecord* missing_rec = coord.store().find(6);
    REQUIRE(missing_rec != nullptr);
    CHECK(missing_rec->sync.missing);
    CHECK(!missing_rec->sync.dirty);
    CHECK_EQ(coord.active_note_id(), NoteId{4});
    CHECK(warnings.size() >= 2);

    // Empty snapshot falls back to first-launch default temporary note.
    SessionSnapshot empty_snap{};
    coord.hydrate_session_notes(empty_snap, nullptr);
    CHECK_EQ(coord.store().notes().size(), std::size_t{1});
    CHECK_EQ(coord.store().notes()[0].kind, NoteKind::Temporary);
    CHECK_EQ(coord.active_note_id(), coord.store().notes()[0].id);
}

TEST(Slice34_Coordinator, TempNoteLifecyclePersistsFilesAndManifest) {
    ScopedTempDir tmp(L"S34_TempLife");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_temp_services(appdata)};
    const NoteId id = coord.create_temporary_note();
    REQUIRE(id != kInvalidNoteId);
    CHECK_EQ(coord.active_note_id(), id);

    const std::uint64_t rev = coord.edit_note_body(id, "# Hello\r\nWorld");
    CHECK(rev > 0);
    CHECK(coord.has_pending_temp_saves());
    const std::wstring temp_file =
        appdata + L"\\temp\\" + std::to_wstring(id) + L".md";
    const auto disk_before_flush = read_file_bytes(temp_file);
    REQUIRE(disk_before_flush.has_value());
    CHECK_EQ(*disk_before_flush, std::string(""));
    CHECK(coord.flush_pending_temp_saves());
    CHECK(!coord.has_pending_temp_saves());
    CHECK(coord.rename_temporary_note(id, "My Scratch.md"));

    // Verify temp/<id>.md and session.ini exist and round-trip cleanly.
    const auto disk_temp = read_file_bytes(temp_file);
    REQUIRE(disk_temp.has_value());
    CHECK_EQ(*disk_temp, std::string("# Hello\r\nWorld"));

    // Reload into a fresh coordinator from disk.
    AppCoordinator reloaded{make_temp_services(appdata)};
    const auto load_res = reloaded.load_and_hydrate_session();
    CHECK_EQ(load_res.status, pin_notes::core::SessionLoadStatus::Ok);
    const NoteRecord* loaded_rec = reloaded.store().find(id);
    REQUIRE(loaded_rec != nullptr);
    CHECK_EQ(loaded_rec->title, std::string("My Scratch.md"));
    CHECK_EQ(loaded_rec->body, std::string("# Hello\r\nWorld"));

    // Delete temp note and verify temp file removal & real pop-out close lifecycle.
    REQUIRE(coord.init_graphics());
    REQUIRE(coord.open_or_focus_popout(id, nullptr, false) != nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{1});
    CHECK(coord.delete_temporary_note(id));
    CHECK(coord.find_popout(id) == nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{0});
    CHECK(!read_file_bytes(temp_file).has_value());
}

TEST(Slice34_Coordinator, OpenFileDeduplicatesAndPreservesBomAndEolOnSave) {
    ScopedTempDir tmp(L"S34_OpenSave");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring file_w = docs + L"\\bom_crlf.md";
    REQUIRE(write_file_bytes(file_w, "\xEF\xBB\xBFLine A\r\nLine B\r\n"));
    const auto file_u8 = wide_to_utf8(file_w);
    REQUIRE(file_u8.has_value());

    std::uint64_t clock_ms = 1000;
    AppCoordinator coord{make_temp_services(appdata, &clock_ms)};

    const auto open1 = coord.open_file_from_path(*file_u8);
    CHECK_EQ(open1.status, OpenFileStatus::Ok);
    REQUIRE(open1.note_id != kInvalidNoteId);

    // Re-opening with different casing/slashes deduplicates.
    std::string alt_path = *file_u8;
    for (char& c : alt_path) {
        if (c == '\\') {
            c = '/';
        } else if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    const auto open2 = coord.open_file_from_path(alt_path);
    CHECK_EQ(open2.status, OpenFileStatus::AlreadyOpen);
    CHECK_EQ(open2.note_id, open1.note_id);
    CHECK_EQ(coord.store().notes().size(), std::size_t{1});

    // Edit & save preserves UTF-8 BOM + CRLF.
    CHECK(coord.edit_note_body(open1.note_id, "Line A\r\nLine C\r\n") > 0);
    const auto save_res = coord.save_note(open1.note_id);
    CHECK_EQ(save_res.status, SaveNoteStatus::Saved);

    const auto saved_bytes = read_file_bytes(file_w);
    REQUIRE(saved_bytes.has_value());
    CHECK_EQ(*saved_bytes, std::string("\xEF\xBB\xBFLine A\r\nLine C\r\n"));

    const NoteRecord* rec = coord.store().find(open1.note_id);
    REQUIRE(rec != nullptr);
    CHECK(rec->sync.is_clean());
}

TEST(Slice34_Coordinator, CheckboxTogglePolicyCoversAllFourStates) {
    ScopedTempDir tmp(L"S34_Checkbox");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    std::uint64_t clock_ms = 5000;
    AppCoordinator coord{make_temp_services(appdata, &clock_ms)};

    // 1. Temporary Note: auto-persists temp/<id>.md.
    const NoteId temp_id = coord.create_temporary_note();
    const std::uint64_t temp_rev = coord.edit_note_body(temp_id, "- [ ] Temp task\r\n");
    const auto temp_toggle = coord.toggle_checkbox(temp_id, temp_rev, 3);
    CHECK(temp_toggle.patched);
    CHECK_EQ(temp_toggle.action, CheckboxWriteAction::PersistTempNote);
    const auto temp_disk = read_file_bytes(appdata + L"\\temp\\" + std::to_wstring(temp_id) + L".md");
    REQUIRE(temp_disk.has_value());
    CHECK_EQ(*temp_disk, std::string("- [x] Temp task\r\n"));

    // 2. Clean Opened Note: writes directly to disk preserving BOM/LF and suppresses self-write.
    const std::wstring clean_w = docs + L"\\clean.md";
    REQUIRE(write_file_bytes(clean_w, "\xEF\xBB\xBF- [ ] Clean task\n"));
    const auto clean_u8 = wide_to_utf8(clean_w);
    REQUIRE(clean_u8.has_value());
    const auto open_clean = coord.open_file_from_path(*clean_u8);
    REQUIRE(open_clean.status == OpenFileStatus::Ok);

    const NoteRecord* clean_rec = coord.store().find(open_clean.note_id);
    REQUIRE(clean_rec != nullptr);
    const std::string clean_key = clean_rec->canonical_key;
    const auto clean_toggle =
        coord.toggle_checkbox(open_clean.note_id, clean_rec->content_revision, 3);
    CHECK(clean_toggle.patched);
    CHECK_EQ(clean_toggle.action, CheckboxWriteAction::WriteOpenedNoteToDisk);

    const auto clean_disk = read_file_bytes(clean_w);
    REQUIRE(clean_disk.has_value());
    CHECK_EQ(*clean_disk, std::string("\xEF\xBB\xBF- [x] Clean task\n"));

    // Watcher event immediately after self-write must be suppressed (no revision bump).
    const std::uint64_t rev_after_toggle = coord.store().find(open_clean.note_id)->content_revision;
    clock_ms += 100;
    const std::vector<std::string> keys = {clean_key};
    (void)coord.process_dirty_keys(keys, clock_ms);
    CHECK_EQ(coord.store().find(open_clean.note_id)->content_revision, rev_after_toggle);

    // 3. Dirty Opened Note: in-memory ONLY, disk untouched.
    const std::uint64_t dirty_rev =
        coord.edit_note_body(open_clean.note_id, "- [ ] Dirty task\nUnsaved line\n");
    const auto dirty_toggle = coord.toggle_checkbox(open_clean.note_id, dirty_rev, 3);
    CHECK(dirty_toggle.patched);
    CHECK_EQ(dirty_toggle.action, CheckboxWriteAction::None);
    CHECK_EQ(coord.store().find(open_clean.note_id)->body,
             std::string("- [x] Dirty task\nUnsaved line\n"));
    // Disk still has the prior clean toggle contents.
    const auto clean_disk_after_dirty = read_file_bytes(clean_w);
    REQUIRE(clean_disk_after_dirty.has_value());
    CHECK_EQ(*clean_disk_after_dirty, std::string("\xEF\xBB\xBF- [x] Clean task\n"));

    // 4. Missing Opened Note: transitions to Dirty + Missing in memory, does NOT recreate file.
    const std::wstring miss_w = docs + L"\\missing_cb.md";
    REQUIRE(write_file_bytes(miss_w, "- [ ] Missing task\r\n"));
    const auto miss_u8 = wide_to_utf8(miss_w);
    REQUIRE(miss_u8.has_value());
    const auto open_miss = coord.open_file_from_path(*miss_u8);
    REQUIRE(open_miss.status == OpenFileStatus::Ok);
    const std::string miss_key = coord.store().find(open_miss.note_id)->canonical_key;
    REQUIRE(::DeleteFileW(miss_w.c_str()) != FALSE);
    clock_ms += 100;
    const std::vector<std::string> miss_keys = {miss_key};
    (void)coord.process_dirty_keys(miss_keys, clock_ms);
    REQUIRE(coord.store().find(open_miss.note_id)->sync.missing);

    const std::uint64_t miss_rev = coord.store().find(open_miss.note_id)->content_revision;
    const auto miss_toggle = coord.toggle_checkbox(open_miss.note_id, miss_rev, 3);
    CHECK(miss_toggle.patched);
    CHECK_EQ(miss_toggle.action, CheckboxWriteAction::None);
    CHECK(coord.store().find(open_miss.note_id)->sync.dirty);
    CHECK(coord.store().find(open_miss.note_id)->sync.missing);
    CHECK(!read_file_bytes(miss_w).has_value());
}

TEST(Slice34_Coordinator, SaveNoteAsPromotesTempEvictsCollisionAndDetectsGoneParent) {
    ScopedTempDir tmp(L"S34_SaveAs");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    const std::wstring sub = tmp.create_subdir(L"ephemeral");
    REQUIRE(!appdata.empty() && !docs.empty() && !sub.empty());

    AppCoordinator coord{make_temp_services(appdata)};
    REQUIRE(coord.init_graphics());

    // Promote Temp Note to .txt via save_note_as -> deletes obsolete temp file & updates format.
    const NoteId temp_id = coord.create_temporary_note();
    (void)coord.edit_note_body(temp_id, "Promoted text");
    const std::wstring temp_file = appdata + L"\\temp\\" + std::to_wstring(temp_id) + L".md";
    REQUIRE(read_file_bytes(temp_file).has_value());

    const std::wstring dest_txt_w = docs + L"\\promoted.txt";
    const auto dest_txt_u8 = wide_to_utf8(dest_txt_w);
    REQUIRE(dest_txt_u8.has_value());

    const auto promote_res = coord.save_note_as(temp_id, *dest_txt_u8);
    CHECK(promote_res.ok);
    CHECK_EQ(promote_res.commit.surviving_id, temp_id);
    CHECK(promote_res.commit.format_changed);
    CHECK_EQ(promote_res.commit.obsolete_temp_file_id, temp_id);
    CHECK(!read_file_bytes(temp_file).has_value());
    const auto promoted_fmt = coord.store().effective_format(temp_id);
    REQUIRE(promoted_fmt.has_value());
    CHECK_EQ(*promoted_fmt, NoteFormat::PlainText);
    const auto promoted_disk = read_file_bytes(dest_txt_w);
    REQUIRE(promoted_disk.has_value());
    CHECK_EQ(*promoted_disk, std::string("Promoted text"));

    // Open a second note and Save As onto dest_txt_w -> evicts temp_id.
    const std::wstring other_w = docs + L"\\other.md";
    REQUIRE(write_file_bytes(other_w, "Other content"));
    const auto other_u8 = wide_to_utf8(other_w);
    REQUIRE(other_u8.has_value());
    const auto open_other = coord.open_file_from_path(*other_u8);
    REQUIRE(open_other.status == OpenFileStatus::Ok);

    // Open a hidden pop-out for temp_id, then Save As other.md onto dest_txt_w -> evicts temp_id
    // and closes its live pop-out window.
    REQUIRE(coord.open_or_focus_popout(temp_id, nullptr, false) != nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{1});

    const auto collide_res = coord.save_note_as(open_other.note_id, *dest_txt_u8);
    CHECK(collide_res.ok);
    CHECK_EQ(collide_res.commit.evicted_id, temp_id);
    CHECK(coord.find_popout(temp_id) == nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{0});
    CHECK(coord.store().find(temp_id) == nullptr);
    const auto overwritten_disk = read_file_bytes(dest_txt_w);
    REQUIRE(overwritten_disk.has_value());
    CHECK_EQ(*overwritten_disk, std::string("Other content"));

    // Missing note whose parent directory is deleted returns NeedsSaveAs on save_note.
    const std::wstring gone_w = sub + L"\\gone.md";
    REQUIRE(write_file_bytes(gone_w, "Ephemeral"));
    const auto gone_u8 = wide_to_utf8(gone_w);
    REQUIRE(gone_u8.has_value());
    const auto open_gone = coord.open_file_from_path(*gone_u8);
    REQUIRE(open_gone.status == OpenFileStatus::Ok);
    REQUIRE(::DeleteFileW(gone_w.c_str()) != FALSE);
    REQUIRE(::RemoveDirectoryW(sub.c_str()) != FALSE);
    (void)coord.edit_note_body(open_gone.note_id, "Updated");

    const auto save_gone = coord.save_note(open_gone.note_id);
    CHECK_EQ(save_gone.status, SaveNoteStatus::NeedsSaveAs);
}

TEST(Slice34_Coordinator, ExternalSyncCleanAutoReloadAndDirtyConflictResolution) {
    ScopedTempDir tmp(L"S34_ExtSync");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring file_w = docs + L"\\synced.md";
    REQUIRE(write_file_bytes(file_w, "Initial"));
    const auto file_u8 = wide_to_utf8(file_w);
    REQUIRE(file_u8.has_value());

    std::uint64_t clock_ms = 10000;
    AppCoordinator coord{make_temp_services(appdata, &clock_ms)};
    const auto opened = coord.open_file_from_path(*file_u8);
    REQUIRE(opened.status == OpenFileStatus::Ok);
    const std::string key = coord.store().find(opened.note_id)->canonical_key;
    const std::vector<std::string> keys = {key};

    // Clean note modified externally -> auto-reload.
    REQUIRE(write_file_bytes(file_w, "External v2"));
    clock_ms += 500;
    (void)coord.process_dirty_keys(keys, clock_ms);
    CHECK_EQ(coord.store().find(opened.note_id)->body, std::string("External v2"));
    CHECK(coord.store().find(opened.note_id)->sync.is_clean());

    // Dirty note modified externally -> preserves local edits & sets conflict banner.
    (void)coord.edit_note_body(opened.note_id, "Local unsaved");
    REQUIRE(write_file_bytes(file_w, "External v3"));
    clock_ms += 500;
    (void)coord.process_dirty_keys(keys, clock_ms);
    CHECK_EQ(coord.store().find(opened.note_id)->body, std::string("Local unsaved"));
    CHECK(coord.store().find(opened.note_id)->sync.dirty);
    CHECK(coord.store().find(opened.note_id)->sync.external_change_pending);

    // Keep local edits clears banner while remaining dirty.
    CHECK(coord.keep_local_edits(opened.note_id));
    CHECK(coord.store().find(opened.note_id)->sync.dirty);
    CHECK(!coord.store().find(opened.note_id)->sync.external_change_pending);

    // Reload from disk discards local edits and restores clean state.
    CHECK(coord.reload_note_from_disk(opened.note_id));
    CHECK_EQ(coord.store().find(opened.note_id)->body, std::string("External v3"));
    CHECK(coord.store().find(opened.note_id)->sync.is_clean());
}

TEST(Slice34_Coordinator, StartupToggleFailureTriggersDec014AlertWithoutTouchingRegistry) {
    ScopedTempDir tmp(L"S34_Startup");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    bool setter_called = false;
    bool alert_shown = false;
    std::wstring alert_title;
    std::wstring alert_msg;

    CoordinatorServices svc = make_temp_services(appdata);
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [&](bool enabled, std::wstring_view) {
        setter_called = true;
        CHECK(enabled);
        return false;  // Simulate GPO/registry policy block
    };
    svc.show_message_box = [&](HWND, std::wstring_view title, std::wstring_view msg, UINT) {
        alert_shown = true;
        alert_title.assign(title);
        alert_msg.assign(msg);
    };

    AppCoordinator coord{std::move(svc)};
    CHECK(!coord.toggle_run_on_startup(nullptr));
    CHECK(setter_called);
    CHECK(alert_shown);
    CHECK(alert_title == pin_notes::ui::kDefaultStartupPolicyBlockedTitle);
    CHECK(alert_msg == pin_notes::ui::kDefaultStartupPolicyBlockedMessage);
}

TEST(Slice34_Coordinator, CorruptAndUnsupportedVersionSessionDoesNotClobberDisk) {
    // 1. Unsupported format_version must preserve existing session.ini and temp/1.md untouched.
    {
        ScopedTempDir tmp(L"S34_UnsupVer");
        REQUIRE(tmp.valid());
        const std::wstring appdata = tmp.create_subdir(L"appdata");
        const std::wstring temp_dir = tmp.create_subdir(L"appdata\\temp");
        REQUIRE(!appdata.empty() && !temp_dir.empty());

        const std::wstring ini_w = appdata + L"\\session.ini";
        const std::wstring t1_w = temp_dir + L"\\1.md";
        const std::string orig_ini = "format_version=99\nnext_note_id=5\n";
        const std::string orig_t1 = "Important future temp note";
        REQUIRE(write_file_bytes(ini_w, orig_ini));
        REQUIRE(write_file_bytes(t1_w, orig_t1));

        AppCoordinator coord{make_temp_services(appdata)};
        const auto res = coord.load_and_hydrate_session();
        CHECK_EQ(res.status, pin_notes::core::SessionLoadStatus::UnsupportedVersion);
        CHECK_EQ(coord.store().notes().size(), std::size_t{1});

        const auto ini_after = read_file_bytes(ini_w);
        const auto t1_after = read_file_bytes(t1_w);
        REQUIRE(ini_after.has_value() && t1_after.has_value());
        CHECK_EQ(*ini_after, orig_ini);
        CHECK_EQ(*t1_after, orig_t1);
    }

    // 2. Corrupt session.ini must also preserve existing files on disk untouched.
    {
        ScopedTempDir tmp(L"S34_CorruptIni");
        REQUIRE(tmp.valid());
        const std::wstring appdata = tmp.create_subdir(L"appdata");
        const std::wstring temp_dir = tmp.create_subdir(L"appdata\\temp");
        REQUIRE(!appdata.empty() && !temp_dir.empty());

        const std::wstring ini_w = appdata + L"\\session.ini";
        const std::wstring t1_w = temp_dir + L"\\1.md";
        const std::string orig_ini("\xFF\xFE\x00\x01corrupt", 11);
        const std::string orig_t1 = "Pre-existing temp 1";
        REQUIRE(write_file_bytes(ini_w, orig_ini));
        REQUIRE(write_file_bytes(t1_w, orig_t1));

        AppCoordinator coord{make_temp_services(appdata)};
        const auto res = coord.load_and_hydrate_session();
        CHECK_EQ(res.status, pin_notes::core::SessionLoadStatus::Corrupt);
        CHECK_EQ(coord.store().notes().size(), std::size_t{1});

        const auto ini_after = read_file_bytes(ini_w);
        const auto t1_after = read_file_bytes(t1_w);
        REQUIRE(ini_after.has_value() && t1_after.has_value());
        CHECK_EQ(*ini_after, orig_ini);
        CHECK_EQ(*t1_after, orig_t1);
    }
}

TEST(Slice34_Coordinator, ParentDirectoryExistsHandlesExtendedLengthDriveRoot) {
    const auto p1 = pin_notes::platform::parent_directory_wide(L"\\\\?\\C:\\note.md");
    REQUIRE(p1.has_value());
    CHECK(*p1 == L"\\\\?\\C:\\");
    CHECK(AppCoordinator::parent_directory_exists(L"\\\\?\\C:\\note.md"));

    const auto p2 = pin_notes::platform::parent_directory_wide(L"C:\\note.md");
    REQUIRE(p2.has_value());
    CHECK(*p2 == L"C:\\");
    CHECK(AppCoordinator::parent_directory_exists(L"C:\\note.md"));

    const auto p3 = pin_notes::platform::parent_directory_wide(L"\\\\?\\UNC\\srv\\share\\note.md");
    REQUIRE(p3.has_value());
    CHECK(*p3 == L"\\\\?\\UNC\\srv\\share\\");

    CHECK(!pin_notes::platform::parent_directory_wide(L"C:\\dir\\trailing\\").has_value());
    CHECK(!AppCoordinator::parent_directory_exists(L"C:\\dir\\trailing\\"));
}
