#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/NotePaneView.hpp"
#include "ui/PopOutWindow.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace core = pin_notes::core;
namespace platform = pin_notes::platform;
namespace test_platform = pin_notes::test_platform;
namespace ui = pin_notes::ui;

struct ScopedNotePaneDestroy {
    ui::NotePaneView& pane;
    ~ScopedNotePaneDestroy() noexcept { pane.destroy(); }
};

bool is_rect_empty(const RECT& rc) noexcept {
    return rc.right <= rc.left || rc.bottom <= rc.top;
}

std::wstring read_window_text(HWND hwnd) {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return {};
    }
    const int len = ::GetWindowTextLengthW(hwnd);
    if (len <= 0) {
        return {};
    }
    std::wstring buf(static_cast<std::size_t>(len) + 1u, L'\0');
    const int copied = ::GetWindowTextW(hwnd, buf.data(), len + 1);
    if (copied <= 0) {
        return {};
    }
    buf.resize(static_cast<std::size_t>(copied));
    return buf;
}

std::string make_case_and_slash_variant(std::string_view utf8_path) {
    std::string out(utf8_path);
    for (char& ch : out) {
        if (ch == '\\') {
            ch = '/';
        } else if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        } else if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return out;
}

ui::CoordinatorServices make_sandbox_services(const std::wstring& appdata_dir) {
    ui::CoordinatorServices svc{};
    svc.session_io = platform::make_session_io(appdata_dir);
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\Sandbox\\pin_notes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    svc.open_hyperlink = [](std::string_view) { return false; };
    svc.now_ms = []() -> std::uint64_t { return 1000; };
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    return svc;
}

void paint_popout_offscreen(ui::PopOutWindow& popout) {
    RECT cr{};
    if (popout.hwnd() == nullptr || ::GetClientRect(popout.hwnd(), &cr) == FALSE) {
        return;
    }
    if (cr.right <= cr.left || cr.bottom <= cr.top) {
        return;
    }
    platform::UniqueMemoryDc mem_dc(::CreateCompatibleDC(nullptr));
    if (!mem_dc) {
        return;
    }
    popout.paint_to_dc(mem_dc.get());
}

bool find_middle_pane_hand_point(HWND hwnd,
                                 const ui::NotePaneView& pane,
                                 const core::NoteStore& store,
                                 int& out_x,
                                 int& out_y) {
    RECT cr{};
    if (hwnd == nullptr || ::GetClientRect(hwnd, &cr) == FALSE) {
        return false;
    }
    // Restrict scan to the left half so hits land inside the Middle Panel, never the right-side
    // Chapters Panel headings.
    const int scan_right = static_cast<int>(cr.right) / 2;
    const int scan_bottom = static_cast<int>(cr.bottom);
    for (int y = 0; y < scan_bottom; y += 2) {
        for (int x = 0; x < scan_right; x += 2) {
            if (pane.wants_hand_cursor(store, x, y)) {
                out_x = x;
                out_y = y;
                return true;
            }
        }
    }
    return false;
}

}  // namespace

