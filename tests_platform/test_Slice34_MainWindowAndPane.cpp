#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"
#include "NoteEditorTestHelpers.hpp"

#include "core/NoteTypes.hpp"
#include "platform/AppPaths.hpp"
#include "platform/FileWatcher.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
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
#include <shlobj.h>

#include <cstring>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pin_notes::core::LayerMode;
using pin_notes::core::NoteFormat;
using pin_notes::core::NoteId;
using pin_notes::core::kInvalidNoteId;
using pin_notes::platform::FileWatcherStatus;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::platform::make_session_io;
using pin_notes::platform::wide_to_utf8;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::simulate_user_replace;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::MainWindow;
using pin_notes::ui::MainWindowDialogHooks;
using pin_notes::ui::OpenFileStatus;

CoordinatorServices make_headless_services(const std::wstring& appdata_dir) {
    CoordinatorServices svc{};
    svc.session_io = make_session_io(appdata_dir);
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\Test\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    return svc;
}

bool paint_offscreen_and_has_pixels(MainWindow& win, int w, int h) {
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    UniqueGdiObject<HBITMAP> dib(
        ::CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
    UniqueMemoryDc dc(::CreateCompatibleDC(nullptr));
    if (!dib || !dc || bits == nullptr) {
        return false;
    }
    HGDIOBJ old = ::SelectObject(dc.get(), dib.get());
    win.paint_to_dc(dc.get());
    ::SelectObject(dc.get(), old);

    const auto* px = static_cast<const std::uint8_t*>(bits);
    const std::size_t total_bytes = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u;
    std::size_t non_zero = 0;
    for (std::size_t i = 0; i < total_bytes; i += 4) {
        if (px[i] != 0 || px[i + 1] != 0 || px[i + 2] != 0) {
            ++non_zero;
        }
    }
    return non_zero > 100;
}

}  // namespace

TEST(Slice34_MainWindow, HiddenCreationStylesAndOffscreenPaintSmoke) {
    ScopedTempDir tmp(L"S34_MainWin");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const NoteId empty_id = coord.create_temporary_note();
    REQUIRE(empty_id != kInvalidNoteId);

    MainWindow win{coord};
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));
    REQUIRE(win.hwnd() != nullptr);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    const LONG_PTR style = ::GetWindowLongPtrW(win.hwnd(), GWL_STYLE);
    CHECK((style & WS_CLIPCHILDREN) != 0);

    // Paint smoke with empty note (Edit Mode).
    CHECK(paint_offscreen_and_has_pixels(win, 960, 640));

    // Paint smoke with populated Markdown + adversarial printf-like strings.
    CHECK(coord.rename_temporary_note(empty_id, "Adversarial %s %n 100%.md"));
    (void)coord.edit_note_body(empty_id, "# Heading %s %n 100%\r\n- [ ] Check %p\r\nParagraph.");
    win.note_pane().set_edit_mode(coord.store(), false);
    CHECK(paint_offscreen_and_has_pixels(win, 960, 640));

    // Resize smoke via SetWindowPos without showing.
    ::SetWindowPos(win.hwnd(), nullptr, 0, 0, 720, 480,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(paint_offscreen_and_has_pixels(win, 720, 480));

    win.destroy();
    CHECK(win.hwnd() == nullptr);
}

