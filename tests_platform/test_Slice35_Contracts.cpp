#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/PopOutWindow.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

pin_notes::ui::CoordinatorServices make_sandbox_services(const std::wstring& appdata) {
    pin_notes::ui::CoordinatorServices services{};
    services.session_io = pin_notes::platform::make_session_io(appdata);
    services.is_startup_enabled = []() { return false; };
    services.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    services.get_exe_path = []() { return std::wstring{}; };
    services.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    services.open_hyperlink = [](std::string_view) { return false; };
    services.enable_tray = false;
    services.enable_file_watcher = false;
    return services;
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

std::string read_window_text_utf8(HWND hwnd) {
    const std::wstring wide = read_window_text(hwnd);
    const auto utf8 = pin_notes::platform::wide_to_utf8(wide);
    return utf8.has_value() ? *utf8 : std::string("<invalid-utf16>");
}

MSG make_keydown_msg(HWND hwnd, WPARAM vk) noexcept {
    MSG msg{};
    msg.hwnd = hwnd;
    msg.message = WM_KEYDOWN;
    msg.wParam = vk;
    msg.lParam = 0;
    return msg;
}

const pin_notes::core::PopOutWindowState* find_popout_state(
    const std::vector<pin_notes::core::PopOutWindowState>& states,
    pin_notes::core::NoteId id) noexcept {
    for (const auto& st : states) {
        if (st.note_id == id) {
            return &st;
        }
    }
    return nullptr;
}

}  // namespace

