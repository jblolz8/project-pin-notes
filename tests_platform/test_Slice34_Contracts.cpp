#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/FileSyncPolicy.hpp"
#include "core/LayoutModel.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MainWindow.hpp"
#include "ui/NotePaneView.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using pin_notes::core::CheckboxWriteAction;
using pin_notes::core::LayerMode;
using pin_notes::core::MainWindowState;
using pin_notes::core::NoteId;
using pin_notes::core::NoteStore;
using pin_notes::core::OpenedNoteEntry;
using pin_notes::core::PopOutWindowState;
using pin_notes::core::RectDip;
using pin_notes::core::SessionLoadStatus;
using pin_notes::core::SessionSnapshot;
using pin_notes::core::WindowBounds;
using pin_notes::core::fnv1a_64;
using pin_notes::core::kInvalidNoteId;
using pin_notes::platform::make_session_io;
using pin_notes::platform::read_file_bytes;
using pin_notes::platform::wide_to_utf8;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::create_dwrite_factory;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::FontLoader;
using pin_notes::ui::MainWindow;
using pin_notes::ui::MainWindowDialogHooks;
using pin_notes::ui::NotePaneCallbacks;
using pin_notes::ui::NotePaneView;
using pin_notes::ui::OpenFileStatus;
using pin_notes::ui::SaveNoteStatus;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::dip_to_px;

CoordinatorServices make_sandboxed_services(const std::wstring& appdata_root,
                                            std::uint64_t& clock_ms) {
    CoordinatorServices svc{};
    svc.session_io = make_session_io(appdata_root);
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\PinNotesTest\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    svc.now_ms = [&clock_ms]() { return clock_ms; };
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    return svc;
}

void drain_wm_quit() noexcept {
    MSG msg{};
    while (::PeekMessageW(&msg, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE) != FALSE) {
    }
}

}  // namespace

TEST(Slice34_Contracts, MainWindow_CtrlW_IgnoresTempAndRespectsDirtyCancelOrSave) {
    // Arrange
    ScopedTempDir temp(L"S34_CtrlW");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());

    const std::wstring dirty_path = docs + L"\\dirty.md";
    REQUIRE(write_file_bytes(dirty_path, "\xEF\xBB\xBFInitial\r\n"));

    std::uint64_t clock_ms = 1000;
    AppCoordinator coord(make_sandboxed_services(appdata, clock_ms));
    REQUIRE(coord.init_graphics());

    const NoteId temp_id = coord.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);

    const auto open_res = coord.open_file_from_wide_path(dirty_path);
    REQUIRE(open_res.status == OpenFileStatus::Ok);
    const NoteId dirty_id = open_res.note_id;
    REQUIRE(coord.edit_note_body(dirty_id, "Updated\r\n") != std::uint64_t{0});

    MainWindow win(coord);
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));

    int choice = IDCANCEL;
    int prompt_calls = 0;
    MainWindowDialogHooks hooks{};
    hooks.prompt_save_discard_cancel = [&](HWND, std::wstring_view, std::wstring_view) {
        ++prompt_calls;
        return choice;
    };
    win.set_dialog_hooks(std::move(hooks));

    // Act & Assert 1: Ctrl+W ignores Temporary Notes without prompting.
    win.select_note(temp_id);
    CHECK(win.handle_shortcut('W', true, false));
    CHECK(coord.store().find(temp_id) != nullptr);
    CHECK_EQ(win.note_pane().note_id(), temp_id);
    CHECK_EQ(prompt_calls, 0);

    // Act & Assert 2: Ctrl+W on dirty Opened Note with IDCANCEL leaves it open and dirty.
    win.select_note(dirty_id);
    choice = IDCANCEL;
    CHECK(win.handle_shortcut('W', true, false));
    CHECK_EQ(prompt_calls, 1);
    REQUIRE(coord.store().find(dirty_id) != nullptr);
    CHECK(coord.store().find(dirty_id)->sync.dirty);

    // Act & Assert 3: Ctrl+W on dirty Opened Note with IDYES saves BOM+CRLF and closes.
    choice = IDYES;
    CHECK(win.handle_shortcut('W', true, false));
    CHECK_EQ(prompt_calls, 2);
    CHECK(coord.store().find(dirty_id) == nullptr);

    const auto disk_bytes = read_file_bytes(dirty_path);
    REQUIRE(disk_bytes.has_value());
    CHECK_EQ(*disk_bytes, std::string("\xEF\xBB\xBFUpdated\r\n"));
    CHECK_EQ(coord.active_note_id(), temp_id);

    win.destroy();
    drain_wm_quit();
}

