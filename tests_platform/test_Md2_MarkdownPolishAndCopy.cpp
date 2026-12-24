#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/TextUtils.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MainWindow.hpp"
#include "ui/MarkdownRenderer.hpp"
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

using pin_notes::core::BlockKind;
using pin_notes::core::NoteFormat;
using pin_notes::core::NoteId;
using pin_notes::core::NoteLockMode;
using pin_notes::core::NoteStore;
using pin_notes::core::ParsedDocument;
using pin_notes::core::RectDip;
using pin_notes::core::parse_markdown;
using pin_notes::core::patch_task_checkbox;
using pin_notes::platform::UniqueComPtr;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::create_d2d_factory;
using pin_notes::test_platform::create_dwrite_factory;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CodeCopyHitTarget;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::FontLoader;
using pin_notes::ui::LaidOutBlock;
using pin_notes::ui::MainWindow;
using pin_notes::ui::MarkdownRenderer;
using pin_notes::ui::NotePaneCallbacks;
using pin_notes::ui::NotePaneView;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::Theme;
using pin_notes::ui::ViewLayout;
using pin_notes::ui::create_dc_render_target;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::hit_test_code_copy;
using pin_notes::ui::hit_test_link;

struct OffscreenBgraCanvas {
    int width = 0;
    int height = 0;
    UniqueMemoryDc dc{};
    UniqueGdiObject<HBITMAP> dib{};
    HGDIOBJ old_bmp = nullptr;
    const std::uint8_t* pixels = nullptr;

    OffscreenBgraCanvas(int w, int h) noexcept : width(w), height(h) {
        if (w <= 0 || h <= 0) {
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
        dib.reset(::CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
        if (!dib || bits == nullptr) {
            dib.reset();
            return;
        }
        dc.reset(::CreateCompatibleDC(nullptr));
        if (!dc) {
            dib.reset();
            return;
        }
        const HGDIOBJ prev = ::SelectObject(dc.get(), dib.get());
        if (prev == nullptr || prev == HGDI_ERROR) {
            dc.reset();
            dib.reset();
            return;
        }
        old_bmp = prev;
        pixels = static_cast<const std::uint8_t*>(bits);
    }

    ~OffscreenBgraCanvas() noexcept {
        if (dc && old_bmp != nullptr) {
            ::SelectObject(dc.get(), old_bmp);
            old_bmp = nullptr;
        }
    }

    OffscreenBgraCanvas(const OffscreenBgraCanvas&) = delete;
    OffscreenBgraCanvas& operator=(const OffscreenBgraCanvas&) = delete;

    bool valid() const noexcept { return dc && dib && pixels != nullptr; }

    struct Rgb {
        std::uint8_t r = 0;
        std::uint8_t g = 0;
        std::uint8_t b = 0;
    };

    Rgb pixel_at(int x, int y) const noexcept {
        if (!valid() || x < 0 || y < 0 || x >= width || y >= height) {
            return {};
        }
        const std::size_t off =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
             static_cast<std::size_t>(x)) *
            4u;
        return Rgb{pixels[off + 2u], pixels[off + 1u], pixels[off + 0u]};
    }
};

float query_font_size(IDWriteTextLayout* layout, UINT32 pos) noexcept {
    FLOAT sz = 0.0f;
    if (layout == nullptr || FAILED(layout->GetFontSize(pos, &sz, nullptr))) {
        return -1.0f;
    }
    return static_cast<float>(sz);
}

std::wstring query_family_name(IDWriteTextLayout* layout, UINT32 pos) {
    if (layout == nullptr) {
        return {};
    }
    UINT32 len = 0;
    if (FAILED(layout->GetFontFamilyNameLength(pos, &len, nullptr))) {
        return {};
    }
    std::wstring name(static_cast<std::size_t>(len) + 1u, L'\0');
    if (FAILED(layout->GetFontFamilyName(pos, name.data(), len + 1u, nullptr))) {
        return {};
    }
    name.resize(static_cast<std::size_t>(len));
    return name;
}

bool rects_overlap(const RectDip& a, const RectDip& b) noexcept {
    constexpr float kEps = 0.01f;
    if (a.empty() || b.empty()) {
        return false;
    }
    return (a.x < b.x + b.width - kEps) && (a.x + a.width > b.x + kEps) &&
           (a.y < b.y + b.height - kEps) && (a.y + a.height > b.y + kEps);
}

CoordinatorServices make_sandboxed_services() {
    CoordinatorServices svc{};
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    svc.session_io.read_bytes = [](std::string_view) -> std::optional<std::string> {
        return std::nullopt;
    };
    svc.session_io.write_atomic = [](std::string_view, std::string_view) -> bool {
        return true;
    };
    svc.session_io.remove = [](std::string_view) -> bool { return true; };
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\Sandbox\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    svc.open_hyperlink = [](std::string_view) { return true; };
    return svc;
}

}  // namespace

