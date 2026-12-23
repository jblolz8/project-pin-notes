#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"
#include "NoteEditorTestHelpers.hpp"

#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/PopOutWindow.hpp"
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

using pin_notes::core::LayerMode;
using pin_notes::core::MainWindowState;
using pin_notes::core::NoteFormat;
using pin_notes::core::NoteId;
using pin_notes::core::NoteKind;
using pin_notes::core::NoteRecord;
using pin_notes::core::OpenedNoteEntry;
using pin_notes::core::PopOutWindowState;
using pin_notes::core::SessionLoadStatus;
using pin_notes::core::SessionSnapshot;
using pin_notes::core::WindowBounds;
using pin_notes::core::kInvalidNoteId;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::platform::make_session_io;
using pin_notes::platform::read_file_bytes;
using pin_notes::platform::wide_to_utf8;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::simulate_user_replace;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::MainWindow;
using pin_notes::ui::MainWindowDialogHooks;
using pin_notes::ui::OpenFileStatus;
using pin_notes::ui::PopOutDialogHooks;
using pin_notes::ui::PopOutWindow;

CoordinatorServices make_headless_services(const std::wstring& appdata_dir,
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

bool paint_popout_offscreen_has_pixels(PopOutWindow& win, int w, int h) {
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

TEST(Slice35_PopOut, MaxOnePerNoteAndRefocusKeepsMainList) {
    ScopedTempDir tmp(L"S35_MaxOne");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const NoteId note_id = coord.create_temporary_note();
    REQUIRE(note_id != kInvalidNoteId);
    (void)coord.edit_note_body(note_id, "# PopOut Note\r\nBody text.\r\n");

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));

    // Invalid and missing IDs must not spawn Pop-Outs.
    CHECK(coord.open_or_focus_popout(kInvalidNoteId, nullptr, false) == nullptr);
    CHECK(coord.open_or_focus_popout(99999, nullptr, false) == nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{0});

    // First open spawns a single hidden Pop-Out Window.
    PopOutWindow* p1 = coord.open_or_focus_popout(note_id, nullptr, false);
    REQUIRE(p1 != nullptr);
    REQUIRE(p1->hwnd() != nullptr);
    CHECK(::IsWindowVisible(p1->hwnd()) == FALSE);
    CHECK_EQ(coord.popout_count(), std::size_t{1});
    CHECK_EQ(p1->note_id(), note_id);
    CHECK_EQ(coord.find_popout(note_id), p1);

    // Distinct window class and NO drag-and-drop acceptance (WS_EX_ACCEPTFILES == 0).
    wchar_t cls_buf[128]{};
    const int cls_len = ::GetClassNameW(p1->hwnd(), cls_buf, 128);
    REQUIRE(cls_len > 0);
    CHECK(std::wstring_view(cls_buf, static_cast<std::size_t>(cls_len)) ==
          PopOutWindow::kWindowClassName);
    const LONG_PTR ex_style = ::GetWindowLongPtrW(p1->hwnd(), GWL_EXSTYLE);
    CHECK_EQ((ex_style & WS_EX_ACCEPTFILES), LONG_PTR{0});

    // Second open focuses existing Pop-Out without creating a duplicate or showing hidden test HWND.
    HWND first_hwnd = p1->hwnd();
    PopOutWindow* p2 = coord.open_or_focus_popout(note_id, nullptr, false);
    CHECK_EQ(p2, p1);
    CHECK_EQ(p2->hwnd(), first_hwnd);
    CHECK_EQ(coord.popout_count(), std::size_t{1});
    CHECK(::IsWindowVisible(p2->hwnd()) == FALSE);

    // Note remains listed in MainWindow and NoteStore.
    REQUIRE(coord.store().find(note_id) != nullptr);
    REQUIRE(main_win.filtered_note_ids().size() == std::size_t{1});
    CHECK_EQ(main_win.filtered_note_ids()[0], note_id);

    coord.close_all_popouts();
    main_win.destroy();
}

