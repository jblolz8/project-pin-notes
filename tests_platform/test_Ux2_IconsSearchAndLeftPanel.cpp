#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/ClassicInfoTip.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MainWindow.hpp"
#include "ui/NotePaneView.hpp"
#include "ui/PopOutWindow.hpp"
#include "ui/SearchBar.hpp"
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

using pin_notes::core::ChaptersVisibility;
using pin_notes::core::ChromeHitConfig;
using pin_notes::core::ChromeHitZone;
using pin_notes::core::LayerMode;
using pin_notes::core::MainWindowLayout;
using pin_notes::core::NoteFormat;
using pin_notes::core::NoteId;
using pin_notes::core::PointPx;
using pin_notes::core::PopOutWindowLayout;
using pin_notes::core::PopOutWindowState;
using pin_notes::core::RectPx;
using pin_notes::core::SizeDip;
using pin_notes::core::SizePx;
using pin_notes::core::WindowBounds;
using pin_notes::core::hit_test_chrome;
using pin_notes::core::kInvalidNoteId;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::platform::make_session_io;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::ClassicCaptionButtonSpec;
using pin_notes::ui::ClassicIcon;
using pin_notes::ui::ClassicInfoTip;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::FontLoader;
using pin_notes::ui::MainWindow;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::SearchBar;
using pin_notes::ui::SearchBarCallbacks;
using pin_notes::ui::ThemePalette;
using pin_notes::ui::Win98ChromeMetrics;
using pin_notes::ui::compute_win98_caption_buttons;
using pin_notes::ui::compute_win98_main_layout;
using pin_notes::ui::compute_win98_popout_layout;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::dip_to_px;
using pin_notes::ui::draw_pixel_icon;
using pin_notes::ui::next_word_end;
using pin_notes::ui::paint_win98_caption_buttons;
using pin_notes::ui::prev_word_start;
using pin_notes::ui::win98_chrome_metrics;

constexpr COLORREF kBgColor = RGB(212, 208, 200);
constexpr COLORREF kPrimaryInk = RGB(0, 0, 0);
constexpr COLORREF kAccentBlue = RGB(10, 36, 106);
constexpr COLORREF kBrushSentinel = RGB(12, 34, 56);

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

std::wstring get_window_text_w(HWND hwnd) {
    const int len = ::GetWindowTextLengthW(hwnd);
    if (len <= 0) {
        return {};
    }
    std::wstring buf(static_cast<std::size_t>(len) + 1u, L'\0');
    const int got = ::GetWindowTextW(hwnd, buf.data(), len + 1);
    buf.resize(static_cast<std::size_t>(std::max(0, got)));
    return buf;
}

struct SearchHostState {
    SearchBar* bar = nullptr;
};

constexpr wchar_t kSearchHostClass[] = L"PinNotesUx2SearchHostClass";

LRESULT CALLBACK search_host_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) noexcept {
    auto* st = reinterpret_cast<SearchHostState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (st != nullptr && st->bar != nullptr && msg == WM_COMMAND) {
        if (st->bar->handle_command(wparam, lparam)) {
            return 0;
        }
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

class ScopedSearchHost {
public:
    explicit ScopedSearchHost(SearchBar* bar) {
        state_.bar = bar;
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &search_host_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = kSearchHostClass;
        ::RegisterClassExW(&wc);
        hwnd_ = ::CreateWindowExW(0, kSearchHostClass, L"", WS_POPUP, 0, 0, 300, 80, nullptr,
                                  nullptr, ::GetModuleHandleW(nullptr), nullptr);
        if (hwnd_ != nullptr) {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state_));
        }
    }

    ~ScopedSearchHost() noexcept {
        if (hwnd_ != nullptr) {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            ::DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
    }

    HWND hwnd() const noexcept { return hwnd_; }

private:
    SearchHostState state_{};
    HWND hwnd_ = nullptr;
};

}  // namespace

