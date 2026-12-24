#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/NoteDialogActions.hpp"
#include "ui/PopOutWindow.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

using pin_notes::core::NoteId;
using pin_notes::core::NoteKind;
using pin_notes::core::NoteRecord;
using pin_notes::core::SessionIO;
using pin_notes::core::SessionLoadStatus;
using pin_notes::core::kInvalidNoteId;
using pin_notes::core::kSessionManifestRelPath;
using pin_notes::core::temp_note_rel_path;
using pin_notes::platform::make_session_io;
using pin_notes::platform::read_file_bytes;
using pin_notes::platform::wide_to_utf8;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::MainWindow;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::SaveDialogCallbacks;
using pin_notes::ui::execute_save_note_action;
using pin_notes::ui::execute_save_note_as_action;
using pin_notes::ui::format_save_error_message;
using pin_notes::ui::kSessionManifestBackupRelPath;
using pin_notes::ui::kTempAutoSaveDebounceMs;

struct CountingSessionIO {
    SessionIO inner{};
    std::unordered_map<std::string, int> write_counts;
    bool fail_temp_writes = false;
    bool fail_manifest_read_after_first = false;
    int manifest_read_count = 0;

    SessionIO make_io() {
        SessionIO io{};
        io.read_bytes = [this](std::string_view rel_path) -> std::optional<std::string> {
            if (rel_path == kSessionManifestRelPath) {
                ++manifest_read_count;
                if (fail_manifest_read_after_first && manifest_read_count > 1) {
                    return std::nullopt;
                }
            }
            return inner.read_bytes(rel_path);
        };
        io.write_atomic = [this](std::string_view rel_path, std::string_view bytes) -> bool {
            if (fail_temp_writes && rel_path.starts_with("temp/")) {
                return false;
            }
            ++write_counts[std::string(rel_path)];
            return inner.write_atomic(rel_path, bytes);
        };
        io.remove = [this](std::string_view rel_path) -> bool {
            return inner.remove(rel_path);
        };
        return io;
    }

    int writes_for(std::string_view rel_path) const {
        const auto it = write_counts.find(std::string(rel_path));
        return (it != write_counts.end()) ? it->second : 0;
    }
};

CoordinatorServices make_sandboxed_services(SessionIO io) {
    CoordinatorServices svc{};
    svc.session_io = std::move(io);
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\Sandbox\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    svc.open_hyperlink = [](std::string_view) { return true; };
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    return svc;
}

void drain_wm_quit() {
    MSG msg{};
    while (::PeekMessageW(&msg, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE) != FALSE) {
    }
}

}  // namespace

TEST(PolishB_TempAutoSave, DeferredCoalescedWriteAndRetryOnFailure) {
    CHECK_EQ(kTempAutoSaveDebounceMs, UINT{400});

    ScopedTempDir tmp(L"PolishB_Coalesce");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    CountingSessionIO counter{};
    counter.inner = make_session_io(appdata);
    AppCoordinator coord{make_sandboxed_services(counter.make_io())};

    const NoteId id = coord.create_temporary_note();
    REQUIRE(id != kInvalidNoteId);
    const std::string rel = temp_note_rel_path(id);
    const int writes_after_create = counter.writes_for(rel);
    CHECK(!coord.has_pending_temp_saves());

    // Rapid multi-edit updates NoteStore immediately without writing temp/<id>.md yet.
    CHECK(coord.edit_note_body(id, "Draft 1") > 0u);
    CHECK(coord.edit_note_body(id, "Draft 2") > 0u);
    CHECK(coord.edit_note_body(id, "Draft 3\r\nFinal") > 0u);

    const NoteRecord* rec = coord.store().find(id);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->body, std::string("Draft 3\r\nFinal"));
    CHECK(coord.has_pending_temp_saves());
    CHECK_EQ(counter.writes_for(rel), writes_after_create);

    const std::wstring temp_file = appdata + L"\\temp\\" + std::to_wstring(id) + L".md";
    const auto disk_before_flush = read_file_bytes(temp_file);
    REQUIRE(disk_before_flush.has_value());
    CHECK_EQ(*disk_before_flush, std::string(""));

    // Simulate failed flush: ID stays pending so a subsequent flush can retry cleanly.
    counter.fail_temp_writes = true;
    CHECK(!coord.flush_pending_temp_saves());
    CHECK(coord.has_pending_temp_saves());

    // Retry succeeds and coalesces all 3 edits into a single atomic write.
    counter.fail_temp_writes = false;
    CHECK(coord.flush_pending_temp_saves());
    CHECK(!coord.has_pending_temp_saves());
    CHECK_EQ(counter.writes_for(rel), writes_after_create + 1);

    const auto disk_after_flush = read_file_bytes(temp_file);
    REQUIRE(disk_after_flush.has_value());
    CHECK_EQ(*disk_after_flush, std::string("Draft 3\r\nFinal"));
}