[[maybe_unused]] static void repro_BUG002_MainWindow_CloseDeleteAndCollidingSaveAs_RebindsNotePaneToActive(
    pin_notes::test::TestContext& _ctx) {
    // Arrange
    ScopedTempDir temp(L"S34_Rebind");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());

    const std::wstring a_path = docs + L"\\a.md";
    const std::wstring b_path = docs + L"\\b.md";
    REQUIRE(write_file_bytes(a_path, "# A\r\n"));
    REQUIRE(write_file_bytes(b_path, "# B\r\n"));

    const auto b_path_u8 = wide_to_utf8(b_path);
    REQUIRE(b_path_u8.has_value());

    std::uint64_t clock_ms = 1000;
    AppCoordinator coord(make_sandboxed_services(appdata, clock_ms));
    REQUIRE(coord.init_graphics());

    const auto open_a = coord.open_file_from_wide_path(a_path);
    REQUIRE(open_a.status == OpenFileStatus::Ok);
    const NoteId idA = open_a.note_id;

    const auto open_b = coord.open_file_from_wide_path(b_path);
    REQUIRE(open_b.status == OpenFileStatus::Ok);
    const NoteId idB = open_b.note_id;

    const NoteId idT = coord.create_temporary_note();
    REQUIRE(idT != kInvalidNoteId);

    MainWindow win(coord);
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));

    MainWindowDialogHooks hooks{};
    hooks.prompt_confirm_yes_no = [](HWND, std::wstring_view, std::wstring_view) { return false; };
    hooks.prompt_save_discard_cancel = [](HWND, std::wstring_view, std::wstring_view) {
        return IDCANCEL;
    };
    win.set_dialog_hooks(std::move(hooks));

    // Act & Assert 1: Close active clean Opened Note idA via Ctrl+W.
    win.select_note(idA);
    CHECK(win.handle_shortcut('W', true, false));
    CHECK(coord.store().find(idA) == nullptr);
    CHECK(coord.active_note_id() != kInvalidNoteId);
    CHECK(coord.active_note_id() != idA);
    CHECK_EQ(win.note_pane().note_id(), coord.active_note_id());

    // Act & Assert 2: Delete active Temporary Note idT while idB still exists.
    win.select_note(idT);
    CHECK(coord.delete_temporary_note(idT));
    CHECK(coord.store().find(idT) == nullptr);
    CHECK_EQ(coord.active_note_id(), idB);
    CHECK_EQ(win.note_pane().note_id(), idB);

    // Act & Assert 3: Colliding Save As from idT2 onto active idB evicts idB and rebinds pane.
    const NoteId idT2 = coord.create_temporary_note();
    REQUIRE(idT2 != kInvalidNoteId);
    REQUIRE(coord.edit_note_body(idT2, "Draft") != std::uint64_t{0});

    win.select_note(idB);
    const auto save_as_res = coord.save_note_as(idT2, *b_path_u8);
    CHECK(save_as_res.ok);
    CHECK(coord.store().find(idB) == nullptr);
    CHECK_EQ(coord.active_note_id(), idT2);
    CHECK_EQ(win.note_pane().note_id(), idT2);

    win.destroy();
    drain_wm_quit();
}

TEST(Slice34_Contracts, MainWindow_CloseDeleteAndCollidingSaveAs_RebindsNotePaneToActive) {
    repro_BUG002_MainWindow_CloseDeleteAndCollidingSaveAs_RebindsNotePaneToActive(_ctx);
}

