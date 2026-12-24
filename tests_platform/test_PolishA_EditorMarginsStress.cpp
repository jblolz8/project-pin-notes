#include "TestFramework.hpp"

#include "NoteEditorTestHelpers.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/NoteTypes.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MainWindow.hpp"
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
#include <random>
#include <string>
#include <string_view>
#include <utility>

namespace {

using pin_notes::core::LineEnding;
using pin_notes::core::NoteId;
using pin_notes::core::NoteRecord;
using pin_notes::core::PopOutWindowState;
using pin_notes::core::WindowBounds;
using pin_notes::platform::UniqueHandle;
using pin_notes::platform::make_session_io;
using pin_notes::test::TestContext;
using pin_notes::test_platform::ScopedCommandHost;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::make_editor_note;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::FontLoader;
using pin_notes::ui::MainWindow;
using pin_notes::ui::NoteEditorHost;
using pin_notes::ui::OpenFileOutcome;
using pin_notes::ui::OpenFileStatus;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::Theme;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::dip_to_px;
using pin_notes::ui::kNotePagePaddingXDip;
using pin_notes::ui::kNotePagePaddingYDip;

RECT compute_expected_formatting_rect(const RECT& client, float dpi_scale) noexcept {
    const int cw = static_cast<int>(client.right - client.left);
    const int ch = static_cast<int>(client.bottom - client.top);
    const int pad_x = std::max(0, dip_to_px(kNotePagePaddingXDip, dpi_scale));
    const int pad_y = std::max(0, dip_to_px(kNotePagePaddingYDip, dpi_scale));
    const int eff_x = std::min(pad_x, std::max(0, (cw - 1) / 2));
    const int eff_y = std::min(pad_y, std::max(0, (ch - 1) / 2));
    return RECT{
        client.left + eff_x,
        client.top + eff_y,
        std::max<LONG>(client.left + eff_x + 1, client.right - eff_x),
        std::max<LONG>(client.top + eff_y + 1, client.bottom - eff_y),
    };
}

bool verify_formatting_rect(TestContext& _ctx, HWND editor_hwnd, float dpi_scale, RECT* out_client = nullptr, RECT* out_fmt = nullptr) {
    if (editor_hwnd == nullptr || ::IsWindow(editor_hwnd) == FALSE) {
        CHECK(editor_hwnd != nullptr && ::IsWindow(editor_hwnd) != FALSE);
        return false;
    }

    RECT client{};
    if (::GetClientRect(editor_hwnd, &client) == FALSE) {
        CHECK(false);
        return false;
    }
    if (out_client != nullptr) {
        *out_client = client;
    }

    const int cw = static_cast<int>(client.right - client.left);
    const int ch = static_cast<int>(client.bottom - client.top);
    if (cw <= 0 || ch <= 0) {
        return false;
    }

    RECT fmt{};
    ::SendMessageW(editor_hwnd, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&fmt));
    if (out_fmt != nullptr) {
        *out_fmt = fmt;
    }

    const RECT expected = compute_expected_formatting_rect(client, dpi_scale);
    CHECK(fmt.right > fmt.left);
    CHECK(fmt.bottom > fmt.top);
    CHECK(fmt.left >= client.left);
    CHECK(fmt.top >= client.top);
    CHECK(fmt.right <= client.right);
    CHECK(fmt.bottom <= client.bottom);
    CHECK_EQ(fmt.left, expected.left);
    CHECK_EQ(fmt.top, expected.top);
    CHECK_EQ(fmt.right, expected.right);
    CHECK_EQ(fmt.bottom, expected.bottom);
    return true;
}

void verify_rect_exact(TestContext& _ctx, const RECT& actual, const RECT& expected) {
    CHECK_EQ(actual.left, expected.left);
    CHECK_EQ(actual.top, expected.top);
    CHECK_EQ(actual.right, expected.right);
    CHECK_EQ(actual.bottom, expected.bottom);
}

