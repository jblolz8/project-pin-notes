#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/TrayController.hpp"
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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pin_notes::core::ChaptersVisibility;
using pin_notes::core::LayerMode;
using pin_notes::core::LayoutMetrics;
using pin_notes::core::MainWindowLayout;
using pin_notes::core::NoteFormat;
using pin_notes::core::NoteId;
using pin_notes::core::PopOutWindowLayout;
using pin_notes::core::PopOutWindowState;
using pin_notes::core::SessionSnapshot;
using pin_notes::core::SizeDip;
using pin_notes::core::WindowBounds;
using pin_notes::core::kDefaultChaptersPanelWidthDip;
using pin_notes::core::kDefaultLeftPanelWidthDip;
using pin_notes::core::kMaxChaptersPanelWidthDip;
using pin_notes::core::kMaxLeftPanelWidthDip;
using pin_notes::core::kMinChaptersPanelWidthDip;
using pin_notes::core::kMinLeftPanelWidthDip;
using pin_notes::platform::TrayController;
using pin_notes::platform::TrayMenuAction;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueHMenu;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::platform::make_session_io;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::MainWindow;
using pin_notes::ui::MainWindowDialogHooks;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::compute_win98_main_layout;
using pin_notes::ui::compute_win98_popout_layout;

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

LPARAM pack_client_lparam(int x, int y) noexcept {
    return MAKELPARAM(static_cast<short>(x), static_cast<short>(y));
}

struct MenuItemInfoSnapshot {
    bool ok = false;
    UINT id = 0;
    UINT ftype = 0;
    UINT fstate = 0;
    HMENU submenu = nullptr;
    std::wstring text;
};

MenuItemInfoSnapshot inspect_menu_item(HMENU menu, UINT pos) {
    MenuItemInfoSnapshot snap{};
    wchar_t buf[128]{};
    MENUITEMINFOW mii{};
    mii.cbSize = sizeof(mii);
    mii.fMask = MIIM_ID | MIIM_FTYPE | MIIM_STATE | MIIM_SUBMENU | MIIM_STRING;
    mii.dwTypeData = buf;
    mii.cch = static_cast<UINT>(std::size(buf));
    if (::GetMenuItemInfoW(menu, pos, TRUE, &mii) == FALSE) {
        return snap;
    }
    snap.ok = true;
    snap.id = mii.wID;
    snap.ftype = mii.fType;
    snap.fstate = mii.fState;
    snap.submenu = mii.hSubMenu;
    snap.text.assign(buf, mii.cch);
    return snap;
}

struct OffscreenDib {
    int w = 0;
    int h = 0;
    UniqueMemoryDc dc{};
    UniqueGdiObject<HBITMAP> bmp{};
    HGDIOBJ old_bmp = nullptr;
    std::uint32_t* pixels = nullptr;