TEST(PolishB_TempAutoSave, DeletePromoteAndCheckboxClearPendingWithoutResurrection) {
    ScopedTempDir tmp(L"PolishB_NoResurrect");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    CountingSessionIO counter{};
    counter.inner = make_session_io(appdata);
    AppCoordinator coord{make_sandboxed_services(counter.make_io())};

    // 1. Delete pending temp note: flush must never resurrect temp/<id>.md.
    const NoteId del_id = coord.create_temporary_note();
    REQUIRE(del_id != kInvalidNoteId);
    CHECK(coord.edit_note_body(del_id, "About to be deleted") > 0u);
    CHECK(coord.has_pending_temp_saves());

    CHECK(coord.delete_temporary_note(del_id));
    CHECK(!coord.has_pending_temp_saves());
    CHECK(coord.flush_pending_temp_saves());
    const std::wstring del_file = appdata + L"\\temp\\" + std::to_wstring(del_id) + L".md";
    CHECK(!read_file_bytes(del_file).has_value());

    // 2. Promote pending temp note via Save As: flush must never resurrect temp/<id>.md.
    const NoteId promo_id = coord.create_temporary_note();
    REQUIRE(promo_id != kInvalidNoteId);
    CHECK(coord.edit_note_body(promo_id, "Promoted body") > 0u);
    CHECK(coord.has_pending_temp_saves());

    const std::wstring promo_dest_w = docs + L"\\promoted.md";
    const auto promo_dest_u8 = wide_to_utf8(promo_dest_w);
    REQUIRE(promo_dest_u8.has_value());

    const auto save_as_res = coord.save_note_as(promo_id, *promo_dest_u8);
    CHECK(save_as_res.ok);
    CHECK(!coord.has_pending_temp_saves());
    CHECK(coord.flush_pending_temp_saves());

    const std::wstring promo_temp_file = appdata + L"\\temp\\" + std::to_wstring(promo_id) + L".md";
    CHECK(!read_file_bytes(promo_temp_file).has_value());
    const auto promo_disk = read_file_bytes(promo_dest_w);
    REQUIRE(promo_disk.has_value());
    CHECK_EQ(*promo_disk, std::string("Promoted body"));

    // 3. Checkbox toggle on temp note persists immediately and clears pending ID.
    const NoteId cb_id = coord.create_temporary_note();
    REQUIRE(cb_id != kInvalidNoteId);
    const std::uint64_t rev = coord.edit_note_body(cb_id, "- [ ] Task item\r\n");
    REQUIRE(rev > 0u);
    CHECK(coord.has_pending_temp_saves());

    const auto toggle = coord.toggle_checkbox(cb_id, rev, 3);
    CHECK(toggle.patched);
    CHECK(!coord.has_pending_temp_saves());
    const std::wstring cb_file = appdata + L"\\temp\\" + std::to_wstring(cb_id) + L".md";
    const auto cb_disk = read_file_bytes(cb_file);
    REQUIRE(cb_disk.has_value());
    CHECK_EQ(*cb_disk, std::string("- [x] Task item\r\n"));
}

