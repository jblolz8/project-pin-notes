#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/NoteTypes.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/ClassicInfoTip.hpp"
#include "ui/FontLoader.hpp"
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
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pin_notes::core::LayerMode;
using pin_notes::core::NoteId;
using pin_notes::core::PopOutWindowState;
using pin_notes::core::RectPx;
using pin_notes::core::WindowBounds;
using pin_notes::core::kInvalidNoteId;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::platform::make_session_io;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::ClassicInfoTip;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::FontLoader;
using pin_notes::ui::MainWindow;
using pin_notes::ui::OpenFileOutcome;
using pin_notes::ui::OpenFileStatus;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::default_win98_theme;

std::uint32_t pack_rgb(COLORREF c) noexcept {
    return (static_cast<std::uint32_t>(GetRValue(c)) << 16) |
           (static_cast<std::uint32_t>(GetGValue(c)) << 8) |
           static_cast<std::uint32_t>(GetBValue(c));
}

struct DibCanvas {
    int w = 0;
    int h = 0;
    UniqueMemoryDc dc{};
    UniqueGdiObject<HBITMAP> bmp{};
    HGDIOBJ old_bmp = nullptr;
    std::uint32_t* pixels = nullptr;

    DibCanvas(int width, int height) noexcept : w(width), h(height) {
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

    ~DibCanvas() noexcept {
        if (dc && old_bmp != nullptr) {
            ::SelectObject(dc.get(), old_bmp);
        }
    }

    bool valid() const noexcept { return dc && bmp && pixels != nullptr && old_bmp != nullptr; }

    void clear(COLORREF c) noexcept {
        if (!valid()) {
            return;
        }
        ::GdiFlush();
        std::fill_n(pixels, static_cast<std::size_t>(w) * static_cast<std::size_t>(h), pack_rgb(c));
    }

    COLORREF at(int x, int y) const noexcept {
        const std::uint32_t v =
            pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                   static_cast<std::size_t>(x)] &
            0x00FFFFFFu;
        return RGB((v >> 16) & 0xFFu, (v >> 8) & 0xFFu, v & 0xFFu);
    }
};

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

bool write_utf8_file(const std::wstring& path, std::string_view utf8) noexcept {
    HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    std::size_t total = 0;
    bool ok = true;
    while (total < utf8.size()) {
        const std::size_t remaining = utf8.size() - total;
        const DWORD chunk =
            static_cast<DWORD>(std::min<std::size_t>(remaining, static_cast<std::size_t>(65536)));
        DWORD written = 0;
        if (::WriteFile(handle, utf8.data() + total, chunk, &written, nullptr) == FALSE ||
            written == 0) {
            ok = false;
            break;
        }
        total += written;
    }
    ::CloseHandle(handle);
    return ok;
}

bool rect_is_empty(const RECT& r) noexcept {
    return r.right <= r.left || r.bottom <= r.top;
}

POINT center_of(const RECT& r) noexcept {
    return POINT{static_cast<LONG>((r.left + r.right) / 2),
                 static_cast<LONG>((r.top + r.bottom) / 2)};
}

POINT center_of(const RectPx& r) noexcept {
    return POINT{static_cast<LONG>(r.x + r.width / 2), static_cast<LONG>(r.y + r.height / 2)};
}

void send_mouse_move(HWND hwnd, int x, int y) noexcept {
    ::SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
}

}  // namespace