TEST(Ux3_ContractsAndStateful,
     LockedAliasedMissingRoundTrip_ReappearPreservesMetadataAndByteParity) {
    // Arrange
    test_platform::ScopedTempDir temp(L"Ux3_RoundTrip");
    REQUIRE(temp.valid());
    const std::wstring appdata_w = temp.create_subdir(L"appdata");
    const std::wstring docs_w = temp.create_subdir(L"docs");
    REQUIRE(!appdata_w.empty());
    REQUIRE(!docs_w.empty());

    const std::wstring roadmap_w = docs_w + L"\\ROADMAP.md";
    const std::wstring missing_w = docs_w + L"\\missing.md";
    const std::wstring session_ini_w = appdata_w + L"\\session.ini";
    REQUIRE(test_platform::write_file_bytes(roadmap_w, "# Roadmap\r\n"));
    REQUIRE(test_platform::write_file_bytes(missing_w, "- [ ] Initial\r\n"));

    core::NoteId t1_id = core::kInvalidNoteId;
    core::NoteId t2_id = core::kInvalidNoteId;
    core::NoteId o1_id = core::kInvalidNoteId;
    core::NoteId o2_id = core::kInvalidNoteId;

    // Act: author session with locked temp/opened notes, escaped alias, and hidden pop-outs.
    {
        ui::AppCoordinator coord1(make_sandbox_services(appdata_w));
        REQUIRE(coord1.init_graphics());

        t1_id = coord1.create_temporary_note();
        REQUIRE(t1_id != core::kInvalidNoteId);
        CHECK(coord1.edit_note_body(t1_id, "Temp View") != 0);
        REQUIRE(coord1.set_note_lock_mode(t1_id, core::NoteLockMode::ViewOnly));

        t2_id = coord1.create_temporary_note();
        REQUIRE(t2_id != core::kInvalidNoteId);
        REQUIRE(coord1.set_note_lock_mode(t2_id, core::NoteLockMode::ReadOnly));

        const ui::OpenFileOutcome o1_res = coord1.open_file_from_wide_path(roadmap_w);
        REQUIRE(o1_res.status == ui::OpenFileStatus::Ok);
        o1_id = o1_res.note_id;
        REQUIRE(coord1.set_note_display_alias(o1_id, "Launch = Plan \\ v1"));
        REQUIRE(coord1.set_note_lock_mode(o1_id, core::NoteLockMode::ReadOnly));

        const ui::OpenFileOutcome o2_res = coord1.open_file_from_wide_path(missing_w);
        REQUIRE(o2_res.status == ui::OpenFileStatus::Ok);
        o2_id = o2_res.note_id;
        REQUIRE(coord1.set_note_display_alias(o2_id, "Ghost Spec"));
        REQUIRE(coord1.set_note_lock_mode(o2_id, core::NoteLockMode::ViewOnly));

        const core::PopOutWindowState o1_pop_state{
            o1_id,
            core::LayerMode::AlwaysOnTop,
            core::WindowBounds{160, 160, 520, 480},
            true,
        };
        ui::PopOutWindow* pop_o1 = coord1.open_or_focus_popout(o1_id, &o1_pop_state, false);
        REQUIRE(pop_o1 != nullptr);
        ui::PopOutWindow* pop_t2 = coord1.open_or_focus_popout(t2_id, nullptr, false);
        REQUIRE(pop_t2 != nullptr);

        coord1.prepare_for_quit();
        REQUIRE(coord1.save_session_manifest().ok);
    }

    const std::optional<std::string> ini_1 = platform::read_file_bytes(session_ini_w);
    REQUIRE(ini_1.has_value());
    REQUIRE(::DeleteFileW(missing_w.c_str()) != FALSE);

    // Act & Assert: hydrate in fresh coordinator with missing.md deleted.
    ui::AppCoordinator coord2(make_sandbox_services(appdata_w));
    REQUIRE(coord2.init_graphics());
    const core::SessionLoadResult load_res = coord2.load_and_hydrate_session();
    CHECK_EQ(load_res.status, core::SessionLoadStatus::Ok);

    const std::size_t restored_count =
        coord2.restore_pending_popouts(::GetModuleHandleW(nullptr), false);
    CHECK_EQ(restored_count, std::size_t{2});

    const core::NoteRecord* rec_t1 = coord2.store().find(t1_id);
    REQUIRE(rec_t1 != nullptr);
    CHECK_EQ(rec_t1->lock_mode, core::NoteLockMode::ViewOnly);

    const core::NoteRecord* rec_t2 = coord2.store().find(t2_id);
    REQUIRE(rec_t2 != nullptr);
    CHECK_EQ(rec_t2->lock_mode, core::NoteLockMode::ReadOnly);
    ui::PopOutWindow* pop_t2 = coord2.find_popout(t2_id);
    REQUIRE(pop_t2 != nullptr);
    CHECK(!pop_t2->note_pane().is_edit_mode());

    const core::NoteRecord* rec_o1 = coord2.store().find(o1_id);
    REQUIRE(rec_o1 != nullptr);
    CHECK_EQ(rec_o1->display_alias, std::string("Launch = Plan \\ v1"));
    CHECK_EQ(rec_o1->lock_mode, core::NoteLockMode::ReadOnly);
    ui::PopOutWindow* pop_o1 = coord2.find_popout(o1_id);
    REQUIRE(pop_o1 != nullptr);
    CHECK(read_window_text(pop_o1->hwnd()) == L"Launch = Plan \\ v1 (ROADMAP.md)");
    CHECK(is_rect_empty(pop_o1->note_pane().mode_button_rect_px()));
    CHECK(!is_rect_empty(pop_o1->note_pane().lock_badge_rect_px()));
    CHECK_EQ(pop_o1->layer_mode(), core::LayerMode::AlwaysOnTop);
    CHECK(pop_o1->note_pane().chapters_collapsed());

    const core::NoteRecord* rec_o2 = coord2.store().find(o2_id);
    REQUIRE(rec_o2 != nullptr);
    CHECK(rec_o2->sync.missing);
    CHECK_EQ(rec_o2->display_alias, std::string("Ghost Spec"));
    CHECK_EQ(rec_o2->lock_mode, core::NoteLockMode::ViewOnly);
    const std::string o2_canonical_key = rec_o2->canonical_key;

    // Empty missing locked note must never auto-enter Edit Mode when bound in MainWindow.
    const core::MainWindowState saved_mw_state = coord2.loaded_main_window_state();
    {
        ui::MainWindow mw_check(coord2);
        REQUIRE(mw_check.create(::GetModuleHandleW(nullptr), 0, false));
        mw_check.select_note(o2_id);
        CHECK(!mw_check.note_pane().is_edit_mode());
    }
    coord2.cache_main_window_state(saved_mw_state);

    // Re-save without mutating notes -> exact byte parity with ini_1.
    REQUIRE(coord2.save_session_manifest().ok);
    const std::optional<std::string> ini_2 = platform::read_file_bytes(session_ini_w);
    REQUIRE(ini_2.has_value());
    CHECK_EQ(*ini_2, *ini_1);

    // Recreate missing.md and process dirty key -> metadata preserved and manifest byte parity kept.
    REQUIRE(test_platform::write_file_bytes(missing_w, "- [ ] Resurrected\r\n"));
    const std::array<std::string, 1> dirty_keys{o2_canonical_key};
    const ui::WatcherProcessResult wp = coord2.process_dirty_keys(dirty_keys, 5000);
    CHECK_EQ(wp.processed_count, std::size_t{1});
    CHECK(!wp.needs_retry);

    const core::NoteRecord* rec_o2_after = coord2.store().find(o2_id);
    REQUIRE(rec_o2_after != nullptr);
    CHECK(!rec_o2_after->sync.missing);
    CHECK_EQ(rec_o2_after->body, std::string("- [ ] Resurrected\r\n"));
    CHECK_EQ(rec_o2_after->display_alias, std::string("Ghost Spec"));
    CHECK_EQ(rec_o2_after->lock_mode, core::NoteLockMode::ViewOnly);

    REQUIRE(coord2.save_session_manifest().ok);
    const std::optional<std::string> ini_3 = platform::read_file_bytes(session_ini_w);
    REQUIRE(ini_3.has_value());
    CHECK_EQ(*ini_3, *ini_2);
}

