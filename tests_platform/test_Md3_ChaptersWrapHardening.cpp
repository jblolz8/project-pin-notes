#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MainWindow.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/NotePaneView.hpp"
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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pin_notes::core::NoteStore;
using pin_notes::core::RectDip;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::platform::make_session_io;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::create_d2d_factory;
using pin_notes::test_platform::create_dwrite_factory;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::ChapterRowLayout;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::FontLoader;
using pin_notes::ui::MainWindow;
using pin_notes::ui::NotePaneView;
using pin_notes::ui::OpenFileOutcome;
using pin_notes::ui::OpenFileStatus;
using pin_notes::ui::create_dc_render_target;
using pin_notes::ui::dip_to_px;
using pin_notes::ui::heading_scroll_y;
using pin_notes::ui::to_win_rect;

constexpr float kPaneHeaderHeightDip = 28.0f;
constexpr float kChapterHeaderHeightDip = 24.0f;

struct OffscreenDib {
    UniqueMemoryDc dc{};
    UniqueGdiObject<HBITMAP> bmp{};
    HGDIOBJ old_bmp = nullptr;
    int width = 0;
    int height = 0;

    OffscreenDib(int w, int h) noexcept : width(w), height(h) {
        if (w <= 0 || h <= 0) {
            return;
        }
        dc.reset(::CreateCompatibleDC(nullptr));
        if (!dc) {
            return;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;  // Top-down 32bpp BGRA DIB for ID2D1DCRenderTarget::BindDC
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        bmp.reset(::CreateDIBSection(dc.get(), &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
        if (!bmp || bits == nullptr) {
            bmp.reset();
            return;
        }
        HGDIOBJ prev = ::SelectObject(dc.get(), bmp.get());
        if (prev == nullptr || prev == HGDI_ERROR) {
            bmp.reset();
            return;
        }
        old_bmp = prev;
    }

    ~OffscreenDib() noexcept {
        if (dc && old_bmp != nullptr) {
            ::SelectObject(dc.get(), old_bmp);
            old_bmp = nullptr;
        }
    }

    OffscreenDib(const OffscreenDib&) = delete;
    OffscreenDib& operator=(const OffscreenDib&) = delete;
    OffscreenDib(OffscreenDib&&) = delete;
    OffscreenDib& operator=(OffscreenDib&&) = delete;

    bool valid() const noexcept { return static_cast<bool>(dc) && static_cast<bool>(bmp); }
};

struct ChapterRowSnapshot {
    int top_px = 0;
    int height_px = 0;
    int text_left_px = 0;
    int text_right_px = 0;
    int heading_level = 1;
    std::size_t heading_index = 0;
    std::wstring wide_label;
};

std::vector<ChapterRowSnapshot> snapshot_chapter_rows(const std::vector<ChapterRowLayout>& rows) {
    std::vector<ChapterRowSnapshot> out;
    out.reserve(rows.size());
    for (const ChapterRowLayout& row : rows) {
        out.push_back(ChapterRowSnapshot{
            row.top_px,
            row.height_px,
            row.text_left_px,
            row.text_right_px,
            row.heading_level,
            row.heading_index,
            row.wide_label,
        });
    }
    return out;
}

RECT compute_chapters_list_rect_px(const RectDip& chapters_panel_dip, float dpi_scale) noexcept {
    RECT rc = to_win_rect(chapters_panel_dip, dpi_scale);
    ::InflateRect(&rc, -2, -2);
    const int ch_h = dip_to_px(kChapterHeaderHeightDip, dpi_scale);
    const LONG hdr_bottom = std::min<LONG>(rc.bottom, rc.top + static_cast<LONG>(ch_h));
    return RECT{rc.left, hdr_bottom, rc.right, std::max<LONG>(hdr_bottom, rc.bottom)};
}

float compute_max_view_scroll_dip(const NotePaneView& pane,
                                  const RectDip& middle_panel_dip,
                                  float dpi_scale) noexcept {
    RECT inner = to_win_rect(middle_panel_dip, dpi_scale);
    ::InflateRect(&inner, -2, -2);
    if (inner.bottom < inner.top) {
        inner.bottom = inner.top;
    }
    const int header_h = dip_to_px(kPaneHeaderHeightDip, dpi_scale);
    const LONG header_bottom = std::min<LONG>(inner.bottom, inner.top + static_cast<LONG>(header_h));
    const int content_h_px = std::max<int>(0, static_cast<int>(inner.bottom - header_bottom));
    const float view_h_dip = static_cast<float>(content_h_px) / dpi_scale;
    return std::max(0.0f, pane.view_layout().content_height_dip - view_h_dip);
}

LPARAM pack_client_lparam(int x, int y) noexcept {
    const std::uint32_t ux = static_cast<std::uint32_t>(static_cast<std::uint16_t>(x));
    const std::uint32_t uy = static_cast<std::uint32_t>(static_cast<std::uint16_t>(y));
    return static_cast<LPARAM>(ux | (uy << 16));
}

float window_dpi_scale(HWND hwnd) noexcept {
    const UINT dpi = (hwnd != nullptr) ? ::GetDpiForWindow(hwnd) : 0u;
    return (dpi != 0u) ? (static_cast<float>(dpi) / 96.0f) : 1.0f;
}

std::uint32_t next_xorshift32(std::uint32_t& state) noexcept {
    std::uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

std::string build_filler_paragraph(int index) {
    return "Filler paragraph " + std::to_string(index) +
           " line one adds vertical document separation between headings.\r\n"
           "Filler paragraph " +
           std::to_string(index) +
           " line two keeps lower headings cleanly scrollable above max view scroll.\r\n\r\n";
}

std::string build_test1_markdown() {
    std::string md;
    for (int i = 0; i < 24; ++i) {
        const int mod = i % 4;
        if (mod == 0) {
            md += "# Short " + std::to_string(i) + "\r\n\r\n";
        } else if (mod == 1) {
            md += "## Wrapped Chapter Heading Number " + std::to_string(i) +
                  " With Extra Words For Multiple Wrapped Lines\r\n\r\n";
        } else if (mod == 2) {
            md += "#### Deeply Indented Wrapped Subheading Number " + std::to_string(i) +
                  " Spanning Several Rows\r\n\r\n";
        } else {
            md += "###### Sixth Level Indented Wrapped Heading Number " + std::to_string(i) +
                  " That Wraps Across Lines\r\n\r\n";
        }
        md += build_filler_paragraph(i * 2);
        md += build_filler_paragraph(i * 2 + 1);
    }
    for (int t = 0; t < 8; ++t) {
        md += build_filler_paragraph(100 + t);
    }
    return md;
}

std::string build_test3_markdown() {
    std::string md;
    for (int i = 1; i <= 12; ++i) {
        const std::string num = (i < 10) ? ("0" + std::to_string(i)) : std::to_string(i);
        // Plain text length ~38 chars: wraps to 2+ lines at 140 DIP, fits on 1 line at stale 280px.
        md += "## Chapter " + num + " Medium Length Wrapped Title\r\n\r\n";
        md += build_filler_paragraph(i * 2);
        md += build_filler_paragraph(i * 2 + 1);
    }
    for (int t = 0; t < 6; ++t) {
        md += build_filler_paragraph(200 + t);
    }
    return md;
}

std::string build_splitter_markdown() {
    std::string md;
    for (int i = 0; i < 20; ++i) {
        const int level = (i % 6) + 1;
        md.append(static_cast<std::size_t>(level), '#');
        md += " Section " + std::to_string(i + 1) +
              " Long Wrapped Chapter Label To Trigger Reflow On Splitter Drag\r\n\r\n";
        md += build_filler_paragraph(i);
    }
    for (int t = 0; t < 6; ++t) {
        md += build_filler_paragraph(300 + t);
    }
    return md;
}

std::string build_adversarial_markdown() {
    std::uint32_t rng = 0x5E11A3D3u;
    const std::string unbreakable_96(96u, 'Z');
    std::string md;
    for (int i = 0; i < 64; ++i) {
        const int level = (i % 6) + 1;
        md.append(static_cast<std::size_t>(level), '#');
        md.push_back(' ');

        if (i == 0) {
            // Empty H1 heading label.
        } else if (i == 1) {
            md += "A";
        } else if (i == 2) {
            md += "Foo\tBar";
        } else if (i == 3) {
            md += "100% %s %n &amp; <script>";
        } else if (i == 4) {
            md += "\xF0\x9F\x9A\x80 Emoji Rocket";
        } else if (i == 5) {
            md += unbreakable_96;
        } else {
            switch (i % 6) {
                case 0:
                    md += "H1_" + std::to_string(i) + "_tok_" + std::to_string(next_xorshift32(rng) % 10000u);
                    break;
                case 1:
                    md += "A";
                    break;
                case 2:
                    md += "Foo\tBar_" + std::to_string(next_xorshift32(rng) % 1000u);
                    break;
                case 3:
                    md += "100% %s %n &amp; <script> " + std::to_string(next_xorshift32(rng) % 999u);
                    break;
                case 4:
                    md += "\xF0\x9F\x9A\x80_" + std::to_string(i) + "_" +
                          std::to_string(next_xorshift32(rng) % 100u);
                    break;
                default:
                    md += unbreakable_96.substr(0u, 32u + (next_xorshift32(rng) % 65u));
                    break;
            }
        }
        md += "\r\n\r\nParagraph body for heading " + std::to_string(i) + ".\r\n\r\n";
    }
    for (int t = 0; t < 4; ++t) {
        md += build_filler_paragraph(400 + t);
    }
    return md;
}

CoordinatorServices make_sandboxed_services(const std::wstring& root_dir) {
    CoordinatorServices svc{};
    svc.session_io = make_session_io(root_dir);
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    svc.open_hyperlink = [](std::string_view) { return true; };
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    return svc;
}

}  // namespace

TEST(Md3_ChaptersWrapHardening, ScrolledHitTestPaddingEditModeExitAndViewerFontDecoupling) {
    // Arrange
    ScopedHiddenWindow win(L"Md3_ScrolledHitTest");
    REQUIRE(win.valid());
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(d2d && dwrite);
    FontLoader fonts{};
    (void)fonts.load_default(dwrite.get());
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(rt);
    OffscreenDib dib(700, 320);
    REQUIRE(dib.valid());
    NoteStore store{};
    NotePaneView pane{};
    REQUIRE(pane.create(win.hwnd(), dwrite.get(), &fonts));

    const auto note_id = store.create_temporary_note();
    REQUIRE(store.update_body(note_id, build_test1_markdown()));
    pane.bind_note(store, note_id);
    REQUIRE(!pane.is_edit_mode());

    const RectDip middle_rect{0.0f, 0.0f, 500.0f, 300.0f};
    const RectDip chapters_rect{503.0f, 0.0f, 140.0f, 300.0f};
    pane.update_layout(store, middle_rect, chapters_rect, true, 1.0f);
    const HRESULT hr_init = pane.paint(dib.dc.get(), rt.get(), store);
    REQUIRE(SUCCEEDED(hr_init));

    const RECT list_rc = compute_chapters_list_rect_px(chapters_rect, 1.0f);
    const int list_top_px = static_cast<int>(list_rc.top);
    const int list_bottom_px = static_cast<int>(list_rc.bottom);
    const int list_h_px = list_bottom_px - list_top_px;
    CHECK_EQ(list_top_px, 26);
    CHECK_EQ(list_bottom_px, 298);
    CHECK_EQ(list_h_px, 272);
    const int click_x = 503 + 30;

    const auto& rows = pane.chapter_row_layouts();
    REQUIRE(rows.size() == std::size_t{24});
    constexpr std::size_t kStraddleIdx = 5u;
    REQUIRE(rows[kStraddleIdx].height_px > dip_to_px(22.0f, 1.0f));

    // Act & Assert — top padding no-op when unscrolled
    CHECK_EQ(pane.chapters_scroll_y_dip(), 0.0f);
    const float view_y_before_top_pad = pane.view_scroll_y_dip();
    const bool hit_top_pad = pane.handle_lbutton_down(store, click_x, list_top_px + 1);
    CHECK(!hit_top_pad);
    CHECK_EQ(pane.view_scroll_y_dip(), view_y_before_top_pad);

    // Act & Assert — mid-scroll straddling hit-test on tall wrapped row k = 5
    const float straddle_scroll_dip =
        static_cast<float>(rows[kStraddleIdx].top_px + rows[kStraddleIdx].height_px / 2);
    pane.scroll_chapters_by(straddle_scroll_dip);
    const int straddle_scroll_px = dip_to_px(pane.chapters_scroll_y_dip(), 1.0f);
    CHECK(straddle_scroll_px > rows[kStraddleIdx].top_px);
    CHECK(straddle_scroll_px < rows[kStraddleIdx].top_px + rows[kStraddleIdx].height_px);

    const auto heading_k_opt = heading_scroll_y(pane.view_layout(), kStraddleIdx);
    REQUIRE(heading_k_opt.has_value());
    const float heading_k_y = *heading_k_opt;
    const float max_view_12 = compute_max_view_scroll_dip(pane, middle_rect, 1.0f);
    const float expected_k_y = std::min(heading_k_y, max_view_12);

    const bool hit_straddle = pane.handle_lbutton_down(store, click_x, list_top_px + 2);
    CHECK(hit_straddle);
    CHECK(std::fabs(pane.view_scroll_y_dip() - expected_k_y) <= 1.0f);

    // Act & Assert — max-scroll alignment, bottom padding no-op, and last row bottom-line hit
    pane.scroll_chapters_by(100000.0f);
    const int actual_max_scroll_px = dip_to_px(pane.chapters_scroll_y_dip(), 1.0f);
    const int expected_max_scroll_px = std::max(0, pane.chapters_total_height_px() - list_h_px);
    CHECK_EQ(actual_max_scroll_px, expected_max_scroll_px);

    const float view_y_before_bottom_pad = pane.view_scroll_y_dip();
    const bool hit_bottom_pad = pane.handle_lbutton_down(store, click_x, list_bottom_px - 1);
    CHECK(!hit_bottom_pad);
    CHECK_EQ(pane.view_scroll_y_dip(), view_y_before_bottom_pad);

    const ChapterRowLayout& last_row = rows.back();
    const std::size_t last_idx = last_row.heading_index;
    const int last_click_y =
        list_top_px + last_row.top_px + last_row.height_px - actual_max_scroll_px - 3;
    REQUIRE(last_click_y >= list_top_px && last_click_y < list_bottom_px);

    const auto last_y_12_opt = heading_scroll_y(pane.view_layout(), last_idx);
    REQUIRE(last_y_12_opt.has_value());
    const float last_y_12 = *last_y_12_opt;
    const float expected_last_y_12 = std::min(last_y_12, max_view_12);

    const bool hit_last = pane.handle_lbutton_down(store, click_x, last_click_y);
    CHECK(hit_last);
    CHECK(std::fabs(pane.view_scroll_y_dip() - expected_last_y_12) <= 1.0f);

    // Act & Assert — Edit Mode exit on chapter click
    pane.scroll_view_by(-100000.0f);
    CHECK_EQ(pane.view_scroll_y_dip(), 0.0f);
    pane.set_edit_mode(store, true);
    REQUIRE(pane.is_edit_mode());

    const bool hit_from_edit = pane.handle_lbutton_down(store, click_x, last_click_y);
    CHECK(hit_from_edit);
    CHECK(!pane.is_edit_mode());
    CHECK(std::fabs(pane.view_scroll_y_dip() - expected_last_y_12) <= 1.0f);

    // Act & Assert — viewer font-size decoupling (12 -> 20 DIP)
    const std::vector<ChapterRowSnapshot> rows_12_snap =
        snapshot_chapter_rows(pane.chapter_row_layouts());
    pane.scroll_view_by(-100000.0f);
    CHECK_EQ(pane.view_scroll_y_dip(), 0.0f);

    fonts.set_base_body_font_dip(20.0f);
    pane.refresh_typography();
    const HRESULT hr_20 = pane.paint(dib.dc.get(), rt.get(), store);
    CHECK(SUCCEEDED(hr_20));

    const auto& rows_20 = pane.chapter_row_layouts();
    REQUIRE(rows_20.size() == rows_12_snap.size());
    for (std::size_t i = 0; i < rows_12_snap.size(); ++i) {
        CHECK_EQ(rows_20[i].top_px, rows_12_snap[i].top_px);
        CHECK_EQ(rows_20[i].height_px, rows_12_snap[i].height_px);
        CHECK_EQ(rows_20[i].text_left_px, rows_12_snap[i].text_left_px);
        CHECK_EQ(rows_20[i].text_right_px, rows_12_snap[i].text_right_px);
    }

    const auto last_y_20_opt = heading_scroll_y(pane.view_layout(), last_idx);
    REQUIRE(last_y_20_opt.has_value());
    const float last_y_20 = *last_y_20_opt;
    CHECK(last_y_20 > last_y_12);

    const float max_view_20 = compute_max_view_scroll_dip(pane, middle_rect, 1.0f);
    const float expected_last_y_20 = std::min(last_y_20, max_view_20);

    const bool hit_last_20 = pane.handle_lbutton_down(store, click_x, last_click_y);
    CHECK(hit_last_20);
    CHECK(std::fabs(pane.view_scroll_y_dip() - expected_last_y_20) <= 1.0f);
}

TEST(Md3_ChaptersWrapHardening, CacheInvalidationBeforeDpiScalePreservesHeadings) {
    // Arrange
    ScopedHiddenWindow win(L"Md3_CacheInvalidationDpi");
    REQUIRE(win.valid());
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(d2d && dwrite);
    FontLoader fonts{};
    (void)fonts.load_default(dwrite.get());
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(rt);
    OffscreenDib dib(1100, 500);
    REQUIRE(dib.valid());
    NoteStore store{};
    NotePaneView pane{};
    REQUIRE(pane.create(win.hwnd(), dwrite.get(), &fonts));

    const auto note_id = store.create_temporary_note();
    REQUIRE(store.update_body(note_id, "# H1\r\n\r\n## H2\r\n\r\n### H3\r\n\r\n###### H6\r\n\r\nBody\r\n"));
    pane.bind_note(store, note_id);
    REQUIRE(!pane.is_edit_mode());

    const RectDip middle_rect{0.0f, 0.0f, 500.0f, 300.0f};
    const RectDip chapters_rect{503.0f, 0.0f, 140.0f, 300.0f};

    // Sequence A: refresh_typography -> set_dpi_scale -> paint
    pane.update_layout(store, middle_rect, chapters_rect, true, 1.0f);
    CHECK_EQ(pane.chapter_row_layouts().size(), std::size_t{4});
    pane.refresh_typography();
    pane.set_dpi_scale(1.5f);
    const HRESULT hr_a = pane.paint(dib.dc.get(), rt.get(), store);
    CHECK(SUCCEEDED(hr_a));
    CHECK_EQ(pane.chapter_row_layouts().size(), std::size_t{4});
    CHECK(pane.chapters_total_height_px() > 0);

    // Sequence B: set_edit_mode(true) -> update_layout -> set_edit_mode(false) -> set_dpi_scale -> paint
    pane.set_edit_mode(store, true);
    pane.update_layout(store, middle_rect, chapters_rect, true, 1.0f);
    pane.set_edit_mode(store, false);
    pane.set_dpi_scale(1.25f);
    const HRESULT hr_b = pane.paint(dib.dc.get(), rt.get(), store);
    CHECK(SUCCEEDED(hr_b));
    CHECK_EQ(pane.chapter_row_layouts().size(), std::size_t{4});
    CHECK(pane.chapters_total_height_px() > 0);
}

TEST(Md3_ChaptersWrapHardening, Dpi2xTo1xTransitionPreservesChaptersScrollAndScrolledHitTest) {
    // Arrange
    ScopedHiddenWindow win(L"Md3_Dpi2xTo1x");
    REQUIRE(win.valid());
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(d2d && dwrite);
    FontLoader fonts{};
    (void)fonts.load_default(dwrite.get());
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(rt);
    OffscreenDib dib(1400, 500);
    REQUIRE(dib.valid());
    NoteStore store{};
    NotePaneView pane{};
    REQUIRE(pane.create(win.hwnd(), dwrite.get(), &fonts));

    const auto note_id = store.create_temporary_note();
    REQUIRE(store.update_body(note_id, build_test3_markdown()));
    pane.bind_note(store, note_id);
    REQUIRE(!pane.is_edit_mode());

    const RectDip middle_rect{0.0f, 0.0f, 500.0f, 220.0f};
    const RectDip chapters_rect{503.0f, 0.0f, 140.0f, 220.0f};

    // Act — lay out and scroll at 2.0x DPI
    pane.set_dpi_scale(2.0f);
    pane.update_layout(store, middle_rect, chapters_rect, true, 2.0f);
    pane.scroll_chapters_by(60.0f);
    const float pre_scroll = pane.chapters_scroll_y_dip();
    REQUIRE(pre_scroll > 0.0f);

    // Scrolled hit-test at 2.0x DPI on a visible wrapped row's bottom line
    const RECT list_2x = compute_chapters_list_rect_px(chapters_rect, 2.0f);
    const int scroll_2x_px = dip_to_px(pre_scroll, 2.0f);
    const int click_2x_x = static_cast<int>(list_2x.left) + dip_to_px(24.0f, 2.0f);
    const auto& rows_2x = pane.chapter_row_layouts();
    REQUIRE(!rows_2x.empty());

    std::optional<std::size_t> vis_idx_opt{};
    int vis_click_y = 0;
    for (const ChapterRowLayout& row : rows_2x) {
        const int bottom_y =
            static_cast<int>(list_2x.top) + row.top_px + row.height_px - scroll_2x_px - 3;
        if (bottom_y >= static_cast<int>(list_2x.top) + 4 &&
            bottom_y < static_cast<int>(list_2x.bottom) - 4) {
            vis_idx_opt = row.heading_index;
            vis_click_y = bottom_y;
            break;
        }
    }
    REQUIRE(vis_idx_opt.has_value());
    const std::size_t vis_idx = *vis_idx_opt;

    const auto vis_heading_y_opt = heading_scroll_y(pane.view_layout(), vis_idx);
    REQUIRE(vis_heading_y_opt.has_value());
    const float vis_heading_y = *vis_heading_y_opt;
    const float max_view_2x = compute_max_view_scroll_dip(pane, middle_rect, 2.0f);
    const float expected_vis_y = std::min(vis_heading_y, max_view_2x);

    const bool clicked_2x = pane.handle_lbutton_down(store, click_2x_x, vis_click_y);
    CHECK(clicked_2x);
    CHECK(std::fabs(pane.view_scroll_y_dip() - expected_vis_y) <= 1.0f);

    // Simulate WM_DPICHANGED ordering: set_dpi_scale(1.0f) BEFORE update_layout(..., 1.0f)
    pane.set_dpi_scale(1.0f);
    pane.update_layout(store, middle_rect, chapters_rect, true, 1.0f);
    const float after_dpi_scroll = pane.chapters_scroll_y_dip();

    pane.scroll_chapters_by(100000.0f);
    const float post_max = pane.chapters_scroll_y_dip();
    CHECK(post_max >= pre_scroll);
    CHECK(std::fabs(after_dpi_scroll - pre_scroll) < 1.0f);

    // Click the final heading's bottom line at 1.0x max scroll
    const auto& rows_1x = pane.chapter_row_layouts();
    REQUIRE(!rows_1x.empty());
    const ChapterRowLayout& last_1x = rows_1x.back();
    const RECT list_1x = compute_chapters_list_rect_px(chapters_rect, 1.0f);
    const int scroll_1x_px = dip_to_px(pane.chapters_scroll_y_dip(), 1.0f);
    const int click_1x_x = static_cast<int>(list_1x.left) + 24;
    const int last_1x_click_y =
        static_cast<int>(list_1x.top) + last_1x.top_px + last_1x.height_px - scroll_1x_px - 3;
    REQUIRE(last_1x_click_y >= static_cast<int>(list_1x.top) &&
            last_1x_click_y < static_cast<int>(list_1x.bottom));

    pane.scroll_view_by(-100000.0f);
    const auto last_1x_y_opt = heading_scroll_y(pane.view_layout(), last_1x.heading_index);
    REQUIRE(last_1x_y_opt.has_value());
    const float last_1x_y = *last_1x_y_opt;
    const float max_view_1x = compute_max_view_scroll_dip(pane, middle_rect, 1.0f);
    const float expected_last_1x_y = std::min(last_1x_y, max_view_1x);

    const bool clicked_1x = pane.handle_lbutton_down(store, click_1x_x, last_1x_click_y);
    CHECK(clicked_1x);
    CHECK(std::fabs(pane.view_scroll_y_dip() - expected_last_1x_y) <= 1.0f);

    const HRESULT hr_final = pane.paint(dib.dc.get(), rt.get(), store);
    CHECK(SUCCEEDED(hr_final));
}

TEST(Md3_ChaptersWrapHardening,
     SplitterDragEscapeRollbackCommitAdversarialLabelsAndMultiDpiGdiSoak) {
    // Part A — Splitter drag rollback & commit on hidden MainWindow
    {
        ScopedTempDir tmp(L"Md3_SplitterRollback");
        REQUIRE(tmp.valid());
        const std::wstring md_path = tmp.path() + L"\\chapters_drag.md";
        REQUIRE(write_file_bytes(md_path, build_splitter_markdown()));

        auto check_io = make_session_io(tmp.path());
        AppCoordinator coord(make_sandboxed_services(tmp.path()));
        REQUIRE(coord.init_graphics());
        const OpenFileOutcome opened = coord.open_file_from_wide_path(md_path);
        REQUIRE(opened.status == OpenFileStatus::Ok);

        MainWindow mw(coord);
        REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
        mw.select_note(opened.note_id);

        OffscreenDib dib_a(960, 640);
        REQUIRE(dib_a.valid());
        mw.paint_to_dc(dib_a.dc.get());

        CHECK_EQ(mw.chapters_panel_width_dip(), 220);
        const std::vector<ChapterRowSnapshot> baseline_rows =
            snapshot_chapter_rows(mw.note_pane().chapter_row_layouts());
        const int baseline_total_h = mw.note_pane().chapters_total_height_px();
        REQUIRE(baseline_rows.size() == std::size_t{20});

        const auto baseline_ini_opt = check_io.read_bytes("session.ini");
        REQUIRE(baseline_ini_opt.has_value());
        const std::string baseline_ini = *baseline_ini_opt;

        const RECT hit_rc = mw.chapters_splitter_hit_rect_px();
        REQUIRE(hit_rc.right > hit_rc.left && hit_rc.bottom > hit_rc.top);
        const int cx = static_cast<int>((hit_rc.left + hit_rc.right) / 2);
        const int cy = static_cast<int>((hit_rc.top + hit_rc.bottom) / 2);
        const float mw_scale = window_dpi_scale(mw.hwnd());

        // Widen chapters splitter left by 160 DIP (220 -> 380 DIP), verifying live reflow.
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx, cy));
        CHECK(mw.is_dragging_splitter());
        const int widen_x = cx - dip_to_px(160.0f, mw_scale);
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(widen_x, cy));
        CHECK_EQ(mw.chapters_panel_width_dip(), 380);
        CHECK(mw.note_pane().chapters_total_height_px() < baseline_total_h);

        bool any_row_shrank = false;
        const auto& wide_rows = mw.note_pane().chapter_row_layouts();
        REQUIRE(wide_rows.size() == baseline_rows.size());
        for (std::size_t i = 0; i < wide_rows.size(); ++i) {
            if (wide_rows[i].height_px < baseline_rows[i].height_px) {
                any_row_shrank = true;
                break;
            }
        }
        CHECK(any_row_shrank);

        // Cancel via VK_ESCAPE and verify exact rollback + untouched session.ini.
        ::SendMessageW(mw.hwnd(), WM_KEYDOWN, VK_ESCAPE, 0);
        CHECK(!mw.is_dragging_splitter());
        CHECK_EQ(mw.chapters_panel_width_dip(), 220);
        CHECK_EQ(mw.note_pane().chapters_total_height_px(), baseline_total_h);

        const auto& rolled_back_rows = mw.note_pane().chapter_row_layouts();
        REQUIRE(rolled_back_rows.size() == baseline_rows.size());
        for (std::size_t i = 0; i < baseline_rows.size(); ++i) {
            CHECK_EQ(rolled_back_rows[i].top_px, baseline_rows[i].top_px);
            CHECK_EQ(rolled_back_rows[i].height_px, baseline_rows[i].height_px);
            CHECK_EQ(rolled_back_rows[i].text_left_px, baseline_rows[i].text_left_px);
            CHECK_EQ(rolled_back_rows[i].text_right_px, baseline_rows[i].text_right_px);
            CHECK_EQ(rolled_back_rows[i].heading_level, baseline_rows[i].heading_level);
            CHECK_EQ(rolled_back_rows[i].heading_index, baseline_rows[i].heading_index);
            CHECK(rolled_back_rows[i].wide_label == baseline_rows[i].wide_label);
        }

        const auto after_cancel_ini_opt = check_io.read_bytes("session.ini");
        REQUIRE(after_cancel_ini_opt.has_value());
        const std::string after_cancel_ini = *after_cancel_ini_opt;
        CHECK_EQ(after_cancel_ini, baseline_ini);

        // Second drag narrowing to 140 DIP and committing via WM_LBUTTONUP.
        const RECT hit_rc2 = mw.chapters_splitter_hit_rect_px();
        REQUIRE(hit_rc2.right > hit_rc2.left && hit_rc2.bottom > hit_rc2.top);
        const int cx2 = static_cast<int>((hit_rc2.left + hit_rc2.right) / 2);
        const int cy2 = static_cast<int>((hit_rc2.top + hit_rc2.bottom) / 2);
        const int narrow_x = cx2 + dip_to_px(80.0f, mw_scale);

        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx2, cy2));
        CHECK(mw.is_dragging_splitter());
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(narrow_x, cy2));
        ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(narrow_x, cy2));
        CHECK(!mw.is_dragging_splitter());
        CHECK_EQ(mw.chapters_panel_width_dip(), 140);

        const auto after_commit_ini_opt = check_io.read_bytes("session.ini");
        REQUIRE(after_commit_ini_opt.has_value());
        const std::string after_commit_ini = *after_commit_ini_opt;
        CHECK(after_commit_ini.find("main.chapters_panel_width=140\n") != std::string::npos);

        const auto& narrow_rows = mw.note_pane().chapter_row_layouts();
        REQUIRE(narrow_rows.size() == std::size_t{20});
        const int min_text_col_px = dip_to_px(48.0f, mw_scale);
        for (const ChapterRowLayout& row : narrow_rows) {
            CHECK(row.text_right_px - row.text_left_px >= min_text_col_px);
        }
        for (std::size_t lvl = 0; lvl < 5u; ++lvl) {
            CHECK(narrow_rows[lvl].text_left_px < narrow_rows[lvl + 1u].text_left_px);
        }

        coord.close_all_popouts();
        mw.destroy();
    }

    // Part B — Multi-DPI adversarial labels, degenerate rect & zero-GDI-leak soak
    {
        ScopedHiddenWindow win(L"Md3_GdiSoak");
        REQUIRE(win.valid());
        auto d2d = create_d2d_factory();
        auto dwrite = create_dwrite_factory();
        REQUIRE(d2d && dwrite);
        FontLoader fonts{};
        (void)fonts.load_default(dwrite.get());
        auto rt = create_dc_render_target(d2d.get());
        REQUIRE(rt);
        OffscreenDib dib(1400, 650);
        REQUIRE(dib.valid());
        NoteStore store{};
        NotePaneView pane{};
        REQUIRE(pane.create(win.hwnd(), dwrite.get(), &fonts));

        const auto note_id = store.create_temporary_note();
        REQUIRE(store.update_body(note_id, build_adversarial_markdown()));
        pane.bind_note(store, note_id);
        REQUIRE(!pane.is_edit_mode());

        const RectDip middle_rect{0.0f, 0.0f, 500.0f, 300.0f};
        const RectDip base_chapters_rect{503.0f, 0.0f, 140.0f, 300.0f};

        constexpr std::array<float, 5> kDpis = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f};
        constexpr std::array<float, 9> kSweepWidths = {
            140.0f, 200.0f, 260.0f, 320.0f, 380.0f, 320.0f, 260.0f, 200.0f, 140.0f,
        };

        // Warm up all 5 DPI scales once (so Windows RICHEDIT50W/D2D lazy per-DPI font caches
        // settle) before capturing baseline GR_GDIOBJECTS for leak detection.
        for (float dpi : kDpis) {
            pane.set_dpi_scale(dpi);
            pane.update_layout(store, middle_rect, base_chapters_rect, true, dpi, nullptr, true);
            const HRESULT hr_warm = pane.paint(dib.dc.get(), rt.get(), store);
            REQUIRE(SUCCEEDED(hr_warm));
        }

        const DWORD baseline_gdi = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
        REQUIRE(baseline_gdi > 0u);

        for (float dpi : kDpis) {
            pane.set_dpi_scale(dpi);
            pane.update_layout(store, middle_rect, base_chapters_rect, true, dpi, nullptr, true);

            const auto& initial_rows_ref = pane.chapter_row_layouts();
            REQUIRE(!initial_rows_ref.empty());
            const std::vector<ChapterRowSnapshot> initial_rows =
                snapshot_chapter_rows(initial_rows_ref);
            const int initial_total_h = pane.chapters_total_height_px();

            // Verify H1 < H2 < H3 < H4 < H5 < H6 strictly monotonic text_left_px at 140 DIP.
            std::array<bool, 6> seen_level{};
            std::array<int, 6> left_by_level{};
            const int min_col_px = dip_to_px(48.0f, dpi);
            for (const ChapterRowSnapshot& row : initial_rows) {
                CHECK(row.text_right_px - row.text_left_px >= min_col_px);
                if (row.heading_level >= 1 && row.heading_level <= 6) {
                    const std::size_t idx = static_cast<std::size_t>(row.heading_level - 1);
                    if (!seen_level[idx]) {
                        seen_level[idx] = true;
                        left_by_level[idx] = row.text_left_px;
                    }
                }
            }
            for (std::size_t lvl = 0; lvl < 6u; ++lvl) {
                REQUIRE(seen_level[lvl]);
            }
            for (std::size_t lvl = 0; lvl < 5u; ++lvl) {
                CHECK(left_by_level[lvl] < left_by_level[lvl + 1u]);
            }

            // Sweep width 140 -> 380 -> 140 in 8 steps with rebuild_view_layout = false.
            for (std::size_t s = 1u; s < kSweepWidths.size(); ++s) {
                pane.update_layout(store, middle_rect,
                                   RectDip{503.0f, 0.0f, kSweepWidths[s], 300.0f}, true, dpi,
                                   nullptr, false);
            }

            // Bit-identical geometry after returning to 140 DIP.
            CHECK_EQ(pane.chapters_total_height_px(), initial_total_h);
            const auto& returned_rows = pane.chapter_row_layouts();
            REQUIRE(returned_rows.size() == initial_rows.size());
            for (std::size_t i = 0; i < initial_rows.size(); ++i) {
                CHECK_EQ(returned_rows[i].top_px, initial_rows[i].top_px);
                CHECK_EQ(returned_rows[i].height_px, initial_rows[i].height_px);
                CHECK_EQ(returned_rows[i].text_left_px, initial_rows[i].text_left_px);
                CHECK_EQ(returned_rows[i].text_right_px, initial_rows[i].text_right_px);
            }

            // Non-finite scroll_chapters_by values leave chapters_scroll_y_dip() unchanged.
            const float pre_nonfinite_scroll = pane.chapters_scroll_y_dip();
            pane.scroll_chapters_by(std::numeric_limits<float>::quiet_NaN());
            CHECK_EQ(pane.chapters_scroll_y_dip(), pre_nonfinite_scroll);
            pane.scroll_chapters_by(-std::numeric_limits<float>::infinity());
            CHECK_EQ(pane.chapters_scroll_y_dip(), pre_nonfinite_scroll);
            pane.scroll_chapters_by(std::numeric_limits<float>::infinity());
            CHECK_EQ(pane.chapters_scroll_y_dip(), pre_nonfinite_scroll);

            // Scroll to max, click visible bottom row, and paint into OffscreenDib(1400, 650).
            pane.scroll_chapters_by(100000.0f);
            const RECT list_rc = compute_chapters_list_rect_px(base_chapters_rect, dpi);
            const int scroll_px = dip_to_px(pane.chapters_scroll_y_dip(), dpi);
            const ChapterRowLayout& last_row = returned_rows.back();
            const int click_x = static_cast<int>(list_rc.left) + dip_to_px(24.0f, dpi);
            const int click_y =
                static_cast<int>(list_rc.top) + last_row.top_px + last_row.height_px - scroll_px - 3;
            REQUIRE(click_y >= static_cast<int>(list_rc.top) &&
                    click_y < static_cast<int>(list_rc.bottom));
            CHECK(pane.handle_lbutton_down(store, click_x, click_y));

            const HRESULT hr_paint = pane.paint(dib.dc.get(), rt.get(), store);
            CHECK(SUCCEEDED(hr_paint));
        }

        // Degenerate 3x3 chapters panel paints cleanly with empty rows.
        pane.set_dpi_scale(1.0f);
        pane.update_layout(store, middle_rect, RectDip{503.0f, 0.0f, 3.0f, 3.0f}, true, 1.0f);
        CHECK(pane.chapter_row_layouts().empty());
        const HRESULT hr_degen = pane.paint(dib.dc.get(), rt.get(), store);
        CHECK(SUCCEEDED(hr_degen));

        // Zero GDI object leak relative to warm baseline.
        const DWORD final_gdi = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
        CHECK_EQ(final_gdi, baseline_gdi);
    }
}

