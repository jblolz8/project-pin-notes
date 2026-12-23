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
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pin_notes::core::LayerMode;
using pin_notes::core::LineEnding;
using pin_notes::core::MainWindowState;
using pin_notes::core::NoteFormat;
using pin_notes::core::NoteId;
using pin_notes::core::NoteKind;
using pin_notes::core::NoteRecord;
using pin_notes::core::NoteStore;
using pin_notes::core::OpenedNoteEntry;
using pin_notes::core::PopOutWindowState;
using pin_notes::core::SessionLoadResult;
using pin_notes::core::SessionLoadStatus;
using pin_notes::core::SessionSnapshot;
using pin_notes::core::WindowBounds;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::simulate_user_replace;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::MainWindow;
using pin_notes::ui::MainWindowDialogHooks;
using pin_notes::ui::NotePaneView;
using pin_notes::ui::OpenFileOutcome;
using pin_notes::ui::OpenFileStatus;
using pin_notes::ui::PopOutDialogHooks;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::SaveAsOutcome;

CoordinatorServices make_headless_services(const std::wstring& appdata_dir,
                                           std::uint64_t* clock_ms = nullptr) {
    CoordinatorServices svc{};
    svc.session_io = pin_notes::platform::make_session_io(appdata_dir);
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\test\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    svc.open_hyperlink = [](std::string_view) { return true; };
    if (clock_ms != nullptr) {
        svc.now_ms = [clock_ms]() { return *clock_ms; };
    } else {
        svc.now_ms = []() { return std::uint64_t{1000}; };
    }
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    return svc;
}

