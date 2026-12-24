#include "TestFramework.hpp"
#include "NoteEditorTestHelpers.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/MarkdownParser.hpp"
#include "core/NoteTypes.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Win32Handles.hpp"
#include "platform/WindowLayerManager.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MainWindow.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/NoteEditorHost.hpp"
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

using pin_notes::core::LayerMode;
using pin_notes::core::LineEnding;
using pin_notes::core::NoteFormat;
using pin_notes::core::NoteId;
using pin_notes::core::PopOutWindowState;
using pin_notes::core::WindowBounds;
using pin_notes::core::kInvalidNoteId;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::platform::WindowLayerManager;
using pin_notes::platform::make_session_io;
using pin_notes::test_platform::ScopedCommandHost;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::create_dwrite_factory;
using pin_notes::test_platform::make_editor_note;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::ClassicCaptionGlyph;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::FontLoader;
using pin_notes::ui::MainWindow;
using pin_notes::ui::MarkdownRenderer;
using pin_notes::ui::NoteEditorHost;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::ThemePalette;
using pin_notes::ui::Win98ChromeMetrics;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::dip_to_px;
using pin_notes::ui::draw_classic_caption_glyph;
using pin_notes::ui::draw_classic_window_frame;
using pin_notes::ui::kNotePagePaddingXDip;
using pin_notes::ui::kNotePagePaddingYDip;
using pin_notes::ui::use_compact_layer_buttons;
using pin_notes::ui::win98_chrome_metrics;

constexpr COLORREF kBgColor = RGB(212, 208, 200);
constexpr COLORREF kGlyphColor = RGB(0, 0, 0);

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

struct LayerPosAuditState {
    WindowLayerManager* mgr = nullptr;
    int frame_changed_count = 0;
    int swp_show_or_hide_count = 0;
    int style_changing_count = 0;
    int pos_changing_count = 0;
    int clamped_during_transition = 0;
    bool in_transition = false;
};

constexpr wchar_t kAuditClassName[] = L"PinNotesPolishAWlmAuditClass";