TEST(Md3_ChaptersWrapHardening, StaleChaptersHitTestCursorWheelAfterContentChangedAndUnbind) {
    // Arrange
    ScopedHiddenWindow win(L"Md3_StaleChaptersRace");
    REQUIRE(win.valid());
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(d2d && dwrite);
    FontLoader fonts{};
    (void)fonts.load_default(dwrite.get());
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(rt);
    OffscreenDib dib(700, 320);
    REQUIRE(dib.valid());
    NoteStore store{};
    NotePaneView pane{};
    REQUIRE(pane.create(win.hwnd(), dwrite.get(), &fonts));

    const auto note_id = store.create_temporary_note();
    std::string five_headings;
    for (int i = 1; i <= 5; ++i) {
        five_headings += "## Heading " + std::to_string(i) +
                         " Long Enough To Wrap Multiple Lines At Narrow Width\r\n\r\n" +
                         build_filler_paragraph(i);
    }
    REQUIRE(store.update_body(note_id, five_headings));
    pane.bind_note(store, note_id);
    REQUIRE(!pane.is_edit_mode());

    const RectDip middle_rect{0.0f, 0.0f, 500.0f, 220.0f};
    const RectDip chapters_rect{503.0f, 0.0f, 140.0f, 220.0f};
    pane.update_layout(store, middle_rect, chapters_rect, true, 1.0f);
    REQUIRE(SUCCEEDED(pane.paint(dib.dc.get(), rt.get(), store)));
    REQUIRE(pane.chapter_row_layouts().size() == std::size_t{5});

    const RECT list_rc = compute_chapters_list_rect_px(chapters_rect, 1.0f);
    const int click_x = static_cast<int>(list_rc.left) + 24;

    // Scroll chapters down while 5 wrapped headings are present so row 4 is visible on screen.
    pane.scroll_chapters_by(1000.0f);
    const float scrolled_5 = pane.chapters_scroll_y_dip();
    CHECK(scrolled_5 > 0.0f);

    const int scroll_5_px = dip_to_px(scrolled_5, 1.0f);
    const ChapterRowLayout row4 = pane.chapter_row_layouts()[4];
    const int row4_y =
        static_cast<int>(list_rc.top) + row4.top_px + row4.height_px / 2 - scroll_5_px;
    REQUIRE(row4_y >= static_cast<int>(list_rc.top) && row4_y < static_cast<int>(list_rc.bottom));
    CHECK(pane.wants_hand_cursor(store, click_x, row4_y));

    // Act — shrink body to 1 heading and deliver NoteContentChanged WITHOUT paint/update_layout.
    REQUIRE(store.update_body(note_id, "# Only Heading\r\n\r\nShort body.\r\n"));
    const pin_notes::core::NoteEvent ev{pin_notes::core::NoteEventKind::NoteContentChanged, note_id};
    pane.on_note_store_event(store, ev);

    // Assert — before WM_PAINT, wants_hand_cursor rejects stale rows.
    CHECK(!pane.wants_hand_cursor(store, click_x, row4_y));

    // Mouse wheel lazily refreshes chapters and clamps scroll against the new 1-heading height.
    CHECK(pane.handle_mouse_wheel(store, click_x, static_cast<int>(list_rc.top) + 10, -WHEEL_DELTA));
    CHECK_EQ(pane.chapter_row_layouts().size(), std::size_t{1});
    CHECK_EQ(pane.chapters_scroll_y_dip(), 0.0f);

    // Mutate to 0 headings without paint/update_layout, then click where row 0 used to be.
    const ChapterRowLayout row0 = pane.chapter_row_layouts()[0];
    const int row0_y = static_cast<int>(list_rc.top) + row0.top_px + row0.height_px / 2;
    REQUIRE(store.update_body(note_id, "No headings remain at all.\r\n"));
    pane.on_note_store_event(store, ev);
    CHECK(!pane.wants_hand_cursor(store, click_x, row0_y));
    const bool hit_empty = pane.handle_lbutton_down(store, click_x, row0_y);
    CHECK(!hit_empty);
    CHECK(pane.chapter_row_layouts().empty());
    CHECK_EQ(pane.chapters_total_height_px(), 0);

    // Re-populate headings, lay out, then unbind via kInvalidNoteId: chapter_rows_ empties immediately.
    REQUIRE(store.update_body(note_id, five_headings));
    pane.update_layout(store, middle_rect, chapters_rect, true, 1.0f);
    REQUIRE(pane.chapter_row_layouts().size() == std::size_t{5});

    pane.bind_note(store, pin_notes::core::kInvalidNoteId);
    CHECK(pane.chapter_row_layouts().empty());
    CHECK_EQ(pane.chapters_total_height_px(), 0);
    CHECK(!pane.wants_hand_cursor(store, click_x, row0_y));
}

