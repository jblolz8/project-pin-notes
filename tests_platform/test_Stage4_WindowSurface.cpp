#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/NoteTypes.hpp"
#include "platform/AppPaths.hpp"
#include "platform/FileWatcher.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/BorderlessChrome.hpp"
#include "ui/ClassicWindowSurface.hpp"
#include "ui/FontLoader.hpp"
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
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>

namespace {

using pin_notes::core::ChaptersVisibility;
using pin_notes::core::LayerMode;
using pin_notes::core::NoteFormat;
using pin_notes::core::NoteId;
using pin_notes::core::PopOutWindowState;
using pin_notes::core::RectDip;
using pin_notes::core::SizeDip;
using pin_notes::core::SizePx;
using pin_notes::core::WindowBounds;
using pin_notes::core::kInvalidNoteId;
using pin_notes::platform::FileWatcherStatus;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::make_session_io;
using pin_notes::test_platform::OffscreenDib;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::create_d2d_factory;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::ClassicCaptionButtonSpec;
using pin_notes::ui::ClassicWindowSurface;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::FontLoader;
using pin_notes::ui::GdiFontUpdate;
using pin_notes::ui::MainWindow;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::Theme;
using pin_notes::ui::compute_win98_caption_buttons;
using pin_notes::ui::compute_win98_main_layout;
using pin_notes::ui::compute_win98_popout_layout;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::format_watcher_warning;
using pin_notes::ui::get_window_dpi_scale;
using pin_notes::ui::kDefaultWatcherCapWarningText;
using pin_notes::ui::kDefaultWatcherOfflineWarningText;
using pin_notes::ui::to_win_rect;

static_assert(!std::is_polymorphic_v<ClassicWindowSurface>,
              "ClassicWindowSurface must remain a flat, non-virtual value type");
static_assert(!std::is_copy_constructible_v<ClassicWindowSurface> &&
                  !std::is_copy_assignable_v<ClassicWindowSurface>,
              "ClassicWindowSurface must be non-copyable");
static_assert(!std::is_move_constructible_v<ClassicWindowSurface> &&
                  !std::is_move_assignable_v<ClassicWindowSurface>,
              "ClassicWindowSurface must be non-movable");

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

bool is_live_font(HFONT font) noexcept {
    if (font == nullptr) {
        return false;
    }
    LOGFONTW lf{};
    return ::GetObjectW(font, sizeof(lf), &lf) > 0;
}

bool title_bar_pixels_match(const OffscreenDib& a,
                            const OffscreenDib& b,
                            const RECT& title_rc) noexcept {
    if (!a.valid() || !b.valid() || a.w != b.w || a.h != b.h) {
        return false;
    }
    const int x0 = (std::max)(0, static_cast<int>(title_rc.left));
    const int y0 = (std::max)(0, static_cast<int>(title_rc.top));
    const int x1 = (std::min)(a.w, static_cast<int>(title_rc.right));
    const int y1 = (std::min)(a.h, static_cast<int>(title_rc.bottom));
    if (x1 <= x0 || y1 <= y0) {
        return false;
    }
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            if (a.rgb_at(x, y) != b.rgb_at(x, y)) {
                return false;
            }
        }
    }
    return true;
}

bool has_non_zero_pixels(const OffscreenDib& dib, const RECT& rc) noexcept {
    if (!dib.valid()) {
        return false;
    }
    const int x0 = (std::max)(0, static_cast<int>(rc.left));
    const int y0 = (std::max)(0, static_cast<int>(rc.top));
    const int x1 = (std::min)(dib.w, static_cast<int>(rc.right));
    const int y1 = (std::min)(dib.h, static_cast<int>(rc.bottom));
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            if (dib.rgb_at(x, y) != 0u) {
                return true;
            }
        }
    }
    return false;
}

}  // namespace