bool write_raw_file_win32(const std::wstring& path, std::string_view bytes) noexcept {
    UniqueHandle file(::CreateFileW(
        path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        return false;
    }
    std::size_t total = 0;
    while (total < bytes.size()) {
        const std::size_t remaining = bytes.size() - total;
        const DWORD chunk =
            static_cast<DWORD>(std::min<std::size_t>(remaining, static_cast<std::size_t>(65536u)));
        DWORD written = 0;
        if (::WriteFile(file.get(), bytes.data() + total, chunk, &written, nullptr) == FALSE ||
            written == 0) {
            return false;
        }
        total += static_cast<std::size_t>(written);
    }
    return true;
}

CoordinatorServices make_sandboxed_services(const std::wstring& appdata_dir) {
    CoordinatorServices services{};
    services.session_io = make_session_io(appdata_dir);
    services.enable_tray = false;
    services.enable_file_watcher = false;
    services.is_startup_enabled = []() { return false; };
    services.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    services.get_exe_path = []() { return std::wstring{}; };
    services.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    services.open_hyperlink = [](std::string_view) { return false; };
    return services;
}

void verify_opened_note_clean(TestContext& _ctx,
                              const AppCoordinator& coord,
                              NoteId opened_id,
                              std::uint64_t initial_rev) {
    const NoteRecord* rec = coord.store().find(opened_id);
    CHECK(rec != nullptr);
    if (rec != nullptr) {
        CHECK_EQ(rec->sync.dirty, false);
        CHECK_EQ(rec->content_revision, initial_rev);
    }
}

}  // namespace

TEST(SlicePolishA_NoteEditorMargins, DegenerateBoundsSafeDpiAndVScroll_ZeroFalseDirty) {
    FontLoader font_loader{};
    const Theme& theme = default_win98_theme();
    NoteEditorHost editor{};
    ScopedCommandHost host(L"PolishA_DegenerateDpi", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &font_loader, &theme, 1.0f));

    std::size_t edit_calls = 0;
    editor.set_edit_callback([&edit_calls](NoteId, std::string) -> std::uint64_t {
        ++edit_calls;
        return 0;
    });

    const NoteRecord mixed_note = make_editor_note(
        1u, "caf\xC3\xA9\r\nline 2\n\xF0\x9F\x93\x8C end", LineEnding::Mixed, 7u);
    REQUIRE(editor.load_note(mixed_note));
    const std::string initial_cr = editor.read_cr_text_utf8();
    CHECK(!initial_cr.empty());
    CHECK(initial_cr.find("caf\xC3\xA9") != std::string::npos);
    CHECK(initial_cr.find("\xF0\x9F\x93\x8C") != std::string::npos);
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{7});
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Mixed);

    // Phase A: zero/negative/inverted bounds recovery at 1.0f DPI scale.
    const std::array<RECT, 3> empty_bounds = {{
        RECT{0, 0, 0, 0},
        RECT{0, 0, -20, -10},
        RECT{100, 100, 50, 50},
    }};
    for (const RECT& b : empty_bounds) {
        editor.set_bounds(b);
        RECT client{};
        CHECK(!verify_formatting_rect(_ctx, editor.hwnd(), editor.dpi_scale(), &client));
        CHECK_EQ(edit_calls, std::size_t{0});
        CHECK_EQ(editor.loaded_revision(), std::uint64_t{7});
        CHECK_EQ(editor.loaded_line_ending(), LineEnding::Mixed);
        CHECK_EQ(editor.read_cr_text_utf8(), initial_cr);
    }

    editor.set_bounds(RECT{0, 0, 420, 300});
    {
        RECT client{};
        RECT fmt{};
        REQUIRE(verify_formatting_rect(_ctx, editor.hwnd(), editor.dpi_scale(), &client, &fmt));
        verify_rect_exact(_ctx, fmt, RECT{16, 12, client.right - 16, client.bottom - 12});
    }

    // Phase B: invalid and standard dpi_scale inputs on {0, 0, 420, 300}.
    const std::array<float, 7> safe_scales = {
        std::numeric_limits<float>::quiet_NaN(),
        -2.0f,
        0.0f,
        std::numeric_limits<float>::infinity(),
        1.25f,
        1.5f,
        1.75f,
    };
    for (float s : safe_scales) {
        editor.set_dpi_scale(s);
        const float active_scale = editor.dpi_scale();
        CHECK(std::isfinite(active_scale));
        CHECK(active_scale > 0.0f);
        if (!std::isfinite(s) || s <= 0.0f) {
            CHECK_EQ(active_scale, 1.0f);
        } else {
            CHECK_EQ(active_scale, s);
        }

        RECT client{};
        RECT fmt{};
        CHECK(verify_formatting_rect(_ctx, editor.hwnd(), active_scale, &client, &fmt));
        if (s == 1.25f) {
            verify_rect_exact(_ctx, fmt, RECT{client.left + 20, client.top + 15,
                                              client.right - 20, client.bottom - 15});
        } else if (s == 1.75f) {
            verify_rect_exact(_ctx, fmt, RECT{client.left + 28, client.top + 21,
                                              client.right - 28, client.bottom - 21});
        }
        CHECK_EQ(edit_calls, std::size_t{0});
        CHECK_EQ(editor.loaded_revision(), std::uint64_t{7});
        CHECK_EQ(editor.loaded_line_ending(), LineEnding::Mixed);
        CHECK_EQ(editor.read_cr_text_utf8(), initial_cr);
    }

    // Phase C: scrollable 120-line UTF-8 note at {0, 0, 420, 300}, dpi_scale = 1.25f.
    std::string long_body;
    long_body.reserve(120u * 24u);
    for (int i = 0; i < 120; ++i) {
        long_body += "line ";
        long_body += std::to_string(i + 1);
        long_body += " caf\xC3\xA9\r\n";
    }
    const NoteRecord long_note = make_editor_note(2u, std::move(long_body), LineEnding::Crlf, 8u);
    editor.set_dpi_scale(1.25f);
    editor.set_bounds(RECT{0, 0, 420, 300});
    REQUIRE(editor.load_note(long_note));
    editor.refresh_formatting_rect();
    {
        RECT client{};
        RECT fmt{};
        REQUIRE(verify_formatting_rect(_ctx, editor.hwnd(), 1.25f, &client, &fmt));
        verify_rect_exact(_ctx, fmt, RECT{client.left + 20, client.top + 15,
                                          client.right - 20, client.bottom - 15});
    }
    CHECK_EQ(edit_calls, std::size_t{0});
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{8});
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Crlf);

    editor.destroy();
}