TEST(SliceUx2_InfoTipAndTooltips,
     ClassicInfoTip_PassThroughDynamicRetargetDpiRebuildOwnerDestroyAndReuse) {
    FontLoader fonts{};
    fonts.load_default(nullptr);

    std::optional<ScopedHiddenWindow> owner_a;
    owner_a.emplace(L"Ux2TipOwnerA");
    REQUIRE(owner_a->valid());
    CHECK_EQ(::IsWindowVisible(owner_a->hwnd()), FALSE);

    ScopedHiddenWindow owner_b(L"Ux2TipOwnerB");
    REQUIRE(owner_b.valid());
    CHECK_EQ(::IsWindowVisible(owner_b.hwnd()), FALSE);

    ClassicInfoTip tip{};
    REQUIRE(tip.create(::GetModuleHandleW(nullptr), &fonts, &default_win98_theme()));
    REQUIRE(tip.hwnd() != nullptr);
    CHECK_EQ(::IsWindowVisible(tip.hwnd()), FALSE);

    // Non-activating and click-transparent hit-testing.
    CHECK_EQ(::SendMessageW(tip.hwnd(), WM_MOUSEACTIVATE, 0, 0),
             static_cast<LRESULT>(MA_NOACTIVATE));
    CHECK_EQ(::SendMessageW(tip.hwnd(), WM_NCHITTEST, 0, 0),
             static_cast<LRESULT>(HTTRANSPARENT));

    // Arm hover timer on owner_a without showing prematurely.
    const RECT anchor_1{10, 10, 30, 28};
    tip.update_hover(owner_a->hwnd(), 1, anchor_1, L"Short", 1.0f);
    CHECK(tip.is_timer_armed());
    CHECK(!tip.is_shown());
    CHECK_EQ(tip.active_zone_id(), 1);

    // Fire timer directly instead of sleeping for the hover delay.
    ::SendMessageW(tip.hwnd(), WM_TIMER, ClassicInfoTip::kHoverTimerId, 0);
    CHECK(tip.is_shown());
    CHECK(!tip.is_timer_armed());
    CHECK(!tip.is_visible());
    const RECT rect_1x = tip.popup_rect_screen();
    CHECK(rect_1x.right > rect_1x.left);
    CHECK(rect_1x.bottom > rect_1x.top);

    // Identical update_hover while shown keeps state and position stable.
    tip.update_hover(owner_a->hwnd(), 1, anchor_1, L"Short", 1.0f);
    CHECK(tip.is_shown());
    CHECK(!tip.is_timer_armed());
    CHECK_EQ(tip.popup_rect_screen().left, rect_1x.left);
    CHECK(tip.current_text() == L"Short");

    // Live retarget with longer text and DPI bump updates immediately without re-arming timer.
    tip.update_hover(owner_a->hwnd(), 2, RECT{80, 20, 100, 38}, L"Much Longer Tooltip At 150%",
                     1.5f);
    CHECK(tip.is_shown());
    CHECK(!tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), 2);
    CHECK(tip.current_text() == L"Much Longer Tooltip At 150%");
    const RECT rect_15x = tip.popup_rect_screen();
    CHECK(rect_15x.left != rect_1x.left);
    const int width_1x = static_cast<int>(rect_1x.right - rect_1x.left);
    const int width_15x = static_cast<int>(rect_15x.right - rect_15x.left);
    CHECK(width_15x > width_1x);

    // Offscreen paint verifies #000000 border, #FFFFE1 background fill, and rendered text ink.
    DibCanvas canvas(240, 40);
    REQUIRE(canvas.valid());
    canvas.clear(RGB(255, 0, 255));
    tip.paint_to_dc(canvas.dc.get(), RECT{0, 0, 240, 40});
    ::GdiFlush();

    const COLORREF border_col = default_win98_theme().palette.dark_shadow;
    const COLORREF bg_col = default_win98_theme().palette.banner_warning_bg;
    CHECK_EQ(canvas.at(0, 0), border_col);
    CHECK_EQ(canvas.at(239, 0), border_col);
    CHECK_EQ(canvas.at(0, 39), border_col);
    CHECK_EQ(canvas.at(239, 39), border_col);
    CHECK_EQ(canvas.at(120, 0), border_col);
    CHECK_EQ(canvas.at(120, 39), border_col);
    CHECK_EQ(canvas.at(0, 20), border_col);
    CHECK_EQ(canvas.at(239, 20), border_col);
    CHECK_EQ(canvas.at(2, 2), bg_col);

    std::size_t ink_pixels = 0;
    for (int y = 1; y < 39; ++y) {
        for (int x = 1; x < 239; ++x) {
            if (canvas.at(x, y) != bg_col) {
                ++ink_pixels;
            }
        }
    }
    CHECK(ink_pixels >= 10u);

    // Immediate hide edge paths: negative zone, empty text, nullptr owner.
    tip.update_hover(owner_a->hwnd(), -1, RECT{10, 10, 30, 28}, L"X", 1.0f);
    CHECK(!tip.is_shown());
    CHECK(!tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), -1);
    CHECK(tip.current_text().empty());

    tip.show_now(owner_a->hwnd(), 2, RECT{10, 10, 30, 28}, L"Y", 1.0f);
    REQUIRE(tip.is_shown());
    tip.update_hover(owner_a->hwnd(), 2, RECT{10, 10, 30, 28}, L"", 1.0f);
    CHECK(!tip.is_shown());
    CHECK(!tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), -1);
    CHECK(tip.current_text().empty());

    tip.show_now(owner_a->hwnd(), 2, RECT{10, 10, 30, 28}, L"Z", 1.0f);
    REQUIRE(tip.is_shown());
    tip.update_hover(nullptr, 2, RECT{10, 10, 30, 28}, L"Z", 1.0f);
    CHECK(!tip.is_shown());
    CHECK(!tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), -1);
    CHECK(tip.current_text().empty());

    // Owner destroyed while hover timer is armed: timer firing clears cleanly without showing.
    tip.update_hover(owner_a->hwnd(), 3, RECT{10, 10, 30, 28}, L"Pending", 1.0f);
    REQUIRE(tip.is_timer_armed());
    owner_a.reset();
    ::SendMessageW(tip.hwnd(), WM_TIMER, ClassicInfoTip::kHoverTimerId, 0);
    CHECK(!tip.is_shown());
    CHECK(!tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), -1);
    CHECK(tip.current_text().empty());
    CHECK(tip.hwnd() != nullptr);
    CHECK_EQ(::IsWindowVisible(tip.hwnd()), FALSE);

    // Reuse on owner_b and verify destroy() is idempotent.
    tip.show_now(owner_b.hwnd(), 4, RECT{12, 12, 32, 30}, L"Owner B", 1.25f);
    CHECK(tip.is_shown());
    CHECK_EQ(tip.active_zone_id(), 4);

    tip.destroy();
    tip.destroy();
    CHECK(tip.hwnd() == nullptr);
    CHECK(!tip.is_shown());
    CHECK(!tip.is_timer_armed());
}

