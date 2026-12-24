#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/TrayController.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MainWindow.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/NoteEditorHost.hpp"
#include "ui/NotePaneView.hpp"
#include "ui/PopOutWindow.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <richedit.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pin_notes::core::LayerMode;
using pin_notes::core::NoteFormat;
using pin_notes::core::NoteId;
using pin_notes::core::NoteRecord;
using pin_notes::core::NoteStore;
using pin_notes::core::ParsedDocument;
using pin_notes::core::RectDip;
using pin_notes::core::kDefaultViewerFontSizeDip;
using pin_notes::core::kMinLeftPanelWidthDip;
using pin_notes::core::kViewerFontSizePresetsDip;
using pin_notes::core::parse_markdown;
using pin_notes::platform::TrayController;
using pin_notes::platform::TrayMenuAction;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueHMenu;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::platform::make_session_io;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::create_d2d_factory;
using pin_notes::test_platform::create_dwrite_factory;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::ChapterRowLayout;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::FontLoader;
using pin_notes::ui::MainWindow;
using pin_notes::ui::MainWindowDialogHooks;
using pin_notes::ui::MarkdownRenderer;
using pin_notes::ui::NoteEditorHost;
using pin_notes::ui::NotePaneView;
using pin_notes::ui::PopOutDialogHooks;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::Theme;
using pin_notes::ui::ViewLayout;
using pin_notes::ui::create_dc_render_target;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::kMinBaseBodyFontDip;

CoordinatorServices make_headless_services(const std::wstring& appdata_dir) {
    CoordinatorServices svc{};
    svc.session_io = make_session_io(appdata_dir);
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\Test\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    svc.open_hyperlink = [](std::string_view) { return true; };
    return svc;
}

float query_font_size(IDWriteTextLayout* layout, UINT32 pos) noexcept {
    FLOAT sz = 0.0f;
    if (layout == nullptr || FAILED(layout->GetFontSize(pos, &sz, nullptr))) {
        return -1.0f;
    }
    return static_cast<float>(sz);
}

int query_hfont_abs_height(HFONT font) noexcept {
    if (font == nullptr) {
        return 0;
    }
    LOGFONTW lf{};
    if (::GetObjectW(font, sizeof(lf), &lf) != static_cast<int>(sizeof(lf))) {
        return 0;
    }
    return std::abs(static_cast<int>(lf.lfHeight));
}

struct MenuItemSnap {
    bool ok = false;
    UINT id = 0;
    UINT ftype = 0;
    UINT fstate = 0;
    HMENU submenu = nullptr;
    std::wstring text;
};

MenuItemSnap inspect_menu_item(HMENU menu, UINT pos) {
    MenuItemSnap snap{};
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
    int width = 0;
    int height = 0;
    UniqueMemoryDc dc{};
    UniqueGdiObject<HBITMAP> bmp{};
    HGDIOBJ old_bmp = nullptr;
    const std::uint8_t* pixels = nullptr;

    OffscreenDib(int w, int h) noexcept : width(w), height(h) {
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
        pixels = static_cast<const std::uint8_t*>(bits);
        old_bmp = ::SelectObject(dc.get(), bmp.get());
    }

    ~OffscreenDib() noexcept {
        if (dc && old_bmp != nullptr) {
            ::SelectObject(dc.get(), old_bmp);
        }
    }

    bool valid() const noexcept { return dc && bmp && pixels != nullptr && old_bmp != nullptr; }
};

void verify_font_size_submenu(pin_notes::test::TestContext& _ctx,
                              HMENU sub,
                              UINT base_cmd_id,
                              int expected_active_dip) {
    REQUIRE(sub != nullptr);
    CHECK_EQ(::GetMenuItemCount(sub), 6);

    constexpr std::array<std::wstring_view, 6> kLabels = {
        L"12px (Default)", L"13px", L"14px", L"16px", L"18px", L"20px",
    };

    for (UINT i = 0; i < 6; ++i) {
        const MenuItemSnap item = inspect_menu_item(sub, i);
        REQUIRE(item.ok);
        CHECK_EQ(item.id, base_cmd_id + i);
        CHECK(item.text == kLabels[i]);
        const bool expect_checked = (kViewerFontSizePresetsDip[i] == expected_active_dip);
        CHECK_EQ((item.fstate & MFS_CHECKED) != 0, expect_checked);
        if (expect_checked) {
            CHECK((item.ftype & MFT_RADIOCHECK) != 0);
        }
    }
}

}  // namespace