TEST(Slice35_Contracts, PopOutWindow_SaveShortcutsAndCaptions_SavePromoteDeclineAndSyncFlags) {
    pin_notes::test_platform::ScopedTempDir root(L"Slice35_Save");
    REQUIRE(root.valid());
    const std::wstring appdata = root.create_subdir(L"appdata");
    const std::wstring docs = root.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());

    // Arrange: sandboxed coordinator with one Temporary Note and one BOM+LF Opened Note.
    pin_notes::ui::AppCoordinator coord(make_sandbox_services(appdata));
    REQUIRE(coord.init_graphics());

    const pin_notes::core::NoteId temp_id = coord.create_temporary_note();
    REQUIRE(temp_id != pin_notes::core::kInvalidNoteId);
    CHECK(coord.edit_note_body(temp_id, "Temp draft") > 0u);

    const std::wstring temp_file_path = appdata + L"\\temp\\" + std::to_wstring(temp_id) + L".md";
    const std::wstring opened_path = docs + L"\\opened.md";
    const std::string initial_opened_bytes("\xEF\xBB\xBF# Open\nLine\n");
    REQUIRE(pin_notes::test_platform::write_file_bytes(opened_path, initial_opened_bytes));

    const pin_notes::ui::OpenFileOutcome open_res = coord.open_file_from_wide_path(opened_path);
    REQUIRE(open_res.status == pin_notes::ui::OpenFileStatus::Ok);
    const pin_notes::core::NoteId open_id = open_res.note_id;

    pin_notes::ui::PopOutWindow* pop_temp = coord.open_or_focus_popout(temp_id, nullptr, false);
    pin_notes::ui::PopOutWindow* pop_open = coord.open_or_focus_popout(open_id, nullptr, false);
    REQUIRE(pop_temp != nullptr);
    REQUIRE(pop_open != nullptr);

    // Step 2: Dirty caption, then Ctrl+S on Opened Note saves BOM+LF silently without dialogs.
    CHECK(coord.edit_note_body(open_id, "# Open\nDirty\n") > 0u);
    CHECK_EQ(read_window_text_utf8(pop_open->hwnd()), std::string("opened.md *"));

    int open_confirm_calls = 0;
    int open_pick_calls = 0;
    pin_notes::ui::PopOutDialogHooks open_hooks{};
    open_hooks.prompt_confirm_yes_no = [&](HWND, std::wstring_view, std::wstring_view) {
        ++open_confirm_calls;
        return false;
    };
    open_hooks.pick_save_file = [&](HWND, std::wstring_view) -> std::optional<std::wstring> {
        ++open_pick_calls;
        return std::nullopt;
    };
    pop_open->set_dialog_hooks(std::move(open_hooks));

    CHECK(pop_open->handle_shortcut('S', true, false));
    CHECK_EQ(open_confirm_calls, 0);
    CHECK_EQ(open_pick_calls, 0);

    const auto saved_opened_bytes = pin_notes::platform::read_file_bytes(opened_path);
    REQUIRE(saved_opened_bytes.has_value());
    CHECK_EQ(*saved_opened_bytes, std::string("\xEF\xBB\xBF# Open\nDirty\n"));

    const pin_notes::core::NoteRecord* open_rec = coord.store().find(open_id);
    REQUIRE(open_rec != nullptr);
    CHECK(open_rec->sync.is_clean());
    CHECK_EQ(read_window_text_utf8(pop_open->hwnd()), std::string("opened.md"));

    // Step 3: Missing and Dirty+Missing caption suffixes.
    CHECK(coord.store().set_sync_flags(open_id, pin_notes::core::SyncFlags{false, true, false}));
    CHECK_EQ(read_window_text_utf8(pop_open->hwnd()), std::string("opened.md [Missing]"));

    CHECK(coord.edit_note_body(open_id, "# Open\nDirty missing\n") > 0u);
    CHECK_EQ(read_window_text_utf8(pop_open->hwnd()), std::string("opened.md * [Missing]"));

    // Step 4: Record opened.md bytes and exercise Ctrl+S promote decline/accept on Temporary Note.
    const auto opened_bytes_before_temp = pin_notes::platform::read_file_bytes(opened_path);
    REQUIRE(opened_bytes_before_temp.has_value());
    CHECK(::GetFileAttributesW(temp_file_path.c_str()) != INVALID_FILE_ATTRIBUTES);

    const std::wstring new_promo_path = docs + L"\\new_promo.md";
    int temp_confirm_calls = 0;
    int temp_pick_calls = 0;
    bool allow_promote = false;

    pin_notes::ui::PopOutDialogHooks temp_hooks{};
    temp_hooks.prompt_confirm_yes_no = [&](HWND, std::wstring_view, std::wstring_view) {
        ++temp_confirm_calls;
        return allow_promote;
    };
    temp_hooks.pick_save_file = [&](HWND, std::wstring_view) -> std::optional<std::wstring> {
        ++temp_pick_calls;
        return new_promo_path;
    };
    pop_temp->set_dialog_hooks(std::move(temp_hooks));

    // Step 4a: Decline promotion confirmation.
    CHECK(pop_temp->handle_shortcut('S', true, false));
    CHECK_EQ(temp_confirm_calls, 1);
    CHECK_EQ(temp_pick_calls, 0);

    const pin_notes::core::NoteRecord* temp_rec_declined = coord.store().find(temp_id);
    REQUIRE(temp_rec_declined != nullptr);
    CHECK_EQ(temp_rec_declined->kind, pin_notes::core::NoteKind::Temporary);
    CHECK(::GetFileAttributesW(temp_file_path.c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(::GetFileAttributesW(new_promo_path.c_str()) == INVALID_FILE_ATTRIBUTES);

    // Step 4b: Accept promotion confirmation and promote in place.
    temp_confirm_calls = 0;
    temp_pick_calls = 0;
    allow_promote = true;

    CHECK(pop_temp->handle_shortcut('S', true, false));
    CHECK_EQ(temp_confirm_calls, 1);
    CHECK_EQ(temp_pick_calls, 1);

    const pin_notes::core::NoteRecord* temp_rec_promoted = coord.store().find(temp_id);
    REQUIRE(temp_rec_promoted != nullptr);
    CHECK_EQ(temp_rec_promoted->kind, pin_notes::core::NoteKind::Opened);
    CHECK(::GetFileAttributesW(temp_file_path.c_str()) == INVALID_FILE_ATTRIBUTES);

    const auto promo_bytes = pin_notes::platform::read_file_bytes(new_promo_path);
    REQUIRE(promo_bytes.has_value());
    CHECK(promo_bytes->find("Temp draft") != std::string::npos);
    CHECK_EQ(read_window_text_utf8(pop_temp->hwnd()), std::string("new_promo.md"));

    const auto opened_bytes_after_temp = pin_notes::platform::read_file_bytes(opened_path);
    REQUIRE(opened_bytes_after_temp.has_value());
    CHECK_EQ(*opened_bytes_after_temp, *opened_bytes_before_temp);

    coord.close_all_popouts();
}

TEST(Slice35_Contracts, AppCoordinator_PopOutManifestSyncRefocusAndDirectStoreDelete_PersistsLiveState) {
    pin_notes::test_platform::ScopedTempDir root(L"Slice35_Manifest");
    REQUIRE(root.valid());
    const std::wstring appdata = root.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    const pin_notes::core::SessionIO io = pin_notes::platform::make_session_io(appdata);

    // Arrange: sandboxed coordinator with two Temporary Notes.
    pin_notes::ui::AppCoordinator coord(make_sandbox_services(appdata));
    REQUIRE(coord.init_graphics());

    const pin_notes::core::NoteId t1 = coord.create_temporary_note();
    const pin_notes::core::NoteId t2 = coord.create_temporary_note();
    REQUIRE(t1 != pin_notes::core::kInvalidNoteId);
    REQUIRE(t2 != pin_notes::core::kInvalidNoteId);
    CHECK(coord.edit_note_body(t1, "# One\r\n") > 0u);
    CHECK(coord.edit_note_body(t2, "# Two\r\n") > 0u);

    // Step 2: Open two hidden Pop-Outs and verify immediate session.ini persistence.
    const pin_notes::core::PopOutWindowState init_t1{
        t1, pin_notes::core::LayerMode::AlwaysOnTop, pin_notes::core::WindowBounds{100, 110, 480, 360},
        true};
    const pin_notes::core::PopOutWindowState init_t2{
        t2, pin_notes::core::LayerMode::Normal, pin_notes::core::WindowBounds{150, 160, 500, 380},
        false};

    pin_notes::ui::PopOutWindow* pop_t1 = coord.open_or_focus_popout(t1, &init_t1, false);
    pin_notes::ui::PopOutWindow* pop_t2 = coord.open_or_focus_popout(t2, &init_t2, false);
    REQUIRE(pop_t1 != nullptr);
    REQUIRE(pop_t2 != nullptr);

    const pin_notes::core::SessionLoadResult load1 = pin_notes::core::load_session(io);
    CHECK_EQ(load1.status, pin_notes::core::SessionLoadStatus::Ok);
    REQUIRE(load1.snapshot.popouts.size() == std::size_t{2});

    const auto* st1 = find_popout_state(load1.snapshot.popouts, t1);
    const auto* st2 = find_popout_state(load1.snapshot.popouts, t2);
    REQUIRE(st1 != nullptr);
    REQUIRE(st2 != nullptr);
    CHECK_EQ(st1->note_id, t1);
    CHECK_EQ(st1->layer, pin_notes::core::LayerMode::AlwaysOnTop);
    CHECK(st1->chapters_collapsed);
    CHECK(st1->bounds.width > 0);
    CHECK(st1->bounds.height > 0);

    CHECK_EQ(st2->note_id, t2);
    CHECK_EQ(st2->layer, pin_notes::core::LayerMode::Normal);
    CHECK(!st2->chapters_collapsed);
    CHECK(st2->bounds.width > 0);
    CHECK(st2->bounds.height > 0);

    // Step 3: Refocusing pop_t1 with alternate state must never clobber live state.
    const pin_notes::core::PopOutWindowState alt_state{
        t1, pin_notes::core::LayerMode::DesktopPinned,
        pin_notes::core::WindowBounds{300, 300, 600, 500}, false};
    pin_notes::ui::PopOutWindow* refocused = coord.open_or_focus_popout(t1, &alt_state, false);
    CHECK(refocused == pop_t1);
    CHECK_EQ(pop_t1->layer_mode(), pin_notes::core::LayerMode::AlwaysOnTop);
    CHECK(pop_t1->note_pane().chapters_collapsed());

    // Step 4: WM_CLOSE shrinks persisted manifest immediately; second close returns false.
    ::SendMessageW(pop_t1->hwnd(), WM_CLOSE, 0, 0);
    coord.reap_retired_popouts();

    const pin_notes::core::SessionLoadResult load2 = pin_notes::core::load_session(io);
    CHECK_EQ(load2.status, pin_notes::core::SessionLoadStatus::Ok);
    REQUIRE(load2.snapshot.popouts.size() == std::size_t{1});
    CHECK_EQ(load2.snapshot.popouts[0].note_id, t2);
    CHECK(!coord.close_popout_for_note(t1));

    // Step 5: Direct NoteStore deletion closes only pop_t1 and updates persisted manifest.
    pin_notes::ui::PopOutWindow* reopened_t1 = coord.open_or_focus_popout(t1, nullptr, false);
    REQUIRE(reopened_t1 != nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{2});

    CHECK(coord.store().delete_temporary_note(t1));
    coord.reap_retired_popouts();

    CHECK(coord.find_popout(t1) == nullptr);
    CHECK(coord.find_popout(t2) == pop_t2);
    CHECK_EQ(coord.popout_count(), std::size_t{1});

    const pin_notes::core::SessionLoadResult load3 = pin_notes::core::load_session(io);
    CHECK_EQ(load3.status, pin_notes::core::SessionLoadStatus::Ok);
    REQUIRE(load3.snapshot.popouts.size() == std::size_t{1});
    CHECK_EQ(load3.snapshot.popouts[0].note_id, t2);

    coord.close_all_popouts();
}

TEST(Slice35_Contracts, AppCoordinator_TranslateShortcutMessage_RoutesByRootAndIsolatesMainVsPopOuts) {
    pin_notes::test_platform::ScopedTempDir root(L"Slice35_Routing");
    REQUIRE(root.valid());
    const std::wstring appdata = root.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    bool ctrl_down = false;
    bool shift_down = false;
    int mw_pick_open_calls = 0;

    auto key_hook = [&ctrl_down, &shift_down](int vk) -> SHORT {
        if (vk == VK_CONTROL && ctrl_down) {
            return static_cast<SHORT>(-32768);
        }
        if (vk == VK_SHIFT && shift_down) {
            return static_cast<SHORT>(-32768);
        }
        return 0;
    };

    // Arrange: coordinator, two .md Temporary Notes, hidden MainWindow, two Pop-Outs, foreign HWND.
    pin_notes::ui::AppCoordinator coord(make_sandbox_services(appdata));
    REQUIRE(coord.init_graphics());

    const pin_notes::core::NoteId id_a = coord.create_temporary_note();
    const pin_notes::core::NoteId id_b = coord.create_temporary_note();
    REQUIRE(id_a != pin_notes::core::kInvalidNoteId);
    REQUIRE(id_b != pin_notes::core::kInvalidNoteId);
    CHECK(coord.edit_note_body(id_a, "# A\r\nBody A") > 0u);
    CHECK(coord.edit_note_body(id_b, "# B\r\nBody B") > 0u);

    pin_notes::ui::MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    mw.select_note(id_a);

    pin_notes::ui::PopOutWindow* pop_a = coord.open_or_focus_popout(id_a, nullptr, false);
    pin_notes::ui::PopOutWindow* pop_b = coord.open_or_focus_popout(id_b, nullptr, false);
    REQUIRE(pop_a != nullptr);
    REQUIRE(pop_b != nullptr);

    pin_notes::test_platform::ScopedHiddenWindow foreign(L"S35_Foreign");
    REQUIRE(foreign.valid());

    HWND mw_search = mw.search_edit_hwnd();
    HWND pop_a_editor = pop_a->note_pane().editor_host().hwnd();
    HWND pop_b_editor = pop_b->note_pane().editor_host().hwnd();
    REQUIRE(mw_search != nullptr);
    REQUIRE(pop_a_editor != nullptr);
    REQUIRE(pop_b_editor != nullptr);

    pin_notes::ui::MainWindowDialogHooks mw_hooks{};
    mw_hooks.get_key_state = key_hook;
    mw_hooks.pick_open_file = [&mw_pick_open_calls](HWND) -> std::optional<std::wstring> {
        ++mw_pick_open_calls;
        return std::nullopt;
    };
    mw.set_dialog_hooks(std::move(mw_hooks));

    pin_notes::ui::PopOutDialogHooks pop_a_hooks{};
    pop_a_hooks.get_key_state = key_hook;
    pop_a->set_dialog_hooks(std::move(pop_a_hooks));

    pin_notes::ui::PopOutDialogHooks pop_b_hooks{};
    pop_b_hooks.get_key_state = key_hook;
    pop_b->set_dialog_hooks(std::move(pop_b_hooks));

    REQUIRE(!mw.note_pane().is_edit_mode());
    REQUIRE(!pop_a->note_pane().is_edit_mode());
    REQUIRE(!pop_b->note_pane().is_edit_mode());
    REQUIRE(!mw.note_pane().chapters_collapsed());
    REQUIRE(!pop_a->note_pane().chapters_collapsed());
    REQUIRE(!pop_b->note_pane().chapters_collapsed());
    REQUIRE(mw.layer_mode() == pin_notes::core::LayerMode::Normal);
    REQUIRE(pop_a->layer_mode() == pin_notes::core::LayerMode::Normal);
    REQUIRE(pop_b->layer_mode() == pin_notes::core::LayerMode::Normal);

    // Step 3: Ctrl+E targeting pop_a root HWND toggles Edit Mode only on pop_a.
    ctrl_down = true;
    shift_down = false;
    CHECK(coord.translate_shortcut_message(make_keydown_msg(pop_a->hwnd(), 'E')));
    CHECK(pop_a->note_pane().is_edit_mode());
    CHECK(!mw.note_pane().is_edit_mode());
    CHECK(!pop_b->note_pane().is_edit_mode());

    // Step 4: Ctrl+\ targeting pop_b editor child HWND collapses Chapters only on pop_b.
    ctrl_down = true;
    shift_down = false;
    CHECK(coord.translate_shortcut_message(make_keydown_msg(pop_b_editor, VK_OEM_5)));
    CHECK(pop_b->note_pane().chapters_collapsed());
    CHECK(!mw.note_pane().chapters_collapsed());
    CHECK(!pop_a->note_pane().chapters_collapsed());

    // Step 5: Ctrl+Shift+L targeting mw search child HWND cycles LayerMode only on mw.
    ctrl_down = true;
    shift_down = true;
    CHECK(coord.translate_shortcut_message(make_keydown_msg(mw_search, 'L')));
    CHECK_EQ(mw.layer_mode(), pin_notes::core::LayerMode::AlwaysOnTop);
    CHECK_EQ(pop_a->layer_mode(), pin_notes::core::LayerMode::Normal);
    CHECK_EQ(pop_b->layer_mode(), pin_notes::core::LayerMode::Normal);

    // Step 6: MainWindow-only shortcuts (Ctrl+N/O/F) are rejected on pop_a editor child HWND.
    ctrl_down = true;
    shift_down = false;
    CHECK(!coord.translate_shortcut_message(make_keydown_msg(pop_a_editor, 'N')));
    CHECK(!coord.translate_shortcut_message(make_keydown_msg(pop_a_editor, 'O')));
    CHECK(!coord.translate_shortcut_message(make_keydown_msg(pop_a_editor, 'F')));
    CHECK_EQ(coord.store().notes().size(), std::size_t{2});
    CHECK_EQ(mw_pick_open_calls, 0);

    // Step 7: Foreign HWND is ignored and mutates no window state.
    ctrl_down = true;
    shift_down = false;
    CHECK(!coord.translate_shortcut_message(make_keydown_msg(foreign.hwnd(), 'E')));

    CHECK(pop_a->note_pane().is_edit_mode());
    CHECK(!mw.note_pane().is_edit_mode());
    CHECK(!pop_b->note_pane().is_edit_mode());
    CHECK(pop_b->note_pane().chapters_collapsed());
    CHECK(!mw.note_pane().chapters_collapsed());
    CHECK(!pop_a->note_pane().chapters_collapsed());
    CHECK_EQ(mw.layer_mode(), pin_notes::core::LayerMode::AlwaysOnTop);
    CHECK_EQ(pop_a->layer_mode(), pin_notes::core::LayerMode::Normal);
    CHECK_EQ(pop_b->layer_mode(), pin_notes::core::LayerMode::Normal);

    coord.close_all_popouts();
    mw.destroy();
}