TEST(Ux3_ContractsAndStateful,
     SaveAsFromReadOnlyAndDirtyLockNeedsSaveAs_EvictsViewOnlyAndGuardsReadOnly) {
    // Arrange
    test_platform::ScopedTempDir temp(L"Ux3_SaveAs");
    REQUIRE(temp.valid());
    const std::wstring appdata_w = temp.create_subdir(L"appdata");
    const std::wstring docs_w = temp.create_subdir(L"docs");
    const std::wstring sub_w = docs_w + L"\\sub";
    REQUIRE(!appdata_w.empty());
    REQUIRE(!docs_w.empty());
    REQUIRE(::CreateDirectoryW(sub_w.c_str(), nullptr) != FALSE);

    const std::wstring src_w = docs_w + L"\\src.md";
    const std::wstring dst_view_w = docs_w + L"\\dst_view.md";
    const std::wstring dst_ro_w = docs_w + L"\\dst_ro.md";
    const std::wstring rescue_w = sub_w + L"\\rescue.md";
    const std::wstring rebound_w = docs_w + L"\\rebound.md";

    REQUIRE(test_platform::write_file_bytes(src_w, "# Source\r\n"));
    REQUIRE(test_platform::write_file_bytes(dst_view_w, "# Target View\r\n"));
    REQUIRE(test_platform::write_file_bytes(dst_ro_w, "# Target RO\r\n"));
    REQUIRE(test_platform::write_file_bytes(rescue_w, "# Rescue\r\n"));

    const std::optional<std::string> src_u8 = platform::wide_to_utf8(src_w);
    const std::optional<std::string> dst_view_u8 = platform::wide_to_utf8(dst_view_w);
    REQUIRE(src_u8.has_value());
    REQUIRE(dst_view_u8.has_value());

    ui::AppCoordinator coord(make_sandbox_services(appdata_w));
    REQUIRE(coord.init_graphics());
    ui::MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));

    const ui::OpenFileOutcome src_open = coord.open_file_from_wide_path(src_w);
    REQUIRE(src_open.status == ui::OpenFileStatus::Ok);
    const core::NoteId src_id = src_open.note_id;
    REQUIRE(coord.set_note_display_alias(src_id, "Source Alias"));
    REQUIRE(coord.set_note_lock_mode(src_id, core::NoteLockMode::ReadOnly));
    ui::PopOutWindow* pop_src = coord.open_or_focus_popout(src_id, nullptr, false);
    REQUIRE(pop_src != nullptr);

    const ui::OpenFileOutcome dst_view_open = coord.open_file_from_wide_path(dst_view_w);
    REQUIRE(dst_view_open.status == ui::OpenFileStatus::Ok);
    const core::NoteId dst_view_id = dst_view_open.note_id;
    REQUIRE(coord.set_note_display_alias(dst_view_id, "Target Alias"));
    REQUIRE(coord.set_note_lock_mode(dst_view_id, core::NoteLockMode::ViewOnly));
    ui::PopOutWindow* pop_dst = coord.open_or_focus_popout(dst_view_id, nullptr, false);
    REQUIRE(pop_dst != nullptr);

    const ui::OpenFileOutcome dst_ro_open = coord.open_file_from_wide_path(dst_ro_w);
    REQUIRE(dst_ro_open.status == ui::OpenFileStatus::Ok);
    const core::NoteId dst_ro_id = dst_ro_open.note_id;
    REQUIRE(coord.set_note_lock_mode(dst_ro_id, core::NoteLockMode::ReadOnly));

    mw.select_note(dst_view_id);
    CHECK_EQ(coord.active_note_id(), dst_view_id);

    // Step A: self-overwrite via case/slash variant is rejected before disk I/O.
    const ui::SaveAsOutcome self_res =
        coord.save_note_as(src_id, make_case_and_slash_variant(*src_u8));
    CHECK(!self_res.ok);
    CHECK_EQ(self_res.error, std::string("Destination note is locked to Read-Only"));
    CHECK_EQ(platform::read_file_bytes(src_w).value_or(""), std::string("# Source\r\n"));
    const core::NoteRecord* src_after_self = coord.store().find(src_id);
    REQUIRE(src_after_self != nullptr);
    CHECK_EQ(src_after_self->lock_mode, core::NoteLockMode::ReadOnly);
    CHECK_EQ(src_after_self->display_alias, std::string("Source Alias"));

    // Step B: export from ReadOnly onto colliding ViewOnly peer evicts peer and keeps source lock.
    const ui::SaveAsOutcome export_res = coord.save_note_as(src_id, *dst_view_u8);
    CHECK(export_res.ok);
    CHECK_EQ(export_res.commit.evicted_id, dst_view_id);
    CHECK_EQ(export_res.commit.surviving_id, src_id);
    CHECK_EQ(platform::read_file_bytes(dst_view_w).value_or(""), std::string("# Source\r\n"));
    CHECK_EQ(platform::read_file_bytes(src_w).value_or(""), std::string("# Source\r\n"));
    CHECK(coord.store().find(dst_view_id) == nullptr);
    CHECK(coord.find_popout(dst_view_id) == nullptr);
    CHECK_EQ(coord.active_note_id(), src_id);

    const core::NoteRecord* src_after_export = coord.store().find(src_id);
    REQUIRE(src_after_export != nullptr);
    CHECK_EQ(src_after_export->lock_mode, core::NoteLockMode::ReadOnly);
    CHECK_EQ(src_after_export->display_alias, std::string("Source Alias"));
    CHECK(read_window_text(pop_src->hwnd()).find(L"Source Alias (dst_view.md)") !=
          std::wstring::npos);
    CHECK(read_window_text(mw.hwnd()).find(L"Source Alias (dst_view.md)") != std::wstring::npos);

    // Verify fresh AppCoordinator reload keeps surviving src_id and does not resurrect dst_view_id.
    {
        ui::AppCoordinator coord_reload(make_sandbox_services(appdata_w));
        REQUIRE(coord_reload.init_graphics());
        const core::SessionLoadResult reload_res = coord_reload.load_and_hydrate_session();
        CHECK_EQ(reload_res.status, core::SessionLoadStatus::Ok);
        CHECK(coord_reload.store().find(dst_view_id) == nullptr);
        const core::NoteRecord* reloaded_src = coord_reload.store().find(src_id);
        REQUIRE(reloaded_src != nullptr);
        CHECK_EQ(reloaded_src->title, std::string("dst_view.md"));
        CHECK_EQ(reloaded_src->lock_mode, core::NoteLockMode::ReadOnly);
        CHECK_EQ(reloaded_src->display_alias, std::string("Source Alias"));
    }

    // Step C: dirty lock IDYES -> NeedsSaveAs escalation when parent directory is removed.
    const ui::OpenFileOutcome rescue_open = coord.open_file_from_wide_path(rescue_w);
    REQUIRE(rescue_open.status == ui::OpenFileStatus::Ok);
    const core::NoteId rescue_id = rescue_open.note_id;
    ui::PopOutWindow* pop_rescue = coord.open_or_focus_popout(rescue_id, nullptr, false);
    REQUIRE(pop_rescue != nullptr);
    pop_rescue->note_pane().set_edit_mode(coord.store(), true);
    CHECK(pop_rescue->note_pane().is_edit_mode());

    CHECK(coord.edit_note_body(rescue_id, "Rescued body\r\n") != 0);
    const core::NoteRecord* rescue_dirty = coord.store().find(rescue_id);
    REQUIRE(rescue_dirty != nullptr);
    CHECK(rescue_dirty->sync.dirty);

    REQUIRE(::DeleteFileW(rescue_w.c_str()) != FALSE);
    REQUIRE(::RemoveDirectoryW(sub_w.c_str()) != FALSE);

    std::optional<std::wstring> next_save_path;
    ui::MainWindowDialogHooks hooks{};
    hooks.prompt_save_discard_cancel = [](HWND, std::wstring_view, std::wstring_view) {
        return IDYES;
    };
    hooks.prompt_confirm_yes_no = [](HWND, std::wstring_view, std::wstring_view) { return true; };
    hooks.pick_save_file = [&next_save_path](HWND, std::wstring_view) { return next_save_path; };
    mw.set_dialog_hooks(std::move(hooks));

    // (5a) Cancelled Save As dialog aborts lock.
    next_save_path = std::nullopt;
    CHECK(!mw.action_set_note_lock_mode(rescue_id, core::NoteLockMode::ReadOnly));
    const core::NoteRecord* rescue_5a = coord.store().find(rescue_id);
    REQUIRE(rescue_5a != nullptr);
    CHECK_EQ(rescue_5a->lock_mode, core::NoteLockMode::Unlocked);
    CHECK(rescue_5a->sync.dirty);

    // (5b) Selecting a Read-Only destination aborts lock and leaves dst_ro.md untouched.
    next_save_path = dst_ro_w;
    CHECK(!mw.action_set_note_lock_mode(rescue_id, core::NoteLockMode::ReadOnly));
    const core::NoteRecord* rescue_5b = coord.store().find(rescue_id);
    REQUIRE(rescue_5b != nullptr);
    CHECK_EQ(rescue_5b->lock_mode, core::NoteLockMode::Unlocked);
    CHECK(rescue_5b->sync.dirty);
    CHECK_EQ(platform::read_file_bytes(dst_ro_w).value_or(""), std::string("# Target RO\r\n"));

    // (5c) Selecting a writable destination saves, rebinds, locks ReadOnly, and exits Edit Mode.
    next_save_path = rebound_w;
    CHECK(mw.action_set_note_lock_mode(rescue_id, core::NoteLockMode::ReadOnly));
    CHECK_EQ(platform::read_file_bytes(rebound_w).value_or(""), std::string("Rescued body\r\n"));
    const core::NoteRecord* rescue_5c = coord.store().find(rescue_id);
    REQUIRE(rescue_5c != nullptr);
    CHECK(!rescue_5c->sync.dirty);
    CHECK_EQ(rescue_5c->lock_mode, core::NoteLockMode::ReadOnly);
    CHECK(!pop_rescue->note_pane().is_edit_mode());
}