TEST(Slice34_NotePane, EmptyNoteAutoEditAndViewEditSwitching) {
    ScopedTempDir tmp(L"S34_PaneMode");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring md_w = docs + L"\\tasks.md";
    REQUIRE(write_file_bytes(md_w, "# Tasks\r\n- [ ] First task\r\n"));
    const auto md_u8 = wide_to_utf8(md_w);
    REQUIRE(md_u8.has_value());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const NoteId blank_id = coord.create_temporary_note();
    const auto opened = coord.open_file_from_path(*md_u8);
    REQUIRE(opened.status == OpenFileStatus::Ok);

    MainWindow win{coord};
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));

    // Select blank note -> auto-Edit Mode.
    win.select_note(blank_id);
    CHECK(win.note_pane().is_edit_mode());
    CHECK(win.note_pane().editor_host().is_visible());

    // Simulate user typing into RICHEDIT50W -> updates NoteStore.
    simulate_user_replace(win.note_pane().editor_host().hwnd(), 0, 0, L"Typed in edit");
    CHECK_EQ(coord.store().find(blank_id)->body, std::string("Typed in edit"));

    // Select non-empty Markdown note -> defaults to View Mode.
    win.select_note(opened.note_id);
    CHECK(!win.note_pane().is_edit_mode());
    CHECK(!win.note_pane().editor_host().is_visible());

    // Paint to populate ViewLayout, then verify checkbox hit target and toggle.
    CHECK(paint_offscreen_and_has_pixels(win, 960, 640));
    REQUIRE(!win.note_pane().view_layout().checkbox_targets.empty());
    const std::size_t mark_offset = win.note_pane().view_layout().checkbox_targets[0].mark_offset;
    const std::uint64_t rev = coord.store().find(opened.note_id)->content_revision;
    const auto toggled = coord.toggle_checkbox(opened.note_id, rev, mark_offset);
    CHECK(toggled.patched);
    CHECK_EQ(coord.store().find(opened.note_id)->body, std::string("# Tasks\r\n- [x] First task\r\n"));

    // Ctrl+E toggles View <-> Edit.
    CHECK(win.handle_shortcut('E', true, false));
    CHECK(win.note_pane().is_edit_mode());
    CHECK(win.handle_shortcut('E', true, false));
    CHECK(!win.note_pane().is_edit_mode());

    win.destroy();
}

TEST(Slice34_NotePane, MarkdownVsTxtChaptersPanelAndHeadingJump) {
    ScopedTempDir tmp(L"S34_Chapters");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    std::string long_md = "# Intro\r\n\r\n";
    for (int i = 0; i < 40; ++i) {
        long_md += "Filler paragraph line number " + std::to_string(i) + ".\r\n\r\n";
    }
    long_md += "## Deep Section\r\n\r\nTarget content.\r\n";

    const std::wstring md_w = docs + L"\\doc.md";
    const std::wstring txt_w = docs + L"\\plain.txt";
    REQUIRE(write_file_bytes(md_w, long_md));
    REQUIRE(write_file_bytes(txt_w, "# Not a heading\r\nPlain text only.\r\n"));

    const auto md_u8 = wide_to_utf8(md_w);
    const auto txt_u8 = wide_to_utf8(txt_w);
    REQUIRE(md_u8.has_value() && txt_u8.has_value());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const auto open_md = coord.open_file_from_path(*md_u8);
    const auto open_txt = coord.open_file_from_path(*txt_u8);
    REQUIRE(open_md.status == OpenFileStatus::Ok && open_txt.status == OpenFileStatus::Ok);

    MainWindow win{coord};
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));

    // Markdown note shows Chapters Panel and jumps to heading 1 (switching from Edit -> View).
    win.select_note(open_md.note_id);
    CHECK(win.note_pane().shows_chapters_panel(coord.store()));
    CHECK(paint_offscreen_and_has_pixels(win, 960, 640));
    REQUIRE(win.note_pane().parsed_document().headings.size() == 2);

    win.note_pane().set_edit_mode(coord.store(), true);
    CHECK(win.note_pane().is_edit_mode());
    CHECK(win.note_pane().jump_to_heading(coord.store(), 1));
    CHECK(!win.note_pane().is_edit_mode());
    CHECK(win.note_pane().view_scroll_y_dip() > 50.0f);

    // Ctrl+\ collapses and expands Chapters Panel on .md.
    CHECK(win.handle_shortcut(VK_OEM_5, true, false));
    CHECK(win.note_pane().chapters_collapsed());
    CHECK(!win.note_pane().shows_chapters_panel(coord.store()));
    CHECK(win.handle_shortcut(VK_OEM_5, true, false));
    CHECK(!win.note_pane().chapters_collapsed());
    CHECK(win.note_pane().shows_chapters_panel(coord.store()));

    // Plain .txt note completely omits Chapters Panel and Ctrl+\ is a no-op.
    win.select_note(open_txt.note_id);
    CHECK(!win.note_pane().shows_chapters_panel(coord.store()));
    const bool collapsed_before = win.note_pane().chapters_collapsed();
    (void)win.handle_shortcut(VK_OEM_5, true, false);
    CHECK_EQ(win.note_pane().chapters_collapsed(), collapsed_before);

    win.destroy();
}

