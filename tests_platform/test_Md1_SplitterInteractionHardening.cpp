#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/BorderlessChrome.hpp"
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

#include <array>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using pin_notes::core::ChaptersVisibility;
using pin_notes::core::LayerMode;
using pin_notes::core::MainWindowLayout;
using pin_notes::core::NoteFormat;
using pin_notes::core::NoteId;
using pin_notes::core::NoteRecord;
using pin_notes::core::PopOutWindowLayout;
using pin_notes::core::PopOutWindowState;
using pin_notes::core::SessionIO;
using pin_notes::core::SizeDip;
using pin_notes::core::WindowBounds;
using pin_notes::core::kDefaultChaptersPanelWidthDip;
using pin_notes::core::kDefaultLeftPanelWidthDip;
using pin_notes::core::kInvalidNoteId;
using pin_notes::core::kMaxChaptersPanelWidthDip;
using pin_notes::core::kMaxLeftPanelWidthDip;
using pin_notes::core::kMinChaptersPanelWidthDip;
using pin_notes::core::kMinLeftPanelWidthDip;
using pin_notes::core::kSessionManifestRelPath;
using pin_notes::platform::make_session_io;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::MainWindow;
using pin_notes::ui::MainWindowDialogHooks;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::compute_splitter_drag_width_dip;
using pin_notes::ui::compute_splitter_hit_rect_px;
using pin_notes::ui::compute_win98_main_layout;
using pin_notes::ui::compute_win98_popout_layout;
using pin_notes::ui::dip_to_px;
using pin_notes::ui::get_window_dpi_scale;
using pin_notes::ui::to_win_rect;

CoordinatorServices make_counting_services(const std::wstring& appdata_dir, int& manifest_writes) {
    SessionIO base_io = make_session_io(appdata_dir);

    SessionIO counting_io{};
    counting_io.read_bytes = base_io.read_bytes;
    counting_io.write_atomic = [base_io, &manifest_writes](std::string_view rel_path,
                                                           std::string_view bytes) {
        if (rel_path == kSessionManifestRelPath) {
            ++manifest_writes;
        }
        return base_io.write_atomic(rel_path, bytes);
    };
    counting_io.remove = base_io.remove;

    CoordinatorServices svc{};
    svc.session_io = std::move(counting_io);
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\Test\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    return svc;
}

LPARAM pack_client_lparam(int x, int y) noexcept {
    return MAKELPARAM(static_cast<short>(x), static_cast<short>(y));
}

bool rect_empty(const RECT& r) noexcept {
    return r.right <= r.left || r.bottom <= r.top;
}

POINT rect_center(const RECT& r) noexcept {
    return POINT{static_cast<LONG>((r.left + r.right) / 2),
                 static_cast<LONG>((r.top + r.bottom) / 2)};
}

SizeDip client_size_dip(HWND hwnd, float scale) noexcept {
    RECT cr{};
    if (hwnd == nullptr || ::GetClientRect(hwnd, &cr) == FALSE || scale <= 0.0f) {
        return SizeDip{};
    }
    return SizeDip{
        static_cast<float>(cr.right - cr.left) / scale,
        static_cast<float>(cr.bottom - cr.top) / scale,
    };
}

}  // namespace