TEST(SlicePolishA_NoteEditorMargins, BUG003_NarrowBoundsVScrollToggleNeverInvertsEmGetRect) {
    FontLoader font_loader{};
    const Theme& theme = default_win98_theme();
    NoteEditorHost editor{};
    ScopedCommandHost host(L"PolishA_Bug003", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &font_loader, &theme, 1.0f));

    const NoteRecord mixed_note = make_editor_note(
        1u, "header\r\ncaf\xC3\xA9\n\xF0\x9F\x93\x8C tail", LineEnding::Mixed, 7u);
    REQUIRE(editor.load_note(mixed_note));

    const std::array<RECT, 6> narrow_bounds = {{
        RECT{0, 0, 1, 1},
        RECT{0, 0, 2, 2},
        RECT{0, 0, 18, 120},
        RECT{0, 0, 26, 120},
        RECT{0, 0, 32, 24},
        RECT{0, 0, 33, 25},
    }};
    for (const RECT& b : narrow_bounds) {
        editor.set_bounds(b);
        RECT client{};
        RECT fmt{};
        if (::GetClientRect(editor.hwnd(), &client) != FALSE &&
            client.right > client.left && client.bottom > client.top) {
            CHECK(verify_formatting_rect(_ctx, editor.hwnd(), editor.dpi_scale(), &client, &fmt));
        }
    }
    editor.destroy();
}

TEST(SlicePolishA_NoteEditorMargins, BUG004_ExtremeDpiScaleDoesNotCrashRichEdit) {
    FontLoader font_loader{};
    const Theme& theme = default_win98_theme();
    NoteEditorHost editor{};
    ScopedCommandHost host(L"PolishA_Bug004", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &font_loader, &theme, 1.0f));
    REQUIRE(editor.load_note(make_editor_note(1u, "hello\r\nworld", LineEnding::Crlf, 1u)));
    editor.set_bounds(RECT{0, 0, 420, 300});

    editor.set_dpi_scale(100.0f);
    CHECK(verify_formatting_rect(_ctx, editor.hwnd(), editor.dpi_scale()));

    editor.set_dpi_scale(std::numeric_limits<float>::max());
    CHECK(verify_formatting_rect(_ctx, editor.hwnd(), editor.dpi_scale()));
    editor.destroy();
}