TEST(Md3_ChaptersWrapHardening, ScrolledToBottomChaptersClampsCleanlyWhenWidened) {
    // Arrange
    ScopedHiddenWindow win(L"Md3_ChaptersWidenClamp");
    REQUIRE(win.valid());
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(d2d && dwrite);
    FontLoader fonts{};
    (void)fonts.load_default(dwrite.get());
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(rt);
    OffscreenDib dib(960, 320);
    REQUIRE(dib.valid());
    NoteStore store{};
    NotePaneView pane{};
    REQUIRE(pane.create(win.hwnd(), dwrite.get(), &fonts));

    const auto note_id = store.create_temporary_note();
    REQUIRE(store.update_body(note_id, build_splitter_markdown()));
    pane.bind_note(store, note_id);
    REQUIRE(!pane.is_edit_mode());

    const RectDip middle_rect{0.0f, 0.0f, 500.0f, 220.0f};
    const RectDip narrow_chapters{503.0f, 0.0f, 140.0f, 220.0f};
    const RectDip wide_chapters{503.0f, 0.0f, 380.0f, 220.0f};

    pane.update_layout(store, middle_rect, narrow_chapters, true, 1.0f);
    REQUIRE(SUCCEEDED(pane.paint(dib.dc.get(), rt.get(), store)));
    REQUIRE(pane.chapter_row_layouts().size() == std::size_t{20});

    // Scroll to bottom at narrow 140 DIP width.
    pane.scroll_chapters_by(100000.0f);
    const float narrow_max_scroll = pane.chapters_scroll_y_dip();
    const int narrow_total_h = pane.chapters_total_height_px();
    REQUIRE(narrow_max_scroll > 0.0f);

    // Act — widen to 380 DIP simulating splitter drag (rebuild_view_layout = false).
    pane.update_layout(store, middle_rect, wide_chapters, true, 1.0f, nullptr, false);

    // Assert — chapters_scroll_y_dip_ immediately clamps to the smaller widened max scroll.
    const int wide_total_h = pane.chapters_total_height_px();
    CHECK(wide_total_h < narrow_total_h);
    const RECT wide_list_rc = compute_chapters_list_rect_px(wide_chapters, 1.0f);
    const int wide_list_h = static_cast<int>(wide_list_rc.bottom - wide_list_rc.top);
    const float expected_wide_max =
        static_cast<float>(std::max(0, wide_total_h - wide_list_h));
    CHECK(expected_wide_max < narrow_max_scroll);
    CHECK(std::fabs(pane.chapters_scroll_y_dip() - expected_wide_max) <= 1.0f);

    // Bottom row hit-testing remains exact at the clamped widened scroll position.
    const auto& wide_rows = pane.chapter_row_layouts();
    REQUIRE(wide_rows.size() == std::size_t{20});
    const ChapterRowLayout& last_row = wide_rows.back();
    const int scroll_px = dip_to_px(pane.chapters_scroll_y_dip(), 1.0f);
    const int click_x = static_cast<int>(wide_list_rc.left) + 32;
    const int click_y =
        static_cast<int>(wide_list_rc.top) + last_row.top_px + last_row.height_px - scroll_px - 3;
    REQUIRE(click_y >= static_cast<int>(wide_list_rc.top) &&
            click_y < static_cast<int>(wide_list_rc.bottom));

    const auto last_heading_y_opt = heading_scroll_y(pane.view_layout(), last_row.heading_index);
    REQUIRE(last_heading_y_opt.has_value());
    const float last_heading_y = *last_heading_y_opt;
    const float max_view = compute_max_view_scroll_dip(pane, middle_rect, 1.0f);
    const float expected_view_y = std::min(last_heading_y, max_view);

    CHECK(pane.handle_lbutton_down(store, click_x, click_y));
    CHECK(std::fabs(pane.view_scroll_y_dip() - expected_view_y) <= 1.0f);
}