bool paint_popout_offscreen(PopOutWindow& popout) {
    HWND hwnd = popout.hwnd();
    if (hwnd == nullptr) {
        return false;
    }
    RECT cr{};
    if (::GetClientRect(hwnd, &cr) == FALSE) {
        return false;
    }
    const int width = static_cast<int>(cr.right - cr.left);
    const int height = static_cast<int>(cr.bottom - cr.top);
    if (width <= 0 || height <= 0) {
        return false;
    }

    UniqueMemoryDc mem_dc(::CreateCompatibleDC(nullptr));
    if (!mem_dc) {
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    UniqueGdiObject<HBITMAP> dib(
        ::CreateDIBSection(mem_dc.get(), &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
    if (!dib || bits == nullptr) {
        return false;
    }

    HGDIOBJ old_bmp = ::SelectObject(mem_dc.get(), dib.get());
    if (old_bmp == nullptr || old_bmp == HGDI_ERROR) {
        return false;
    }

    popout.paint_to_dc(mem_dc.get());
    ::SelectObject(mem_dc.get(), old_bmp);
    return true;
}

std::wstring read_window_text_wide(HWND hwnd) {
    if (hwnd == nullptr) {
        return {};
    }
    const int len = ::GetWindowTextLengthW(hwnd);
    if (len <= 0) {
        return {};
    }
    std::wstring text(static_cast<std::size_t>(len) + 1u, L'\0');
    const int got = ::GetWindowTextW(hwnd, text.data(), len + 1);
    if (got <= 0) {
        return {};
    }
    text.resize(static_cast<std::size_t>(got));
    return text;
}

bool is_non_empty_rect(const RECT& rc) noexcept {
    return rc.right > rc.left && rc.bottom > rc.top;
}

bool is_empty_rect(const RECT& rc) noexcept {
    return rc.right <= rc.left || rc.bottom <= rc.top;
}

bool click_rect_center(NotePaneView& pane, const NoteStore& store, const RECT& rc) {
    if (!is_non_empty_rect(rc)) {
        return false;
    }
    const int cx = static_cast<int>(rc.left + (rc.right - rc.left) / 2);
    const int cy = static_cast<int>(rc.top + (rc.bottom - rc.top) / 2);
    const bool down = pane.handle_lbutton_down(store, cx, cy);
    const bool up = pane.handle_lbutton_up(store, cx, cy);
    return down && up;
}

}  // namespace

TEST(Slice35_Stateful, SaveAsCollisionCancelRollbackThenTxtToMdCacheRefresh) {
    // Arrange
    ScopedTempDir temp(L"S35_SaveAsCollision");
    REQUIRE(temp.valid());
    const std::wstring docs_dir = temp.create_subdir(L"docs");
    const std::wstring appdata_dir = temp.create_subdir(L"appdata");
    REQUIRE(!docs_dir.empty());
    REQUIRE(!appdata_dir.empty());

    const std::wstring source_txt_w = docs_dir + L"\\source.txt";
    const std::wstring target_md_w = docs_dir + L"\\target.md";
    const std::wstring back_txt_w = docs_dir + L"\\back.txt";
    const std::wstring again_md_w = docs_dir + L"\\again.md";
    const std::wstring session_ini_w = appdata_dir + L"\\session.ini";

    const std::string source_body = "# Heading One\r\n- [ ] Task\r\n";
    const std::string target_body = "# Target\r\n";
    REQUIRE(write_file_bytes(source_txt_w, source_body));
    REQUIRE(write_file_bytes(target_md_w, target_body));

    const auto back_txt_u8 = pin_notes::platform::wide_to_utf8(back_txt_w);
    const auto again_md_u8 = pin_notes::platform::wide_to_utf8(again_md_w);
    REQUIRE(back_txt_u8.has_value());
    REQUIRE(again_md_u8.has_value());

    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    AppCoordinator coord(make_headless_services(appdata_dir));
    REQUIRE(coord.init_graphics());

    const OpenFileOutcome open_txt = coord.open_file_from_wide_path(source_txt_w);
    const OpenFileOutcome open_md = coord.open_file_from_wide_path(target_md_w);
    REQUIRE(open_txt.status == OpenFileStatus::Ok);
    REQUIRE(open_md.status == OpenFileStatus::Ok);
    const NoteId txt_id = open_txt.note_id;
    const NoteId md_id = open_md.note_id;

    const PopOutWindowState txt_state{txt_id, LayerMode::Normal, WindowBounds{120, 120, 620, 480},
                                      false};
    const PopOutWindowState md_state{md_id, LayerMode::AlwaysOnTop,
                                     WindowBounds{160, 160, 620, 480}, false};
    PopOutWindow* pop_txt = coord.open_or_focus_popout(txt_id, &txt_state, false);
    PopOutWindow* pop_md = coord.open_or_focus_popout(md_id, &md_state, false);
    REQUIRE(pop_txt != nullptr);
    REQUIRE(pop_md != nullptr);

    // Warm NotePaneView caches for both PlainText and Markdown offscreen.
    REQUIRE(paint_popout_offscreen(*pop_txt));
    REQUIRE(paint_popout_offscreen(*pop_md));
    CHECK(!pop_txt->shows_chapters_panel());
    CHECK(pop_txt->note_pane().parsed_document().headings.empty());
    CHECK(pop_txt->note_pane().view_layout().checkbox_targets.empty());

    const auto ini_before = pin_notes::platform::read_file_bytes(session_ini_w);
    REQUIRE(ini_before.has_value());

    // Act & Assert — Step 3: Save As collision declined on confirm #2 rolls back cleanly.
    int confirm_calls = 0;
    bool allow_second_confirm = false;
    PopOutDialogHooks hooks{};
    hooks.prompt_confirm_yes_no = [&](HWND, std::wstring_view, std::wstring_view) {
        ++confirm_calls;
        if (confirm_calls == 1) {
            return true;
        }
        return allow_second_confirm;
    };
    hooks.pick_save_file = [&](HWND, std::wstring_view) -> std::optional<std::wstring> {
        return target_md_w;
    };
    pop_txt->set_dialog_hooks(hooks);

    CHECK(pop_txt->handle_shortcut('S', true, true));
    CHECK_EQ(confirm_calls, 2);
    CHECK_EQ(coord.popout_count(), std::size_t{2});
    CHECK(coord.find_popout(md_id) == pop_md);
    CHECK(!pop_txt->shows_chapters_panel());

    const auto target_after_cancel = pin_notes::platform::read_file_bytes(target_md_w);
    REQUIRE(target_after_cancel.has_value());
    CHECK_EQ(*target_after_cancel, target_body);

    const auto ini_after_cancel = pin_notes::platform::read_file_bytes(session_ini_w);
    REQUIRE(ini_after_cancel.has_value());
    CHECK_EQ(*ini_after_cancel, *ini_before);

    // Act & Assert — Step 4: Repeat Save As collision with confirm #2 returning true.
    confirm_calls = 0;
    allow_second_confirm = true;
    CHECK(pop_txt->handle_shortcut('S', true, true));
    CHECK_EQ(confirm_calls, 2);
    CHECK_EQ(coord.popout_count(), std::size_t{1});
    CHECK(coord.find_popout(md_id) == nullptr);
    CHECK(coord.store().find(md_id) == nullptr);
    CHECK(coord.find_popout(txt_id) == pop_txt);
    CHECK_EQ(pop_txt->note_pane().effective_format(coord.store()), NoteFormat::Markdown);
    CHECK(pop_txt->shows_chapters_panel());

    // Step 5: Paint offscreen to refresh derived caches, verify toggles & format round-trip.
    REQUIRE(paint_popout_offscreen(*pop_txt));
    CHECK_EQ(pop_txt->note_pane().parsed_document().headings.size(), std::size_t{1});
    CHECK_EQ(pop_txt->note_pane().view_layout().checkbox_targets.size(), std::size_t{1});

    CHECK(pop_txt->handle_shortcut(VK_OEM_5, true, false));
    CHECK(pop_txt->note_pane().chapters_collapsed());
    CHECK(!pop_txt->shows_chapters_panel());

    CHECK(pop_txt->handle_shortcut(VK_OEM_5, true, false));
    CHECK(!pop_txt->note_pane().chapters_collapsed());
    CHECK(pop_txt->shows_chapters_panel());

    // Collapse once, then round-trip .md (collapsed) -> .txt -> .md and verify collapse survives.
    CHECK(pop_txt->handle_shortcut(VK_OEM_5, true, false));
    CHECK(pop_txt->note_pane().chapters_collapsed());
    CHECK(!pop_txt->shows_chapters_panel());

    const SaveAsOutcome to_txt = coord.save_note_as(txt_id, *back_txt_u8);
    REQUIRE(to_txt.ok);
    CHECK(to_txt.commit.format_changed);
    CHECK_EQ(pop_txt->note_pane().effective_format(coord.store()), NoteFormat::PlainText);
    CHECK(pop_txt->note_pane().chapters_collapsed());
    CHECK(!pop_txt->shows_chapters_panel());

    const SaveAsOutcome to_md = coord.save_note_as(txt_id, *again_md_u8);
    REQUIRE(to_md.ok);
    CHECK(to_md.commit.format_changed);
    CHECK_EQ(pop_txt->note_pane().effective_format(coord.store()), NoteFormat::Markdown);
    CHECK(pop_txt->note_pane().chapters_collapsed());
    CHECK(!pop_txt->shows_chapters_panel());

    CHECK(pop_txt->handle_shortcut(VK_OEM_5, true, false));
    CHECK(!pop_txt->note_pane().chapters_collapsed());
    CHECK(pop_txt->shows_chapters_panel());

    const NoteRecord* rec_before_edit = coord.store().find(txt_id);
    REQUIRE(rec_before_edit != nullptr);
    const std::uint64_t rev_before_edit = rec_before_edit->content_revision;

    CHECK(pop_txt->handle_shortcut('E', true, false));
    CHECK(pop_txt->note_pane().is_edit_mode());
    CHECK_EQ(pop_txt->note_pane().editor_host().read_cr_text_utf8(),
             std::string("# Heading One\r- [ ] Task\r"));
    const NoteRecord* rec_after_edit = coord.store().find(txt_id);
    REQUIRE(rec_after_edit != nullptr);
    CHECK_EQ(rec_after_edit->content_revision, rev_before_edit);

    // Step 6: Reload into a fresh coordinator and ensure md_id is not resurrected.
    AppCoordinator coord2(make_headless_services(appdata_dir));
    REQUIRE(coord2.init_graphics());
    const SessionLoadResult load_res = coord2.load_and_hydrate_session();
    CHECK_EQ(load_res.status, SessionLoadStatus::Ok);
    CHECK_EQ(coord2.restore_pending_popouts(hinst, false), std::size_t{1});
    CHECK(coord2.find_popout(txt_id) != nullptr);
    CHECK(coord2.find_popout(md_id) == nullptr);
    CHECK(coord2.store().find(txt_id) != nullptr);
    CHECK(coord2.store().find(md_id) == nullptr);
}

TEST(Slice35_Stateful, ConflictBannerKeepAndReloadAcrossMainAndPopOut) {
    // Arrange
    ScopedTempDir temp(L"S35_ConflictBanner");
    REQUIRE(temp.valid());
    const std::wstring docs_dir = temp.create_subdir(L"docs");
    const std::wstring appdata_dir = temp.create_subdir(L"appdata");
    REQUIRE(!docs_dir.empty());
    REQUIRE(!appdata_dir.empty());

    const std::wstring shared_md_w = docs_dir + L"\\shared.md";
    const std::string disk_v1 = "\xEF\xBB\xBF" "# Shared\r\nInitial\r\n";
    const std::string disk_v2 = "\xEF\xBB\xBF" "# Shared\r\nDisk v2\r\n";
    const std::string disk_v3 = "\xEF\xBB\xBF" "# Shared\r\nDisk v3\r\n";
    const std::string local_body = "# Shared\r\nLocal edit\r\n";
    REQUIRE(write_file_bytes(shared_md_w, disk_v1));

    std::uint64_t clock_ms = 1000;
    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    AppCoordinator coord(make_headless_services(appdata_dir, &clock_ms));
    REQUIRE(coord.init_graphics());

    const OpenFileOutcome open_res = coord.open_file_from_wide_path(shared_md_w);
    REQUIRE(open_res.status == OpenFileStatus::Ok);
    const NoteId open_id = open_res.note_id;

    const NoteRecord* initial_rec = coord.store().find(open_id);
    REQUIRE(initial_rec != nullptr);
    const std::vector<std::string> dirty_keys{initial_rec->canonical_key};

    MainWindow main_win(coord);
    REQUIRE(main_win.create(hinst, 0, false, SW_HIDE));
    main_win.select_note(open_id);

    const PopOutWindowState pop_state{open_id, LayerMode::Normal, WindowBounds{140, 140, 620, 480},
                                      false};
    PopOutWindow* pop_open = coord.open_or_focus_popout(open_id, &pop_state, false);
    REQUIRE(pop_open != nullptr);

    // Act & Assert — Step 2: Enter Edit Mode and make a local edit in Pop-Out.
    CHECK(pop_open->handle_shortcut('E', true, false));
    REQUIRE(pop_open->note_pane().is_edit_mode());
    HWND edit_hwnd = pop_open->note_pane().editor_host().hwnd();
    REQUIRE(edit_hwnd != nullptr);

    simulate_user_replace(edit_hwnd, 0, -1, L"# Shared\r\nLocal edit\r\n");

    const std::wstring title_step2 = read_window_text_wide(pop_open->hwnd());
    CHECK(std::wstring_view(title_step2).ends_with(L" *"));
    const NoteRecord* rec_step2 = coord.store().find(open_id);
    REQUIRE(rec_step2 != nullptr);
    CHECK(rec_step2->sync.dirty);
    CHECK_EQ(rec_step2->body, local_body);

    // Step 3: External disk update v2 raises conflict banner on BOTH MainWindow and Pop-Out.
    REQUIRE(write_file_bytes(shared_md_w, disk_v2));
    clock_ms = 5000;
    (void)coord.process_dirty_keys(std::span<const std::string>(dirty_keys), clock_ms);

    const NoteRecord* rec_step3 = coord.store().find(open_id);
    REQUIRE(rec_step3 != nullptr);
    CHECK(rec_step3->sync.external_change_pending);
    CHECK(rec_step3->sync.dirty);
    CHECK_EQ(rec_step3->body, local_body);
    CHECK(is_non_empty_rect(pop_open->note_pane().reload_button_rect_px()));
    CHECK(is_non_empty_rect(pop_open->note_pane().keep_button_rect_px()));
    CHECK(is_non_empty_rect(main_win.note_pane().reload_button_rect_px()));
    CHECK(is_non_empty_rect(main_win.note_pane().keep_button_rect_px()));

    // Step 4: Click Keep Local Edits clears conflict banner on BOTH panes and preserves local body.
    CHECK(click_rect_center(pop_open->note_pane(), coord.store(),
                            pop_open->note_pane().keep_button_rect_px()));

    const NoteRecord* rec_step4 = coord.store().find(open_id);
    REQUIRE(rec_step4 != nullptr);
    CHECK(!rec_step4->sync.external_change_pending);
    CHECK(rec_step4->sync.dirty);
    CHECK_EQ(rec_step4->body, local_body);
    CHECK(is_empty_rect(pop_open->note_pane().reload_button_rect_px()));
    CHECK(is_empty_rect(pop_open->note_pane().keep_button_rect_px()));
    CHECK(is_empty_rect(main_win.note_pane().reload_button_rect_px()));
    CHECK(is_empty_rect(main_win.note_pane().keep_button_rect_px()));
    const std::wstring title_step4 = read_window_text_wide(pop_open->hwnd());
    CHECK(std::wstring_view(title_step4).ends_with(L" *"));

    // Step 5: External disk update v3 re-raises conflict banner on BOTH panes.
    REQUIRE(write_file_bytes(shared_md_w, disk_v3));
    clock_ms = 10000;
    (void)coord.process_dirty_keys(std::span<const std::string>(dirty_keys), clock_ms);

    const NoteRecord* rec_step5 = coord.store().find(open_id);
    REQUIRE(rec_step5 != nullptr);
    CHECK(rec_step5->sync.external_change_pending);
    CHECK(rec_step5->sync.dirty);
    CHECK_EQ(rec_step5->body, local_body);
    CHECK(is_non_empty_rect(pop_open->note_pane().reload_button_rect_px()));
    CHECK(is_non_empty_rect(pop_open->note_pane().keep_button_rect_px()));
    CHECK(is_non_empty_rect(main_win.note_pane().reload_button_rect_px()));
    CHECK(is_non_empty_rect(main_win.note_pane().keep_button_rect_px()));

    // Step 6: Click Reload from Disk clears flags & banners and syncs both editors to Disk v3.
    CHECK(click_rect_center(pop_open->note_pane(), coord.store(),
                            pop_open->note_pane().reload_button_rect_px()));

    const NoteRecord* rec_step6 = coord.store().find(open_id);
    REQUIRE(rec_step6 != nullptr);
    CHECK(!rec_step6->sync.dirty);
    CHECK(!rec_step6->sync.external_change_pending);
    CHECK(rec_step6->has_utf8_bom);
    const std::wstring title_step6 = read_window_text_wide(pop_open->hwnd());
    CHECK(!std::wstring_view(title_step6).ends_with(L" *"));
    CHECK(is_empty_rect(pop_open->note_pane().reload_button_rect_px()));
    CHECK(is_empty_rect(pop_open->note_pane().keep_button_rect_px()));
    CHECK(is_empty_rect(main_win.note_pane().reload_button_rect_px()));
    CHECK(is_empty_rect(main_win.note_pane().keep_button_rect_px()));
    CHECK_EQ(pop_open->note_pane().editor_host().loaded_revision(), rec_step6->content_revision);
    CHECK_EQ(main_win.note_pane().editor_host().loaded_revision(), rec_step6->content_revision);
    CHECK_EQ(pop_open->note_pane().editor_host().read_cr_text_utf8(),
             std::string("# Shared\rDisk v3\r"));
    CHECK_EQ(main_win.note_pane().editor_host().read_cr_text_utf8(),
             std::string("# Shared\rDisk v3\r"));
}

TEST(Slice35_Stateful, QuitCancelAbortsTearDownThenHiddenQuitRoundTripsByteParity) {
    // Arrange
    ScopedTempDir temp(L"S35_QuitParity");
    REQUIRE(temp.valid());
    const std::wstring docs_dir = temp.create_subdir(L"docs");
    const std::wstring appdata_dir = temp.create_subdir(L"appdata");
    REQUIRE(!docs_dir.empty());
    REQUIRE(!appdata_dir.empty());

    const std::wstring open_md_w = docs_dir + L"\\open.md";
    const std::wstring plain_txt_w = docs_dir + L"\\plain.txt";
    const std::wstring session_ini_w = appdata_dir + L"\\session.ini";
    const std::string open_orig = "\xEF\xBB\xBF" "# Open\r\nOrig\r\n";
    const std::string open_edited_body = "# Open\r\nEdited before quit\r\n";
    const std::string open_edited_wire = "\xEF\xBB\xBF" "# Open\r\nEdited before quit\r\n";
    REQUIRE(write_file_bytes(open_md_w, open_orig));
    REQUIRE(write_file_bytes(plain_txt_w, "Plain\r\n"));

    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    AppCoordinator coord(make_headless_services(appdata_dir));
    REQUIRE(coord.init_graphics());

    const NoteId t_id = coord.create_temporary_note();
    REQUIRE(t_id != pin_notes::core::kInvalidNoteId);
    CHECK(coord.edit_note_body(t_id, "Temp keep") > std::uint64_t{0});

    const OpenFileOutcome open_md = coord.open_file_from_wide_path(open_md_w);
    const OpenFileOutcome open_txt = coord.open_file_from_wide_path(plain_txt_w);
    REQUIRE(open_md.status == OpenFileStatus::Ok);
    REQUIRE(open_txt.status == OpenFileStatus::Ok);
    const NoteId open_id = open_md.note_id;
    const NoteId txt_id = open_txt.note_id;

    MainWindow main_win(coord);
    REQUIRE(main_win.create(hinst, 0, false, SW_HIDE));
    main_win.select_note(open_id);
    CHECK(main_win.handle_shortcut(VK_OEM_5, true, false));
    CHECK(main_win.handle_shortcut('L', true, true));
    CHECK(main_win.note_pane().chapters_collapsed());
    CHECK_EQ(main_win.layer_mode(), LayerMode::AlwaysOnTop);

    const PopOutWindowState md_init{open_id, LayerMode::Normal, WindowBounds{120, 120, 560, 400},
                                    false};
    const PopOutWindowState txt_init{txt_id, LayerMode::DesktopPinned,
                                     WindowBounds{200, 200, 520, 380}, false};
    PopOutWindow* pop_md = coord.open_or_focus_popout(open_id, &md_init, false);
    PopOutWindow* pop_txt = coord.open_or_focus_popout(txt_id, &txt_init, false);
    REQUIRE(pop_md != nullptr);
    REQUIRE(pop_txt != nullptr);

    // Step 2: Dirty open_id before quit attempt.
    CHECK(coord.edit_note_body(open_id, open_edited_body) > std::uint64_t{0});
    const NoteRecord* dirty_rec = coord.store().find(open_id);
    REQUIRE(dirty_rec != nullptr);
    CHECK(dirty_rec->sync.dirty);

    // Act & Assert — Step 3: Cancel quit leaves all windows alive and snapshots unfrozen.
    int prompt_choice = IDCANCEL;
    int prompt_calls = 0;
    MainWindowDialogHooks mw_hooks{};
    mw_hooks.prompt_save_discard_cancel = [&](HWND, std::wstring_view, std::wstring_view) {
        ++prompt_calls;
        return prompt_choice;
    };
    main_win.set_dialog_hooks(mw_hooks);

    CHECK(!main_win.request_quit());
    CHECK_EQ(prompt_calls, 1);
    CHECK(main_win.hwnd() != nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{2});
    CHECK(coord.store().find(open_id)->sync.dirty);

    const SessionSnapshot snap_after_cancel = coord.build_session_snapshot();
    REQUIRE(snap_after_cancel.popouts.size() == std::size_t{2});
    CHECK_EQ(snap_after_cancel.popouts[0].note_id, open_id);
    CHECK_EQ(snap_after_cancel.popouts[0].layer, LayerMode::Normal);
    CHECK(!snap_after_cancel.popouts[0].chapters_collapsed);
    CHECK_EQ(snap_after_cancel.popouts[1].note_id, txt_id);
    CHECK_EQ(snap_after_cancel.popouts[1].layer, LayerMode::DesktopPinned);

    // Step 4: Post-cancel mutations to pop_md appear immediately in live snapshot.
    CHECK(pop_md->handle_shortcut('L', true, true));
    CHECK(pop_md->handle_shortcut(VK_OEM_5, true, false));
    CHECK(::SetWindowPos(pop_md->hwnd(), nullptr, 150, 160, 580, 430,
                         SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);

    const SessionSnapshot snap_mutated = coord.build_session_snapshot();
    REQUIRE(snap_mutated.popouts.size() == std::size_t{2});
    CHECK_EQ(snap_mutated.popouts[0].note_id, open_id);
    CHECK_EQ(snap_mutated.popouts[0].layer, LayerMode::AlwaysOnTop);
    CHECK(snap_mutated.popouts[0].chapters_collapsed);

    const MainWindowState expected_main = main_win.capture_window_state();
    const PopOutWindowState expected_pop_md = pop_md->capture_window_state();
    const PopOutWindowState expected_pop_txt = pop_txt->capture_window_state();

    // Step 5: Confirm quit with IDYES saves dirty note, destroys windows, and writes session.ini.
    prompt_choice = IDYES;
    CHECK(main_win.request_quit());
    CHECK_EQ(prompt_calls, 2);
    CHECK(main_win.hwnd() == nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{0});

    const auto open_disk_bytes = pin_notes::platform::read_file_bytes(open_md_w);
    REQUIRE(open_disk_bytes.has_value());
    CHECK_EQ(*open_disk_bytes, open_edited_wire);

    const auto ini_1 = pin_notes::platform::read_file_bytes(session_ini_w);
    REQUIRE(ini_1.has_value());

    // Step 6: Fresh coordinator restores exact state and re-saves byte-identical session.ini.
    AppCoordinator coord2(make_headless_services(appdata_dir));
    REQUIRE(coord2.init_graphics());
    const SessionLoadResult load_res = coord2.load_and_hydrate_session();
    CHECK_EQ(load_res.status, SessionLoadStatus::Ok);

    const MainWindowState& loaded_main = coord2.loaded_main_window_state();
    CHECK_EQ(loaded_main.visible, expected_main.visible);
    CHECK_EQ(loaded_main.layer, expected_main.layer);
    CHECK_EQ(loaded_main.chapters_collapsed, expected_main.chapters_collapsed);
    CHECK_EQ(loaded_main.bounds.x, expected_main.bounds.x);
    CHECK_EQ(loaded_main.bounds.y, expected_main.bounds.y);
    CHECK_EQ(loaded_main.bounds.width, expected_main.bounds.width);
    CHECK_EQ(loaded_main.bounds.height, expected_main.bounds.height);
    CHECK_EQ(coord2.active_note_id(), open_id);

    const NoteRecord* restored_open = coord2.store().find(open_id);
    REQUIRE(restored_open != nullptr);
    CHECK(!restored_open->sync.dirty);
    CHECK(!restored_open->sync.missing);
    CHECK(!restored_open->sync.external_change_pending);

    const NoteRecord* restored_temp = coord2.store().find(t_id);
    REQUIRE(restored_temp != nullptr);
    CHECK_EQ(restored_temp->body, std::string("Temp keep"));

    CHECK_EQ(coord2.restore_pending_popouts(hinst, false), std::size_t{2});
    PopOutWindow* restored_pop_md = coord2.find_popout(open_id);
    PopOutWindow* restored_pop_txt = coord2.find_popout(txt_id);
    REQUIRE(restored_pop_md != nullptr);
    REQUIRE(restored_pop_txt != nullptr);

    const PopOutWindowState actual_pop_md = restored_pop_md->capture_window_state();
    CHECK_EQ(actual_pop_md.note_id, expected_pop_md.note_id);
    CHECK_EQ(actual_pop_md.layer, expected_pop_md.layer);
    CHECK_EQ(actual_pop_md.chapters_collapsed, expected_pop_md.chapters_collapsed);
    CHECK_EQ(actual_pop_md.bounds.x, expected_pop_md.bounds.x);
    CHECK_EQ(actual_pop_md.bounds.y, expected_pop_md.bounds.y);
    CHECK_EQ(actual_pop_md.bounds.width, expected_pop_md.bounds.width);
    CHECK_EQ(actual_pop_md.bounds.height, expected_pop_md.bounds.height);

    const PopOutWindowState actual_pop_txt = restored_pop_txt->capture_window_state();
    CHECK_EQ(actual_pop_txt.note_id, expected_pop_txt.note_id);
    CHECK_EQ(actual_pop_txt.layer, expected_pop_txt.layer);
    CHECK_EQ(actual_pop_txt.chapters_collapsed, expected_pop_txt.chapters_collapsed);
    CHECK_EQ(actual_pop_txt.bounds.x, expected_pop_txt.bounds.x);
    CHECK_EQ(actual_pop_txt.bounds.y, expected_pop_txt.bounds.y);
    CHECK_EQ(actual_pop_txt.bounds.width, expected_pop_txt.bounds.width);
    CHECK_EQ(actual_pop_txt.bounds.height, expected_pop_txt.bounds.height);

    coord2.prepare_for_quit();
    CHECK(coord2.save_session_manifest().ok);
    const auto ini_2 = pin_notes::platform::read_file_bytes(session_ini_w);
    REQUIRE(ini_2.has_value());
    CHECK_EQ(*ini_2, *ini_1);
}

TEST(Slice35_Stateful, PendingMixManualOpenCloseReopenAndCascadePersistCleanly) {
    // Arrange
    ScopedTempDir temp(L"S35_PendingMix");
    REQUIRE(temp.valid());
    const std::wstring docs_dir = temp.create_subdir(L"docs");
    const std::wstring appdata_dir = temp.create_subdir(L"appdata");
    REQUIRE(!docs_dir.empty());
    REQUIRE(!appdata_dir.empty());

    const std::wstring n11_w = docs_dir + L"\\n11.md";
    const std::wstring n12_w = docs_dir + L"\\n12.md";
    REQUIRE(write_file_bytes(n11_w, "# Note 11\r\n"));
    REQUIRE(write_file_bytes(n12_w, "# Note 12\r\n"));

    const auto n11_u8 = pin_notes::platform::wide_to_utf8(n11_w);
    const auto n12_u8 = pin_notes::platform::wide_to_utf8(n12_w);
    REQUIRE(n11_u8.has_value());
    REQUIRE(n12_u8.has_value());

    SessionSnapshot snap{};
    snap.format_version = pin_notes::core::kSessionFormatVersion;
    snap.next_note_id = NoteId{13};
    snap.active_note_id = NoteId{10};

    NoteRecord t10{};
    t10.id = NoteId{10};
    t10.kind = NoteKind::Temporary;
    t10.title = "T10.md";
    t10.body = "Body 10";
    t10.line_ending = LineEnding::Crlf;
    snap.temp_notes.push_back(t10);

    snap.opened_notes.push_back(OpenedNoteEntry{NoteId{11}, *n11_u8});
    snap.opened_notes.push_back(OpenedNoteEntry{NoteId{12}, *n12_u8});
    snap.popouts.push_back(
        PopOutWindowState{NoteId{10}, LayerMode::Normal, WindowBounds{100, 100, 480, 360}, false});
    snap.popouts.push_back(PopOutWindowState{NoteId{11}, LayerMode::AlwaysOnTop,
                                             WindowBounds{140, 140, 500, 380}, true});
    snap.popouts.push_back(PopOutWindowState{NoteId{12}, LayerMode::DesktopPinned,
                                             WindowBounds{180, 180, 520, 400}, false});

    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    AppCoordinator coord(make_headless_services(appdata_dir));
    REQUIRE(coord.init_graphics());
    coord.hydrate_session_notes(snap);

    // Act & Assert — Step 2: Manually open 10 with custom state before restoring pending pop-outs.
    const PopOutWindowState custom_10{NoteId{10}, LayerMode::AlwaysOnTop,
                                      WindowBounds{180, 180, 500, 380}, true};
    PopOutWindow* pop10 = coord.open_or_focus_popout(NoteId{10}, &custom_10, false);
    REQUIRE(pop10 != nullptr);

    const SessionSnapshot pre_restore = coord.build_session_snapshot();
    REQUIRE(pre_restore.popouts.size() == std::size_t{3});
    CHECK_EQ(pre_restore.popouts[0].note_id, NoteId{10});
    CHECK_EQ(pre_restore.popouts[0].layer, LayerMode::AlwaysOnTop);
    CHECK(pre_restore.popouts[0].chapters_collapsed);
    CHECK_EQ(pre_restore.popouts[1].note_id, NoteId{11});
    CHECK_EQ(pre_restore.popouts[1].layer, LayerMode::AlwaysOnTop);
    CHECK(pre_restore.popouts[1].chapters_collapsed);
    CHECK_EQ(pre_restore.popouts[2].note_id, NoteId{12});
    CHECK_EQ(pre_restore.popouts[2].layer, LayerMode::DesktopPinned);
    CHECK(!pre_restore.popouts[2].chapters_collapsed);

    // Step 3: Restore pending pop-outs twice; live 10 must not be clobbered.
    CHECK_EQ(coord.restore_pending_popouts(hinst, false), std::size_t{2});
    CHECK_EQ(coord.restore_pending_popouts(hinst, false), std::size_t{0});
    CHECK_EQ(coord.popout_count(), std::size_t{3});
    CHECK(coord.find_popout(NoteId{10}) == pop10);
    CHECK_EQ(pop10->layer_mode(), LayerMode::AlwaysOnTop);
    CHECK(pop10->note_pane().chapters_collapsed());

    PopOutWindow* pop11 = coord.find_popout(NoteId{11});
    PopOutWindow* pop12 = coord.find_popout(NoteId{12});
    REQUIRE(pop11 != nullptr);
    REQUIRE(pop12 != nullptr);
    CHECK_EQ(pop11->layer_mode(), LayerMode::AlwaysOnTop);
    CHECK(pop11->note_pane().chapters_collapsed());
    CHECK_EQ(pop12->layer_mode(), LayerMode::DesktopPinned);
    CHECK(!pop12->note_pane().chapters_collapsed());
    CHECK(coord.pending_popout_states().empty());

    // Step 4: Close 10 via Ctrl+W + reap; manifest retains only {11, 12} while 10 stays in store.
    CHECK(pop10->handle_shortcut('W', true, false));
    coord.reap_retired_popouts();
    CHECK(coord.find_popout(NoteId{10}) == nullptr);
    CHECK(coord.store().find(NoteId{10}) != nullptr);

    const pin_notes::core::SessionIO io = pin_notes::platform::make_session_io(appdata_dir);
    const SessionLoadResult loaded4 = pin_notes::core::load_session(io);
    REQUIRE(loaded4.status == SessionLoadStatus::Ok);
    REQUIRE(loaded4.snapshot.popouts.size() == std::size_t{2});
    CHECK_EQ(loaded4.snapshot.popouts[0].note_id, NoteId{11});
    CHECK_EQ(loaded4.snapshot.popouts[1].note_id, NoteId{12});

    // Step 5: Reopen 10, close via WM_CLOSE + reap, then reopen again; exact order {11, 12, 10}.
    PopOutWindow* pop10_reopened = coord.open_or_focus_popout(NoteId{10}, nullptr, false);
    REQUIRE(pop10_reopened != nullptr);
    ::SendMessageW(pop10_reopened->hwnd(), WM_CLOSE, 0, 0);
    coord.reap_retired_popouts();
    CHECK(coord.find_popout(NoteId{10}) == nullptr);

    PopOutWindow* pop10_final = coord.open_or_focus_popout(NoteId{10}, nullptr, false);
    REQUIRE(pop10_final != nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{3});

    const SessionSnapshot snap5 = coord.build_session_snapshot();
    REQUIRE(snap5.popouts.size() == std::size_t{3});
    CHECK_EQ(snap5.popouts[0].note_id, NoteId{11});
    CHECK_EQ(snap5.popouts[1].note_id, NoteId{12});
    CHECK_EQ(snap5.popouts[2].note_id, NoteId{10});

    // Step 6: Cascade-delete 10 and cascade-close 11; only 12 survives.
    CHECK(coord.delete_temporary_note(NoteId{10}));
    CHECK(coord.close_opened_note(NoteId{11}));
    CHECK_EQ(coord.popout_count(), std::size_t{1});
    CHECK(coord.find_popout(NoteId{10}) == nullptr);
    CHECK(coord.find_popout(NoteId{11}) == nullptr);
    CHECK(coord.find_popout(NoteId{12}) != nullptr);

    // Step 7: Fresh coordinator restores only 12 with DesktopPinned and chapters_collapsed == false.
    AppCoordinator coord2(make_headless_services(appdata_dir));
    REQUIRE(coord2.init_graphics());
    const SessionLoadResult load_final = coord2.load_and_hydrate_session();
    CHECK_EQ(load_final.status, SessionLoadStatus::Ok);
    CHECK_EQ(coord2.restore_pending_popouts(hinst, false), std::size_t{1});

    PopOutWindow* restored_12 = coord2.find_popout(NoteId{12});
    REQUIRE(restored_12 != nullptr);
    CHECK_EQ(restored_12->layer_mode(), LayerMode::DesktopPinned);
    CHECK(!restored_12->note_pane().chapters_collapsed());
    CHECK(coord2.store().find(NoteId{10}) == nullptr);
    CHECK(coord2.store().find(NoteId{11}) == nullptr);
    CHECK(coord2.store().find(NoteId{12}) != nullptr);
}