TEST(Slice34_Contracts, NotePaneView_InteractiveHitsInViewVsEditMode_DispatchesAndSuppresses) {
    // Arrange
    auto dwrite = create_dwrite_factory();
    REQUIRE(dwrite.get() != nullptr);

    FontLoader fonts;
    (void)fonts.load_default(dwrite.get());

    ScopedHiddenWindow host(L"S34_PaneHits");
    REQUIRE(host.valid());

    NoteStore store;
    const NoteId id = store.create_temporary_note();
    REQUIRE(id != kInvalidNoteId);
    REQUIRE(store.update_body(id, "- [ ] Task item\r\n\r\nVisit [Docs](https://example.com)\r\n"));
    REQUIRE(store.find(id) != nullptr);
    const std::uint64_t expected_rev = store.find(id)->content_revision;

    NotePaneView pane;
    REQUIRE(pane.create(host.hwnd(), dwrite.get(), &fonts, &default_win98_theme(), 1.0f));

    struct ToggleCall {
        NoteId id = kInvalidNoteId;
        std::uint64_t rev = 0;
        std::size_t offset = 0;
    };
    std::vector<ToggleCall> toggle_calls;
    std::vector<std::string> link_calls;
    int layout_changed_count = 0;

    const RectDip middle_dip{0.0f, 0.0f, 600.0f, 400.0f};
    const RectDip chapters_dip{600.0f, 0.0f, 180.0f, 400.0f};

    NotePaneCallbacks cbs{};
    cbs.on_toggle_checkbox = [&](NoteId cb_id, std::uint64_t rev, std::size_t offset) {
        toggle_calls.push_back(ToggleCall{cb_id, rev, offset});
    };
    cbs.on_open_hyperlink = [&](std::string_view href) {
        link_calls.emplace_back(href);
    };
    cbs.on_layout_changed = [&]() {
        ++layout_changed_count;
        (void)pane.update_layout(store, middle_dip, chapters_dip, !pane.chapters_collapsed(), 1.0f);
    };
    pane.set_callbacks(std::move(cbs));

    pane.bind_note(store, id);
    REQUIRE(!pane.is_edit_mode());
    (void)pane.update_layout(store, middle_dip, chapters_dip, true, 1.0f);

    REQUIRE(!pane.view_layout().checkbox_targets.empty());
    REQUIRE(!pane.view_layout().link_targets.empty());

    // 2px border + 28px header with no banners or scrollbar => view_area_px_ starts at (2, 30).
    constexpr int kViewOriginX = 2;
    const int view_origin_y = 2 + dip_to_px(28.0f, 1.0f);

    const RectDip cb_rect = pane.view_layout().checkbox_targets[0].rect;
    const std::size_t cb_offset = pane.view_layout().checkbox_targets[0].mark_offset;
    const int cb_x = kViewOriginX + static_cast<int>(std::lround(cb_rect.x + cb_rect.width * 0.5f));
    const int cb_y = view_origin_y + static_cast<int>(std::lround(cb_rect.y + cb_rect.height * 0.5f));

    const RectDip link_rect = pane.view_layout().link_targets[0].rect;
    const int link_x =
        kViewOriginX + static_cast<int>(std::lround(link_rect.x + link_rect.width * 0.5f));
    const int link_y =
        view_origin_y + static_cast<int>(std::lround(link_rect.y + link_rect.height * 0.5f));

    // Act & Assert 1: View Mode dispatches checkbox and hyperlink clicks.
    CHECK(pane.wants_hand_cursor(store, cb_x, cb_y));
    CHECK(pane.handle_lbutton_down(store, cb_x, cb_y));
    REQUIRE(toggle_calls.size() == std::size_t{1});
    CHECK_EQ(toggle_calls[0].id, id);
    CHECK_EQ(toggle_calls[0].rev, expected_rev);
    CHECK_EQ(toggle_calls[0].offset, cb_offset);

    CHECK(pane.wants_hand_cursor(store, link_x, link_y));
    CHECK(pane.handle_lbutton_down(store, link_x, link_y));
    REQUIRE(link_calls.size() == std::size_t{1});
    CHECK_EQ(link_calls[0], std::string("https://example.com"));

    // Act & Assert 2: Click mode button to switch into Edit Mode.
    const RECT mode_rc = pane.mode_button_rect_px();
    const int mode_x = static_cast<int>((mode_rc.left + mode_rc.right) / 2);
    const int mode_y = static_cast<int>((mode_rc.top + mode_rc.bottom) / 2);
    CHECK(pane.handle_lbutton_down(store, mode_x, mode_y));
    CHECK(pane.handle_lbutton_up(store, mode_x, mode_y));
    CHECK(pane.is_edit_mode());
    CHECK(layout_changed_count > 0);

    // Act & Assert 3: Exact same coordinates in Edit Mode suppress cursor and callbacks.
    CHECK(!pane.wants_hand_cursor(store, cb_x, cb_y));
    CHECK(!pane.handle_lbutton_down(store, cb_x, cb_y));
    CHECK(!pane.wants_hand_cursor(store, link_x, link_y));
    CHECK(!pane.handle_lbutton_down(store, link_x, link_y));
    CHECK_EQ(toggle_calls.size(), std::size_t{1});
    CHECK_EQ(link_calls.size(), std::size_t{1});

    // Act & Assert 4: Click chapters button to collapse Chapters Panel.
    const RECT chap_rc = pane.chapters_button_rect_px();
    const int chap_x = static_cast<int>((chap_rc.left + chap_rc.right) / 2);
    const int chap_y = static_cast<int>((chap_rc.top + chap_rc.bottom) / 2);
    CHECK(pane.handle_lbutton_down(store, chap_x, chap_y));
    CHECK(pane.handle_lbutton_up(store, chap_x, chap_y));
    CHECK(pane.chapters_collapsed());

    pane.destroy();
}