TEST(SliceUx2_PixelIcons, AllTenIconsRenderNonBlankInkAt1xAnd15xAndDegenerateNoOp) {
    const std::array<ClassicIcon, 10> all_icons = {{
        ClassicIcon::LayerNormal,
        ClassicIcon::LayerTop,
        ClassicIcon::LayerDesktop,
        ClassicIcon::Search,
        ClassicIcon::EditPencil,
        ClassicIcon::ViewPage,
        ClassicIcon::LeftPanel,
        ClassicIcon::Chapters,
        ClassicIcon::LockOpen,
        ClassicIcon::LockClosed,
    }};

    for (float scale : {1.0f, 1.5f}) {
        const int rw = dip_to_px(20.0f, scale);
        const int rh = dip_to_px(18.0f, scale);
        DibCanvas canvas(rw + 12, rh + 12);
        REQUIRE(canvas.valid());
        const RECT rc{6, 6, 6 + rw, 6 + rh};

        for (ClassicIcon icon : all_icons) {
            canvas.clear(kBgColor);
            ::SetDCBrushColor(canvas.dc.get(), kBrushSentinel);
            draw_pixel_icon(canvas.dc.get(), rc, icon, kPrimaryInk, scale, kAccentBlue);
            ::GdiFlush();

            CHECK_EQ(::GetDCBrushColor(canvas.dc.get()), kBrushSentinel);

            std::size_t primary_inside = 0;
            std::size_t accent_inside = 0;
            std::size_t outside_bleed = 0;
            for (int y = 0; y < canvas.h; ++y) {
                for (int x = 0; x < canvas.w; ++x) {
                    const COLORREF c = canvas.at(x, y);
                    const bool inside =
                        (x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom);
                    if (c == kBgColor) {
                        continue;
                    }
                    if (!inside) {
                        ++outside_bleed;
                    } else if (c == kPrimaryInk) {
                        ++primary_inside;
                    } else if (c == kAccentBlue) {
                        ++accent_inside;
                    }
                }
            }

            CHECK(primary_inside >= 12u);
            CHECK_EQ(outside_bleed, std::size_t{0});
            if (icon == ClassicIcon::LayerDesktop || icon == ClassicIcon::LeftPanel) {
                CHECK(accent_inside >= 8u);
            }
        }
    }

    // Degenerate rects, nullptr DC, and extreme/NaN DPI scales must be safe no-ops / zero bleed.
    draw_pixel_icon(nullptr, RECT{0, 0, 16, 16}, ClassicIcon::Search, kPrimaryInk, 1.0f);
    DibCanvas tiny(16, 16);
    REQUIRE(tiny.valid());
    tiny.clear(kBgColor);
    draw_pixel_icon(tiny.dc.get(), RECT{4, 4, 4, 4}, ClassicIcon::Search, kPrimaryInk, 1.0f);
    draw_pixel_icon(tiny.dc.get(), RECT{8, 8, 2, 2}, ClassicIcon::EditPencil, kPrimaryInk, 1.0f);
    ::GdiFlush();
    for (int y = 0; y < tiny.h; ++y) {
        for (int x = 0; x < tiny.w; ++x) {
            CHECK_EQ(tiny.at(x, y), kBgColor);
        }
    }

    // Extreme DPI & NaN scale stay clipped inside rect with zero bleed.
    for (float bad_scale : {std::numeric_limits<float>::quiet_NaN(), -2.0f, 0.0f, 2.0e8f}) {
        tiny.clear(kBgColor);
        const RECT clip_rc{2, 2, 14, 14};
        draw_pixel_icon(tiny.dc.get(), clip_rc, ClassicIcon::LockClosed, kPrimaryInk, bad_scale);
        ::GdiFlush();
        for (int y = 0; y < tiny.h; ++y) {
            for (int x = 0; x < tiny.w; ++x) {
                const bool inside = (x >= clip_rc.left && x < clip_rc.right &&
                                     y >= clip_rc.top && y < clip_rc.bottom);
                if (!inside) {
                    CHECK_EQ(tiny.at(x, y), kBgColor);
                }
            }
        }
    }
}

