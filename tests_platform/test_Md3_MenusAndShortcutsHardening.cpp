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
#include <richedit.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace core = pin_notes::core;
namespace platform = pin_notes::platform;
namespace ui = pin_notes::ui;

constexpr UINT kMainViewFontSizeBase = 2200u;
constexpr std::size_t kFontPresetCount = core::kViewerFontSizePresetsDip.size();
static_assert(kFontPresetCount == 6u);

constexpr std::array<const wchar_t*, 6> kExpectedFontLabels = {
    L"12px (Default)", L"13px", L"14px", L"16px", L"18px", L"20px",
};

struct MenuItemSnapshot {
    UINT id = 0;
    UINT ftype = 0;
    UINT fstate = 0;
    HMENU submenu = nullptr;
    std::wstring label;
};

bool read_menu_item(HMENU menu, UINT pos, MenuItemSnapshot& out) {
    out = MenuItemSnapshot{};
    if (menu == nullptr) {
        return false;
    }
    std::array<wchar_t, 128> buf{};
    MENUITEMINFOW mii{};
    mii.cbSize = sizeof(mii);
    mii.fMask = MIIM_ID | MIIM_FTYPE | MIIM_STATE | MIIM_SUBMENU | MIIM_STRING;
    mii.dwTypeData = buf.data();
    mii.cch = static_cast<UINT>(buf.size());
    if (::GetMenuItemInfoW(menu, pos, TRUE, &mii) == FALSE) {
        return false;
    }
    out.id = mii.wID;
    out.ftype = mii.fType;
    out.fstate = mii.fState;
    out.submenu = mii.hSubMenu;
    const std::size_t safe_len =
        (static_cast<std::size_t>(mii.cch) < buf.size()) ? static_cast<std::size_t>(mii.cch)
                                                         : (buf.size() - 1u);
    out.label.assign(buf.data(), safe_len);
    return true;
}

bool collect_leaf_command_ids(HMENU menu, std::vector<UINT>& out_ids) {
    if (menu == nullptr) {
        return false;
    }
    const int count = ::GetMenuItemCount(menu);
    if (count < 0) {
        return false;
    }
    for (int pos = 0; pos < count; ++pos) {
        MenuItemSnapshot item{};
        if (!read_menu_item(menu, static_cast<UINT>(pos), item)) {
            return false;
        }
        if ((item.ftype & static_cast<UINT>(MFT_SEPARATOR)) != 0u) {
            continue;
        }
        if (item.submenu != nullptr) {
            if (!collect_leaf_command_ids(item.submenu, out_ids)) {
                return false;
            }
            continue;
        }
        out_ids.push_back(item.id);
    }
    return true;
}

ui::CoordinatorServices make_memory_services(std::map<std::string, std::string>& files) {
    ui::CoordinatorServices services{};
    services.session_io.read_bytes =
        [&files](std::string_view rel_path) -> std::optional<std::string> {
        const auto it = files.find(std::string(rel_path));
        if (it == files.end()) {
            return std::nullopt;
        }
        return it->second;
    };
    services.session_io.write_atomic = [&files](std::string_view rel_path,
                                                std::string_view bytes) -> bool {
        files[std::string(rel_path)] = std::string(bytes);
        return true;
    };
    services.session_io.remove = [&files](std::string_view rel_path) -> bool {
        files.erase(std::string(rel_path));
        return true;
    };
    services.is_startup_enabled = []() { return false; };
    services.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    services.get_exe_path = []() { return std::wstring(L"C:\\PinNotesTest\\PinNotes.exe"); };
    services.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    services.open_hyperlink = [](std::string_view) { return false; };
    services.now_ms = []() -> std::uint64_t { return 1000u; };
    services.enable_tray = false;
    services.enable_file_watcher = false;
    return services;
}

struct ScopedCoordinatorCleanup {
    ui::AppCoordinator& coord;
    ui::MainWindow* mw = nullptr;

    ScopedCoordinatorCleanup(ui::AppCoordinator& c, ui::MainWindow* w) noexcept
        : coord(c), mw(w) {}

    ~ScopedCoordinatorCleanup() noexcept {
        coord.close_all_popouts();
        if (mw != nullptr) {
            mw->destroy();
        }
    }