TEST(SlicePolishA_NoteEditorMargins, SeededDpiAndBoundsSoak_ZeroDriftZeroGdiLeak) {
    FontLoader font_loader{};
    const Theme& theme = default_win98_theme();
    NoteEditorHost editor{};
    ScopedCommandHost host(L"PolishA_Soak", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &font_loader, &theme, 1.0f));

    std::size_t edit_calls = 0;
    editor.set_edit_callback([&edit_calls](NoteId, std::string) -> std::uint64_t {
        ++edit_calls;
        return 0;
    });

    const NoteRecord mixed_note = make_editor_note(
        11u, "header\r\ncaf\xC3\xA9\n\xF0\x9F\x93\x8C tail", LineEnding::Mixed, 42u);
    REQUIRE(editor.load_note(mixed_note));
    const std::string initial_cr = editor.read_cr_text_utf8();

    const std::array<float, 7> dpi_scales = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.5f, 3.0f};

    // One short warmup cycle before baselining process GDI objects.
    for (float s : dpi_scales) {
        editor.set_dpi_scale(s);
        editor.set_bounds(RECT{0, 0, 320, 200});
        editor.refresh_formatting_rect();
    }
    editor.set_dpi_scale(1.0f);
    editor.set_bounds(RECT{0, 0, 420, 300});
    const DWORD baseline_gdi = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    REQUIRE(baseline_gdi > 0u);

    std::mt19937 rng{0x019E57A1u};
    // Keep width >= 160 so WS_VSCROLL-induced narrow inversion (isolated in BUG003) does not mask
    // normal DPI/bounds drift and GDI handle leak checks across 600 steps.
    std::uniform_int_distribution<int> width_dist(160, 640);
    std::uniform_int_distribution<int> height_dist(120, 480);
    std::uniform_int_distribution<std::size_t> scale_dist(0u, dpi_scales.size() - 1u);
    std::uniform_int_distribution<int> op_dist(0, 2);

    for (int step = 0; step < 600; ++step) {
        const int op = op_dist(rng);
        if (op == 0) {
            const int w = width_dist(rng);
            const int h = height_dist(rng);
            editor.set_bounds(RECT{0, 0, w, h});
        } else if (op == 1) {
            editor.set_dpi_scale(dpi_scales[scale_dist(rng)]);
        } else {
            editor.refresh_formatting_rect();
        }

        RECT client{};
        if (::GetClientRect(editor.hwnd(), &client) != FALSE &&
            client.right > client.left && client.bottom > client.top) {
            (void)verify_formatting_rect(_ctx, editor.hwnd(), editor.dpi_scale());
        }
    }

    editor.set_dpi_scale(1.0f);
    editor.set_bounds(RECT{0, 0, 420, 300});
    {
        RECT client{};
        RECT fmt{};
        REQUIRE(verify_formatting_rect(_ctx, editor.hwnd(), 1.0f, &client, &fmt));
        verify_rect_exact(_ctx, fmt, RECT{16, 12, client.right - 16, client.bottom - 12});
    }

    const DWORD after_gdi = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    CHECK_EQ(after_gdi, baseline_gdi);
    CHECK_EQ(edit_calls, std::size_t{0});
    CHECK_EQ(editor.read_cr_text_utf8(), initial_cr);
    CHECK_EQ(editor.loaded_revision(), std::uint64_t{42});
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Mixed);

    editor.destroy();
}