TEST(Ux3_ContractsAndStateful,
     LiveLockEventIsolationStalePressDisarmTempFlushAndSameIdRebind) {
    // Arrange
    test_platform::ScopedTempDir temp(L"Ux3_LiveLock");
    REQUIRE(temp.valid());
    const std::wstring appdata_w = temp.create_subdir(L"appdata");
    const std::wstring docs_w = temp.create_subdir(L"docs");
    REQUIRE(!appdata_w.empty());
    REQUIRE(!docs_w.empty());

    const std::wstring note_a_w = docs_w + L"\\note_a.md";
    const std::wstring note_b_w = docs_w + L"\\note_b.md";
    REQUIRE(test_platform::write_file_bytes(note_a_w, "# Note A\r\nBody A\r\n"));
    REQUIRE(test_platform::write_file_bytes(note_b_w, "# Tasks\r\n\r\n- [ ] Peer check\r\n"));

    ui::AppCoordinator coord(make_sandbox_services(appdata_w));
    REQUIRE(coord.init_graphics());
    ui::MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));

    const ui::OpenFileOutcome open_a = coord.open_file_from_wide_path(note_a_w);
    REQUIRE(open_a.status == ui::OpenFileStatus::Ok);
    const core::NoteId note_a_id = open_a.note_id;

    const ui::OpenFileOutcome open_b = coord.open_file_from_wide_path(note_b_w);
    REQUIRE(open_b.status == ui::OpenFileStatus::Ok);
    const core::NoteId note_b_id = open_b.note_id;
    REQUIRE(coord.set_note_display_alias(note_b_id, "Sprint Board"));

    const core::NoteId t_empty_id = coord.create_temporary_note();
    REQUIRE(t_empty_id != core::kInvalidNoteId);

    mw.select_note(note_a_id);
    mw.note_pane().set_edit_mode(coord.store(), true);
    CHECK(mw.note_pane().is_edit_mode());

    ui::PopOutWindow* pop_b = coord.open_or_focus_popout(note_b_id, nullptr, false);
    REQUIRE(pop_b != nullptr);
    CHECK(!pop_b->note_pane().is_edit_mode());

    // Act: begin pressing mode button on pop_b, lock note_b before releasing, then release.
    const RECT old_mode_rc = pop_b->note_pane().mode_button_rect_px();
    REQUIRE(!is_rect_empty(old_mode_rc));
    const int mid_x = static_cast<int>((old_mode_rc.left + old_mode_rc.right) / 2);
    const int mid_y = static_cast<int>((old_mode_rc.top + old_mode_rc.bottom) / 2);
    CHECK(pop_b->note_pane().handle_lbutton_down(coord.store(), mid_x, mid_y));

    REQUIRE(mw.action_set_note_lock_mode(note_b_id, core::NoteLockMode::ViewOnly));
    (void)pop_b->note_pane().handle_lbutton_up(coord.store(), mid_x, mid_y);
    if (::GetCapture() == pop_b->hwnd()) {
        ::ReleaseCapture();
    }

    // Assert: cross-note isolation on MainWindow (note_a) and stale press disarm on pop_b (note_b).
    CHECK(mw.note_pane().is_edit_mode());
    CHECK(!is_rect_empty(mw.note_pane().mode_button_rect_px()));
    CHECK(is_rect_empty(mw.note_pane().lock_badge_rect_px()));

    CHECK(!pop_b->note_pane().is_edit_mode());
    CHECK(is_rect_empty(pop_b->note_pane().mode_button_rect_px()));
    const std::optional<ui::NotePaneTooltipHit> mode_tip =
        pop_b->note_pane().hit_test_tooltip(coord.store(), mid_x, mid_y);
    CHECK(!mode_tip.has_value() || (mode_tip->text != L"Edit Mode (Ctrl+E)" &&
                                    mode_tip->text != L"View Mode (Ctrl+E)"));

    // ViewOnly checkbox toggling writes through to disk cleanly.
    paint_popout_offscreen(*pop_b);
    int cb_x = 0;
    int cb_y = 0;
    REQUIRE(find_middle_pane_hand_point(pop_b->hwnd(), pop_b->note_pane(), coord.store(), cb_x,
                                        cb_y));
    CHECK(pop_b->note_pane().handle_lbutton_down(coord.store(), cb_x, cb_y));
    (void)pop_b->note_pane().handle_lbutton_up(coord.store(), cb_x, cb_y);
    if (::GetCapture() == pop_b->hwnd()) {
        ::ReleaseCapture();
    }

    const std::optional<std::string> note_b_disk = platform::read_file_bytes(note_b_w);
    REQUIRE(note_b_disk.has_value());
    CHECK(note_b_disk->find("- [x] Peer check") != std::string::npos);
    const core::NoteRecord* rec_b = coord.store().find(note_b_id);
    REQUIRE(rec_b != nullptr);
    CHECK(!rec_b->sync.dirty);

    // Aliased dirty + missing caption on PopOutWindow.
    CHECK(coord.store().set_sync_flags(note_b_id, core::SyncFlags{true, true, false}));
    CHECK(read_window_text(pop_b->hwnd()) == L"Sprint Board (note_b.md) * [Missing]");

    // Temp lock flush, auto-save timer disarm, and dual-window Edit Mode exit.
    mw.select_note(t_empty_id);
    CHECK(mw.note_pane().is_edit_mode());
    ui::PopOutWindow* pop_t = coord.open_or_focus_popout(t_empty_id, nullptr, false);
    REQUIRE(pop_t != nullptr);
    CHECK(pop_t->note_pane().is_edit_mode());

    CHECK(coord.edit_note_body(t_empty_id, "Draft pending lock") != 0);
    CHECK(coord.has_pending_temp_saves());
    CHECK(mw.is_temp_auto_save_timer_armed());

    REQUIRE(mw.action_set_note_lock_mode(t_empty_id, core::NoteLockMode::ReadOnly));
    CHECK(!coord.has_pending_temp_saves());
    CHECK(!mw.is_temp_auto_save_timer_armed());
    const std::wstring temp_note_path =
        appdata_w + L"\\temp\\" + std::to_wstring(t_empty_id) + L".md";
    CHECK_EQ(platform::read_file_bytes(temp_note_path).value_or(""),
             std::string("Draft pending lock"));
    CHECK(!mw.note_pane().is_edit_mode());
    CHECK(!pop_t->note_pane().is_edit_mode());

    // Empty note rebind: Unlocked auto-edits, ViewOnly stays View Mode.
    REQUIRE(mw.action_set_note_lock_mode(t_empty_id, core::NoteLockMode::Unlocked));
    CHECK(coord.edit_note_body(t_empty_id, "") != 0);
    mw.select_note(note_a_id);
    mw.select_note(t_empty_id);
    CHECK(mw.note_pane().is_edit_mode());

    REQUIRE(mw.action_set_note_lock_mode(t_empty_id, core::NoteLockMode::ViewOnly));
    mw.select_note(note_a_id);
    mw.select_note(t_empty_id);
    CHECK(!mw.note_pane().is_edit_mode());

    // Standalone same-ID NotePaneView::bind_note enforces lock change and hides editor HWND.
    core::NoteStore local_store{};
    const core::NoteId local_id = local_store.create_temporary_note();
    REQUIRE(local_id != core::kInvalidNoteId);
    REQUIRE(local_store.update_body(local_id, "Non-empty local note"));

    ui::NotePaneView standalone{};
    ScopedNotePaneDestroy standalone_guard{standalone};
    REQUIRE(standalone.create(mw.hwnd(), coord.dwrite_factory(), &coord.font_loader(),
                              &coord.theme(), 1.0f, 1901));
    standalone.bind_note(local_store, local_id);
    standalone.set_edit_mode(local_store, true);
    CHECK(standalone.is_edit_mode());

    REQUIRE(local_store.set_lock_mode(local_id, core::NoteLockMode::ReadOnly));
    standalone.bind_note(local_store, local_id);
    CHECK(!standalone.is_edit_mode());
    REQUIRE(standalone.editor_host().hwnd() != nullptr);
    CHECK((::GetWindowLongPtrW(standalone.editor_host().hwnd(), GWL_STYLE) & WS_VISIBLE) == 0);
    standalone.destroy();
}