TEST(Slice35_Sync, BidirectionalEditsCheckboxesAndExternalReload) {
    ScopedTempDir tmp(L"S35_LiveSync");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring opened_w = docs + L"\\shared.md";
    REQUIRE(write_file_bytes(opened_w, "\xEF\xBB\xBF# Shared\r\n- [ ] Task A\r\n"));
    const auto opened_u8 = wide_to_utf8(opened_w);
    REQUIRE(opened_u8.has_value());

    std::uint64_t clock_ms = 1000;
    AppCoordinator coord{make_headless_services(appdata, &clock_ms)};
    REQUIRE(coord.init_graphics());

    const NoteId temp_id = coord.create_temporary_note();
    (void)coord.edit_note_body(temp_id, "- [ ] Temp Item\r\n");
    const auto open_res = coord.open_file_from_path(*opened_u8);
    REQUIRE(open_res.status == OpenFileStatus::Ok);
    const NoteId open_id = open_res.note_id;

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    main_win.select_note(open_id);

    PopOutWindow* pop_open = coord.open_or_focus_popout(open_id, nullptr, false);
    PopOutWindow* pop_temp = coord.open_or_focus_popout(temp_id, nullptr, false);
    REQUIRE(pop_open != nullptr && pop_temp != nullptr);

    // 1. Checkbox toggle in PopOut View Mode for Clean Opened Note writes to disk (with BOM/CRLF),
    //    suppresses self-write reload, and immediately reflects in MainWindow.
    CHECK(!pop_open->note_pane().is_edit_mode());
    CHECK(paint_popout_offscreen_has_pixels(*pop_open, 520, 480));
    REQUIRE(!pop_open->note_pane().view_layout().checkbox_targets.empty());
    const auto& cb_target = pop_open->note_pane().view_layout().checkbox_targets[0];
    const auto rev_before_cb = coord.store().find(open_id)->content_revision;
    const auto cb_res = coord.toggle_checkbox(open_id, rev_before_cb, cb_target.mark_offset);
    CHECK(cb_res.patched);
    CHECK_EQ(coord.store().find(open_id)->body, std::string("# Shared\r\n- [x] Task A\r\n"));
    CHECK_EQ(coord.store().find(open_id)->content_revision, rev_before_cb + 1);

    // Disk file updated with BOM preserved, and watcher event suppressed.
    const auto disk_after_cb = read_file_bytes(opened_w);
    REQUIRE(disk_after_cb.has_value());
    CHECK_EQ(*disk_after_cb, std::string("\xEF\xBB\xBF# Shared\r\n- [x] Task A\r\n"));
    clock_ms += 100;
    const std::vector<std::string> open_keys = {coord.store().find(open_id)->canonical_key};
    (void)coord.process_dirty_keys(open_keys, clock_ms);
    CHECK_EQ(coord.store().find(open_id)->content_revision, rev_before_cb + 1);

    // MainWindow editor host synced immediately without echo.
    main_win.note_pane().set_edit_mode(coord.store(), true);
    CHECK_EQ(main_win.note_pane().editor_host().loaded_revision(), rev_before_cb + 1);
    CHECK_EQ(main_win.note_pane().editor_host().read_cr_text_utf8(),
             std::string("# Shared\r- [x] Task A\r"));

    // 2. Checkbox toggle on Temporary Note auto-persists temp/<id>.md.
    CHECK(paint_popout_offscreen_has_pixels(*pop_temp, 520, 480));
    REQUIRE(!pop_temp->note_pane().view_layout().checkbox_targets.empty());
    const auto temp_cb_off = pop_temp->note_pane().view_layout().checkbox_targets[0].mark_offset;
    const auto temp_rev = coord.store().find(temp_id)->content_revision;
    CHECK(coord.toggle_checkbox(temp_id, temp_rev, temp_cb_off).patched);
    const auto temp_disk = read_file_bytes(appdata + L"\\temp\\" + std::to_wstring(temp_id) + L".md");
    REQUIRE(temp_disk.has_value());
    CHECK_EQ(*temp_disk, std::string("- [x] Temp Item\r\n"));

    // 3. Edit in PopOut RICHEDIT50W immediately syncs to MainWindow with zero self-echo loop.
    pop_open->note_pane().set_edit_mode(coord.store(), true);
    const auto rev_before_pop_edit = coord.store().find(open_id)->content_revision;
    simulate_user_replace(pop_open->note_pane().editor_host().hwnd(), 0, -1, L"Edited in PopOut");
    CHECK_EQ(coord.store().find(open_id)->body, std::string("Edited in PopOut"));
    CHECK_EQ(coord.store().find(open_id)->content_revision, rev_before_pop_edit + 1);
    CHECK_EQ(main_win.note_pane().editor_host().loaded_revision(), rev_before_pop_edit + 1);
    CHECK_EQ(main_win.note_pane().editor_host().read_cr_text_utf8(),
             std::string("Edited in PopOut"));
    CHECK_EQ(pop_open->note_pane().editor_host().loaded_revision(), rev_before_pop_edit + 1);

    // 4. Edit in MainWindow RICHEDIT50W immediately syncs back to PopOutWindow.
    const auto rev_before_main_edit = coord.store().find(open_id)->content_revision;
    simulate_user_replace(main_win.note_pane().editor_host().hwnd(), 0, -1, L"Edited in Main");
    CHECK_EQ(coord.store().find(open_id)->body, std::string("Edited in Main"));
    CHECK_EQ(coord.store().find(open_id)->content_revision, rev_before_main_edit + 1);
    CHECK_EQ(pop_open->note_pane().editor_host().loaded_revision(), rev_before_main_edit + 1);
    CHECK_EQ(pop_open->note_pane().editor_host().read_cr_text_utf8(),
             std::string("Edited in Main"));

    // 5. Save and trigger external reload -> updates BOTH MainWindow and PopOutWindow.
    CHECK_EQ(coord.save_note(open_id).status, pin_notes::ui::SaveNoteStatus::Saved);
    REQUIRE(write_file_bytes(opened_w, "\xEF\xBB\xBF# External Reload\r\nFresh body\r\n"));
    clock_ms += 5000;
    const auto rev_before_reload = coord.store().find(open_id)->content_revision;
    (void)coord.process_dirty_keys(open_keys, clock_ms);
    CHECK_EQ(coord.store().find(open_id)->body, std::string("# External Reload\r\nFresh body\r\n"));
    CHECK_EQ(coord.store().find(open_id)->content_revision, rev_before_reload + 1);
    CHECK_EQ(main_win.note_pane().editor_host().loaded_revision(), rev_before_reload + 1);
    CHECK_EQ(pop_open->note_pane().editor_host().loaded_revision(), rev_before_reload + 1);

    coord.close_all_popouts();
    main_win.destroy();
}

