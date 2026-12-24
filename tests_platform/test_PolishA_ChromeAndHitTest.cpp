#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "platform/AppPaths.hpp"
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
using pin_notes::core::RectDip;
using pin_notes::core::RectPx;
using pin_notes::core::SizeDip;
using pin_notes::core::SizePx;
using pin_notes::core::WindowBounds;
using pin_notes::core::hit_test_chrome;
using pin_notes::core::kInvalidNoteId;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::platform::make_session_io;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::ClassicCaptionButtonSpec;
using pin_notes::ui::ClassicCaptionGlyph;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::MainWindow;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::ThemePalette;
using pin_notes::ui::Win98ChromeMetrics;
using pin_notes::ui::compute_win98_caption_buttons;
using pin_notes::ui::compute_win98_main_layout;
using pin_notes::ui::compute_win98_popout_layout;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::dip_to_px;
using pin_notes::ui::draw_classic_caption_glyph;
using pin_notes::ui::draw_classic_window_frame;
using pin_notes::ui::to_win_rect;
using pin_notes::ui::use_compact_layer_buttons;
using pin_notes::ui::win98_chrome_metrics;

constexpr COLORREF kBgColor = RGB(212, 208, 200);
constexpr COLORREF kInkColor = RGB(0, 0, 0);
constexpr COLORREF kFrameSentinel = RGB(255, 0, 255);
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

    DibCanvas(const DibCanvas&) = delete;
    DibCanvas& operator=(const DibCanvas&) = delete;
    DibCanvas(DibCanvas&&) = delete;
    DibCanvas& operator=(DibCanvas&&) = delete;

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

struct InkCounts {
    std::size_t inside = 0;
    std::size_t outside = 0;
};

InkCounts count_ink_pixels(const DibCanvas& canvas, const RECT& allowed_rect, COLORREF ink) noexcept {
    InkCounts counts{};
    for (int y = 0; y < canvas.h; ++y) {
        for (int x = 0; x < canvas.w; ++x) {
            if (canvas.at(x, y) != ink) {
                continue;
            }
            const bool inside = (x >= allowed_rect.left && x < allowed_rect.right &&
                                 y >= allowed_rect.top && y < allowed_rect.bottom);
            if (inside) {
                ++counts.inside;
            } else {
                ++counts.outside;
            }
        }
    }
    return counts;
}

std::size_t count_non_sentinel_outside(const DibCanvas& canvas,
                                       const RECT& allowed_rect,
                                       COLORREF sentinel) noexcept {
    std::size_t bleed = 0;
    for (int y = 0; y < canvas.h; ++y) {
        for (int x = 0; x < canvas.w; ++x) {
            const bool inside = (x >= allowed_rect.left && x < allowed_rect.right &&
                                 y >= allowed_rect.top && y < allowed_rect.bottom);
            if (!inside && canvas.at(x, y) != sentinel) {
                ++bleed;
            }
        }
    }
    return bleed;
}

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

float query_dpi_scale(HWND hwnd) noexcept {
    const UINT dpi = ::GetDpiForWindow(hwnd);
    return (dpi > 0u) ? (static_cast<float>(dpi) / 96.0f) : 1.0f;
}

LRESULT send_nchittest_client(HWND hwnd, int x, int y) noexcept {
    POINT pt{x, y};
    if (::ClientToScreen(hwnd, &pt) == FALSE) {
        return HTNOWHERE;
    }
    return ::SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
}

struct WindowCleanupGuard {
    AppCoordinator& coord;
    MainWindow& main_win;

    WindowCleanupGuard(AppCoordinator& c, MainWindow& m) noexcept : coord(c), main_win(m) {}

    ~WindowCleanupGuard() noexcept {
        coord.close_all_popouts();
        main_win.destroy();
    }

    WindowCleanupGuard(const WindowCleanupGuard&) = delete;
    WindowCleanupGuard& operator=(const WindowCleanupGuard&) = delete;
};