TEST(Md3_ChaptersWrapHardening,
     PreservesChaptersScrollAcrossUpwardDpiTransitionAndCollapseReexpand) {
    // Regression test for premature clamp_scrolls() inside ensure_layout_up_to_date() /
    // jump_to_heading() wiping chapters_scroll_y_dip_ against stale chapters_total_height_px_.
    ScopedHiddenWindow win(L"Md3_ChaptersScrollPreserve");
    REQUIRE(win.valid());
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(d2d && dwrite);
    FontLoader fonts{};
    (void)fonts.load_default(dwrite.get());
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(rt);
    OffscreenDib dib(1400, 650);
    REQUIRE(dib.valid());
    NoteStore store{};
    NotePaneView pane{};
    REQUIRE(pane.create(win.hwnd(), dwrite.get(), &fonts));

    const auto note_id = store.create_temporary_note();
    REQUIRE(store.update_body(note_id, build_splitter_markdown()));
    pane.bind_note(store, note_id);
    REQUIRE(!pane.is_edit_mode());

    const RectDip middle_rect{0.0f, 0.0f, 500.0f, 220.0f};
    const RectDip chapters_rect{503.0f, 0.0f, 140.0f, 220.0f};

    // 1. Lay out at 1.0x DPI and scroll Chapters Panel halfway down.
    pane.update_layout(store, middle_rect, chapters_rect, true, 1.0f);
    REQUIRE(SUCCEEDED(pane.paint(dib.dc.get(), rt.get(), store)));
    pane.scroll_chapters_by(120.0f);
    const float scrolled_1x = pane.chapters_scroll_y_dip();
    REQUIRE(scrolled_1x >= 100.0f);

    // 2. Upward DPI transition 1.0x -> 2.0x must NOT wipe chapters_scroll_y_dip_ to 0.
    pane.set_dpi_scale(2.0f);
    pane.update_layout(store, middle_rect, chapters_rect, true, 2.0f);
    REQUIRE(SUCCEEDED(pane.paint(dib.dc.get(), rt.get(), store)));
    const float scrolled_2x = pane.chapters_scroll_y_dip();
    CHECK(scrolled_2x >= 100.0f);
    CHECK(std::fabs(scrolled_2x - scrolled_1x) <= 2.0f);

    // 3. Collapse Chapters Panel then re-expand in View Mode: scroll offset survives cleanly.
    pane.set_dpi_scale(1.0f);
    pane.update_layout(store, middle_rect, chapters_rect, true, 1.0f);
    const float before_collapse = pane.chapters_scroll_y_dip();
    REQUIRE(before_collapse >= 100.0f);

    pane.set_chapters_collapsed(true);
    pane.update_layout(store, RectDip{0.0f, 0.0f, 643.0f, 220.0f}, RectDip{}, false, 1.0f);
    CHECK(pane.chapter_row_layouts().empty());
    CHECK_EQ(pane.chapters_total_height_px(), 0);

    pane.set_chapters_collapsed(false);
    pane.update_layout(store, middle_rect, chapters_rect, true, 1.0f);
    CHECK(pane.chapter_row_layouts().size() == std::size_t{20});
    CHECK(std::fabs(pane.chapters_scroll_y_dip() - before_collapse) <= 1.0f);

    // 4. Edit Mode -> View Mode jump_to_heading preserves scrolled Chapters offset.
    pane.set_edit_mode(store, true);
    CHECK(pane.jump_to_heading(store, 10u));
    CHECK(std::fabs(pane.chapters_scroll_y_dip() - before_collapse) <= 1.0f);
}