TEST(Slice35_Format, MarkdownVsTxtAndSaveAsInPlaceUpdateAndEviction) {
    ScopedTempDir tmp(L"S35_FormatSaveAs");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring existing_txt_w = docs + L"\\target.txt";
    REQUIRE(write_file_bytes(existing_txt_w, "Existing plain text\r\n"));
    const auto existing_txt_u8 = wide_to_utf8(existing_txt_w);
    REQUIRE(existing_txt_u8.has_value());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());

    const NoteId md_id = coord.create_temporary_note();
    (void)coord.edit_note_body(md_id, "# Chapter One\r\nSome markdown.\r\n");
    const auto open_txt = coord.open_file_from_path(*existing_txt_u8);
    REQUIRE(open_txt.status == OpenFileStatus::Ok);
    const NoteId txt_id = open_txt.note_id;

    PopOutWindowState md_state{md_id, LayerMode::Normal, WindowBounds{120, 120, 620, 480}, false};
    PopOutWindowState txt_state{txt_id, LayerMode::Normal, WindowBounds{160, 160, 620, 480}, false};
    PopOutWindow* pop_md = coord.open_or_focus_popout(md_id, &md_state, false);
    PopOutWindow* pop_txt = coord.open_or_focus_popout(txt_id, &txt_state, false);
    REQUIRE(pop_md != nullptr && pop_txt != nullptr);

    // .md Pop-Out shows collapsible Chapters Panel; Ctrl+\ toggles collapse/expand.
    CHECK(pop_md->shows_chapters_panel());
    CHECK(pop_md->handle_shortcut(VK_OEM_5, true, false));
    CHECK(pop_md->note_pane().chapters_collapsed());
    CHECK(!pop_md->shows_chapters_panel());
    CHECK(pop_md->handle_shortcut(VK_OEM_5, true, false));
    CHECK(!pop_md->note_pane().chapters_collapsed());
    CHECK(pop_md->shows_chapters_panel());

    // .txt Pop-Out omits Chapters Panel completely; Ctrl+\ is a no-op.
    CHECK(!pop_txt->shows_chapters_panel());
    CHECK(pop_txt->handle_shortcut(VK_OEM_5, true, false));
    CHECK(!pop_txt->note_pane().chapters_collapsed());
    CHECK(!pop_txt->shows_chapters_panel());

    // Ctrl+Shift+S on .md Pop-Out saving over target.txt:
    //  - Keeps pop_md open on surviving_id (md_id),
    //  - Hides pop_md's Chapters Panel immediately (.md -> .txt),
    //  - Cascade-closes the evicted colliding Pop-Out (pop_txt)!
    int confirm_calls = 0;
    PopOutDialogHooks hooks{};
    hooks.prompt_confirm_yes_no = [&](HWND, std::wstring_view, std::wstring_view) {
        ++confirm_calls;
        return true;
    };
    hooks.pick_save_file = [&](HWND, std::wstring_view) -> std::optional<std::wstring> {
        return existing_txt_w;
    };
    pop_md->set_dialog_hooks(std::move(hooks));

    CHECK(pop_md->handle_shortcut('S', true, true));
    CHECK_EQ(confirm_calls, 2);  // Save As confirmation + collision replacement confirmation
    CHECK_EQ(coord.popout_count(), std::size_t{1});
    CHECK_EQ(coord.find_popout(md_id), pop_md);
    CHECK(coord.find_popout(txt_id) == nullptr);
    CHECK(coord.store().find(txt_id) == nullptr);
    REQUIRE(coord.store().find(md_id) != nullptr);
    CHECK_EQ(coord.store().find(md_id)->kind, NoteKind::Opened);
    CHECK(!pop_md->shows_chapters_panel());

    coord.close_all_popouts();
}