TEST(SliceUx2_CaptionButtons, Uniform16x14IconButtonsAt300And900DipAndDpiBorderClearance) {
    constexpr int kResizeBorderDip = 6;
    const ThemePalette& pal = default_win98_theme().palette;

    for (float width_dip : {300.0f, 900.0f}) {
        for (float scale : {1.0f, 1.25f, 1.5f, 1.75f, 2.25f}) {
            const SizePx win_px{dip_to_px(width_dip, scale), dip_to_px(260.0f, scale)};
            const SizeDip actual_dip{
                static_cast<float>(win_px.width) / scale,
                static_cast<float>(win_px.height) / scale,
            };
            const PopOutWindowLayout layout = compute_win98_popout_layout(
                actual_dip, NoteFormat::Markdown, ChaptersVisibility::Collapsed, false);
            const std::array<ClassicCaptionButtonSpec, 6> btns = compute_win98_caption_buttons(
                layout.title_bar, win_px, scale, false, kResizeBorderDip, LayerMode::AlwaysOnTop);

            const int expected_w = std::max(12, dip_to_px(16.0f, scale));
            for (std::size_t i = 0; i < 6; ++i) {
                CHECK_EQ(btns[i].rect.width, expected_w);
                CHECK(btns[i].rect.height >= 10);
                CHECK_EQ(btns[i].rect.height, btns[0].rect.height);
            }
            CHECK(!btns[0].active);
            CHECK(btns[1].active);
            CHECK(!btns[2].active);

            // 1px gap between layer buttons, >= 4px gap before Minimize, 0px Min/Max, >= 2px Close.
            const int expected_layer_gap = std::max(1, dip_to_px(1.0f, scale));
            const int expected_min_group_gap = std::max(4, dip_to_px(4.0f, scale));
            CHECK_EQ(btns[1].rect.x - (btns[0].rect.x + btns[0].rect.width), expected_layer_gap);
            CHECK_EQ(btns[2].rect.x - (btns[1].rect.x + btns[1].rect.width), expected_layer_gap);
            CHECK(btns[3].rect.x - (btns[2].rect.x + btns[2].rect.width) >= expected_min_group_gap);
            CHECK_EQ(btns[3].rect.x + btns[3].rect.width, btns[4].rect.x);
            CHECK(btns[5].rect.x - (btns[4].rect.x + btns[4].rect.width) >= 2);

            // BUG-005: all 4 corners + center hit-test as Client across fractional DPI scales.
            std::array<RectPx, 6> interactive{};
            for (std::size_t i = 0; i < 6; ++i) {
                interactive[i] = btns[i].rect;
            }
            const Win98ChromeMetrics cm = win98_chrome_metrics(false);
            ChromeHitConfig cfg{};
            cfg.resize_border_dip = kResizeBorderDip;
            cfg.caption_height_dip = cm.caption_height_dip;
            cfg.dpi_scale = scale;
            cfg.maximized = false;
            for (const RectPx& r : interactive) {
                CHECK_EQ(hit_test_chrome(win_px, PointPx{r.x, r.y}, cfg, interactive),
                         ChromeHitZone::Client);
                CHECK_EQ(
                    hit_test_chrome(win_px, PointPx{r.x + r.width - 1, r.y + r.height - 1}, cfg,
                                    interactive),
                    ChromeHitZone::Client);
            }
        }
    }

    // Verify shared paint_win98_caption_buttons draws ink inside all 6 buttons on an offscreen DIB.
    const SizePx win_px{320, 48};
    const PopOutWindowLayout layout = compute_win98_popout_layout(
        SizeDip{320.0f, 48.0f}, NoteFormat::Markdown, ChaptersVisibility::Collapsed, false);
    const auto btns = compute_win98_caption_buttons(layout.title_bar, win_px, 1.0f, false,
                                                    kResizeBorderDip, LayerMode::DesktopPinned);
    DibCanvas canvas(320, 48);
    REQUIRE(canvas.valid());
    canvas.clear(RGB(10, 36, 106));

    UniqueGdiObject<HBRUSH> br_chrome(::CreateSolidBrush(pal.chrome_face));
    UniqueGdiObject<HPEN> p_hi(::CreatePen(PS_SOLID, 1, pal.highlight));
    UniqueGdiObject<HPEN> p_face(::CreatePen(PS_SOLID, 1, pal.chrome_face));
    UniqueGdiObject<HPEN> p_sh(::CreatePen(PS_SOLID, 1, pal.shadow));
    UniqueGdiObject<HPEN> p_dark(::CreatePen(PS_SOLID, 1, pal.dark_shadow));

    paint_win98_caption_buttons(canvas.dc.get(), btns, -1, false, 1.0f, pal, br_chrome.get(),
                                p_hi.get(), p_face.get(), p_sh.get(), p_dark.get());
    ::GdiFlush();

    for (std::size_t i = 0; i < 6; ++i) {
        const RectPx& r = btns[i].rect;
        std::size_t ink = 0;
        for (int y = r.y + 2; y < r.y + r.height - 2; ++y) {
            for (int x = r.x + 2; x < r.x + r.width - 2; ++x) {
                const COLORREF c = canvas.at(x, y);
                if (c == pal.text_primary || c == pal.title_active_left) {
                    ++ink;
                }
            }
        }
        CHECK(ink >= 8u);
    }
}