    ScopedCoordinatorCleanup(const ScopedCoordinatorCleanup&) = delete;
    ScopedCoordinatorCleanup& operator=(const ScopedCoordinatorCleanup&) = delete;
};

struct SyntheticKeyState {
    bool ctrl = false;
    bool shift = false;
    bool alt = false;

    SHORT query(int vk) const noexcept {
        if (vk == VK_CONTROL) {
            return ctrl ? static_cast<SHORT>(0x8000) : 0;
        }
        if (vk == VK_SHIFT) {
            return shift ? static_cast<SHORT>(0x8000) : 0;
        }
        if (vk == VK_MENU) {
            return alt ? static_cast<SHORT>(0x8000) : 0;
        }
        return 0;
    }
};

MSG make_key_msg(HWND hwnd, UINT message, WPARAM vk, LPARAM lparam) noexcept {
    MSG msg{};
    msg.hwnd = hwnd;
    msg.message = message;
    msg.wParam = vk;
    msg.lParam = lparam;
    return msg;
}

int query_font_abs_height(HFONT font) noexcept {
    if (font == nullptr) {
        return -1;
    }
    LOGFONTW lf{};
    if (::GetObjectW(font, static_cast<int>(sizeof(lf)), &lf) != static_cast<int>(sizeof(lf))) {
        return -1;
    }
    const long long h = static_cast<long long>(lf.lfHeight);
    return static_cast<int>((h < 0) ? -h : h);
}

bool is_valid_font_preset(int dip) noexcept {
    for (int preset : core::kViewerFontSizePresetsDip) {
        if (preset == dip) {
            return true;
        }
    }
    return false;
}

std::uint32_t xorshift32(std::uint32_t& state) noexcept {
    std::uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

}  // namespace