TEST(Md1_SplitterInteraction,
     MainWindowHiddenAndDefaultDblClkNoOp_InfoTipDismiss_HitBoundsAndRenameCommit) {
    ScopedTempDir tmp(L"Md1SplitHardMain");
    REQUIRE(tmp.valid());

    int manifest_writes = 0;
    AppCoordinator coord(make_counting_services(tmp.path(), manifest_writes));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    MainWindow mw(coord);
    std::vector<int> recorded_show_cmds;
    MainWindowDialogHooks hooks{};
    hooks.on_show_window = [&](HWND, int cmd_show) { recorded_show_cmds.push_back(cmd_show); };
    mw.set_dialog_hooks(std::move(hooks));

    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
    REQUIRE(mw.hwnd() != nullptr);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    const NoteId md_id = coord.active_note_id();
    REQUIRE(md_id != kInvalidNoteId);
    (void)coord.edit_note_body(md_id, "# H1\r\nBody\r\n");

    // Temporary notes are always Markdown; open a real .txt file for NoteFormat::PlainText.
    REQUIRE(make_session_io(tmp.path()).write_atomic("Plain.txt", "Plain text body\r\n"));
    const auto opened_txt = coord.open_file_from_wide_path(tmp.path() + L"\\Plain.txt");
    REQUIRE(opened_txt.status == pin_notes::ui::OpenFileStatus::Ok);
    const NoteId txt_id = opened_txt.note_id;
    REQUIRE(txt_id != kInvalidNoteId);
    mw.select_note(md_id);
    REQUIRE(coord.active_note_id() == md_id);

    const float scale = get_window_dpi_scale(mw.hwnd());
    ::SetWindowPos(mw.hwnd(), nullptr, 0, 0, dip_to_px(1080.0f, scale),
                   dip_to_px(640.0f, scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    // 1. Half-open [left, right) hit boundaries on both splitters.
    const RECT left_hit = mw.left_splitter_hit_rect_px();
    const RECT chap_hit = mw.chapters_splitter_hit_rect_px();
    REQUIRE(!rect_empty(left_hit));
    REQUIRE(!rect_empty(chap_hit));
    const POINT left_c = rect_center(left_hit);
    const POINT chap_c = rect_center(chap_hit);

    CHECK(!mw.wants_splitter_cursor(left_hit.left - 1, left_c.y));
    CHECK(mw.wants_splitter_cursor(left_hit.left, left_c.y));
    CHECK(mw.wants_splitter_cursor(left_hit.right - 1, left_c.y));
    CHECK(!mw.wants_splitter_cursor(left_hit.right, left_c.y));

    CHECK(!mw.wants_splitter_cursor(chap_hit.left - 1, chap_c.y));
    CHECK(mw.wants_splitter_cursor(chap_hit.left, chap_c.y));
    CHECK(mw.wants_splitter_cursor(chap_hit.right - 1, chap_c.y));
    CHECK(!mw.wants_splitter_cursor(chap_hit.right, chap_c.y));

    // 2. Default-width double-click is a zero-write no-op.
    REQUIRE(mw.left_panel_width_dip() == kDefaultLeftPanelWidthDip);
    REQUIRE(mw.chapters_panel_width_dip() == kDefaultChaptersPanelWidthDip);
    manifest_writes = 0;
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDBLCLK, MK_LBUTTON,
                   pack_client_lparam(left_c.x, left_c.y));
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDBLCLK, MK_LBUTTON,
                   pack_client_lparam(chap_c.x, chap_c.y));
    CHECK_EQ(manifest_writes, 0);
    CHECK_EQ(mw.left_panel_width_dip(), kDefaultLeftPanelWidthDip);
    CHECK_EQ(mw.chapters_panel_width_dip(), kDefaultChaptersPanelWidthDip);

    // 3. ClassicInfoTip dismissal on splitter hover & drag start.
    mw.info_tip().show_now(mw.hwnd(), 0, RECT{0, 0, 10, 10}, L"Tip", scale);
    REQUIRE(mw.info_tip().is_shown());
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, 0, pack_client_lparam(left_c.x, left_c.y));
    CHECK(!mw.info_tip().is_shown());

    mw.info_tip().show_now(mw.hwnd(), 0, RECT{0, 0, 10, 10}, L"Tip", scale);
    REQUIRE(mw.info_tip().is_shown());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
                   pack_client_lparam(left_c.x, left_c.y));
    CHECK(!mw.info_tip().is_shown());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(left_c.x, left_c.y));
    CHECK(!mw.is_dragging_splitter());

    // 4. Drag both splitters to custom non-default widths.
    const int drag_dx = dip_to_px(40.0f, scale);
    const RECT lh_drag = mw.left_splitter_hit_rect_px();
    REQUIRE(!rect_empty(lh_drag));
    const POINT lh_pt = rect_center(lh_drag);
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(lh_pt.x, lh_pt.y));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                   pack_client_lparam(lh_pt.x + drag_dx, lh_pt.y));
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(lh_pt.x + drag_dx, lh_pt.y));

    const RECT ch_drag = mw.chapters_splitter_hit_rect_px();
    REQUIRE(!rect_empty(ch_drag));
    const POINT ch_pt = rect_center(ch_drag);
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(ch_pt.x, ch_pt.y));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                   pack_client_lparam(ch_pt.x - drag_dx, ch_pt.y));
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(ch_pt.x - drag_dx, ch_pt.y));

    const int custom_left_w = mw.left_panel_width_dip();
    const int custom_chap_w = mw.chapters_panel_width_dip();
    CHECK(custom_left_w != kDefaultLeftPanelWidthDip);
    CHECK(custom_chap_w != kDefaultChaptersPanelWidthDip);

    const RECT old_left_hit = mw.left_splitter_hit_rect_px();
    const RECT old_chap_hit = mw.chapters_splitter_hit_rect_px();
    REQUIRE(!rect_empty(old_left_hit));
    REQUIRE(!rect_empty(old_chap_hit));
    const POINT old_left_pt = rect_center(old_left_hit);
    const POINT old_chap_pt = rect_center(old_chap_hit);

    // 5. Inline rename commits cleanly on splitter WM_LBUTTONDOWN.
    mw.begin_inline_rename(md_id);
    REQUIRE(mw.rename_edit_hwnd() != nullptr);
    REQUIRE(::SetWindowTextW(mw.rename_edit_hwnd(), L"SplitterRenamed.md") != FALSE);
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
                   pack_client_lparam(old_left_pt.x, old_left_pt.y));
    CHECK(mw.rename_edit_hwnd() == nullptr);
    const NoteRecord* renamed = coord.store().find(md_id);
    REQUIRE(renamed != nullptr);
    CHECK_EQ(renamed->title, std::string("SplitterRenamed.md"));
    CHECK(mw.is_dragging_splitter());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0,
                   pack_client_lparam(old_left_pt.x, old_left_pt.y));
    CHECK(!mw.is_dragging_splitter());
    CHECK_EQ(mw.left_panel_width_dip(), custom_left_w);

    // 6. Switching to an Opened .txt note hides Chapters splitter; WM_LBUTTONDBLCLK is a no-op.
    mw.select_note(txt_id);
    CHECK(rect_empty(mw.chapters_splitter_hit_rect_px()));
    CHECK(!mw.wants_splitter_cursor(old_chap_pt.x, old_chap_pt.y));

    manifest_writes = 0;
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDBLCLK, MK_LBUTTON,
                   pack_client_lparam(old_chap_pt.x, old_chap_pt.y));
    CHECK_EQ(mw.chapters_panel_width_dip(), custom_chap_w);
    CHECK_EQ(manifest_writes, 0);

    mw.set_left_panel_collapsed(true);
    manifest_writes = 0;
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDBLCLK, MK_LBUTTON,
                   pack_client_lparam(old_left_pt.x, old_left_pt.y));
    CHECK_EQ(mw.left_panel_width_dip(), custom_left_w);
    CHECK_EQ(manifest_writes, 0);

    // Restore Left panel, re-select Markdown note, and verify tray layer mode preserves both widths.
    mw.set_left_panel_collapsed(false);
    mw.select_note(md_id);
    mw.apply_tray_layer_mode(LayerMode::DesktopPinned);
    CHECK(!recorded_show_cmds.empty());
    CHECK_EQ(mw.layer_mode(), LayerMode::DesktopPinned);
    CHECK_EQ(mw.left_panel_width_dip(), custom_left_w);
    CHECK_EQ(mw.chapters_panel_width_dip(), custom_chap_w);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    const auto ini = make_session_io(tmp.path()).read_bytes("session.ini");
    REQUIRE(ini.has_value());
    CHECK(ini->find("main.left_panel_width=" + std::to_string(custom_left_w) + "\n") !=
          std::string::npos);
    CHECK(ini->find("main.chapters_panel_width=" + std::to_string(custom_chap_w) + "\n") !=
          std::string::npos);
    CHECK(ini->find("main.layer=desktop_pinned\n") != std::string::npos);
}