template <typename WindowT>
void verify_title_buttons_and_hit_test(pin_notes::test::TestContext& _ctx,
                                       const WindowT& win,
                                       const RectDip& title_bar_dip,
                                       float scale,
                                       bool expect_compact_labels) {
    const HWND hwnd = win.hwnd();
    const RECT title_rc = to_win_rect(title_bar_dip, scale);

    if (expect_compact_labels) {
        CHECK(std::wstring_view(win.title_button_label(0)) == L"N");
        CHECK(std::wstring_view(win.title_button_label(1)) == L"T");
        CHECK(std::wstring_view(win.title_button_label(2)) == L"D");
    } else {
        CHECK(std::wstring_view(win.title_button_label(0)) == L"Normal");
        CHECK(std::wstring_view(win.title_button_label(1)) == L"Top");
        CHECK(std::wstring_view(win.title_button_label(2)) == L"Desktop");
    }

    std::array<RectPx, 6> rects{};
    for (std::size_t i = 0; i < rects.size(); ++i) {
        rects[i] = win.title_button_rect_px(i);
        CHECK(rects[i].width > 0);
        CHECK(rects[i].height > 0);
        CHECK(rects[i].x >= static_cast<int>(title_rc.left));
        CHECK(rects[i].y >= static_cast<int>(title_rc.top));
        CHECK(rects[i].x + rects[i].width <= static_cast<int>(title_rc.right));
        CHECK(rects[i].y + rects[i].height <= static_cast<int>(title_rc.bottom));
    }

    // Strict left-to-right non-overlap, 0px Min/Max gap, >= 2px gap before Close, icon clearance.
    for (std::size_t i = 0; i + 1 < rects.size(); ++i) {
        CHECK(rects[i].x + rects[i].width <= rects[i + 1].x);
    }
    CHECK_EQ(rects[3].x + rects[3].width, rects[4].x);
    CHECK(rects[5].x - (rects[4].x + rects[4].width) >= 2);
    CHECK(rects[0].x >=
          static_cast<int>(title_rc.left) + dip_to_px(2.0f, scale) + dip_to_px(16.0f, scale));

    // All 4 interior corners + center of all 6 buttons must hit-test as HTCLIENT.
    const LRESULT expected_client = static_cast<LRESULT>(HTCLIENT);
    for (std::size_t i = 0; i < rects.size(); ++i) {
        const RectPx& r = rects[i];
        const std::array<POINT, 5> probes = {{
            POINT{r.x, r.y},
            POINT{r.x + r.width - 1, r.y},
            POINT{r.x, r.y + r.height - 1},
            POINT{r.x + r.width - 1, r.y + r.height - 1},
            POINT{r.x + r.width / 2, r.y + r.height / 2},
        }};
        for (const POINT& p : probes) {
            CHECK_EQ(send_nchittest_client(hwnd, p.x, p.y), expected_client);
        }
    }

    // Title text area left of button 0 must hit-test as HTCAPTION.
    const int cap_x = static_cast<int>(title_rc.left) + dip_to_px(24.0f, scale);
    const int cap_y =
        static_cast<int>(title_rc.top) + static_cast<int>(title_rc.bottom - title_rc.top) / 2;
    CHECK(cap_x < rects[0].x);
    CHECK_EQ(send_nchittest_client(hwnd, cap_x, cap_y), static_cast<LRESULT>(HTCAPTION));
}

}  // namespace