TEST(Ux3_ContractsAndStateful,
     InlineDisplayNameLifecycle_SearchRefreshEscapeCollapseNoteSwitchAndKillFocus) {
    // Arrange
    test_platform::ScopedTempDir temp(L"Ux3_InlineAlias");
    REQUIRE(temp.valid());
    const std::wstring appdata_w = temp.create_subdir(L"appdata");
    const std::wstring docs_w = temp.create_subdir(L"docs");
    REQUIRE(!appdata_w.empty());
    REQUIRE(!docs_w.empty());

    const std::wstring alpha_w = docs_w + L"\\alpha.md";
    const std::wstring beta_w = docs_w + L"\\beta.md";
    const std::wstring session_ini_w = appdata_w + L"\\session.ini";
    REQUIRE(test_platform::write_file_bytes(alpha_w, "Alpha disk\r\n"));
    REQUIRE(test_platform::write_file_bytes(beta_w, "Beta disk\r\n"));

    ui::AppCoordinator coord(make_sandbox_services(appdata_w));
    REQUIRE(coord.init_graphics());
    ui::MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    mw.set_dialog_hooks(ui::MainWindowDialogHooks{});

    const ui::OpenFileOutcome alpha_open = coord.open_file_from_wide_path(alpha_w);
    REQUIRE(alpha_open.status == ui::OpenFileStatus::Ok);
    const core::NoteId alpha_id = alpha_open.note_id;

    const ui::OpenFileOutcome beta_open = coord.open_file_from_wide_path(beta_w);
    REQUIRE(beta_open.status == ui::OpenFileStatus::Ok);
    const core::NoteId beta_id = beta_open.note_id;

    REQUIRE(coord.set_note_display_alias(alpha_id, "Zephyr Spec"));
    REQUIRE(coord.set_note_display_alias(beta_id, "Beta Spec"));

    ui::PopOutWindow* pop_alpha = coord.open_or_focus_popout(alpha_id, nullptr, false);
    REQUIRE(pop_alpha != nullptr);

    // Search refreshes immediately when display alias changes externally.
    // Query matches ONLY the display alias ("Zephyr"), not filename ("alpha.md") or body.
    REQUIRE(mw.search_edit_hwnd() != nullptr);
    ::SetWindowTextW(mw.search_edit_hwnd(), L"Zephyr");
    CHECK_EQ(mw.filtered_note_ids().size(), std::size_t{1});
    if (!mw.filtered_note_ids().empty()) {
        CHECK_EQ(mw.filtered_note_ids().front(), alpha_id);
    }

    REQUIRE(coord.set_note_display_alias(alpha_id, "Gamma Spec"));
    CHECK(mw.filtered_note_ids().empty());

    ::SetWindowTextW(mw.search_edit_hwnd(), L"");
    ::SetWindowTextW(mw.search_edit_hwnd(), L"Gamma");
    CHECK_EQ(mw.filtered_note_ids().size(), std::size_t{1});
    if (!mw.filtered_note_ids().empty()) {
        CHECK_EQ(mw.filtered_note_ids().front(), alpha_id);
    }
    ::SetWindowTextW(mw.search_edit_hwnd(), L"");

    mw.select_note(alpha_id);

    // Escape rollback leaves alias and session.ini untouched.
    const std::optional<std::string> ini_before = platform::read_file_bytes(session_ini_w);
    REQUIRE(ini_before.has_value());

    mw.action_set_display_name(alpha_id);
    REQUIRE(mw.rename_edit_hwnd() != nullptr);
    CHECK_EQ(mw.renaming_note_id(), alpha_id);
    ::SetWindowTextW(mw.rename_edit_hwnd(), L"Should Cancel");
    ::SendMessageW(mw.rename_edit_hwnd(), WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(mw.rename_edit_hwnd() == nullptr);
    CHECK_EQ(mw.renaming_note_id(), core::kInvalidNoteId);
    const core::NoteRecord* alpha_after_esc = coord.store().find(alpha_id);
    REQUIRE(alpha_after_esc != nullptr);
    CHECK_EQ(alpha_after_esc->display_alias, std::string("Gamma Spec"));
    const std::optional<std::string> ini_after_esc = platform::read_file_bytes(session_ini_w);
    REQUIRE(ini_after_esc.has_value());
    CHECK_EQ(*ini_after_esc, *ini_before);

    // Collapsing left panel auto-commits and trims the inline display alias.
    mw.action_set_display_name(alpha_id);
    REQUIRE(mw.rename_edit_hwnd() != nullptr);
    ::SetWindowTextW(mw.rename_edit_hwnd(), L"  Trimmed Name  ");
    mw.toggle_left_panel();
    CHECK(mw.rename_edit_hwnd() == nullptr);
    CHECK(mw.is_left_panel_collapsed());
    const core::NoteRecord* alpha_after_collapse = coord.store().find(alpha_id);
    REQUIRE(alpha_after_collapse != nullptr);
    CHECK_EQ(alpha_after_collapse->display_alias, std::string("Trimmed Name"));
    CHECK(read_window_text(mw.hwnd()).find(L"Trimmed Name (alpha.md)") != std::wstring::npos);
    CHECK(read_window_text(pop_alpha->hwnd()).find(L"Trimmed Name (alpha.md)") !=
          std::wstring::npos);

    // Switching notes cancels pending inline display alias edit.
    mw.toggle_left_panel();
    CHECK(!mw.is_left_panel_collapsed());
    mw.action_set_display_name(alpha_id);
    REQUIRE(mw.rename_edit_hwnd() != nullptr);
    ::SetWindowTextW(mw.rename_edit_hwnd(), L"Wrong Note Draft");
    mw.select_note(beta_id);
    CHECK(mw.rename_edit_hwnd() == nullptr);
    const core::NoteRecord* alpha_after_switch = coord.store().find(alpha_id);
    const core::NoteRecord* beta_after_switch = coord.store().find(beta_id);
    REQUIRE(alpha_after_switch != nullptr);
    REQUIRE(beta_after_switch != nullptr);
    CHECK_EQ(alpha_after_switch->display_alias, std::string("Trimmed Name"));
    CHECK_EQ(beta_after_switch->display_alias, std::string("Beta Spec"));

    // EN_KILLFOCUS commits pending inline display alias edit.
    mw.action_set_display_name(beta_id);
    HWND edit_kf = mw.rename_edit_hwnd();
    REQUIRE(edit_kf != nullptr);
    ::SetWindowTextW(edit_kf, L"Beta KillFocus");
    const int ctrl_id = ::GetDlgCtrlID(edit_kf);
    ::SendMessageW(mw.hwnd(), WM_COMMAND,
                   MAKEWPARAM(static_cast<WORD>(ctrl_id), EN_KILLFOCUS),
                   reinterpret_cast<LPARAM>(edit_kf));
    CHECK(mw.rename_edit_hwnd() == nullptr);
    const core::NoteRecord* beta_after_kf = coord.store().find(beta_id);
    REQUIRE(beta_after_kf != nullptr);
    CHECK_EQ(beta_after_kf->display_alias, std::string("Beta KillFocus"));

    // Locking directly auto-commits pending inline display alias edit before applying lock.
    mw.action_set_display_name(beta_id);
    REQUIRE(mw.rename_edit_hwnd() != nullptr);
    ::SetWindowTextW(mw.rename_edit_hwnd(), L"Alias Before Lock");
    CHECK(mw.action_set_note_lock_mode(beta_id, core::NoteLockMode::ViewOnly));
    CHECK(mw.rename_edit_hwnd() == nullptr);
    const core::NoteRecord* beta_after_lock = coord.store().find(beta_id);
    REQUIRE(beta_after_lock != nullptr);
    CHECK_EQ(beta_after_lock->display_alias, std::string("Alias Before Lock"));
    CHECK_EQ(beta_after_lock->lock_mode, core::NoteLockMode::ViewOnly);

    // Underlying disk files remain completely unmodified.
    CHECK_EQ(platform::read_file_bytes(alpha_w).value_or(""), std::string("Alpha disk\r\n"));
    CHECK_EQ(platform::read_file_bytes(beta_w).value_or(""), std::string("Beta disk\r\n"));
}