TEST(Stage4_WindowSurface, DpiFontNullGuardPreservesLiveHandlesAndUpdatesCleanly) {
    const Theme& theme = default_win98_theme();
    FontLoader loader{};  // Fallback system fonts (Segoe UI / Consolas) without disk I/O.

    ClassicWindowSurface surface{};
    {
        GdiFontUpdate init_update = surface.rebuild_gdi_resources(theme, loader, 1.0f);
        CHECK(init_update.font_ui_updated);
        CHECK(init_update.font_ui_bold_updated);
        CHECK(!init_update.retired_font_ui);
    }

    HFONT orig_ui = surface.font_ui();
    HFONT orig_bold = surface.font_ui_bold();
    REQUIRE(is_live_font(orig_ui));
    REQUIRE(is_live_font(orig_bold));

    // 1. Failed font rebuild (both null handles) must preserve existing live HFONTs untouched.
    {
        GdiFontUpdate null_both = surface.apply_rebuilt_fonts({}, {});
        CHECK(!null_both.font_ui_updated);
        CHECK(!null_both.font_ui_bold_updated);
        CHECK(!null_both.retired_font_ui);
        CHECK_EQ(surface.font_ui(), orig_ui);
        CHECK_EQ(surface.font_ui_bold(), orig_bold);
        CHECK(is_live_font(surface.font_ui()));
        CHECK(is_live_font(surface.font_ui_bold()));
    }

    // 2. Partial failure: valid UI font + null bold font updates UI font while preserving bold,
    //    and keeps the superseded UI font alive in retired_font_ui until scope exit.
    HFONT mid_ui = nullptr;
    {
        UniqueGdiObject<HFONT> replacement_ui =
            loader.create_gdi_font(false, theme.typography.ui_chrome_dip, 1.5f, FW_MEDIUM, false);
        REQUIRE(static_cast<bool>(replacement_ui));
        mid_ui = replacement_ui.get();

        GdiFontUpdate partial = surface.apply_rebuilt_fonts(std::move(replacement_ui), {});
        CHECK(partial.font_ui_updated);
        CHECK(!partial.font_ui_bold_updated);
        CHECK_EQ(surface.font_ui(), mid_ui);
        CHECK_EQ(surface.font_ui_bold(), orig_bold);
        CHECK_EQ(partial.retired_font_ui.get(), orig_ui);
        CHECK(is_live_font(partial.retired_font_ui.get()));  // Still live for WM_SETFONT handoff.
        CHECK(is_live_font(surface.font_ui()));
        CHECK(is_live_font(surface.font_ui_bold()));
    }
    CHECK(is_live_font(surface.font_ui()));
    CHECK(is_live_font(surface.font_ui_bold()));

    // 3. Partial failure: null UI font + valid bold font preserves UI font while updating bold.
    {
        UniqueGdiObject<HFONT> replacement_bold =
            loader.create_gdi_font(false, theme.typography.ui_chrome_dip, 2.0f, FW_BOLD, false);
        REQUIRE(static_cast<bool>(replacement_bold));
        HFONT next_bold = replacement_bold.get();

        GdiFontUpdate partial = surface.apply_rebuilt_fonts({}, std::move(replacement_bold));
        CHECK(!partial.font_ui_updated);
        CHECK(partial.font_ui_bold_updated);
        CHECK(!partial.retired_font_ui);
        CHECK_EQ(surface.font_ui(), mid_ui);
        CHECK_EQ(surface.font_ui_bold(), next_bold);
        CHECK(is_live_font(surface.font_ui()));
        CHECK(is_live_font(surface.font_ui_bold()));
    }

    // 4. Adversarial DPI scales (0, negative, NaN, +Inf) sanitize cleanly to valid live fonts.
    const std::array<float, 5> bad_scales = {
        0.0f,
        -2.0f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };
    for (float bad_scale : bad_scales) {
        GdiFontUpdate upd = surface.rebuild_gdi_resources(theme, loader, bad_scale);
        CHECK(upd.font_ui_updated);
        CHECK(upd.font_ui_bold_updated);
        CHECK(is_live_font(surface.font_ui()));
        CHECK(is_live_font(surface.font_ui_bold()));
        CHECK(surface.brush_chrome() != nullptr);
        CHECK(surface.brush_surface() != nullptr);
        CHECK(surface.brush_list_bg() != nullptr);
        CHECK(surface.brush_sel_bg() != nullptr);
        CHECK(surface.pen_hi() != nullptr);
        CHECK(surface.pen_face() != nullptr);
        CHECK(surface.pen_sh() != nullptr);
        CHECK(surface.pen_dark() != nullptr);
        CHECK(surface.pen_frame_dark() != nullptr);
    }
}