TEST(SliceUx2_InfoTipAndTooltips,
     ClassicInfoTip_OversizedLongPathMultiMonitorAndExtremeDpi_NoOverflowOrSpill) {
    // Row A: long path wider than monitor work area must clamp strictly inside work area.
    const RECT work_a{0, 0, 800, 600};
    const RECT anchor_a{700, 100, 790, 120};
    const RECT r_a = ClassicInfoTip::compute_popup_rect(anchor_a, 1200, 22, work_a, 4);
    CHECK(r_a.left >= work_a.left);
    CHECK(r_a.right <= work_a.right);
    CHECK(r_a.top >= work_a.top);
    CHECK(r_a.bottom <= work_a.bottom);
    CHECK(r_a.right > r_a.left);
    CHECK(r_a.bottom > r_a.top);

    // Row B: negative-origin secondary monitor (fitting flip + oversized non-spill).
    const RECT work_b{-1920, -1080, -1120, -480};
    const RECT anchor_b{-1160, -500, -1128, -482};
    const RECT r_b_fit = ClassicInfoTip::compute_popup_rect(anchor_b, 120, 22, work_b, 4);
    CHECK(r_b_fit.bottom <= -500);
    CHECK(r_b_fit.left >= work_b.left);
    CHECK(r_b_fit.right <= work_b.right);
    CHECK(r_b_fit.top >= work_b.top);
    CHECK(r_b_fit.bottom <= work_b.bottom);
    CHECK(r_b_fit.right > r_b_fit.left);
    CHECK(r_b_fit.bottom > r_b_fit.top);

    const RECT r_b_over = ClassicInfoTip::compute_popup_rect(anchor_b, 1200, 22, work_b, 4);
    CHECK(r_b_over.left >= -1920);
    CHECK(r_b_over.right <= -1120);
    CHECK(r_b_over.top >= -1080);
    CHECK(r_b_over.bottom <= -480);
    CHECK(r_b_over.right > r_b_over.left);
    CHECK(r_b_over.bottom > r_b_over.top);

    // Row C: extreme integer overflow inputs and degenerate zero-size work area.
    const int max_int = (std::numeric_limits<int>::max)();
    const RECT work_c1{0, 0, 1920, 1080};
    const RECT anchor_c1{0, 0, 100, max_int};
    const RECT r_c1 = ClassicInfoTip::compute_popup_rect(anchor_c1, 120, 22, work_c1, 4);
    CHECK(r_c1.left >= work_c1.left);
    CHECK(r_c1.right <= work_c1.right);
    CHECK(r_c1.top >= work_c1.top);
    CHECK(r_c1.bottom <= work_c1.bottom);
    CHECK(r_c1.right > r_c1.left);
    CHECK(r_c1.bottom > r_c1.top);

    const RECT work_c2{-1920, -1080, -10, -10};
    const RECT anchor_c2{-100, -100, -50, -80};
    const RECT r_c2 =
        ClassicInfoTip::compute_popup_rect(anchor_c2, max_int, max_int, work_c2, max_int);
    CHECK(r_c2.left >= work_c2.left);
    CHECK(r_c2.right <= work_c2.right);
    CHECK(r_c2.top >= work_c2.top);
    CHECK(r_c2.bottom <= work_c2.bottom);

    const RECT work_c3{100, 100, 100, 100};
    const RECT r_c3 =
        ClassicInfoTip::compute_popup_rect(RECT{100, 100, 100, 100}, 0, -5, work_c3, -10);
    CHECK(r_c3.right >= r_c3.left);
    CHECK(r_c3.bottom >= r_c3.top);

    // Row D: extreme DPI scale on live hidden ClassicInfoTip with long text.
    ScopedHiddenWindow owner(L"Ux2TipExtremeDpi");
    REQUIRE(owner.valid());
    FontLoader fonts{};
    fonts.load_default(nullptr);
    ClassicInfoTip tip{};
    REQUIRE(tip.create(::GetModuleHandleW(nullptr), &fonts, &default_win98_theme()));

    tip.show_now(owner.hwnd(), 1, RECT{10, 10, 30, 28}, std::wstring(300, L'A'), 1.0e9f);
    CHECK(tip.is_shown());
    CHECK(!tip.is_visible());
    const RECT r_d = tip.popup_rect_screen();
    CHECK(r_d.right > r_d.left);
    CHECK(r_d.bottom > r_d.top);

    DibCanvas canvas(160, 28);
    REQUIRE(canvas.valid());
    canvas.clear(RGB(255, 0, 255));
    tip.paint_to_dc(canvas.dc.get(), RECT{0, 0, 160, 28});
    ::GdiFlush();
    CHECK_EQ(canvas.at(0, 0), default_win98_theme().palette.dark_shadow);
    CHECK_EQ(canvas.at(159, 27), default_win98_theme().palette.dark_shadow);
    CHECK_EQ(canvas.at(2, 2), default_win98_theme().palette.banner_warning_bg);

    tip.destroy();
}