TEST(Md3_Typography, Default12pxScaleProportionalHeadingsInlineCodeAndCheckboxes) {
    const Theme& theme = default_win98_theme();
    CHECK_EQ(kMinBaseBodyFontDip, 12.0f);
    CHECK_EQ(theme.typography.base_body_dip, 12.0f);
    CHECK_EQ(theme.typography.code_dip, 12.0f);
    CHECK_EQ(theme.typography.inline_code_dip, 11.0f);
    CHECK_EQ(theme.typography.ui_chrome_dip, 12.0f);

    constexpr std::array<float, 6> kHeadingsAt12 = {18.0f, 16.0f, 14.0f, 13.0f, 12.0f, 12.0f};
    for (std::size_t i = 0; i < 6; ++i) {
        CHECK_EQ(theme.typography.heading_dips[i], kHeadingsAt12[i]);
        CHECK_EQ(theme.typography.heading_dip(static_cast<int>(i + 1u)), kHeadingsAt12[i]);
    }

    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    CHECK_EQ(fonts.base_body_font_dip(), 12.0f);

    const MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    constexpr std::string_view kMd =
        "# H1 `c1`\n\n"
        "## H2\n\n"
        "### H3\n\n"
        "#### H4\n\n"
        "##### H5\n\n"
        "###### H6\n\n"
        "Body `code` text\n\n"
        "- [ ] Task item\n\n"
        "```cpp\n"
        "int x = 1;\n"
        "```\n";
    const ParsedDocument doc = parse_markdown(kMd, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 9u);

    // 1. At 12px default baseline.
    {
        const ViewLayout l12 = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 600.0f);
        REQUIRE(l12.blocks.size() == 9u);
        for (std::size_t i = 0; i < 6; ++i) {
            CHECK_EQ(query_font_size(l12.blocks[i].text_layout.get(), 0u), kHeadingsAt12[i]);
        }
        // H1 inline code: max(11.0, 18.0 * 0.875 = 15.75) = 15.75f.
        CHECK_EQ(query_font_size(l12.blocks[0].text_layout.get(), 3u), 15.75f);
        // Body and inline code at 12px.
        CHECK_EQ(query_font_size(l12.blocks[6].text_layout.get(), 0u), 12.0f);
        CHECK_EQ(query_font_size(l12.blocks[6].text_layout.get(), 5u), 11.0f);
        // Fenced code at 12px.
        CHECK_EQ(query_font_size(l12.blocks[8].text_layout.get(), 0u), 12.0f);
        // Task checkbox at 12px.
        REQUIRE(l12.checkbox_targets.size() == 1u);
        CHECK_EQ(l12.checkbox_targets[0].rect.width, 12.0f);
        CHECK_EQ(l12.checkbox_targets[0].rect.height, 12.0f);
    }

    // 2. Proportional scaling at 16px (exact 24/21/19/17/16/16 headings, 14px inline code, 14px checkbox).
    {
        fonts.set_base_body_font_dip(16.0f);
        const ViewLayout l16 = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 600.0f);
        REQUIRE(l16.blocks.size() == 9u);
        constexpr std::array<float, 6> kHeadingsAt16 = {24.0f, 21.0f, 19.0f, 17.0f, 16.0f, 16.0f};
        for (std::size_t i = 0; i < 6; ++i) {
            CHECK_EQ(query_font_size(l16.blocks[i].text_layout.get(), 0u), kHeadingsAt16[i]);
        }
        CHECK_EQ(query_font_size(l16.blocks[0].text_layout.get(), 3u), 21.0f);
        CHECK_EQ(query_font_size(l16.blocks[6].text_layout.get(), 0u), 16.0f);
        CHECK_EQ(query_font_size(l16.blocks[6].text_layout.get(), 5u), 14.0f);
        CHECK_EQ(query_font_size(l16.blocks[8].text_layout.get(), 0u), 16.0f);
        REQUIRE(l16.checkbox_targets.size() == 1u);
        CHECK_EQ(l16.checkbox_targets[0].rect.width, 14.0f);
        CHECK_EQ(l16.checkbox_targets[0].rect.height, 14.0f);
    }

    // 3. Checkbox scaling across all 6 presets (12->12, 13->12, 14->13, 16->14, 18->16, 20->18).
    constexpr std::array<std::pair<int, float>, 6> kCheckboxExpectations = {{
        {12, 12.0f},
        {13, 12.0f},
        {14, 13.0f},
        {16, 14.0f},
        {18, 16.0f},
        {20, 18.0f},
    }};
    for (const auto& [preset_dip, expected_cb] : kCheckboxExpectations) {
        fonts.set_base_body_font_dip(static_cast<float>(preset_dip));
        const ViewLayout l = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 600.0f);
        REQUIRE(l.checkbox_targets.size() == 1u);
        CHECK_EQ(l.checkbox_targets[0].rect.width, expected_cb);
        CHECK_EQ(l.checkbox_targets[0].rect.height, expected_cb);
        CHECK_EQ(query_font_size(l.blocks[6].text_layout.get(), 0u),
                 static_cast<float>(preset_dip));
    }

    // 4. Shrinking back down from 20px -> 12px must NOT ratchet upward.
    fonts.set_base_body_font_dip(12.0f);
    {
        const ViewLayout l_back = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 600.0f);
        REQUIRE(l_back.blocks.size() == 9u);
        CHECK_EQ(query_font_size(l_back.blocks[0].text_layout.get(), 0u), 18.0f);
        CHECK_EQ(query_font_size(l_back.blocks[6].text_layout.get(), 0u), 12.0f);
        CHECK_EQ(query_font_size(l_back.blocks[6].text_layout.get(), 5u), 11.0f);
        CHECK_EQ(l_back.checkbox_targets[0].rect.width, 12.0f);
    }

    // 5. Custom Theme (base_body_dip=16, heading_dips={24..16}) must NOT double-scale.
    {
        Theme custom = default_win98_theme();
        custom.typography.base_body_dip = 16.0f;
        custom.typography.code_dip = 16.0f;
        custom.typography.inline_code_dip = 14.0f;
        custom.typography.heading_dips = {24.0f, 20.0f, 18.0f, 17.0f, 16.0f, 16.0f};
        fonts.set_base_body_font_dip(12.0f);
        const MarkdownRenderer custom_renderer(dwrite.get(), &fonts, &custom);
        const ViewLayout l_custom =
            custom_renderer.build_layout(doc, NoteFormat::Markdown, kMd, 600.0f);
        REQUIRE(l_custom.blocks.size() == 9u);
        CHECK_EQ(query_font_size(l_custom.blocks[0].text_layout.get(), 0u), 24.0f);
        CHECK_EQ(query_font_size(l_custom.blocks[1].text_layout.get(), 0u), 20.0f);
        CHECK_EQ(query_font_size(l_custom.blocks[6].text_layout.get(), 0u), 16.0f);
    }
}

