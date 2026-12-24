#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/BorderlessChrome.hpp"
#include "ui/PopOutWindow.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace core = pin_notes::core;
namespace platform = pin_notes::platform;
namespace ui = pin_notes::ui;
namespace tp = pin_notes::test_platform;

ui::CoordinatorServices make_sandboxed_services(const std::wstring& appdata_dir,
                                                int& error_box_count) {
    ui::CoordinatorServices services{};
    services.session_io = platform::make_session_io(appdata_dir);
    services.is_startup_enabled = []() { return false; };
    services.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    services.get_exe_path = []() { return std::wstring(L"C:\\Sandboxed\\PinNotes.exe"); };
    services.show_message_box = [&error_box_count](HWND, std::wstring_view, std::wstring_view,
                                                   UINT) { ++error_box_count; };
    services.open_hyperlink = [](std::string_view) { return false; };
    services.now_ms = []() -> std::uint64_t { return 1000; };
    services.enable_tray = false;
    services.enable_file_watcher = false;
    return services;
}

bool file_exists(const std::wstring& path) noexcept {
    return ::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool has_any_tmp_files(const std::wstring& dir) {
    const std::wstring pattern = dir + L"\\*.tmp";
    WIN32_FIND_DATAW fd{};
    HANDLE find = ::FindFirstFileW(pattern.c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return false;
    }
    ::FindClose(find);
    return true;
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

std::size_t paint_popout_and_count_nonzero_pixels(ui::PopOutWindow& pop, int width, int height) {
    if (width <= 0 || height <= 0) {
        return 0;
    }
    platform::UniqueMemoryDc mem_dc(::CreateCompatibleDC(nullptr));
    if (!mem_dc) {
        return 0;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    platform::UniqueGdiObject<HBITMAP> dib(
        ::CreateDIBSection(mem_dc.get(), &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
    if (!dib || bits == nullptr) {
        return 0;
    }

    const std::size_t pixel_count =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    auto* pixels = static_cast<std::uint32_t*>(bits);
    std::memset(pixels, 0, pixel_count * sizeof(std::uint32_t));

    HGDIOBJ old_bmp = ::SelectObject(mem_dc.get(), dib.get());
    if (old_bmp == nullptr || old_bmp == HGDI_ERROR) {
        return 0;
    }
    pop.paint_to_dc(mem_dc.get());
    ::GdiFlush();
    ::SelectObject(mem_dc.get(), old_bmp);

    std::size_t nonzero = 0;
    for (std::size_t i = 0; i < pixel_count; ++i) {
        if ((pixels[i] & 0x00FFFFFFu) != 0u) {
            ++nonzero;
        }
    }
    return nonzero;
}

}  // namespace

TEST(Slice35_Boundaries,
     PopOutWindow_ActionSaveNoteAs_ReEntrantMutation_NoUafOrBogusError) {
    // Arrange
    tp::ScopedTempDir temp(L"S35B_SaveAs");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());

    int error_box_count = 0;
    ui::AppCoordinator coord(make_sandboxed_services(appdata, error_box_count));

    // Case A: Re-entrant NoteStore vector reallocation during first confirm_yes_no.
    {
        const core::NoteId id_realloc = coord.create_temporary_note();
        REQUIRE(id_realloc != core::kInvalidNoteId);
        REQUIRE(coord.rename_temporary_note(
            id_realloc, "long_initial_title_exceeding_sso_buffer_0123456789.md"));
        coord.edit_note_body(id_realloc, "Realloc body");

        ui::PopOutWindow* pop_realloc = coord.open_or_focus_popout(id_realloc, nullptr, false);
        REQUIRE(pop_realloc != nullptr);

        std::wstring suggested_name;
        ui::PopOutDialogHooks hooks{};
        hooks.prompt_confirm_yes_no = [&coord](HWND, std::wstring_view, std::wstring_view) {
            for (int i = 0; i < 64; ++i) {
                (void)coord.create_temporary_note();
            }
            return true;
        };
        hooks.pick_save_file =
            [&suggested_name](HWND, std::wstring_view suggested) -> std::optional<std::wstring> {
            suggested_name.assign(suggested);
            return std::nullopt;
        };
        pop_realloc->set_dialog_hooks(std::move(hooks));

        // Act
        CHECK(pop_realloc->handle_shortcut('S', true, true));

        // Assert
        CHECK(suggested_name == L"long_initial_title_exceeding_sso_buffer_0123456789.md");
        CHECK_EQ(error_box_count, 0);
        (void)coord.close_popout_for_note(id_realloc);
    }

    // Case B: Re-entrant deletion during first confirm_yes_no.
    {
        const core::NoteId id_del1 = coord.create_temporary_note();
        REQUIRE(id_del1 != core::kInvalidNoteId);
        REQUIRE(coord.rename_temporary_note(id_del1, "Del1"));

        ui::PopOutWindow* pop_del1 = coord.open_or_focus_popout(id_del1, nullptr, false);
        REQUIRE(pop_del1 != nullptr);

        const std::wstring should_not_write = docs + L"\\should_not_write.md";
        int pick_calls = 0;
        ui::PopOutDialogHooks hooks{};
        hooks.prompt_confirm_yes_no = [&coord, id_del1](HWND, std::wstring_view,
                                                        std::wstring_view) {
            (void)coord.delete_temporary_note(id_del1);
            return true;
        };
        hooks.pick_save_file =
            [&pick_calls, &should_not_write](HWND, std::wstring_view) -> std::optional<std::wstring> {
            ++pick_calls;
            return should_not_write;
        };
        pop_del1->set_dialog_hooks(std::move(hooks));

        // Act
        (void)pop_del1->handle_shortcut('S', true, true);
        coord.reap_retired_popouts();

        // Assert (strict contract: must not invoke pick_save_file or show error after deletion)
        CHECK_EQ(pick_calls, 0);
        CHECK_EQ(error_box_count, 0);
        CHECK(!file_exists(should_not_write));
    }

    // Case C: Re-entrant deletion during second collision confirm_yes_no.
    {
        const std::wstring target_path = docs + L"\\target.txt";
        REQUIRE(tp::write_file_bytes(target_path, "Target keep\r\n"));
        const ui::OpenFileOutcome open_target = coord.open_file_from_wide_path(target_path);
        REQUIRE(open_target.status == ui::OpenFileStatus::Ok);
        const core::NoteId target_id = open_target.note_id;

        const core::NoteId id_del2 = coord.create_temporary_note();
        REQUIRE(id_del2 != core::kInvalidNoteId);
        REQUIRE(coord.rename_temporary_note(id_del2, "Source"));
        coord.edit_note_body(id_del2, "Source body");

        ui::PopOutWindow* pop_del2 = coord.open_or_focus_popout(id_del2, nullptr, false);
        REQUIRE(pop_del2 != nullptr);

        int confirm_calls = 0;
        ui::PopOutDialogHooks hooks{};
        hooks.prompt_confirm_yes_no = [&coord, id_del2, &confirm_calls](HWND, std::wstring_view,
                                                                        std::wstring_view) {
            ++confirm_calls;
            if (confirm_calls == 2) {
                (void)coord.delete_temporary_note(id_del2);
            }
            return true;
        };
        hooks.pick_save_file =
            [&target_path](HWND, std::wstring_view) -> std::optional<std::wstring> {
            return target_path;
        };
        pop_del2->set_dialog_hooks(std::move(hooks));

        // Act
        (void)pop_del2->handle_shortcut('S', true, true);
        coord.reap_retired_popouts();

        // Assert
        CHECK_EQ(confirm_calls, 2);
        const std::optional<std::string> disk_bytes = platform::read_file_bytes(target_path);
        REQUIRE(disk_bytes.has_value());
        CHECK_EQ(*disk_bytes, std::string("Target keep\r\n"));
        CHECK(coord.store().find(target_id) != nullptr);
    }
}

TEST(Slice35_Boundaries, PopOutWindow_ActionSaveNoteAs_AdversarialPaths_PreservesNoteAndNoTmpLeak) {
    // Arrange
    tp::ScopedTempDir temp(L"S35B_SaveAsBadPaths");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());

    int error_box_count = 0;
    ui::AppCoordinator coord(make_sandboxed_services(appdata, error_box_count));

    // Case D: Adversarial pick_save_file path rows.
    {
        const core::NoteId id_bad = coord.create_temporary_note();
        REQUIRE(id_bad != core::kInvalidNoteId);
        coord.edit_note_body(id_bad, "Original body");

        ui::PopOutWindow* pop_bad = coord.open_or_focus_popout(id_bad, nullptr, false);
        REQUIRE(pop_bad != nullptr);

        std::optional<std::wstring> next_pick_path;
        ui::PopOutDialogHooks hooks{};
        hooks.prompt_confirm_yes_no = [](HWND, std::wstring_view, std::wstring_view) {
            return true;
        };
        hooks.pick_save_file =
            [&next_pick_path](HWND, std::wstring_view) -> std::optional<std::wstring> {
            return next_pick_path;
        };
        pop_bad->set_dialog_hooks(std::move(hooks));

        struct BadPathRow {
            std::optional<std::wstring> path;
            int expected_error_delta;
        };
        const BadPathRow bad_rows[] = {
            {std::nullopt, 0},
            {std::wstring(L""), 0},
            {std::wstring(1, static_cast<wchar_t>(0xD800)), 0},
            {std::wstring(L"   "), 1},
            {docs + std::wstring(L"\\a\0b.md", 7), 1},
            {docs + L"\\missing_dir\\out.md", 1},
        };

        for (std::size_t i = 0; i < std::size(bad_rows); ++i) {
            const int before_errors = error_box_count;
            next_pick_path = bad_rows[i].path;

            // Act
            (void)pop_bad->handle_shortcut('S', true, true);

            // Assert
            const int error_delta = error_box_count - before_errors;
            CHECK_EQ(error_delta, bad_rows[i].expected_error_delta);

            const core::NoteRecord* rec = coord.store().find(id_bad);
            REQUIRE(rec != nullptr);
            CHECK_EQ(rec->kind, core::NoteKind::Temporary);
            CHECK_EQ(rec->body, std::string("Original body"));
            CHECK(!has_any_tmp_files(docs));
        }

        (void)coord.close_popout_for_note(id_bad);
    }
}

TEST(Slice35_Boundaries,
     PopOutWindow_BoundsAndNullMessageGuards_ClampsUndersizedAndHandlesNulls) {
    // Arrange
    tp::ScopedTempDir temp(L"S35B_Bounds");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    int error_box_count = 0;
    ui::AppCoordinator coord(make_sandboxed_services(appdata, error_box_count));

    const core::NoteId id = coord.create_temporary_note();
    REQUIRE(id != core::kInvalidNoteId);
    REQUIRE(coord.rename_temporary_note(id, "bounds.md"));
    coord.edit_note_body(id, "# Heading\r\nBody");

    // Part A: Undersized / negative bounds clamping.
    const core::WindowBounds bad_bounds[] = {
        core::WindowBounds{-1200, -400, 0, 0},
        core::WindowBounds{0, 0, -500, -300},
        core::WindowBounds{100, 100, 299, 219},
    };
    for (std::size_t i = 0; i < std::size(bad_bounds); ++i) {
        const core::WindowBounds& row = bad_bounds[i];
        const core::PopOutWindowState init_state{id, core::LayerMode::Normal, row, false};

        // Act
        ui::PopOutWindow* pop = coord.open_or_focus_popout(id, &init_state, false);
        REQUIRE(pop != nullptr);

        const float scale = ui::get_window_dpi_scale(pop->hwnd());
        const int min_w = std::max(300, ui::dip_to_px(300.0f, scale));
        const int min_h = std::max(220, ui::dip_to_px(220.0f, scale));
        const core::PopOutWindowState st = pop->capture_window_state();
        const std::size_t nonzero =
            paint_popout_and_count_nonzero_pixels(*pop, st.bounds.width, st.bounds.height);

        // Assert
        CHECK_EQ(st.bounds.x, row.x);
        CHECK_EQ(st.bounds.y, row.y);
        CHECK(st.bounds.width >= min_w);
        CHECK(st.bounds.height >= min_h);
        CHECK(nonzero > std::size_t{100});

        CHECK(coord.close_popout_for_note(id));
    }

    // Part C: Null / zero message and paint guards.
    const core::PopOutWindowState guard_state{id, core::LayerMode::Normal, {100, 100, 640, 480},
                                              false};
    ui::PopOutWindow* pop = coord.open_or_focus_popout(id, &guard_state, false);
    REQUIRE(pop != nullptr);

    ::SendMessageW(pop->hwnd(), WM_DPICHANGED, MAKEWPARAM(0, 0), 0);
    ::SendMessageW(pop->hwnd(), WM_GETMINMAXINFO, 0, 0);
    ::SendMessageW(pop->hwnd(), WM_SIZE, SIZE_MINIMIZED, 0);
    ::SendMessageW(pop->hwnd(), WM_SIZE, SIZE_RESTORED, 0);
    pop->paint_to_dc(nullptr);

    CHECK(pop->hwnd() != nullptr && ::IsWindow(pop->hwnd()) != FALSE);
    const core::PopOutWindowState after_guards = pop->capture_window_state();
    CHECK(after_guards.bounds.width >= 300);
    CHECK(after_guards.bounds.height >= 220);

    CHECK(coord.close_popout_for_note(id));
}

TEST(Slice35_Boundaries, PopOutWindow_ShowsChaptersPanel_TracksNarrowWidthThreshold) {
    tp::ScopedTempDir temp(L"S35B_ChapVis");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    int error_box_count = 0;
    ui::AppCoordinator coord(make_sandboxed_services(appdata, error_box_count));

    const core::NoteId id = coord.create_temporary_note();
    REQUIRE(id != core::kInvalidNoteId);
    REQUIRE(coord.rename_temporary_note(id, "bounds.md"));
    coord.edit_note_body(id, "# Heading\r\nBody");

    const core::PopOutWindowState vis_state{id, core::LayerMode::Normal, {100, 100, 640, 480},
                                            false};
    ui::PopOutWindow* pop = coord.open_or_focus_popout(id, &vis_state, false);
    REQUIRE(pop != nullptr);
    const float scale = ui::get_window_dpi_scale(pop->hwnd());

    // Restored outer inset is 4 DIP per side (8 DIP total) -> 510 - 8 = 502 (< 503), 512 - 8 = 504.
    const int w510_px = ui::dip_to_px(510.0f, scale);
    const int w512_px = ui::dip_to_px(512.0f, scale);
    const int h480_px = ui::dip_to_px(480.0f, scale);

    ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, w510_px, h480_px,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    const core::PopOutWindowLayout layout_510 = ui::compute_win98_popout_layout(
        core::SizeDip{510.0f, 480.0f}, core::NoteFormat::Markdown,
        core::ChaptersVisibility::Expanded, false);
    CHECK_EQ(layout_510.show_chapters_panel, false);
    CHECK_EQ(pop->shows_chapters_panel(), false);

    ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, w512_px, h480_px,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    const core::PopOutWindowLayout layout_512 = ui::compute_win98_popout_layout(
        core::SizeDip{512.0f, 480.0f}, core::NoteFormat::Markdown,
        core::ChaptersVisibility::Expanded, false);
    CHECK_EQ(layout_512.show_chapters_panel, true);
    CHECK_EQ(pop->shows_chapters_panel(), true);

    CHECK(coord.close_popout_for_note(id));
}

TEST(Slice35_Boundaries,
     AppCoordinator_TranslateShortcutMessage_AdversarialModifiersDesktopPinnedAndNeedsSaveAs) {
    // Arrange
    tp::ScopedTempDir temp(L"S35B_Shortcuts");
    REQUIRE(temp.valid());
    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    const std::wstring sub_dir = temp.create_subdir(L"docs\\sub");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());
    REQUIRE(!sub_dir.empty());

    int error_box_count = 0;
    ui::AppCoordinator coord(make_sandboxed_services(appdata, error_box_count));

    const core::NoteId t_id = coord.create_temporary_note();
    REQUIRE(t_id != core::kInvalidNoteId);
    REQUIRE(coord.rename_temporary_note(t_id, "temp.md"));
    coord.edit_note_body(t_id, "# T\r\nBody");

    const std::wstring orphan_path = sub_dir + L"\\orphan.md";
    REQUIRE(tp::write_file_bytes(orphan_path, "Orphan"));
    const ui::OpenFileOutcome open_orphan = coord.open_file_from_wide_path(orphan_path);
    REQUIRE(open_orphan.status == ui::OpenFileStatus::Ok);
    const core::NoteId o_id = open_orphan.note_id;

    REQUIRE(::DeleteFileW(orphan_path.c_str()) != FALSE);
    REQUIRE(::RemoveDirectoryW(sub_dir.c_str()) != FALSE);
    REQUIRE(!ui::AppCoordinator::parent_directory_exists(orphan_path));

    const core::PopOutWindowState norm_state{t_id, core::LayerMode::Normal, {120, 120, 520, 400},
                                             false};
    const core::PopOutWindowState desk_state{o_id, core::LayerMode::DesktopPinned,
                                             {180, 180, 520, 400}, false};
    ui::PopOutWindow* pop_norm = coord.open_or_focus_popout(t_id, &norm_state, false);
    ui::PopOutWindow* pop_desk = coord.open_or_focus_popout(o_id, &desk_state, false);
    REQUIRE(pop_norm != nullptr);
    REQUIRE(pop_desk != nullptr);
    REQUIRE(pop_norm->note_pane().editor_host().hwnd() != nullptr);
    REQUIRE(pop_desk->note_pane().editor_host().hwnd() != nullptr);

    struct KeyStateMock {
        bool ctrl = false;
        bool shift = false;
        bool alt = false;

        SHORT query(int vk) const noexcept {
            if (vk == VK_CONTROL) {
                return ctrl ? static_cast<SHORT>(-32768) : 0;
            }
            if (vk == VK_SHIFT) {
                return shift ? static_cast<SHORT>(-32768) : 0;
            }
            if (vk == VK_MENU) {
                return alt ? static_cast<SHORT>(-32768) : 0;
            }
            return 0;
        }
    };

    KeyStateMock keys{};
    int norm_confirm_calls = 0;
    int desk_confirm_calls = 0;

    ui::PopOutDialogHooks norm_hooks{};
    norm_hooks.get_key_state = [&keys](int vk) { return keys.query(vk); };
    norm_hooks.prompt_confirm_yes_no = [&norm_confirm_calls](HWND, std::wstring_view,
                                                             std::wstring_view) {
        ++norm_confirm_calls;
        return false;
    };
    pop_norm->set_dialog_hooks(std::move(norm_hooks));

    ui::PopOutDialogHooks desk_hooks{};
    desk_hooks.get_key_state = [&keys](int vk) { return keys.query(vk); };
    desk_hooks.prompt_confirm_yes_no = [&desk_confirm_calls](HWND, std::wstring_view,
                                                             std::wstring_view) {
        ++desk_confirm_calls;
        return false;
    };
    pop_desk->set_dialog_hooks(std::move(desk_hooks));

    // Part A: Rejected message / modifier table.
    const bool initial_norm_edit = pop_norm->note_pane().is_edit_mode();
    const bool initial_norm_collapsed = pop_norm->note_pane().chapters_collapsed();
    const HWND norm_editor = pop_norm->note_pane().editor_host().hwnd();

    struct ShortcutRow {
        bool use_null_hwnd;
        UINT message;
        WPARAM vk;
        bool ctrl;
        bool shift;
        bool alt;
        LPARAM lparam;
    };
    const ShortcutRow rejected_rows[] = {
        {true, WM_KEYDOWN, 'W', true, false, false, 0},
        {false, WM_KEYUP, 'W', true, false, false, 0},
        {false, WM_SYSKEYDOWN, 'E', true, false, false, 0},
        {false, WM_CHAR, 'E', true, false, false, 0},
        {false, WM_KEYDOWN, 'E', true, false, false, static_cast<LPARAM>(1u << 30)},
        {false, WM_KEYDOWN, 'W', true, false, true, 0},
        {false, WM_KEYDOWN, 'E', false, false, false, 0},
        {false, WM_KEYDOWN, 'W', true, true, false, 0},
        {false, WM_KEYDOWN, 'E', true, true, false, 0},
        {false, WM_KEYDOWN, VK_OEM_5, true, true, false, 0},
    };

    for (std::size_t i = 0; i < std::size(rejected_rows); ++i) {
        const ShortcutRow& row = rejected_rows[i];
        keys.ctrl = row.ctrl;
        keys.shift = row.shift;
        keys.alt = row.alt;

        MSG msg{};
        msg.hwnd = row.use_null_hwnd ? nullptr : norm_editor;
        msg.message = row.message;
        msg.wParam = row.vk;
        msg.lParam = row.lparam;

        CHECK(!coord.translate_shortcut_message(msg));
    }
    CHECK_EQ(coord.popout_count(), std::size_t{2});
    CHECK_EQ(pop_norm->note_pane().is_edit_mode(), initial_norm_edit);
    CHECK_EQ(pop_norm->note_pane().chapters_collapsed(), initial_norm_collapsed);

    // Part B: DesktopPinned child GA_ROOT routing.
    const bool initial_desk_edit = pop_desk->note_pane().is_edit_mode();
    keys.ctrl = true;
    keys.shift = false;
    keys.alt = false;
    MSG desk_msg{};
    desk_msg.hwnd = pop_desk->note_pane().editor_host().hwnd();
    desk_msg.message = WM_KEYDOWN;
    desk_msg.wParam = 'E';
    desk_msg.lParam = 0;

    CHECK(coord.translate_shortcut_message(desk_msg));
    CHECK_EQ(pop_desk->note_pane().is_edit_mode(), !initial_desk_edit);

    // Part C: Ctrl+S NeedsSaveAs on Temp Note and orphan Opened Note.
    const core::NoteRecord* t_before = coord.store().find(t_id);
    const core::NoteRecord* o_before = coord.store().find(o_id);
    REQUIRE(t_before != nullptr);
    REQUIRE(o_before != nullptr);
    const std::string t_body_before = t_before->body;
    const core::NoteKind t_kind_before = t_before->kind;
    const std::string o_body_before = o_before->body;
    const std::string o_path_before = o_before->display_path;
    const core::NoteKind o_kind_before = o_before->kind;

    CHECK(pop_norm->handle_shortcut('S', true, false));
    CHECK(pop_desk->handle_shortcut('S', true, false));

    CHECK_EQ(norm_confirm_calls, 1);
    CHECK_EQ(desk_confirm_calls, 1);
    CHECK_EQ(error_box_count, 0);

    const core::NoteRecord* t_after = coord.store().find(t_id);
    const core::NoteRecord* o_after = coord.store().find(o_id);
    REQUIRE(t_after != nullptr);
    REQUIRE(o_after != nullptr);
    CHECK_EQ(t_after->kind, t_kind_before);
    CHECK_EQ(t_after->body, t_body_before);
    CHECK_EQ(o_after->kind, o_kind_before);
    CHECK_EQ(o_after->body, o_body_before);
    CHECK_EQ(o_after->display_path, o_path_before);
}

TEST(Slice35_Boundaries,
     PopOutWindow_AdversarialCaptionsAndCorruptSessionPrune_LiteralTitlesAndClampedRestore) {
    // Arrange
    tp::ScopedTempDir temp(L"S35B_Captions");
    REQUIRE(temp.valid());
    const std::wstring appdata1 = temp.create_subdir(L"appdata1");
    const std::wstring appdata2 = temp.create_subdir(L"appdata2");
    const std::wstring docs = temp.create_subdir(L"docs");
    REQUIRE(!appdata1.empty());
    REQUIRE(!appdata2.empty());
    REQUIRE(!docs.empty());

    // Part A: Adversarial captions painted at 300x220.
    int errors1 = 0;
    ui::AppCoordinator coord1(make_sandboxed_services(appdata1, errors1));

    struct CaptionRow {
        std::string utf8_title;
        std::wstring expected_caption;
    };
    const CaptionRow caption_rows[] = {
        {"&File %s %n %p 100% <script>{{x}}</script>",
         L"&File %s %n %p 100% <script>{{x}}</script>"},
        {"\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xF0\x9F\x8E\x89\xE2\x80\x8BTitle.md",
         L"\u65E5\u672C\u8A9E\U0001F389\u200BTitle.md"},
        {std::string(1024, 'W') + ".md", std::wstring(1024, L'W') + L".md"},
    };

    for (std::size_t i = 0; i < std::size(caption_rows); ++i) {
        const core::NoteId id = coord1.create_temporary_note();
        REQUIRE(id != core::kInvalidNoteId);
        REQUIRE(coord1.rename_temporary_note(id, caption_rows[i].utf8_title));
        coord1.edit_note_body(id, "Caption body");

        const core::PopOutWindowState state{id, core::LayerMode::Normal, {100, 100, 300, 220},
                                            false};
        ui::PopOutWindow* pop = coord1.open_or_focus_popout(id, &state, false);
        REQUIRE(pop != nullptr);

        // Act & Assert
        CHECK(read_window_text(pop->hwnd()) == caption_rows[i].expected_caption);
        const std::size_t nonzero = paint_popout_and_count_nonzero_pixels(*pop, 300, 220);
        CHECK(nonzero > std::size_t{100});

        CHECK(coord1.close_popout_for_note(id));
    }

    // Case 4: Empty title + dirty flag.
    {
        core::SessionSnapshot empty_title_snap{};
        empty_title_snap.format_version = core::kSessionFormatVersion;
        empty_title_snap.next_note_id = 8;
        empty_title_snap.active_note_id = 7;

        core::NoteRecord rec{};
        rec.id = 7;
        rec.kind = core::NoteKind::Temporary;
        rec.title = "";
        rec.body = "Hi";
        rec.sync = core::SyncFlags{true, false, false};
        empty_title_snap.temp_notes.push_back(std::move(rec));

        coord1.hydrate_session_notes(empty_title_snap, nullptr, false);

        const core::PopOutWindowState state{7, core::LayerMode::Normal, {100, 100, 300, 220},
                                            false};
        ui::PopOutWindow* pop = coord1.open_or_focus_popout(7, &state, false);
        REQUIRE(pop != nullptr);

        // NoteStore::restore_session normalizes empty Temporary Note titles to "Untitled 1.md"
        // and clears sync flags (Temporary Notes auto-persist and are never dirty).
        CHECK(read_window_text(pop->hwnd()) == L"Untitled 1.md");
        const std::size_t nonzero = paint_popout_and_count_nonzero_pixels(*pop, 300, 220);
        CHECK(nonzero > std::size_t{100});

        CHECK(coord1.close_popout_for_note(7));
    }

    // Part B: Corrupt session pruning + negative-dim restore.
    const std::wstring bad_utf8_path = docs + L"\\bad_utf8.md";
    REQUIRE(tp::write_file_bytes(bad_utf8_path, std::string_view("\xFF\xFE\x00\x61", 4)));
    const std::optional<std::string> bad_utf8_path_utf8 = platform::wide_to_utf8(bad_utf8_path);
    REQUIRE(bad_utf8_path_utf8.has_value());

    core::SessionSnapshot snap{};
    snap.format_version = core::kSessionFormatVersion;
    snap.next_note_id = 10;
    snap.active_note_id = 5;

    core::NoteRecord valid_temp{};
    valid_temp.id = 5;
    valid_temp.kind = core::NoteKind::Temporary;
    valid_temp.title = "Valid.md";
    valid_temp.body = "Body";
    snap.temp_notes.push_back(std::move(valid_temp));

    snap.opened_notes.push_back(core::OpenedNoteEntry{6, *bad_utf8_path_utf8});
    snap.popouts.push_back(core::PopOutWindowState{core::kInvalidNoteId, core::LayerMode::Normal,
                                                   {100, 100, 400, 300}, false});
    snap.popouts.push_back(core::PopOutWindowState{std::numeric_limits<core::NoteId>::max(),
                                                   core::LayerMode::Normal, {100, 100, 400, 300},
                                                   false});
    snap.popouts.push_back(
        core::PopOutWindowState{6, core::LayerMode::Normal, {100, 100, 400, 300}, false});
    snap.popouts.push_back(core::PopOutWindowState{5, core::LayerMode::AlwaysOnTop,
                                                   {-1600, -900, 0, -50}, true});

    int errors2 = 0;
    ui::AppCoordinator coord2(make_sandboxed_services(appdata2, errors2));
    coord2.hydrate_session_notes(snap, nullptr, false);

    CHECK_EQ(coord2.pending_popout_states().size(), std::size_t{1});
    CHECK(coord2.store().find(6) == nullptr);

    const std::size_t restored = coord2.restore_pending_popouts(::GetModuleHandleW(nullptr), false);
    CHECK_EQ(restored, std::size_t{1});
    CHECK_EQ(coord2.popout_count(), std::size_t{1});

    ui::PopOutWindow* p5 = coord2.find_popout(5);
    REQUIRE(p5 != nullptr);
    const core::PopOutWindowState st5 = p5->capture_window_state();
    CHECK_EQ(st5.note_id, core::NoteId{5});
    CHECK_EQ(st5.bounds.x, -1600);
    CHECK_EQ(st5.bounds.y, -900);
    CHECK(st5.bounds.width >= 300);
    CHECK(st5.bounds.height >= 220);
    CHECK_EQ(st5.layer, core::LayerMode::AlwaysOnTop);
    CHECK_EQ(st5.chapters_collapsed, true);
    CHECK_EQ(errors2, 0);
}
