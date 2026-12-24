#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"
#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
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

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr COLORREF kBg = RGB(212, 208, 200);
constexpr COLORREF kInk = RGB(0, 0, 0);
constexpr COLORREF kAccent = RGB(10, 36, 106);
constexpr COLORREF kSentinel = RGB(12, 34, 56);

constexpr std::uint32_t colorref_to_rgb24(COLORREF color) noexcept {
    return (static_cast<std::uint32_t>(GetRValue(color)) << 16) |
           (static_cast<std::uint32_t>(GetGValue(color)) << 8) |
           static_cast<std::uint32_t>(GetBValue(color));
}

bool is_rect_empty(const RECT& rc) noexcept {
    return rc.right <= rc.left || rc.bottom <= rc.top;
}

class DibCanvas {
public:
    DibCanvas(int width, int height) noexcept : width_(width), height_(height) {
        if (width_ <= 0 || height_ <= 0) {
            return;
        }
        dc_.reset(::CreateCompatibleDC(nullptr));
        if (!dc_) {
            return;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width_;
        bmi.bmiHeader.biHeight = -height_;  // Top-down 32bpp BI_RGB DIB.
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* raw_bits = nullptr;
        dib_.reset(::CreateDIBSection(dc_.get(), &bmi, DIB_RGB_COLORS, &raw_bits, nullptr, 0));
        if (!dib_ || raw_bits == nullptr) {
            dib_.reset();
            return;
        }
        HGDIOBJ prev = ::SelectObject(dc_.get(), dib_.get());
        if (prev == nullptr || prev == HGDI_ERROR) {
            dib_.reset();
            return;
        }
        old_bmp_ = prev;
        bits_ = static_cast<std::uint32_t*>(raw_bits);
    }

    ~DibCanvas() noexcept {
        if (dc_ && old_bmp_ != nullptr) {
            ::SelectObject(dc_.get(), old_bmp_);
            old_bmp_ = nullptr;
        }
        dib_.reset();
        dc_.reset();
        bits_ = nullptr;
    }

    DibCanvas(const DibCanvas&) = delete;
    DibCanvas& operator=(const DibCanvas&) = delete;
    DibCanvas(DibCanvas&&) = delete;
    DibCanvas& operator=(DibCanvas&&) = delete;

    bool valid() const noexcept { return dc_ && dib_ && bits_ != nullptr; }
    HDC dc() const noexcept { return dc_.get(); }
    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }

    void clear(COLORREF color) noexcept {
        if (bits_ == nullptr || width_ <= 0 || height_ <= 0) {
            return;
        }
        ::GdiFlush();
        const std::uint32_t px = colorref_to_rgb24(color);
        const std::size_t total =
            static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_);
        std::fill_n(bits_, total, px);
    }

    std::uint32_t pixel_rgb(int x, int y) const noexcept {
        const std::size_t idx =
            static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
            static_cast<std::size_t>(x);
        return bits_[idx] & 0x00FFFFFFu;
    }

private:
    int width_ = 0;
    int height_ = 0;
    pin_notes::platform::UniqueMemoryDc dc_{};
    pin_notes::platform::UniqueGdiObject<HBITMAP> dib_{};
    HGDIOBJ old_bmp_ = nullptr;
    std::uint32_t* bits_ = nullptr;
};

struct InkCounts {
    std::size_t primary_inside = 0;
    std::size_t accent_inside = 0;
    std::size_t outside_bleed = 0;
};

InkCounts count_ink(const DibCanvas& canvas, const RECT& rc) noexcept {
    InkCounts counts{};
    const std::uint32_t bg_rgb = colorref_to_rgb24(kBg);
    const std::uint32_t ink_rgb = colorref_to_rgb24(kInk);
    const std::uint32_t accent_rgb = colorref_to_rgb24(kAccent);

    for (int y = 0; y < canvas.height(); ++y) {
        for (int x = 0; x < canvas.width(); ++x) {
            const std::uint32_t px = canvas.pixel_rgb(x, y);
            const bool inside = (x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom);
            if (inside) {
                if (px == ink_rgb) {
                    ++counts.primary_inside;
                } else if (px == accent_rgb) {
                    ++counts.accent_inside;
                }
            } else if (px != bg_rgb) {
                ++counts.outside_bleed;
            }
        }
    }
    return counts;
}