TEST(SliceUx2_SearchBar, WordBoundaryHelpersMatrix) {
    // Empty and clamped carets.
    CHECK_EQ(prev_word_start(L"", 0), std::size_t{0});
    CHECK_EQ(prev_word_start(L"", 99), std::size_t{0});
    CHECK_EQ(next_word_end(L"", 0), std::size_t{0});
    CHECK_EQ(next_word_end(L"", 99), std::size_t{0});

    // Spaces and basic words.
    CHECK_EQ(prev_word_start(L"hello world", 11), std::size_t{6});
    CHECK_EQ(prev_word_start(L"hello world", 6), std::size_t{0});
    CHECK_EQ(prev_word_start(L"hello   ", 8), std::size_t{0});
    CHECK_EQ(prev_word_start(L"   ", 3), std::size_t{0});
    CHECK_EQ(prev_word_start(L"hello world", 0), std::size_t{0});

    CHECK_EQ(next_word_end(L"hello world", 0), std::size_t{5});
    CHECK_EQ(next_word_end(L"hello world", 5), std::size_t{11});
    CHECK_EQ(next_word_end(L"   hello", 0), std::size_t{8});
    CHECK_EQ(next_word_end(L"   ", 0), std::size_t{3});
    CHECK_EQ(next_word_end(L"hello world", 11), std::size_t{11});

    // Punctuation boundaries.
    CHECK_EQ(prev_word_start(L"foo-bar.txt", 11), std::size_t{8});
    CHECK_EQ(prev_word_start(L"foo-bar.txt", 8), std::size_t{7});
    CHECK_EQ(prev_word_start(L"foo-bar.txt", 7), std::size_t{4});
    CHECK_EQ(prev_word_start(L"foo-bar.txt", 4), std::size_t{3});
    CHECK_EQ(prev_word_start(L"foo-bar.txt", 3), std::size_t{0});

    CHECK_EQ(next_word_end(L"foo-bar.txt", 0), std::size_t{3});
    CHECK_EQ(next_word_end(L"foo-bar.txt", 3), std::size_t{4});
    CHECK_EQ(next_word_end(L"foo-bar.txt", 4), std::size_t{7});
    CHECK_EQ(next_word_end(L"foo-bar.txt", 7), std::size_t{8});
    CHECK_EQ(next_word_end(L"foo-bar.txt", 8), std::size_t{11});

    // Unicode words.
    CHECK_EQ(prev_word_start(L"caf\u00E9 \u00FCber", 9), std::size_t{5});
    CHECK_EQ(prev_word_start(L"caf\u00E9 \u00FCber", 5), std::size_t{0});
    CHECK_EQ(next_word_end(L"caf\u00E9 \u00FCber", 0), std::size_t{4});
    CHECK_EQ(next_word_end(L"caf\u00E9 \u00FCber", 4), std::size_t{9});
}