TEST(Slice34_MainWindow, SearchFilterLiveNarrowingAndShortcuts) {
    ScopedTempDir tmp(L"S34_Search");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const NoteId n1 = coord.create_temporary_note();
    CHECK(coord.rename_temporary_note(n1, "Groceries.md"));
    (void)coord.edit_note_body(n1, "Buy milk and eggs");

    const NoteId n2 = coord.create_temporary_note();
    CHECK(coord.rename_temporary_note(n2, "Project Plan.md"));
    (void)coord.edit_note_body(n2, "Milk budget for sprint");

    MainWindow win{coord};
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));
    CHECK_EQ(win.filtered_note_ids().size(), std::size_t{2});

    // Live filter via Search EDIT control.
    ::SetWindowTextW(win.search_edit_hwnd(), L"project milk");
    REQUIRE(win.filtered_note_ids().size() == 1);
    CHECK_EQ(win.filtered_note_ids()[0], n2);

    // Clear query restores all notes.
    ::SetWindowTextW(win.search_edit_hwnd(), L"");
    CHECK_EQ(win.filtered_note_ids().size(), std::size_t{2});

    // Ctrl+N creates a new Temporary Note.
    CHECK(win.handle_shortcut('N', true, false));
    CHECK_EQ(coord.store().notes().size(), std::size_t{3});

    // Ctrl+Shift+L cycles Layer Mode.
    CHECK_EQ(win.layer_mode(), LayerMode::Normal);
    CHECK(win.handle_shortcut('L', true, true));
    CHECK_EQ(win.layer_mode(), LayerMode::AlwaysOnTop);
    CHECK(win.handle_shortcut('L', true, true));
    CHECK_EQ(win.layer_mode(), LayerMode::DesktopPinned);
    CHECK(win.handle_shortcut('L', true, true));
    CHECK_EQ(win.layer_mode(), LayerMode::Normal);

    win.destroy();
}

TEST(Slice34_MainWindow, BannersDec013AndDirtyQuitSafetyPrompt) {
    ScopedTempDir tmp(L"S34_BannersQuit");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring file_w = docs + L"\\dirty.md";
    REQUIRE(write_file_bytes(file_w, "Disk v1"));
    const auto file_u8 = wide_to_utf8(file_w);
    REQUIRE(file_u8.has_value());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const auto opened = coord.open_file_from_path(*file_u8);
    REQUIRE(opened.status == OpenFileStatus::Ok);
    (void)coord.edit_note_body(opened.note_id, "Local dirty");

    MainWindow win{coord};
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));
    win.select_note(opened.note_id);

    // DEC-013 watcher status banners.
    win.set_watcher_status_override(FileWatcherStatus{62, 2, 0});
    CHECK(win.note_pane().watcher_warning() == pin_notes::ui::kDefaultWatcherCapWarningText);
    CHECK(paint_offscreen_and_has_pixels(win, 960, 640));

    win.set_watcher_status_override(FileWatcherStatus{1, 0, 1});
    CHECK(win.note_pane().watcher_warning() == pin_notes::ui::kDefaultWatcherOfflineWarningText);
    CHECK(paint_offscreen_and_has_pixels(win, 960, 640));

    win.set_watcher_status_override(std::nullopt);
    CHECK(win.note_pane().watcher_warning().empty());

    // Dirty Quit prompt: Cancel aborts quit, Discard allows quit without modal MessageBoxW.
    int prompt_calls = 0;
    int next_choice = IDCANCEL;
    MainWindowDialogHooks hooks{};
    hooks.prompt_save_discard_cancel = [&](HWND, std::wstring_view, std::wstring_view) {
        ++prompt_calls;
        return next_choice;
    };
    win.set_dialog_hooks(std::move(hooks));

    CHECK(!win.request_quit());
    CHECK_EQ(prompt_calls, 1);
    CHECK(win.hwnd() != nullptr);

    next_choice = IDNO;  // Discard
    CHECK(win.request_quit());
    CHECK_EQ(prompt_calls, 2);
    CHECK(win.hwnd() == nullptr);
}

