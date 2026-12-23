#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SearchEngine.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MainWindow.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/NotePaneView.hpp"
#include "ui/Theme.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <random>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

// RAII top-down 32bpp BGRA caller DIB + memory DC for deterministic offscreen MainWindow paints.
class ScopedCallerDib {
public:
    ScopedCallerDib(int width, int height) noexcept : width_(width), height_(height) {
        if (width <= 0 || height <= 0) {
            return;
        }
        HDC screen_dc = ::GetDC(nullptr);
        dc_.reset(::CreateCompatibleDC(screen_dc));

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width;
        bmi.bmiHeader.biHeight = -height;  // Top-down 32bpp BGRA
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* raw_bits = nullptr;
        if (dc_) {
            dib_.reset(::CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &raw_bits, nullptr, 0));
        }
        if (screen_dc != nullptr) {
            ::ReleaseDC(nullptr, screen_dc);
        }

        if (dc_ && dib_ && raw_bits != nullptr) {
            HGDIOBJ prev = ::SelectObject(dc_.get(), dib_.get());
            if (prev != nullptr && prev != HGDI_ERROR) {
                old_bmp_ = prev;
                bits_ = static_cast<std::uint8_t*>(raw_bits);
            } else {
                dib_.reset();
            }
        } else {
            dib_.reset();
        }
    }

    ~ScopedCallerDib() noexcept {
        if (dc_ && old_bmp_ != nullptr) {
            ::SelectObject(dc_.get(), old_bmp_);
            old_bmp_ = nullptr;
        }
        dib_.reset();
        dc_.reset();
    }

    ScopedCallerDib(const ScopedCallerDib&) = delete;
    ScopedCallerDib& operator=(const ScopedCallerDib&) = delete;
    ScopedCallerDib(ScopedCallerDib&&) = delete;
    ScopedCallerDib& operator=(ScopedCallerDib&&) = delete;

    bool valid() const noexcept { return dc_ && dib_ && bits_ != nullptr; }
    HDC dc() const noexcept { return dc_.get(); }
    std::uint8_t* bits() const noexcept { return bits_; }
    std::size_t byte_size() const noexcept {
        return static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4u;
    }

    void clear() noexcept {
        if (bits_ != nullptr) {
            std::memset(bits_, 0, byte_size());
        }
    }

private:
    int width_ = 0;
    int height_ = 0;
    pin_notes::platform::UniqueMemoryDc dc_{};
    pin_notes::platform::UniqueGdiObject<HBITMAP> dib_{};
    HGDIOBJ old_bmp_ = nullptr;
    std::uint8_t* bits_ = nullptr;
};

pin_notes::ui::CoordinatorServices make_sandboxed_services(const std::wstring& appdata_dir) {
    pin_notes::ui::CoordinatorServices svc{};
    svc.session_io = pin_notes::platform::make_session_io(appdata_dir);
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    svc.get_exe_path = []() { return std::wstring{}; };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    svc.now_ms = []() -> std::uint64_t { return 1000u; };
    return svc;
}