LRESULT CALLBACK audit_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) noexcept {
    auto* st = reinterpret_cast<LayerPosAuditState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (st != nullptr) {
        if (msg == WM_WINDOWPOSCHANGING && lparam != 0) {
            auto* pos = reinterpret_cast<WINDOWPOS*>(lparam);
            const UINT in_flags = pos->flags;
            const HWND in_insert = pos->hwndInsertAfter;
            if ((in_flags & static_cast<UINT>(SWP_FRAMECHANGED)) != 0) {
                ++st->frame_changed_count;
            }
            if ((in_flags & static_cast<UINT>(SWP_SHOWWINDOW | SWP_HIDEWINDOW)) != 0) {
                ++st->swp_show_or_hide_count;
            }
            ++st->pos_changing_count;
            if (st->mgr != nullptr) {
                st->mgr->handle_window_pos_changing(pos);
            }
            if (st->in_transition && (pos->flags != in_flags || pos->hwndInsertAfter != in_insert)) {
                ++st->clamped_during_transition;
            }
            return 0;
        }
        if (msg == WM_STYLECHANGING) {
            ++st->style_changing_count;
        }
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

ATOM ensure_audit_class() noexcept {
    static const ATOM atom = []() noexcept -> ATOM {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &audit_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = kAuditClassName;
        return ::RegisterClassExW(&wc);
    }();
    return atom;
}

class ScopedAuditWindow {
public:
    explicit ScopedAuditWindow(DWORD ex_style = 0) noexcept {
        if (ensure_audit_class() == 0) {
            return;
        }
        hwnd_ = ::CreateWindowExW(ex_style, kAuditClassName, L"", WS_POPUP, 80, 80, 320, 240,
                                  nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
    }

    ~ScopedAuditWindow() noexcept {
        if (hwnd_ != nullptr) {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            ::DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
    }

    HWND hwnd() const noexcept { return hwnd_; }

private:
    HWND hwnd_ = nullptr;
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

}  // namespace

TEST(SlicePolishA_WindowLayerManager, PathANoFrameChangedAndDesktopPinnedNoOpStyleGuard) {
    // Declare owner before target window for clean reverse destruction.
    ScopedAuditWindow owner{};
    ScopedAuditWindow win{WS_EX_APPWINDOW};
    REQUIRE(owner.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);

    LayerPosAuditState audit{};
    WindowLayerManager mgr{win.hwnd(), true, [&]() { return owner.hwnd(); }};
    audit.mgr = &mgr;
    ::SetWindowLongPtrW(win.hwnd(), GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&audit));

    // 1. Transition Normal -> AlwaysOnTop -> DesktopPinned -> Normal must NEVER emit
    //    SWP_FRAMECHANGED or SWP_SHOWWINDOW/SWP_HIDEWINDOW on hidden HWND.
    audit.in_transition = true;
    REQUIRE(mgr.apply_mode(LayerMode::AlwaysOnTop));
    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
    audit.in_transition = false;

    CHECK_EQ(audit.frame_changed_count, 0);
    CHECK_EQ(audit.swp_show_or_hide_count, 0);
    CHECK_EQ(audit.clamped_during_transition, 0);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
    CHECK((::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0);
    CHECK((::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE) & WS_EX_APPWINDOW) == 0);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) == owner.hwnd());

    // 2. Redundant on_explorer_restarted() with UNCHANGED owner must NOT churn GWL_EXSTYLE
    //    (style_or_owner_changed guard) and must keep style/owner/hidden state intact.
    audit.style_changing_count = 0;
    audit.frame_changed_count = 0;
    audit.swp_show_or_hide_count = 0;
    audit.in_transition = true;
    REQUIRE(mgr.on_explorer_restarted());
    audit.in_transition = false;

    CHECK_EQ(audit.style_changing_count, 0);
    CHECK_EQ(audit.frame_changed_count, 0);
    CHECK_EQ(audit.swp_show_or_hide_count, 0);
    CHECK_EQ(audit.clamped_during_transition, 0);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
    CHECK((::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) == owner.hwnd());

    // 3. Return to Normal also omits SWP_FRAMECHANGED and clears owner/toolwindow cleanly.
    audit.frame_changed_count = 0;
    audit.swp_show_or_hide_count = 0;
    audit.in_transition = true;
    REQUIRE(mgr.apply_mode(LayerMode::Normal));
    audit.in_transition = false;

    CHECK_EQ(audit.frame_changed_count, 0);
    CHECK_EQ(audit.swp_show_or_hide_count, 0);
    CHECK_EQ(audit.clamped_during_transition, 0);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
    CHECK((::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE) & WS_EX_TOOLWINDOW) == 0);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) == nullptr);

    ::SetWindowLongPtrW(win.hwnd(), GWLP_USERDATA, 0);
}