TEST(Slice34_NotePane, ConflictBannerButtonsAndMouseWheelScroll) {
    ScopedTempDir tmp(L"S34_ConflictUI");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    std::string body = "# Top\r\n\r\n";
    for (int i = 0; i < 45; ++i) {
        body += "Scrollable line " + std::to_string(i) + "\r\n\r\n";
    }
    const std::wstring file_w = docs + L"\\conflict.md";
    REQUIRE(write_file_bytes(file_w, body));
    const auto file_u8 = wide_to_utf8(file_w);
    REQUIRE(file_u8.has_value());

    std::uint64_t clock_ms = 2000;
    CoordinatorServices svc = make_headless_services(appdata);
    svc.now_ms = [&clock_ms]() { return clock_ms; };
    AppCoordinator coord{std::move(svc)};
    REQUIRE(coord.init_graphics());
    const auto opened = coord.open_file_from_path(*file_u8);
    REQUIRE(opened.status == OpenFileStatus::Ok);

    MainWindow win{coord};
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));
    win.select_note(opened.note_id);
    CHECK(paint_offscreen_and_has_pixels(win, 960, 640));

    // Scroll View Mode down via mousewheel.
    win.note_pane().scroll_view_by(96.0f);
    CHECK(win.note_pane().view_scroll_y_dip() > 0.0f);

    // Edit locally and modify externally -> raises conflict banner with Keep & Reload buttons.
    (void)coord.edit_note_body(opened.note_id, "Local unsaved edits");
    REQUIRE(write_file_bytes(file_w, "Fresh disk version"));
    const std::vector<std::string> keys = {coord.store().find(opened.note_id)->canonical_key};
    clock_ms += 500;
    (void)coord.process_dirty_keys(keys, clock_ms);
    REQUIRE(coord.store().find(opened.note_id)->sync.external_change_pending);
    CHECK(paint_offscreen_and_has_pixels(win, 960, 640));

    // Click [Keep Local Edits] button via NotePaneView mouse handlers.
    const RECT keep_rc = win.note_pane().keep_button_rect_px();
    REQUIRE(keep_rc.right > keep_rc.left);
    const int kx = (keep_rc.left + keep_rc.right) / 2;
    const int ky = (keep_rc.top + keep_rc.bottom) / 2;
    CHECK(win.note_pane().handle_lbutton_down(coord.store(), kx, ky));
    CHECK(win.note_pane().handle_lbutton_up(coord.store(), kx, ky));
    CHECK(!coord.store().find(opened.note_id)->sync.external_change_pending);
    CHECK(coord.store().find(opened.note_id)->sync.dirty);

    // Re-raise conflict and click [Reload from Disk].
    REQUIRE(write_file_bytes(file_w, "Fresh disk version 2"));
    clock_ms += 500;
    (void)coord.process_dirty_keys(keys, clock_ms);
    REQUIRE(coord.store().find(opened.note_id)->sync.external_change_pending);
    CHECK(paint_offscreen_and_has_pixels(win, 960, 640));

    const RECT reload_rc = win.note_pane().reload_button_rect_px();
    REQUIRE(reload_rc.right > reload_rc.left);
    const int rx = (reload_rc.left + reload_rc.right) / 2;
    const int ry = (reload_rc.top + reload_rc.bottom) / 2;
    CHECK(win.note_pane().handle_lbutton_down(coord.store(), rx, ry));
    CHECK(win.note_pane().handle_lbutton_up(coord.store(), rx, ry));
    CHECK_EQ(coord.store().find(opened.note_id)->body, std::string("Fresh disk version 2"));
    CHECK(coord.store().find(opened.note_id)->sync.is_clean());

    win.destroy();
}