TEST(SlicePolishA_ThemeClassicChrome, OuterFrameAllCornersAndDegenerateRects_ZeroBleed) {
    // Arrange
    const ThemePalette& pal = default_win98_theme().palette;
    DibCanvas canvas(24, 24);
    REQUIRE(canvas.valid());

    UniqueGdiObject<HPEN> pen_face(::CreatePen(PS_SOLID, 1, pal.chrome_face));
    UniqueGdiObject<HPEN> pen_hi(::CreatePen(PS_SOLID, 1, pal.highlight));
    UniqueGdiObject<HPEN> pen_sh(::CreatePen(PS_SOLID, 1, pal.shadow));
    UniqueGdiObject<HPEN> pen_frame_dark(::CreatePen(PS_SOLID, 1, pal.frame_outer_shadow));
    REQUIRE(pen_face && pen_hi && pen_sh && pen_frame_dark);

    // 1. Standard 20x20 outer frame: verify all remaining corner & edge bevel pixels.
    canvas.clear(kFrameSentinel);
    const RECT standard_rc{2, 2, 22, 22};
    draw_classic_window_frame(canvas.dc.get(), standard_rc, pen_face.get(), pen_hi.get(),
                              pen_sh.get(), pen_frame_dark.get());
    ::GdiFlush();

    CHECK_EQ(canvas.at(21, 2), pal.frame_outer_shadow);
    CHECK_EQ(canvas.at(2, 21), pal.frame_outer_shadow);
    CHECK_EQ(canvas.at(20, 3), pal.shadow);
    CHECK_EQ(canvas.at(3, 20), pal.shadow);
    CHECK_EQ(canvas.at(20, 2), pal.chrome_face);
    CHECK_EQ(canvas.at(2, 20), pal.chrome_face);
    CHECK_EQ(canvas.at(19, 3), pal.highlight);
    CHECK_EQ(canvas.at(3, 19), pal.highlight);
    CHECK_EQ(canvas.at(10, 10), kFrameSentinel);
    CHECK_EQ(canvas.at(1, 1), kFrameSentinel);

    // 2. Minimum 2x2 frame: outer bevel only, zero bleed outside {4, 4, 6, 6}.
    canvas.clear(kFrameSentinel);
    const RECT tiny_rc{4, 4, 6, 6};
    draw_classic_window_frame(canvas.dc.get(), tiny_rc, pen_face.get(), pen_hi.get(), pen_sh.get(),
                              pen_frame_dark.get());
    ::GdiFlush();

    CHECK_EQ(canvas.at(4, 4), pal.chrome_face);
    CHECK_EQ(canvas.at(5, 4), pal.frame_outer_shadow);
    CHECK_EQ(canvas.at(5, 5), pal.frame_outer_shadow);
    CHECK_EQ(canvas.at(4, 5), pal.frame_outer_shadow);
    CHECK_EQ(count_non_sentinel_outside(canvas, tiny_rc, kFrameSentinel), std::size_t{0});

    // 3. Degenerate rects & nullptr DC: safe no-ops with zero pixel writes.
    canvas.clear(kFrameSentinel);
    draw_classic_window_frame(nullptr, standard_rc, pen_face.get(), pen_hi.get(), pen_sh.get(),
                              pen_frame_dark.get());
    const std::array<RECT, 3> degenerate_rects = {{
        RECT{0, 0, 0, 0},
        RECT{2, 2, 3, 10},
        RECT{10, 2, 5, 10},
    }};
    for (const RECT& rc : degenerate_rects) {
        draw_classic_window_frame(canvas.dc.get(), rc, pen_face.get(), pen_hi.get(), pen_sh.get(),
                                  pen_frame_dark.get());
    }
    ::GdiFlush();

    CHECK_EQ(count_non_sentinel_outside(canvas, RECT{0, 0, 0, 0}, kFrameSentinel), std::size_t{0});
}

