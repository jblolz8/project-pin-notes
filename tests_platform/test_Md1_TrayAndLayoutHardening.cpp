#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/TrayController.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/BorderlessChrome.hpp"
#include "ui/MainWindow.hpp"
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
#include <cstdlib>
#include <iterator>
#include <limits>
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
using pin_notes::core::RectDip;
using pin_notes::core::SessionIO;
using pin_notes::core::SizeDip;
using pin_notes::core::kDefaultChaptersPanelWidthDip;
using pin_notes::core::kDefaultLeftPanelWidthDip;
using pin_notes::core::kInvalidNoteId;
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
using pin_notes::ui::compute_win98_main_layout;
using pin_notes::ui::compute_win98_popout_layout;
using pin_notes::ui::dip_to_px;
using pin_notes::ui::draw_win98_splitter_grip;
using pin_notes::ui::get_window_dpi_scale;
using pin_notes::ui::to_win_rect;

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

    OffscreenDib(const OffscreenDib&) = delete;
    OffscreenDib& operator=(const OffscreenDib&) = delete;
    OffscreenDib(OffscreenDib&&) = delete;
    OffscreenDib& operator=(OffscreenDib&&) = delete;

    bool valid() const noexcept { return dc && bmp && pixels != nullptr && old_bmp != nullptr; }

    void fill(std::uint32_t pixel_rgb) noexcept {
        if (pixels != nullptr && w > 0 && h > 0) {
            std::fill(pixels, pixels + static_cast<std::size_t>(w) * static_cast<std::size_t>(h),
                      pixel_rgb);
        }
    }

    std::uint32_t pixel_at(int x, int y) const noexcept {
        return pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                      static_cast<std::size_t>(x)];
    }
};

bool is_rect_finite_non_negative(const RectDip& r) noexcept {
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.width) &&
           std::isfinite(r.height) && r.x >= 0.0f && r.y >= 0.0f && r.width >= 0.0f &&
           r.height >= 0.0f;
}

bool is_main_layout_finite_non_negative(const MainWindowLayout& l) noexcept {
    return is_rect_finite_non_negative(l.title_bar) &&
           is_rect_finite_non_negative(l.left_panel) &&
           is_rect_finite_non_negative(l.left_splitter) &&
           is_rect_finite_non_negative(l.middle_panel) &&
           is_rect_finite_non_negative(l.chapters_splitter) &&
           is_rect_finite_non_negative(l.chapters_panel);
}

bool is_popout_layout_finite_non_negative(const PopOutWindowLayout& l) noexcept {
    return is_rect_finite_non_negative(l.title_bar) &&
           is_rect_finite_non_negative(l.middle_panel) &&
           is_rect_finite_non_negative(l.chapters_splitter) &&
           is_rect_finite_non_negative(l.chapters_panel);
}

bool same_rect(const RECT& a, const RECT& b) noexcept {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

TrayMenuAction expected_tray_action(UINT id) noexcept {
    switch (id) {
        case TrayController::kMenuCmdOpen:
            return TrayMenuAction::Open;
        case TrayController::kMenuCmdToggleRunOnStartup:
            return TrayMenuAction::ToggleRunOnStartup;
        case TrayController::kMenuCmdQuit:
            return TrayMenuAction::Quit;
        case TrayController::kMenuCmdLayerNormal:
            return TrayMenuAction::SetLayerNormal;
        case TrayController::kMenuCmdLayerTop:
            return TrayMenuAction::SetLayerAlwaysOnTop;
        case TrayController::kMenuCmdLayerDesktop:
            return TrayMenuAction::SetLayerDesktopPinned;
        default:
            if (TrayController::font_size_from_command_id(id).has_value()) {
                return TrayMenuAction::SetViewerFontSize;
            }
            return TrayMenuAction::None;
    }
}

UINT expected_checked_layer_cmd(LayerMode mode) noexcept {
    switch (mode) {
        case LayerMode::AlwaysOnTop:
            return TrayController::kMenuCmdLayerTop;
        case LayerMode::DesktopPinned:
            return TrayController::kMenuCmdLayerDesktop;
        case LayerMode::Normal:
        default:
            return TrayController::kMenuCmdLayerNormal;
    }
}

}  // namespace