TEST(PolishB_TempAutoSave, FlushTriggersTimerSwitchDeactivateManifestAndQuit) {
    ScopedTempDir tmp(L"PolishB_Triggers");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    CountingSessionIO counter{};
    counter.inner = make_session_io(appdata);
    AppCoordinator coord{make_sandboxed_services(counter.make_io())};
    REQUIRE(coord.init_graphics());

    const NoteId id1 = coord.create_temporary_note();
    const NoteId id2 = coord.create_temporary_note();
    REQUIRE(id1 != kInvalidNoteId && id2 != kInvalidNoteId);

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    main_win.select_note(id1);

    const std::wstring f1 = appdata + L"\\temp\\" + std::to_wstring(id1) + L".md";
    const std::wstring f2 = appdata + L"\\temp\\" + std::to_wstring(id2) + L".md";

    // Trigger 1: MainWindow kTempAutoSaveTimerId WM_TIMER tick.
    CHECK(coord.edit_note_body(id1, "Timer flushed") > 0u);
    CHECK(coord.has_pending_temp_saves());
    ::SendMessageW(main_win.hwnd(), WM_TIMER, MainWindow::kTempAutoSaveTimerId, 0);
    CHECK(!coord.has_pending_temp_saves());
    CHECK_EQ(read_file_bytes(f1).value_or(""), std::string("Timer flushed"));

    // Trigger 2: Switching active note via MainWindow::select_note / set_active_note_id.
    CHECK(coord.edit_note_body(id1, "Switch flushed") > 0u);
    CHECK(coord.has_pending_temp_saves());
    main_win.select_note(id2);
    CHECK(!coord.has_pending_temp_saves());
    CHECK_EQ(read_file_bytes(f1).value_or(""), std::string("Switch flushed"));

    // Trigger 3: MainWindow WM_ACTIVATE(WA_INACTIVE).
    CHECK(coord.edit_note_body(id2, "Main deactivate flushed") > 0u);
    CHECK(coord.has_pending_temp_saves());
    ::SendMessageW(main_win.hwnd(), WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 0), 0);
    CHECK(!coord.has_pending_temp_saves());
    CHECK_EQ(read_file_bytes(f2).value_or(""), std::string("Main deactivate flushed"));

    // Trigger 4: PopOutWindow WM_ACTIVATE(WA_INACTIVE).
    PopOutWindow* pop = coord.open_or_focus_popout(id1, nullptr, false);
    REQUIRE(pop != nullptr && pop->hwnd() != nullptr);
    CHECK(coord.edit_note_body(id1, "PopOut deactivate flushed") > 0u);
    CHECK(coord.has_pending_temp_saves());
    ::SendMessageW(pop->hwnd(), WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 0), 0);
    CHECK(!coord.has_pending_temp_saves());
    CHECK_EQ(read_file_bytes(f1).value_or(""), std::string("PopOut deactivate flushed"));

    // Trigger 5: save_session_manifest() flushes pending temp saves.
    CHECK(coord.edit_note_body(id2, "Manifest flushed") > 0u);
    CHECK(coord.has_pending_temp_saves());
    CHECK(coord.save_session_manifest().ok);
    CHECK(!coord.has_pending_temp_saves());
    CHECK_EQ(read_file_bytes(f2).value_or(""), std::string("Manifest flushed"));

    // Trigger 6: prepare_for_quit() flushes pending temp saves before shutdown.
    CHECK(coord.edit_note_body(id1, "Quit flushed") > 0u);
    CHECK(coord.has_pending_temp_saves());
    coord.prepare_for_quit();
    CHECK(!coord.has_pending_temp_saves());
    CHECK_EQ(read_file_bytes(f1).value_or(""), std::string("Quit flushed"));

    main_win.destroy();
    drain_wm_quit();
}