TEST(Md3_EditorRefresh, RefreshFontUpdatesLiveWithoutRatchetOrFalseDirty) {
    ScopedHiddenWindow parent(L"Md3EditorHostParent");
    REQUIRE(parent.hwnd() != nullptr);

    FontLoader fonts{};
    fonts.set_base_body_font_dip(12.0f);

    NoteEditorHost editor{};
    REQUIRE(editor.create(parent.hwnd(), &fonts, &default_win98_theme(), 1.0f));
    editor.set_bounds(RECT{0, 0, 500, 300});

    int edit_cb_count = 0;
    editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
        ++edit_cb_count;
        return static_cast<std::uint64_t>(edit_cb_count + 1);
    });

    NoteRecord rec{};
    rec.id = 1;
    rec.title = "Doc.md";
    rec.body = "Hello World\r\nSecond Line";
    rec.content_revision = 1;
    REQUIRE(editor.load_note(rec));

    // Make a real user edit via EM_REPLACESEL so undo stack is populated.
    CHARRANGE end_sel{5, 5};
    ::SendMessageW(editor.hwnd(), EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&end_sel));
    ::SendMessageW(editor.hwnd(), EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L" There"));
    REQUIRE(editor.can_undo());

    CHARRANGE kept_sel{2, 9};
    ::SendMessageW(editor.hwnd(), EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&kept_sel));

    const int h_12 = query_hfont_abs_height(editor.font_handle());
    CHECK_EQ(h_12, 12);
    const int edits_before = edit_cb_count;

    // Scale up to 18px and refresh.
    fonts.set_base_body_font_dip(18.0f);
    editor.refresh_font();
    CHECK_EQ(query_hfont_abs_height(editor.font_handle()), 18);
    CHECK_EQ(edit_cb_count, edits_before);
    CHECK(editor.can_undo());
    CHARRANGE after_up{};
    ::SendMessageW(editor.hwnd(), EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&after_up));
    CHECK_EQ(after_up.cpMin, kept_sel.cpMin);
    CHECK_EQ(after_up.cpMax, kept_sel.cpMax);

    // Scale back down to 12px (zero upward ratchet!).
    fonts.set_base_body_font_dip(12.0f);
    editor.refresh_font();
    CHECK_EQ(query_hfont_abs_height(editor.font_handle()), 12);
    CHECK_EQ(edit_cb_count, edits_before);
    CHECK(editor.can_undo());
    CHARRANGE after_down{};
    ::SendMessageW(editor.hwnd(), EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&after_down));
    CHECK_EQ(after_down.cpMin, kept_sel.cpMin);
    CHECK_EQ(after_down.cpMax, kept_sel.cpMax);
}