TEST(Md1_TrayHardening, InvalidLayerModeCommandIdBoundariesAnd500CycleUserObjectSoak) {
    // 1. Exhaustive command ID boundary sweep [0..2048] plus UINT max.
    int unexpected_mappings = 0;
    for (UINT id = 0; id <= 2048u; ++id) {
        const TrayMenuAction actual = TrayController::action_from_command_id(id);
        const TrayMenuAction expected = expected_tray_action(id);
        if (actual != expected) {
            if (unexpected_mappings < 10) {
                CHECK_EQ(actual, expected);
            }
            ++unexpected_mappings;
        }
    }
    CHECK_EQ(unexpected_mappings, 0);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdOpen),
             TrayMenuAction::Open);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdToggleRunOnStartup),
             TrayMenuAction::ToggleRunOnStartup);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdQuit),
             TrayMenuAction::Quit);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdLayerNormal),
             TrayMenuAction::SetLayerNormal);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdLayerTop),
             TrayMenuAction::SetLayerAlwaysOnTop);
    CHECK_EQ(TrayController::action_from_command_id(TrayController::kMenuCmdLayerDesktop),
             TrayMenuAction::SetLayerDesktopPinned);
    CHECK_EQ(TrayController::action_from_command_id(std::numeric_limits<UINT>::max()),
             TrayMenuAction::None);

    // 2. Out-of-range LayerMode values safely fall back to checking Normal.
    const std::array<LayerMode, 2> kInvalidModes = {
        static_cast<LayerMode>(-1),
        static_cast<LayerMode>(99),
    };
    for (const LayerMode invalid_mode : kInvalidModes) {
        UniqueHMenu menu = TrayController::build_context_menu(false, invalid_mode);
        REQUIRE(static_cast<bool>(menu));
        CHECK_EQ(::GetMenuItemCount(menu.get()), 6);

        const MenuItemInfoSnapshot item1 = inspect_menu_item(menu.get(), 1);
        REQUIRE(item1.ok);
        CHECK(item1.text == L"Window Mode");
        REQUIRE(item1.submenu != nullptr);
        CHECK_EQ(::GetMenuItemCount(item1.submenu), 3);

        const MenuItemInfoSnapshot sub0 = inspect_menu_item(item1.submenu, 0);
        REQUIRE(sub0.ok);
        CHECK_EQ(sub0.id, TrayController::kMenuCmdLayerNormal);
        CHECK((sub0.fstate & MFS_CHECKED) != 0);
        CHECK((sub0.ftype & MFT_RADIOCHECK) != 0);

        const MenuItemInfoSnapshot sub1 = inspect_menu_item(item1.submenu, 1);
        REQUIRE(sub1.ok);
        CHECK_EQ(sub1.id, TrayController::kMenuCmdLayerTop);
        CHECK((sub1.fstate & MFS_CHECKED) == 0);

        const MenuItemInfoSnapshot sub2 = inspect_menu_item(item1.submenu, 2);
        REQUIRE(sub2.ok);
        CHECK_EQ(sub2.id, TrayController::kMenuCmdLayerDesktop);
        CHECK((sub2.fstate & MFS_CHECKED) == 0);
    }

    // 3. 500-cycle HMENU USER object leak soak (zero HWNDs created).
    const std::array<LayerMode, 5> kSoakModes = {
        LayerMode::Normal,
        LayerMode::AlwaysOnTop,
        LayerMode::DesktopPinned,
        static_cast<LayerMode>(-1),
        static_cast<LayerMode>(99),
    };

    for (int i = 0; i < 10; ++i) {
        UniqueHMenu warm = TrayController::build_context_menu(
            (i & 1) != 0, kSoakModes[static_cast<std::size_t>(i) % kSoakModes.size()]);
        REQUIRE(static_cast<bool>(warm));
    }

    const DWORD baseline_user = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);

    for (int i = 0; i < 500; ++i) {
        const bool startup_checked = ((i & 1) != 0);
        const LayerMode mode = kSoakModes[static_cast<std::size_t>(i) % kSoakModes.size()];
        const UINT expected_cmd = expected_checked_layer_cmd(mode);

        UniqueHMenu menu = TrayController::build_context_menu(startup_checked, mode);
        REQUIRE(static_cast<bool>(menu));
        CHECK_EQ(::GetMenuItemCount(menu.get()), 6);

        const MenuItemInfoSnapshot item1 = inspect_menu_item(menu.get(), 1);
        REQUIRE(item1.ok);
        REQUIRE(item1.submenu != nullptr);
        CHECK_EQ(::GetMenuItemCount(item1.submenu), 3);

        for (UINT pos = 0; pos < 3u; ++pos) {
            const MenuItemInfoSnapshot sub = inspect_menu_item(item1.submenu, pos);
            REQUIRE(sub.ok);
            const bool expect_checked = (sub.id == expected_cmd);
            CHECK_EQ((sub.fstate & MFS_CHECKED) != 0, expect_checked);
            if (expect_checked) {
                CHECK((sub.ftype & MFT_RADIOCHECK) != 0);
            }
        }
    }

    const DWORD after_user = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);
    if (baseline_user > 0u) {
        CHECK(after_user <= baseline_user);
    }
}