bool paint_and_check_nonzero(pin_notes::ui::MainWindow& win,
                             HDC mem_dc,
                             std::uint8_t* bits,
                             int dib_w,
                             int dib_h,
                             int w,
                             int h) {
    if (mem_dc == nullptr || bits == nullptr || dib_w <= 0 || dib_h <= 0 || w <= 0 || h <= 0) {
        return false;
    }
    std::memset(bits, 0,
                static_cast<std::size_t>(dib_w) * static_cast<std::size_t>(dib_h) * 4u);
    win.paint_to_dc(mem_dc);

    const int check_w = std::min(w, dib_w);
    const int check_h = std::min(h, dib_h);
    const int title_limit_y = std::min(check_h, 24);
    const int mid_x0 = check_w / 3;
    const int mid_x1 = (check_w * 3) / 4;
    const int mid_y0 = std::min(check_h, 48);
    const int mid_y1 = std::max(mid_y0, check_h - 16);

    bool title_nonzero = false;
    bool content_nonzero = false;
    bool middle_nonzero = false;

    auto is_rgb_nonzero = [&](int x, int y) noexcept -> bool {
        const std::size_t offset =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(dib_w) +
             static_cast<std::size_t>(x)) *
            4u;
        return (bits[offset] | bits[offset + 1u] | bits[offset + 2u]) != 0u;
    };

    for (int y = 0; y < title_limit_y; y += 16) {
        for (int x = 0; x < check_w; x += 16) {
            if (is_rgb_nonzero(x, y)) {
                title_nonzero = true;
            }
        }
    }

    for (int y = 24; y < check_h; y += 16) {
        for (int x = 0; x < check_w; x += 16) {
            if (is_rgb_nonzero(x, y)) {
                content_nonzero = true;
                if (x >= mid_x0 && x < mid_x1 && y >= mid_y0 && y < mid_y1) {
                    middle_nonzero = true;
                }
            }
        }
    }

    return title_nonzero && content_nonzero && middle_nonzero;
}

std::string format_three_digit(int value) {
    std::string s = std::to_string(value);
    if (s.size() < 3u) {
        s.insert(0u, 3u - s.size(), '0');
    }
    return s;
}

std::wstring ascii_upper_wide(std::wstring s) {
    for (wchar_t& ch : s) {
        if (ch >= L'a' && ch <= L'z') {
            ch = static_cast<wchar_t>(ch - (L'a' - L'A'));
        }
    }
    return s;
}

}  // namespace

[[maybe_unused]] static void repro_BUG008_NotePaneView_ChaptersScrollAtFractionalDpi_ReachesLastOf200Headings(
    pin_notes::test::TestContext& _ctx) {
    // Arrange: build 200 cycling-level headings plus 20 trailing filler paragraphs so heading 199
    // sits strictly above max_view_scroll_dip() and is distinct from headings 196..198.
    pin_notes::test_platform::ScopedHiddenWindow hidden(L"S34_ChapDpi");
    REQUIRE(hidden.valid());

    auto dwrite = pin_notes::test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    pin_notes::ui::FontLoader font_loader;
    (void)font_loader.load_default(dwrite.get());

    pin_notes::ui::NotePaneView pane;
    REQUIRE(pane.create(hidden.hwnd(), dwrite.get(), &font_loader,
                        &pin_notes::ui::default_win98_theme(), 1.0f));

    std::string body;
    body.reserve(16384u);
    for (int i = 0; i < 200; ++i) {
        const int level = (i % 6) + 1;
        body.append(static_cast<std::size_t>(level), '#');
        body += " H";
        body += std::to_string(i);
        body += "\r\n\r\nShort body line.\r\n\r\n";
    }
    for (int j = 0; j < 20; ++j) {
        body += "Trailing filler paragraph ";
        body += std::to_string(j);
        body += " to keep heading 199 strictly above max scroll.\r\n\r\n";
    }

    pin_notes::core::NoteStore store;
    const pin_notes::core::NoteId note_id = store.create_temporary_note();
    REQUIRE(note_id != pin_notes::core::kInvalidNoteId);
    REQUIRE(store.update_body(note_id, body));

    pane.bind_note(store, note_id);
    REQUIRE(!pane.is_edit_mode());

    constexpr std::array<float, 5> kDpiScales = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f};
    const pin_notes::core::RectDip middle_panel_dip{0.0f, 0.0f, 500.0f, 300.0f};
    const pin_notes::core::RectDip chapters_panel_dip{500.0f, 0.0f, 220.0f, 300.0f};

    // Act & Assert: scrolling Chapters to the bottom and clicking the last visible row must
    // jump to heading 199 at every DPI scale without fractional-DPI row-height drift.
    for (float scale : kDpiScales) {
        (void)pane.update_layout(store, middle_panel_dip, chapters_panel_dip, true, scale);
        CHECK_EQ(pane.parsed_document().headings.size(), std::size_t{200});

        const RECT chapters_panel_px = pin_notes::ui::to_win_rect(chapters_panel_dip, scale);
        CHECK(pane.handle_mouse_wheel(store, static_cast<int>(chapters_panel_px.left) + 10,
                                      static_cast<int>(chapters_panel_px.top) + 40, -120000));
        const float scroll_after_first = pane.chapters_scroll_y_dip();
        CHECK(pane.handle_mouse_wheel(store, static_cast<int>(chapters_panel_px.left) + 10,
                                      static_cast<int>(chapters_panel_px.top) + 40, -120000));
        const float scroll_after_second = pane.chapters_scroll_y_dip();
        CHECK(std::isfinite(scroll_after_second) && scroll_after_second > 0.0f);
        CHECK(std::fabs(scroll_after_second - scroll_after_first) < 0.001f);

        pane.scroll_view_by(-1e6f);
        CHECK(std::fabs(pane.view_scroll_y_dip()) < 0.001f);

        const LONG c_bottom = chapters_panel_px.bottom - 2;
        const int row_h = std::max(16, pin_notes::ui::dip_to_px(22.0f, scale));
        const int click_x =
            static_cast<int>((chapters_panel_px.left + chapters_panel_px.right) / 2);
        const int click_y = static_cast<int>(c_bottom) - row_h / 2;

        CHECK(pane.handle_lbutton_down(store, click_x, click_y));
        (void)pane.handle_lbutton_up(store, click_x, click_y);

        const auto expected_y = pin_notes::ui::heading_scroll_y(pane.view_layout(), 199u);
        REQUIRE(expected_y.has_value());
        CHECK(std::fabs(pane.view_scroll_y_dip() - *expected_y) < 0.5f);
    }

    pane.destroy();
}