TEST(SlicePolishA_ThemeClassicChrome, CaptionGlyphBoundaryRectsExtremeDpiAndDcBrushColorRestore) {
    // Arrange
    DibCanvas canvas(32, 32);
    REQUIRE(canvas.valid());

    const std::array<ClassicCaptionGlyph, 4> glyphs = {{
        ClassicCaptionGlyph::Minimize,
        ClassicCaptionGlyph::Maximize,
        ClassicCaptionGlyph::Restore,
        ClassicCaptionGlyph::Close,
    }};

    struct BoundaryCase {
        RECT rc;
        std::size_t min_inside_ink;
    };
    const std::array<BoundaryCase, 5> boundary_cases = {{
        BoundaryCase{RECT{4, 4, 8, 8}, 0u},    // iw=0, ih=0
        BoundaryCase{RECT{4, 4, 9, 9}, 0u},    // iw=1, ih=1 (zero bleed; Restore 2-box offset clips)
        BoundaryCase{RECT{4, 4, 10, 10}, 0u},  // iw=2, ih=2 (check zero bleed only)
        BoundaryCase{RECT{4, 4, 20, 18}, 10u}, // 16x14 unpressed
        BoundaryCase{RECT{5, 5, 21, 19}, 10u}, // 16x14 pressed (+1, +1)
    }};

    // Act & Assert — 1. Boundary rects & DC brush color restoration.
    for (ClassicCaptionGlyph glyph : glyphs) {
        for (const BoundaryCase& bc : boundary_cases) {
            canvas.clear(kBgColor);
            ::SetDCBrushColor(canvas.dc.get(), kBrushSentinel);
            draw_classic_caption_glyph(canvas.dc.get(), bc.rc, glyph, kInkColor, 1.0f);
            ::GdiFlush();

            CHECK_EQ(::GetDCBrushColor(canvas.dc.get()), kBrushSentinel);

            const RECT allowed{
                bc.rc.left + 2,
                bc.rc.top + 2,
                bc.rc.right - 2,
                bc.rc.bottom - 2,
            };
            const InkCounts counts = count_ink_pixels(canvas, allowed, kInkColor);
            if (bc.rc.right - bc.rc.left == 4 && bc.rc.bottom - bc.rc.top == 4) {
                CHECK_EQ(counts.inside, std::size_t{0});
                CHECK_EQ(counts.outside, std::size_t{0});
            } else {
                CHECK(counts.inside >= bc.min_inside_ink);
                CHECK_EQ(counts.outside, std::size_t{0});
            }
        }
    }

    // Act & Assert — 2. Safe invalid/finite dpi_scale values.
    const std::array<float, 10> safe_scales = {{
        std::numeric_limits<float>::quiet_NaN(),
        -1.0f,
        -0.0f,
        0.0f,
        std::numeric_limits<float>::infinity(),
        1.25f,
        1.75f,
        2.25f,
        5.0f,
        256.0f,
    }};
    const RECT glyph_rc{4, 4, 20, 18};
    const RECT allowed_rc{glyph_rc.left + 2, glyph_rc.top + 2, glyph_rc.right - 2,
                          glyph_rc.bottom - 2};

    for (float scale : safe_scales) {
        for (ClassicCaptionGlyph glyph : glyphs) {
            canvas.clear(kBgColor);
            ::SetDCBrushColor(canvas.dc.get(), kBrushSentinel);
            draw_classic_caption_glyph(canvas.dc.get(), glyph_rc, glyph, kInkColor, scale);
            ::GdiFlush();

            CHECK_EQ(::GetDCBrushColor(canvas.dc.get()), kBrushSentinel);

            const InkCounts counts = count_ink_pixels(canvas, allowed_rc, kInkColor);
            CHECK(counts.inside >= 10u);
            CHECK_EQ(counts.outside, std::size_t{0});
        }
    }
}

TEST(SlicePolishA_ThemeClassicChrome, BUG002_CaptionGlyphExtremeDpiSignedOverflow) {
    DibCanvas canvas(32, 32);
    REQUIRE(canvas.valid());

    const std::array<ClassicCaptionGlyph, 4> glyphs = {{
        ClassicCaptionGlyph::Minimize,
        ClassicCaptionGlyph::Maximize,
        ClassicCaptionGlyph::Restore,
        ClassicCaptionGlyph::Close,
    }};
    const std::array<float, 3> overflow_scales = {{
        2.0e8f,
        3.0e8f,
        std::numeric_limits<float>::max(),
    }};
    const RECT glyph_rc{4, 4, 20, 18};
    const RECT allowed_rc{glyph_rc.left + 2, glyph_rc.top + 2, glyph_rc.right - 2,
                          glyph_rc.bottom - 2};

    for (float scale : overflow_scales) {
        for (ClassicCaptionGlyph glyph : glyphs) {
            canvas.clear(kBgColor);
            ::SetDCBrushColor(canvas.dc.get(), kBrushSentinel);
            draw_classic_caption_glyph(canvas.dc.get(), glyph_rc, glyph, kInkColor, scale);
            ::GdiFlush();

            CHECK_EQ(::GetDCBrushColor(canvas.dc.get()), kBrushSentinel);

            const InkCounts counts = count_ink_pixels(canvas, allowed_rc, kInkColor);
            CHECK(counts.inside >= 10u);
            CHECK_EQ(counts.outside, std::size_t{0});
        }
    }
}