TEST(Md1_SplitterInteraction,
     MainAndPopOutOscillatingDragSoak_ZeroDriftAndMinMiddleInvariant) {
    ScopedTempDir tmp(L"Md1SplitSoak");
    REQUIRE(tmp.valid());

    int manifest_writes = 0;
    AppCoordinator coord(make_counting_services(tmp.path(), manifest_writes));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    const NoteId md_id = coord.active_note_id();
    REQUIRE(md_id != kInvalidNoteId);
    (void)coord.edit_note_body(md_id, "# H1\r\n## H2\r\n");

    std::mt19937 rng(7331u);
    std::uniform_int_distribution<int> offset_dist(-1200, 1200);
    std::uniform_int_distribution<int> jitter_dist(0, 1);

    // 1. MainWindow soak across standard and tight sizes for both Left and Chapters splitters.
    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
    REQUIRE(mw.hwnd() != nullptr);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);
    const float mw_scale = get_window_dpi_scale(mw.hwnd());

    const std::array<SizeDip, 2> kMainSizes = {{
        SizeDip{960.0f, 640.0f},
        SizeDip{760.0f, 640.0f},
    }};
    for (const SizeDip sz : kMainSizes) {
        ::SetWindowPos(mw.hwnd(), nullptr, 0, 0, dip_to_px(sz.width, mw_scale),
                       dip_to_px(sz.height, mw_scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        for (const bool drag_left : {true, false}) {
            const int start_w =
                drag_left ? mw.left_panel_width_dip() : mw.chapters_panel_width_dip();
            const RECT hit =
                drag_left ? mw.left_splitter_hit_rect_px() : mw.chapters_splitter_hit_rect_px();
            REQUIRE(!rect_empty(hit));
            const POINT start_pt = rect_center(hit);

            ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
                           pack_client_lparam(start_pt.x, start_pt.y));
            REQUIRE(mw.is_dragging_splitter());

            for (int tick = 1; tick <= 150; ++tick) {
                int target_x = start_pt.x;
                if (tick % 15 == 0) {
                    target_x = start_pt.x;
                } else if (tick % 3 == 0) {
                    target_x = start_pt.x + ((jitter_dist(rng) == 0) ? -1 : 1);
                } else {
                    target_x = start_pt.x + offset_dist(rng);
                }

                ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                               pack_client_lparam(target_x, start_pt.y));

                const int cur_left = mw.left_panel_width_dip();
                const int cur_chap = mw.chapters_panel_width_dip();
                CHECK(cur_left >= kMinLeftPanelWidthDip && cur_left <= kMaxLeftPanelWidthDip);
                CHECK(cur_chap >= kMinChaptersPanelWidthDip &&
                      cur_chap <= kMaxChaptersPanelWidthDip);

                const MainWindowLayout layout = compute_win98_main_layout(
                    client_size_dip(mw.hwnd(), mw_scale), NoteFormat::Markdown,
                    ChaptersVisibility::Expanded, false, false, static_cast<float>(cur_left),
                    static_cast<float>(cur_chap));
                CHECK(layout.middle_panel.width >= 280.0f);

                if (tick % 15 == 0) {
                    const int cur_w = drag_left ? cur_left : cur_chap;
                    CHECK_EQ(cur_w, start_w);
                }
            }

            ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0,
                           pack_client_lparam(start_pt.x, start_pt.y));
            CHECK(!mw.is_dragging_splitter());
            CHECK(::GetCapture() == nullptr);
            const int end_w =
                drag_left ? mw.left_panel_width_dip() : mw.chapters_panel_width_dip();
            CHECK_EQ(end_w, start_w);
            CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);
        }
    }

    // 2. PopOutWindow soak across standard and tight sizes.
    PopOutWindowState init_state{};
    init_state.note_id = md_id;
    init_state.bounds = WindowBounds{120, 120, 760, 480};
    init_state.chapters_collapsed = false;
    init_state.chapters_panel_width_dip = kDefaultChaptersPanelWidthDip;

    PopOutWindow* pop =
        coord.open_or_focus_popout(md_id, &init_state, /*show_window=*/false);
    REQUIRE(pop != nullptr);
    REQUIRE(pop->hwnd() != nullptr);
    CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);
    const float pop_scale = get_window_dpi_scale(pop->hwnd());

    const std::array<SizeDip, 2> kPopSizes = {{
        SizeDip{760.0f, 480.0f},
        SizeDip{520.0f, 480.0f},
    }};
    for (const SizeDip sz : kPopSizes) {
        ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, dip_to_px(sz.width, pop_scale),
                       dip_to_px(sz.height, pop_scale),
                       SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        REQUIRE(pop->shows_chapters_panel());
        const int start_w = pop->chapters_panel_width_dip();
        const RECT hit = pop->chapters_splitter_hit_rect_px();
        REQUIRE(!rect_empty(hit));
        const POINT start_pt = rect_center(hit);

        ::SendMessageW(pop->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
                       pack_client_lparam(start_pt.x, start_pt.y));
        REQUIRE(pop->is_dragging_splitter());

        for (int tick = 1; tick <= 150; ++tick) {
            int target_x = start_pt.x;
            if (tick % 15 == 0) {
                target_x = start_pt.x;
            } else if (tick % 3 == 0) {
                target_x = start_pt.x + ((jitter_dist(rng) == 0) ? -1 : 1);
            } else {
                target_x = start_pt.x + offset_dist(rng);
            }

            ::SendMessageW(pop->hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                           pack_client_lparam(target_x, start_pt.y));

            const int cur_chap = pop->chapters_panel_width_dip();
            CHECK(cur_chap >= kMinChaptersPanelWidthDip && cur_chap <= kMaxChaptersPanelWidthDip);

            const PopOutWindowLayout layout = compute_win98_popout_layout(
                client_size_dip(pop->hwnd(), pop_scale), NoteFormat::Markdown,
                ChaptersVisibility::Expanded, false, static_cast<float>(cur_chap));
            CHECK(layout.middle_panel.width >= 280.0f);

            if (tick % 15 == 0) {
                CHECK_EQ(cur_chap, start_w);
            }
        }

        ::SendMessageW(pop->hwnd(), WM_LBUTTONUP, 0,
                       pack_client_lparam(start_pt.x, start_pt.y));
        CHECK(!pop->is_dragging_splitter());
        CHECK(::GetCapture() == nullptr);
        CHECK_EQ(pop->chapters_panel_width_dip(), start_w);
        CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);
    }
}