TEST(SlicePolishA_ThemeClassicChrome, Experience11MetricsCompactHelperOuterFrameAndCaptionGlyphs) {
    const ThemePalette& pal = default_win98_theme().palette;

    // 1. eXperience11 palette & chrome metrics.
    CHECK_EQ(pal.title_active_left, RGB(10, 36, 106));
    CHECK_EQ(pal.title_active_right, RGB(166, 202, 240));
    CHECK_EQ(pal.title_inactive_left, RGB(128, 128, 128));
    CHECK_EQ(pal.title_inactive_right, RGB(192, 192, 192));
    CHECK_EQ(pal.title_inactive_text, RGB(212, 208, 200));
    CHECK_EQ(pal.frame_outer_shadow, RGB(64, 64, 64));

    const Win98ChromeMetrics restored = win98_chrome_metrics(false);
    CHECK_EQ(restored.outer_inset_dip, 4.0f);
    CHECK_EQ(restored.title_strip_dip, 18.0f);
    CHECK_EQ(restored.title_gap_dip, 1.0f);
    CHECK_EQ(restored.button_pad_dip, 2.0f);
    CHECK_EQ(restored.caption_height_dip, 22);

    const Win98ChromeMetrics maximized = win98_chrome_metrics(true);
    CHECK_EQ(maximized.outer_inset_dip, 0.0f);
    CHECK_EQ(maximized.title_strip_dip, 18.0f);
    CHECK_EQ(maximized.title_gap_dip, 1.0f);
    CHECK_EQ(maximized.caption_height_dip, 18);

    // 2. Shared compact layer-button threshold helper.
    CHECK(use_compact_layer_buttons(0.0f));
    CHECK(use_compact_layer_buttons(300.0f));
    CHECK(use_compact_layer_buttons(419.0f));
    CHECK(!use_compact_layer_buttons(420.0f));
    CHECK(!use_compact_layer_buttons(960.0f));
    CHECK(use_compact_layer_buttons(std::numeric_limits<float>::quiet_NaN()));

    // 3. Outer Classic window frame bevel polarity:
    //    outer TL #D4D0C8, inner TL #FFFFFF, inner BR #808080, outer BR #404040.
    {
        DibCanvas canvas(24, 24);
        REQUIRE(canvas.valid());
        constexpr COLORREF kSentinel = RGB(255, 0, 255);
        canvas.clear(kSentinel);

        UniqueGdiObject<HPEN> pen_face(::CreatePen(PS_SOLID, 1, pal.chrome_face));
        UniqueGdiObject<HPEN> pen_hi(::CreatePen(PS_SOLID, 1, pal.highlight));
        UniqueGdiObject<HPEN> pen_sh(::CreatePen(PS_SOLID, 1, pal.shadow));
        UniqueGdiObject<HPEN> pen_frame_dark(::CreatePen(PS_SOLID, 1, pal.frame_outer_shadow));
        REQUIRE(pen_face && pen_hi && pen_sh && pen_frame_dark);

        const RECT rc{2, 2, 22, 22};
        draw_classic_window_frame(canvas.dc.get(), rc, pen_face.get(), pen_hi.get(), pen_sh.get(),
                                  pen_frame_dark.get());
        ::GdiFlush();

        CHECK_EQ(canvas.at(2, 2), pal.chrome_face);          // outer TL
        CHECK_EQ(canvas.at(3, 3), pal.highlight);            // inner TL
        CHECK_EQ(canvas.at(20, 20), pal.shadow);             // inner BR
        CHECK_EQ(canvas.at(21, 21), pal.frame_outer_shadow); // outer BR
        CHECK_EQ(canvas.at(10, 10), kSentinel);              // interior untouched
        CHECK_EQ(canvas.at(1, 1), kSentinel);                // exterior untouched
    }

    // 4. Pixel-crisp Classic vector caption glyphs for Minimize/Maximize/Restore/Close
    //    at 100% and 150% DPI without bleeding outside button rect.
    const std::array<ClassicCaptionGlyph, 4> glyphs = {{
        ClassicCaptionGlyph::Minimize,
        ClassicCaptionGlyph::Maximize,
        ClassicCaptionGlyph::Restore,
        ClassicCaptionGlyph::Close,
    }};
    for (float scale : {1.0f, 1.5f}) {
        const int bw = dip_to_px(16.0f, scale);
        const int bh = dip_to_px(14.0f, scale);
        DibCanvas canvas(bw + 8, bh + 8);
        REQUIRE(canvas.valid());
        const RECT brc{4, 4, 4 + bw, 4 + bh};

        for (ClassicCaptionGlyph g : glyphs) {
            canvas.clear(kBgColor);
            draw_classic_caption_glyph(canvas.dc.get(), brc, g, kGlyphColor, scale);
            ::GdiFlush();

            std::size_t inside_ink = 0;
            std::size_t outside_ink = 0;
            for (int y = 0; y < canvas.h; ++y) {
                for (int x = 0; x < canvas.w; ++x) {
                    const bool is_ink = (canvas.at(x, y) == kGlyphColor);
                    const bool inside = (x >= brc.left && x < brc.right &&
                                         y >= brc.top && y < brc.bottom);
                    if (is_ink) {
                        if (inside) {
                            ++inside_ink;
                        } else {
                            ++outside_ink;
                        }
                    }
                }
            }
            CHECK(inside_ink >= 10u);
            CHECK_EQ(outside_ink, std::size_t{0});
        }
    }

    // Degenerate rects & null DC are safe no-ops.
    draw_classic_caption_glyph(nullptr, RECT{0, 0, 16, 14}, ClassicCaptionGlyph::Close, kGlyphColor);
    {
        DibCanvas tiny(8, 8);
        REQUIRE(tiny.valid());
        tiny.clear(kBgColor);
        draw_classic_caption_glyph(tiny.dc.get(), RECT{2, 2, 4, 4}, ClassicCaptionGlyph::Close,
                                   kGlyphColor, 1.0f);
        draw_classic_caption_glyph(tiny.dc.get(), RECT{5, 5, 2, 2}, ClassicCaptionGlyph::Restore,
                                   kGlyphColor, 1.0f);
    }
}