TEST(Slice34_Contracts, AppCoordinator_BuildSessionSnapshot_PrunesPopOutsAndPrefersLiveHook) {
    // Arrange
    ScopedTempDir temp(L"S34_PopOutSnap");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());

    const std::wstring a_path = docs + L"\\a.md";
    const std::wstring b_path = docs + L"\\b.md";
    REQUIRE(write_file_bytes(a_path, "# A\r\n"));
    REQUIRE(write_file_bytes(b_path, "# B\r\n"));

    const auto a_u8 = wide_to_utf8(a_path);
    const auto b_u8 = wide_to_utf8(b_path);
    REQUIRE(a_u8.has_value());
    REQUIRE(b_u8.has_value());

    std::uint64_t clock_ms = 5000;
    AppCoordinator coord(make_sandboxed_services(appdata, clock_ms));

    SessionSnapshot snap{};
    snap.opened_notes = {
        OpenedNoteEntry{7, *a_u8},
        OpenedNoteEntry{12, *b_u8},
    };
    snap.next_note_id = 20;
    snap.active_note_id = 12;
    snap.main_window = MainWindowState{
        false,
        LayerMode::AlwaysOnTop,
        WindowBounds{50, 60, 800, 500},
        true,
    };
    snap.popouts = {
        PopOutWindowState{7, LayerMode::AlwaysOnTop, WindowBounds{10, 20, 400, 300}, true},
        PopOutWindowState{12, LayerMode::DesktopPinned, WindowBounds{30, 40, 420, 320}, false},
    };

    coord.hydrate_session_notes(snap);
    REQUIRE(coord.store().find(7) != nullptr);
    REQUIRE(coord.store().find(12) != nullptr);

    // Act & Assert 1: Closing note 7 without live hook prunes its pop-out from snapshot.
    CHECK(coord.close_opened_note(7));
    const SessionSnapshot pruned_snap = coord.build_session_snapshot();
    REQUIRE(pruned_snap.popouts.size() == std::size_t{1});
    CHECK_EQ(pruned_snap.popouts[0].note_id, NoteId{12});
    CHECK_EQ(pruned_snap.popouts[0].layer, LayerMode::DesktopPinned);
    CHECK(pruned_snap.popouts[0].bounds == (WindowBounds{30, 40, 420, 320}));
    CHECK(!pruned_snap.popouts[0].chapters_collapsed);

    // Act & Assert 2: Reloading into a second coordinator preserves main window and pop-out state.
    AppCoordinator coord2(make_sandboxed_services(appdata, clock_ms));
    const auto load_res = coord2.load_and_hydrate_session();
    CHECK_EQ(load_res.status, SessionLoadStatus::Ok);

    const MainWindowState& loaded_mw = coord2.loaded_main_window_state();
    CHECK(!loaded_mw.visible);
    CHECK_EQ(loaded_mw.layer, LayerMode::AlwaysOnTop);
    CHECK(loaded_mw.bounds == (WindowBounds{50, 60, 800, 500}));
    CHECK(loaded_mw.chapters_collapsed);

    const auto& pending = coord2.pending_popout_states();
    REQUIRE(pending.size() == std::size_t{1});
    CHECK_EQ(pending[0].note_id, NoteId{12});
    CHECK_EQ(pending[0].layer, LayerMode::DesktopPinned);
    CHECK(pending[0].bounds == (WindowBounds{30, 40, 420, 320}));
    CHECK(!pending[0].chapters_collapsed);

    // Act & Assert 3: Register live pop-out hooks; invalid ID is a no-op, live hook wins.
    std::vector<NoteId> opened_popouts;
    std::vector<NoteId> closed_popouts;
    coord2.set_popout_hooks(
        [&](NoteId popped_id) { opened_popouts.push_back(popped_id); },
        [&](NoteId closed_id) { closed_popouts.push_back(closed_id); },
        []() {
            return std::vector<PopOutWindowState>{
                PopOutWindowState{12, LayerMode::Normal, WindowBounds{90, 90, 500, 400}, true},
            };
        });

    coord2.request_open_or_focus_popout(kInvalidNoteId);
    CHECK(opened_popouts.empty());
    coord2.request_open_or_focus_popout(12);
    REQUIRE(opened_popouts.size() == std::size_t{1});
    CHECK_EQ(opened_popouts[0], NoteId{12});
    CHECK(closed_popouts.empty());

    const SessionSnapshot live_snap = coord2.build_session_snapshot();
    REQUIRE(live_snap.popouts.size() == std::size_t{1});
    CHECK_EQ(live_snap.popouts[0].note_id, NoteId{12});
    CHECK_EQ(live_snap.popouts[0].layer, LayerMode::Normal);
    CHECK(live_snap.popouts[0].bounds == (WindowBounds{90, 90, 500, 400}));
    CHECK(live_snap.popouts[0].chapters_collapsed);
}