TEST(Slice35_Lifecycle, IndependentLayerShortcutsCloseAndDeleteCascades) {
    ScopedTempDir tmp(L"S35_Lifecycle");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring opened_w = docs + L"\\note.md";
    REQUIRE(write_file_bytes(opened_w, "# Opened\r\nContent\r\n"));
    const auto opened_u8 = wide_to_utf8(opened_w);
    REQUIRE(opened_u8.has_value());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());

    const NoteId temp_id = coord.create_temporary_note();
    (void)coord.edit_note_body(temp_id, "# Temp\r\nBody\r\n");
    const auto opened = coord.open_file_from_path(*opened_u8);
    REQUIRE(opened.status == OpenFileStatus::Ok);
    const NoteId open_id = opened.note_id;

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    main_win.select_note(temp_id);

    PopOutWindow* pop_temp = coord.open_or_focus_popout(temp_id, nullptr, false);
    PopOutWindow* pop_open = coord.open_or_focus_popout(open_id, nullptr, false);
    REQUIRE(pop_temp != nullptr && pop_open != nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{2});

    // Independent Layer Modes: cycling Pop-Out never alters MainWindow or sibling Pop-Out.
    CHECK_EQ(main_win.layer_mode(), LayerMode::Normal);
    CHECK_EQ(pop_temp->layer_mode(), LayerMode::Normal);
    CHECK_EQ(pop_open->layer_mode(), LayerMode::Normal);

    CHECK(pop_temp->handle_shortcut('L', true, true));
    CHECK_EQ(pop_temp->layer_mode(), LayerMode::AlwaysOnTop);
    CHECK_EQ(main_win.layer_mode(), LayerMode::Normal);
    CHECK_EQ(pop_open->layer_mode(), LayerMode::Normal);

    CHECK(main_win.handle_shortcut('L', true, true));
    CHECK(main_win.handle_shortcut('L', true, true));
    CHECK_EQ(main_win.layer_mode(), LayerMode::DesktopPinned);
    CHECK_EQ(pop_temp->layer_mode(), LayerMode::AlwaysOnTop);

    // Message-loop shortcut routing from child RICHEDIT50W inside PopOutWindow.
    bool fake_ctrl = true;
    bool fake_shift = false;
    PopOutDialogHooks key_hooks{};
    key_hooks.get_key_state = [&](int vk) -> SHORT {
        if (vk == VK_CONTROL && fake_ctrl) {
            return static_cast<SHORT>(0x8000);
        }
        if (vk == VK_SHIFT && fake_shift) {
            return static_cast<SHORT>(0x8000);
        }
        return 0;
    };
    pop_temp->set_dialog_hooks(std::move(key_hooks));

    MSG edit_msg{};
    edit_msg.hwnd = pop_temp->note_pane().editor_host().hwnd();
    edit_msg.message = WM_KEYDOWN;
    edit_msg.wParam = 'E';
    edit_msg.lParam = 0;
    CHECK(!pop_temp->note_pane().is_edit_mode());
    CHECK(coord.translate_shortcut_message(edit_msg));
    CHECK(pop_temp->note_pane().is_edit_mode());

    // Ctrl+W via translate_shortcut_message closes ONLY pop_temp safely (zero UAF);
    // note remains in NoteStore & MainWindow, and pop_open stays open!
    MSG close_msg{};
    close_msg.hwnd = pop_temp->note_pane().editor_host().hwnd();
    close_msg.message = WM_KEYDOWN;
    close_msg.wParam = 'W';
    close_msg.lParam = 0;
    CHECK(coord.translate_shortcut_message(close_msg));
    CHECK(coord.find_popout(temp_id) == nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{1});
    CHECK(coord.store().find(temp_id) != nullptr);
    CHECK(main_win.hwnd() != nullptr);
    CHECK(coord.find_popout(open_id) == pop_open);

    // Re-open pop_temp, then delete Temporary Note -> cascades auto-close of pop_temp.
    REQUIRE(coord.open_or_focus_popout(temp_id, nullptr, false) != nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{2});
    CHECK(coord.delete_temporary_note(temp_id));
    CHECK(coord.find_popout(temp_id) == nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{1});

    // Closing Opened Note cascades auto-close of pop_open.
    CHECK(coord.close_opened_note(open_id));
    CHECK(coord.find_popout(open_id) == nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{0});

    // Direct WM_CLOSE on a Pop-Out Window destroys ONLY that Pop-Out safely (zero UAF)
    // and leaves NoteStore & MainWindow untouched.
    const NoteId wm_close_id = coord.create_temporary_note();
    PopOutWindow* pop_wm = coord.open_or_focus_popout(wm_close_id, nullptr, false);
    REQUIRE(pop_wm != nullptr && pop_wm->hwnd() != nullptr);
    CHECK(pop_wm->note_pane().is_edit_mode());  // Empty temp note auto-opens in Edit Mode
    CHECK(paint_popout_offscreen_has_pixels(*pop_wm, 520, 480));
    ::SendMessageW(pop_wm->hwnd(), WM_CLOSE, 0, 0);
    coord.reap_retired_popouts();
    CHECK(coord.find_popout(wm_close_id) == nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{0});
    CHECK(coord.store().find(wm_close_id) != nullptr);
    CHECK(main_win.hwnd() != nullptr);

    main_win.destroy();
}