TEST(SlicePolishA_NoteEditorMargins, EmGetRectMatchesSharedPagePaddingAcrossDpiAndTinyRects) {
    CHECK_EQ(kNotePagePaddingXDip, 16.0f);
    CHECK_EQ(kNotePagePaddingYDip, 12.0f);

    FontLoader fonts{};
    fonts.load_default(nullptr);
    NoteEditorHost editor{};
    ScopedCommandHost host(L"PolishAMargins", &editor);
    REQUIRE(host.valid());

    std::size_t edit_calls = 0;
    editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
        ++edit_calls;
        return 0;
    });

    REQUIRE(editor.create(host.hwnd(), &fonts, &default_win98_theme(), 1.0f, 4101));
    REQUIRE(editor.load_note(make_editor_note(1, "Hello margins\r\nLine 2", LineEnding::Crlf, 1)));
    CHECK_EQ(edit_calls, std::size_t{0});

    // 1. Standard bounds at 100% DPI -> EM_GETRECT inset by (16, 12) px.
    editor.set_bounds(RECT{0, 0, 420, 300});
    CHECK_EQ(edit_calls, std::size_t{0});

    RECT client100{};
    RECT fmt100{};
    REQUIRE(::GetClientRect(editor.hwnd(), &client100) != FALSE);
    ::SendMessageW(editor.hwnd(), EM_GETRECT, 0, reinterpret_cast<LPARAM>(&fmt100));
    CHECK_EQ(fmt100.left, client100.left + dip_to_px(kNotePagePaddingXDip, 1.0f));
    CHECK_EQ(fmt100.top, client100.top + dip_to_px(kNotePagePaddingYDip, 1.0f));
    CHECK_EQ(fmt100.right, client100.right - dip_to_px(kNotePagePaddingXDip, 1.0f));
    CHECK_EQ(fmt100.bottom, client100.bottom - dip_to_px(kNotePagePaddingYDip, 1.0f));

    // 2. Scaling to 150% DPI updates EM_GETRECT to (24, 18) px with zero false EN_CHANGE.
    editor.set_dpi_scale(1.5f);
    CHECK_EQ(edit_calls, std::size_t{0});

    RECT client150{};
    RECT fmt150{};
    REQUIRE(::GetClientRect(editor.hwnd(), &client150) != FALSE);
    ::SendMessageW(editor.hwnd(), EM_GETRECT, 0, reinterpret_cast<LPARAM>(&fmt150));
    CHECK_EQ(fmt150.left, client150.left + dip_to_px(kNotePagePaddingXDip, 1.5f));
    CHECK_EQ(fmt150.top, client150.top + dip_to_px(kNotePagePaddingYDip, 1.5f));
    CHECK_EQ(fmt150.right, client150.right - dip_to_px(kNotePagePaddingXDip, 1.5f));
    CHECK_EQ(fmt150.bottom, client150.bottom - dip_to_px(kNotePagePaddingYDip, 1.5f));

    // 3. Tiny bounds (< 2 * pad) must clamp safely without producing an inverted rect.
    editor.set_bounds(RECT{0, 0, 12, 10});
    CHECK_EQ(edit_calls, std::size_t{0});
    RECT fmt_tiny{};
    ::SendMessageW(editor.hwnd(), EM_GETRECT, 0, reinterpret_cast<LPARAM>(&fmt_tiny));
    CHECK(fmt_tiny.right >= fmt_tiny.left);
    CHECK(fmt_tiny.bottom >= fmt_tiny.top);

    // 4. Restoring normal bounds restores exact 150% DPI padding cleanly.
    editor.set_bounds(RECT{0, 0, 500, 360});
    CHECK_EQ(edit_calls, std::size_t{0});
    RECT client_restored{};
    RECT fmt_restored{};
    REQUIRE(::GetClientRect(editor.hwnd(), &client_restored) != FALSE);
    ::SendMessageW(editor.hwnd(), EM_GETRECT, 0, reinterpret_cast<LPARAM>(&fmt_restored));
    CHECK_EQ(fmt_restored.left, client_restored.left + dip_to_px(kNotePagePaddingXDip, 1.5f));
    CHECK_EQ(fmt_restored.top, client_restored.top + dip_to_px(kNotePagePaddingYDip, 1.5f));
    CHECK_EQ(fmt_restored.right, client_restored.right - dip_to_px(kNotePagePaddingXDip, 1.5f));
    CHECK_EQ(fmt_restored.bottom, client_restored.bottom - dip_to_px(kNotePagePaddingYDip, 1.5f));
}