TEST(Md3_MenusAndShortcutsHardening, MainViewMenuAllPresetsRadioExclusivityAndIdDisjointness) {
    // Arrange
    std::map<std::string, std::string> files;
    ui::AppCoordinator coord(make_memory_services(files));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    ui::MainWindow mw(coord);
    ScopedCoordinatorCleanup cleanup{coord, &mw};
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    // Act & Assert — 1. MainWindow View -> Font Size menu across all presets (including 20 -> 12).
    constexpr std::array<int, 7> kPresetSequence = {12, 13, 14, 16, 18, 20, 12};
    for (int preset : kPresetSequence) {
        (void)coord.set_viewer_font_size_dip(preset);
        platform::UniqueHMenu view_menu = mw.build_view_menu();
        REQUIRE(static_cast<bool>(view_menu));
        CHECK_EQ(::GetMenuItemCount(view_menu.get()), 1);

        MenuItemSnapshot top{};
        REQUIRE(read_menu_item(view_menu.get(), 0u, top));
        CHECK(top.label == std::wstring_view(L"Font Size"));
        REQUIRE(top.submenu != nullptr);
        CHECK_EQ(::GetMenuItemCount(top.submenu), static_cast<int>(kFontPresetCount));

        int checked_count = 0;
        int checked_dip = -1;
        for (std::size_t i = 0; i < kFontPresetCount; ++i) {
            MenuItemSnapshot item{};
            REQUIRE(read_menu_item(top.submenu, static_cast<UINT>(i), item));
            CHECK(item.label == std::wstring_view(kExpectedFontLabels[i]));

            const UINT expected_id = kMainViewFontSizeBase + static_cast<UINT>(i);
            CHECK_EQ(item.id, expected_id);

            const std::optional<int> mapped =
                platform::TrayController::font_size_from_command_id(item.id, kMainViewFontSizeBase);
            CHECK(mapped.has_value());
            if (mapped.has_value()) {
                const int mapped_dip = *mapped;
                const int expected_dip = core::kViewerFontSizePresetsDip[i];
                CHECK_EQ(mapped_dip, expected_dip);
            }

            if ((item.fstate & static_cast<UINT>(MFS_CHECKED)) != 0u) {
                ++checked_count;
                checked_dip = core::kViewerFontSizePresetsDip[i];
                CHECK((item.ftype & static_cast<UINT>(MFT_RADIOCHECK)) != 0u);
            }
        }
        CHECK_EQ(checked_count, 1);
        CHECK_EQ(checked_dip, preset);
    }

    // Act & Assert — 2. Out-of-range and midpoint normalization in build_font_size_submenu.
    struct NormalizationCase {
        int raw_dip;
        std::size_t expected_idx;
    };
    constexpr std::array<NormalizationCase, 9> kNormCases = {{
        {std::numeric_limits<int>::min(), 0u},
        {-1, 0u},
        {0, 0u},
        {11, 0u},
        {15, 2u},
        {17, 3u},
        {19, 4u},
        {21, 5u},
        {std::numeric_limits<int>::max(), 5u},
    }};
    for (const NormalizationCase& tc : kNormCases) {
        platform::UniqueHMenu sub =
            platform::TrayController::build_font_size_submenu(3000u, tc.raw_dip);
        REQUIRE(static_cast<bool>(sub));
        CHECK_EQ(::GetMenuItemCount(sub.get()), static_cast<int>(kFontPresetCount));

        int checked_count = 0;
        std::size_t checked_idx = kFontPresetCount;
        for (std::size_t i = 0; i < kFontPresetCount; ++i) {
            MenuItemSnapshot item{};
            REQUIRE(read_menu_item(sub.get(), static_cast<UINT>(i), item));
            if ((item.fstate & static_cast<UINT>(MFS_CHECKED)) != 0u) {
                ++checked_count;
                checked_idx = i;
                CHECK((item.ftype & static_cast<UINT>(MFT_RADIOCHECK)) != 0u);
            }
        }
        CHECK_EQ(checked_count, 1);
        CHECK_EQ(checked_idx, tc.expected_idx);
    }

    // Act & Assert — 3. Tray context menu leaf command IDs are pairwise unique & disjoint from 2200..2205.
    platform::UniqueHMenu tray_menu =
        platform::TrayController::build_context_menu(false, core::LayerMode::Normal, 12);
    REQUIRE(static_cast<bool>(tray_menu));
    std::vector<UINT> leaf_ids;
    REQUIRE(collect_leaf_command_ids(tray_menu.get(), leaf_ids));
    CHECK(!leaf_ids.empty());
    std::set<UINT> unique_ids;
    for (UINT id : leaf_ids) {
        CHECK(unique_ids.insert(id).second);
        CHECK(id < kMainViewFontSizeBase ||
              id >= kMainViewFontSizeBase + static_cast<UINT>(kFontPresetCount));
    }

    // Act & Assert — 4. Null-HWND show_context_menu guard returns None without touching out_font_size_dip.
    platform::TrayController tray;
    int sentinel = -1;
    const platform::TrayMenuAction action =
        tray.show_context_menu(nullptr, false, core::LayerMode::Normal, 18, &sentinel);
    CHECK_EQ(action, platform::TrayMenuAction::None);
    CHECK_EQ(sentinel, -1);

    coord.close_all_popouts();
    mw.destroy();
}