    OffscreenDib(int width, int height) noexcept : w(width), h(height) {
        dc.reset(::CreateCompatibleDC(nullptr));
        if (!dc || w <= 0 || h <= 0) {
            return;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        bmp.reset(::CreateDIBSection(dc.get(), &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
        if (!bmp || bits == nullptr) {
            return;
        }
        pixels = static_cast<std::uint32_t*>(bits);
        old_bmp = ::SelectObject(dc.get(), bmp.get());
    }

    ~OffscreenDib() noexcept {
        if (dc && old_bmp != nullptr) {
            ::SelectObject(dc.get(), old_bmp);
        }
    }

    bool valid() const noexcept { return dc && bmp && pixels != nullptr && old_bmp != nullptr; }
};

}  // namespace

TEST(Md1_TrayMenu, WindowModeSubmenuStructureRadioCheckAndActionMapping) {
    CHECK_EQ(TrayController::kMenuCmdLayerNormal, UINT{1004});
    CHECK_EQ(TrayController::kMenuCmdLayerTop, UINT{1005});
    CHECK_EQ(TrayController::kMenuCmdLayerDesktop, UINT{1006});

    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdLayerNormal),
             TrayMenuAction::SetLayerNormal);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdLayerTop),
             TrayMenuAction::SetLayerAlwaysOnTop);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdLayerDesktop),
             TrayMenuAction::SetLayerDesktopPinned);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdOpen),
             TrayMenuAction::Open);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdToggleRunOnStartup),
             TrayMenuAction::ToggleRunOnStartup);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdQuit),
             TrayMenuAction::Quit);
    CHECK_EQ(TrayController::action_from_command_id(1007), TrayMenuAction::None);

    const std::array<std::pair<LayerMode, UINT>, 3> kModes = {{
        {LayerMode::Normal, TrayController::kMenuCmdLayerNormal},
        {LayerMode::AlwaysOnTop, TrayController::kMenuCmdLayerTop},
        {LayerMode::DesktopPinned, TrayController::kMenuCmdLayerDesktop},
    }};

    for (const bool startup_checked : {false, true}) {
        for (const auto& [mode, expected_cmd] : kModes) {
            UniqueHMenu menu = TrayController::build_context_menu(startup_checked, mode);
            REQUIRE(static_cast<bool>(menu));
            CHECK_EQ(::GetMenuItemCount(menu.get()), 6);

            const MenuItemInfoSnapshot item0 = inspect_menu_item(menu.get(), 0);
            REQUIRE(item0.ok);
            CHECK_EQ(item0.id, TrayController::kMenuCmdOpen);
            CHECK(item0.text == L"Open");

            const MenuItemInfoSnapshot item1 = inspect_menu_item(menu.get(), 1);
            REQUIRE(item1.ok);
            CHECK(item1.text == L"Window Mode");
            REQUIRE(item1.submenu != nullptr);
            CHECK_EQ(::GetMenuItemCount(item1.submenu), 3);

            const std::array<std::pair<UINT, std::wstring_view>, 3> kSubItems = {{
                {TrayController::kMenuCmdLayerNormal, L"Normal"},
                {TrayController::kMenuCmdLayerTop, L"Always on Top"},
                {TrayController::kMenuCmdLayerDesktop, L"Desktop-Pinned"},
            }};
            for (UINT i = 0; i < 3; ++i) {
                const MenuItemInfoSnapshot sub = inspect_menu_item(item1.submenu, i);
                REQUIRE(sub.ok);
                CHECK_EQ(sub.id, kSubItems[i].first);
                CHECK(sub.text == kSubItems[i].second);
                const bool expect_checked = (sub.id == expected_cmd);
                CHECK_EQ((sub.fstate & MFS_CHECKED) != 0, expect_checked);
                if (expect_checked) {
                    CHECK((sub.ftype & MFT_RADIOCHECK) != 0);
                }
            }

            const MenuItemInfoSnapshot item2 = inspect_menu_item(menu.get(), 2);
            REQUIRE(item2.ok);
            CHECK(item2.text == L"View");
            REQUIRE(item2.submenu != nullptr);
            CHECK_EQ(::GetMenuItemCount(item2.submenu), 1);

            const MenuItemInfoSnapshot item3 = inspect_menu_item(menu.get(), 3);
            REQUIRE(item3.ok);
            CHECK_EQ(item3.id, TrayController::kMenuCmdToggleRunOnStartup);
            CHECK_EQ((item3.fstate & MFS_CHECKED) != 0, startup_checked);

            const MenuItemInfoSnapshot item4 = inspect_menu_item(menu.get(), 4);
            REQUIRE(item4.ok);
            CHECK((item4.ftype & MFT_SEPARATOR) != 0);

            const MenuItemInfoSnapshot item5 = inspect_menu_item(menu.get(), 5);
            REQUIRE(item5.ok);
            CHECK_EQ(item5.id, TrayController::kMenuCmdQuit);
        }
    }

    // Default 1-arg signature still compiles and marks Normal radio-checked.
    {
        UniqueHMenu default_menu = TrayController::build_context_menu(false);
        REQUIRE(static_cast<bool>(default_menu));
        HMENU sub = ::GetSubMenu(default_menu.get(), 1);
        REQUIRE(sub != nullptr);
        const MenuItemInfoSnapshot normal_item = inspect_menu_item(sub, 0);
        REQUIRE(normal_item.ok);
        CHECK((normal_item.fstate & MFS_CHECKED) != 0);
        CHECK((normal_item.ftype & MFT_RADIOCHECK) != 0);
    }
}