TEST(Slice34_MainWindow, ShortcutSaveAndSaveAsPromotionViaHooks) {
    ScopedTempDir tmp(L"S34_SaveHooks");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const NoteId temp_id = coord.create_temporary_note();
    (void)coord.edit_note_body(temp_id, "Body to promote");

    MainWindow win{coord};
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));
    win.select_note(temp_id);

    const std::wstring target_w = docs + L"\\saved_via_hook.txt";
    int confirm_calls = 0;
    MainWindowDialogHooks hooks{};
    hooks.prompt_confirm_yes_no = [&](HWND, std::wstring_view, std::wstring_view) {
        ++confirm_calls;
        return true;
    };
    hooks.pick_save_file = [&](HWND, std::wstring_view) -> std::optional<std::wstring> {
        return target_w;
    };
    win.set_dialog_hooks(std::move(hooks));

    // Ctrl+S on a Temporary Note triggers Save As... with confirmation prompt.
    CHECK(win.handle_shortcut('S', true, false));
    CHECK_EQ(confirm_calls, 1);
    const auto fmt = coord.store().effective_format(temp_id);
    REQUIRE(fmt.has_value());
    CHECK_EQ(*fmt, NoteFormat::PlainText);
    CHECK(!win.note_pane().shows_chapters_panel(coord.store()));

    // Subsequent edit + Ctrl+S saves directly without prompting Save As again.
    (void)coord.edit_note_body(temp_id, "Updated after promote");
    CHECK(win.handle_shortcut('S', true, false));
    CHECK_EQ(confirm_calls, 1);
    CHECK(coord.store().find(temp_id)->sync.is_clean());

    win.destroy();
}

TEST(Slice34_MainWindow, NormalQuitPersistsFinalWindowStateAcrossPostDestroySave) {
    ScopedTempDir tmp(L"S34_QuitPersist");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const NoteId id = coord.create_temporary_note();
    (void)coord.edit_note_body(id, "# Heading\r\nBody");

    MainWindow win{coord};
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));
    CHECK(win.handle_shortcut('L', true, true));  // Normal -> AlwaysOnTop
    CHECK_EQ(win.layer_mode(), LayerMode::AlwaysOnTop);
    CHECK(win.handle_shortcut(VK_OEM_5, true, false));  // Collapse chapters
    CHECK(win.note_pane().chapters_collapsed());

    // Normal quit destroys hwnd_, then mirror AppCoordinator::run()'s post-loop save.
    CHECK(win.request_quit());
    CHECK(win.hwnd() == nullptr);
    MSG qmsg{};
    while (::PeekMessageW(&qmsg, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE) != FALSE) {
    }
    REQUIRE(coord.save_session_manifest().ok);

    // Reload from session.ini and verify mutated layer & chapters_collapsed survived!
    AppCoordinator reloaded{make_headless_services(appdata)};
    const auto load_res = reloaded.load_and_hydrate_session();
    CHECK_EQ(load_res.status, pin_notes::core::SessionLoadStatus::Ok);
    CHECK_EQ(reloaded.loaded_main_window_state().layer, LayerMode::AlwaysOnTop);
    CHECK(reloaded.loaded_main_window_state().chapters_collapsed);
}

TEST(Slice34_MainWindow, HiddenStartupPreservesPersistedLayerMode) {
    ScopedTempDir tmp(L"S34_HiddenLayer");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    pin_notes::core::SessionSnapshot snap{};
    snap.main_window.visible = false;
    snap.main_window.layer = LayerMode::DesktopPinned;
    snap.main_window.chapters_collapsed = true;

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    coord.hydrate_session_notes(snap);

    MainWindow win{coord};
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
    CHECK_EQ(win.layer_mode(), LayerMode::DesktopPinned);
    CHECK_EQ(win.capture_window_state().layer, LayerMode::DesktopPinned);
    CHECK(win.note_pane().chapters_collapsed());

    win.destroy();
}