TEST(SliceUx2_SearchBar, SubclassedHiddenHwndKeyboardShortcutsAndClearButtonHitTest) {
    SearchBar bar{};
    ScopedSearchHost host(&bar);
    REQUIRE(host.hwnd() != nullptr);
    CHECK(::IsWindowVisible(host.hwnd()) == FALSE);

    std::vector<std::string> queries;
    std::vector<int> nav_deltas;
    int activate_count = 0;
    int escape_to_note_count = 0;

    SearchBarCallbacks cbs{};
    cbs.on_query_changed = [&](std::string q) { queries.push_back(std::move(q)); };
    cbs.on_navigate = [&](int d) { nav_deltas.push_back(d); };
    cbs.on_activate_selected = [&]() { ++activate_count; };
    cbs.on_escape_to_note = [&]() { ++escape_to_note_count; };

    REQUIRE(bar.create(host.hwnd(), ::GetModuleHandleW(nullptr), &default_win98_theme(), 1.0f, 3001));
    bar.set_callbacks(std::move(cbs));
    bar.update_layout(RECT{4, 4, 240, 30}, true, 1.0f);
    REQUIRE(bar.edit_hwnd() != nullptr);

    // Clear button is hidden (empty rect) when query is empty.
    CHECK(bar.clear_button_rect_px().right <= bar.clear_button_rect_px().left);

    bool fake_ctrl = false;
    bar.set_key_state_hook([&](int vk) -> SHORT {
        if (vk == VK_CONTROL && fake_ctrl) {
            return static_cast<SHORT>(0x8000);
        }
        return 0;
    });

    // Populate text -> clear button becomes active & non-empty.
    ::SetWindowTextW(bar.edit_hwnd(), L"alpha beta gamma");
    CHECK_EQ(bar.query_utf8(), std::string("alpha beta gamma"));
    CHECK(bar.clear_button_rect_px().right > bar.clear_button_rect_px().left);

    // Ctrl+A selects entire text.
    ::SendMessageW(bar.edit_hwnd(), EM_SETSEL, 0, 0);
    fake_ctrl = true;
    ::SendMessageW(bar.edit_hwnd(), WM_KEYDOWN, 'A', 0);
    ::SendMessageW(bar.edit_hwnd(), WM_CHAR, 0x01, 0);
    DWORD sel_s = 0, sel_e = 0;
    ::SendMessageW(bar.edit_hwnd(), EM_GETSEL, reinterpret_cast<WPARAM>(&sel_s),
                   reinterpret_cast<LPARAM>(&sel_e));
    CHECK_EQ(sel_s, DWORD{0});
    CHECK_EQ(sel_e, DWORD{16});

    // Ctrl+Backspace at end deletes "gamma" and suppresses 0x7F control character.
    ::SendMessageW(bar.edit_hwnd(), EM_SETSEL, 16, 16);
    ::SendMessageW(bar.edit_hwnd(), WM_KEYDOWN, VK_BACK, 0);
    ::SendMessageW(bar.edit_hwnd(), WM_CHAR, 0x7F, 0);
    CHECK(get_window_text_w(bar.edit_hwnd()) == L"alpha beta ");

    // Ctrl+Delete at start deletes "alpha".
    ::SendMessageW(bar.edit_hwnd(), EM_SETSEL, 0, 0);
    ::SendMessageW(bar.edit_hwnd(), WM_KEYDOWN, VK_DELETE, 0);
    CHECK(get_window_text_w(bar.edit_hwnd()) == L" beta ");
    fake_ctrl = false;

    // Up / Down / Enter callbacks.
    ::SendMessageW(bar.edit_hwnd(), WM_KEYDOWN, VK_DOWN, 0);
    ::SendMessageW(bar.edit_hwnd(), WM_KEYDOWN, VK_UP, 0);
    ::SendMessageW(bar.edit_hwnd(), WM_KEYDOWN, VK_RETURN, 0);
    ::SendMessageW(bar.edit_hwnd(), WM_CHAR, VK_RETURN, 0);
    REQUIRE(nav_deltas.size() == 2u);
    CHECK_EQ(nav_deltas[0], 1);
    CHECK_EQ(nav_deltas[1], -1);
    CHECK_EQ(activate_count, 1);

    // Escape once clears non-empty search text; Escape again invokes on_escape_to_note.
    ::SendMessageW(bar.edit_hwnd(), WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(bar.query_utf8().empty());
    CHECK_EQ(escape_to_note_count, 0);
    CHECK(bar.clear_button_rect_px().right <= bar.clear_button_rect_px().left);

    ::SendMessageW(bar.edit_hwnd(), WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK_EQ(escape_to_note_count, 1);

    // Clicking inline X clear button clears non-empty query.
    ::SetWindowTextW(bar.edit_hwnd(), L"find me");
    const RECT clr = bar.clear_button_rect_px();
    REQUIRE(clr.right > clr.left && clr.bottom > clr.top);
    const int cx = (clr.left + clr.right) / 2;
    const int cy = (clr.top + clr.bottom) / 2;
    CHECK(bar.hit_clear_button(cx, cy));
    CHECK(bar.handle_lbutton_down(cx, cy));
    CHECK(bar.handle_lbutton_up(cx, cy));
    CHECK(bar.query_utf8().empty());

    bar.destroy();
    CHECK(bar.edit_hwnd() == nullptr);
}

TEST(SliceUx2_ClassicInfoTip, HiddenNonActivatingExStylesUpdateHoverHideAndPopupClamping) {
    FontLoader fonts{};
    fonts.load_default(nullptr);
    ScopedHiddenWindow owner(L"Ux2InfoTipOwner");
    REQUIRE(owner.valid());
    CHECK(::IsWindowVisible(owner.hwnd()) == FALSE);

    const HWND fg_before = ::GetForegroundWindow();

    ClassicInfoTip tip{};
    REQUIRE(tip.create(::GetModuleHandleW(nullptr), &fonts, &default_win98_theme()));
    REQUIRE(tip.hwnd() != nullptr);
    CHECK(::IsWindowVisible(tip.hwnd()) == FALSE);

    const LONG_PTR ex = ::GetWindowLongPtrW(tip.hwnd(), GWL_EXSTYLE);
    CHECK((ex & WS_EX_NOACTIVATE) != 0);
    CHECK((ex & WS_EX_TOOLWINDOW) != 0);
    CHECK((ex & WS_EX_TOPMOST) != 0);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(tip.hwnd(), GWLP_HWNDPARENT)) == nullptr);

    // Hover update arms delay timer without stealing focus or popping visible on hidden owner.
    tip.update_hover(owner.hwnd(), 7, RECT{10, 10, 30, 28}, L"Toggle Left Panel (Ctrl+B)", 1.0f);
    CHECK_EQ(tip.active_zone_id(), 7);
    CHECK(tip.current_text() == L"Toggle Left Panel (Ctrl+B)");
    CHECK(tip.is_timer_armed());
    CHECK(::IsWindowVisible(tip.hwnd()) == FALSE);
    CHECK(::GetForegroundWindow() == fg_before);

    // Immediate show computes screen rect cleanly while keeping hidden owner strictly hidden.
    tip.show_now(owner.hwnd(), 7, RECT{10, 10, 30, 28}, L"Toggle Left Panel (Ctrl+B)", 1.0f);
    CHECK(tip.is_shown());
    CHECK(tip.popup_rect_screen().right > tip.popup_rect_screen().left);
    CHECK(::IsWindowVisible(tip.hwnd()) == FALSE);
    CHECK(::GetForegroundWindow() == fg_before);

    // Offscreen DIB paint draws classic #FFFFE1 fill + #000000 1px border.
    DibCanvas canvas(160, 28);
    REQUIRE(canvas.valid());
    canvas.clear(RGB(255, 0, 255));
    tip.paint_to_dc(canvas.dc.get(), RECT{0, 0, 160, 28});
    ::GdiFlush();
    CHECK_EQ(canvas.at(0, 0), default_win98_theme().palette.dark_shadow);
    CHECK_EQ(canvas.at(159, 27), default_win98_theme().palette.dark_shadow);
    CHECK_EQ(canvas.at(2, 2), default_win98_theme().palette.banner_warning_bg);

    // hide() resets state cleanly.
    tip.hide();
    CHECK(!tip.is_shown());
    CHECK(!tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), -1);

    // Pure work-area clamping flips above anchor near bottom edge and clamps right edge.
    const RECT work{0, 0, 800, 600};
    const RECT clamped = ClassicInfoTip::compute_popup_rect(RECT{760, 580, 790, 598}, 120, 22, work, 4);
    CHECK(clamped.left >= work.left);
    CHECK(clamped.right <= work.right);
    CHECK(clamped.top >= work.top);
    CHECK(clamped.bottom <= 580);

    tip.destroy();
    CHECK(tip.hwnd() == nullptr);
}