TEST(SliceUx2_InfoTipAndTooltips, MainAndPopOut_HoverTooltipZoneMatrixAndDismissalMessages) {
    ScopedTempDir tmp(L"Ux2_TipMatrix");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring notes_dir = tmp.create_subdir(L"notes");
    REQUIRE(!appdata.empty() && !notes_dir.empty());

    const std::wstring md_path = notes_dir + L"\\doc.md";
    const std::wstring txt_path = notes_dir + L"\\plain.txt";
    REQUIRE(write_utf8_file(md_path, "# H1\r\nhello\r\n"));
    REQUIRE(write_utf8_file(txt_path, "hello\r\n"));

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());

    const OpenFileOutcome md_res = coord.open_file_from_wide_path(md_path);
    REQUIRE(md_res.status == OpenFileStatus::Ok);
    const NoteId md_id = md_res.note_id;

    const OpenFileOutcome txt_res = coord.open_file_from_wide_path(txt_path);
    REQUIRE(txt_res.status == OpenFileStatus::Ok);
    const NoteId txt_id = txt_res.note_id;

    const NoteId temp_id = coord.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    CHECK_EQ(::IsWindowVisible(main_win.hwnd()), FALSE);
    main_win.select_note(md_id);

    ClassicInfoTip& tip = main_win.info_tip();

    // Caption Close button.
    const POINT close_pt = center_of(main_win.title_button_rect_px(5));
    send_mouse_move(main_win.hwnd(), close_pt.x, close_pt.y);
    CHECK(tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), 5);
    CHECK(tip.current_text() == L"Close to Tray");

    // NotePaneView Left Panel toggle button.
    const POINT lp_pt = center_of(main_win.note_pane().left_panel_button_rect_px());
    send_mouse_move(main_win.hwnd(), lp_pt.x, lp_pt.y);
    CHECK(tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), 100);
    CHECK(tip.current_text() == L"Toggle Left Panel (Ctrl+B)");

    // NotePaneView Mode toggle button.
    const POINT mode_pt = center_of(main_win.note_pane().mode_button_rect_px());
    send_mouse_move(main_win.hwnd(), mode_pt.x, mode_pt.y);
    CHECK(tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), 101);
    CHECK(tip.current_text() == L"Edit Mode (Ctrl+E)");

    // NotePaneView Chapters toggle button (.md note).
    const POINT chap_pt = center_of(main_win.note_pane().chapters_button_rect_px());
    send_mouse_move(main_win.hwnd(), chap_pt.x, chap_pt.y);
    CHECK(tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), 102);
    CHECK(tip.current_text() == L"Toggle Chapters Panel (Ctrl+\\)");

    // SearchBar clear button hidden when empty, active with zone 10 when non-empty.
    CHECK(rect_is_empty(main_win.search_bar().clear_button_rect_px()));
    ::SetWindowTextW(main_win.search_edit_hwnd(), L"doc");
    const RECT clear_rc = main_win.search_bar().clear_button_rect_px();
    REQUIRE(!rect_is_empty(clear_rc));
    const POINT clear_pt = center_of(clear_rc);
    send_mouse_move(main_win.hwnd(), clear_pt.x, clear_pt.y);
    CHECK(tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), 10);
    CHECK(tip.current_text() == L"Clear Search (Esc)");
    ::SetWindowTextW(main_win.search_edit_hwnd(), L"");
    CHECK(rect_is_empty(main_win.search_bar().clear_button_rect_px()));

    // Opened note header title shows full filesystem path ending with doc.md.
    const RECT md_lp_rc = main_win.note_pane().left_panel_button_rect_px();
    const RECT md_mode_rc = main_win.note_pane().mode_button_rect_px();
    const int hx_left = static_cast<int>(md_lp_rc.right) + 8;
    const int hx_right = static_cast<int>(md_mode_rc.left) - 8;
    REQUIRE(hx_left < hx_right);
    const int hx = (hx_left + hx_right) / 2;
    const int hy = static_cast<int>(center_of(md_mode_rc).y);
    send_mouse_move(main_win.hwnd(), hx, hy);
    CHECK(tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), 103);
    CHECK(tip.current_text().ends_with(L"doc.md"));

    // Temporary note header title has no path tooltip.
    main_win.select_note(temp_id);
    const RECT temp_lp_rc = main_win.note_pane().left_panel_button_rect_px();
    const RECT temp_mode_rc = main_win.note_pane().mode_button_rect_px();
    const int tx_left = static_cast<int>(temp_lp_rc.right) + 8;
    const int tx_right = static_cast<int>(temp_mode_rc.left) - 8;
    REQUIRE(tx_left < tx_right);
    const int tx = (tx_left + tx_right) / 2;
    const int ty = static_cast<int>(center_of(temp_mode_rc).y);
    CHECK(!main_win.note_pane().hit_test_tooltip(coord.store(), tx, ty).has_value());
    send_mouse_move(main_win.hwnd(), tx, ty);
    CHECK(!tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), -1);

    // Plain .txt note has no Chapters button tooltip.
    main_win.select_note(txt_id);
    CHECK(rect_is_empty(main_win.note_pane().chapters_button_rect_px()));

    // Dismissal messages clear an armed tooltip immediately.
    auto arm_close_tip = [&]() {
        const POINT p = center_of(main_win.title_button_rect_px(5));
        send_mouse_move(main_win.hwnd(), p.x, p.y);
        CHECK(tip.is_timer_armed());
    };

    arm_close_tip();
    ::SendMessageW(main_win.hwnd(), WM_MOUSELEAVE, 0, 0);
    CHECK(!tip.is_timer_armed());
    CHECK(!tip.is_shown());
    CHECK_EQ(tip.active_zone_id(), -1);

    arm_close_tip();
    ::SendMessageW(main_win.hwnd(), WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 0), 0);
    CHECK(!tip.is_timer_armed());
    CHECK(!tip.is_shown());
    CHECK_EQ(tip.active_zone_id(), -1);

    arm_close_tip();
    ::SendMessageW(main_win.hwnd(), WM_LBUTTONDOWN, 0, MAKELPARAM(1, 1));
    CHECK(!tip.is_timer_armed());
    CHECK(!tip.is_shown());
    CHECK_EQ(tip.active_zone_id(), -1);

    // Hidden PopOutWindow bound to .txt note.
    PopOutWindowState pop_state{txt_id, LayerMode::Normal, WindowBounds{120, 120, 480, 360}, false};
    PopOutWindow* pop = coord.open_or_focus_popout(txt_id, &pop_state, false);
    REQUIRE(pop != nullptr);
    CHECK_EQ(::IsWindowVisible(pop->hwnd()), FALSE);

    const POINT pop_close = center_of(pop->title_button_rect_px(5));
    send_mouse_move(pop->hwnd(), pop_close.x, pop_close.y);
    CHECK(pop->info_tip().is_timer_armed());
    CHECK_EQ(pop->info_tip().active_zone_id(), 5);
    CHECK(pop->info_tip().current_text() == L"Close Pop-Out");

    CHECK(rect_is_empty(pop->note_pane().left_panel_button_rect_px()));
    CHECK(rect_is_empty(pop->note_pane().chapters_button_rect_px()));

    const POINT pop_mode = center_of(pop->note_pane().mode_button_rect_px());
    send_mouse_move(pop->hwnd(), pop_mode.x, pop_mode.y);
    CHECK(pop->info_tip().is_timer_armed());
    CHECK_EQ(pop->info_tip().active_zone_id(), 101);

    coord.close_all_popouts();
    main_win.destroy();
}