TEST(Slice35_Session, FullRoundTripRestorePruneQuitAndOffscreenPaint) {
    ScopedTempDir tmp(L"S35_SessionRT");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring md_w = docs + L"\\alpha.md";
    const std::wstring txt_w = docs + L"\\plain.txt";
    REQUIRE(write_file_bytes(md_w, "# Alpha %s %n 100%\r\n- [ ] Check %p\r\n"));
    REQUIRE(write_file_bytes(txt_w, "Plain text %s %n 100%\r\nLine 2\r\n"));
    const auto md_u8 = wide_to_utf8(md_w);
    const auto txt_u8 = wide_to_utf8(txt_w);
    REQUIRE(md_u8.has_value() && txt_u8.has_value());

    NoteId temp_id = kInvalidNoteId;
    NoteId md_id = kInvalidNoteId;
    NoteId txt_id = kInvalidNoteId;

    // Session 1: create notes, MainWindow, and 2 distinct Pop-Outs, paint offscreen, then Quit.
    {
        AppCoordinator coord1{make_headless_services(appdata)};
        REQUIRE(coord1.init_graphics());

        temp_id = coord1.create_temporary_note();
        (void)coord1.edit_note_body(temp_id, "Temp scratch content");
        md_id = coord1.open_file_from_path(*md_u8).note_id;
        txt_id = coord1.open_file_from_path(*txt_u8).note_id;
        REQUIRE(temp_id != kInvalidNoteId && md_id != kInvalidNoteId && txt_id != kInvalidNoteId);

        MainWindow main1{coord1};
        REQUIRE(main1.create(::GetModuleHandleW(nullptr), 0, false));
        main1.select_note(md_id);

        PopOutWindowState st_md{md_id, LayerMode::AlwaysOnTop, WindowBounds{140, 150, 560, 420}, true};
        PopOutWindowState st_txt{txt_id, LayerMode::DesktopPinned, WindowBounds{240, 210, 440, 340}, false};

        PopOutWindow* pop_md = coord1.open_or_focus_popout(md_id, &st_md, false);
        PopOutWindow* pop_txt = coord1.open_or_focus_popout(txt_id, &st_txt, false);
        REQUIRE(pop_md != nullptr && pop_txt != nullptr);

        // Offscreen DIB paint smoke on hidden .md (with adversarial strings) and .txt Pop-Outs.
        CHECK(paint_popout_offscreen_has_pixels(*pop_md, 560, 420));
        CHECK(paint_popout_offscreen_has_pixels(*pop_txt, 440, 340));

        // Resize smoke on hidden Pop-Out.
        ::SetWindowPos(pop_md->hwnd(), nullptr, 0, 0, 600, 440,
                       SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        CHECK(paint_popout_offscreen_has_pixels(*pop_md, 600, 440));
        // Restore expected size for bounds check.
        ::SetWindowPos(pop_md->hwnd(), nullptr, 140, 150, 560, 420,
                       SWP_NOZORDER | SWP_NOACTIVATE);

        // Quit cleanly caches MainWindow + all Pop-Outs, closes Pop-Outs, and saves session.ini.
        REQUIRE(main1.request_quit());
        CHECK(main1.hwnd() == nullptr);
        CHECK_EQ(coord1.popout_count(), std::size_t{0});
    }

    // Session 2: reload into a fresh AppCoordinator and restore pending Pop-Outs.
    {
        AppCoordinator coord2{make_headless_services(appdata)};
        REQUIRE(coord2.init_graphics());
        const auto load_res = coord2.load_and_hydrate_session();
        CHECK_EQ(load_res.status, SessionLoadStatus::Ok);
        CHECK_EQ(coord2.pending_popout_states().size(), std::size_t{2});

        const std::size_t restored =
            coord2.restore_pending_popouts(::GetModuleHandleW(nullptr), false);
        CHECK_EQ(restored, std::size_t{2});
        CHECK_EQ(coord2.popout_count(), std::size_t{2});
        CHECK(coord2.pending_popout_states().empty());

        PopOutWindow* r_md = coord2.find_popout(md_id);
        PopOutWindow* r_txt = coord2.find_popout(txt_id);
        REQUIRE(r_md != nullptr && r_txt != nullptr);

        const PopOutWindowState cap_md = r_md->capture_window_state();
        CHECK_EQ(cap_md.note_id, md_id);
        CHECK_EQ(cap_md.layer, LayerMode::AlwaysOnTop);
        CHECK(cap_md.chapters_collapsed);
        CHECK_EQ(cap_md.bounds.width, 560);
        CHECK_EQ(cap_md.bounds.height, 420);

        const PopOutWindowState cap_txt = r_txt->capture_window_state();
        CHECK_EQ(cap_txt.note_id, txt_id);
        CHECK_EQ(cap_txt.layer, LayerMode::DesktopPinned);
        CHECK(!cap_txt.chapters_collapsed);
        CHECK_EQ(cap_txt.bounds.width, 440);
        CHECK_EQ(cap_txt.bounds.height, 340);

        coord2.close_all_popouts();
    }

    // Session 3: hydrate_session_notes + restore_pending_popouts deduplicates & prunes invalid IDs.
    {
        AppCoordinator coord3{make_headless_services(appdata)};
        REQUIRE(coord3.init_graphics());

        SessionSnapshot snap{};
        snap.next_note_id = 10;
        snap.active_note_id = 2;
        NoteRecord t{};
        t.id = 2;
        t.kind = NoteKind::Temporary;
        t.title = "Only.md";
        t.body = "# Only";
        snap.temp_notes.push_back(t);
        snap.popouts.push_back(PopOutWindowState{2, LayerMode::AlwaysOnTop, {100, 100, 400, 320}, true});
        snap.popouts.push_back(PopOutWindowState{2, LayerMode::DesktopPinned, {200, 200, 500, 400}, false});
        snap.popouts.push_back(PopOutWindowState{999, LayerMode::Normal, {100, 100, 400, 320}, false});

        coord3.hydrate_session_notes(snap);
        const std::size_t restored =
            coord3.restore_pending_popouts(::GetModuleHandleW(nullptr), false);
        CHECK_EQ(restored, std::size_t{1});
        CHECK_EQ(coord3.popout_count(), std::size_t{1});
        PopOutWindow* r2 = coord3.find_popout(2);
        REQUIRE(r2 != nullptr);
        CHECK_EQ(r2->layer_mode(), LayerMode::AlwaysOnTop);
        CHECK(r2->note_pane().chapters_collapsed());

        coord3.close_all_popouts();
    }
}

TEST(Slice35_Session, PostPrepareForQuitCloseDoesNotResurrectInSnapshot) {
    ScopedTempDir tmp(L"S35_QuitCloseCache");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());

    const NoteId note_a = coord.create_temporary_note();
    const NoteId note_b = coord.create_temporary_note();
    REQUIRE(note_a != kInvalidNoteId && note_b != kInvalidNoteId);
    REQUIRE(coord.open_or_focus_popout(note_a, nullptr, false) != nullptr);
    REQUIRE(coord.open_or_focus_popout(note_b, nullptr, false) != nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{2});

    coord.prepare_for_quit();
    CHECK_EQ(coord.popout_count(), std::size_t{0});

    // Closing note_a's pop-out after prepare_for_quit() must erase it from cached_popout_states_
    // even while note_a remains in NoteStore.
    (void)coord.close_popout_for_note(note_a);
    REQUIRE(coord.store().find(note_a) != nullptr);
    const SessionSnapshot snap = coord.build_session_snapshot();
    REQUIRE(snap.popouts.size() == std::size_t{1});
    CHECK_EQ(snap.popouts[0].note_id, note_b);
}