TEST(SlicePolishA_ChromeHitTest, CompactThresholdBoundariesAndLiveWindowNcHitTestAcrossSizes) {
    // 1. Pure threshold helper boundaries.
    CHECK(use_compact_layer_buttons(std::nextafter(420.0f, 0.0f)));
    CHECK(!use_compact_layer_buttons(420.0f));
    CHECK(use_compact_layer_buttons(-0.0f));
    CHECK(use_compact_layer_buttons(-std::numeric_limits<float>::infinity()));
    CHECK(!use_compact_layer_buttons(std::numeric_limits<float>::infinity()));
    CHECK(use_compact_layer_buttons(std::numeric_limits<float>::quiet_NaN()));

    // 2. Arrange hidden MainWindow & PopOutWindow inside isolated temp directory.
    ScopedTempDir tmp(L"PolishA_HitTest");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());

    const NoteId note_id = coord.create_temporary_note();
    REQUIRE(note_id != kInvalidNoteId);
    (void)coord.edit_note_body(note_id, "# Hit Test\r\nGeometry check.\r\n");

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    WindowCleanupGuard cleanup{coord, main_win};
    CHECK(::IsWindowVisible(main_win.hwnd()) == FALSE);

    PopOutWindowState pop_state{note_id, LayerMode::Normal, WindowBounds{120, 120, 520, 360}, false};
    PopOutWindow* pop = coord.open_or_focus_popout(note_id, &pop_state, false);
    REQUIRE(pop != nullptr && pop->hwnd() != nullptr);
    CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);

    // 3. Sweep MainWindow at {480x320, 960x640} DIP.
    const std::array<SizeDip, 2> main_sizes = {{
        SizeDip{480.0f, 320.0f},
        SizeDip{960.0f, 640.0f},
    }};
    for (const SizeDip& target_dip : main_sizes) {
        const float scale = query_dpi_scale(main_win.hwnd());
        CHECK(::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, dip_to_px(target_dip.width, scale),
                             dip_to_px(target_dip.height, scale),
                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
        CHECK(::IsWindowVisible(main_win.hwnd()) == FALSE);

        RECT cr{};
        REQUIRE(::GetClientRect(main_win.hwnd(), &cr) != FALSE);
        const float actual_scale = query_dpi_scale(main_win.hwnd());
        const SizeDip client_dip{
            static_cast<float>(cr.right - cr.left) / actual_scale,
            static_cast<float>(cr.bottom - cr.top) / actual_scale,
        };
        const bool zoomed = (::IsZoomed(main_win.hwnd()) != FALSE);
        const NoteFormat fmt = main_win.note_pane().effective_format(coord.store());
        const ChaptersVisibility chap = main_win.note_pane().chapters_collapsed()
                                            ? ChaptersVisibility::Collapsed
                                            : ChaptersVisibility::Expanded;
        const MainWindowLayout layout =
            compute_win98_main_layout(client_dip, fmt, chap, zoomed);

        verify_title_buttons_and_hit_test(_ctx, main_win, layout.title_bar, actual_scale, false);
    }

    // 4. Sweep PopOutWindow at {300x220, 419x260, 420x260, 520x360} DIP.
    const std::array<SizeDip, 4> pop_sizes = {{
        SizeDip{300.0f, 220.0f},
        SizeDip{419.0f, 260.0f},
        SizeDip{420.0f, 260.0f},
        SizeDip{520.0f, 360.0f},
    }};
    for (const SizeDip& target_dip : pop_sizes) {
        const float scale = query_dpi_scale(pop->hwnd());
        CHECK(::SetWindowPos(pop->hwnd(), nullptr, 0, 0, dip_to_px(target_dip.width, scale),
                             dip_to_px(target_dip.height, scale),
                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
        CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);

        RECT cr{};
        REQUIRE(::GetClientRect(pop->hwnd(), &cr) != FALSE);
        const float actual_scale = query_dpi_scale(pop->hwnd());
        const SizeDip client_dip{
            static_cast<float>(cr.right - cr.left) / actual_scale,
            static_cast<float>(cr.bottom - cr.top) / actual_scale,
        };
        const bool zoomed = (::IsZoomed(pop->hwnd()) != FALSE);
        const NoteFormat fmt = pop->note_pane().effective_format(coord.store());
        const ChaptersVisibility chap = pop->note_pane().chapters_collapsed()
                                            ? ChaptersVisibility::Collapsed
                                            : ChaptersVisibility::Expanded;
        const PopOutWindowLayout layout =
            compute_win98_popout_layout(client_dip, fmt, chap, zoomed);

        const bool expect_compact = (target_dip.width < 420.0f);
        verify_title_buttons_and_hit_test(_ctx, *pop, layout.title_bar, actual_scale,
                                          expect_compact);
    }
}

TEST(SlicePolishA_ChromeHitTest, PopOutThresholdCrossingStaleCaptureDoesNotMisTriggerLayerSwitch) {
    // Arrange
    ScopedTempDir tmp(L"PolishA_StaleCap");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());

    const NoteId note_id = coord.create_temporary_note();
    REQUIRE(note_id != kInvalidNoteId);

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    WindowCleanupGuard cleanup{coord, main_win};
    CHECK(::IsWindowVisible(main_win.hwnd()) == FALSE);

    PopOutWindowState pop_state{note_id, LayerMode::Normal, WindowBounds{120, 120, 420, 260}, false};
    PopOutWindow* pop = coord.open_or_focus_popout(note_id, &pop_state, false);
    REQUIRE(pop != nullptr && pop->hwnd() != nullptr);

    const float scale = query_dpi_scale(pop->hwnd());
    CHECK(::SetWindowPos(pop->hwnd(), nullptr, 0, 0, dip_to_px(420.0f, scale),
                         dip_to_px(260.0f, scale),
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);
    CHECK_EQ(pop->layer_mode(), LayerMode::Normal);
    CHECK(std::wstring_view(pop->title_button_label(0)) == L"Normal");
    CHECK(std::wstring_view(pop->title_button_label(1)) == L"Top");
    CHECK(std::wstring_view(pop->title_button_label(2)) == L"Desktop");

    const RectPx old_desktop_rc = pop->title_button_rect_px(2);
    REQUIRE(!old_desktop_rc.empty());
    const int old_cx = old_desktop_rc.x + old_desktop_rc.width / 2;
    const int old_cy = old_desktop_rc.y + old_desktop_rc.height / 2;

    // Act — Press on full-width Desktop button, resize below 420 DIP threshold, release at stale coords.
    ::SendMessageW(pop->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(old_cx, old_cy));
    CHECK(::SetWindowPos(pop->hwnd(), nullptr, 0, 0, dip_to_px(419.0f, scale),
                         dip_to_px(260.0f, scale),
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);

    CHECK(std::wstring_view(pop->title_button_label(0)) == L"N");
    CHECK(std::wstring_view(pop->title_button_label(1)) == L"T");
    CHECK(std::wstring_view(pop->title_button_label(2)) == L"D");

    ::SendMessageW(pop->hwnd(), WM_LBUTTONUP, 0, MAKELPARAM(old_cx, old_cy));

    // Assert — Stale pre-resize coordinates must not switch to DesktopPinned.
    CHECK_EQ(pop->layer_mode(), LayerMode::Normal);
    CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);

    // Act — Click current compact 'D' button center.
    const RectPx new_desktop_rc = pop->title_button_rect_px(2);
    REQUIRE(!new_desktop_rc.empty());
    const int new_cx = new_desktop_rc.x + new_desktop_rc.width / 2;
    const int new_cy = new_desktop_rc.y + new_desktop_rc.height / 2;
    ::SendMessageW(pop->hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(new_cx, new_cy));
    ::SendMessageW(pop->hwnd(), WM_LBUTTONUP, 0, MAKELPARAM(new_cx, new_cy));

    // Assert
    CHECK_EQ(pop->layer_mode(), LayerMode::DesktopPinned);
    CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);
}