TEST(SlicePolishA_MarkdownAlignment, ViewModeUsesSharedPaddingAndCompactVerticalRhythm) {
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    MarkdownRenderer renderer(dwrite.get(), &fonts, &default_win98_theme());

    const std::string md = "First paragraph.\n\nSecond paragraph.\n\n- Item A\n- Item B\n";
    const auto doc = pin_notes::core::parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 4u);

    const auto layout = renderer.build_layout(doc, NoteFormat::Markdown, md, 500.0f);
    REQUIRE(layout.blocks.size() == 4u);

    // Margins match shared Theme constants.
    CHECK_EQ(layout.blocks[0].bounds.x, kNotePagePaddingXDip);
    CHECK_EQ(layout.blocks[0].bounds.y, kNotePagePaddingYDip);

    // Tightened vertical rhythm matching compact single-spaced RichEdit Edit Mode.
    const float para_gap =
        layout.blocks[1].bounds.y - (layout.blocks[0].bounds.y + layout.blocks[0].bounds.height);
    const float list_gap =
        layout.blocks[3].bounds.y - (layout.blocks[2].bounds.y + layout.blocks[2].bounds.height);
    CHECK(para_gap > 0.0f && para_gap <= 6.0f);
    CHECK(list_gap > 0.0f && list_gap <= 3.0f);
}