TEST(SliceUx2_InfoTipAndTooltips,
     MainAndPopOut_ShortcutsNoteSwitchAndSearchClear_InvalidateStaleInfoTip) {
    ScopedTempDir tmp(L"Ux2_StaleTip");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring notes_dir = tmp.create_subdir(L"notes");
    REQUIRE(!appdata.empty() && !notes_dir.empty());

    const std::wstring md_path = notes_dir + L"\\doc.md";
    REQUIRE(write_utf8_file(md_path, "# H1\r\nbody\r\n"));

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());

    const OpenFileOutcome md_res = coord.open_file_from_wide_path(md_path);
    REQUIRE(md_res.status == OpenFileStatus::Ok);
    const NoteId md_id = md_res.note_id;

    const NoteId temp_id = coord.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    CHECK_EQ(::IsWindowVisible(main_win.hwnd()), FALSE);

    PopOutWindowState pop_state{md_id, LayerMode::Normal, WindowBounds{140, 140, 560, 400}, false};
    PopOutWindow* pop = coord.open_or_focus_popout(md_id, &pop_state, false);
    REQUIRE(pop != nullptr);
    CHECK_EQ(::IsWindowVisible(pop->hwnd()), FALSE);

    auto hover_and_pop = [&](HWND owner, ClassicInfoTip& tip, int x, int y) {
        send_mouse_move(owner, x, y);
        CHECK(tip.is_timer_armed());
        ::SendMessageW(tip.hwnd(), WM_TIMER, ClassicInfoTip::kHoverTimerId, 0);
        CHECK(tip.is_shown());
        CHECK(!tip.is_visible());
    };

    auto assert_cleared_and_reset = [&](ClassicInfoTip& tip) {
        CHECK(!tip.is_shown());
        CHECK(!tip.is_timer_armed());
        CHECK_EQ(tip.active_zone_id(), -1);
        // Reset only after asserting so any stale-tip failure does not cascade into later steps.
        tip.hide();
    };

    // 1. MainWindow Ctrl+E while hovering Mode button.
    main_win.select_note(md_id);
    const POINT mode_pt = center_of(main_win.note_pane().mode_button_rect_px());
    hover_and_pop(main_win.hwnd(), main_win.info_tip(), mode_pt.x, mode_pt.y);
    CHECK(main_win.info_tip().current_text() == L"Edit Mode (Ctrl+E)");
    CHECK(main_win.handle_shortcut('E', true, false));
    assert_cleared_and_reset(main_win.info_tip());

    // 2. MainWindow Ctrl+\ while hovering Chapters button (then reopen Chapters).
    const POINT chap_pt = center_of(main_win.note_pane().chapters_button_rect_px());
    hover_and_pop(main_win.hwnd(), main_win.info_tip(), chap_pt.x, chap_pt.y);
    CHECK_EQ(main_win.info_tip().active_zone_id(), 102);
    CHECK(main_win.handle_shortcut(VK_OEM_5, true, false));
    assert_cleared_and_reset(main_win.info_tip());
    CHECK(main_win.handle_shortcut(VK_OEM_5, true, false));

    // 3. MainWindow Ctrl+Shift+L while hovering Layer Normal button.
    const POINT layer_pt = center_of(main_win.title_button_rect_px(0));
    hover_and_pop(main_win.hwnd(), main_win.info_tip(), layer_pt.x, layer_pt.y);
    CHECK(main_win.handle_shortcut('L', true, true));
    assert_cleared_and_reset(main_win.info_tip());

    // 4. MainWindow select_note (.md -> temp_id) while hovering Chapters button.
    const POINT chap_pt2 = center_of(main_win.note_pane().chapters_button_rect_px());
    hover_and_pop(main_win.hwnd(), main_win.info_tip(), chap_pt2.x, chap_pt2.y);
    main_win.select_note(temp_id);
    assert_cleared_and_reset(main_win.info_tip());

    // 5. MainWindow VK_ESCAPE search clear while hovering inline clear button.
    ::SetWindowTextW(main_win.search_edit_hwnd(), L"zzz");
    const RECT clear_rc = main_win.search_bar().clear_button_rect_px();
    REQUIRE(!rect_is_empty(clear_rc));
    const POINT clear_pt = center_of(clear_rc);
    hover_and_pop(main_win.hwnd(), main_win.info_tip(), clear_pt.x, clear_pt.y);
    CHECK_EQ(main_win.info_tip().active_zone_id(), 10);
    ::SendMessageW(main_win.search_edit_hwnd(), WM_KEYDOWN, VK_ESCAPE, 0);
    assert_cleared_and_reset(main_win.info_tip());

    // 6. MainWindow close_opened_note while hovering .md Chapters button.
    main_win.select_note(md_id);
    const POINT chap_pt3 = center_of(main_win.note_pane().chapters_button_rect_px());
    hover_and_pop(main_win.hwnd(), main_win.info_tip(), chap_pt3.x, chap_pt3.y);
    CHECK(coord.close_opened_note(md_id));
    assert_cleared_and_reset(main_win.info_tip());

    // 7. PopOutWindow Ctrl+E and Ctrl+Shift+L on a temporary note pop-out.
    PopOutWindowState pop2_state{temp_id, LayerMode::Normal, WindowBounds{180, 180, 520, 380},
                                 false};
    PopOutWindow* pop2 = coord.open_or_focus_popout(temp_id, &pop2_state, false);
    REQUIRE(pop2 != nullptr);
    CHECK_EQ(::IsWindowVisible(pop2->hwnd()), FALSE);

    const POINT p2_mode = center_of(pop2->note_pane().mode_button_rect_px());
    hover_and_pop(pop2->hwnd(), pop2->info_tip(), p2_mode.x, p2_mode.y);
    CHECK(pop2->handle_shortcut('E', true, false));
    assert_cleared_and_reset(pop2->info_tip());

    const POINT p2_layer = center_of(pop2->title_button_rect_px(0));
    hover_and_pop(pop2->hwnd(), pop2->info_tip(), p2_layer.x, p2_layer.y);
    CHECK(pop2->handle_shortcut('L', true, true));
    assert_cleared_and_reset(pop2->info_tip());

    // 8. Positive control: MainWindow Ctrl+B already hides active InfoTip.
    const POINT lp_pt = center_of(main_win.note_pane().left_panel_button_rect_px());
    hover_and_pop(main_win.hwnd(), main_win.info_tip(), lp_pt.x, lp_pt.y);
    CHECK(main_win.handle_shortcut('B', true, false));
    assert_cleared_and_reset(main_win.info_tip());

    coord.close_all_popouts();
    main_win.destroy();
}