TEST(Md1_TrayMenu, HiddenMainWindowApplyTrayLayerModeTransitionsAndPersistsSession) {
    ScopedTempDir tmp(L"Md1TrayLayer");
    REQUIRE(!tmp.path().empty());

    AppCoordinator coord(make_headless_services(tmp.path()));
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

    // 1. AlwaysOnTop from hidden Tray-Resident state -> sets WS_EX_TOPMOST, requests SW_SHOW, persists.
    mw.apply_tray_layer_mode(LayerMode::AlwaysOnTop);
    CHECK_EQ(mw.layer_mode(), LayerMode::AlwaysOnTop);
    CHECK((::GetWindowLongPtrW(mw.hwnd(), GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
    REQUIRE(!recorded_show_cmds.empty());
    CHECK_EQ(recorded_show_cmds.back(), SW_SHOW);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    const auto ini_top = make_session_io(tmp.path()).read_bytes("session.ini");
    REQUIRE(ini_top.has_value());
    CHECK(ini_top->find("main.layer=always_on_top\n") != std::string::npos);

    // 2. DesktopPinned from hidden state -> requests SW_SHOWNOACTIVATE, persists.
    mw.apply_tray_layer_mode(LayerMode::DesktopPinned);
    CHECK_EQ(mw.layer_mode(), LayerMode::DesktopPinned);
    CHECK_EQ(recorded_show_cmds.back(), SW_SHOWNOACTIVATE);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    const auto ini_desk = make_session_io(tmp.path()).read_bytes("session.ini");
    REQUIRE(ini_desk.has_value());
    CHECK(ini_desk->find("main.layer=desktop_pinned\n") != std::string::npos);

    // 3. Normal from hidden state -> clears WS_EX_TOPMOST, requests SW_SHOW, persists.
    mw.apply_tray_layer_mode(LayerMode::Normal);
    CHECK_EQ(mw.layer_mode(), LayerMode::Normal);
    CHECK((::GetWindowLongPtrW(mw.hwnd(), GWL_EXSTYLE) & WS_EX_TOPMOST) == 0);
    CHECK_EQ(recorded_show_cmds.back(), SW_SHOW);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    const auto ini_norm = make_session_io(tmp.path()).read_bytes("session.ini");
    REQUIRE(ini_norm.has_value());
    CHECK(ini_norm->find("main.layer=normal\n") != std::string::npos);
}

TEST(Md1_Layout, ComputeWin98MainAndPopOutLayoutRespectsAndClampsSplitterWidths) {
    const SizeDip wide{1200.0f, 700.0f};

    // Custom valid widths.
    const MainWindowLayout custom = compute_win98_main_layout(
        wide, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false, 320.0f, 280.0f);
    CHECK(custom.show_left_panel);
    CHECK(custom.show_chapters_panel);
    CHECK_EQ(static_cast<int>(std::lround(custom.left_panel.width)), 320);
    CHECK_EQ(static_cast<int>(std::lround(custom.chapters_panel.width)), 280);

    // Clamped extremes (low & high).
    const MainWindowLayout clamped_low = compute_win98_main_layout(
        wide, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false, 50.0f, 40.0f);
    CHECK_EQ(static_cast<int>(std::lround(clamped_low.left_panel.width)), kMinLeftPanelWidthDip);
    CHECK_EQ(static_cast<int>(std::lround(clamped_low.chapters_panel.width)),
             kMinChaptersPanelWidthDip);

    const MainWindowLayout clamped_high = compute_win98_main_layout(
        wide, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false, 900.0f, 900.0f);
    CHECK_EQ(static_cast<int>(std::lround(clamped_high.left_panel.width)), kMaxLeftPanelWidthDip);
    CHECK_EQ(static_cast<int>(std::lround(clamped_high.chapters_panel.width)),
             kMaxChaptersPanelWidthDip);

    // NaN falls back cleanly to defaults.
    const float nan_v = std::numeric_limits<float>::quiet_NaN();
    const MainWindowLayout nan_layout = compute_win98_main_layout(
        wide, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false, nan_v, nan_v);
    CHECK_EQ(static_cast<int>(std::lround(nan_layout.left_panel.width)), kDefaultLeftPanelWidthDip);
    CHECK_EQ(static_cast<int>(std::lround(nan_layout.chapters_panel.width)),
             kDefaultChaptersPanelWidthDip);

    // Collapsed left panel still forces left_panel empty even with custom width.
    const MainWindowLayout collapsed = compute_win98_main_layout(
        wide, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, true, 360.0f, 260.0f);
    CHECK(!collapsed.show_left_panel);
    CHECK(collapsed.left_panel.empty());
    CHECK(collapsed.show_chapters_panel);
    CHECK_EQ(static_cast<int>(std::lround(collapsed.chapters_panel.width)), 260);

    // PopOut layout custom, clamped, and NaN.
    const PopOutWindowLayout pop_custom = compute_win98_popout_layout(
        SizeDip{800.0f, 500.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, 300.0f);
    CHECK(pop_custom.show_chapters_panel);
    CHECK_EQ(static_cast<int>(std::lround(pop_custom.chapters_panel.width)), 300);

    const PopOutWindowLayout pop_low = compute_win98_popout_layout(
        SizeDip{800.0f, 500.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, 20.0f);
    CHECK_EQ(static_cast<int>(std::lround(pop_low.chapters_panel.width)),
             kMinChaptersPanelWidthDip);

    const PopOutWindowLayout pop_high = compute_win98_popout_layout(
        SizeDip{800.0f, 500.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, 999.0f);
    CHECK_EQ(static_cast<int>(std::lround(pop_high.chapters_panel.width)),
             kMaxChaptersPanelWidthDip);

    const PopOutWindowLayout pop_nan = compute_win98_popout_layout(
        SizeDip{800.0f, 500.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, nan_v);
    CHECK_EQ(static_cast<int>(std::lround(pop_nan.chapters_panel.width)),
             kDefaultChaptersPanelWidthDip);
}

TEST(Md1_Splitters, MainWindowDragClampDoubleClickResetCancelCursorAndSessionRoundTrip) {
    ScopedTempDir tmp(L"Md1MainSplitters");
    REQUIRE(!tmp.path().empty());

    {
        AppCoordinator coord(make_headless_services(tmp.path()));
        REQUIRE(coord.init_graphics());
        (void)coord.load_and_hydrate_session();

        const NoteId md_id = coord.active_note_id();
        REQUIRE(md_id != pin_notes::core::kInvalidNoteId);
        (void)coord.edit_note_body(md_id, "# Heading 1\r\nBody\r\n## Heading 2\r\n");

        MainWindow mw(coord);
        REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
        REQUIRE(mw.hwnd() != nullptr);
        CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

        // Ensure CS_DBLCLKS is registered on MainWindow class.
        const ULONG_PTR cls_style = ::GetClassLongPtrW(mw.hwnd(), GCL_STYLE);
        CHECK((cls_style & CS_DBLCLKS) != 0);

        // Set explicit client size 960x640 (at 100% or current DPI).
        ::SetWindowPos(mw.hwnd(), nullptr, 0, 0, 960, 640,
                       SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

        CHECK_EQ(mw.left_panel_width_dip(), kDefaultLeftPanelWidthDip);
        CHECK_EQ(mw.chapters_panel_width_dip(), kDefaultChaptersPanelWidthDip);

        const RECT left_hit = mw.left_splitter_hit_rect_px();
        const RECT chap_hit = mw.chapters_splitter_hit_rect_px();
        REQUIRE(left_hit.right > left_hit.left && left_hit.bottom > left_hit.top);
        REQUIRE(chap_hit.right > chap_hit.left && chap_hit.bottom > chap_hit.top);

        const int lx = (left_hit.left + left_hit.right) / 2;
        const int ly = (left_hit.top + left_hit.bottom) / 2;
        const int cx = (chap_hit.left + chap_hit.right) / 2;
        const int cy = (chap_hit.top + chap_hit.bottom) / 2;

        // Cursor hit checks.
        CHECK(mw.wants_splitter_cursor(lx, ly));
        CHECK(mw.wants_splitter_cursor(cx, cy));
        CHECK(!mw.wants_splitter_cursor(lx - 40, ly));
        CHECK(!mw.wants_splitter_cursor(cx + 40, cy));

        // 1. Drag Left splitter right by +80px and release.
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(lx, ly));
        CHECK(mw.is_dragging_splitter());

        // WM_SETCURSOR sets IDC_SIZEWE while dragging.
        const LRESULT cur_res =
            ::SendMessageW(mw.hwnd(), WM_SETCURSOR, reinterpret_cast<WPARAM>(mw.hwnd()),
                           MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
        CHECK(cur_res == TRUE);
        CHECK(::GetCursor() == ::LoadCursorW(nullptr, IDC_SIZEWE));

        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(lx + 80, ly));
        CHECK(mw.left_panel_width_dip() > kDefaultLeftPanelWidthDip);
        const int dragged_left_w = mw.left_panel_width_dip();
        ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(lx + 80, ly));
        CHECK(!mw.is_dragging_splitter());
        CHECK_EQ(mw.left_panel_width_dip(), dragged_left_w);

        const auto ini_after_left = make_session_io(tmp.path()).read_bytes("session.ini");
        REQUIRE(ini_after_left.has_value());
        CHECK(ini_after_left->find("main.left_panel_width=" + std::to_string(dragged_left_w) +
                                   "\n") != std::string::npos);

        // 2. Escape cancels drag and restores pre-drag width cleanly.
        const RECT left_hit2 = mw.left_splitter_hit_rect_px();
        const int lx2 = (left_hit2.left + left_hit2.right) / 2;
        const int ly2 = (left_hit2.top + left_hit2.bottom) / 2;
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(lx2, ly2));
        REQUIRE(mw.is_dragging_splitter());
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(lx2 - 60, ly2));
        CHECK(mw.left_panel_width_dip() < dragged_left_w);
        ::SendMessageW(mw.hwnd(), WM_KEYDOWN, VK_ESCAPE, 0);
        CHECK(!mw.is_dragging_splitter());
        CHECK_EQ(mw.left_panel_width_dip(), dragged_left_w);

        // 3. WM_CAPTURECHANGED cancels drag and restores pre-drag width cleanly.
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(lx2, ly2));
        REQUIRE(mw.is_dragging_splitter());
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(lx2 - 50, ly2));
        CHECK(mw.left_panel_width_dip() < dragged_left_w);
        ::SendMessageW(mw.hwnd(), WM_CAPTURECHANGED, 0, 0);
        CHECK(!mw.is_dragging_splitter());
        CHECK_EQ(mw.left_panel_width_dip(), dragged_left_w);

        // 4. Extreme drag clamps cleanly to [140, 420] and never collapses Middle below min_middle_width.
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(lx2, ly2));
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(lx2 + 1200, ly2));
        CHECK(mw.left_panel_width_dip() <= kMaxLeftPanelWidthDip);
        CHECK(mw.left_panel_width_dip() >= kMinLeftPanelWidthDip);
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(lx2 - 1200, ly2));
        CHECK_EQ(mw.left_panel_width_dip(), kMinLeftPanelWidthDip);
        ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(lx2 - 1200, ly2));
        CHECK_EQ(mw.left_panel_width_dip(), kMinLeftPanelWidthDip);

        // 5. Double-click Left splitter resets to default 240 and persists.
        const RECT left_hit3 = mw.left_splitter_hit_rect_px();
        const int lx3 = (left_hit3.left + left_hit3.right) / 2;
        const int ly3 = (left_hit3.top + left_hit3.bottom) / 2;
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDBLCLK, MK_LBUTTON, pack_client_lparam(lx3, ly3));
        CHECK_EQ(mw.left_panel_width_dip(), kDefaultLeftPanelWidthDip);

        // 6. Drag Chapters splitter left to widen it, then double-click to reset to 220.
        const RECT chap_hit2 = mw.chapters_splitter_hit_rect_px();
        const int cx2 = (chap_hit2.left + chap_hit2.right) / 2;
        const int cy2 = (chap_hit2.top + chap_hit2.bottom) / 2;
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx2, cy2));
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx2 - 60, cy2));
        CHECK(mw.chapters_panel_width_dip() > kDefaultChaptersPanelWidthDip);
        ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx2 - 60, cy2));

        const RECT chap_hit3 = mw.chapters_splitter_hit_rect_px();
        const int cx3 = (chap_hit3.left + chap_hit3.right) / 2;
        const int cy3 = (chap_hit3.top + chap_hit3.bottom) / 2;
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDBLCLK, MK_LBUTTON, pack_client_lparam(cx3, cy3));
        CHECK_EQ(mw.chapters_panel_width_dip(), kDefaultChaptersPanelWidthDip);

        // 7. Drag both splitters to non-default widths for session reload verification.
        const RECT lh_final = mw.left_splitter_hit_rect_px();
        const int lxf = (lh_final.left + lh_final.right) / 2;
        const int lyf = (lh_final.top + lh_final.bottom) / 2;
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(lxf, lyf));
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(lxf + 40, lyf));
        ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(lxf + 40, lyf));

        const RECT ch_final = mw.chapters_splitter_hit_rect_px();
        const int cxf = (ch_final.left + ch_final.right) / 2;
        const int cyf = (ch_final.top + ch_final.bottom) / 2;
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cxf, cyf));
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cxf - 35, cyf));
        ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cxf - 35, cyf));

        const int saved_left = mw.left_panel_width_dip();
        const int saved_chap = mw.chapters_panel_width_dip();
        CHECK(saved_left != kDefaultLeftPanelWidthDip);
        CHECK(saved_chap != kDefaultChaptersPanelWidthDip);

        // Paint smoke check onto offscreen DIB.
        OffscreenDib dib(960, 640);
        REQUIRE(dib.valid());
        mw.paint_to_dc(dib.dc.get());

        // Collapsing Left panel disables left splitter cursor hit.
        mw.set_left_panel_collapsed(true);
        const RECT hidden_left_hit = mw.left_splitter_hit_rect_px();
        CHECK(hidden_left_hit.right <= hidden_left_hit.left);
        mw.set_left_panel_collapsed(false);

        // Verify fresh AppCoordinator + MainWindow restores saved widths from session.ini.
        AppCoordinator coord2(make_headless_services(tmp.path()));
        REQUIRE(coord2.init_graphics());
        (void)coord2.load_and_hydrate_session();
        CHECK_EQ(coord2.loaded_main_window_state().left_panel_width_dip, saved_left);
        CHECK_EQ(coord2.loaded_main_window_state().chapters_panel_width_dip, saved_chap);

        MainWindow mw2(coord2);
        REQUIRE(mw2.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
        CHECK_EQ(mw2.left_panel_width_dip(), saved_left);
        CHECK_EQ(mw2.chapters_panel_width_dip(), saved_chap);
        CHECK(::IsWindowVisible(mw2.hwnd()) == FALSE);
    }
}