TEST(PolishB_ManifestBackup, CorruptAndUnsupportedVersionBackUpOnceBeforeFirstSave) {
    CHECK_EQ(kSessionManifestBackupRelPath, std::string_view("session.ini.bak"));

    // Case 1: Corrupt session.ini
    {
        ScopedTempDir tmp(L"PolishB_CorruptBak");
        REQUIRE(tmp.valid());
        const std::wstring appdata = tmp.create_subdir(L"appdata");
        REQUIRE(!appdata.empty());

        const std::wstring ini_w = appdata + L"\\session.ini";
        const std::wstring bak_w = appdata + L"\\session.ini.bak";
        const std::string orig_corrupt("\xFF\xFE\x00\x01corrupt-session-bytes", 25);
        REQUIRE(write_file_bytes(ini_w, orig_corrupt));

        AppCoordinator coord{make_sandboxed_services(make_session_io(appdata))};
        const auto load_res = coord.load_and_hydrate_session();
        CHECK_EQ(load_res.status, SessionLoadStatus::Corrupt);

        // Startup must NOT clobber session.ini and must NOT create session.ini.bak yet.
        CHECK_EQ(read_file_bytes(ini_w).value_or(""), orig_corrupt);
        CHECK(!read_file_bytes(bak_w).has_value());

        // First save_session_manifest backs up exact original corrupt bytes to session.ini.bak.
        REQUIRE(coord.save_session_manifest().ok);
        const auto bak_after_first = read_file_bytes(bak_w);
        REQUIRE(bak_after_first.has_value());
        CHECK_EQ(*bak_after_first, orig_corrupt);

        const auto ini_after_first = read_file_bytes(ini_w);
        REQUIRE(ini_after_first.has_value());
        CHECK(*ini_after_first != orig_corrupt);

        // Second save_session_manifest must NOT overwrite session.ini.bak with the new manifest.
        REQUIRE(coord.save_session_manifest().ok);
        const auto bak_after_second = read_file_bytes(bak_w);
        REQUIRE(bak_after_second.has_value());
        CHECK_EQ(*bak_after_second, orig_corrupt);
    }

    // Case 2: UnsupportedVersion session.ini + reset on subsequent normal Ok load.
    {
        ScopedTempDir tmp(L"PolishB_UnsupBak");
        REQUIRE(tmp.valid());
        const std::wstring appdata = tmp.create_subdir(L"appdata");
        REQUIRE(!appdata.empty());

        const std::wstring ini_w = appdata + L"\\session.ini";
        const std::wstring bak_w = appdata + L"\\session.ini.bak";
        const std::string orig_future = "format_version=99\nnext_note_id=12\n";
        REQUIRE(write_file_bytes(ini_w, orig_future));

        AppCoordinator coord{make_sandboxed_services(make_session_io(appdata))};
        const auto load_res = coord.load_and_hydrate_session();
        CHECK_EQ(load_res.status, SessionLoadStatus::UnsupportedVersion);
        CHECK_EQ(read_file_bytes(ini_w).value_or(""), orig_future);
        CHECK(!read_file_bytes(bak_w).has_value());

        REQUIRE(coord.save_session_manifest().ok);
        CHECK_EQ(read_file_bytes(bak_w).value_or(""), orig_future);

        // Second save preserves original future manifest in .bak.
        REQUIRE(coord.save_session_manifest().ok);
        CHECK_EQ(read_file_bytes(bak_w).value_or(""), orig_future);

        // Subsequent normal Ok load clears backup state and never clobbers .bak on save.
        const auto ok_res = coord.load_and_hydrate_session();
        CHECK_EQ(ok_res.status, SessionLoadStatus::Ok);
        REQUIRE(coord.save_session_manifest().ok);
        CHECK_EQ(read_file_bytes(bak_w).value_or(""), orig_future);
    }

    // Case 3: Unreadable session.ini on backup capture skips backup gracefully without crashing.
    {
        ScopedTempDir tmp(L"PolishB_UnreadableBak");
        REQUIRE(tmp.valid());
        const std::wstring appdata = tmp.create_subdir(L"appdata");
        REQUIRE(!appdata.empty());

        const std::wstring ini_w = appdata + L"\\session.ini";
        const std::wstring bak_w = appdata + L"\\session.ini.bak";
        REQUIRE(write_file_bytes(ini_w, "format_version=99\n"));

        CountingSessionIO counter{};
        counter.inner = make_session_io(appdata);
        counter.fail_manifest_read_after_first = true;
        AppCoordinator coord{make_sandboxed_services(counter.make_io())};

        const auto load_res = coord.load_and_hydrate_session();
        CHECK_EQ(load_res.status, SessionLoadStatus::UnsupportedVersion);
        REQUIRE(coord.save_session_manifest().ok);
        CHECK(!read_file_bytes(bak_w).has_value());
    }
}