TEST(Md3_MenusAndShortcuts, TraySubmenuMainHeaderViewMenuLiveFanOutAndZoomShortcuts) {
    // 1. TrayController font size command mapping & submenu radio checks.
    CHECK_EQ(TrayController::kMenuCmdFontSizeBase, UINT{1010});
    CHECK_EQ(TrayController::action_from_command_id(1007), TrayMenuAction::None);
    for (UINT i = 0; i < 6; ++i) {
        const UINT cmd = TrayController::kMenuCmdFontSizeBase + i;
        CHECK_EQ(TrayController::action_from_command_id(cmd), TrayMenuAction::SetViewerFontSize);
        const auto dip = TrayController::font_size_from_command_id(cmd);
        REQUIRE(dip.has_value());
        CHECK_EQ(*dip, kViewerFontSizePresetsDip[i]);
    }
    CHECK(!TrayController::font_size_from_command_id(1009).has_value());
    CHECK(!TrayController::font_size_from_command_id(1016).has_value());

    for (const int preset : kViewerFontSizePresetsDip) {
        UniqueHMenu sub = TrayController::build_font_size_submenu(3000u, preset);
        verify_font_size_submenu(_ctx, sub.get(), 3000u, preset);

        UniqueHMenu tray_menu = TrayController::build_context_menu(true, LayerMode::Normal, preset);
        REQUIRE(static_cast<bool>(tray_menu));
        CHECK_EQ(::GetMenuItemCount(tray_menu.get()), 6);

        const MenuItemSnap view_item = inspect_menu_item(tray_menu.get(), 2);
        REQUIRE(view_item.ok);
        CHECK(view_item.text == L"View");
        REQUIRE(view_item.submenu != nullptr);
        CHECK_EQ(::GetMenuItemCount(view_item.submenu), 1);

        const MenuItemSnap font_item = inspect_menu_item(view_item.submenu, 0);
        REQUIRE(font_item.ok);
        CHECK(font_item.text == L"Font Size");
        verify_font_size_submenu(_ctx, font_item.submenu, TrayController::kMenuCmdFontSizeBase,
                                 preset);
    }

    // 2. End-to-end AppCoordinator + hidden MainWindow + live PopOutWindow fan-out & persistence.
    ScopedTempDir tmp(L"Md3MenusShortcuts");
    REQUIRE(!tmp.path().empty());

    {
        AppCoordinator coord(make_headless_services(tmp.path()));
        REQUIRE(coord.init_graphics());
        (void)coord.load_and_hydrate_session();
        CHECK_EQ(coord.viewer_font_size_dip(), 12);

        const NoteId nid = coord.active_note_id();
        REQUIRE(nid != pin_notes::core::kInvalidNoteId);
        (void)coord.edit_note_body(nid, "# Heading\r\n\r\nBody text\r\n");

        MainWindow mw(coord);
        bool ctrl_down = false;
        bool shift_down = false;
        MainWindowDialogHooks mw_hooks{};
        mw_hooks.get_key_state = [&](int vk) -> SHORT {
            if (vk == VK_CONTROL) {
                return ctrl_down ? static_cast<SHORT>(0x8000) : 0;
            }
            if (vk == VK_SHIFT) {
                return shift_down ? static_cast<SHORT>(0x8000) : 0;
            }
            return 0;
        };
        mw.set_dialog_hooks(std::move(mw_hooks));
        REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
        REQUIRE(mw.hwnd() != nullptr);
        CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

        // File + View buttons fit side-by-side cleanly inside left header even at 140 DIP min width.
        const RECT file_rc = mw.file_button_rect_px();
        const RECT view_rc = mw.view_button_rect_px();
        CHECK(file_rc.right > file_rc.left);
        CHECK(view_rc.right > view_rc.left);
        CHECK(view_rc.left >= file_rc.right);

        {
            ScopedTempDir tmp_narrow(L"Md3MinLeftHeader");
            REQUIRE(!tmp_narrow.path().empty());
            const auto narrow_io = make_session_io(tmp_narrow.path());
            REQUIRE(narrow_io.write_atomic(
                "session.ini",
                "format_version=1\n"
                "next_note_id=2\n"
                "active_note_id=1\n"
                "main.left_panel_width=140\n"
                "temp.order=1\n"
                "temp.1.title=Narrow.md\n"));
            REQUIRE(narrow_io.write_atomic("temp/1.md", "# Narrow\r\n"));

            AppCoordinator narrow_coord(make_headless_services(tmp_narrow.path()));
            REQUIRE(narrow_coord.init_graphics());
            (void)narrow_coord.load_and_hydrate_session();
            MainWindow narrow_mw(narrow_coord);
            REQUIRE(narrow_mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
            CHECK_EQ(narrow_mw.left_panel_width_dip(), kMinLeftPanelWidthDip);
            const RECT nf = narrow_mw.file_button_rect_px();
            const RECT nv = narrow_mw.view_button_rect_px();
            CHECK(nf.right - nf.left >= 36);
            CHECK(nv.right - nv.left >= 38);
            CHECK(nv.left > nf.right);
            CHECK(nv.right < narrow_mw.left_list_rect_px().right);
            narrow_mw.destroy();
        }

        // Verify MainWindow View -> Font Size popup menu builder.
        {
            UniqueHMenu view_menu = mw.build_view_menu();
            REQUIRE(static_cast<bool>(view_menu));
            CHECK_EQ(::GetMenuItemCount(view_menu.get()), 1);
            const MenuItemSnap font_item = inspect_menu_item(view_menu.get(), 0);
            REQUIRE(font_item.ok);
            CHECK(font_item.text == L"Font Size");
            REQUIRE(font_item.submenu != nullptr);
            CHECK_EQ(::GetMenuItemCount(font_item.submenu), 6);
        }

        // Open a hidden PopOutWindow on the same note.
        PopOutWindow* pop = coord.open_or_focus_popout(nid, nullptr, /*show_window=*/false);
        REQUIRE(pop != nullptr);
        PopOutDialogHooks pop_hooks{};
        pop_hooks.get_key_state = [&](int vk) -> SHORT {
            if (vk == VK_CONTROL) {
                return ctrl_down ? static_cast<SHORT>(0x8000) : 0;
            }
            if (vk == VK_SHIFT) {
                return shift_down ? static_cast<SHORT>(0x8000) : 0;
            }
            return 0;
        };
        pop->set_dialog_hooks(std::move(pop_hooks));

        // Ensure both are in View Mode and paint/build layout once at 12px.
        mw.note_pane().set_edit_mode(coord.store(), false);
        pop->note_pane().set_edit_mode(coord.store(), false);
        OffscreenDib dib(960, 640);
        REQUIRE(dib.valid());
        mw.paint_to_dc(dib.dc.get());
        pop->paint_to_dc(dib.dc.get());

        REQUIRE(mw.note_pane().view_layout().blocks.size() >= 2u);
        REQUIRE(pop->note_pane().view_layout().blocks.size() >= 2u);
        CHECK_EQ(query_font_size(mw.note_pane().view_layout().blocks[1].text_layout.get(), 0u),
                 12.0f);
        CHECK_EQ(query_font_size(pop->note_pane().view_layout().blocks[1].text_layout.get(), 0u),
                 12.0f);

        // Live mutation via coordinator fans out silently to hidden MainWindow (stays hidden!) & PopOut.
        CHECK(coord.set_viewer_font_size_dip(16));
        CHECK_EQ(coord.viewer_font_size_dip(), 16);
        CHECK(::IsWindowVisible(mw.hwnd()) == FALSE);

        mw.paint_to_dc(dib.dc.get());
        pop->paint_to_dc(dib.dc.get());
        CHECK_EQ(query_font_size(mw.note_pane().view_layout().blocks[1].text_layout.get(), 0u),
                 16.0f);
        CHECK_EQ(query_font_size(pop->note_pane().view_layout().blocks[1].text_layout.get(), 0u),
                 16.0f);
        CHECK_EQ(query_hfont_abs_height(mw.note_pane().editor_host().font_handle()), 16);
        CHECK_EQ(query_hfont_abs_height(pop->note_pane().editor_host().font_handle()), 16);

        // Zoom shortcuts through pre-RICHEDIT50W translate_shortcut_message (both MainWindow & PopOut).
        ctrl_down = true;
        shift_down = false;
        const MSG zoom_in_mw{mw.note_pane().editor_host().hwnd(), WM_KEYDOWN, VK_OEM_PLUS, 0, 0,
                             POINT{0, 0}};
        CHECK(coord.translate_shortcut_message(zoom_in_mw));
        CHECK_EQ(coord.viewer_font_size_dip(), 18);

        // Key-repeat (bit 30) on zoom shortcut MUST be swallowed (return true) without stepping again!
        const LPARAM repeat_lparam = static_cast<LPARAM>(std::uintptr_t{1} << 30);
        const MSG zoom_in_repeat{mw.note_pane().editor_host().hwnd(), WM_KEYDOWN, VK_OEM_PLUS,
                                 repeat_lparam, 0, POINT{0, 0}};
        CHECK(coord.translate_shortcut_message(zoom_in_repeat));
        CHECK_EQ(coord.viewer_font_size_dip(), 18);

        // Ctrl+Shift+= from PopOut steps up to 20.
        shift_down = true;
        const MSG zoom_in_shift_pop{pop->note_pane().editor_host().hwnd(), WM_KEYDOWN, VK_OEM_PLUS,
                                    0, 0, POINT{0, 0}};
        CHECK(coord.translate_shortcut_message(zoom_in_shift_pop));
        CHECK_EQ(coord.viewer_font_size_dip(), 20);

        // Repeat on PopOut zoom shortcut is also swallowed.
        const MSG zoom_in_shift_pop_rep{pop->note_pane().editor_host().hwnd(), WM_KEYDOWN,
                                        VK_OEM_PLUS, repeat_lparam, 0, POINT{0, 0}};
        CHECK(coord.translate_shortcut_message(zoom_in_shift_pop_rep));
        CHECK_EQ(coord.viewer_font_size_dip(), 20);

        // Ctrl+- from PopOut steps down to 18.
        shift_down = false;
        const MSG zoom_out_pop{pop->note_pane().editor_host().hwnd(), WM_KEYDOWN, VK_OEM_MINUS, 0,
                               0, POINT{0, 0}};
        CHECK(coord.translate_shortcut_message(zoom_out_pop));
        CHECK_EQ(coord.viewer_font_size_dip(), 18);

        // Ctrl+Subtract steps down to 16; Ctrl+Add steps back to 18.
        CHECK(mw.handle_shortcut(VK_SUBTRACT, true, false));
        CHECK_EQ(coord.viewer_font_size_dip(), 16);
        CHECK(pop->handle_shortcut(VK_ADD, true, false));
        CHECK_EQ(coord.viewer_font_size_dip(), 18);

        // Ctrl+0 resets to 12; Ctrl+Numpad0 also resets to 12.
        CHECK(mw.handle_shortcut('0', true, false));
        CHECK_EQ(coord.viewer_font_size_dip(), 12);
        CHECK(coord.set_viewer_font_size_dip(18));
        CHECK(pop->handle_shortcut(VK_NUMPAD0, true, false));
        CHECK_EQ(coord.viewer_font_size_dip(), 12);

        // Persist 18px for reload verification.
        CHECK(coord.set_viewer_font_size_dip(18));
        const auto ini = make_session_io(tmp.path()).read_bytes("session.ini");
        REQUIRE(ini.has_value());
        CHECK(ini->find("viewer.font_size_dip=18\n") != std::string::npos);

        coord.close_all_popouts();
        mw.destroy();
    }

    // 3. Reload into fresh AppCoordinator restores 18px cleanly.
    {
        AppCoordinator coord2(make_headless_services(tmp.path()));
        REQUIRE(coord2.init_graphics());
        (void)coord2.load_and_hydrate_session();
        CHECK_EQ(coord2.viewer_font_size_dip(), 18);
        CHECK_EQ(coord2.font_loader().base_body_font_dip(), 18.0f);
    }
}

TEST(Md3_ChaptersWrap, SoftWrappedIndentedChaptersHitTestScrollAndSplitterSync) {
    ScopedHiddenWindow host(L"Md3ChaptersWrapHost");
    REQUIRE(host.hwnd() != nullptr);

    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));

    NoteStore store{};
    const NoteId nid = store.create_temporary_note();
    REQUIRE(nid != pin_notes::core::kInvalidNoteId);

    std::string body =
        "# Short H1\r\n\r\n"
        "Paragraph 1\r\n\r\n"
        "## Very Long Heading Two That Must Soft Wrap Across Multiple Lines In A Narrow Chapters Panel\r\n\r\n"
        "Paragraph 2\r\n\r\n"
        "###### Deep Level Six Heading With SuperLongUnbreakableTokenABCDEFGHIJKLMNOPQRSTUVWXYZ1234567890 And %s %n 100% & Text\r\n\r\n";
    for (int i = 0; i < 18; ++i) {
        body += "### Filler Chapter Heading Number " + std::to_string(i + 1) +
                " With Extra Words For Scrolling\r\n\r\nFiller paragraph body text.\r\n\r\n";
    }
    REQUIRE(store.update_body(nid, body));

    NotePaneView pane{};
    REQUIRE(pane.create(host.hwnd(), dwrite.get(), &fonts, &default_win98_theme(), 1.0f));
    pane.bind_note(store, nid);
    pane.set_edit_mode(store, false);

    // Narrow 140 DIP chapters panel (minimum allowed width).
    const RectDip middle_rect{0.0f, 0.0f, 500.0f, 300.0f};
    const RectDip narrow_chapters{503.0f, 0.0f, 140.0f, 300.0f};
    (void)pane.update_layout(store, middle_rect, narrow_chapters, true, 1.0f);

    const auto& rows = pane.chapter_row_layouts();
    REQUIRE(rows.size() == std::size_t{21});

    // 1. Short H1 vs wrapped long H2 vs deep H6.
    CHECK_EQ(rows[0].heading_level, 1);
    CHECK_EQ(rows[1].heading_level, 2);
    CHECK_EQ(rows[2].heading_level, 6);
    CHECK(rows[1].height_px > rows[0].height_px);
    CHECK(rows[2].height_px > rows[0].height_px);

    // Indentation preserves hierarchy and deep H6 retains usable text width even at 140 DIP.
    CHECK(rows[0].text_left_px < rows[1].text_left_px);
    CHECK(rows[1].text_left_px < rows[2].text_left_px);
    CHECK(rows[2].text_right_px - rows[2].text_left_px >= 48);

    // Rows are contiguous and strictly ordered.
    for (std::size_t i = 1; i < rows.size(); ++i) {
        CHECK_EQ(rows[i].top_px, rows[i - 1].top_px + rows[i - 1].height_px);
        CHECK(rows[i].height_px > 0);
    }

    // 2. Clicking both the first line and wrapped bottom line of H2 jumps to H2 accurately.
    const auto h2_expected_y = pin_notes::ui::heading_scroll_y(pane.view_layout(), 1u);
    const auto h6_expected_y = pin_notes::ui::heading_scroll_y(pane.view_layout(), 2u);
    REQUIRE(h2_expected_y.has_value());
    REQUIRE(h6_expected_y.has_value());

    // Chapters list inner top is chapters_panel.top (0) + 2px bevel + 24px header = 26px.
    const int list_top_px = 26;
    const int click_x_px = 503 + 30;

    // Click near bottom line of wrapped H2.
    const int h2_bottom_line_y = list_top_px + rows[1].top_px + rows[1].height_px - 3;
    CHECK(pane.handle_lbutton_down(store, click_x_px, h2_bottom_line_y));
    CHECK(std::fabs(pane.view_scroll_y_dip() - *h2_expected_y) < 1.0f);

    // Click top of H6 right below wrapped H2.
    const int h6_top_line_y = list_top_px + rows[2].top_px + 3;
    CHECK(pane.handle_lbutton_down(store, click_x_px, h6_top_line_y));
    CHECK(std::fabs(pane.view_scroll_y_dip() - *h6_expected_y) < 1.0f);

    // 3. Scrolling chapters list reaches deep items and stays clamped cleanly.
    pane.scroll_chapters_by(100000.0f);
    const float max_chap_scroll = pane.chapters_scroll_y_dip();
    CHECK(max_chap_scroll > 0.0f);

    // Paint populated + adversarial heading strings into offscreen DIB without error.
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    OffscreenDib dib(700, 320);
    REQUIRE(dib.valid());
    CHECK(SUCCEEDED(pane.paint(dib.dc.get(), rt.get(), store)));

    // 4. Live splitter drag (rebuild_view_layout == false) widens chapters panel and reflows rows.
    const int h2_narrow_h = rows[1].height_px;
    const RectDip wide_chapters{363.0f, 0.0f, 380.0f, 300.0f};
    (void)pane.update_layout(store, RectDip{0.0f, 0.0f, 360.0f, 300.0f}, wide_chapters, true, 1.0f,
                             nullptr, /*rebuild_view_layout=*/false);
    REQUIRE(pane.chapter_row_layouts().size() == std::size_t{21});
    CHECK(pane.chapter_row_layouts()[1].height_px < h2_narrow_h);
    CHECK(SUCCEEDED(pane.paint(dib.dc.get(), rt.get(), store)));

    // 5. Empty-headings note paints cleanly and clears chapter rows.
    const NoteId empty_nid = store.create_temporary_note();
    REQUIRE(store.update_body(empty_nid, "Just plain body text with no headings.\r\n"));
    pane.bind_note(store, empty_nid);
    pane.set_edit_mode(store, false);
    (void)pane.update_layout(store, middle_rect, narrow_chapters, true, 1.0f);
    CHECK(pane.chapter_row_layouts().empty());
    CHECK(SUCCEEDED(pane.paint(dib.dc.get(), rt.get(), store)));
}