pin_notes::ui::CoordinatorServices make_headless_services(const std::wstring& appdata) {
    pin_notes::ui::CoordinatorServices svc{};
    svc.session_io = pin_notes::platform::make_session_io(appdata);
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\PinNotesTest\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    svc.open_hyperlink = [](std::string_view) { return true; };
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    return svc;
}

bool write_utf8_file(const std::wstring& path, std::string_view utf8) noexcept {
    pin_notes::platform::UniqueHandle handle(::CreateFileW(
        path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!handle) {
        return false;
    }
    std::size_t offset = 0;
    while (offset < utf8.size()) {
        const std::size_t remaining = utf8.size() - offset;
        const DWORD chunk = static_cast<DWORD>(
            std::min<std::size_t>(remaining, static_cast<std::size_t>(65536u)));
        DWORD written = 0;
        if (::WriteFile(handle.get(), utf8.data() + offset, chunk, &written, nullptr) == FALSE ||
            written == 0) {
            return false;
        }
        offset += static_cast<std::size_t>(written);
    }
    return true;
}

std::string read_file_bytes(const std::wstring& path) {
    pin_notes::platform::UniqueHandle handle(::CreateFileW(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!handle) {
        return {};
    }
    std::string out;
    std::array<char, 8192> buf{};
    while (true) {
        DWORD bytes_read = 0;
        if (::ReadFile(handle.get(), buf.data(), static_cast<DWORD>(buf.size()), &bytes_read,
                       nullptr) == FALSE) {
            return {};
        }
        if (bytes_read == 0) {
            break;
        }
        out.append(buf.data(), static_cast<std::size_t>(bytes_read));
    }
    return out;
}

}  // namespace

TEST(SliceUx2_LeftPanelAndPixelIcons,
     DrawPixelIcon_ExtremeAndTightDpi_DividesByGridSizeAndPreservesInk) {
    using pin_notes::ui::ClassicIcon;

    // Row A: Extreme DPI values inside 12x12 rect must not crop icon to a blank corner or bleed.
    {
        DibCanvas canvas(16, 16);
        REQUIRE(canvas.valid());
        const RECT rc{2, 2, 14, 14};
        const std::array<float, 4> scales = {
            12.0f,
            2.0e8f,
            3.0e8f,
            (std::numeric_limits<float>::max)(),
        };
        const std::array<ClassicIcon, 4> icons = {
            ClassicIcon::LockClosed,
            ClassicIcon::Search,
            ClassicIcon::LeftPanel,
            ClassicIcon::LayerNormal,
        };

        for (float scale : scales) {
            for (ClassicIcon icon : icons) {
                canvas.clear(kBg);
                (void)::SetDCBrushColor(canvas.dc(), kSentinel);
                pin_notes::ui::draw_pixel_icon(canvas.dc(), rc, icon, kInk, scale, kAccent);
                ::GdiFlush();

                CHECK_EQ(::GetDCBrushColor(canvas.dc()), kSentinel);
                const InkCounts counts = count_ink(canvas, rc);
                CHECK_EQ(counts.outside_bleed, std::size_t{0});
                CHECK(counts.primary_inside >= std::size_t{12});
                if (icon == ClassicIcon::LeftPanel) {
                    CHECK(counts.accent_inside >= std::size_t{6});
                }
            }
        }
    }

    // Row B: Tight 18x18 rect at 1.5x DPI (18 < 12 * 2) must clamp integer step u = 1.
    {
        DibCanvas c1(24, 24);
        DibCanvas c15(24, 24);
        REQUIRE(c1.valid());
        REQUIRE(c15.valid());
        const RECT rc{3, 3, 21, 21};
        const std::array<ClassicIcon, 3> icons = {
            ClassicIcon::ViewPage,
            ClassicIcon::LeftPanel,
            ClassicIcon::Chapters,
        };

        for (ClassicIcon icon : icons) {
            c1.clear(kBg);
            c15.clear(kBg);
            pin_notes::ui::draw_pixel_icon(c1.dc(), rc, icon, kInk, 1.0f, kAccent);
            pin_notes::ui::draw_pixel_icon(c15.dc(), rc, icon, kInk, 1.5f, kAccent);
            ::GdiFlush();

            const InkCounts ref = count_ink(c1, rc);
            const InkCounts got = count_ink(c15, rc);
            CHECK_EQ(got.primary_inside, ref.primary_inside);
            CHECK_EQ(got.accent_inside, ref.accent_inside);
            CHECK_EQ(got.outside_bleed, std::size_t{0});
        }
    }

    // Row C: Tight 10x9 rect at 2.0x DPI for LayerDesktop must clamp integer step u = 1.
    {
        DibCanvas c1(16, 16);
        DibCanvas c2(16, 16);
        REQUIRE(c1.valid());
        REQUIRE(c2.valid());
        const RECT rc{3, 3, 13, 12};

        c1.clear(kBg);
        c2.clear(kBg);
        pin_notes::ui::draw_pixel_icon(c1.dc(), rc, ClassicIcon::LayerDesktop, kInk, 1.0f, kAccent);
        pin_notes::ui::draw_pixel_icon(c2.dc(), rc, ClassicIcon::LayerDesktop, kInk, 2.0f, kAccent);
        ::GdiFlush();

        const InkCounts ref = count_ink(c1, rc);
        const InkCounts got = count_ink(c2, rc);
        CHECK_EQ(got.primary_inside, ref.primary_inside);
        CHECK_EQ(got.accent_inside, ref.accent_inside);
        CHECK_EQ(got.outside_bleed, std::size_t{0});
    }
}

TEST(SliceUx2_LeftPanelAndPixelIcons,
     CollapsedMainLayout_ExactThresholdCrossingsAndNarrowChaptersUnlock) {
    using pin_notes::core::ChaptersVisibility;
    using pin_notes::core::MainWindowLayout;
    using pin_notes::core::NoteFormat;
    using pin_notes::ui::compute_win98_main_layout;

    // Narrow 560x400 Markdown Expanded (restored): collapsing Left Panel unlocks Chapters.
    {
        const MainWindowLayout exp = compute_win98_main_layout(
            {560.0f, 400.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false);
        CHECK(exp.show_left_panel);
        CHECK(!exp.show_chapters_panel);

        const MainWindowLayout col = compute_win98_main_layout(
            {560.0f, 400.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, true);
        CHECK(!col.show_left_panel);
        CHECK(col.show_chapters_panel);
    }

    // 960x640 PlainText Expanded (restored, collapsed): Middle Panel claims full inner width.
    {
        const MainWindowLayout lay = compute_win98_main_layout(
            {960.0f, 640.0f}, NoteFormat::PlainText, ChaptersVisibility::Expanded, false, true);
        CHECK(!lay.show_left_panel);
        CHECK(!lay.show_chapters_panel);
        CHECK(lay.left_panel.empty());
        CHECK_EQ(lay.middle_panel.width, 952.0f);
    }

    // Restored exact collapse threshold (inset = 4.0f -> 280 + 3 + 220 + 8 = 511).
    {
        const MainWindowLayout below = compute_win98_main_layout(
            {510.0f, 400.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, true);
        CHECK(!below.show_left_panel);
        CHECK(!below.show_chapters_panel);

        const MainWindowLayout at = compute_win98_main_layout(
            {511.0f, 400.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, true);
        CHECK(!at.show_left_panel);
        CHECK(at.show_chapters_panel);
        CHECK_EQ(at.middle_panel.width, 280.0f);
        CHECK_EQ(at.chapters_splitter.width, 3.0f);
        CHECK_EQ(at.chapters_panel.width, 220.0f);
        CHECK(at.left_panel.empty());
    }

    // Maximized exact collapse threshold (inset = 0.0f -> 280 + 3 + 220 = 503).
    {
        const MainWindowLayout below = compute_win98_main_layout(
            {502.0f, 400.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, true, true);
        CHECK(!below.show_left_panel);
        CHECK(!below.show_chapters_panel);

        const MainWindowLayout at = compute_win98_main_layout(
            {503.0f, 400.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, true, true);
        CHECK(!at.show_left_panel);
        CHECK(at.show_chapters_panel);
        CHECK_EQ(at.middle_panel.width, 280.0f);
        CHECK_EQ(at.chapters_splitter.width, 3.0f);
        CHECK_EQ(at.chapters_panel.width, 220.0f);
        CHECK(at.left_panel.empty());
    }
}

TEST(SliceUx2_LeftPanelAndPixelIcons,
     MainWindow_NarrowAutoCollapseCtrlF_AndPopOutCtrlBIsolation) {
    pin_notes::test_platform::ScopedTempDir tmp(L"Ux2_NarrowCtrlF");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    pin_notes::ui::AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const pin_notes::core::NoteId note_id = coord.create_temporary_note();
    REQUIRE(note_id != pin_notes::core::kInvalidNoteId);
    (void)coord.edit_note_body(note_id, "# Heading\r\nTemporary note body\r\n");
    coord.set_active_note_id(note_id);

    pin_notes::ui::MainWindow main_win{coord};
    REQUIRE(main_win.create(nullptr, 0, false));
    REQUIRE(main_win.hwnd() != nullptr);
    REQUIRE(main_win.search_edit_hwnd() != nullptr);

    pin_notes::ui::PopOutWindow* pop = coord.open_or_focus_popout(note_id, nullptr, false);
    REQUIRE(pop != nullptr);
    REQUIRE(pop->hwnd() != nullptr);

    // Sub-case A: PopOutWindow must reject Ctrl+B without affecting MainWindow Left Panel state.
    {
        pin_notes::ui::PopOutDialogHooks hooks{};
        hooks.get_key_state = [](int vk) -> SHORT {
            return (vk == VK_CONTROL) ? static_cast<SHORT>(0x8000) : static_cast<SHORT>(0);
        };
        pop->set_dialog_hooks(hooks);

        CHECK_EQ(pop->handle_shortcut('B', true, false), false);
        MSG msg{};
        msg.hwnd = pop->hwnd();
        msg.message = WM_KEYDOWN;
        msg.wParam = 'B';
        msg.lParam = 0;
        CHECK_EQ(pop->translate_shortcut_message(msg), false);
        CHECK_EQ(main_win.is_left_panel_collapsed(), false);
    }

    // Sub-case B: Narrow 480x320 auto-collapse + Ctrl+F must not strand focus in hidden EDIT.
    {
        REQUIRE(::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, 480, 320,
                               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
        const LONG_PTR style_before = ::GetWindowLongPtrW(main_win.search_edit_hwnd(), GWL_STYLE);
        CHECK_EQ(style_before & WS_VISIBLE, LONG_PTR{0});
        CHECK(!main_win.is_left_panel_collapsed());

        (void)main_win.handle_shortcut('F', true, false);
        CHECK(::GetFocus() != main_win.search_edit_hwnd());
        const LONG_PTR style_after = ::GetWindowLongPtrW(main_win.search_edit_hwnd(), GWL_STYLE);
        CHECK_EQ(style_after & WS_VISIBLE, LONG_PTR{0});
    }

    coord.close_all_popouts();
    main_win.destroy();
}

TEST(SliceUx2_LeftPanelAndPixelIcons,
     MainWindow_CollapseSearchFormatSwitchCtrlFAutoExpandAndSessionByteParity) {
    pin_notes::test_platform::ScopedTempDir tmp(L"Ux2_SessionParity");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring notes = tmp.create_subdir(L"notes");
    REQUIRE(!appdata.empty());
    REQUIRE(!notes.empty());

    const std::wstring alpha_path = notes + L"\\alpha.md";
    const std::wstring beta_path = notes + L"\\beta.txt";
    REQUIRE(write_utf8_file(alpha_path, "# H1\r\nalpha\r\n"));
    REQUIRE(write_utf8_file(beta_path, "beta\r\n"));

    std::string manifest_collapsed_2;

    // Session 1: search, collapse, click toggle, format switch, Ctrl+F auto-expand, re-collapse.
    {
        pin_notes::ui::AppCoordinator coord{make_headless_services(appdata)};
        REQUIRE(coord.init_graphics());
        (void)coord.load_and_hydrate_session();

        pin_notes::ui::MainWindow main_win{coord};
        REQUIRE(main_win.create(nullptr, 0, false));
        REQUIRE(main_win.hwnd() != nullptr);
        REQUIRE(main_win.search_edit_hwnd() != nullptr);

        const auto open_md = coord.open_file_from_wide_path(alpha_path);
        REQUIRE(open_md.status == pin_notes::ui::OpenFileStatus::Ok);
        const pin_notes::core::NoteId md_id = open_md.note_id;

        const auto open_txt = coord.open_file_from_wide_path(beta_path);
        REQUIRE(open_txt.status == pin_notes::ui::OpenFileStatus::Ok);
        const pin_notes::core::NoteId txt_id = open_txt.note_id;

        main_win.select_note(md_id);

        // Filter search to "alpha" and verify clear button + Chapters panel.
        REQUIRE(::SetWindowTextW(main_win.search_edit_hwnd(), L"alpha") != FALSE);
        CHECK_EQ(main_win.filtered_note_ids().size(), std::size_t{1});
        const RECT initial_clear_rect = main_win.search_bar().clear_button_rect_px();
        CHECK(initial_clear_rect.right > initial_clear_rect.left);
        CHECK(main_win.note_pane().shows_chapters_panel(coord.store()));

        const RECT md_chap_rect = main_win.note_pane().chapters_button_rect_px();
        const RECT expanded_lp_btn = main_win.note_pane().left_panel_button_rect_px();
        CHECK(!is_rect_empty(md_chap_rect));
        CHECK(!is_rect_empty(expanded_lp_btn));

        // Collapse via Ctrl+B and verify state, geometry, and persisted manifest entry.
        CHECK(main_win.handle_shortcut('B', true, false));
        CHECK(main_win.is_left_panel_collapsed());
        const LONG_PTR hidden_style = ::GetWindowLongPtrW(main_win.search_edit_hwnd(), GWL_STYLE);
        CHECK_EQ(hidden_style & WS_VISIBLE, LONG_PTR{0});
        CHECK(is_rect_empty(main_win.search_bar().clear_button_rect_px()));
        CHECK(main_win.note_pane().shows_chapters_panel(coord.store()));
        CHECK(!main_win.note_pane().left_panel_visible());

        const RECT collapsed_lp_btn = main_win.note_pane().left_panel_button_rect_px();
        CHECK(!is_rect_empty(collapsed_lp_btn));
        CHECK(collapsed_lp_btn.left < expanded_lp_btn.left - 100);

        const std::string ini_collapsed = read_file_bytes(appdata + L"\\session.ini");
        CHECK(ini_collapsed.find("main.left_panel_collapsed=true\n") != std::string::npos);

        // Click Left Panel toggle button center to expand, then collapse twice (idempotent).
        const int cx = static_cast<int>((collapsed_lp_btn.left + collapsed_lp_btn.right) / 2);
        const int cy = static_cast<int>((collapsed_lp_btn.top + collapsed_lp_btn.bottom) / 2);
        const LPARAM btn_lparam = MAKELPARAM(cx, cy);
        ::SendMessageW(main_win.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, btn_lparam);
        ::SendMessageW(main_win.hwnd(), WM_LBUTTONUP, 0, btn_lparam);
        CHECK(!main_win.is_left_panel_collapsed());

        main_win.set_left_panel_collapsed(true);
        CHECK(main_win.is_left_panel_collapsed());
        main_win.set_left_panel_collapsed(true);
        CHECK(main_win.is_left_panel_collapsed());

        // Switch to PlainText while collapsed: Chapters panel hides and Middle Panel reclaims its
        // width, moving the Mode button right past the former Chapters button slot.
        main_win.select_note(txt_id);
        CHECK(!main_win.note_pane().shows_chapters_panel(coord.store()));
        CHECK(is_rect_empty(main_win.note_pane().chapters_button_rect_px()));
        CHECK(main_win.note_pane().mode_button_rect_px().right > md_chap_rect.right + 200);
        CHECK(main_win.is_left_panel_collapsed());
        const LONG_PTR txt_search_style =
            ::GetWindowLongPtrW(main_win.search_edit_hwnd(), GWL_STYLE);
        CHECK_EQ(txt_search_style & WS_VISIBLE, LONG_PTR{0});

        // Ctrl+F auto-expands Left Panel while preserving active search query and clear button.
        CHECK(main_win.handle_shortcut('F', true, false));
        CHECK(!main_win.is_left_panel_collapsed());
        const LONG_PTR visible_style = ::GetWindowLongPtrW(main_win.search_edit_hwnd(), GWL_STYLE);
        CHECK((visible_style & WS_VISIBLE) != 0);
        CHECK_EQ(main_win.search_bar().query_utf8(), std::string("alpha"));
        const RECT restored_clear_rect = main_win.search_bar().clear_button_rect_px();
        CHECK(restored_clear_rect.right > restored_clear_rect.left);
        CHECK_EQ(main_win.filtered_note_ids().size(), std::size_t{1});
        CHECK_EQ(main_win.capture_window_state().left_panel_collapsed, false);

        const std::string ini_expanded = read_file_bytes(appdata + L"\\session.ini");
        CHECK(ini_expanded.find("main.left_panel_collapsed=false\n") != std::string::npos);

        // Select md_id, re-collapse, verify PopOut omits Left Panel button, and capture bytes.
        main_win.select_note(md_id);
        CHECK(main_win.handle_shortcut('B', true, false));
        CHECK(main_win.is_left_panel_collapsed());

        pin_notes::ui::PopOutWindow* pop = coord.open_or_focus_popout(md_id, nullptr, false);
        REQUIRE(pop != nullptr);
        CHECK(is_rect_empty(pop->note_pane().left_panel_button_rect_px()));
        CHECK(coord.close_popout_for_note(md_id));

        REQUIRE(coord.save_session_manifest().ok);
        manifest_collapsed_2 = read_file_bytes(appdata + L"\\session.ini");
        REQUIRE(!manifest_collapsed_2.empty());

        main_win.destroy();
    }

    // Session 2: reload collapsed state and confirm canonical byte parity on re-save.
    {
        pin_notes::ui::AppCoordinator coord2{make_headless_services(appdata)};
        REQUIRE(coord2.init_graphics());
        const pin_notes::core::SessionLoadResult load_res = coord2.load_and_hydrate_session();
        REQUIRE(load_res.status == pin_notes::core::SessionLoadStatus::Ok);

        pin_notes::ui::MainWindow main_win2{coord2};
        REQUIRE(main_win2.create(nullptr, 0, false));
        CHECK(coord2.loaded_main_window_state().left_panel_collapsed);
        CHECK(main_win2.is_left_panel_collapsed());
        const LONG_PTR style2 = ::GetWindowLongPtrW(main_win2.search_edit_hwnd(), GWL_STYLE);
        CHECK_EQ(style2 & WS_VISIBLE, LONG_PTR{0});
        CHECK(main_win2.note_pane().shows_chapters_panel(coord2.store()));

        REQUIRE(coord2.save_session_manifest().ok);
        const std::string manifest_resaved = read_file_bytes(appdata + L"\\session.ini");
        CHECK_EQ(manifest_resaved, manifest_collapsed_2);

        main_win2.destroy();
    }
}

TEST(SliceUx2_LeftPanelAndPixelIcons,
     ComputeWin98CaptionButtons_DegenerateAndSubOneDpiHeightClamp_AndTooltipLookup) {
    using pin_notes::core::LayerMode;
    using pin_notes::core::RectDip;
    using pin_notes::core::SizePx;
    using pin_notes::ui::ClassicCaptionButtonSpec;
    using pin_notes::ui::compute_win98_caption_buttons;
    using pin_notes::ui::dip_to_px;
    using pin_notes::ui::to_win_rect;
    using pin_notes::ui::win98_caption_button_tooltip;

    // Degenerate zero-height title bar must yield 0-height buttons (never forced to 10px).
    {
        const std::array<ClassicCaptionButtonSpec, 6> btns = compute_win98_caption_buttons(
            RectDip{4.0f, 4.0f, 400.0f, 0.0f}, SizePx{408, 300}, 1.0f, false, 4, LayerMode::Normal);
        for (const ClassicCaptionButtonSpec& b : btns) {
            CHECK_EQ(b.rect.height, 0);
        }
    }

    // Sub-1.0 DPI (0.5x): title_h = 9px (< 12px) must clamp btn_h strictly inside [title_top,
    // title_bottom] and never climb above border_px into HTTOP.
    {
        const RectDip title_dip{4.0f, 4.0f, 400.0f, 18.0f};
        const float scale = 0.5f;
        const RECT title_rc = to_win_rect(title_dip, scale);
        const int border_px = dip_to_px(4.0f, scale);
        const std::array<ClassicCaptionButtonSpec, 6> btns = compute_win98_caption_buttons(
            title_dip, SizePx{204, 150}, scale, false, 4, LayerMode::AlwaysOnTop);
        for (const ClassicCaptionButtonSpec& b : btns) {
            CHECK(b.rect.height > 0);
            CHECK(b.rect.y >= static_cast<int>(title_rc.top));
            CHECK(b.rect.y + b.rect.height <= static_cast<int>(title_rc.bottom));
            CHECK(b.rect.y >= border_px);
        }
    }

    // Shared caption tooltip lookup covers all 6 canonical slots + out-of-range empty.
    CHECK(win98_caption_button_tooltip(0, false, L"Close to Tray") ==
          L"Layer: Normal (Ctrl+Shift+L)");
    CHECK(win98_caption_button_tooltip(1, false, L"Close to Tray") ==
          L"Layer: Always on Top (Ctrl+Shift+L)");
    CHECK(win98_caption_button_tooltip(2, false, L"Close to Tray") ==
          L"Layer: Desktop-Pinned (Ctrl+Shift+L)");
    CHECK(win98_caption_button_tooltip(3, false, L"Close to Tray") == L"Minimize");
    CHECK(win98_caption_button_tooltip(4, false, L"Close to Tray") == L"Maximize");
    CHECK(win98_caption_button_tooltip(4, true, L"Close to Tray") == L"Restore");
    CHECK(win98_caption_button_tooltip(5, false, L"Close to Tray") == L"Close to Tray");
    CHECK(win98_caption_button_tooltip(5, false, L"Close Pop-Out") == L"Close Pop-Out");
    CHECK(win98_caption_button_tooltip(6, false, L"Close to Tray").empty());
}

TEST(SliceUx2_LeftPanelAndPixelIcons,
     MainWindow_NarrowAutoCollapseCommitsRenameTransfersFocusAndDpiRebuildKeepsLiveFont) {
    pin_notes::test_platform::ScopedTempDir tmp(L"Ux2_NarrowRenameDpi");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    pin_notes::ui::AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const pin_notes::core::NoteId note_id = coord.create_temporary_note();
    REQUIRE(note_id != pin_notes::core::kInvalidNoteId);
    coord.set_active_note_id(note_id);

    pin_notes::ui::MainWindow main_win{coord};
    REQUIRE(main_win.create(nullptr, 0, false));
    REQUIRE(main_win.hwnd() != nullptr);
    REQUIRE(main_win.search_edit_hwnd() != nullptr);
    CHECK_EQ(::IsWindowVisible(main_win.hwnd()), FALSE);

    // Begin inline rename and trigger WM_DPICHANGED: both SearchBar and rename EDIT must hold
    // live GDI HFONT handles (never dangling after DPI rebuild).
    main_win.begin_inline_rename(note_id);
    REQUIRE(main_win.rename_edit_hwnd() != nullptr);

    RECT suggested{0, 0, 960, 640};
    ::SendMessageW(main_win.hwnd(), WM_DPICHANGED, MAKEWPARAM(144, 144),
                   reinterpret_cast<LPARAM>(&suggested));

    auto verify_live_font = [&](HWND edit_hwnd) {
        HFONT hfont = reinterpret_cast<HFONT>(::SendMessageW(edit_hwnd, WM_GETFONT, 0, 0));
        REQUIRE(hfont != nullptr);
        LOGFONTW lf{};
        CHECK(::GetObjectW(hfont, sizeof(lf), &lf) > 0);
    };
    verify_live_font(main_win.search_edit_hwnd());
    REQUIRE(main_win.rename_edit_hwnd() != nullptr);
    verify_live_font(main_win.rename_edit_hwnd());

    // Edit rename text, then narrow below auto-collapse threshold (480x320): inline rename must
    // commit and destroy its floating EDIT HWND.
    REQUIRE(::SetWindowTextW(main_win.rename_edit_hwnd(), L"Renamed Temp") != FALSE);
    REQUIRE(::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, 480, 320,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    CHECK(main_win.rename_edit_hwnd() == nullptr);
    const pin_notes::core::NoteRecord* rec = coord.store().find(note_id);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->title, std::string("Renamed Temp"));

    // Restore width, focus SearchBar EDIT, then narrow again: hidden EDIT must not retain focus.
    REQUIRE(::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, 960, 640,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    main_win.search_bar().focus_and_select_all();
    REQUIRE(::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, 480, 320,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    CHECK(::GetFocus() != main_win.search_edit_hwnd());
    const LONG_PTR hidden_style = ::GetWindowLongPtrW(main_win.search_edit_hwnd(), GWL_STYLE);
    CHECK_EQ(hidden_style & WS_VISIBLE, LONG_PTR{0});

    main_win.destroy();
}