TEST(Md2_Headings, CompactHeadingScaleAndMutedH6Render) {
    const Theme& theme = default_win98_theme();
    constexpr std::array<float, 6> kExpected = {18.0f, 16.0f, 14.0f, 13.0f, 12.0f, 12.0f};
    for (std::size_t i = 0; i < 6; ++i) {
        CHECK_EQ(theme.typography.heading_dips[i], kExpected[i]);
        CHECK_EQ(theme.typography.heading_dip(static_cast<int>(i + 1u)), kExpected[i]);
    }

    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    constexpr std::string_view kMd =
        "# H1 Title\n\n"
        "## H2 Title\n\n"
        "### H3 Title\n\n"
        "#### H4 Title\n\n"
        "##### H5 Bold Black\n\n"
        "###### H6 Bold Muted\n";
    const ParsedDocument doc = parse_markdown(kMd, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 6u);

    const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 520.0f);
    REQUIRE(layout.blocks.size() == 6u);

    for (std::size_t i = 0; i < 6; ++i) {
        REQUIRE(static_cast<bool>(layout.blocks[i].text_layout));
        CHECK_EQ(query_font_size(layout.blocks[i].text_layout.get(), 0u), kExpected[i]);
        DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_NORMAL;
        CHECK(SUCCEEDED(layout.blocks[i].text_layout->GetFontWeight(0u, &w, nullptr)));
        CHECK_EQ(w, DWRITE_FONT_WEIGHT_BOLD);
    }

    // Offscreen grayscale DIB: H5 has near-black ink, H6 has muted #606060 ink and zero near-black ink.
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    constexpr int kW = 520;
    constexpr int kH = 360;
    OffscreenBgraCanvas canvas(kW, kH);
    REQUIRE(canvas.valid());
    const RECT bind_rc{0, 0, kW, kH};
    REQUIRE(SUCCEEDED(rt->BindDC(canvas.dc.get(), &bind_rc)));

    rt->BeginDraw();
    renderer.render(rt.get(), layout,
                    RectDip{0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)}, 0.0f);
    REQUIRE(SUCCEEDED(rt->EndDraw()));
    ::GdiFlush();

    auto count_ink_band = [&](const RectDip& b, std::size_t& near_black, std::size_t& muted_gray) {
        near_black = 0;
        muted_gray = 0;
        const int y0 = std::max(0, static_cast<int>(std::floor(b.y)));
        const int y1 = std::min(kH, static_cast<int>(std::ceil(b.y + b.height)));
        const int x0 = std::max(0, static_cast<int>(std::floor(b.x)));
        const int x1 = std::min(kW, static_cast<int>(std::ceil(b.x + b.width)));
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const auto p = canvas.pixel_at(x, y);
                if (p.r < 50 && p.g < 50 && p.b < 50) {
                    ++near_black;
                } else if (p.r >= 85 && p.r <= 140 && p.g >= 85 && p.g <= 140 &&
                           p.b >= 85 && p.b <= 140) {
                    ++muted_gray;
                }
            }
        }
    };

    std::size_t h5_black = 0;
    std::size_t h5_muted = 0;
    count_ink_band(layout.blocks[4].bounds, h5_black, h5_muted);
    CHECK(h5_black > 40u);

    std::size_t h6_black = 0;
    std::size_t h6_muted = 0;
    count_ink_band(layout.blocks[5].bounds, h6_black, h6_muted);
    CHECK_EQ(h6_black, std::size_t{0});
    CHECK(h6_muted > 40u);
}