TEST(Slice35_Lifecycle, MainWindowCascadeAndShortcutReapRetiredPopOutsImmediately) {
    ScopedTempDir tmp(L"S35_PromptReap");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring file_w = docs + L"\\reap_me.md";
    REQUIRE(write_file_bytes(file_w, "# Reap Me\r\nBody\r\n"));
    const auto file_u8 = wide_to_utf8(file_w);
    REQUIRE(file_u8.has_value());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());

    const NoteId temp_id = coord.create_temporary_note();
    const auto opened = coord.open_file_from_path(*file_u8);
    REQUIRE(opened.status == OpenFileStatus::Ok);
    const NoteId open_id = opened.note_id;

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));

    // 1. delete_temporary_note must reap the retired PopOutWindow immediately without extra calls.
    REQUIRE(coord.open_or_focus_popout(temp_id, nullptr, false) != nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{1});
    CHECK(coord.delete_temporary_note(temp_id));
    CHECK_EQ(coord.popout_count(), std::size_t{0});
    CHECK_EQ(coord.retired_popout_count(), std::size_t{0});

    // 2. MainWindow Ctrl+W via AppCoordinator::translate_shortcut_message must reap immediately.
    main_win.select_note(open_id);
    MainWindowDialogHooks mw_hooks{};
    mw_hooks.get_key_state = [](int vk) -> SHORT {
        return (vk == VK_CONTROL) ? static_cast<SHORT>(0x8000) : 0;
    };
    main_win.set_dialog_hooks(std::move(mw_hooks));

    REQUIRE(coord.open_or_focus_popout(open_id, nullptr, false) != nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{1});

    MSG close_msg{};
    close_msg.hwnd = main_win.note_pane().editor_host().hwnd();
    close_msg.message = WM_KEYDOWN;
    close_msg.wParam = 'W';
    close_msg.lParam = 0;
    CHECK(coord.translate_shortcut_message(close_msg));
    CHECK_EQ(coord.popout_count(), std::size_t{0});
    CHECK_EQ(coord.retired_popout_count(), std::size_t{0});

    main_win.destroy();
}