TEST(Md1_TrayHardening, ApplyTrayLayerModeGuardsSideEffectsAndTopmostClear) {
    ScopedTempDir tmp(L"Md1TrayGuard");
    REQUIRE(!tmp.path().empty());

    int manifest_writes = 0;
    std::vector<int> recorded_show_cmds;

    CoordinatorServices svc = make_headless_services(tmp.path());
    const SessionIO base_io = make_session_io(tmp.path());
    svc.session_io = SessionIO{
        base_io.read_bytes,
        [base_io, &manifest_writes](std::string_view rel_path, std::string_view bytes) -> bool {
            if (rel_path == "session.ini") {
                ++manifest_writes;
            }
            return base_io.write_atomic(rel_path, bytes);
        },
        base_io.remove,
    };

    AppCoordinator coord(std::move(svc));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    const NoteId active_id = coord.active_note_id();
    REQUIRE(active_id != kInvalidNoteId);

    MainWindow mw(coord);
    MainWindowDialogHooks hooks{};
    hooks.on_show_window = [&](HWND, int cmd_show) { recorded_show_cmds.push_back(cmd_show); };
    mw.set_dialog_hooks(std::move(hooks));

    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
    REQUIRE(mw.hwnd() != nullptr);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    const float scale = get_window_dpi_scale(mw.hwnd());
    ::SetWindowPos(mw.hwnd(), nullptr, 0, 0, dip_to_px(1080.0f, scale), dip_to_px(640.0f, scale),
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    mw.begin_inline_rename(active_id);
    REQUIRE(mw.rename_edit_hwnd() != nullptr);
    CHECK(::SetWindowTextW(mw.rename_edit_hwnd(), L"TrayCommit.md") != FALSE);

    mw.info_tip().show_now(mw.hwnd(), 0, RECT{0, 0, 10, 10}, L"Tip", scale);
    REQUIRE(mw.info_tip().is_shown());

    // 1. Invalid LayerMode must be a strict no-op with zero side effects.
    manifest_writes = 0;
    mw.apply_tray_layer_mode(static_cast<LayerMode>(99));
    CHECK_EQ(mw.layer_mode(), LayerMode::Normal);
    CHECK(recorded_show_cmds.empty());
    CHECK(mw.rename_edit_hwnd() != nullptr);
    CHECK(mw.info_tip().is_shown());
    CHECK_EQ(manifest_writes, 0);

    // 2. AlwaysOnTop commits inline rename, dismisses InfoTip, sets WS_EX_TOPMOST, and persists.
    mw.apply_tray_layer_mode(LayerMode::AlwaysOnTop);
    CHECK(mw.rename_edit_hwnd() == nullptr);
    const NoteRecord* renamed = coord.store().find(active_id);
    REQUIRE(renamed != nullptr);
    CHECK_EQ(renamed->title, std::string("TrayCommit.md"));
    CHECK(!mw.info_tip().is_shown());
    CHECK_EQ(mw.layer_mode(), LayerMode::AlwaysOnTop);
    CHECK((::GetWindowLongPtrW(mw.hwnd(), GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
    REQUIRE(!recorded_show_cmds.empty());
    CHECK_EQ(recorded_show_cmds.back(), SW_SHOW);
    CHECK(manifest_writes >= 1);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    // 3. DesktopPinned clears WS_EX_TOPMOST, uses SW_SHOWNOACTIVATE, and persists session.ini.
    mw.apply_tray_layer_mode(LayerMode::DesktopPinned);
    CHECK_EQ(mw.layer_mode(), LayerMode::DesktopPinned);
    CHECK_EQ(recorded_show_cmds.back(), SW_SHOWNOACTIVATE);
    CHECK((::GetWindowLongPtrW(mw.hwnd(), GWL_EXSTYLE) & WS_EX_TOPMOST) == 0);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    const auto ini_desk = make_session_io(tmp.path()).read_bytes("session.ini");
    REQUIRE(ini_desk.has_value());
    CHECK(ini_desk->find("main.layer=desktop_pinned\n") != std::string::npos);

    // 4. Unhooked headless tray_enabled == false stays hidden while still applying & persisting.
    mw.set_dialog_hooks({});
    mw.apply_tray_layer_mode(LayerMode::AlwaysOnTop);
    CHECK_EQ(mw.layer_mode(), LayerMode::AlwaysOnTop);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    const auto ini_top = make_session_io(tmp.path()).read_bytes("session.ini");
    REQUIRE(ini_top.has_value());
    CHECK(ini_top->find("main.layer=always_on_top\n") != std::string::npos);
}

// Dedicated bug-probe test: keep strictly isolated from Test 2.
TEST(Md1_TrayHardening, ApplyTrayLayerModeMidDrag_CancelsActiveSplitterDragAndRestoresWidth) {
    ScopedTempDir tmp(L"Md1TrayMidDrag");
    REQUIRE(!tmp.path().empty());

    std::vector<int> recorded_show_cmds;

    AppCoordinator coord(make_headless_services(tmp.path()));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    MainWindow mw(coord);
    MainWindowDialogHooks hooks{};
    hooks.on_show_window = [&](HWND, int cmd_show) { recorded_show_cmds.push_back(cmd_show); };
    mw.set_dialog_hooks(std::move(hooks));

    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
    REQUIRE(mw.hwnd() != nullptr);
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    const float scale = get_window_dpi_scale(mw.hwnd());
    ::SetWindowPos(mw.hwnd(), nullptr, 0, 0, dip_to_px(1080.0f, scale), dip_to_px(640.0f, scale),
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    const RECT left_hit = mw.left_splitter_hit_rect_px();
    REQUIRE(left_hit.right > left_hit.left && left_hit.bottom > left_hit.top);
    const int lx = (left_hit.left + left_hit.right) / 2;
    const int ly = (left_hit.top + left_hit.bottom) / 2;

    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(lx, ly));
    REQUIRE(mw.is_dragging_splitter());

    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                   pack_client_lparam(lx + dip_to_px(60.0f, scale), ly));
    CHECK(mw.is_dragging_splitter());
    CHECK(mw.left_panel_width_dip() > kDefaultLeftPanelWidthDip);

    // Mid-drag layer transition without WM_LBUTTONUP must cancel drag and revert width.
    mw.apply_tray_layer_mode(LayerMode::AlwaysOnTop);

    CHECK(!mw.is_dragging_splitter());
    CHECK(::GetCapture() != mw.hwnd());
    CHECK_EQ(mw.left_panel_width_dip(), kDefaultLeftPanelWidthDip);

    const auto ini = make_session_io(tmp.path()).read_bytes("session.ini");
    REQUIRE(ini.has_value());
    CHECK(ini->find("main.left_panel_width=240\n") != std::string::npos);
    CHECK(ini->find("main.layer=always_on_top\n") != std::string::npos);

    // Defensive test-isolation cleanup after assertions if capture remained held on failure.
    if (::GetCapture() == mw.hwnd()) {
        ::ReleaseCapture();
    }
}

TEST(Md1_LayoutHardening, NonFiniteFloatExtremesAndExactCustomWidthCollapseThresholds) {
    const SizeDip main_size{1200.0f, 700.0f};
    const SizeDip pop_size{800.0f, 500.0f};
    const float pos_inf = std::numeric_limits<float>::infinity();
    const float neg_inf = -std::numeric_limits<float>::infinity();
    const float flt_max = std::numeric_limits<float>::max();
    const float denorm = std::numeric_limits<float>::denorm_min();

    // 1. Infinities fall back cleanly to default panel widths with zero NaN/Inf.
    for (const float inf_val : {pos_inf, neg_inf}) {
        const MainWindowLayout ml = compute_win98_main_layout(
            main_size, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false, inf_val,
            inf_val);
        CHECK(is_main_layout_finite_non_negative(ml));
        CHECK(ml.show_left_panel);
        CHECK(ml.show_chapters_panel);
        CHECK_EQ(ml.left_panel.width, static_cast<float>(kDefaultLeftPanelWidthDip));
        CHECK_EQ(ml.chapters_panel.width, static_cast<float>(kDefaultChaptersPanelWidthDip));

        const PopOutWindowLayout pl = compute_win98_popout_layout(
            pop_size, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, inf_val);
        CHECK(is_popout_layout_finite_non_negative(pl));
        CHECK(pl.show_chapters_panel);
        CHECK_EQ(pl.chapters_panel.width, static_cast<float>(kDefaultChaptersPanelWidthDip));
    }

    // Sub-minimum extremes clamp strictly to 140 DIP.
    for (const float low_val : {-0.0f, denorm, -flt_max, 139.99f}) {
        const MainWindowLayout ml = compute_win98_main_layout(
            main_size, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false, low_val,
            low_val);
        CHECK(is_main_layout_finite_non_negative(ml));
        CHECK(ml.show_left_panel);
        CHECK(ml.show_chapters_panel);
        CHECK_EQ(ml.left_panel.width, static_cast<float>(kMinLeftPanelWidthDip));
        CHECK_EQ(ml.chapters_panel.width, static_cast<float>(kMinChaptersPanelWidthDip));

        const PopOutWindowLayout pl = compute_win98_popout_layout(
            pop_size, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, low_val);
        CHECK(is_popout_layout_finite_non_negative(pl));
        CHECK(pl.show_chapters_panel);
        CHECK_EQ(pl.chapters_panel.width, static_cast<float>(kMinChaptersPanelWidthDip));
    }

    // Above-maximum extremes clamp strictly to 420 DIP (left) and 380 DIP (chapters).
    const std::array<std::pair<float, float>, 2> kHighPairs = {{
        {flt_max, flt_max},
        {420.01f, 380.01f},
    }};
    for (const auto& [high_left, high_chap] : kHighPairs) {
        const MainWindowLayout ml = compute_win98_main_layout(
            main_size, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false, high_left,
            high_chap);
        CHECK(is_main_layout_finite_non_negative(ml));
        CHECK(ml.show_left_panel);
        CHECK(ml.show_chapters_panel);
        CHECK_EQ(ml.left_panel.width, static_cast<float>(kMaxLeftPanelWidthDip));
        CHECK_EQ(ml.chapters_panel.width, static_cast<float>(kMaxChaptersPanelWidthDip));

        const PopOutWindowLayout pl = compute_win98_popout_layout(
            pop_size, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, high_chap);
        CHECK(is_popout_layout_finite_non_negative(pl));
        CHECK(pl.show_chapters_panel);
        CHECK_EQ(pl.chapters_panel.width, static_cast<float>(kMaxChaptersPanelWidthDip));
    }

    // 2. Huge viewport stays finite/non-negative and suppresses chapters panel.
    const MainWindowLayout huge_main = compute_win98_main_layout(
        SizeDip{flt_max, 400.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false,
        static_cast<float>(kDefaultLeftPanelWidthDip),
        static_cast<float>(kDefaultChaptersPanelWidthDip));
    CHECK(is_main_layout_finite_non_negative(huge_main));
    CHECK(!huge_main.show_chapters_panel);

    const PopOutWindowLayout huge_pop = compute_win98_popout_layout(
        SizeDip{flt_max, 400.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false,
        static_cast<float>(kDefaultChaptersPanelWidthDip));
    CHECK(is_popout_layout_finite_non_negative(huge_pop));
    CHECK(!huge_pop.show_chapters_panel);

    // 3. Exact 1-DIP restored collapse thresholds (outer_inset=4, splitter=3, min_middle=280).
    // Main (140, 140): left at 431, both at 574.
    CHECK(!compute_win98_main_layout(SizeDip{430.0f, 400.0f}, NoteFormat::Markdown,
                                     ChaptersVisibility::Expanded, false, false, 140.0f, 140.0f)
               .show_left_panel);
    const MainWindowLayout m140_left = compute_win98_main_layout(
        SizeDip{431.0f, 400.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false,
        140.0f, 140.0f);
    CHECK(m140_left.show_left_panel);
    CHECK_EQ(m140_left.middle_panel.width, 280.0f);
    CHECK(!compute_win98_main_layout(SizeDip{573.0f, 400.0f}, NoteFormat::Markdown,
                                     ChaptersVisibility::Expanded, false, false, 140.0f, 140.0f)
               .show_chapters_panel);
    const MainWindowLayout m140_both = compute_win98_main_layout(
        SizeDip{574.0f, 400.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false,
        140.0f, 140.0f);
    CHECK(m140_both.show_chapters_panel);
    CHECK_EQ(m140_both.middle_panel.width, 280.0f);

    // Main (420, 380): left at 711, both at 1094.
    CHECK(!compute_win98_main_layout(SizeDip{710.0f, 400.0f}, NoteFormat::Markdown,
                                     ChaptersVisibility::Expanded, false, false, 420.0f, 380.0f)
               .show_left_panel);
    CHECK(compute_win98_main_layout(SizeDip{711.0f, 400.0f}, NoteFormat::Markdown,
                                    ChaptersVisibility::Expanded, false, false, 420.0f, 380.0f)
              .show_left_panel);
    CHECK(!compute_win98_main_layout(SizeDip{1093.0f, 400.0f}, NoteFormat::Markdown,
                                     ChaptersVisibility::Expanded, false, false, 420.0f, 380.0f)
               .show_chapters_panel);
    CHECK(compute_win98_main_layout(SizeDip{1094.0f, 400.0f}, NoteFormat::Markdown,
                                    ChaptersVisibility::Expanded, false, false, 420.0f, 380.0f)
              .show_chapters_panel);

    // Main (240, 380) at 600 DIP: keeps left panel, collapses chapters panel.
    const MainWindowLayout m_mid = compute_win98_main_layout(
        SizeDip{600.0f, 400.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false,
        240.0f, 380.0f);
    CHECK(m_mid.show_left_panel);
    CHECK(!m_mid.show_chapters_panel);

    // PopOut (140): chapters at 431; PopOut (380): chapters at 671.
    CHECK(!compute_win98_popout_layout(SizeDip{430.0f, 400.0f}, NoteFormat::Markdown,
                                       ChaptersVisibility::Expanded, false, 140.0f)
               .show_chapters_panel);
    CHECK(compute_win98_popout_layout(SizeDip{431.0f, 400.0f}, NoteFormat::Markdown,
                                      ChaptersVisibility::Expanded, false, 140.0f)
              .show_chapters_panel);
    CHECK(!compute_win98_popout_layout(SizeDip{670.0f, 400.0f}, NoteFormat::Markdown,
                                       ChaptersVisibility::Expanded, false, 380.0f)
               .show_chapters_panel);
    CHECK(compute_win98_popout_layout(SizeDip{671.0f, 400.0f}, NoteFormat::Markdown,
                                      ChaptersVisibility::Expanded, false, 380.0f)
              .show_chapters_panel);
}

TEST(Md1_LayoutHardening, SeededMultiDpiLayoutSeamAndSplitterGripGdiSoak) {
    // Part A: Seeded multi-DPI layout seam & determinism soak.
    constexpr float kDipSeamEps = 0.001f;
    const float nan_v = std::numeric_limits<float>::quiet_NaN();
    const float pos_inf = std::numeric_limits<float>::infinity();
    const float neg_inf = -std::numeric_limits<float>::infinity();
    const float flt_max = std::numeric_limits<float>::max();
    const std::array<float, 10> kExtremeWidths = {
        nan_v, pos_inf, neg_inf, -flt_max, flt_max, 0.0f, 139.5f, 140.0f, 420.0f, 420.5f,
    };
    const std::array<float, 8> kDpiScales = {
        1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.25f, 2.5f, 3.0f,
    };

    auto run_layout_pass = [&](std::vector<RECT>& out_rects, bool verify_invariants) {
        std::mt19937 rng(0x4D4431u);
        std::uniform_real_distribution<float> client_w_dist(423.0f, 1120.0f);
        std::uniform_real_distribution<float> panel_w_dist(120.0f, 460.0f);
        out_rects.clear();
        out_rects.reserve(static_cast<std::size_t>(128) * kDpiScales.size() * 2u * 10u);

        int failures = 0;
        auto record_failure = [&](bool ok) {
            if (!ok) {
                if (failures < 10) {
                    CHECK(ok);
                }
                ++failures;
            }
        };

        for (int i = 0; i < 128; ++i) {
            const float cw = client_w_dist(rng);
            const float lw = ((i % 2) == 0)
                                 ? kExtremeWidths[static_cast<std::size_t>(i / 2) %
                                                  kExtremeWidths.size()]
                                 : panel_w_dist(rng);
            const float ch_w = ((i % 3) == 0)
                                   ? kExtremeWidths[static_cast<std::size_t>(i / 3) %
                                                    kExtremeWidths.size()]
                                   : panel_w_dist(rng);
            const SizeDip client{cw, 400.0f};

            for (const float dpi : kDpiScales) {
                for (const bool maximized : {false, true}) {
                    const MainWindowLayout ml = compute_win98_main_layout(
                        client, NoteFormat::Markdown, ChaptersVisibility::Expanded, maximized,
                        false, lw, ch_w);
                    const RECT m_title = to_win_rect(ml.title_bar, dpi);
                    const RECT m_left = to_win_rect(ml.left_panel, dpi);
                    const RECT m_lsplit = to_win_rect(ml.left_splitter, dpi);
                    const RECT m_mid = to_win_rect(ml.middle_panel, dpi);
                    const RECT m_csplit = to_win_rect(ml.chapters_splitter, dpi);
                    const RECT m_chap = to_win_rect(ml.chapters_panel, dpi);

                    out_rects.push_back(m_title);
                    out_rects.push_back(m_left);
                    out_rects.push_back(m_lsplit);
                    out_rects.push_back(m_mid);
                    out_rects.push_back(m_csplit);
                    out_rects.push_back(m_chap);

                    if (verify_invariants) {
                        record_failure(is_main_layout_finite_non_negative(ml));
                        if (ml.show_left_panel) {
                            record_failure(ml.left_panel.width >=
                                               static_cast<float>(kMinLeftPanelWidthDip) &&
                                           ml.left_panel.width <=
                                               static_cast<float>(kMaxLeftPanelWidthDip));
                            record_failure(std::fabs((ml.left_panel.x + ml.left_panel.width) -
                                                     ml.left_splitter.x) <= kDipSeamEps);
                            record_failure(
                                std::fabs((ml.left_splitter.x + ml.left_splitter.width) -
                                          ml.middle_panel.x) <= kDipSeamEps);
                            record_failure(std::abs(m_lsplit.left - m_left.right) <= 1);
                            record_failure(std::abs(m_mid.left - m_lsplit.right) <= 1);
                        }
                        if (ml.show_chapters_panel) {
                            record_failure(ml.chapters_panel.width >=
                                               static_cast<float>(kMinChaptersPanelWidthDip) &&
                                           ml.chapters_panel.width <=
                                               static_cast<float>(kMaxChaptersPanelWidthDip));
                            record_failure(std::fabs((ml.middle_panel.x + ml.middle_panel.width) -
                                                     ml.chapters_splitter.x) <= kDipSeamEps);
                            record_failure(
                                std::fabs((ml.chapters_splitter.x + ml.chapters_splitter.width) -
                                          ml.chapters_panel.x) <= kDipSeamEps);
                            record_failure(std::abs(m_csplit.left - m_mid.right) <= 1);
                            record_failure(std::abs(m_chap.left - m_csplit.right) <= 1);
                        }
                        if (ml.show_left_panel || ml.show_chapters_panel) {
                            record_failure(ml.middle_panel.width >= 280.0f);
                        }
                    }

                    const PopOutWindowLayout pl = compute_win98_popout_layout(
                        client, NoteFormat::Markdown, ChaptersVisibility::Expanded, maximized,
                        ch_w);
                    const RECT p_title = to_win_rect(pl.title_bar, dpi);
                    const RECT p_mid = to_win_rect(pl.middle_panel, dpi);
                    const RECT p_csplit = to_win_rect(pl.chapters_splitter, dpi);
                    const RECT p_chap = to_win_rect(pl.chapters_panel, dpi);

                    out_rects.push_back(p_title);
                    out_rects.push_back(p_mid);
                    out_rects.push_back(p_csplit);
                    out_rects.push_back(p_chap);

                    if (verify_invariants) {
                        record_failure(is_popout_layout_finite_non_negative(pl));
                        if (pl.show_chapters_panel) {
                            record_failure(pl.chapters_panel.width >=
                                               static_cast<float>(kMinChaptersPanelWidthDip) &&
                                           pl.chapters_panel.width <=
                                               static_cast<float>(kMaxChaptersPanelWidthDip));
                            record_failure(pl.middle_panel.width >= 280.0f);
                            record_failure(std::fabs((pl.middle_panel.x + pl.middle_panel.width) -
                                                     pl.chapters_splitter.x) <= kDipSeamEps);
                            record_failure(
                                std::fabs((pl.chapters_splitter.x + pl.chapters_splitter.width) -
                                          pl.chapters_panel.x) <= kDipSeamEps);
                            record_failure(std::abs(p_csplit.left - p_mid.right) <= 1);
                            record_failure(std::abs(p_chap.left - p_csplit.right) <= 1);
                        }
                    }
                }
            }
        }

        if (verify_invariants) {
            CHECK_EQ(failures, 0);
        }
    };

    std::vector<RECT> pass1_rects;
    std::vector<RECT> pass2_rects;
    run_layout_pass(pass1_rects, true);
    run_layout_pass(pass2_rects, false);

    REQUIRE(pass1_rects.size() == pass2_rects.size());
    int rect_mismatches = 0;
    for (std::size_t i = 0; i < pass1_rects.size(); ++i) {
        if (!same_rect(pass1_rects[i], pass2_rects[i])) {
            ++rect_mismatches;
        }
    }
    CHECK_EQ(rect_mismatches, 0);

    // Part B: draw_win98_splitter_grip offscreen DIB boundary, no-bleed, HPEN restore & GDI soak.
    constexpr std::uint32_t kSentinelColor = 0x00112233u;
    OffscreenDib dib(40, 140);
    REQUIRE(dib.valid());

    UniqueGdiObject<HPEN> pen_hi(::CreatePen(PS_SOLID, 1, RGB(255, 255, 255)));
    UniqueGdiObject<HPEN> pen_sh(::CreatePen(PS_SOLID, 1, RGB(128, 128, 128)));
    UniqueGdiObject<HPEN> sentinel_pen(::CreatePen(PS_SOLID, 1, RGB(255, 0, 255)));
    REQUIRE(static_cast<bool>(pen_hi));
    REQUIRE(static_cast<bool>(pen_sh));
    REQUIRE(static_cast<bool>(sentinel_pen));

    HGDIOBJ original_pen = ::SelectObject(dib.dc.get(), sentinel_pen.get());

    auto count_changed_pixels = [&]() noexcept -> int {
        int changed = 0;
        for (int y = 0; y < dib.h; ++y) {
            for (int x = 0; x < dib.w; ++x) {
                if (dib.pixel_at(x, y) != kSentinelColor) {
                    ++changed;
                }
            }
        }
        return changed;
    };

    // Degenerate dimensions must be strict no-ops.
    dib.fill(kSentinelColor);
    draw_win98_splitter_grip(dib.dc.get(), RECT{10, 10, 11, 50}, pen_hi.get(), pen_sh.get());
    ::GdiFlush();
    CHECK(::GetCurrentObject(dib.dc.get(), OBJ_PEN) == sentinel_pen.get());
    CHECK_EQ(count_changed_pixels(), 0);

    dib.fill(kSentinelColor);
    draw_win98_splitter_grip(dib.dc.get(), RECT{10, 10, 15, 15}, pen_hi.get(), pen_sh.get());
    ::GdiFlush();
    CHECK(::GetCurrentObject(dib.dc.get(), OBJ_PEN) == sentinel_pen.get());
    CHECK_EQ(count_changed_pixels(), 0);

    const std::array<int, 7> kWidths = {1, 2, 3, 4, 5, 6, 9};
    const std::array<int, 4> kHeights = {5, 6, 7, 128};

    // Warmup 10 cycles before capturing baseline GDI object count.
    for (int cycle = 0; cycle < 10; ++cycle) {
        const int w = kWidths[static_cast<std::size_t>(cycle) % kWidths.size()];
        const int h = kHeights[static_cast<std::size_t>(cycle) % kHeights.size()];
        draw_win98_splitter_grip(dib.dc.get(), RECT{10, 4, 10 + w, 4 + h}, pen_hi.get(),
                                 pen_sh.get());
    }
    ::GdiFlush();

    const DWORD baseline_gdi = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);

    int pen_restore_failures = 0;
    int bleed_failures = 0;
    for (int cycle = 0; cycle < 250; ++cycle) {
        const int w = kWidths[static_cast<std::size_t>(cycle) % kWidths.size()];
        const int h = kHeights[(static_cast<std::size_t>(cycle) / kWidths.size()) % kHeights.size()];
        const RECT rc{10, 4, 10 + w, 4 + h};

        dib.fill(kSentinelColor);
        draw_win98_splitter_grip(dib.dc.get(), rc, pen_hi.get(), pen_sh.get());
        ::GdiFlush();

        if (::GetCurrentObject(dib.dc.get(), OBJ_PEN) != sentinel_pen.get()) {
            ++pen_restore_failures;
        }
        for (int y = 0; y < dib.h; ++y) {
            for (int x = 0; x < dib.w; ++x) {
                const bool outside_rc = (x < rc.left || x >= rc.right || y < rc.top ||
                                         y >= rc.bottom);
                const bool in_vertical_margin = (y < rc.top + 2 || y >= rc.bottom - 2);
                if ((outside_rc || in_vertical_margin) && dib.pixel_at(x, y) != kSentinelColor) {
                    ++bleed_failures;
                }
            }
        }
    }
    CHECK_EQ(pen_restore_failures, 0);
    CHECK_EQ(bleed_failures, 0);

    // Determinism check on two repeated renders of {10, 4, 13, 132}.
    const std::size_t pixel_count =
        static_cast<std::size_t>(dib.w) * static_cast<std::size_t>(dib.h);
    dib.fill(kSentinelColor);
    draw_win98_splitter_grip(dib.dc.get(), RECT{10, 4, 13, 132}, pen_hi.get(), pen_sh.get());
    ::GdiFlush();
    CHECK(count_changed_pixels() > 0);
    std::vector<std::uint32_t> render1(dib.pixels, dib.pixels + pixel_count);

    dib.fill(kSentinelColor);
    draw_win98_splitter_grip(dib.dc.get(), RECT{10, 4, 13, 132}, pen_hi.get(), pen_sh.get());
    ::GdiFlush();
    std::vector<std::uint32_t> render2(dib.pixels, dib.pixels + pixel_count);
    CHECK(render1 == render2);

    // Restore original HPEN before destroying sentinel_pen.
    ::SelectObject(dib.dc.get(), original_pen);

    const DWORD after_gdi = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    if (baseline_gdi > 0u) {
        CHECK(after_gdi <= baseline_gdi);
    }
}