TEST(Slice34_MainWindow, SaveAsCollisionDeclineVsAcceptViaHooks) {
    ScopedTempDir tmp(L"S34_SaveAsColl");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring target_w = docs + L"\\target.md";
    REQUIRE(write_file_bytes(target_w, "Original target"));
    const auto target_u8 = wide_to_utf8(target_w);
    REQUIRE(target_u8.has_value());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const auto opened_target = coord.open_file_from_path(*target_u8);
    REQUIRE(opened_target.status == OpenFileStatus::Ok);
    const NoteId temp_id = coord.create_temporary_note();
    (void)coord.edit_note_body(temp_id, "Replacement content");

    MainWindow win{coord};
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));
    win.select_note(temp_id);

    int confirm_count = 0;
    bool accept_second_prompt = false;
    MainWindowDialogHooks hooks{};
    hooks.prompt_confirm_yes_no = [&](HWND, std::wstring_view, std::wstring_view) {
        ++confirm_count;
        return (confirm_count == 1) ? true : accept_second_prompt;
    };
    hooks.pick_save_file = [&](HWND, std::wstring_view) -> std::optional<std::wstring> {
        return target_w;
    };
    win.set_dialog_hooks(std::move(hooks));

    // 1. Decline collision prompt -> both notes and target disk bytes remain untouched.
    CHECK(win.handle_shortcut('S', true, true));
    CHECK_EQ(confirm_count, 2);
    CHECK(coord.store().find(opened_target.note_id) != nullptr);
    CHECK(coord.store().find(temp_id) != nullptr);
    const auto disk_declined = pin_notes::platform::read_file_bytes(target_w);
    REQUIRE(disk_declined.has_value());
    CHECK_EQ(*disk_declined, std::string("Original target"));

    // 2. Accept collision prompt -> evicts opened_target and overwrites target.md cleanly.
    confirm_count = 0;
    accept_second_prompt = true;
    CHECK(win.handle_shortcut('S', true, true));
    CHECK_EQ(confirm_count, 2);
    CHECK(coord.store().find(opened_target.note_id) == nullptr);
    CHECK(coord.store().find(temp_id) != nullptr);
    const auto disk_accepted = pin_notes::platform::read_file_bytes(target_w);
    REQUIRE(disk_accepted.has_value());
    CHECK_EQ(*disk_accepted, std::string("Replacement content"));

    win.destroy();
}