TEST(Md1_SplitterInteraction, MainWindowMidDragPanelHide_CancelsAndRevertsWidth) {
    // Isolated bug probe for MainWindow::recompute_layout mid-drag disappearance.
    ScopedTempDir tmp(L"Md1MainMidDragHide");
    REQUIRE(tmp.valid());

    int manifest_writes = 0;
    AppCoordinator coord(make_counting_services(tmp.path(), manifest_writes));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    const NoteId md_id = coord.active_note_id();
    REQUIRE(md_id != kInvalidNoteId);
    (void)coord.edit_note_body(md_id, "# H1\r\n");

    REQUIRE(make_session_io(tmp.path()).write_atomic("Plain.txt", "Plain text body\r\n"));
    const auto opened_txt = coord.open_file_from_wide_path(tmp.path() + L"\\Plain.txt");
    REQUIRE(opened_txt.status == pin_notes::ui::OpenFileStatus::Ok);
    const NoteId txt_id = opened_txt.note_id;
    REQUIRE(txt_id != kInvalidNoteId);

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
    REQUIRE(mw.hwnd() != nullptr);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    mw.select_note(md_id);
    const float scale = get_window_dpi_scale(mw.hwnd());
    ::SetWindowPos(mw.hwnd(), nullptr, 0, 0, dip_to_px(1080.0f, scale),
                   dip_to_px(640.0f, scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    REQUIRE(coord.save_session_manifest().ok);
    REQUIRE(mw.left_panel_width_dip() == kDefaultLeftPanelWidthDip);
    REQUIRE(mw.chapters_panel_width_dip() == kDefaultChaptersPanelWidthDip);

    const int drag_70_px = dip_to_px(70.0f, scale);
    const int stale_120_px = dip_to_px(120.0f, scale);

    // Case A: Ctrl+\ hides Chapters panel mid-drag.
    {
        const RECT hit = mw.chapters_splitter_hit_rect_px();
        REQUIRE(!rect_empty(hit));
        const POINT c = rect_center(hit);
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(c.x, c.y));
        REQUIRE(mw.is_dragging_splitter());
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(c.x - drag_70_px, c.y));
        REQUIRE(mw.chapters_panel_width_dip() > kDefaultChaptersPanelWidthDip);
        CHECK(mw.handle_shortcut(VK_OEM_5, true, false));
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(c.x - stale_120_px, c.y));
        ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0,
                       pack_client_lparam(c.x - stale_120_px, c.y));
        CHECK(mw.handle_shortcut(VK_OEM_5, true, false));
        CHECK(!mw.is_dragging_splitter());
        CHECK(::GetCapture() != mw.hwnd());
        CHECK_EQ(mw.chapters_panel_width_dip(), kDefaultChaptersPanelWidthDip);
    }

    // Case B: Switching .md -> .txt hides Chapters panel mid-drag.
    {
        const RECT hit = mw.chapters_splitter_hit_rect_px();
        REQUIRE(!rect_empty(hit));
        const POINT c = rect_center(hit);
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(c.x, c.y));
        REQUIRE(mw.is_dragging_splitter());
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(c.x - drag_70_px, c.y));
        REQUIRE(mw.chapters_panel_width_dip() > kDefaultChaptersPanelWidthDip);
        mw.select_note(txt_id);
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(c.x - stale_120_px, c.y));
        ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0,
                       pack_client_lparam(c.x - stale_120_px, c.y));
        mw.select_note(md_id);
        CHECK(!mw.is_dragging_splitter());
        CHECK(::GetCapture() != mw.hwnd());
        CHECK_EQ(mw.chapters_panel_width_dip(), kDefaultChaptersPanelWidthDip);
    }

    // Case C: WM_SIZE shrink auto-hides Left panel mid-drag.
    {
        const RECT hit = mw.left_splitter_hit_rect_px();
        REQUIRE(!rect_empty(hit));
        const POINT c = rect_center(hit);
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(c.x, c.y));
        REQUIRE(mw.is_dragging_splitter());
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(c.x + drag_70_px, c.y));
        REQUIRE(mw.left_panel_width_dip() > kDefaultLeftPanelWidthDip);
        ::SetWindowPos(mw.hwnd(), nullptr, 0, 0, dip_to_px(480.0f, scale),
                       dip_to_px(640.0f, scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        ::SetWindowPos(mw.hwnd(), nullptr, 0, 0, dip_to_px(1080.0f, scale),
                       dip_to_px(640.0f, scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        CHECK(!mw.is_dragging_splitter());
        CHECK(::GetCapture() != mw.hwnd());
        CHECK_EQ(mw.left_panel_width_dip(), kDefaultLeftPanelWidthDip);
    }

    REQUIRE(coord.save_session_manifest().ok);
    const auto ini = make_session_io(tmp.path()).read_bytes("session.ini");
    REQUIRE(ini.has_value());
    CHECK(ini->find("main.left_panel_width=240\n") != std::string::npos);
    CHECK(ini->find("main.chapters_panel_width=220\n") != std::string::npos);
}

TEST(Md1_SplitterInteraction, PopOutWindowMidDragChaptersHide_CancelsAndRevertsWidth) {
    // Isolated bug probe for PopOutWindow::recompute_layout mid-drag disappearance.
    ScopedTempDir tmp(L"Md1PopOutMidDragHide");
    REQUIRE(tmp.valid());

    int manifest_writes = 0;
    AppCoordinator coord(make_counting_services(tmp.path(), manifest_writes));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    const NoteId md_id = coord.active_note_id();
    REQUIRE(md_id != kInvalidNoteId);
    (void)coord.edit_note_body(md_id, "# S1\r\n");
    (void)coord.flush_pending_temp_saves();

    PopOutWindowState init_state{};
    init_state.note_id = md_id;
    init_state.bounds = WindowBounds{120, 120, 820, 480};
    init_state.chapters_collapsed = false;
    init_state.chapters_panel_width_dip = kDefaultChaptersPanelWidthDip;

    PopOutWindow* pop =
        coord.open_or_focus_popout(md_id, &init_state, /*show_window=*/false);
    REQUIRE(pop != nullptr);
    REQUIRE(pop->hwnd() != nullptr);
    CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);

    const float scale = get_window_dpi_scale(pop->hwnd());
    ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, dip_to_px(820.0f, scale),
                   dip_to_px(480.0f, scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    REQUIRE(pop->chapters_panel_width_dip() == kDefaultChaptersPanelWidthDip);

    const int drag_70_px = dip_to_px(70.0f, scale);
    const int stale_120_px = dip_to_px(120.0f, scale);

    // Case A: Ctrl+\ hides Chapters panel mid-drag.
    {
        const RECT hit = pop->chapters_splitter_hit_rect_px();
        REQUIRE(!rect_empty(hit));
        const POINT c = rect_center(hit);
        ::SendMessageW(pop->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(c.x, c.y));
        REQUIRE(pop->is_dragging_splitter());
        ::SendMessageW(pop->hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(c.x - drag_70_px, c.y));
        REQUIRE(pop->chapters_panel_width_dip() > kDefaultChaptersPanelWidthDip);
        CHECK(pop->handle_shortcut(VK_OEM_5, true, false));
        ::SendMessageW(pop->hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(c.x - stale_120_px, c.y));
        ::SendMessageW(pop->hwnd(), WM_LBUTTONUP, 0,
                       pack_client_lparam(c.x - stale_120_px, c.y));
        CHECK(pop->handle_shortcut(VK_OEM_5, true, false));
        CHECK(!pop->is_dragging_splitter());
        CHECK(::GetCapture() != pop->hwnd());
        CHECK_EQ(pop->chapters_panel_width_dip(), kDefaultChaptersPanelWidthDip);
    }

    // Case B: WM_SIZE shrink hides Chapters panel mid-drag.
    {
        const RECT hit = pop->chapters_splitter_hit_rect_px();
        REQUIRE(!rect_empty(hit));
        const POINT c = rect_center(hit);
        ::SendMessageW(pop->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(c.x, c.y));
        REQUIRE(pop->is_dragging_splitter());
        ::SendMessageW(pop->hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(c.x - drag_70_px, c.y));
        REQUIRE(pop->chapters_panel_width_dip() > kDefaultChaptersPanelWidthDip);
        ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, dip_to_px(300.0f, scale),
                       dip_to_px(480.0f, scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, dip_to_px(820.0f, scale),
                       dip_to_px(480.0f, scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        CHECK(!pop->is_dragging_splitter());
        CHECK(::GetCapture() != pop->hwnd());
        CHECK_EQ(pop->chapters_panel_width_dip(), kDefaultChaptersPanelWidthDip);
    }

    REQUIRE(coord.save_session_manifest().ok);
    const auto ini = make_session_io(tmp.path()).read_bytes("session.ini");
    REQUIRE(ini.has_value());
    CHECK(ini->find("popout." + std::to_string(md_id) + ".chapters_panel_width=220\n") !=
          std::string::npos);
}

TEST(Md1_SplitterInteraction,
     PopOutWindowHiddenAndDefaultDblClkNoOp_InfoTipDismissAndHitBounds) {
    ScopedTempDir tmp(L"Md1PopOutHiddenNoOp");
    REQUIRE(tmp.valid());

    int manifest_writes = 0;
    AppCoordinator coord(make_counting_services(tmp.path(), manifest_writes));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    const NoteId md_id = coord.active_note_id();
    REQUIRE(md_id != kInvalidNoteId);
    (void)coord.edit_note_body(md_id, "# S1\r\nBody\r\n");
    (void)coord.flush_pending_temp_saves();

    REQUIRE(make_session_io(tmp.path()).write_atomic("PopPlain.txt", "Plain text\r\n"));
    const auto opened_txt = coord.open_file_from_wide_path(tmp.path() + L"\\PopPlain.txt");
    REQUIRE(opened_txt.status == pin_notes::ui::OpenFileStatus::Ok);
    const NoteId txt_id = opened_txt.note_id;
    REQUIRE(txt_id != kInvalidNoteId);

    PopOutWindowState md_state{};
    md_state.note_id = md_id;
    md_state.bounds = WindowBounds{120, 120, 820, 480};
    md_state.chapters_collapsed = false;
    md_state.chapters_panel_width_dip = kDefaultChaptersPanelWidthDip;

    PopOutWindow* md_pop =
        coord.open_or_focus_popout(md_id, &md_state, /*show_window=*/false);
    REQUIRE(md_pop != nullptr);
    REQUIRE(md_pop->hwnd() != nullptr);
    CHECK(::IsWindowVisible(md_pop->hwnd()) == FALSE);

    const float scale = get_window_dpi_scale(md_pop->hwnd());
    ::SetWindowPos(md_pop->hwnd(), nullptr, 0, 0, dip_to_px(820.0f, scale),
                   dip_to_px(480.0f, scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    // 1. Half-open [left, right) hit bounds on PopOut Chapters splitter.
    const RECT hit = md_pop->chapters_splitter_hit_rect_px();
    REQUIRE(!rect_empty(hit));
    const POINT c = rect_center(hit);
    CHECK(!md_pop->wants_splitter_cursor(hit.left - 1, c.y));
    CHECK(md_pop->wants_splitter_cursor(hit.left, c.y));
    CHECK(md_pop->wants_splitter_cursor(hit.right - 1, c.y));
    CHECK(!md_pop->wants_splitter_cursor(hit.right, c.y));

    // 2. Default-width WM_LBUTTONDBLCLK is a zero-write no-op.
    manifest_writes = 0;
    ::SendMessageW(md_pop->hwnd(), WM_LBUTTONDBLCLK, MK_LBUTTON, pack_client_lparam(c.x, c.y));
    CHECK_EQ(manifest_writes, 0);
    CHECK_EQ(md_pop->chapters_panel_width_dip(), kDefaultChaptersPanelWidthDip);

    // 3. ClassicInfoTip dismissal on splitter hover & drag start.
    md_pop->info_tip().show_now(md_pop->hwnd(), 0, RECT{0, 0, 10, 10}, L"Tip", scale);
    REQUIRE(md_pop->info_tip().is_shown());
    ::SendMessageW(md_pop->hwnd(), WM_MOUSEMOVE, 0, pack_client_lparam(c.x, c.y));
    CHECK(!md_pop->info_tip().is_shown());

    md_pop->info_tip().show_now(md_pop->hwnd(), 0, RECT{0, 0, 10, 10}, L"Tip", scale);
    REQUIRE(md_pop->info_tip().is_shown());
    ::SendMessageW(md_pop->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(c.x, c.y));
    CHECK(!md_pop->info_tip().is_shown());
    ::SendMessageW(md_pop->hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                   pack_client_lparam(c.x - dip_to_px(50.0f, scale), c.y));
    ::SendMessageW(md_pop->hwnd(), WM_LBUTTONUP, 0,
                   pack_client_lparam(c.x - dip_to_px(50.0f, scale), c.y));
    const int custom_w = md_pop->chapters_panel_width_dip();
    REQUIRE(custom_w > kDefaultChaptersPanelWidthDip);

    // 4. Collapsed Chapters splitter double-click is a zero-write no-op.
    const RECT old_hit = md_pop->chapters_splitter_hit_rect_px();
    REQUIRE(!rect_empty(old_hit));
    const POINT old_c = rect_center(old_hit);
    CHECK(md_pop->handle_shortcut(VK_OEM_5, true, false));
    CHECK(!md_pop->shows_chapters_panel());
    CHECK(rect_empty(md_pop->chapters_splitter_hit_rect_px()));
    CHECK(!md_pop->wants_splitter_cursor(old_c.x, old_c.y));
    manifest_writes = 0;
    ::SendMessageW(md_pop->hwnd(), WM_LBUTTONDBLCLK, MK_LBUTTON,
                   pack_client_lparam(old_c.x, old_c.y));
    CHECK_EQ(md_pop->chapters_panel_width_dip(), custom_w);
    CHECK_EQ(manifest_writes, 0);

    // 5. Opened .txt PopOutWindow hides Chapters splitter and ignores double-click at stale coords.
    PopOutWindowState txt_state{};
    txt_state.note_id = txt_id;
    txt_state.bounds = WindowBounds{140, 140, 820, 480};
    txt_state.chapters_collapsed = false;
    txt_state.chapters_panel_width_dip = 295;

    PopOutWindow* txt_pop =
        coord.open_or_focus_popout(txt_id, &txt_state, /*show_window=*/false);
    REQUIRE(txt_pop != nullptr);
    REQUIRE(txt_pop->hwnd() != nullptr);
    CHECK(::IsWindowVisible(txt_pop->hwnd()) == FALSE);
    ::SetWindowPos(txt_pop->hwnd(), nullptr, 0, 0, dip_to_px(820.0f, scale),
                   dip_to_px(480.0f, scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(!txt_pop->shows_chapters_panel());
    CHECK(rect_empty(txt_pop->chapters_splitter_hit_rect_px()));
    CHECK(!txt_pop->wants_splitter_cursor(old_c.x, old_c.y));
    manifest_writes = 0;
    ::SendMessageW(txt_pop->hwnd(), WM_LBUTTONDBLCLK, MK_LBUTTON,
                   pack_client_lparam(old_c.x, old_c.y));
    CHECK_EQ(txt_pop->chapters_panel_width_dip(), 295);
    CHECK_EQ(manifest_writes, 0);
}

TEST(Md1_SplitterInteraction, MidDragDpiChanged_CancelsSplitterDragAndRevertsWidth) {
    ScopedTempDir tmp(L"Md1MidDragDpi");
    REQUIRE(tmp.valid());

    int manifest_writes = 0;
    AppCoordinator coord(make_counting_services(tmp.path(), manifest_writes));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    const NoteId md_id = coord.active_note_id();
    REQUIRE(md_id != kInvalidNoteId);
    (void)coord.edit_note_body(md_id, "# H1\r\nBody\r\n");

    // 1. MainWindow mid-drag WM_DPICHANGED cancels Left drag and reverts width cleanly.
    {
        MainWindow mw(coord);
        REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
        REQUIRE(mw.hwnd() != nullptr);
        CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

        const float scale = get_window_dpi_scale(mw.hwnd());
        ::SetWindowPos(mw.hwnd(), nullptr, 0, 0, dip_to_px(1080.0f, scale),
                       dip_to_px(640.0f, scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

        const RECT left_hit = mw.left_splitter_hit_rect_px();
        REQUIRE(!rect_empty(left_hit));
        const POINT c = rect_center(left_hit);
        const int drag_60 = dip_to_px(60.0f, scale);

        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(c.x, c.y));
        REQUIRE(mw.is_dragging_splitter());
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(c.x + drag_60, c.y));
        REQUIRE(mw.left_panel_width_dip() > kDefaultLeftPanelWidthDip);

        RECT suggested{100, 100, 100 + dip_to_px(1080.0f, 1.5f), 100 + dip_to_px(640.0f, 1.5f)};
        ::SendMessageW(mw.hwnd(), WM_DPICHANGED, MAKEWPARAM(144, 144),
                       reinterpret_cast<LPARAM>(&suggested));

        // Follow-up stale mouse moves in new-DPI coordinates must NOT jump width.
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(c.x + drag_60 * 3, c.y));
        ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(c.x + drag_60 * 3, c.y));

        CHECK(!mw.is_dragging_splitter());
        CHECK(::GetCapture() != mw.hwnd());
        CHECK_EQ(mw.left_panel_width_dip(), kDefaultLeftPanelWidthDip);
        CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);
    }

    // 2. PopOutWindow mid-drag WM_DPICHANGED cancels Chapters drag and reverts width cleanly.
    {
        PopOutWindowState st{};
        st.note_id = md_id;
        st.bounds = WindowBounds{120, 120, 820, 480};
        st.chapters_collapsed = false;
        st.chapters_panel_width_dip = kDefaultChaptersPanelWidthDip;

        PopOutWindow* pop = coord.open_or_focus_popout(md_id, &st, /*show_window=*/false);
        REQUIRE(pop != nullptr);
        REQUIRE(pop->hwnd() != nullptr);
        CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);

        const float scale = get_window_dpi_scale(pop->hwnd());
        ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, dip_to_px(820.0f, scale),
                       dip_to_px(480.0f, scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

        const RECT chap_hit = pop->chapters_splitter_hit_rect_px();
        REQUIRE(!rect_empty(chap_hit));
        const POINT c = rect_center(chap_hit);
        const int drag_60 = dip_to_px(60.0f, scale);

        ::SendMessageW(pop->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(c.x, c.y));
        REQUIRE(pop->is_dragging_splitter());
        ::SendMessageW(pop->hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(c.x - drag_60, c.y));
        REQUIRE(pop->chapters_panel_width_dip() > kDefaultChaptersPanelWidthDip);

        RECT suggested{120, 120, 120 + dip_to_px(820.0f, 1.5f), 120 + dip_to_px(480.0f, 1.5f)};
        ::SendMessageW(pop->hwnd(), WM_DPICHANGED, MAKEWPARAM(144, 144),
                       reinterpret_cast<LPARAM>(&suggested));

        ::SendMessageW(pop->hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(c.x - drag_60 * 3, c.y));
        ::SendMessageW(pop->hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(c.x - drag_60 * 3, c.y));

        CHECK(!pop->is_dragging_splitter());
        CHECK(::GetCapture() != pop->hwnd());
        CHECK_EQ(pop->chapters_panel_width_dip(), kDefaultChaptersPanelWidthDip);
        CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);
    }
}

TEST(Md1_SplitterInteraction,
     MidDragPreviewWidth_NeverPersistsAcrossCaptureSaveQuitOrDestroy) {
    ScopedTempDir tmp(L"Md1MidDragNoPersist");
    REQUIRE(tmp.valid());

    int manifest_writes = 0;
    AppCoordinator coord(make_counting_services(tmp.path(), manifest_writes));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    const NoteId md_id = coord.active_note_id();
    REQUIRE(md_id != kInvalidNoteId);
    (void)coord.edit_note_body(md_id, "# H1\r\nBody\r\n");
    (void)coord.flush_pending_temp_saves();

    // 1. PopOutWindow mid-drag capture/save/destroy never persists preview width.
    PopOutWindowState pop_init{};
    pop_init.note_id = md_id;
    pop_init.bounds = WindowBounds{120, 120, 820, 480};
    pop_init.chapters_collapsed = false;
    pop_init.chapters_panel_width_dip = kDefaultChaptersPanelWidthDip;

    PopOutWindow* pop = coord.open_or_focus_popout(md_id, &pop_init, /*show_window=*/false);
    REQUIRE(pop != nullptr);
    REQUIRE(pop->hwnd() != nullptr);
    CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);

    const float pop_scale = get_window_dpi_scale(pop->hwnd());
    ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, dip_to_px(820.0f, pop_scale),
                   dip_to_px(480.0f, pop_scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    const RECT pop_hit = pop->chapters_splitter_hit_rect_px();
    REQUIRE(!rect_empty(pop_hit));
    const POINT pop_c = rect_center(pop_hit);
    ::SendMessageW(pop->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(pop_c.x, pop_c.y));
    REQUIRE(pop->is_dragging_splitter());
    ::SendMessageW(pop->hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                   pack_client_lparam(pop_c.x - dip_to_px(70.0f, pop_scale), pop_c.y));
    REQUIRE(pop->chapters_panel_width_dip() > kDefaultChaptersPanelWidthDip);

    CHECK_EQ(pop->capture_window_state().chapters_panel_width_dip, kDefaultChaptersPanelWidthDip);
    REQUIRE(coord.save_session_manifest().ok);
    {
        const auto ini = make_session_io(tmp.path()).read_bytes("session.ini");
        REQUIRE(ini.has_value());
        CHECK(ini->find("popout." + std::to_string(md_id) + ".chapters_panel_width=220\n") !=
              std::string::npos);
    }

    pop->destroy();
    CHECK(!pop->is_dragging_splitter());
    CHECK(::GetCapture() == nullptr);
    CHECK_EQ(pop->chapters_panel_width_dip(), kDefaultChaptersPanelWidthDip);

    // 2. MainWindow mid-drag capture/save/request_quit never persists preview width.
    {
        MainWindow mw(coord);
        REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
        REQUIRE(mw.hwnd() != nullptr);
        CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

        const float mw_scale = get_window_dpi_scale(mw.hwnd());
        ::SetWindowPos(mw.hwnd(), nullptr, 0, 0, dip_to_px(1080.0f, mw_scale),
                       dip_to_px(640.0f, mw_scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

        const RECT left_hit = mw.left_splitter_hit_rect_px();
        REQUIRE(!rect_empty(left_hit));
        const POINT left_c = rect_center(left_hit);
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
                       pack_client_lparam(left_c.x, left_c.y));
        REQUIRE(mw.is_dragging_splitter());
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(left_c.x + dip_to_px(70.0f, mw_scale), left_c.y));
        REQUIRE(mw.left_panel_width_dip() > kDefaultLeftPanelWidthDip);

        CHECK_EQ(mw.capture_window_state().left_panel_width_dip, kDefaultLeftPanelWidthDip);
        REQUIRE(coord.save_session_manifest().ok);
        {
            const auto ini = make_session_io(tmp.path()).read_bytes("session.ini");
            REQUIRE(ini.has_value());
            CHECK(ini->find("main.left_panel_width=240\n") != std::string::npos);
        }

        CHECK(mw.request_quit());
        CHECK(!mw.is_dragging_splitter());
        CHECK(::GetCapture() == nullptr);
        CHECK_EQ(mw.left_panel_width_dip(), kDefaultLeftPanelWidthDip);

        const auto ini_quit = make_session_io(tmp.path()).read_bytes("session.ini");
        REQUIRE(ini_quit.has_value());
        CHECK(ini_quit->find("main.left_panel_width=240\n") != std::string::npos);
    }

    // Drain WM_QUIT posted by request_quit() so subsequent platform tests run cleanly.
    MSG msg{};
    while (::PeekMessageW(&msg, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE) != FALSE) {
    }
}

TEST(Md1_SplitterInteraction, MainWindowLeftDrag_ReversibleAcrossChaptersAutoExpandRatchet) {
    ScopedTempDir tmp(L"Md1LeftRatchet");
    REQUIRE(tmp.valid());

    int manifest_writes = 0;
    AppCoordinator coord(make_counting_services(tmp.path(), manifest_writes));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    const NoteId md_id = coord.active_note_id();
    REQUIRE(md_id != kInvalidNoteId);
    (void)coord.edit_note_body(md_id, "# H1\r\n## H2\r\n");

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
    REQUIRE(mw.hwnd() != nullptr);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    const float scale = get_window_dpi_scale(mw.hwnd());
    // At 658 DIP width (inner=650 DIP), left=240 + chapters=220 starts with Chapters auto-collapsed
    // (650 - 243 = 407 < 503), while left=140 allows Chapters to pop in (650 - 143 = 507 >= 503).
    ::SetWindowPos(mw.hwnd(), nullptr, 0, 0, dip_to_px(658.0f, scale),
                   dip_to_px(520.0f, scale), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    REQUIRE(mw.left_panel_width_dip() == kDefaultLeftPanelWidthDip);
    REQUIRE(mw.chapters_panel_width_dip() == kDefaultChaptersPanelWidthDip);
    REQUIRE(rect_empty(mw.chapters_splitter_hit_rect_px()));

    const RECT left_hit = mw.left_splitter_hit_rect_px();
    REQUIRE(!rect_empty(left_hit));
    const POINT start_pt = rect_center(left_hit);

    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
                   pack_client_lparam(start_pt.x, start_pt.y));
    REQUIRE(mw.is_dragging_splitter());

    // Drag Left narrower to 140 DIP so Chapters auto-expands mid-drag.
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                   pack_client_lparam(start_pt.x - dip_to_px(110.0f, scale), start_pt.y));
    CHECK_EQ(mw.left_panel_width_dip(), kMinLeftPanelWidthDip);
    CHECK(!rect_empty(mw.chapters_splitter_hit_rect_px()));

    // Dragging straight back to start_pt.x must return cleanly to 240 DIP (no 144-DIP ratchet).
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                   pack_client_lparam(start_pt.x, start_pt.y));
    CHECK_EQ(mw.left_panel_width_dip(), kDefaultLeftPanelWidthDip);

    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(start_pt.x, start_pt.y));
    CHECK(!mw.is_dragging_splitter());
    CHECK(::GetCapture() == nullptr);
    CHECK_EQ(mw.left_panel_width_dip(), kDefaultLeftPanelWidthDip);
}

TEST(Md1_SplitterInteraction, SplitterHitRect_DisjointFromScrollbarAndPanelContentAcrossDpis) {
    const std::array<float, 7> kScales = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.5f, 3.0f};
    const SizeDip main_dip{1080.0f, 640.0f};
    const SizeDip pop_dip{820.0f, 480.0f};

    for (const float scale : kScales) {
        const int main_w_px = dip_to_px(main_dip.width, scale);
        const MainWindowLayout ml = compute_win98_main_layout(
            main_dip, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false,
            static_cast<float>(kDefaultLeftPanelWidthDip),
            static_cast<float>(kDefaultChaptersPanelWidthDip));
        REQUIRE(ml.show_left_panel);
        REQUIRE(ml.show_chapters_panel);

        const RECT left_px = to_win_rect(ml.left_panel, scale);
        const RECT mid_px = to_win_rect(ml.middle_panel, scale);
        const RECT chap_px = to_win_rect(ml.chapters_panel, scale);

        const int left_min = (left_px.right - 2 > 0) ? static_cast<int>(left_px.right - 2) : 0;
        const int left_max =
            (mid_px.left + 2 < main_w_px) ? static_cast<int>(mid_px.left + 2) : main_w_px;
        const RECT left_hit =
            compute_splitter_hit_rect_px(ml.left_splitter, scale, left_min, left_max);
        CHECK(!rect_empty(left_hit));
        CHECK(left_hit.left >= left_px.right - 2);
        CHECK(left_hit.right <= mid_px.left + 2);

        const int chap_min = (mid_px.right - 2 > 0) ? static_cast<int>(mid_px.right - 2) : 0;
        const int chap_max =
            (chap_px.left + 2 < main_w_px) ? static_cast<int>(chap_px.left + 2) : main_w_px;
        const RECT chap_hit =
            compute_splitter_hit_rect_px(ml.chapters_splitter, scale, chap_min, chap_max);
        CHECK(!rect_empty(chap_hit));
        // NotePaneView inner content & scrollbar end at mid_px.right - 2.
        CHECK(chap_hit.left >= mid_px.right - 2);
        CHECK(chap_hit.right <= chap_px.left + 2);

        const int pop_w_px = dip_to_px(pop_dip.width, scale);
        const PopOutWindowLayout pl = compute_win98_popout_layout(
            pop_dip, NoteFormat::Markdown, ChaptersVisibility::Expanded, false,
            static_cast<float>(kDefaultChaptersPanelWidthDip));
        REQUIRE(pl.show_chapters_panel);

        const RECT pmid_px = to_win_rect(pl.middle_panel, scale);
        const RECT pchap_px = to_win_rect(pl.chapters_panel, scale);
        const int pchap_min = (pmid_px.right - 2 > 0) ? static_cast<int>(pmid_px.right - 2) : 0;
        const int pchap_max =
            (pchap_px.left + 2 < pop_w_px) ? static_cast<int>(pchap_px.left + 2) : pop_w_px;
        const RECT pchap_hit =
            compute_splitter_hit_rect_px(pl.chapters_splitter, scale, pchap_min, pchap_max);
        CHECK(!rect_empty(pchap_hit));
        CHECK(pchap_hit.left >= pmid_px.right - 2);
        CHECK(pchap_hit.right <= pchap_px.left + 2);

        // Shared fractional-DPI drag width helper: exact round-trip at delta=0 and strict clamping.
        const int start_x = dip_to_px(245.5f, scale);
        CHECK_EQ(compute_splitter_drag_width_dip(main_w_px, scale, false, start_x, start_x,
                                                 kDefaultLeftPanelWidthDip, +1.0f, 223.0f,
                                                 kMinLeftPanelWidthDip, kMaxLeftPanelWidthDip),
                 kDefaultLeftPanelWidthDip);
        CHECK_EQ(compute_splitter_drag_width_dip(main_w_px, scale, false, start_x, start_x - 5000,
                                                 kDefaultLeftPanelWidthDip, +1.0f, 223.0f,
                                                 kMinLeftPanelWidthDip, kMaxLeftPanelWidthDip),
                 kMinLeftPanelWidthDip);
        CHECK_EQ(compute_splitter_drag_width_dip(main_w_px, scale, false, start_x, start_x + 5000,
                                                 kDefaultLeftPanelWidthDip, +1.0f, 223.0f,
                                                 kMinLeftPanelWidthDip, kMaxLeftPanelWidthDip),
                 kMaxLeftPanelWidthDip);
    }
}