TEST(PolishB_InlineRenameScroll, LeftPanelMouseWheelCommitsActiveInlineRename) {
    ScopedTempDir tmp(L"PolishB_RenameScroll");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_sandboxed_services(make_session_io(appdata))};
    REQUIRE(coord.init_graphics());

    NoteId first_id = kInvalidNoteId;
    for (int i = 0; i < 20; ++i) {
        const NoteId id = coord.create_temporary_note();
        REQUIRE(id != kInvalidNoteId);
        if (first_id == kInvalidNoteId) {
            first_id = id;
        }
    }

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    ::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, 960, 420,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    // Begin inline rename and modify text.
    main_win.begin_inline_rename(first_id);
    REQUIRE(main_win.rename_edit_hwnd() != nullptr);
    CHECK_EQ(main_win.renaming_note_id(), first_id);
    ::SetWindowTextW(main_win.rename_edit_hwnd(), L"Scrolled Commit.md");

    // Send WM_MOUSEWHEEL targeting the Left Panel list area.
    const RECT list_rc = main_win.left_list_rect_px();
    REQUIRE(list_rc.right > list_rc.left && list_rc.bottom > list_rc.top);
    POINT pt{(list_rc.left + list_rc.right) / 2, (list_rc.top + list_rc.bottom) / 2};
    ::ClientToScreen(main_win.hwnd(), &pt);
    const LPARAM lparam = MAKELPARAM(static_cast<short>(pt.x), static_cast<short>(pt.y));
    ::SendMessageW(main_win.hwnd(), WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), lparam);

    CHECK(main_win.rename_edit_hwnd() == nullptr);
    CHECK_EQ(main_win.renaming_note_id(), kInvalidNoteId);
    const NoteRecord* rec = coord.store().find(first_id);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->title, std::string("Scrolled Commit.md"));

    // Also verify WM_MOUSEWHEEL delivered directly to rename_edit_ commits & destroys it.
    main_win.begin_inline_rename(first_id);
    REQUIRE(main_win.rename_edit_hwnd() != nullptr);
    ::SetWindowTextW(main_win.rename_edit_hwnd(), L"Direct Wheel Commit.md");
    ::SendMessageW(main_win.rename_edit_hwnd(), WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), lparam);

    CHECK(main_win.rename_edit_hwnd() == nullptr);
    CHECK_EQ(main_win.renaming_note_id(), kInvalidNoteId);
    rec = coord.store().find(first_id);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->title, std::string("Direct Wheel Commit.md"));

    main_win.destroy();
    drain_wm_quit();
}