TEST(Slice34_MainWindow, LeftPanelClippedNewButtonDropFilesAndShortcutMessageGuards) {
    ScopedTempDir tmp(L"S34_LeftDropShort");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    const std::wstring subdir = tmp.create_subdir(L"docs\\folder");
    REQUIRE(!appdata.empty() && !docs.empty() && !subdir.empty());

    const std::wstring good_md = docs + L"\\drop_ok.md";
    const std::wstring bad_ext = docs + L"\\ignored.bin";
    REQUIRE(write_file_bytes(good_md, "# Dropped\r\nVisit [Site](https://example.com)"));
    REQUIRE(write_file_bytes(bad_ext, "binary"));

    std::vector<std::string> opened_links;
    CoordinatorServices svc = make_headless_services(appdata);
    svc.open_hyperlink = [&](std::string_view href) {
        opened_links.emplace_back(href);
        return true;
    };
    AppCoordinator coord{std::move(svc)};
    REQUIRE(coord.init_graphics());
    for (int i = 0; i < 30; ++i) {
        (void)coord.create_temporary_note();
    }

    MainWindow win{coord};
    REQUIRE(win.create(::GetModuleHandleW(nullptr), 0, false));
    ::SetWindowPos(win.hwnd(), nullptr, 0, 0, 960, 420,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    // 1. Scroll Left Panel down past Temporary Notes header -> + New button must be clipped out.
    const RECT list_rc = win.left_list_rect_px();
    REQUIRE(list_rc.right > list_rc.left && list_rc.bottom > list_rc.top);
    POINT wheel_pt{(list_rc.left + list_rc.right) / 2, (list_rc.top + list_rc.bottom) / 2};
    ::ClientToScreen(win.hwnd(), &wheel_pt);
    ::SendMessageW(win.hwnd(), WM_MOUSEWHEEL,
                   MAKEWPARAM(0, static_cast<SHORT>(-WHEEL_DELTA * 8)),
                   MAKELPARAM(wheel_pt.x, wheel_pt.y));

    const RECT new_btn_after_scroll = win.new_temp_button_rect_px();
    CHECK(new_btn_after_scroll.right <= new_btn_after_scroll.left ||
          new_btn_after_scroll.bottom <= new_btn_after_scroll.top);

    // Clicking above left_list_px_.top (where unclipped + New would have scrolled) must NOT add a note.
    const std::size_t count_before_click = coord.store().notes().size();
    const int ghost_x = static_cast<int>(list_rc.right - 20);
    const int ghost_y = static_cast<int>(list_rc.top - 10);
    ::SendMessageW(win.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ghost_x, ghost_y));
    ::SendMessageW(win.hwnd(), WM_LBUTTONUP, 0, MAKELPARAM(ghost_x, ghost_y));
    CHECK_EQ(coord.store().notes().size(), count_before_click);

    // 2. WM_DROPFILES ignores directories and non-.md/.txt, opens valid .md.
    std::wstring double_nul_paths = subdir;
    double_nul_paths.push_back(L'\0');
    double_nul_paths.append(bad_ext);
    double_nul_paths.push_back(L'\0');
    double_nul_paths.append(good_md);
    double_nul_paths.push_back(L'\0');
    double_nul_paths.push_back(L'\0');
    const std::size_t total_bytes =
        sizeof(DROPFILES) + double_nul_paths.size() * sizeof(wchar_t);
    HGLOBAL hmem = ::GlobalAlloc(GHND, total_bytes);
    REQUIRE(hmem != nullptr);
    auto* df = static_cast<DROPFILES*>(::GlobalLock(hmem));
    REQUIRE(df != nullptr);
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    std::memcpy(reinterpret_cast<char*>(df) + sizeof(DROPFILES), double_nul_paths.data(),
                double_nul_paths.size() * sizeof(wchar_t));
    ::GlobalUnlock(hmem);
    ::SendMessageW(win.hwnd(), WM_DROPFILES, reinterpret_cast<WPARAM>(hmem), 0);

    CHECK_EQ(coord.store().notes().size(), count_before_click + 1u);
    const auto* active_rec = coord.store().find(coord.active_note_id());
    REQUIRE(active_rec != nullptr);
    CHECK_EQ(active_rec->title, std::string("drop_ok.md"));

    // 3. Coordinator hyperlink hook receives link clicks without launching ShellExecuteW.
    CHECK(coord.open_hyperlink("https://example.com"));
    REQUIRE(opened_links.size() == std::size_t{1});
    CHECK_EQ(opened_links[0], std::string("https://example.com"));

    // 4. translate_shortcut_message guards: child HWND Ctrl+E works; repeat, AltGr, foreign rejected.
    bool fake_ctrl = true;
    bool fake_shift = false;
    bool fake_alt = false;
    MainWindowDialogHooks hooks{};
    hooks.get_key_state = [&](int vk) -> SHORT {
        if (vk == VK_CONTROL) return fake_ctrl ? static_cast<SHORT>(0x8000) : 0;
        if (vk == VK_SHIFT) return fake_shift ? static_cast<SHORT>(0x8000) : 0;
        if (vk == VK_MENU) return fake_alt ? static_cast<SHORT>(0x8000) : 0;
        return 0;
    };
    win.set_dialog_hooks(std::move(hooks));

    const bool initial_edit = win.note_pane().is_edit_mode();
    MSG child_msg{};
    child_msg.hwnd = win.search_edit_hwnd();
    child_msg.message = WM_KEYDOWN;
    child_msg.wParam = 'E';
    child_msg.lParam = 0;
    CHECK(win.translate_shortcut_message(child_msg));
    CHECK_EQ(win.note_pane().is_edit_mode(), !initial_edit);

    // Auto-repeat bit 30 rejected.
    child_msg.lParam = static_cast<LPARAM>(1u << 30);
    CHECK(!win.translate_shortcut_message(child_msg));
    CHECK_EQ(win.note_pane().is_edit_mode(), !initial_edit);

    // Ctrl+Alt (AltGr) rejected.
    child_msg.lParam = 0;
    fake_alt = true;
    CHECK(!win.translate_shortcut_message(child_msg));
    fake_alt = false;

    // Foreign HWND rejected.
    pin_notes::test_platform::ScopedHiddenWindow foreign(L"S34_Foreign");
    REQUIRE(foreign.valid());
    MSG foreign_msg = child_msg;
    foreign_msg.hwnd = foreign.hwnd();
    CHECK(!win.translate_shortcut_message(foreign_msg));

    win.destroy();
}