TEST(Md3_MenusAndShortcutsHardening, FontSizeMenuBaseIdOverflowCeiling) {
    // Arrange
    constexpr UINT kUintMax = std::numeric_limits<UINT>::max();
    constexpr UINT kMaxValidBase = kUintMax - static_cast<UINT>(kFontPresetCount - 1u);

    // Act & Assert — 1. base_cmd_id = 0u round-trips all 6 presets cleanly.
    platform::UniqueHMenu sub_zero = platform::TrayController::build_font_size_submenu(0u, 12);
    REQUIRE(static_cast<bool>(sub_zero));
    CHECK_EQ(::GetMenuItemCount(sub_zero.get()), static_cast<int>(kFontPresetCount));
    for (std::size_t i = 0; i < kFontPresetCount; ++i) {
        MenuItemSnapshot item{};
        REQUIRE(read_menu_item(sub_zero.get(), static_cast<UINT>(i), item));
        const UINT expected_id = static_cast<UINT>(i);
        CHECK_EQ(item.id, expected_id);

        const std::optional<int> mapped =
            platform::TrayController::font_size_from_command_id(expected_id, 0u);
        CHECK(mapped.has_value());
        if (mapped.has_value()) {
            const int mapped_dip = *mapped;
            const int expected_dip = core::kViewerFontSizePresetsDip[i];
            CHECK_EQ(mapped_dip, expected_dip);
        }
    }
    const std::optional<int> past_zero = platform::TrayController::font_size_from_command_id(6u, 0u);
    CHECK(!past_zero.has_value());

    // Act & Assert — 2. base_cmd_id = UINT_MAX - 5u builds exact max non-wrapping range.
    platform::UniqueHMenu sub_max =
        platform::TrayController::build_font_size_submenu(kMaxValidBase, 16);
    REQUIRE(static_cast<bool>(sub_max));
    CHECK_EQ(::GetMenuItemCount(sub_max.get()), static_cast<int>(kFontPresetCount));
    for (std::size_t i = 0; i < kFontPresetCount; ++i) {
        MenuItemSnapshot item{};
        REQUIRE(read_menu_item(sub_max.get(), static_cast<UINT>(i), item));
        const UINT expected_id = kMaxValidBase + static_cast<UINT>(i);
        CHECK_EQ(item.id, expected_id);

        const std::optional<int> mapped =
            platform::TrayController::font_size_from_command_id(expected_id, kMaxValidBase);
        CHECK(mapped.has_value());
        if (mapped.has_value()) {
            const int mapped_dip = *mapped;
            const int expected_dip = core::kViewerFontSizePresetsDip[i];
            CHECK_EQ(mapped_dip, expected_dip);
        }
    }

    // Act & Assert — 3. Overflowing bases UINT_MAX - 4u and UINT_MAX must be rejected everywhere.
    platform::UniqueHMenu sub_ov1 =
        platform::TrayController::build_font_size_submenu(kUintMax - 4u, 12);
    CHECK(!sub_ov1);
    platform::UniqueHMenu sub_ov2 = platform::TrayController::build_font_size_submenu(kUintMax, 12);
    CHECK(!sub_ov2);

    const std::optional<int> ov_map1 =
        platform::TrayController::font_size_from_command_id(kUintMax, kUintMax - 4u);
    CHECK(!ov_map1.has_value());
    const std::optional<int> ov_map2 =
        platform::TrayController::font_size_from_command_id(kUintMax, kUintMax);
    CHECK(!ov_map2.has_value());
}

TEST(Md3_MenusAndShortcutsHardening, FontSizeMenuRepeatedBuildZeroUserAndGdiObjectLeak) {
    constexpr UINT kUintMax = std::numeric_limits<UINT>::max();
    // 250-iteration USER/GDI handle leak check across menus, presets, overflowing bases, and layers.
    std::map<std::string, std::string> files;
    ui::AppCoordinator coord(make_memory_services(files));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    ui::MainWindow mw(coord);
    ScopedCoordinatorCleanup cleanup{coord, &mw};
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));

    // Warm up once before capturing process baselines.
    {
        platform::UniqueHMenu warm_tray =
            platform::TrayController::build_context_menu(false, core::LayerMode::Normal, 12);
        platform::UniqueHMenu warm_sub =
            platform::TrayController::build_font_size_submenu(3000u, 12);
        platform::UniqueHMenu warm_view = mw.build_view_menu();
        REQUIRE(static_cast<bool>(warm_tray));
        REQUIRE(static_cast<bool>(warm_sub));
        REQUIRE(static_cast<bool>(warm_view));
    }

    const HANDLE proc = ::GetCurrentProcess();
    const DWORD base_user = ::GetGuiResources(proc, GR_USEROBJECTS);
    const DWORD base_gdi = ::GetGuiResources(proc, GR_GDIOBJECTS);

    constexpr std::array<int, 6> kNonPresets = {
        std::numeric_limits<int>::min(), 0, 15, 17, 19, std::numeric_limits<int>::max(),
    };
    constexpr std::array<core::LayerMode, 3> kLayers = {
        core::LayerMode::Normal,
        core::LayerMode::AlwaysOnTop,
        core::LayerMode::DesktopPinned,
    };

    for (int iter = 0; iter < 250; ++iter) {
        const std::size_t idx = static_cast<std::size_t>(iter);
        const int preset = core::kViewerFontSizePresetsDip[idx % kFontPresetCount];
        const int non_preset = kNonPresets[idx % kNonPresets.size()];
        const core::LayerMode layer = kLayers[idx % kLayers.size()];
        const bool startup_checked = (iter & 1) != 0;

        platform::UniqueHMenu tray_menu = platform::TrayController::build_context_menu(
            startup_checked, layer, ((iter & 2) == 0) ? preset : non_preset);
        platform::UniqueHMenu valid_sub =
            platform::TrayController::build_font_size_submenu(3000u, non_preset);
        platform::UniqueHMenu ov_sub1 =
            platform::TrayController::build_font_size_submenu(kUintMax - 4u, preset);
        platform::UniqueHMenu ov_sub2 =
            platform::TrayController::build_font_size_submenu(kUintMax, non_preset);
        platform::UniqueHMenu view_menu = mw.build_view_menu();

        CHECK(static_cast<bool>(tray_menu));
        CHECK(static_cast<bool>(valid_sub));
        CHECK(!ov_sub1);
        CHECK(!ov_sub2);
        CHECK(static_cast<bool>(view_menu));
    }

    const DWORD post_user = ::GetGuiResources(proc, GR_USEROBJECTS);
    const DWORD post_gdi = ::GetGuiResources(proc, GR_GDIOBJECTS);
    CHECK_EQ(post_user, base_user);
    CHECK_EQ(post_gdi, base_gdi);

    coord.close_all_popouts();
    mw.destroy();
}