TEST(Md2_InlineCode, Breathable14pxPillsHeadingScaleAndUtf16OffsetIntegrity) {
    const Theme& theme = default_win98_theme();
    CHECK_EQ(theme.typography.inline_code_dip, 11.0f);
    CHECK_EQ(theme.typography.code_dip, 12.0f);
    CHECK_EQ(theme.palette.inline_code_bg, RGB(239, 236, 228));
    CHECK_EQ(theme.palette.inline_code_border, RGB(207, 203, 192));

    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    // 1. Body inline code pill size, breathing room, zero overlap with adjacent words,
    //    and exact UTF-16 ranges after emoji surrogate pairs + inline code spans.
    constexpr std::string_view kMd =
        "\xF0\x9F\x9A\x80\xF0\x9F\x98\x80 Left `foo()` Right **Bold** *Ital* ~~Del~~ "
        "[Go](https://example.com)\n\n"
        "# Heading `h1()`\n\n"
        "## Heading `h2()`\n\n"
        "###### Heading `h6()`\n\n"
        "```cpp\n"
        "int x = 1;\n"
        "```\n";
    const ParsedDocument doc = parse_markdown(kMd, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 5u);

    const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 680.0f);
    REQUIRE(layout.blocks.size() == 5u);

    const LaidOutBlock& para = layout.blocks[0];
    REQUIRE(static_cast<bool>(para.text_layout));
    REQUIRE(para.inline_code_rects.size() == 1u);

    // UTF-16 positions in para:
    //   0..3: 🚀😀 (4 units)
    //   4..9: " Left " (6 units)
    //   10:   '\u00A0' (leading bundled sans NBSP inside code pill range)
    //   11..15: "foo()" (5 units)
    //   16:   '\u00A0' (trailing bundled sans NBSP inside code pill range)
    //   17..23: " Right " (7 units)
    //   24..27: "Bold" (4 units)
    //   28:   " "
    //   29..32: "Ital" (4 units)
    //   33:   " "
    //   34..36: "Del" (3 units)
    //   37:   " "
    //   38..39: "Go" (2 units)
    IDWriteTextLayout* tl = para.text_layout.get();
    CHECK(query_family_name(tl, 10u) == fonts.sans_family_name());
    CHECK_EQ(query_font_size(tl, 10u), 11.0f);
    CHECK(query_family_name(tl, 11u) == fonts.mono_family_name());
    CHECK(query_family_name(tl, 16u) == fonts.sans_family_name());
    CHECK_EQ(query_font_size(tl, 16u), 11.0f);
    CHECK_EQ(query_font_size(tl, 11u), 11.0f);
    CHECK(query_family_name(tl, 17u) == fonts.sans_family_name());
    CHECK_EQ(query_font_size(tl, 17u), 12.0f);

    // Verify Bold, Italic, Strikethrough, and Link offsets after emoji + padded inline code!
    {
        DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_NORMAL;
        CHECK(SUCCEEDED(tl->GetFontWeight(24u, &w, nullptr)));
        CHECK_EQ(w, DWRITE_FONT_WEIGHT_BOLD);

        DWRITE_FONT_STYLE s = DWRITE_FONT_STYLE_NORMAL;
        CHECK(SUCCEEDED(tl->GetFontStyle(29u, &s, nullptr)));
        CHECK_EQ(s, DWRITE_FONT_STYLE_ITALIC);

        BOOL strike = FALSE;
        CHECK(SUCCEEDED(tl->GetStrikethrough(34u, &strike, nullptr)));
        CHECK(strike != FALSE);

        BOOL ul_before = TRUE;
        BOOL ul_link = FALSE;
        CHECK(SUCCEEDED(tl->GetUnderline(37u, &ul_before, nullptr)));
        CHECK(SUCCEEDED(tl->GetUnderline(38u, &ul_link, nullptr)));
        CHECK(ul_before == FALSE);
        CHECK(ul_link != FALSE);
        REQUIRE(para.link_ranges.size() == 1u);
        CHECK_EQ(para.link_ranges[0].startPosition, UINT32{38});
        CHECK_EQ(para.link_ranges[0].length, UINT32{2});
    }

    // Measure bare "foo()" glyph width vs pill width, and verify zero overlap with "Left" / "Right".
    auto measure_range = [&](UINT32 start, UINT32 len) -> RectDip {
        DWRITE_HIT_TEST_METRICS m{};
        UINT32 count = 0;
        const HRESULT hr = tl->HitTestTextRange(start, len, para.text_origin_x, para.text_origin_y,
                                                &m, 1u, &count);
        if (SUCCEEDED(hr) && count >= 1u) {
            return RectDip{m.left, m.top, m.width, m.height};
        }
        return {};
    };
    const RectDip left_word = measure_range(5u, 4u);    // "Left"
    const RectDip bare_code = measure_range(11u, 5u);   // "foo()"
    const RectDip right_word = measure_range(18u, 5u);  // "Right"
    const RectDip& pill = para.inline_code_rects[0];
    REQUIRE(!left_word.empty());
    REQUIRE(!bare_code.empty());
    REQUIRE(!right_word.empty());

    // Pill must be genuinely wider than bare "foo()" on BOTH left and right!
    CHECK(pill.x < bare_code.x - 2.0f);
    CHECK((pill.x + pill.width) > (bare_code.x + bare_code.width) + 2.0f);
    CHECK(pill.width > bare_code.width + 4.0f);
    // Zero overlap with neighboring words "Left" and "Right"!
    CHECK(!rects_overlap(pill, left_word));
    CHECK(!rects_overlap(pill, right_word));

    // Heading inline code scales proportionally: std::max(inline_code_dip, h_size * 0.875f).
    // "Heading " is 8 UTF-16 units; padded code starts at index 8.
    CHECK_EQ(query_font_size(layout.blocks[1].text_layout.get(), 8u), 18.0f * 0.875f);  // 15.75
    CHECK_EQ(query_font_size(layout.blocks[2].text_layout.get(), 8u), 16.0f * 0.875f);  // 14.0
    CHECK_EQ(query_font_size(layout.blocks[3].text_layout.get(), 8u), 11.0f);           // max(11, 10.5)

    // Fenced code block remains 12.0f DIP monospace.
    REQUIRE(static_cast<bool>(layout.blocks[4].text_layout));
    CHECK_EQ(query_font_size(layout.blocks[4].text_layout.get(), 0u), 12.0f);

    // Offscreen render verifies #EFECE4 inline pill fill pixels inside pill rect.
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    OffscreenBgraCanvas canvas(680, 320);
    REQUIRE(canvas.valid());
    const RECT bind_rc{0, 0, 680, 320};
    REQUIRE(SUCCEEDED(rt->BindDC(canvas.dc.get(), &bind_rc)));

    rt->BeginDraw();
    renderer.render(rt.get(), layout, RectDip{0.0f, 0.0f, 680.0f, 320.0f}, 0.0f);
    REQUIRE(SUCCEEDED(rt->EndDraw()));
    ::GdiFlush();

    std::size_t pill_bg_pixels = 0;
    const int px0 = std::max(0, static_cast<int>(std::floor(pill.x)));
    const int py0 = std::max(0, static_cast<int>(std::floor(pill.y)));
    const int px1 = std::min(680, static_cast<int>(std::ceil(pill.x + pill.width)));
    const int py1 = std::min(320, static_cast<int>(std::ceil(pill.y + pill.height)));
    for (int y = py0; y < py1; ++y) {
        for (int x = px0; x < px1; ++x) {
            const auto p = canvas.pixel_at(x, y);
            if (p.r == 239 && p.g == 236 && p.b == 228) {
                ++pill_bg_pixels;
            }
        }
    }
    CHECK(pill_bg_pixels > 40u);
}