TEST(SliceUx2_InfoTipAndTooltips,
     MainWindow_OpenedNoteRowTooltipTempExclusionAndScrollMoveSizeCaptureDismissals) {
    ScopedTempDir tmp(L"Ux2_RowTipDismiss");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring notes_dir = tmp.create_subdir(L"notes");
    REQUIRE(!appdata.empty() && !notes_dir.empty());

    const std::wstring md_path = notes_dir + L"\\doc.md";
    REQUIRE(write_utf8_file(md_path, "# Heading\r\nbody\r\n"));

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());

    const NoteId temp_id = coord.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    CHECK_EQ(::IsWindowVisible(main_win.hwnd()), FALSE);
    ClassicInfoTip& tip = main_win.info_tip();

    // With only a temporary note present, scanning Left Panel list rows must never arm a row tip.
    const RECT list_rc = main_win.left_list_rect_px();
    REQUIRE(!rect_is_empty(list_rc));
    const int list_x = static_cast<int>((list_rc.left + list_rc.right) / 2);
    bool armed_temp_row_tip = false;
    for (int y = static_cast<int>(list_rc.top) + 2; y < static_cast<int>(list_rc.bottom); y += 4) {
        send_mouse_move(main_win.hwnd(), list_x, y);
        if (tip.is_timer_armed() && tip.active_zone_id() >= 1000) {
            armed_temp_row_tip = true;
            break;
        }
    }
    CHECK(!armed_temp_row_tip);

    // Open a .md file: scanning Left Panel list rows must arm an Opened Note row path tooltip.
    const OpenFileOutcome md_res = coord.open_file_from_wide_path(md_path);
    REQUIRE(md_res.status == OpenFileStatus::Ok);
    int opened_row_y = -1;
    for (int y = static_cast<int>(list_rc.top) + 2; y < static_cast<int>(list_rc.bottom); y += 4) {
        send_mouse_move(main_win.hwnd(), list_x, y);
        if (tip.is_timer_armed() && tip.active_zone_id() >= 1000) {
            opened_row_y = y;
            break;
        }
    }
    REQUIRE(opened_row_y >= 0);
    CHECK(tip.current_text().ends_with(L"doc.md"));

    // Non-header Middle Panel body pixel returns no NotePaneView tooltip.
    const RECT mode_rc = main_win.note_pane().mode_button_rect_px();
    CHECK(!main_win.note_pane()
               .hit_test_tooltip(coord.store(), static_cast<int>(mode_rc.left),
                                 static_cast<int>(mode_rc.bottom) + 40)
               .has_value());

    // WM_MOUSEWHEEL, WM_MOVE, WM_SIZE, and WM_CAPTURECHANGED each dismiss an active InfoTip.
    auto arm_row_tip = [&]() {
        send_mouse_move(main_win.hwnd(), list_x, opened_row_y);
        CHECK(tip.is_timer_armed());
        ::SendMessageW(tip.hwnd(), WM_TIMER, ClassicInfoTip::kHoverTimerId, 0);
        CHECK(tip.is_shown());
    };

    arm_row_tip();
    ::SendMessageW(main_win.hwnd(), WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(10, 10));
    CHECK(!tip.is_shown());
    CHECK(!tip.is_timer_armed());

    arm_row_tip();
    ::SendMessageW(main_win.hwnd(), WM_MOVE, 0, MAKELPARAM(100, 100));
    CHECK(!tip.is_shown());
    CHECK(!tip.is_timer_armed());

    arm_row_tip();
    ::SendMessageW(main_win.hwnd(), WM_SIZE, SIZE_RESTORED, MAKELPARAM(960, 640));
    CHECK(!tip.is_shown());
    CHECK(!tip.is_timer_armed());

    arm_row_tip();
    ::SendMessageW(main_win.hwnd(), WM_CAPTURECHANGED, 0, 0);
    CHECK(!tip.is_shown());
    CHECK(!tip.is_timer_armed());

    main_win.destroy();
}