TEST(Stage4_WindowSurface, PopOutAndMainWindowRetainLiveFontsAcrossDpiChanges) {
    ScopedTempDir tmp(L"S42_DpiLiveFonts");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const NoteId note_id = coord.create_temporary_note();
    REQUIRE(note_id != kInvalidNoteId);
    (void)coord.edit_note_body(note_id, "# DPI Test\r\nContent.\r\n");

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    main_win.begin_inline_rename(note_id);
    REQUIRE(main_win.rename_edit_hwnd() != nullptr);

    PopOutWindow* pop = coord.open_or_focus_popout(note_id, nullptr, false);
    REQUIRE(pop != nullptr);
    REQUIRE(pop->hwnd() != nullptr);

    // Verify PopOutWindow class name and WS_EX_ACCEPTFILES exclusion remain intact.
    wchar_t pop_cls[128]{};
    const int pop_cls_len = ::GetClassNameW(pop->hwnd(), pop_cls, 128);
    REQUIRE(pop_cls_len > 0);
    CHECK(std::wstring_view(pop_cls, static_cast<std::size_t>(pop_cls_len)) ==
          PopOutWindow::kWindowClassName);
    CHECK_EQ((::GetWindowLongPtrW(pop->hwnd(), GWL_EXSTYLE) & WS_EX_ACCEPTFILES), LONG_PTR{0});

    const std::array<UINT, 5> dpis = {96u, 120u, 144u, 192u, 96u};
    int main_lf_height_96 = 0;
    int main_lf_height_192 = 0;
    int pop_lf_height_96 = 0;
    int pop_lf_height_192 = 0;
    for (UINT dpi : dpis) {
        RECT main_rect{0, 0, 800, 600};
        RECT pop_rect{50, 50, 570, 530};
        ::SendMessageW(main_win.hwnd(), WM_DPICHANGED, MAKEWPARAM(dpi, dpi),
                       reinterpret_cast<LPARAM>(&main_rect));
        ::SendMessageW(pop->hwnd(), WM_DPICHANGED, MAKEWPARAM(dpi, dpi),
                       reinterpret_cast<LPARAM>(&pop_rect));

        CHECK(is_live_font(main_win.surface().font_ui()));
        CHECK(is_live_font(main_win.surface().font_ui_bold()));
        CHECK(is_live_font(pop->surface().font_ui()));
        CHECK(is_live_font(pop->surface().font_ui_bold()));

        LOGFONTW lf_main{};
        LOGFONTW lf_pop{};
        REQUIRE(::GetObjectW(main_win.surface().font_ui(), sizeof(lf_main), &lf_main) > 0);
        REQUIRE(::GetObjectW(pop->surface().font_ui(), sizeof(lf_pop), &lf_pop) > 0);
        if (dpi == 96u && main_lf_height_96 == 0) {
            main_lf_height_96 = std::abs(lf_main.lfHeight);
            pop_lf_height_96 = std::abs(lf_pop.lfHeight);
        } else if (dpi == 192u) {
            main_lf_height_192 = std::abs(lf_main.lfHeight);
            pop_lf_height_192 = std::abs(lf_pop.lfHeight);
        }

        HFONT search_font =
            reinterpret_cast<HFONT>(::SendMessageW(main_win.search_edit_hwnd(), WM_GETFONT, 0, 0));
        CHECK_EQ(search_font, main_win.surface().font_ui());
        CHECK(is_live_font(search_font));

        REQUIRE(main_win.rename_edit_hwnd() != nullptr);
        HFONT rename_font = reinterpret_cast<HFONT>(
            ::SendMessageW(main_win.rename_edit_hwnd(), WM_GETFONT, 0, 0));
        CHECK_EQ(rename_font, main_win.surface().font_ui());
        CHECK(is_live_font(rename_font));
    }
    CHECK(main_lf_height_192 > main_lf_height_96);
    CHECK(pop_lf_height_192 > pop_lf_height_96);

    // PopOutWindow WM_CLOSE destroys HWND via WM_DESTROY and releases render resources immediately.
    OffscreenDib pop_dib(520, 480);
    REQUIRE(pop_dib.valid());
    pop->paint_to_dc(pop_dib.dc.get());
    CHECK(pop->surface().has_back_buffer());
    ::SendMessageW(pop->hwnd(), WM_CLOSE, 0, 0);
    CHECK(pop->hwnd() == nullptr);
    CHECK(!pop->surface().has_back_buffer());
    CHECK(pop->surface().dc_render_target() == nullptr);

    coord.reap_retired_popouts();
    main_win.destroy();
}