TEST(Md2_CheckedTasks, DimmingAndStrikethroughCascadeStopsAtSiblingAndRestoresOnUncheck) {
    const Theme& theme = default_win98_theme();
    CHECK_EQ(theme.palette.text_checked, RGB(122, 122, 122));
    CHECK_EQ(theme.palette.hyperlink_checked, RGB(110, 127, 168));

    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    std::string md =
        "- [x] Done parent [DimLink](https://dim.example)\n"
        "  - Nested bullet child\n"
        "  - [ ] Nested unchecked child\n"
        "\n"
        "  Nested continuation paragraph\n"
        "\n"
        "  ```cpp\n"
        "  int nested = 1;\n"
        "  ```\n"
        "\n"
        "- [ ] Active sibling [BrightLink](https://bright.example)\n"
        "  - Active child bullet\n"
        "\n"
        "Top paragraph after list.\n";

    const ParsedDocument doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 8u);

    const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, md, 620.0f);
    REQUIRE(layout.blocks.size() == 8u);

    // Blocks 0..4 belong to checked parent subtree -> ALL dimmed.
    CHECK(layout.blocks[0].dimmed);  // - [x] Done parent
    CHECK(layout.blocks[1].dimmed);  //   - Nested bullet child
    CHECK(layout.blocks[2].dimmed);  //   - [ ] Nested unchecked child
    CHECK(layout.blocks[3].dimmed);  //   Nested continuation paragraph
    CHECK(layout.blocks[4].dimmed);  //   Nested code block

    // Blocks 5..7 are sibling & top-level -> NOT dimmed.
    CHECK(!layout.blocks[5].dimmed);  // - [ ] Active sibling
    CHECK(!layout.blocks[6].dimmed);  //   - Active child bullet
    CHECK(!layout.blocks[7].dimmed);  // Top paragraph after list

    // Strikethrough applied to checked parent AND descendant ListItems, NOT sibling ListItems.
    auto check_strike = [](IDWriteTextLayout* tl) -> bool {
        if (tl == nullptr) {
            return false;
        }
        BOOL st = FALSE;
        return SUCCEEDED(tl->GetStrikethrough(0u, &st, nullptr)) && st != FALSE;
    };
    CHECK(check_strike(layout.blocks[0].text_layout.get()));
    CHECK(check_strike(layout.blocks[1].text_layout.get()));
    CHECK(check_strike(layout.blocks[2].text_layout.get()));
    CHECK(!check_strike(layout.blocks[5].text_layout.get()));
    CHECK(!check_strike(layout.blocks[6].text_layout.get()));

    // Offscreen grayscale DIB: dimmed rows have muted ink/links (zero near-black or #0000EE);
    // active sibling has dark primary ink and full #0000EE link blue.
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    constexpr int kW = 620;
    constexpr int kH = 480;
    OffscreenBgraCanvas canvas(kW, kH);
    REQUIRE(canvas.valid());
    const RECT bind_rc{0, 0, kW, kH};
    REQUIRE(SUCCEEDED(rt->BindDC(canvas.dc.get(), &bind_rc)));

    rt->BeginDraw();
    renderer.render(rt.get(), layout,
                    RectDip{0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)}, 0.0f);
    REQUIRE(SUCCEEDED(rt->EndDraw()));
    ::GdiFlush();

    auto inspect_band = [&](const RectDip& b,
                            std::size_t& near_black,
                            std::size_t& bright_blue,
                            std::size_t& muted_blue,
                            std::size_t& muted_gray) {
        near_black = 0;
        bright_blue = 0;
        muted_blue = 0;
        muted_gray = 0;
        const int y0 = std::max(0, static_cast<int>(std::floor(b.y)));
        const int y1 = std::min(kH, static_cast<int>(std::ceil(b.y + b.height)));
        const int x0 = std::max(0, static_cast<int>(std::floor(b.x)));
        const int x1 = std::min(kW, static_cast<int>(std::ceil(b.x + b.width)));
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const auto p = canvas.pixel_at(x, y);
                if (p.r < 50 && p.g < 50 && p.b < 50) {
                    ++near_black;
                }
                if (p.b >= 180 && p.r < 50 && p.g < 50) {
                    ++bright_blue;
                }
                if (p.b > p.r + 25 && p.r >= 90 && p.r <= 170) {
                    ++muted_blue;
                }
                if (p.r >= 100 && p.r <= 160 && std::abs(int(p.r) - int(p.g)) <= 5 &&
                    std::abs(int(p.g) - int(p.b)) <= 5) {
                    ++muted_gray;
                }
            }
        }
    };

    std::size_t dim_black = 0, dim_bright_blue = 0, dim_muted_blue = 0, dim_gray = 0;
    inspect_band(layout.blocks[0].bounds, dim_black, dim_bright_blue, dim_muted_blue, dim_gray);
    CHECK_EQ(dim_black, std::size_t{0});
    CHECK_EQ(dim_bright_blue, std::size_t{0});
    CHECK(dim_muted_blue > 10u);
    CHECK(dim_gray > 40u);

    std::size_t act_black = 0, act_bright_blue = 0, act_muted_blue = 0, act_gray = 0;
    inspect_band(layout.blocks[5].bounds, act_black, act_bright_blue, act_muted_blue, act_gray);
    CHECK(act_black > 40u);
    CHECK(act_bright_blue > 15u);

    // Uncheck parent task -> full contrast and non-strikethrough restored immediately.
    REQUIRE(!doc.checkboxes.empty());
    REQUIRE(patch_task_checkbox(md, doc.checkboxes[0].mark_offset));
    const ParsedDocument doc_unchecked = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc_unchecked.ok);
    const ViewLayout layout_unchecked =
        renderer.build_layout(doc_unchecked, NoteFormat::Markdown, md, 620.0f);
    REQUIRE(layout_unchecked.blocks.size() == 8u);
    for (std::size_t i = 0; i < 8u; ++i) {
        CHECK(!layout_unchecked.blocks[i].dimmed);
    }
    CHECK(!check_strike(layout_unchecked.blocks[0].text_layout.get()));
    CHECK(!check_strike(layout_unchecked.blocks[1].text_layout.get()));
    CHECK(!check_strike(layout_unchecked.blocks[2].text_layout.get()));
}