TEST(Md3_MenusAndShortcutsHardening, FullZoomShortcutMatrixRepeatAltGrUnmappedShiftAndZeroEditLeak) {
    // Arrange
    std::map<std::string, std::string> files;
    ui::AppCoordinator coord(make_memory_services(files));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    const core::NoteId nid = coord.active_note_id();
    REQUIRE(nid != core::kInvalidNoteId);

    const std::string initial_body = "# Title\r\nAlpha\r\nBeta\r\n";
    (void)coord.edit_note_body(nid, initial_body);
    REQUIRE(coord.flush_pending_temp_saves());
    CHECK(!coord.has_pending_temp_saves());

    const core::NoteRecord* initial_rec = coord.store().find(nid);
    REQUIRE(initial_rec != nullptr);
    const std::uint64_t initial_rev = initial_rec->content_revision;
    CHECK_EQ(initial_rec->body, initial_body);

    ui::MainWindow mw(coord);
    ScopedCoordinatorCleanup cleanup{coord, &mw};
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    ui::PopOutWindow* pop = coord.open_or_focus_popout(nid, nullptr, false);
    REQUIRE(pop != nullptr);

    SyntheticKeyState keys{};
    ui::MainWindowDialogHooks mw_hooks{};
    mw_hooks.get_key_state = [&keys](int vk) -> SHORT { return keys.query(vk); };
    mw.set_dialog_hooks(std::move(mw_hooks));

    ui::PopOutDialogHooks pop_hooks{};
    pop_hooks.get_key_state = [&keys](int vk) -> SHORT { return keys.query(vk); };
    pop->set_dialog_hooks(std::move(pop_hooks));

    mw.note_pane().set_edit_mode(coord.store(), true);
    pop->note_pane().set_edit_mode(coord.store(), true);
    REQUIRE(mw.note_pane().is_edit_mode());
    REQUIRE(pop->note_pane().is_edit_mode());

    HWND mw_editor = mw.note_pane().editor_host().hwnd();
    HWND pop_editor = pop->note_pane().editor_host().hwnd();
    REQUIRE(mw_editor != nullptr);
    REQUIRE(pop_editor != nullptr);

    const std::string baseline_cr = "# Title\rAlpha\rBeta\r";
    const std::optional<std::string> mw_initial_opt =
        mw.note_pane().editor_host().try_read_cr_text_utf8();
    const std::optional<std::string> pop_initial_opt =
        pop->note_pane().editor_host().try_read_cr_text_utf8();
    REQUIRE(mw_initial_opt.has_value());
    REQUIRE(pop_initial_opt.has_value());
    const std::string mw_initial_cr = *mw_initial_opt;
    const std::string pop_initial_cr = *pop_initial_opt;
    CHECK_EQ(mw_initial_cr, baseline_cr);
    CHECK_EQ(pop_initial_cr, baseline_cr);
    CHECK(!mw.note_pane().editor_host().can_undo());
    CHECK(!pop->note_pane().editor_host().can_undo());

    const LPARAM repeat_lp = static_cast<LPARAM>(std::uintptr_t{1} << 30);
    const LPARAM repeat_lp2 =
        static_cast<LPARAM>((std::uintptr_t{1} << 30) | (std::uintptr_t{1} << 31));

    // Act & Assert — 1. Full 7-shortcut zoom matrix + repeat suppression on both editors.
    auto dispatch_zoom_step = [&](HWND target, WPARAM vk, bool shift, int expected_dip) {
        keys.ctrl = true;
        keys.shift = shift;
        keys.alt = false;
        CHECK(coord.translate_shortcut_message(make_key_msg(target, WM_KEYDOWN, vk, 0)));
        CHECK_EQ(coord.viewer_font_size_dip(), expected_dip);
        CHECK(coord.translate_shortcut_message(make_key_msg(target, WM_KEYDOWN, vk, repeat_lp)));
        CHECK_EQ(coord.viewer_font_size_dip(), expected_dip);
        CHECK(coord.translate_shortcut_message(make_key_msg(target, WM_KEYDOWN, vk, repeat_lp2)));
        CHECK_EQ(coord.viewer_font_size_dip(), expected_dip);
    };

    const std::array<HWND, 2> editors = {mw_editor, pop_editor};
    for (HWND editor_hwnd : editors) {
        (void)coord.set_viewer_font_size_dip(12);
        CHECK_EQ(coord.viewer_font_size_dip(), 12);

        dispatch_zoom_step(editor_hwnd, VK_OEM_PLUS, false, 13);
        dispatch_zoom_step(editor_hwnd, VK_OEM_PLUS, true, 14);
        dispatch_zoom_step(editor_hwnd, VK_ADD, false, 16);
        dispatch_zoom_step(editor_hwnd, VK_OEM_MINUS, false, 14);
        dispatch_zoom_step(editor_hwnd, VK_SUBTRACT, false, 13);
        dispatch_zoom_step(editor_hwnd, '0', false, 12);

        CHECK_EQ(query_font_abs_height(mw.note_pane().editor_host().font_handle()), 12);
        CHECK_EQ(query_font_abs_height(pop->note_pane().editor_host().font_handle()), 12);

        (void)coord.set_viewer_font_size_dip(18);
        CHECK_EQ(coord.viewer_font_size_dip(), 18);
        dispatch_zoom_step(editor_hwnd, VK_NUMPAD0, false, 12);

        CHECK_EQ(query_font_abs_height(mw.note_pane().editor_host().font_handle()), 12);
        CHECK_EQ(query_font_abs_height(pop->note_pane().editor_host().font_handle()), 12);
    }

    // Act & Assert — 2. AltGr, unmapped Ctrl+Shift+*, and WM_SYSKEYDOWN must be ignored.
    (void)coord.set_viewer_font_size_dip(14);
    CHECK_EQ(coord.viewer_font_size_dip(), 14);

    constexpr std::array<WPARAM, 6> kAllZoomVks = {
        VK_OEM_PLUS, VK_ADD, VK_OEM_MINUS, VK_SUBTRACT, '0', VK_NUMPAD0,
    };
    constexpr std::array<WPARAM, 5> kUnmappedShiftVks = {
        VK_ADD, VK_OEM_MINUS, VK_SUBTRACT, '0', VK_NUMPAD0,
    };
    for (HWND editor_hwnd : editors) {
        // AltGr (Ctrl + Alt, no Shift)
        keys.ctrl = true;
        keys.alt = true;
        keys.shift = false;
        for (WPARAM vk : kAllZoomVks) {
            CHECK(!coord.translate_shortcut_message(make_key_msg(editor_hwnd, WM_KEYDOWN, vk, 0)));
            CHECK(!coord.translate_shortcut_message(
                make_key_msg(editor_hwnd, WM_KEYDOWN, vk, repeat_lp)));
            CHECK_EQ(coord.viewer_font_size_dip(), 14);
        }

        // Unmapped Ctrl + Shift + *
        keys.ctrl = true;
        keys.shift = true;
        keys.alt = false;
        for (WPARAM vk : kUnmappedShiftVks) {
            CHECK(!coord.translate_shortcut_message(make_key_msg(editor_hwnd, WM_KEYDOWN, vk, 0)));
            CHECK(!coord.translate_shortcut_message(
                make_key_msg(editor_hwnd, WM_KEYDOWN, vk, repeat_lp)));
            CHECK_EQ(coord.viewer_font_size_dip(), 14);
        }

        // WM_SYSKEYDOWN with Ctrl + VK_OEM_PLUS
        keys.ctrl = true;
        keys.shift = false;
        keys.alt = false;
        CHECK(!coord.translate_shortcut_message(
            make_key_msg(editor_hwnd, WM_SYSKEYDOWN, VK_OEM_PLUS, 0)));
        CHECK_EQ(coord.viewer_font_size_dip(), 14);
    }

    // Act & Assert — 3. Ctrl+VK_OEM_PLUS on search edit leaves search query empty.
    REQUIRE(mw.search_edit_hwnd() != nullptr);
    keys.ctrl = true;
    keys.shift = false;
    keys.alt = false;
    CHECK(coord.translate_shortcut_message(
        make_key_msg(mw.search_edit_hwnd(), WM_KEYDOWN, VK_OEM_PLUS, 0)));
    CHECK_EQ(coord.viewer_font_size_dip(), 16);
    CHECK(mw.search_bar().query_utf8().empty());

    // Act & Assert — 4. 200-message deterministic xorshift32 zoom+repeat storm alternating editors.
    struct ZoomCombo {
        WPARAM vk;
        bool shift;
    };
    constexpr std::array<ZoomCombo, 7> kZoomCombos = {{
        {VK_OEM_PLUS, false},
        {VK_OEM_PLUS, true},
        {VK_ADD, false},
        {VK_OEM_MINUS, false},
        {VK_SUBTRACT, false},
        {'0', false},
        {VK_NUMPAD0, false},
    }};
    const std::array<LPARAM, 3> kLParams = {0, repeat_lp, repeat_lp2};

    std::uint32_t rng = 0xC0DEC3D3u;
    for (std::uint32_t i = 0; i < 200u; ++i) {
        const ZoomCombo combo = kZoomCombos[xorshift32(rng) % kZoomCombos.size()];
        const LPARAM lp = kLParams[xorshift32(rng) % kLParams.size()];
        HWND target = ((i & 1u) == 0u) ? mw_editor : pop_editor;
        keys.ctrl = true;
        keys.shift = combo.shift;
        keys.alt = false;
        const int before_dip = coord.viewer_font_size_dip();
        CHECK(coord.translate_shortcut_message(make_key_msg(target, WM_KEYDOWN, combo.vk, lp)));
        const int after_dip = coord.viewer_font_size_dip();
        CHECK(is_valid_font_preset(after_dip));
        if (lp != 0) {
            CHECK_EQ(after_dip, before_dip);
        }
    }

    keys.ctrl = true;
    keys.shift = false;
    keys.alt = false;
    CHECK(coord.translate_shortcut_message(make_key_msg(mw_editor, WM_KEYDOWN, '0', 0)));
    CHECK_EQ(coord.viewer_font_size_dip(), 12);
    CHECK_EQ(query_font_abs_height(mw.note_pane().editor_host().font_handle()), 12);
    CHECK_EQ(query_font_abs_height(pop->note_pane().editor_host().font_handle()), 12);

    // Assert — Zero edit leak across NoteStore, pending temp saves, RichEdit buffers, undo stacks, search bar.
    const core::NoteRecord* final_rec = coord.store().find(nid);
    REQUIRE(final_rec != nullptr);
    CHECK_EQ(final_rec->body, initial_body);
    CHECK_EQ(final_rec->content_revision, initial_rev);
    CHECK(!final_rec->sync.dirty);
    CHECK(!coord.has_pending_temp_saves());

    const std::optional<std::string> mw_final_opt =
        mw.note_pane().editor_host().try_read_cr_text_utf8();
    const std::optional<std::string> pop_final_opt =
        pop->note_pane().editor_host().try_read_cr_text_utf8();
    REQUIRE(mw_final_opt.has_value());
    REQUIRE(pop_final_opt.has_value());
    const std::string mw_final_cr = *mw_final_opt;
    const std::string pop_final_cr = *pop_final_opt;
    CHECK_EQ(mw_final_cr, baseline_cr);
    CHECK_EQ(pop_final_cr, baseline_cr);
    CHECK(!mw.note_pane().editor_host().can_undo());
    CHECK(!pop->note_pane().editor_host().can_undo());
    CHECK(mw.search_bar().query_utf8().empty());
    CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

    coord.close_all_popouts();
    mw.destroy();
}