TEST(Slice34_Contracts, AppCoordinator_CheckboxWriteFailureAndMissingNoteSave_PreservesSync) {
    // Arrange
    ScopedTempDir temp(L"S34_SyncContracts");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    const std::wstring sub = temp.create_subdir(L"sub");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());
    REQUIRE(!sub.empty());

    std::uint64_t clock_ms = 2000;
    AppCoordinator coord(make_sandboxed_services(appdata, clock_ms));

    // Part A: Failed checkbox write-back clears self-write suppression and marks note dirty.
    const std::wstring cb_path = sub + L"\\cb_fail.md";
    REQUIRE(write_file_bytes(cb_path, "\xEF\xBB\xBF- [ ] Task\r\n"));

    const auto open_a = coord.open_file_from_wide_path(cb_path);
    REQUIRE(open_a.status == OpenFileStatus::Ok);
    const NoteId id = open_a.note_id;
    REQUIRE(coord.store().find(id) != nullptr);
    const std::string key = coord.store().find(id)->canonical_key;
    const std::uint64_t rev = coord.store().find(id)->content_revision;

    REQUIRE(::DeleteFileW(cb_path.c_str()) != FALSE);
    REQUIRE(::RemoveDirectoryW(sub.c_str()) != FALSE);

    const auto toggle_res = coord.toggle_checkbox(id, rev, std::size_t{3});
    CHECK(toggle_res.patched);
    CHECK_EQ(toggle_res.action, CheckboxWriteAction::WriteOpenedNoteToDisk);
    REQUIRE(coord.store().find(id) != nullptr);
    CHECK_EQ(coord.store().find(id)->body, std::string("- [x] Task\r\n"));
    CHECK(coord.store().find(id)->sync.dirty);
    CHECK(!coord.self_write_tracker().should_suppress(
        key, fnv1a_64("\xEF\xBB\xBF- [x] Task\r\n"), clock_ms));

    REQUIRE(::CreateDirectoryW(sub.c_str(), nullptr) != FALSE);
    REQUIRE(write_file_bytes(cb_path, "\xEF\xBB\xBF- [x] Task\r\n"));
    const std::vector<std::string> dirty_a{key};
    (void)coord.process_dirty_keys(dirty_a, clock_ms + 50);
    REQUIRE(coord.store().find(id) != nullptr);
    CHECK(coord.store().find(id)->sync.external_change_pending);

    // Part B: Saving a missing note recreates file cleanly and suppresses immediate watcher echo.
    const std::wstring recreate_path = docs + L"\\recreate.md";
    static constexpr std::string_view kKeepBytes = "\xEF\xBB\xBF# Keep\r\nLine\r\n";
    REQUIRE(write_file_bytes(recreate_path, kKeepBytes));

    const auto open_b = coord.open_file_from_wide_path(recreate_path);
    REQUIRE(open_b.status == OpenFileStatus::Ok);
    const NoteId id2 = open_b.note_id;
    REQUIRE(coord.store().find(id2) != nullptr);
    const std::string key2 = coord.store().find(id2)->canonical_key;

    REQUIRE(::DeleteFileW(recreate_path.c_str()) != FALSE);
    const std::vector<std::string> dirty_b{key2};
    (void)coord.process_dirty_keys(dirty_b, clock_ms + 100);
    REQUIRE(coord.store().find(id2) != nullptr);
    REQUIRE(coord.store().find(id2)->sync.missing);

    const auto save_res = coord.save_note(id2);
    CHECK_EQ(save_res.status, SaveNoteStatus::Saved);

    const auto disk_recreated = read_file_bytes(recreate_path);
    REQUIRE(disk_recreated.has_value());
    CHECK_EQ(*disk_recreated, std::string(kKeepBytes));

    REQUIRE(coord.store().find(id2) != nullptr);
    CHECK(coord.store().find(id2)->sync.is_clean());
    const std::uint64_t rev_saved = coord.store().find(id2)->content_revision;

    (void)coord.process_dirty_keys(dirty_b, clock_ms + 150);
    REQUIRE(coord.store().find(id2) != nullptr);
    CHECK_EQ(coord.store().find(id2)->content_revision, rev_saved);
}