TEST(Stage4_WindowSurface, ZeroGdiAndUserHandleLeaksAcrossSurfaceChurn) {
    const Theme& theme = default_win98_theme();
    FontLoader loader{};
    auto d2d_factory = create_d2d_factory();
    REQUIRE(static_cast<bool>(d2d_factory));
    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    HICON fallback_icon = ::LoadIconW(nullptr, IDI_APPLICATION);
    REQUIRE(fallback_icon != nullptr);

    // Warm-up once so any one-time OS/GDI/D2D internal caches settle before sampling handle counts.
    {
        ClassicWindowSurface warm{};
        warm.set_fallback_small_icon(fallback_icon);
        (void)warm.rebuild_gdi_resources(theme, loader, 1.0f);
        warm.reload_titlebar_icon(hinst, 1.0f);
        (void)warm.ensure_dc_render_target(d2d_factory.get());
        CHECK(warm.ensure_back_buffer(nullptr, 200, 150));
    }

    const HANDLE proc = ::GetCurrentProcess();
    const DWORD gdi_before = ::GetGuiResources(proc, GR_GDIOBJECTS);
    const DWORD user_before = ::GetGuiResources(proc, GR_USEROBJECTS);

    {
        ClassicWindowSurface surface{};
        surface.set_fallback_small_icon(fallback_icon);
        CHECK_EQ(surface.effective_titlebar_icon(), fallback_icon);

        // 1. Repeated DPI GDI rebuilds + icon reloads.
        const std::array<float, 4> scales = {1.0f, 1.25f, 1.5f, 2.0f};
        for (int i = 0; i < 40; ++i) {
            const float s = scales[static_cast<std::size_t>(i) % scales.size()];
            GdiFontUpdate upd = surface.rebuild_gdi_resources(theme, loader, s);
            CHECK(upd.font_ui_updated);
            CHECK(upd.font_ui_bold_updated);
            surface.reload_titlebar_icon((i % 5 == 0) ? nullptr : hinst, s);
            CHECK(surface.titlebar_icon_px() >= 16);
            CHECK(surface.effective_titlebar_icon() != nullptr);
        }

        // 1b. Exact reload_titlebar_icon DPI sizing, clamp ceiling, and nullptr fallback.
        surface.reload_titlebar_icon(hinst, 1.0f);
        CHECK_EQ(surface.titlebar_icon_px(), 16);
        surface.reload_titlebar_icon(hinst, 1.5f);
        CHECK_EQ(surface.titlebar_icon_px(), 24);
        surface.reload_titlebar_icon(hinst, 2.0f);
        CHECK_EQ(surface.titlebar_icon_px(), 32);
        surface.reload_titlebar_icon(hinst, 32.0f);
        CHECK_EQ(surface.titlebar_icon_px(), 256);
        surface.reload_titlebar_icon(hinst, std::numeric_limits<float>::quiet_NaN());
        CHECK_EQ(surface.titlebar_icon_px(), 16);
        surface.reload_titlebar_icon(nullptr, 1.5f);
        CHECK_EQ(surface.titlebar_icon_px(), 24);
        CHECK_EQ(surface.effective_titlebar_icon(), fallback_icon);

        // 2. Back-buffer resize churn: small -> large -> reuse -> exact slack hysteresis ->
        //    shrink+trim -> invalid-arg preservation -> overflow guards.
        for (int iter = 0; iter < 15; ++iter) {
            const bool retained_from_odd_iter = (iter > 0 && (iter % 2 == 0));
            CHECK(surface.ensure_back_buffer(nullptr, 100, 80));
            CHECK(surface.has_back_buffer());
            CHECK_EQ(surface.back_width(), retained_from_odd_iter ? 384 : 128);
            CHECK_EQ(surface.back_height(), retained_from_odd_iter ? 256 : 128);

            CHECK(surface.ensure_back_buffer(nullptr, 640, 480));
            CHECK_EQ(surface.back_width(), 640);
            CHECK_EQ(surface.back_height(), 512);

            // Smaller request fits existing capacity without reallocation.
            HDC prev_dc = surface.back_dc();
            CHECK(surface.ensure_back_buffer(nullptr, 500, 400));
            CHECK_EQ(surface.back_dc(), prev_dc);
            CHECK_EQ(surface.back_width(), 640);
            CHECK_EQ(surface.back_height(), 512);

            // Exact slack_px hysteresis boundary (diff == 256 retains, negative args no-op,
            // diff == 257 trims).
            surface.trim_back_buffer_if_oversized(-10, 200, 256);
            surface.trim_back_buffer_if_oversized(200, 200, -1);
            surface.trim_back_buffer_if_oversized(384, 256, 256);
            CHECK(surface.has_back_buffer());
            CHECK_EQ(surface.back_dc(), prev_dc);
            surface.trim_back_buffer_if_oversized(384, 255, 256);
            CHECK(!surface.has_back_buffer());
            CHECK_EQ(surface.back_width(), 0);
            CHECK_EQ(surface.back_height(), 0);

            // Overflow / invalid dimensions must fail cleanly when empty AND preserve an active
            // live back buffer without tearing it down.
            CHECK(!surface.ensure_back_buffer(nullptr, 0, 100));
            CHECK(!surface.ensure_back_buffer(nullptr, 100, -1));
            CHECK(!surface.ensure_back_buffer(
                nullptr, ClassicWindowSurface::kMaxBackBufferDimPx + 1, 100));
            CHECK(!surface.ensure_back_buffer(
                nullptr, 100, (std::numeric_limits<int>::max)()));
            CHECK(!surface.has_back_buffer());

            // Reallocate and verify invalid/oversized calls preserve the existing live buffer.
            CHECK(surface.ensure_back_buffer(nullptr, 320, 240));
            HDC live_dc = surface.back_dc();
            CHECK(!surface.ensure_back_buffer(
                nullptr, ClassicWindowSurface::kMaxBackBufferDimPx + 1, 240));
            CHECK(!surface.ensure_back_buffer(nullptr, 0, 240));
            CHECK(surface.has_back_buffer());
            CHECK_EQ(surface.back_dc(), live_dc);
            CHECK_EQ(surface.back_width(), 384);
            CHECK_EQ(surface.back_height(), 256);

            CHECK(surface.ensure_dc_render_target(d2d_factory.get()) != nullptr);
            if (iter % 2 == 0) {
                surface.release_all_render_resources();
                CHECK(!surface.has_back_buffer());
                CHECK(surface.dc_render_target() == nullptr);
            }
        }
        // Leave back buffer allocated when `surface` exits scope to verify ~ClassicWindowSurface()
        // restores back_old_bmp_ before destroying DIB and DC.
        CHECK(surface.ensure_back_buffer(nullptr, 256, 256));
        CHECK(surface.has_back_buffer());
    }

    const DWORD gdi_after = ::GetGuiResources(proc, GR_GDIOBJECTS);
    const DWORD user_after = ::GetGuiResources(proc, GR_USEROBJECTS);
    CHECK_EQ(gdi_after, gdi_before);
    CHECK_EQ(user_after, user_before);
}