TEST(SlicePolishA_ChromeHitTest, BUG005_CaptionButtonsNeverOverlapResizeBorderAcrossDpiScales) {
    constexpr int kResizeBorderDip = 6;
    const std::array<float, 11> scales = {{
        1.00f, 1.10f, 1.11f, 1.25f, 1.50f, 1.75f, 2.00f, 2.25f, 2.50f, 2.75f, 3.00f,
    }};
    const std::array<SizeDip, 5> sizes_dip = {{
        SizeDip{300.0f, 220.0f},
        SizeDip{419.0f, 260.0f},
        SizeDip{420.0f, 260.0f},
        SizeDip{480.0f, 320.0f},
        SizeDip{960.0f, 640.0f},
    }};

    for (float scale : scales) {
        for (bool maximized : {false, true}) {
            const Win98ChromeMetrics cm = win98_chrome_metrics(maximized);
            for (const SizeDip& target_dip : sizes_dip) {
                const SizePx win_px{
                    dip_to_px(target_dip.width, scale),
                    dip_to_px(target_dip.height, scale),
                };
                const SizeDip actual_dip{
                    static_cast<float>(win_px.width) / scale,
                    static_cast<float>(win_px.height) / scale,
                };
                const PopOutWindowLayout layout = compute_win98_popout_layout(
                    actual_dip, NoteFormat::Markdown, ChaptersVisibility::Collapsed, maximized);
                const std::array<ClassicCaptionButtonSpec, 6> buttons =
                    compute_win98_caption_buttons(layout.title_bar, win_px, scale, maximized,
                                                  kResizeBorderDip, LayerMode::Normal);

                std::array<RectPx, 6> interactive{};
                for (std::size_t i = 0; i < buttons.size(); ++i) {
                    interactive[i] = buttons[i].rect;
                    CHECK(interactive[i].width > 0);
                    CHECK(interactive[i].height > 0);
                }

                // Strict left-to-right non-overlap, 0px Min/Max gap, >= 2px before Close.
                for (std::size_t i = 0; i + 1 < interactive.size(); ++i) {
                    CHECK(interactive[i].x + interactive[i].width <= interactive[i + 1].x);
                }
                CHECK_EQ(interactive[3].x + interactive[3].width, interactive[4].x);
                CHECK(interactive[5].x - (interactive[4].x + interactive[4].width) >= 2);

                ChromeHitConfig cfg{};
                cfg.resize_border_dip = kResizeBorderDip;
                cfg.caption_height_dip = cm.caption_height_dip;
                cfg.dpi_scale = scale;
                cfg.maximized = maximized;

                // All 4 interior corners + center of every caption button must hit-test as Client
                // (never swallowed by HTTOP / HTTOPRIGHT / HTRIGHT on fractional DPIs).
                for (const RectPx& r : interactive) {
                    const std::array<PointPx, 5> probes = {{
                        PointPx{r.x, r.y},
                        PointPx{r.x + r.width - 1, r.y},
                        PointPx{r.x, r.y + r.height - 1},
                        PointPx{r.x + r.width - 1, r.y + r.height - 1},
                        PointPx{r.x + r.width / 2, r.y + r.height / 2},
                    }};
                    for (const PointPx& p : probes) {
                        CHECK_EQ(hit_test_chrome(win_px, p, cfg, interactive),
                                 ChromeHitZone::Client);
                    }
                }

                // Title strip text zone left of button 0 must still hit-test as Caption.
                const RECT title_rc = to_win_rect(layout.title_bar, scale);
                const PointPx cap_pt{
                    static_cast<int>(title_rc.left) + dip_to_px(24.0f, scale),
                    interactive[0].y + interactive[0].height / 2,
                };
                CHECK(cap_pt.x < interactive[0].x);
                CHECK_EQ(hit_test_chrome(win_px, cap_pt, cfg, interactive),
                         ChromeHitZone::Caption);
            }
        }
    }
}