TEST(Md1_Splitters, PopOutWindowChaptersSplitterDragClampDoubleClickCancelAndSessionRoundTrip) {
    ScopedTempDir tmp(L"Md1PopOutSplitters");
    REQUIRE(!tmp.path().empty());

    int saved_popout_width = kDefaultChaptersPanelWidthDip;
    NoteId target_note_id = pin_notes::core::kInvalidNoteId;

    {
        AppCoordinator coord(make_headless_services(tmp.path()));
        REQUIRE(coord.init_graphics());
        (void)coord.load_and_hydrate_session();

        target_note_id = coord.active_note_id();
        REQUIRE(target_note_id != pin_notes::core::kInvalidNoteId);
        (void)coord.edit_note_body(target_note_id, "# Section 1\r\nHello\r\n## Section 2\r\n");
        (void)coord.flush_pending_temp_saves();

        PopOutWindowState init_state{};
        init_state.note_id = target_note_id;
        init_state.bounds = WindowBounds{120, 120, 760, 480};
        init_state.chapters_collapsed = false;
        init_state.chapters_panel_width_dip = kDefaultChaptersPanelWidthDip;

        PopOutWindow* pop = coord.open_or_focus_popout(target_note_id, &init_state, /*show_window=*/false);
        REQUIRE(pop != nullptr);
        REQUIRE(pop->hwnd() != nullptr);
        CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);

        // Ensure CS_DBLCLKS is registered on PopOutWindow class.
        const ULONG_PTR cls_style = ::GetClassLongPtrW(pop->hwnd(), GCL_STYLE);
        CHECK((cls_style & CS_DBLCLKS) != 0);

        CHECK_EQ(pop->chapters_panel_width_dip(), kDefaultChaptersPanelWidthDip);
        const RECT hit = pop->chapters_splitter_hit_rect_px();
        REQUIRE(hit.right > hit.left && hit.bottom > hit.top);

        const int cx = (hit.left + hit.right) / 2;
        const int cy = (hit.top + hit.bottom) / 2;
        CHECK(pop->wants_splitter_cursor(cx, cy));
        CHECK(!pop->wants_splitter_cursor(cx - 40, cy));

        // 1. Drag Chapters splitter left to widen it.
        ::SendMessageW(pop->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx, cy));
        CHECK(pop->is_dragging_splitter());
        ::SendMessageW(pop->hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx - 50, cy));
        CHECK(pop->chapters_panel_width_dip() > kDefaultChaptersPanelWidthDip);
        const int widened = pop->chapters_panel_width_dip();
        ::SendMessageW(pop->hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx - 50, cy));
        CHECK(!pop->is_dragging_splitter());
        CHECK_EQ(pop->chapters_panel_width_dip(), widened);

        // 2. Escape cancels drag cleanly.
        const RECT hit2 = pop->chapters_splitter_hit_rect_px();
        const int cx2 = (hit2.left + hit2.right) / 2;
        const int cy2 = (hit2.top + hit2.bottom) / 2;
        ::SendMessageW(pop->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx2, cy2));
        ::SendMessageW(pop->hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx2 + 40, cy2));
        CHECK(pop->chapters_panel_width_dip() < widened);
        ::SendMessageW(pop->hwnd(), WM_KEYDOWN, VK_ESCAPE, 0);
        CHECK(!pop->is_dragging_splitter());
        CHECK_EQ(pop->chapters_panel_width_dip(), widened);

        // 3. WM_CAPTURECHANGED cancels drag cleanly.
        ::SendMessageW(pop->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx2, cy2));
        ::SendMessageW(pop->hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx2 + 40, cy2));
        CHECK(pop->chapters_panel_width_dip() < widened);
        ::SendMessageW(pop->hwnd(), WM_CAPTURECHANGED, 0, 0);
        CHECK(!pop->is_dragging_splitter());
        CHECK_EQ(pop->chapters_panel_width_dip(), widened);

        // 4. Double-click resets to 220 and persists.
        ::SendMessageW(pop->hwnd(), WM_LBUTTONDBLCLK, MK_LBUTTON, pack_client_lparam(cx2, cy2));
        CHECK_EQ(pop->chapters_panel_width_dip(), kDefaultChaptersPanelWidthDip);

        // 5. Drag to custom width and persist for round-trip reload.
        const RECT hit3 = pop->chapters_splitter_hit_rect_px();
        const int cx3 = (hit3.left + hit3.right) / 2;
        const int cy3 = (hit3.top + hit3.bottom) / 2;
        ::SendMessageW(pop->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx3, cy3));
        ::SendMessageW(pop->hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx3 - 75, cy3));
        ::SendMessageW(pop->hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx3 - 75, cy3));
        saved_popout_width = pop->chapters_panel_width_dip();
        CHECK(saved_popout_width > kDefaultChaptersPanelWidthDip);
        CHECK(saved_popout_width <= kMaxChaptersPanelWidthDip);

        const auto ini_bytes = make_session_io(tmp.path()).read_bytes("session.ini");
        REQUIRE(ini_bytes.has_value());
        CHECK(ini_bytes->find("popout." + std::to_string(target_note_id) +
                              ".chapters_panel_width=" + std::to_string(saved_popout_width) +
                              "\n") != std::string::npos);

        // Paint smoke check onto offscreen DIB.
        OffscreenDib dib(760, 480);
        REQUIRE(dib.valid());
        pop->paint_to_dc(dib.dc.get());
    }

    // Reload into fresh AppCoordinator + restored hidden PopOutWindow.
    {
        AppCoordinator coord2(make_headless_services(tmp.path()));
        REQUIRE(coord2.init_graphics());
        (void)coord2.load_and_hydrate_session();
        REQUIRE(coord2.restore_pending_popouts(::GetModuleHandleW(nullptr), /*show_windows=*/false) ==
                std::size_t{1});

        PopOutWindow* restored = coord2.find_popout(target_note_id);
        REQUIRE(restored != nullptr);
        CHECK_EQ(restored->chapters_panel_width_dip(), saved_popout_width);
        CHECK(::IsWindowVisible(restored->hwnd()) == FALSE);
    }
}