TEST(Stage4_WindowSurface, ZeroGdiAndUserHandleLeaksAcrossWindowCreatePaintDestroyCycles) {
    ScopedTempDir tmp(L"S42_WinCycles");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const NoteId note_id = coord.create_temporary_note();
    REQUIRE(note_id != kInvalidNoteId);
    (void)coord.edit_note_body(note_id, "# Leak Check\r\n- [ ] Item 1\r\nParagraph text.\r\n");

    auto run_one_cycle = [&]() {
        MainWindow mw{coord};
        REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
        PopOutWindow* pop = coord.open_or_focus_popout(note_id, nullptr, false);
        REQUIRE(pop != nullptr);

        OffscreenDib main_dib(800, 600);
        OffscreenDib pop_dib(520, 480);
        REQUIRE(main_dib.valid() && pop_dib.valid());
        mw.paint_to_dc(main_dib.dc.get());
        pop->paint_to_dc(pop_dib.dc.get());

        RECT r1{0, 0, 960, 640};
        RECT r2{40, 40, 640, 520};
        ::SendMessageW(mw.hwnd(), WM_DPICHANGED, MAKEWPARAM(144, 144),
                       reinterpret_cast<LPARAM>(&r1));
        ::SendMessageW(pop->hwnd(), WM_DPICHANGED, MAKEWPARAM(144, 144),
                       reinterpret_cast<LPARAM>(&r2));
        mw.paint_to_dc(main_dib.dc.get());
        pop->paint_to_dc(pop_dib.dc.get());

        // Trigger WM_EXITSIZEMOVE shrink path as well.
        ::SetWindowPos(mw.hwnd(), nullptr, 0, 0, 500, 340,
                       SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        ::SendMessageW(mw.hwnd(), WM_EXITSIZEMOVE, 0, 0);
        ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, 320, 240,
                       SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        ::SendMessageW(pop->hwnd(), WM_EXITSIZEMOVE, 0, 0);

        coord.close_all_popouts();
        coord.reap_retired_popouts();
        mw.destroy();
    };

    // Warm-up cycle to settle lazy OS/RichEdit/D2D/GDI caches.
    run_one_cycle();

    const HANDLE proc = ::GetCurrentProcess();
    const DWORD gdi_before = ::GetGuiResources(proc, GR_GDIOBJECTS);
    const DWORD user_before = ::GetGuiResources(proc, GR_USEROBJECTS);

    for (int i = 0; i < 6; ++i) {
        run_one_cycle();
    }

    const DWORD gdi_after = ::GetGuiResources(proc, GR_GDIOBJECTS);
    const DWORD user_after = ::GetGuiResources(proc, GR_USEROBJECTS);
    CHECK_EQ(gdi_after, gdi_before);
    CHECK_EQ(user_after, user_before);
}

TEST(Stage4_WindowSurface, MainAndPopOutTitleBarRenderParityAcrossStates) {
    ScopedTempDir tmp(L"S42_Parity");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const NoteId note_id = coord.create_temporary_note();
    REQUIRE(note_id != kInvalidNoteId);
    // Match MainWindow's caption when active note is cleared ("Pin Notes") first, then test
    // matching adversarial caption ("Pin Notes — Adversarial %s %n 100% ...").
    REQUIRE(coord.rename_temporary_note(note_id, "Pin Notes"));
    (void)coord.edit_note_body(note_id, "# Parity\r\nBody.\r\n");

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    main_win.select_note(kInvalidNoteId);

    PopOutWindowState pop_state{};
    pop_state.note_id = note_id;
    pop_state.layer = LayerMode::Normal;
    pop_state.bounds = WindowBounds{100, 100, 640, 480};
    PopOutWindow* pop = coord.open_or_focus_popout(note_id, &pop_state, false);
    REQUIRE(pop != nullptr);
    REQUIRE(pop->hwnd() != nullptr);

    constexpr int kW = 640;
    constexpr int kH = 480;
    REQUIRE(::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, kW, kH,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    REQUIRE(::SetWindowPos(pop->hwnd(), nullptr, 0, 0, kW, kH,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);

    const float scale = get_window_dpi_scale(main_win.hwnd());
    const auto layout = compute_win98_main_layout(
        SizeDip{static_cast<float>(kW) / scale, static_cast<float>(kH) / scale},
        NoteFormat::Markdown, ChaptersVisibility::Collapsed, false);
    const RECT title_rc = to_win_rect(layout.title_bar, scale);

    OffscreenDib main_dib(kW, kH);
    OffscreenDib pop_dib(kW, kH);
    REQUIRE(main_dib.valid() && pop_dib.valid());

    // 1. Active + Normal layer.
    main_win.paint_to_dc(main_dib.dc.get());
    pop->paint_to_dc(pop_dib.dc.get());
    CHECK(has_non_zero_pixels(main_dib, title_rc));
    CHECK(title_bar_pixels_match(main_dib, pop_dib, title_rc));

    // 2. Inactive + Normal layer.
    ::SendMessageW(main_win.hwnd(), WM_ACTIVATE, WA_INACTIVE, 0);
    ::SendMessageW(pop->hwnd(), WM_ACTIVATE, WA_INACTIVE, 0);
    main_win.paint_to_dc(main_dib.dc.get());
    pop->paint_to_dc(pop_dib.dc.get());
    CHECK(title_bar_pixels_match(main_dib, pop_dib, title_rc));

    // 3. Active + AlwaysOnTop layer, then DesktopPinned layer.
    ::SendMessageW(main_win.hwnd(), WM_ACTIVATE, WA_ACTIVE, 0);
    ::SendMessageW(pop->hwnd(), WM_ACTIVATE, WA_ACTIVE, 0);
    for (int step = 0; step < 2; ++step) {
        CHECK(main_win.handle_shortcut('L', true, true));
        CHECK(pop->handle_shortcut('L', true, true));
        CHECK_EQ(main_win.layer_mode(), pop->layer_mode());
        main_win.paint_to_dc(main_dib.dc.get());
        pop->paint_to_dc(pop_dib.dc.get());
        CHECK(title_bar_pixels_match(main_dib, pop_dib, title_rc));
    }

    // 4. Direct maximized vs restored parity + adversarial caption strings (%s %n 100% + ellipsis).
    const Theme& theme = default_win98_theme();
    const auto main_max_layout = compute_win98_main_layout(
        SizeDip{static_cast<float>(kW) / scale, static_cast<float>(kH) / scale},
        NoteFormat::Markdown, ChaptersVisibility::Collapsed, true);
    const auto pop_max_layout = compute_win98_popout_layout(
        SizeDip{static_cast<float>(kW) / scale, static_cast<float>(kH) / scale},
        NoteFormat::Markdown, ChaptersVisibility::Collapsed, true);
    const auto main_max_btns = compute_win98_caption_buttons(
        main_max_layout.title_bar, SizePx{kW, kH}, scale, true, 6, LayerMode::AlwaysOnTop);
    const auto pop_max_btns = compute_win98_caption_buttons(
        pop_max_layout.title_bar, SizePx{kW, kH}, scale, true, 6, LayerMode::AlwaysOnTop);

    const std::wstring adversarial_caption =
        L"Pin Notes \u2014 %s %n %p 100% Long Ellipsis Verification Caption "
        L"0123456789012345678901234567890123456789";

    OffscreenDib max_a(kW, kH);
    OffscreenDib max_b(kW, kH);
    REQUIRE(max_a.valid() && max_b.valid());
    main_win.surface().paint_title_bar(max_a.dc.get(), main_max_layout.title_bar, scale, true,
                                       true, adversarial_caption, main_max_btns, -1,
                                       theme.palette);
    pop->surface().paint_title_bar(max_b.dc.get(), pop_max_layout.title_bar, scale, true, true,
                                   adversarial_caption, pop_max_btns, -1, theme.palette);
    const RECT max_title_rc = to_win_rect(main_max_layout.title_bar, scale);
    CHECK(has_non_zero_pixels(max_a, max_title_rc));
    CHECK(title_bar_pixels_match(max_a, max_b, max_title_rc));

    // 5. Defensive null-DC and empty-caption / uninitialized-surface smoke checks.
    ClassicWindowSurface empty_surface{};
    empty_surface.paint_title_bar(nullptr, main_max_layout.title_bar, scale, true, false, L"",
                                  main_max_btns, -1, theme.palette);
    empty_surface.paint_title_bar(max_a.dc.get(), main_max_layout.title_bar, scale, false, false,
                                  L"", main_max_btns, 0, theme.palette);

    coord.close_all_popouts();
    main_win.destroy();
}

TEST(Stage4_WindowSurface, FormatWatcherWarningMappingAndWindowBanners) {
    // 1. Direct format_watcher_warning contract across all four quadrants.
    FileWatcherStatus normal{};
    CHECK(format_watcher_warning(normal).empty());

    FileWatcherStatus over_cap_only{};
    over_cap_only.skipped_over_cap_dirs = 3;
    CHECK(format_watcher_warning(over_cap_only) == kDefaultWatcherCapWarningText);

    FileWatcherStatus failed_only{};
    failed_only.failed_dirs = 2;
    CHECK(format_watcher_warning(failed_only) == kDefaultWatcherOfflineWarningText);

    FileWatcherStatus both{};
    both.skipped_over_cap_dirs = 1;
    both.failed_dirs = 5;
    CHECK(format_watcher_warning(both) == kDefaultWatcherCapWarningText);

    // 2. Integration with MainWindow and PopOutWindow refresh_watcher_banner().
    ScopedTempDir tmp(L"S42_WatchBanner");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord{make_headless_services(appdata)};
    REQUIRE(coord.init_graphics());
    const NoteId id = coord.create_temporary_note();
    REQUIRE(id != kInvalidNoteId);

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    PopOutWindow* pop = coord.open_or_focus_popout(id, nullptr, false);
    REQUIRE(pop != nullptr);

    main_win.set_watcher_status_override(normal);
    CHECK(main_win.note_pane().watcher_warning().empty());

    main_win.set_watcher_status_override(failed_only);
    CHECK(main_win.note_pane().watcher_warning() == kDefaultWatcherOfflineWarningText);

    main_win.set_watcher_status_override(both);
    CHECK(main_win.note_pane().watcher_warning() == kDefaultWatcherCapWarningText);

    // PopOutWindow reads coordinator.file_watcher().status() (empty when disabled) cleanly.
    pop->refresh_watcher_banner();
    CHECK(pop->note_pane().watcher_warning().empty());

    coord.close_all_popouts();
    main_win.destroy();
}