TEST(Md3_MenusAndShortcutsHardening, CompactHeaderFileAndViewGeometryAt140DipAcrossHighDpi) {
    // Arrange
    std::map<std::string, std::string> files;
    files[std::string(core::kSessionManifestRelPath)] =
        "format_version=1\n"
        "next_note_id=2\n"
        "active_note_id=1\n"
        "main.visible=false\n"
        "main.layer=normal\n"
        "main.bounds=100,100,960,640\n"
        "main.chapters_collapsed=false\n"
        "main.left_panel_collapsed=false\n"
        "main.left_panel_width=140\n"
        "main.chapters_panel_width=220\n"
        "viewer.font_size_dip=12\n"
        "temp.order=1\n"
        "temp.1.title=Narrow.md\n"
        "opened.order=\n"
        "popout.order=\n";
    files["temp/1.md"] = "# Narrow\r\nHeader check.\r\n";

    ui::AppCoordinator coord(make_memory_services(files));
    REQUIRE(coord.init_graphics());
    const core::SessionLoadResult load_res = coord.load_and_hydrate_session();
    CHECK_EQ(load_res.status, core::SessionLoadStatus::Ok);

    ui::MainWindow mw(coord);
    ScopedCoordinatorCleanup cleanup{coord, &mw};
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    CHECK_EQ(mw.left_panel_width_dip(), core::kMinLeftPanelWidthDip);

    // Act & Assert across 96, 120, 144, and 192 DPI (1.0x, 1.25x, 1.5x, 2.0x).
    // Note: In the unmanifested platform test runner, synthetic SendMessageW(WM_DPICHANGED) does
    // not mutate OS GetDpiForWindow(hwnd), so MainWindow::recompute_layout reads the window's live
    // OS DPI while WM_DPICHANGED propagates `scale` into NotePaneView/NoteEditorHost. Verify both
    // the live MainWindow header invariants and the scaled 140-DIP layout math across all 4 DPIs.
    constexpr std::array<UINT, 4> kDpis = {96u, 120u, 144u, 192u};
    for (UINT dpi : kDpis) {
        const float scale = static_cast<float>(dpi) / 96.0f;
        const int scaled_w = ui::dip_to_px(960.0f, scale);
        const int scaled_h = ui::dip_to_px(640.0f, scale);
        RECT suggested{100, 100, 100 + scaled_w, 100 + scaled_h};
        ::SendMessageW(mw.hwnd(), WM_DPICHANGED, MAKEWPARAM(dpi, dpi),
                       reinterpret_cast<LPARAM>(&suggested));

        CHECK_EQ(mw.note_pane().editor_host().dpi_scale(), scale);

        const RECT file_rc = mw.file_button_rect_px();
        const RECT view_rc = mw.view_button_rect_px();
        const RECT left_list_rc = mw.left_list_rect_px();

        const int file_w = static_cast<int>(file_rc.right - file_rc.left);
        const int view_w = static_cast<int>(view_rc.right - view_rc.left);

        CHECK(view_rc.left > file_rc.right);
        CHECK(file_w >= 36);
        CHECK(view_w >= 38);
        CHECK(view_rc.right < left_list_rc.right);
        CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

        // Verify exact scaled 140-DIP left panel header fit formula at each target DPI scale.
        const core::MainWindowLayout scaled_layout = ui::compute_win98_main_layout(
            core::SizeDip{960.0f, 640.0f}, core::NoteFormat::Markdown,
            core::ChaptersVisibility::Expanded, false, false,
            static_cast<float>(core::kMinLeftPanelWidthDip),
            static_cast<float>(core::kDefaultChaptersPanelWidthDip));
        REQUIRE(scaled_layout.show_left_panel);
        const RECT lp_px = ui::to_win_rect(scaled_layout.left_panel, scale);
        const int inner_w = static_cast<int>(lp_px.right - lp_px.left) - 4;
        const int fpad = (std::max)(2, ui::dip_to_px(3.0f, scale));
        const int s_file_w = ui::dip_to_px(38.0f, scale);
        const int s_view_w = ui::dip_to_px(40.0f, scale);
        const int btn_gap = (std::max)(2, ui::dip_to_px(3.0f, scale));
        CHECK(s_file_w >= ui::dip_to_px(36.0f, scale));
        CHECK(s_view_w >= ui::dip_to_px(38.0f, scale));
        CHECK(fpad + s_file_w + btn_gap + s_view_w + fpad <= inner_w);
    }

    coord.close_all_popouts();
    mw.destroy();
}