TEST(Slice34_Scale, NotePaneView_ChaptersScrollAtFractionalDpi_ReachesLastOf200Headings) {
    repro_BUG008_NotePaneView_ChaptersScrollAtFractionalDpi_ReachesLastOf200Headings(_ctx);
}

TEST(Slice34_Scale, MainWindow_BackBuffer128AlignmentAnd256ShrinkHysteresis_ZeroGdiLeak) {
    // Arrange: sandboxed coordinator with one Markdown note, hidden MainWindow, and one reusable
    // caller DIB allocated before recording the GDI handle baseline.
    pin_notes::test_platform::ScopedTempDir temp_root(L"S34_BackBuf");
    REQUIRE(temp_root.valid());
    const std::wstring appdata_dir = temp_root.create_subdir(L"appdata");
    REQUIRE(!appdata_dir.empty());

    pin_notes::ui::AppCoordinator coord(make_sandboxed_services(appdata_dir));
    REQUIRE(coord.init_graphics());

    const pin_notes::core::NoteId note_id = coord.create_temporary_note();
    REQUIRE(note_id != pin_notes::core::kInvalidNoteId);
    const std::string md_body =
        "# Title Heading\r\n\r\n"
        "## Tasks\r\n\r\n"
        "- [ ] Unchecked item\r\n"
        "- [x] Checked item\r\n\r\n"
        "Reference: [Pin Notes](https://example.com)\r\n";
    REQUIRE(coord.edit_note_body(note_id, md_body) > 0u);

    pin_notes::ui::MainWindow win(coord);
    REQUIRE(win.create(nullptr, 0, false));
    REQUIRE(win.hwnd() != nullptr);

    constexpr int kDibW = 1024;
    constexpr int kDibH = 640;
    ScopedCallerDib dib(kDibW, kDibH);
    REQUIRE(dib.valid());

    // Warm up at full size (including first-time RICHEDIT50W Show/Focus & Chapters toggle so
    // one-time OS control GDI caches are already initialized before sampling baseline).
    ::SetWindowPos(win.hwnd(), nullptr, 0, 0, kDibW, kDibH,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(paint_and_check_nonzero(win, dib.dc(), dib.bits(), kDibW, kDibH, kDibW, kDibH));
    CHECK(win.handle_shortcut('E', true, false));
    CHECK(win.handle_shortcut('E', true, false));
    CHECK(win.handle_shortcut(VK_OEM_5, true, false));
    CHECK(win.handle_shortcut(VK_OEM_5, true, false));
    CHECK(paint_and_check_nonzero(win, dib.dc(), dib.bits(), kDibW, kDibH, kDibW, kDibH));
    const DWORD gdi_warmup = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);

    struct SizePair {
        int w;
        int h;
    };
    constexpr std::array<SizePair, 15> kSeamSizes = {{
        {480, 320},  {511, 383},  {512, 384},  {513, 385},  {639, 384},
        {640, 384},  {641, 384},  {767, 384},  {768, 384},  {769, 384},
        {1023, 640}, {1024, 640}, {768, 384},  {767, 383},  {480, 320},
    }};

    // Act: 2 cycles over 15 alignment/hysteresis seam sizes (30 frames total).
    for (int cycle = 0; cycle < 2; ++cycle) {
        for (const SizePair& sz : kSeamSizes) {
            ::SetWindowPos(win.hwnd(), nullptr, 0, 0, sz.w, sz.h,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            CHECK(paint_and_check_nonzero(win, dib.dc(), dib.bits(), kDibW, kDibH, sz.w, sz.h));
            ::SendMessageW(win.hwnd(), WM_EXITSIZEMOVE, 0, 0);

            if (sz.w == 640 && sz.h == 384) {
                CHECK(win.handle_shortcut('E', true, false));
                CHECK(win.handle_shortcut('E', true, false));
                CHECK(win.handle_shortcut(VK_OEM_5, true, false));
                CHECK(win.handle_shortcut(VK_OEM_5, true, false));
            }
        }
    }

    // Assert: deterministic clean render at (1024, 640) and zero leaked GDI handles.
    ::SetWindowPos(win.hwnd(), nullptr, 0, 0, kDibW, kDibH,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(paint_and_check_nonzero(win, dib.dc(), dib.bits(), kDibW, kDibH, kDibW, kDibH));
    std::vector<std::uint8_t> frame_a(dib.bits(), dib.bits() + dib.byte_size());

    CHECK(paint_and_check_nonzero(win, dib.dc(), dib.bits(), kDibW, kDibH, kDibW, kDibH));
    std::vector<std::uint8_t> frame_b(dib.bits(), dib.bits() + dib.byte_size());
    CHECK(frame_a == frame_b);

    const DWORD gdi_after = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    CHECK(gdi_after <= gdi_warmup);

    win.destroy();
}

TEST(Slice34_Scale, AppCoordinator_Hydrate200EntriesAndMainWindowListChurn_IsBitDeterministic) {
    // Arrange: create 8 valid .md/.txt files and 4 invalid-UTF-8 files on disk once.
    pin_notes::test_platform::ScopedTempDir temp_root(L"S34_Hydrate");
    REQUIRE(temp_root.valid());
    const std::wstring appdata_dir = temp_root.create_subdir(L"appdata");
    const std::wstring docs_dir = temp_root.create_subdir(L"docs");
    REQUIRE(!appdata_dir.empty());
    REQUIRE(!docs_dir.empty());
    const std::wstring docs_sub_dir = docs_dir + L"\\sub";
    REQUIRE(::CreateDirectoryW(docs_sub_dir.c_str(), nullptr) != FALSE);

    std::mt19937 rng(1337u);

    std::array<std::wstring, 8> valid_wide{};
    std::array<std::string, 8> valid_u8{};
    for (int i = 0; i < 8; ++i) {
        const std::wstring ext = (i < 4) ? L".md" : L".txt";
        const std::wstring path = docs_dir + L"\\valid_" + std::to_wstring(i) + ext;
        const std::string body =
            "# Valid " + std::to_string(i) + "\r\n\r\nDisk keyword valid alpha " +
            format_three_digit(i) + ".\r\n";
        REQUIRE(pin_notes::test_platform::write_file_bytes(path, body));
        const auto conv = pin_notes::platform::wide_to_utf8(path);
        REQUIRE(conv.has_value());
        valid_wide[static_cast<std::size_t>(i)] = path;
        valid_u8[static_cast<std::size_t>(i)] = *conv;
    }

    std::array<std::string, 4> corrupt_u8{};
    constexpr std::string_view kInvalidUtf8("\xFF\xFE\x80", 3u);
    for (int i = 0; i < 4; ++i) {
        const std::wstring path = docs_dir + L"\\corrupt_" + std::to_wstring(i) + L".md";
        REQUIRE(pin_notes::test_platform::write_file_bytes(path, kInvalidUtf8));
        const auto conv = pin_notes::platform::wide_to_utf8(path);
        REQUIRE(conv.has_value());
        corrupt_u8[static_cast<std::size_t>(i)] = *conv;
    }

    pin_notes::core::SessionSnapshot snap{};
    snap.format_version = 1u;
    snap.next_note_id = 500u;
    snap.active_note_id = 10u;
    snap.main_window.bounds = pin_notes::core::WindowBounds{100, 100, 960, 640};

    // 128 Temporary Notes (id = 1..128) with deterministic keywords.
    constexpr std::array<const char*, 5> kKeywords = {
        "alpha", "beta", "gamma", "delta", "valid",
    };
    snap.temp_notes.reserve(128u);
    for (int i = 1; i <= 128; ++i) {
        const std::string num = format_three_digit(i);
        const std::size_t kw_idx = static_cast<std::size_t>(rng() % kKeywords.size());
        pin_notes::core::NoteRecord rec{};
        rec.id = static_cast<pin_notes::core::NoteId>(i);
        rec.kind = pin_notes::core::NoteKind::Temporary;
        rec.title = "Note_" + num + ".md";
        rec.body = "# Note " + num + "\r\n\r\nDeterministic keyword " + kKeywords[kw_idx] +
                   " entry " + num + ".\r\n";
        rec.has_utf8_bom = (i % 7 == 0);
        rec.line_ending = (i % 2 == 0) ? pin_notes::core::LineEnding::Crlf
                                       : pin_notes::core::LineEnding::Lf;
        snap.temp_notes.push_back(std::move(rec));
    }

    // 64 Opened Notes: 8 valid + 20 aliases (upper, forward-slash, ..) + 8 colliding IDs +
    // 4 corrupt UTF-8 + 24 missing paths.
    snap.opened_notes.reserve(64u);
    for (int i = 0; i < 8; ++i) {
        snap.opened_notes.push_back(pin_notes::core::OpenedNoteEntry{
            static_cast<pin_notes::core::NoteId>(200 + i),
            valid_u8[static_cast<std::size_t>(i)],
        });
    }
    for (int k = 0; k < 20; ++k) {
        const int idx = k % 8;
        std::wstring alias_w;
        if (k % 3 == 0) {
            alias_w = ascii_upper_wide(valid_wide[static_cast<std::size_t>(idx)]);
        } else if (k % 3 == 1) {
            alias_w = valid_wide[static_cast<std::size_t>(idx)];
            std::replace(alias_w.begin(), alias_w.end(), L'\\', L'/');
        } else {
            const std::wstring ext = (idx < 4) ? L".md" : L".txt";
            alias_w = docs_sub_dir + L"\\..\\valid_" + std::to_wstring(idx) + ext;
        }
        const auto alias_u8 = pin_notes::platform::wide_to_utf8(alias_w);
        REQUIRE(alias_u8.has_value());
        snap.opened_notes.push_back(pin_notes::core::OpenedNoteEntry{
            static_cast<pin_notes::core::NoteId>(208 + k),
            *alias_u8,
        });
    }
    for (int i = 0; i < 8; ++i) {
        snap.opened_notes.push_back(pin_notes::core::OpenedNoteEntry{
            static_cast<pin_notes::core::NoteId>(1 + i),
            valid_u8[static_cast<std::size_t>(i)],
        });
    }
    for (int i = 0; i < 4; ++i) {
        snap.opened_notes.push_back(pin_notes::core::OpenedNoteEntry{
            static_cast<pin_notes::core::NoteId>(228 + i),
            corrupt_u8[static_cast<std::size_t>(i)],
        });
    }
    for (int i = 0; i < 24; ++i) {
        const std::wstring path = docs_dir + L"\\missing_" + std::to_wstring(i) + L".md";
        const auto conv = pin_notes::platform::wide_to_utf8(path);
        REQUIRE(conv.has_value());
        snap.opened_notes.push_back(pin_notes::core::OpenedNoteEntry{
            static_cast<pin_notes::core::NoteId>(232 + i),
            *conv,
        });
    }
    REQUIRE(snap.opened_notes.size() == 64u);
    // Keep canonical valid entries (200..207) ahead of aliases so pop-outs targeting 200..207
    // deterministically survive canonical deduplication while shuffling the remaining 56 entries.
    std::shuffle(snap.opened_notes.begin() + 8, snap.opened_notes.end(), rng);

    // 64 Pop-Outs: 32 referencing surviving IDs, 32 referencing orphaned IDs (900..931).
    constexpr std::array<pin_notes::core::LayerMode, 3> kLayers = {
        pin_notes::core::LayerMode::Normal,
        pin_notes::core::LayerMode::AlwaysOnTop,
        pin_notes::core::LayerMode::DesktopPinned,
    };
    snap.popouts.reserve(64u);
    for (int i = 0; i < 32; ++i) {
        const pin_notes::core::NoteId target_id =
            (i < 24) ? static_cast<pin_notes::core::NoteId>(i + 1)
                     : static_cast<pin_notes::core::NoteId>(200 + (i - 24));
        snap.popouts.push_back(pin_notes::core::PopOutWindowState{
            target_id,
            kLayers[static_cast<std::size_t>(i % 3)],
            pin_notes::core::WindowBounds{120 + i, 120 + i, 520, 480},
            (i % 2) == 0,
        });
    }
    for (int i = 0; i < 32; ++i) {
        snap.popouts.push_back(pin_notes::core::PopOutWindowState{
            static_cast<pin_notes::core::NoteId>(900 + i),
            kLayers[static_cast<std::size_t>(i % 3)],
            pin_notes::core::WindowBounds{200 + i, 180 + i, 520, 480},
            (i % 2) != 0,
        });
    }
    REQUIRE(snap.popouts.size() == 64u);

    // Act 1: hydrate two independent AppCoordinator instances from the same snapshot.
    pin_notes::ui::AppCoordinator coord_a(make_sandboxed_services(appdata_dir));
    pin_notes::ui::AppCoordinator coord_b(make_sandboxed_services(appdata_dir));
    std::vector<std::string> warnings_a;
    std::vector<std::string> warnings_b;
    coord_a.hydrate_session_notes(snap, &warnings_a);
    coord_b.hydrate_session_notes(snap, &warnings_b);

    // Assert 1: bit-deterministic hydration and zero duplicate IDs or canonical keys.
    const auto& notes_a = coord_a.store().notes();
    const auto& notes_b = coord_b.store().notes();
    CHECK_EQ(notes_a.size(), notes_b.size());
    CHECK_EQ(notes_a.size(), std::size_t{160});
    CHECK_EQ(coord_a.store().next_note_id(), coord_b.store().next_note_id());
    CHECK_EQ(coord_a.store().next_note_id(), pin_notes::core::NoteId{500});
    CHECK_EQ(coord_a.active_note_id(), coord_b.active_note_id());
    CHECK_EQ(coord_a.active_note_id(), pin_notes::core::NoteId{10});
    CHECK_EQ(warnings_a.size(), warnings_b.size());
    CHECK_EQ(coord_a.pending_popout_states().size(), coord_b.pending_popout_states().size());
    CHECK_EQ(coord_a.pending_popout_states().size(), std::size_t{32});

    const std::size_t min_count = std::min(notes_a.size(), notes_b.size());
    for (std::size_t i = 0; i < min_count; ++i) {
        const auto& a = notes_a[i];
        const auto& b = notes_b[i];
        CHECK(a.id == b.id);
        CHECK(a.kind == b.kind);
        CHECK(a.title == b.title);
        CHECK(a.canonical_key == b.canonical_key);
        CHECK(a.has_utf8_bom == b.has_utf8_bom);
        CHECK(a.line_ending == b.line_ending);
        CHECK(a.sync == b.sync);
    }

    std::unordered_set<pin_notes::core::NoteId> seen_ids;
    std::unordered_set<std::string> seen_keys;
    for (const auto& rec : notes_a) {
        CHECK(seen_ids.insert(rec.id).second);
        if (!rec.canonical_key.empty()) {
            CHECK(seen_keys.insert(rec.canonical_key).second);
        }
    }

    // Act 2: MainWindow wheel bursts and 32 deterministic search query transitions.
    REQUIRE(coord_a.init_graphics());
    pin_notes::ui::MainWindow win(coord_a);
    REQUIRE(win.create(nullptr, 0, false));
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(win.search_edit_hwnd() != nullptr);

    constexpr int kDibW = 960;
    constexpr int kDibH = 640;
    ScopedCallerDib dib(kDibW, kDibH);
    REQUIRE(dib.valid());

    dib.clear();
    win.paint_to_dc(dib.dc());
    const DWORD gdi_warmup = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);

    POINT wheel_pt{40, 200};
    ::ClientToScreen(win.hwnd(), &wheel_pt);
    const LPARAM wheel_lparam = MAKELPARAM(static_cast<WORD>(static_cast<short>(wheel_pt.x)),
                                           static_cast<WORD>(static_cast<short>(wheel_pt.y)));
    constexpr std::array<int, 5> kWheelDeltas = {-12000, 120, -60, 60, 12000};
    for (int delta : kWheelDeltas) {
        const WPARAM wheel_wparam = MAKEWPARAM(0, static_cast<WORD>(static_cast<short>(delta)));
        ::SendMessageW(win.hwnd(), WM_MOUSEWHEEL, wheel_wparam, wheel_lparam);
    }

    constexpr std::array<const wchar_t*, 32> kQueries = {
        L"note",       L"07",        L"valid",    L"zzz_none",   L"missing",    L"alpha",
        L"beta",       L"",          L"NOTE",     L"note 07",    L"valid 1",    L"gamma",
        L"001",        L"128",       L"corrupt",  L"",           L"  note  ",   L"missing_0",
        L"valid_4",    L"delta",     L"alpha beta", L"zzz",      L"0",          L"",
        L"note_0",     L"txt",       L"md",       L"missing_23", L"valid_7",    L"gamma 0",
        L"note\t07",   L"",
    };

    for (std::size_t step = 0; step < kQueries.size(); ++step) {
        const wchar_t* q_w = kQueries[step];
        ::SetWindowTextW(win.search_edit_hwnd(), q_w);
        const auto q_u8 = pin_notes::platform::wide_to_utf8(q_w);
        REQUIRE(q_u8.has_value());
        CHECK(win.filtered_note_ids() ==
              pin_notes::core::search_notes(coord_a.store().notes(), *q_u8));

        if (step % 8u == 0u) {
            dib.clear();
            win.paint_to_dc(dib.dc());
        }
    }

    // Assert 2: clearing query restores all surviving notes and GDI handles do not leak.
    CHECK_EQ(win.filtered_note_ids().size(), coord_a.store().notes().size());
    const DWORD gdi_after = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    CHECK(gdi_after <= gdi_warmup);

    win.destroy();
}