TEST(Md2_CodeCopy, HeaderGeometryHitTestScrollAndCopiedVisualFeedback) {
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &default_win98_theme());

    constexpr std::string_view kMd =
        "# Code Demo\n\n"
        "```cpp\n"
        "int main() {\n"
        "    return 0;\n"
        "}\n"
        "```\n\n"
        "Paragraph between code blocks.\n\n"
        "```\n"
        "plain fenced block\n"
        "```\n";
    const ParsedDocument doc = parse_markdown(kMd, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 520.0f);
    REQUIRE(layout.code_copy_targets.size() == 2u);

    for (const CodeCopyHitTarget& target : layout.code_copy_targets) {
        REQUIRE(target.block_index < layout.blocks.size());
        const LaidOutBlock& blk = layout.blocks[target.block_index];
        CHECK_EQ(blk.kind, BlockKind::CodeBlock);
        CHECK(target.rect == blk.copy_btn_rect);
        CHECK(!blk.code_header_rect.empty());
        CHECK(!blk.copy_btn_rect.empty());

        // Copy button stays strictly inside header & well and ABOVE code lines!
        CHECK(blk.copy_btn_rect.x >= blk.well_rect.x);
        CHECK(blk.copy_btn_rect.x + blk.copy_btn_rect.width <=
              blk.well_rect.x + blk.well_rect.width + 0.01f);
        CHECK(blk.copy_btn_rect.y >= blk.well_rect.y);
        CHECK(blk.copy_btn_rect.y + blk.copy_btn_rect.height <= blk.text_origin_y);
        CHECK(blk.code_header_rect.y + blk.code_header_rect.height <= blk.text_origin_y);
    }

    // Hit-test at scroll_y = 0 and scroll_y > 0.
    const CodeCopyHitTarget& t0 = layout.code_copy_targets[0];
    const CodeCopyHitTarget& t1 = layout.code_copy_targets[1];
    const float cx0 = t0.rect.x + t0.rect.width * 0.5f;
    const float cy0 = t0.rect.y + t0.rect.height * 0.5f;
    const auto hit0 = hit_test_code_copy(layout, cx0, cy0, 0.0f);
    REQUIRE(hit0.has_value());
    CHECK_EQ(*hit0, t0.block_index);

    // Miss outside button.
    CHECK(!hit_test_code_copy(layout, t0.rect.x - 4.0f, cy0, 0.0f).has_value());
    CHECK(!hit_test_code_copy(layout, cx0, t0.rect.y + t0.rect.height + 10.0f, 0.0f).has_value());

    // Scrolled hit on second code block.
    const float scroll_y = 65.0f;
    const float cx1 = t1.rect.x + t1.rect.width * 0.5f;
    const float cy1_vp = (t1.rect.y + t1.rect.height * 0.5f) - scroll_y;
    const auto hit1 = hit_test_code_copy(layout, cx1, cy1_vp, scroll_y);
    REQUIRE(hit1.has_value());
    CHECK_EQ(*hit1, t1.block_index);

    // Non-finite coords fail safely.
    const float nan_v = std::numeric_limits<float>::quiet_NaN();
    const float inf_v = std::numeric_limits<float>::infinity();
    CHECK(!hit_test_code_copy(layout, nan_v, cy0, 0.0f).has_value());
    CHECK(!hit_test_code_copy(layout, cx0, inf_v, 0.0f).has_value());
    CHECK(!hit_test_code_copy(layout, cx0, cy0, nan_v).has_value());

    // Render "Copy" vs "Copied!" on offscreen DIB and confirm pixel diff inside copy_btn_rect.
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    constexpr int kW = 520;
    constexpr int kH = 320;
    const RECT bind_rc{0, 0, kW, kH};
    const RectDip vp{0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)};

    OffscreenBgraCanvas canvas_normal(kW, kH);
    OffscreenBgraCanvas canvas_copied(kW, kH);
    REQUIRE(canvas_normal.valid());
    REQUIRE(canvas_copied.valid());

    REQUIRE(SUCCEEDED(rt->BindDC(canvas_normal.dc.get(), &bind_rc)));
    rt->BeginDraw();
    renderer.render(rt.get(), layout, vp, 0.0f, std::nullopt);
    REQUIRE(SUCCEEDED(rt->EndDraw()));

    REQUIRE(SUCCEEDED(rt->BindDC(canvas_copied.dc.get(), &bind_rc)));
    rt->BeginDraw();
    renderer.render(rt.get(), layout, vp, 0.0f, t0.block_index);
    REQUIRE(SUCCEEDED(rt->EndDraw()));
    ::GdiFlush();

    std::size_t diff_pixels = 0;
    const int bx0 = std::max(0, static_cast<int>(std::floor(t0.rect.x)));
    const int by0 = std::max(0, static_cast<int>(std::floor(t0.rect.y)));
    const int bx1 = std::min(kW, static_cast<int>(std::ceil(t0.rect.x + t0.rect.width)));
    const int by1 = std::min(kH, static_cast<int>(std::ceil(t0.rect.y + t0.rect.height)));
    for (int y = by0; y < by1; ++y) {
        for (int x = bx0; x < bx1; ++x) {
            const auto a = canvas_normal.pixel_at(x, y);
            const auto b = canvas_copied.pixel_at(x, y);
            if (a.r != b.r || a.g != b.g || a.b != b.b) {
                ++diff_pixels;
            }
        }
    }
    CHECK(diff_pixels > 25u);
}