TEST(Slice35_Lifecycle, PopOutDesktopPinnedSurvivesTaskbarCreatedRestart) {
    ScopedTempDir tmp(L"S35_TaskbarRestart");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const NoteId id = coord.create_temporary_note();
    REQUIRE(id != kInvalidNoteId);
    (void)coord.edit_note_body(id, "# Desktop Pinned\r\nSurvives Explorer restart.\r\n");

    const PopOutWindowState st{id, LayerMode::DesktopPinned, WindowBounds{120, 140, 520, 420},
                               false};
    PopOutWindow* pop = coord.open_or_focus_popout(id, &st, false);
    REQUIRE(pop != nullptr && pop->hwnd() != nullptr);
    CHECK_EQ(pop->layer_mode(), LayerMode::DesktopPinned);

    const UINT taskbar_created = ::RegisterWindowMessageW(L"TaskbarCreated");
    REQUIRE(taskbar_created != 0);
    (void)::SendMessageW(pop->hwnd(), taskbar_created, 0, 0);

    CHECK(pop->hwnd() != nullptr && ::IsWindow(pop->hwnd()) != FALSE);
    CHECK_EQ(pop->layer_mode(), LayerMode::DesktopPinned);
    CHECK_EQ((::GetWindowLongPtrW(pop->hwnd(), GWL_EXSTYLE) & WS_EX_ACCEPTFILES), LONG_PTR{0});

    coord.close_all_popouts();
}