TEST(PolishB_SaveErrorDetails, ErrorDialogsIncludeDiagnosticDetailsAndFallbackCleanlyWhenEmpty) {
    // 1. Helper boundary contract: non-empty valid UTF-8, empty, and invalid UTF-8.
    CHECK(format_save_error_message(L"Base error.", "Disk full") ==
          L"Base error.\n\nDetails: Disk full");
    CHECK(format_save_error_message(L"Base error.", "") == L"Base error.");
    CHECK(format_save_error_message(L"Base error.", std::string_view("\xFF\xFE", 2)) ==
          L"Base error.");

    // 2. End-to-end execute_save_note_action & execute_save_note_as_action error details.
    ScopedTempDir tmp(L"PolishB_ErrDetail");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    std::vector<std::wstring> messages;
    CoordinatorServices svc = make_sandboxed_services(make_session_io(appdata));
    svc.show_message_box = [&](HWND, std::wstring_view, std::wstring_view msg, UINT) {
        messages.emplace_back(msg);
    };
    AppCoordinator coord{std::move(svc)};
    REQUIRE(coord.init_graphics());

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));

    // Failing execute_save_note_action (invalid NoteId -> "Note not found").
    const SaveDialogCallbacks empty_cbs{};
    CHECK(!execute_save_note_action(main_win.hwnd(), coord, NoteId{9999}, empty_cbs));
    REQUIRE(messages.size() == std::size_t{1});
    CHECK(messages[0].find(L"Failed to save the note to disk.") != std::wstring::npos);
    CHECK(messages[0].find(L"\n\nDetails: Note not found") != std::wstring::npos);

    // Failing execute_save_note_as_action (non-existent destination directory).
    const NoteId temp_id = coord.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);
    const std::function<bool(HWND, std::wstring_view, std::wstring_view)> confirm_yes =
        [](HWND, std::wstring_view, std::wstring_view) { return true; };
    const std::wstring missing_dest = tmp.path() + L"\\no_such_dir\\out.md";
    const std::function<std::optional<std::wstring>(HWND, std::wstring_view)> pick_missing =
        [&](HWND, std::wstring_view) -> std::optional<std::wstring> { return missing_dest; };
    const SaveDialogCallbacks save_as_cbs{&confirm_yes, &pick_missing};

    CHECK(!execute_save_note_as_action(main_win.hwnd(), coord, temp_id, save_as_cbs));
    REQUIRE(messages.size() == std::size_t{2});
    CHECK(messages[1].find(L"Failed to save the note to the selected path.") != std::wstring::npos);
    CHECK(messages[1].find(L"\n\nDetails: Destination directory does not exist") !=
          std::wstring::npos);

    main_win.destroy();
    drain_wm_quit();
}

TEST(PolishB_TempAutoSave, FailedTimerTickRearmsRetryAndSucceedsOnNextTick) {
    CHECK_EQ(pin_notes::ui::kTempAutoSaveRetryMs, UINT{2000});

    ScopedTempDir tmp(L"PolishB_TimerRetry");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    CountingSessionIO counter{};
    counter.inner = make_session_io(appdata);
    AppCoordinator coord{make_sandboxed_services(counter.make_io())};
    REQUIRE(coord.init_graphics());

    const NoteId id = coord.create_temporary_note();
    REQUIRE(id != kInvalidNoteId);
    const std::wstring temp_file = appdata + L"\\temp\\" + std::to_wstring(id) + L".md";

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    main_win.select_note(id);
    CHECK(!main_win.is_temp_auto_save_timer_armed());

    // Edit arms the debounce timer.
    CHECK(coord.edit_note_body(id, "Retry me cleanly") > 0u);
    CHECK(coord.has_pending_temp_saves());
    CHECK(main_win.is_temp_auto_save_timer_armed());

    // Transient write failure on timer tick must re-arm retry timer and keep ID pending.
    counter.fail_temp_writes = true;
    ::SendMessageW(main_win.hwnd(), WM_TIMER, MainWindow::kTempAutoSaveTimerId, 0);
    CHECK(coord.has_pending_temp_saves());
    CHECK(main_win.is_temp_auto_save_timer_armed());
    CHECK_EQ(read_file_bytes(temp_file).value_or(""), std::string(""));

    // Clearing the transient fault and delivering the retry tick persists exact bytes and disarms.
    counter.fail_temp_writes = false;
    ::SendMessageW(main_win.hwnd(), WM_TIMER, MainWindow::kTempAutoSaveTimerId, 0);
    CHECK(!coord.has_pending_temp_saves());
    CHECK(!main_win.is_temp_auto_save_timer_armed());
    CHECK_EQ(read_file_bytes(temp_file).value_or(""), std::string("Retry me cleanly"));

    main_win.destroy();
    drain_wm_quit();
}