TEST(SliceUx2_LeftPanelCollapse, CtrlBReclaimsWidthKeepsChaptersHidesSearchCommitsRenameAndPersists) {
    // 1. Pure layout helper check: collapsed Left Panel reclaims width and keeps .md Chapters visible.
    const MainWindowLayout expanded_lay = compute_win98_main_layout(
        SizeDip{960.0f, 640.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false);
    const MainWindowLayout collapsed_lay = compute_win98_main_layout(
        SizeDip{960.0f, 640.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, true);
    CHECK(expanded_lay.show_left_panel);
    CHECK(expanded_lay.show_chapters_panel);
    CHECK(!collapsed_lay.show_left_panel);
    CHECK(collapsed_lay.show_chapters_panel);
    CHECK(collapsed_lay.middle_panel.width > expanded_lay.middle_panel.width + 200.0f);

    // 2. Live hidden MainWindow + PopOutWindow test with isolated temp appdata.
    ScopedTempDir tmp(L"Ux2_LeftPanel");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    {
        AppCoordinator coord{make_headless_services(appdata)};
        REQUIRE(coord.init_graphics());
        const NoteId id = coord.create_temporary_note();
        REQUIRE(id != kInvalidNoteId);
        (void)coord.edit_note_body(id, "# Heading One\r\nBody text.\r\n## Heading Two\r\n");

        MainWindow main_win{coord};
        REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
        CHECK(::IsWindowVisible(main_win.hwnd()) == FALSE);
        CHECK(!main_win.is_left_panel_collapsed());
        CHECK(main_win.note_pane().shows_chapters_panel(coord.store()));

        // MainWindow has 20x18 DIP Left Panel, Mode, and Chapters icon buttons.
        const RECT lp_btn = main_win.note_pane().left_panel_button_rect_px();
        const RECT mode_btn = main_win.note_pane().mode_button_rect_px();
        const RECT chap_btn = main_win.note_pane().chapters_button_rect_px();
        CHECK(lp_btn.right > lp_btn.left);
        CHECK(mode_btn.right > mode_btn.left);
        CHECK(chap_btn.right > chap_btn.left);
        CHECK(mode_btn.right - mode_btn.left <= dip_to_px(24.0f, 2.0f));

        // PopOutWindow NEVER shows a Left Panel toggle button.
        PopOutWindowState pop_st{id, LayerMode::Normal, WindowBounds{140, 140, 560, 400}, false};
        PopOutWindow* pop = coord.open_or_focus_popout(id, &pop_st, false);
        REQUIRE(pop != nullptr);
        const RECT pop_lp_btn = pop->note_pane().left_panel_button_rect_px();
        CHECK(pop_lp_btn.right <= pop_lp_btn.left);
        coord.close_all_popouts();

        // Start an inline rename, type new name, then press Ctrl+B -> must commit rename!
        main_win.begin_inline_rename(id);
        REQUIRE(main_win.rename_edit_hwnd() != nullptr);
        ::SetWindowTextW(main_win.rename_edit_hwnd(), L"Renamed Before Collapse");

        const int expanded_mid_left = main_win.note_pane().left_panel_button_rect_px().left;
        CHECK(main_win.handle_shortcut('B', true, false));

        CHECK(main_win.is_left_panel_collapsed());
        CHECK(main_win.rename_edit_hwnd() == nullptr);
        const auto* rec = coord.store().find(id);
        REQUIRE(rec != nullptr);
        CHECK_EQ(rec->title, std::string("Renamed Before Collapse"));

        // SearchBar EDIT child is hidden cleanly when collapsed, Chapters remain visible,
        // and Middle Panel moved left reclaiming Left Panel width.
        REQUIRE(main_win.search_edit_hwnd() != nullptr);
        CHECK((::GetWindowLongPtrW(main_win.search_edit_hwnd(), GWL_STYLE) & WS_VISIBLE) == 0);
        CHECK(main_win.note_pane().shows_chapters_panel(coord.store()));
        CHECK(main_win.note_pane().left_panel_button_rect_px().left < expanded_mid_left - 100);
        CHECK(main_win.capture_window_state().left_panel_collapsed);

        // Save session and close.
        REQUIRE(coord.save_session_manifest().ok);
        main_win.destroy();
    }

    // 3. Reload into fresh AppCoordinator + MainWindow: left_panel_collapsed persists!
    {
        AppCoordinator coord2{make_headless_services(appdata)};
        REQUIRE(coord2.init_graphics());
        const auto load_res = coord2.load_and_hydrate_session();
        CHECK(load_res.status == pin_notes::core::SessionLoadStatus::Ok);
        CHECK(coord2.loaded_main_window_state().left_panel_collapsed);

        MainWindow main_win2{coord2};
        REQUIRE(main_win2.create(::GetModuleHandleW(nullptr), 0, false));
        CHECK(main_win2.is_left_panel_collapsed());
        CHECK((::GetWindowLongPtrW(main_win2.search_edit_hwnd(), GWL_STYLE) & WS_VISIBLE) == 0);

        // Toggle back via Ctrl+B restores Left Panel & SearchBar visibility.
        CHECK(main_win2.handle_shortcut('B', true, false));
        CHECK(!main_win2.is_left_panel_collapsed());
        CHECK((::GetWindowLongPtrW(main_win2.search_edit_hwnd(), GWL_STYLE) & WS_VISIBLE) != 0);
        main_win2.destroy();
    }
}