TEST(Md2_CodeCopy, NotePaneViewCopyCallbackLockModesCursorTooltipAndTimerReset) {
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    ScopedHiddenWindow host(L"Md2CopyPane");
    REQUIRE(host.valid());

    NoteStore store{};
    const NoteId n1 = store.create_temporary_note();
    const NoteId n2 = store.create_temporary_note();
    REQUIRE(n1 != pin_notes::core::kInvalidNoteId);
    REQUIRE(n2 != pin_notes::core::kInvalidNoteId);

    constexpr std::string_view kBody1 =
        "# Snippet\n\n"
        "```powershell\n"
        "Write-Output 'hello'\n"
        "Get-Date\n"
        "```\n";
    REQUIRE(store.update_body(n1, kBody1));
    REQUIRE(store.update_body(n2, "Other note\n"));

    NotePaneView pane{};
    REQUIRE(pane.create(host.hwnd(), dwrite.get(), &fonts, &default_win98_theme(), 1.0f));

    std::vector<std::string> copied_payloads;
    NotePaneCallbacks cbs{};
    cbs.on_copy_code = [&](std::string_view utf8_text) -> bool {
        copied_payloads.emplace_back(utf8_text);
        return true;
    };
    pane.set_callbacks(std::move(cbs));
    pane.bind_note(store, n1);
    (void)pane.update_layout(store, RectDip{0.0f, 0.0f, 540.0f, 420.0f}, RectDip{}, false, 1.0f);

    REQUIRE(pane.view_layout().code_copy_targets.size() == 1u);
    const CodeCopyHitTarget& target = pane.view_layout().code_copy_targets[0];

    // Convert viewport-local DIP button center into parent client pixels.
    // Middle panel inner inset is 2px border + 28px header = top 30px, left 2px.
    const int click_x = 2 + static_cast<int>(std::lround(target.rect.x + target.rect.width * 0.5f));
    const int click_y =
        30 + static_cast<int>(std::lround(target.rect.y + target.rect.height * 0.5f));

    // Hover cursor & tooltip before clicking.
    CHECK(pane.wants_hand_cursor(store, click_x, click_y));
    const auto tip = pane.hit_test_tooltip(store, click_x, click_y);
    REQUIRE(tip.has_value());
    CHECK(tip->text == L"Copy code");

    // 1. Click in Unlocked mode -> copies exact code_text and activates copied feedback.
    CHECK(pane.handle_lbutton_down(store, click_x, click_y));
    REQUIRE(copied_payloads.size() == 1u);
    CHECK_EQ(copied_payloads[0], std::string("Write-Output 'hello'\nGet-Date\n"));
    const auto copied_idx = pane.copied_code_block_index();
    REQUIRE(copied_idx.has_value());
    CHECK_EQ(*copied_idx, target.block_index);

    // Unrelated timer ID is ignored; kCodeCopyFeedbackTimerId resets feedback cleanly.
    CHECK(!pane.handle_timer(9999u));
    CHECK(pane.copied_code_block_index().has_value());
    CHECK(pane.handle_timer(NotePaneView::kCodeCopyFeedbackTimerId));
    CHECK(!pane.copied_code_block_index().has_value());

    // 2. Works in ViewOnly AND ReadOnly lock modes!
    REQUIRE(store.set_lock_mode(n1, NoteLockMode::ViewOnly));
    pane.bind_note(store, n1);
    (void)pane.update_layout(store, RectDip{0.0f, 0.0f, 540.0f, 420.0f}, RectDip{}, false, 1.0f);
    CHECK(pane.handle_lbutton_down(store, click_x, click_y));
    CHECK_EQ(copied_payloads.size(), std::size_t{2});
    CHECK(pane.copied_code_block_index().has_value());
    CHECK(pane.handle_timer(NotePaneView::kCodeCopyFeedbackTimerId));

    REQUIRE(store.set_lock_mode(n1, NoteLockMode::ReadOnly));
    pane.bind_note(store, n1);
    (void)pane.update_layout(store, RectDip{0.0f, 0.0f, 540.0f, 420.0f}, RectDip{}, false, 1.0f);
    CHECK(pane.wants_hand_cursor(store, click_x, click_y));
    CHECK(pane.handle_lbutton_down(store, click_x, click_y));
    CHECK_EQ(copied_payloads.size(), std::size_t{3});
    CHECK(pane.copied_code_block_index().has_value());

    // 3. Switching notes clears copied feedback state immediately.
    pane.bind_note(store, n2);
    CHECK(!pane.copied_code_block_index().has_value());

    pane.destroy();
}