TEST(SlicePolishA_MainAndPopOut, DeferredResizeChaptersToggleAndShortcuts_SyncEmGetRectWithoutDirtying) {
    ScopedTempDir temp(L"PolishA_MainPopOut");
    REQUIRE(temp.valid());
    const std::wstring appdata_dir = temp.create_subdir(L"appdata");
    REQUIRE(!appdata_dir.empty());
    const std::wstring md_path = temp.path() + L"\\sample.md";
    REQUIRE(write_raw_file_win32(md_path, "# Title\r\nLine 1\r\nLine 2\r\n"));

    AppCoordinator coord(make_sandboxed_services(appdata_dir));
    REQUIRE(coord.init_graphics());

    const OpenFileOutcome opened = coord.open_file_from_wide_path(md_path);
    REQUIRE(opened.status == OpenFileStatus::Ok);
    const NoteId opened_id = opened.note_id;
    const NoteRecord* initial_rec = coord.store().find(opened_id);
    REQUIRE(initial_rec != nullptr);
    const std::uint64_t initial_rev = initial_rec->content_revision;
    CHECK_EQ(initial_rec->sync.dirty, false);

    MainWindow main_win(coord);
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    REQUIRE(main_win.hwnd() != nullptr);
    CHECK_EQ(::IsWindowVisible(main_win.hwnd()), FALSE);

    main_win.select_note(opened_id);
    CHECK_EQ(main_win.note_pane().is_edit_mode(), false);

    // Edit Mode on MainWindow.
    CHECK(main_win.handle_shortcut('E', true, false));
    CHECK(main_win.note_pane().is_edit_mode());
    CHECK(verify_formatting_rect(_ctx,
                                 main_win.note_pane().editor_host().hwnd(),
                                 main_win.note_pane().editor_host().dpi_scale()));
    verify_opened_note_clean(_ctx, coord, opened_id, initial_rev);
    CHECK_EQ(::IsWindowVisible(main_win.hwnd()), FALSE);

    // Resize MainWindow to 480x320 and toggle Chapters via Ctrl+\.
    CHECK(::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, 480, 320,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    CHECK(verify_formatting_rect(_ctx,
                                 main_win.note_pane().editor_host().hwnd(),
                                 main_win.note_pane().editor_host().dpi_scale()));
    CHECK(main_win.handle_shortcut(VK_OEM_5, true, false));
    CHECK(verify_formatting_rect(_ctx,
                                 main_win.note_pane().editor_host().hwnd(),
                                 main_win.note_pane().editor_host().dpi_scale()));
    verify_opened_note_clean(_ctx, coord, opened_id, initial_rev);
    CHECK_EQ(::IsWindowVisible(main_win.hwnd()), FALSE);

    // Edit -> View, resize to 960x640, View -> Edit.
    CHECK(main_win.handle_shortcut('E', true, false));
    CHECK_EQ(main_win.note_pane().is_edit_mode(), false);
    CHECK(::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, 960, 640,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    CHECK(main_win.handle_shortcut('E', true, false));
    CHECK(main_win.note_pane().is_edit_mode());
    CHECK(verify_formatting_rect(_ctx,
                                 main_win.note_pane().editor_host().hwnd(),
                                 main_win.note_pane().editor_host().dpi_scale()));
    verify_opened_note_clean(_ctx, coord, opened_id, initial_rev);
    CHECK_EQ(::IsWindowVisible(main_win.hwnd()), FALSE);

    // Ctrl+N creates a new blank note in Edit Mode with matching padding.
    CHECK(main_win.handle_shortcut('N', true, false));
    CHECK(main_win.note_pane().note_id() != opened_id);
    CHECK(main_win.note_pane().is_edit_mode());
    CHECK(verify_formatting_rect(_ctx,
                                 main_win.note_pane().editor_host().hwnd(),
                                 main_win.note_pane().editor_host().dpi_scale()));
    verify_opened_note_clean(_ctx, coord, opened_id, initial_rev);
    CHECK_EQ(::IsWindowVisible(main_win.hwnd()), FALSE);

    // Hidden PopOutWindow on opened_id at 300x220 -> Edit Mode -> 520x420 -> 300x220.
    PopOutWindowState pop_state{};
    pop_state.note_id = opened_id;
    pop_state.bounds = WindowBounds{120, 120, 300, 220};
    PopOutWindow* pop = coord.open_or_focus_popout(opened_id, &pop_state, false);
    REQUIRE(pop != nullptr);
    REQUIRE(pop->hwnd() != nullptr);
    CHECK_EQ(::IsWindowVisible(pop->hwnd()), FALSE);

    CHECK(pop->handle_shortcut('E', true, false));
    CHECK(pop->note_pane().is_edit_mode());
    CHECK(verify_formatting_rect(_ctx,
                                 pop->note_pane().editor_host().hwnd(),
                                 pop->note_pane().editor_host().dpi_scale()));

    CHECK(::SetWindowPos(pop->hwnd(), nullptr, 0, 0, 520, 420,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    CHECK(verify_formatting_rect(_ctx,
                                 pop->note_pane().editor_host().hwnd(),
                                 pop->note_pane().editor_host().dpi_scale()));

    CHECK(::SetWindowPos(pop->hwnd(), nullptr, 0, 0, 300, 220,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
    CHECK(verify_formatting_rect(_ctx,
                                 pop->note_pane().editor_host().hwnd(),
                                 pop->note_pane().editor_host().dpi_scale()));

    verify_opened_note_clean(_ctx, coord, opened_id, initial_rev);
    CHECK_EQ(::IsWindowVisible(main_win.hwnd()), FALSE);
    CHECK_EQ(::IsWindowVisible(pop->hwnd()), FALSE);

    coord.close_all_popouts();
    main_win.destroy();
}

TEST(SlicePolishA_NoteEditorMargins,
     FontThemeAndSyncScrollbarTransitionsKeepMarginsAlignedWithoutDirtying) {
    FontLoader font_loader{};
    const Theme& base_theme = default_win98_theme();
    NoteEditorHost editor{};
    ScopedCommandHost host(L"PolishA_FontSyncVScroll", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &font_loader, &base_theme, 1.0f));

    std::size_t edit_calls = 0;
    editor.set_edit_callback([&edit_calls](NoteId, std::string) -> std::uint64_t {
        ++edit_calls;
        return 0;
    });

    std::string body_40;
    body_40.reserve(40u * 32u);
    for (int i = 0; i < 40; ++i) {
        body_40 += "row ";
        body_40 += std::to_string(i + 1);
        body_40 += " caf\xC3\xA9 \xF0\x9F\x93\x8C\r\n";
    }
    const NoteRecord long_rec = make_editor_note(50u, body_40, LineEnding::Crlf, 1u);
    const NoteRecord short_rec = make_editor_note(50u, "short line", LineEnding::Crlf, 2u);
    const NoteRecord long_rec_v3 = make_editor_note(50u, body_40 + "extra\r\n", LineEnding::Crlf, 3u);

    REQUIRE(editor.load_note(long_rec));

    // 1. Sweep narrow widths (1..60px) across 1.0f and 1.5f DPI with 40-line UTF-8 note.
    for (float scale : {1.0f, 1.5f}) {
        editor.set_dpi_scale(scale);
        for (int w = 1; w <= 60; w += 5) {
            editor.set_bounds(RECT{0, 0, w, 90});
            RECT client{};
            if (::GetClientRect(editor.hwnd(), &client) != FALSE &&
                client.right > client.left && client.bottom > client.top) {
                CHECK(verify_formatting_rect(_ctx, editor.hwnd(), editor.dpi_scale()));
            }
        }
    }

    // 2. Toggle monospace, theme font size, sync_from_store, and load_note across a narrow
    //    WS_VSCROLL boundary — EM_GETRECT must stay aligned to the final GetClientRect.
    editor.set_dpi_scale(1.0f);
    editor.set_bounds(RECT{0, 0, 120, 90});
    CHECK(verify_formatting_rect(_ctx, editor.hwnd(), 1.0f));

    editor.set_monospace(true);
    CHECK(verify_formatting_rect(_ctx, editor.hwnd(), 1.0f));

    Theme big_theme = base_theme;
    big_theme.typography.base_body_dip = 24.0f;
    big_theme.typography.code_dip = 24.0f;
    editor.set_theme(&big_theme);
    CHECK(verify_formatting_rect(_ctx, editor.hwnd(), 1.0f));

    editor.set_monospace(false);
    CHECK(verify_formatting_rect(_ctx, editor.hwnd(), 1.0f));

    editor.set_theme(&base_theme);
    CHECK(verify_formatting_rect(_ctx, editor.hwnd(), 1.0f));

    // Sync short (hides WS_VSCROLL) -> sync long (spawns WS_VSCROLL) -> load short.
    REQUIRE(editor.sync_from_store(short_rec));
    CHECK(verify_formatting_rect(_ctx, editor.hwnd(), 1.0f));

    REQUIRE(editor.sync_from_store(long_rec_v3));
    CHECK(verify_formatting_rect(_ctx, editor.hwnd(), 1.0f));

    const NoteRecord short_other = make_editor_note(51u, "tiny", LineEnding::Lf, 1u);
    REQUIRE(editor.load_note(short_other));
    CHECK(verify_formatting_rect(_ctx, editor.hwnd(), 1.0f));

    CHECK_EQ(edit_calls, std::size_t{0});
    editor.destroy();
}