TEST(Slice35_Session, QuitDiscardPreservesDiskAndDirectStoreCloseCascades) {
    ScopedTempDir tmp(L"S35_QuitDiscardAndClose");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring file_a_w = docs + L"\\a.md";
    const std::wstring file_b_w = docs + L"\\b.md";
    REQUIRE(write_file_bytes(file_a_w, "Disk A original\r\n"));
    REQUIRE(write_file_bytes(file_b_w, "Disk B original\r\n"));
    const auto file_a_u8 = wide_to_utf8(file_a_w);
    const auto file_b_u8 = wide_to_utf8(file_b_w);
    REQUIRE(file_a_u8.has_value() && file_b_u8.has_value());

    // Part A: Direct NoteStore::close_opened_note(id) observer cascade closes only Pop-Out A.
    {
        AppCoordinator coord{make_headless_services(appdata)};
        REQUIRE(coord.init_graphics());
        const NoteId id_a = coord.open_file_from_path(*file_a_u8).note_id;
        const NoteId id_b = coord.open_file_from_path(*file_b_u8).note_id;
        REQUIRE(id_a != kInvalidNoteId && id_b != kInvalidNoteId);

        REQUIRE(coord.open_or_focus_popout(id_a, nullptr, false) != nullptr);
        REQUIRE(coord.open_or_focus_popout(id_b, nullptr, false) != nullptr);
        CHECK_EQ(coord.popout_count(), std::size_t{2});

        CHECK(coord.store().close_opened_note(id_a));
        coord.reap_retired_popouts();
        CHECK(coord.find_popout(id_a) == nullptr);
        CHECK(coord.find_popout(id_b) != nullptr);
        CHECK_EQ(coord.popout_count(), std::size_t{1});

        // Reload manifest saved by Pop-Out A's WM_DESTROY -> reflects only Pop-Out B.
        AppCoordinator verify{make_headless_services(appdata)};
        CHECK_EQ(verify.load_and_hydrate_session().status, SessionLoadStatus::Ok);
        REQUIRE(verify.pending_popout_states().size() == std::size_t{1});
        CHECK_EQ(verify.pending_popout_states()[0].note_id, id_b);

        coord.close_all_popouts();
    }

    // Part B: MainWindow::request_quit() with IDNO (Discard Changes) leaves disk unchanged
    //         while persisting both Pop-Outs cleanly to session.ini.
    const std::wstring appdata2 = tmp.create_subdir(L"appdata2");
    REQUIRE(!appdata2.empty());
    NoteId q_id_a = kInvalidNoteId;
    NoteId q_id_b = kInvalidNoteId;
    {
        AppCoordinator coord{make_headless_services(appdata2)};
        REQUIRE(coord.init_graphics());
        q_id_a = coord.open_file_from_path(*file_a_u8).note_id;
        q_id_b = coord.open_file_from_path(*file_b_u8).note_id;
        REQUIRE(q_id_a != kInvalidNoteId && q_id_b != kInvalidNoteId);
        (void)coord.edit_note_body(q_id_a, "Unsaved dirty draft that must be discarded");

        MainWindow main_win{coord};
        REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
        int prompt_calls = 0;
        MainWindowDialogHooks hooks{};
        hooks.prompt_save_discard_cancel = [&](HWND, std::wstring_view, std::wstring_view) {
            ++prompt_calls;
            return IDNO;
        };
        main_win.set_dialog_hooks(std::move(hooks));

        REQUIRE(coord.open_or_focus_popout(q_id_a, nullptr, false) != nullptr);
        REQUIRE(coord.open_or_focus_popout(q_id_b, nullptr, false) != nullptr);
        CHECK_EQ(coord.popout_count(), std::size_t{2});

        REQUIRE(main_win.request_quit());
        CHECK_EQ(prompt_calls, 1);
        CHECK(main_win.hwnd() == nullptr);
        CHECK_EQ(coord.popout_count(), std::size_t{0});
        CHECK_EQ(coord.retired_popout_count(), std::size_t{0});
    }

    // Disk file A must remain untouched and session.ini must contain both Pop-Outs.
    const auto disk_a = read_file_bytes(file_a_w);
    REQUIRE(disk_a.has_value());
    CHECK_EQ(*disk_a, std::string("Disk A original\r\n"));

    AppCoordinator reloaded{make_headless_services(appdata2)};
    CHECK_EQ(reloaded.load_and_hydrate_session().status, SessionLoadStatus::Ok);
    REQUIRE(reloaded.pending_popout_states().size() == std::size_t{2});
    CHECK_EQ(reloaded.pending_popout_states()[0].note_id, q_id_a);
    CHECK_EQ(reloaded.pending_popout_states()[1].note_id, q_id_b);
}