TEST(Md2_CodeCopy, MainWindowAndPopOutWindowWireCodeCopyTimerCleanly) {
    AppCoordinator coord(make_sandboxed_services());
    REQUIRE(coord.init_graphics());

    const NoteId nid = coord.store().create_temporary_note();
    REQUIRE(nid != pin_notes::core::kInvalidNoteId);
    REQUIRE(coord.store().update_body(nid, "```json\n{\"k\": 1}\n```\n"));

    HINSTANCE hinst = ::GetModuleHandleW(nullptr);

    MainWindow main_win(coord);
    REQUIRE(main_win.create(hinst, 0u, false));
    main_win.select_note(nid);

    std::string main_copied;
    {
        NotePaneCallbacks cbs{};
        cbs.on_copy_code = [&](std::string_view text) {
            main_copied.assign(text);
            return true;
        };
        main_win.note_pane().set_callbacks(std::move(cbs));
        main_win.note_pane().bind_note(coord.store(), nid);
    }

    // Paint once to guarantee ViewLayout is built on MainWindow.
    {
        OffscreenBgraCanvas dib(960, 620);
        REQUIRE(dib.valid());
        main_win.paint_to_dc(dib.dc.get());
    }

    REQUIRE(main_win.note_pane().view_layout().code_copy_targets.size() == 1u);
    {
        const auto& t = main_win.note_pane().view_layout().code_copy_targets[0];
        // Locate click using MainWindow's NotePaneView layout via paint/hit-test on note_pane directly.
        const auto win_layout = pin_notes::ui::compute_win98_main_layout(
            pin_notes::core::SizeDip{960.0f, 620.0f}, NoteFormat::Markdown,
            pin_notes::core::ChaptersVisibility::Expanded, false,
            main_win.is_left_panel_collapsed(),
            static_cast<float>(main_win.left_panel_width_dip()),
            static_cast<float>(main_win.chapters_panel_width_dip()));
        // Query actual client size to compute exact pixel offset.
        RECT cr{};
        REQUIRE(::GetClientRect(main_win.hwnd(), &cr) != FALSE);
        const float scale = static_cast<float>(::GetDpiForWindow(main_win.hwnd())) / 96.0f;
        const auto actual_layout = pin_notes::ui::compute_win98_main_layout(
            pin_notes::core::SizeDip{static_cast<float>(cr.right - cr.left) / scale,
                                     static_cast<float>(cr.bottom - cr.top) / scale},
            NoteFormat::Markdown,
            main_win.note_pane().chapters_collapsed()
                ? pin_notes::core::ChaptersVisibility::Collapsed
                : pin_notes::core::ChaptersVisibility::Expanded,
            ::IsZoomed(main_win.hwnd()) != FALSE,
            main_win.is_left_panel_collapsed(),
            static_cast<float>(main_win.left_panel_width_dip()),
            static_cast<float>(main_win.chapters_panel_width_dip()));
        (void)win_layout;
        const RECT mid_px = pin_notes::ui::to_win_rect(actual_layout.middle_panel, scale);
        const int view_left = mid_px.left + 2;
        const int view_top = mid_px.top + 2 + pin_notes::ui::dip_to_px(28.0f, scale);
        const int cx = view_left + pin_notes::ui::dip_to_px(t.rect.x + t.rect.width * 0.5f, scale);
        const int cy = view_top + pin_notes::ui::dip_to_px(t.rect.y + t.rect.height * 0.5f, scale);
        CHECK(main_win.note_pane().handle_lbutton_down(coord.store(), cx, cy));
        CHECK_EQ(main_copied, std::string("{\"k\": 1}\n"));
        CHECK(main_win.note_pane().copied_code_block_index().has_value());

        // WM_TIMER on MainWindow resets copied feedback via NotePaneView::handle_timer.
        ::SendMessageW(main_win.hwnd(), WM_TIMER, NotePaneView::kCodeCopyFeedbackTimerId, 0);
        CHECK(!main_win.note_pane().copied_code_block_index().has_value());
    }

    // PopOutWindow WM_TIMER wiring.
    PopOutWindow pop_win(coord);
    REQUIRE(pop_win.create(hinst, nid, nullptr, false));
    std::string pop_copied;
    {
        NotePaneCallbacks cbs{};
        cbs.on_copy_code = [&](std::string_view text) {
            pop_copied.assign(text);
            return true;
        };
        pop_win.note_pane().set_callbacks(std::move(cbs));
    }
    {
        OffscreenBgraCanvas dib(520, 480);
        REQUIRE(dib.valid());
        pop_win.paint_to_dc(dib.dc.get());
    }
    REQUIRE(pop_win.note_pane().view_layout().code_copy_targets.size() == 1u);
    {
        const auto& t = pop_win.note_pane().view_layout().code_copy_targets[0];
        RECT cr{};
        REQUIRE(::GetClientRect(pop_win.hwnd(), &cr) != FALSE);
        const float scale = static_cast<float>(::GetDpiForWindow(pop_win.hwnd())) / 96.0f;
        const auto actual_layout = pin_notes::ui::compute_win98_popout_layout(
            pin_notes::core::SizeDip{static_cast<float>(cr.right - cr.left) / scale,
                                     static_cast<float>(cr.bottom - cr.top) / scale},
            NoteFormat::Markdown,
            pop_win.note_pane().chapters_collapsed()
                ? pin_notes::core::ChaptersVisibility::Collapsed
                : pin_notes::core::ChaptersVisibility::Expanded,
            ::IsZoomed(pop_win.hwnd()) != FALSE,
            static_cast<float>(pop_win.chapters_panel_width_dip()));
        const RECT mid_px = pin_notes::ui::to_win_rect(actual_layout.middle_panel, scale);
        const int view_left = mid_px.left + 2;
        const int view_top = mid_px.top + 2 + pin_notes::ui::dip_to_px(28.0f, scale);
        const int cx = view_left + pin_notes::ui::dip_to_px(t.rect.x + t.rect.width * 0.5f, scale);
        const int cy = view_top + pin_notes::ui::dip_to_px(t.rect.y + t.rect.height * 0.5f, scale);
        CHECK(pop_win.note_pane().handle_lbutton_down(coord.store(), cx, cy));
        CHECK_EQ(pop_copied, std::string("{\"k\": 1}\n"));
        CHECK(pop_win.note_pane().copied_code_block_index().has_value());

        ::SendMessageW(pop_win.hwnd(), WM_TIMER, NotePaneView::kCodeCopyFeedbackTimerId, 0);
        CHECK(!pop_win.note_pane().copied_code_block_index().has_value());
    }

    pop_win.destroy();
    main_win.destroy();
}