TEST(PolishB_InlineRenameScroll, FocusedRenameEditWheelRespectsLeftPanelBounds) {
    ScopedTempDir tmp(L"PolishB_RenameBounds");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_sandboxed_services(make_session_io(appdata))};
    REQUIRE(coord.init_graphics());

    NoteId first_id = kInvalidNoteId;
    for (int i = 0; i < 16; ++i) {
        const NoteId id = coord.create_temporary_note();
        REQUIRE(id != kInvalidNoteId);
        if (first_id == kInvalidNoteId) {
            first_id = id;
        }
    }
    const std::string original_title = coord.store().find(first_id)->title;

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    ::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, 960, 420,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    main_win.begin_inline_rename(first_id);
    REQUIRE(main_win.rename_edit_hwnd() != nullptr);
    ::SetWindowTextW(main_win.rename_edit_hwnd(), L"Edited In Place.md");

    // 1. WM_MOUSEWHEEL delivered directly to rename_edit_ OUTSIDE left_list_rect_px() must NOT
    //    commit or destroy the active inline rename box.
    const RECT list_rc = main_win.left_list_rect_px();
    REQUIRE(list_rc.right > list_rc.left && list_rc.bottom > list_rc.top);
    POINT outside_pt{list_rc.right + 120, (list_rc.top + list_rc.bottom) / 2};
    ::ClientToScreen(main_win.hwnd(), &outside_pt);
    const LPARAM outside_lp =
        MAKELPARAM(static_cast<short>(outside_pt.x), static_cast<short>(outside_pt.y));
    ::SendMessageW(main_win.rename_edit_hwnd(), WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA),
                   outside_lp);

    CHECK(main_win.rename_edit_hwnd() != nullptr);
    CHECK_EQ(main_win.renaming_note_id(), first_id);
    CHECK_EQ(coord.store().find(first_id)->title, original_title);

    // 2. WM_MOUSEWHEEL delivered directly to rename_edit_ INSIDE left_list_rect_px() commits
    //    and destroys rename_edit_.
    POINT inside_pt{(list_rc.left + list_rc.right) / 2, (list_rc.top + list_rc.bottom) / 2};
    ::ClientToScreen(main_win.hwnd(), &inside_pt);
    const LPARAM inside_lp =
        MAKELPARAM(static_cast<short>(inside_pt.x), static_cast<short>(inside_pt.y));
    ::SendMessageW(main_win.rename_edit_hwnd(), WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA),
                   inside_lp);

    CHECK(main_win.rename_edit_hwnd() == nullptr);
    CHECK_EQ(main_win.renaming_note_id(), kInvalidNoteId);
    CHECK_EQ(coord.store().find(first_id)->title, std::string("Edited In Place.md"));

    main_win.destroy();
    drain_wm_quit();
}

TEST(PolishB_TempAutoSave, WmEndSessionFlushesPendingDraftsOnTrueOnly) {
    ScopedTempDir tmp(L"PolishB_EndSession");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_sandboxed_services(make_session_io(appdata))};
    REQUIRE(coord.init_graphics());

    const NoteId id = coord.create_temporary_note();
    REQUIRE(id != kInvalidNoteId);
    const std::wstring temp_file = appdata + L"\\temp\\" + std::to_wstring(id) + L".md";

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    main_win.select_note(id);

    CHECK(coord.edit_note_body(id, "Draft before OS restart") > 0u);
    CHECK(coord.has_pending_temp_saves());
    CHECK_EQ(read_file_bytes(temp_file).value_or(""), std::string(""));

    // Cancelled logoff (wparam == FALSE) must leave pending draft untouched.
    ::SendMessageW(main_win.hwnd(), WM_ENDSESSION, FALSE, 0);
    CHECK(coord.has_pending_temp_saves());
    CHECK_EQ(read_file_bytes(temp_file).value_or(""), std::string(""));

    // Confirmed logoff/restart (wparam == TRUE) flushes synchronously to disk.
    ::SendMessageW(main_win.hwnd(), WM_ENDSESSION, TRUE, 0);
    CHECK(!coord.has_pending_temp_saves());
    CHECK_EQ(read_file_bytes(temp_file).value_or(""), std::string("Draft before OS restart"));

    main_win.destroy();
    drain_wm_quit();
}