TEST(SlicePolishA_MainAndPopOut, CtrlNAutoEditAndNarrowPopOutCompactButtonsAndCaptionGeometry) {
    ScopedTempDir tmp(L"PolishA_MainPop");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());

    const NoteId initial_id = coord.create_temporary_note();
    REQUIRE(initial_id != kInvalidNoteId);
    (void)coord.edit_note_body(initial_id, "# Existing Note\r\nNon-empty content.\r\n");

    // 1. MainWindow: Ctrl+N creates blank note, selects it in Edit Mode, applies margins,
    //    and keeps hidden test HWND strictly hidden.
    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    CHECK(::IsWindowVisible(main_win.hwnd()) == FALSE);

    main_win.select_note(initial_id);
    CHECK(!main_win.note_pane().is_edit_mode());

    CHECK(main_win.handle_shortcut('N', true, false));
    CHECK_EQ(coord.store().notes().size(), std::size_t{2});
    CHECK(coord.active_note_id() != initial_id);
    CHECK(main_win.note_pane().is_edit_mode());
    CHECK(main_win.note_pane().editor_host().is_visible());
    CHECK(::IsWindowVisible(main_win.hwnd()) == FALSE);

    // Verify MainWindow caption button spacing: 0px between Min(3) & Max(4), 2px before Close(5),
    // and full Normal/Top/Desktop labels at >= 420 DIP width.
    CHECK(std::wstring_view(main_win.title_button_label(0)) == L"Normal");
    CHECK(std::wstring_view(main_win.title_button_label(1)) == L"Top");
    CHECK(std::wstring_view(main_win.title_button_label(2)) == L"Desktop");

    const auto mw_min = main_win.title_button_rect_px(3);
    const auto mw_max = main_win.title_button_rect_px(4);
    const auto mw_cls = main_win.title_button_rect_px(5);
    CHECK_EQ(mw_min.x + mw_min.width, mw_max.x);           // 0px gap between Min & Max
    CHECK(mw_cls.x - (mw_max.x + mw_max.width) >= 2);      // >= 2px gap before Close
    CHECK_EQ(mw_min.width, mw_max.width);
    CHECK_EQ(mw_max.width, mw_cls.width);
    CHECK_EQ(mw_min.height, mw_cls.height);

    // 2. Narrow PopOutWindow (< 420 DIP) switches to compact N/T/D buttons and paints cleanly.
    PopOutWindowState narrow_state{
        initial_id, LayerMode::DesktopPinned, WindowBounds{120, 120, 340, 280}, false};
    PopOutWindow* pop = coord.open_or_focus_popout(initial_id, &narrow_state, false);
    REQUIRE(pop != nullptr && pop->hwnd() != nullptr);
    CHECK(::IsWindowVisible(pop->hwnd()) == FALSE);
    CHECK_EQ(pop->layer_mode(), LayerMode::DesktopPinned);

    CHECK(std::wstring_view(pop->title_button_label(0)) == L"N");
    CHECK(std::wstring_view(pop->title_button_label(1)) == L"T");
    CHECK(std::wstring_view(pop->title_button_label(2)) == L"D");

    const auto pop_min = pop->title_button_rect_px(3);
    const auto pop_max = pop->title_button_rect_px(4);
    const auto pop_cls = pop->title_button_rect_px(5);
    CHECK_EQ(pop_min.x + pop_min.width, pop_max.x);        // 0px gap between Min & Max
    CHECK(pop_cls.x - (pop_max.x + pop_max.width) >= 2);   // >= 2px gap before Close

    // Offscreen DIB paint smoke on narrow compact Pop-Out.
    {
        DibCanvas dib(340, 280);
        REQUIRE(dib.valid());
        dib.clear(RGB(0, 0, 0));
        pop->paint_to_dc(dib.dc.get());
        ::GdiFlush();
        std::size_t non_black = 0;
        for (std::size_t i = 0; i < 340u * 280u; ++i) {
            if ((dib.pixels[i] & 0x00FFFFFFu) != 0u) {
                ++non_black;
            }
        }
        CHECK(non_black > 500u);
    }

    // 3. Resizing PopOutWindow to >= 420 DIP restores full Normal/Top/Desktop labels!
    ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, 480, 320,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(std::wstring_view(pop->title_button_label(0)) == L"Normal");
    CHECK(std::wstring_view(pop->title_button_label(1)) == L"Top");
    CHECK(std::wstring_view(pop->title_button_label(2)) == L"Desktop");

    coord.close_all_popouts();
    main_win.destroy();
}