TEST(SlicePolishA_ChromeHitTest,
     LiveHiddenMainAndPopOutMaximizedRestoredGeometryHitTestAndRestoreGlyph) {
    ScopedTempDir tmp(L"PolishA_MaxRestore");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());

    const NoteId note_id = coord.create_temporary_note();
    REQUIRE(note_id != kInvalidNoteId);
    (void)coord.edit_note_body(note_id, "# Maximized Check\r\nBody.\r\n");

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    WindowCleanupGuard cleanup{coord, main_win};
    CHECK(::IsWindowVisible(main_win.hwnd()) == FALSE);

    PopOutWindowState pop_state{note_id, LayerMode::Normal, WindowBounds{120, 120, 520, 360}, false};
    PopOutWindow* pop = coord.open_or_focus_popout(note_id, &pop_state, false);
    REQUIRE(pop != nullptr && pop->hwnd() != nullptr);
    CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);

    auto verify_maximized_cycle = [&](auto& win, bool is_main) {
        const HWND hwnd = win.hwnd();
        const float scale = query_dpi_scale(hwnd);
        const int max_w = dip_to_px(800.0f, scale);
        const int max_h = dip_to_px(560.0f, scale);

        // Toggle WS_MAXIMIZE while strictly hidden so IsZoomed(hwnd) becomes TRUE without flashing.
        const LONG_PTR restored_style = ::GetWindowLongPtrW(hwnd, GWL_STYLE);
        ::SetWindowLongPtrW(hwnd, GWL_STYLE, restored_style | static_cast<LONG_PTR>(WS_MAXIMIZE));
        CHECK(::SetWindowPos(hwnd, nullptr, 0, 0, max_w, max_h,
                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED) !=
              FALSE);
        REQUIRE(::IsZoomed(hwnd) != FALSE);
        CHECK(::IsWindowVisible(hwnd) == FALSE);

        RECT cr{};
        REQUIRE(::GetClientRect(hwnd, &cr) != FALSE);
        const int cw = static_cast<int>(cr.right - cr.left);
        const int ch = static_cast<int>(cr.bottom - cr.top);
        REQUIRE(cw > 0 && ch > 0);
        const SizeDip client_dip{static_cast<float>(cw) / scale, static_cast<float>(ch) / scale};
        const NoteFormat fmt = win.note_pane().effective_format(coord.store());
        const ChaptersVisibility chap = win.note_pane().chapters_collapsed()
                                            ? ChaptersVisibility::Collapsed
                                            : ChaptersVisibility::Expanded;
        const RectDip title_bar_max =
            is_main ? compute_win98_main_layout(client_dip, fmt, chap, true).title_bar
                    : compute_win98_popout_layout(client_dip, fmt, chap, true).title_bar;

        CHECK_EQ(title_bar_max.x, 0.0f);
        CHECK_EQ(title_bar_max.y, 0.0f);
        CHECK_EQ(title_bar_max.height, 18.0f);
        verify_title_buttons_and_hit_test(_ctx, win, title_bar_max, scale, false);

        // Offscreen DIB paint must draw Restore glyph ink strictly inside Maximize/Restore button 4.
        DibCanvas canvas(cw, ch);
        REQUIRE(canvas.valid());
        canvas.clear(RGB(255, 0, 255));
        win.paint_to_dc(canvas.dc.get());
        ::GdiFlush();

        const RectPx max_btn = win.title_button_rect_px(4);
        const RECT btn_inner{
            max_btn.x + 2,
            max_btn.y + 2,
            max_btn.x + max_btn.width - 2,
            max_btn.y + max_btn.height - 2,
        };
        std::size_t restore_ink = 0;
        for (int y = btn_inner.top; y < btn_inner.bottom; ++y) {
            for (int x = btn_inner.left; x < btn_inner.right; ++x) {
                if (canvas.at(x, y) == kInkColor) {
                    ++restore_ink;
                }
            }
        }
        CHECK(restore_ink >= 10u);

        // Restore style back to non-maximized while keeping strictly hidden.
        ::SetWindowLongPtrW(hwnd, GWL_STYLE,
                            restored_style & ~static_cast<LONG_PTR>(WS_MAXIMIZE));
        CHECK(::SetWindowPos(hwnd, nullptr, 0, 0, dip_to_px(520.0f, scale),
                             dip_to_px(360.0f, scale),
                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED) !=
              FALSE);
        REQUIRE(::IsZoomed(hwnd) == FALSE);
        CHECK(::IsWindowVisible(hwnd) == FALSE);

        REQUIRE(::GetClientRect(hwnd, &cr) != FALSE);
        const SizeDip restored_dip{
            static_cast<float>(cr.right - cr.left) / scale,
            static_cast<float>(cr.bottom - cr.top) / scale,
        };
        const RectDip title_bar_rest =
            is_main ? compute_win98_main_layout(restored_dip, fmt, chap, false).title_bar
                    : compute_win98_popout_layout(restored_dip, fmt, chap, false).title_bar;
        CHECK_EQ(title_bar_rest.x, 4.0f);
        CHECK_EQ(title_bar_rest.y, 4.0f);
        CHECK_EQ(title_bar_rest.height, 18.0f);
        verify_title_buttons_and_hit_test(_ctx, win, title_bar_rest, scale, false);
    };

    verify_maximized_cycle(main_win, true);
    verify_maximized_cycle(*pop, false);
}
