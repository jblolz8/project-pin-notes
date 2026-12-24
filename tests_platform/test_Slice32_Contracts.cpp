#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteTypes.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MarkdownRenderer.hpp"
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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace core = pin_notes::core;
namespace platform = pin_notes::platform;
namespace test_platform = pin_notes::test_platform;
namespace ui = pin_notes::ui;

struct Rgb {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
};

platform::UniqueComPtr<ID2D1Factory> create_d2d_factory() noexcept {
    platform::UniqueComPtr<ID2D1Factory> factory{};
    const HRESULT hr = ::D2D1CreateFactory(
        D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, factory.put_void());
    if (FAILED(hr) || !factory) {
        return {};
    }
    return factory;
}

class OffscreenBgraCanvas {
public:
    OffscreenBgraCanvas(int width, int height) noexcept {
        if (width <= 0 || height <= 0) {
            return;
        }
        platform::UniqueMemoryDc dc(::CreateCompatibleDC(nullptr));
        if (!dc) {
            return;
        }

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width;
        bmi.bmiHeader.biHeight = -height;  // Top-down 32bpp BGRA DIB.
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        platform::UniqueGdiObject<HBITMAP> bmp(
            ::CreateDIBSection(dc.get(), &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
        if (!bmp || bits == nullptr) {
            return;
        }

        HGDIOBJ prev = ::SelectObject(dc.get(), bmp.get());
        if (prev == nullptr || prev == HGDI_ERROR) {
            return;
        }

        dc_ = std::move(dc);
        bitmap_ = std::move(bmp);
        old_bmp_ = prev;
        bits_ = bits;
        width_ = width;
        height_ = height;
    }

    ~OffscreenBgraCanvas() noexcept {
        if (dc_ && old_bmp_ != nullptr) {
            ::SelectObject(dc_.get(), old_bmp_);
            old_bmp_ = nullptr;
        }
    }

    OffscreenBgraCanvas(const OffscreenBgraCanvas&) = delete;
    OffscreenBgraCanvas& operator=(const OffscreenBgraCanvas&) = delete;
    OffscreenBgraCanvas(OffscreenBgraCanvas&&) = delete;
    OffscreenBgraCanvas& operator=(OffscreenBgraCanvas&&) = delete;

    bool valid() const noexcept {
        return dc_ && bitmap_ && bits_ != nullptr && width_ > 0 && height_ > 0;
    }

    HDC dc() const noexcept { return dc_.get(); }
    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }

    Rgb pixel_at(int x, int y) const noexcept {
        if (!valid() || x < 0 || y < 0 || x >= width_ || y >= height_) {
            return Rgb{};
        }
        const auto* bytes = static_cast<const std::uint8_t*>(bits_);
        const std::size_t idx =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
             static_cast<std::size_t>(x)) *
            4u;
        return Rgb{bytes[idx + 2u], bytes[idx + 1u], bytes[idx + 0u]};
    }

private:
    platform::UniqueMemoryDc dc_{};
    platform::UniqueGdiObject<HBITMAP> bitmap_{};
    HGDIOBJ old_bmp_ = nullptr;
    void* bits_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

std::wstring query_family_name(IDWriteTextLayout* layout, UINT32 pos) {
    if (layout == nullptr) {
        return {};
    }
    UINT32 len = 0;
    if (FAILED(layout->GetFontFamilyNameLength(pos, &len, nullptr)) || len == 0u) {
        return {};
    }
    std::wstring name(static_cast<std::size_t>(len) + 1u, L'\0');
    if (FAILED(layout->GetFontFamilyName(pos, name.data(), len + 1u, nullptr))) {
        return {};
    }
    name.resize(static_cast<std::size_t>(len));
    return name;
}

float query_font_size(IDWriteTextLayout* layout, UINT32 pos) noexcept {
    if (layout == nullptr) {
        return 0.0f;
    }
    float size = 0.0f;
    if (FAILED(layout->GetFontSize(pos, &size, nullptr))) {
        return 0.0f;
    }
    return size;
}

bool block_has_plain_text(const core::RenderBlock& block, std::string_view expected) noexcept {
    std::size_t pos = 0u;
    for (const core::InlineSpan& span : block.inlines) {
        if (pos + span.text.size() > expected.size()) {
            return false;
        }
        if (expected.compare(pos, span.text.size(), span.text) != 0) {
            return false;
        }
        pos += span.text.size();
    }
    return pos == expected.size();
}

const ui::LaidOutBlock* find_block_by_text(const core::ParsedDocument& doc,
                                           const ui::ViewLayout& layout,
                                           core::BlockKind kind,
                                           std::string_view expected_text) noexcept {
    const std::size_t count = std::min(doc.blocks.size(), layout.blocks.size());
    for (std::size_t i = 0u; i < count; ++i) {
        if (doc.blocks[i].kind == kind && block_has_plain_text(doc.blocks[i], expected_text)) {
            return &layout.blocks[i];
        }
    }
    return nullptr;
}

}  // namespace

TEST(Slice32_Contracts, BuildLayout_AppliesExactUtf16StylesCombinedFlagsHeadingsAndCodeWell) {
    // Arrange
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(dwrite.get() != nullptr);

    ui::FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));

    const ui::Theme& theme = ui::default_win98_theme();
    ui::MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    constexpr std::string_view kMd =
        "# H1\n"
        "## H2\n"
        "### H3\n"
        "#### H4\n"
        "##### H5\n"
        "###### H6\n"
        "\n"
        "\xF0\x9F\x9A\x80\xC3\xA9 **B** *I* ~~S~~ `C` [L](https://example.com) ***BI***\n"
        "\n"
        "```cpp\n"
        "int x = 1;\n"
        "```\n"
        "\n"
        "---\n";

    // Act
    const core::ParsedDocument doc = core::parse_markdown(kMd, core::NoteFormat::Markdown);
    REQUIRE(doc.ok);
    const ui::ViewLayout layout =
        renderer.build_layout(doc, core::NoteFormat::Markdown, kMd, 640.0f);

    // Assert: headings 1..6
    REQUIRE(layout.blocks.size() == doc.blocks.size());
    REQUIRE(doc.headings.size() == 6u);
    REQUIRE(layout.heading_y_offsets.size() == 6u);

    for (std::size_t i = 0u; i < 6u; ++i) {
        const int expected_level = static_cast<int>(i + 1u);
        const core::ChapterHeading& heading = doc.headings[i];
        CHECK_EQ(static_cast<unsigned int>(heading.level),
                 static_cast<unsigned int>(expected_level));
        REQUIRE(heading.block_index < layout.blocks.size());

        const ui::LaidOutBlock& h_block = layout.blocks[heading.block_index];
        REQUIRE(h_block.text_layout.get() != nullptr);

        DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
        CHECK(SUCCEEDED(h_block.text_layout->GetFontWeight(0u, &weight, nullptr)));
        CHECK_EQ(weight, DWRITE_FONT_WEIGHT_BOLD);
        CHECK_EQ(query_font_size(h_block.text_layout.get(), 0u),
                 theme.typography.heading_dip(expected_level));
        CHECK_EQ(layout.heading_y_offsets[i], h_block.bounds.y);

        if (expected_level <= 2) {
            CHECK(!h_block.rule_rect.empty());
        } else {
            CHECK(h_block.rule_rect.empty());
        }
    }

    // Locate inline paragraph, code block, and horizontal rule.
    const ui::LaidOutBlock* para = nullptr;
    const ui::LaidOutBlock* code_block = nullptr;
    const ui::LaidOutBlock* hr_block = nullptr;
    for (const ui::LaidOutBlock& block : layout.blocks) {
        if (block.kind == core::BlockKind::Paragraph && para == nullptr) {
            para = &block;
        } else if (block.kind == core::BlockKind::CodeBlock && code_block == nullptr) {
            code_block = &block;
        } else if (block.kind == core::BlockKind::HorizontalRule && hr_block == nullptr) {
            hr_block = &block;
        }
    }

    // Assert: inline paragraph UTF-16 ranges after emoji surrogate pair + accented char.
    REQUIRE(para != nullptr);
    REQUIRE(para->text_layout.get() != nullptr);
    IDWriteTextLayout* p_layout = para->text_layout.get();

    // Pos 4: 'B' (Bold only)
    {
        DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_NORMAL;
        DWRITE_FONT_STYLE s = DWRITE_FONT_STYLE_ITALIC;
        BOOL strike = TRUE;
        BOOL underline = TRUE;
        CHECK(SUCCEEDED(p_layout->GetFontWeight(4u, &w, nullptr)));
        CHECK(SUCCEEDED(p_layout->GetFontStyle(4u, &s, nullptr)));
        CHECK(SUCCEEDED(p_layout->GetStrikethrough(4u, &strike, nullptr)));
        CHECK(SUCCEEDED(p_layout->GetUnderline(4u, &underline, nullptr)));
        CHECK_EQ(w, DWRITE_FONT_WEIGHT_BOLD);
        CHECK_EQ(s, DWRITE_FONT_STYLE_NORMAL);
        CHECK_EQ(strike, FALSE);
        CHECK_EQ(underline, FALSE);
    }

    // Pos 5: ' ' (plain sans gap)
    {
        DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_NORMAL;
        DWRITE_FONT_STYLE s = DWRITE_FONT_STYLE_ITALIC;
        BOOL strike = TRUE;
        BOOL underline = TRUE;
        CHECK(SUCCEEDED(p_layout->GetFontWeight(5u, &w, nullptr)));
        CHECK(SUCCEEDED(p_layout->GetFontStyle(5u, &s, nullptr)));
        CHECK(SUCCEEDED(p_layout->GetStrikethrough(5u, &strike, nullptr)));
        CHECK(SUCCEEDED(p_layout->GetUnderline(5u, &underline, nullptr)));
        CHECK_EQ(w, DWRITE_FONT_WEIGHT_MEDIUM);
        CHECK_EQ(s, DWRITE_FONT_STYLE_NORMAL);
        CHECK_EQ(strike, FALSE);
        CHECK_EQ(underline, FALSE);
        CHECK(query_family_name(p_layout, 5u) == fonts.sans_family_name());
    }

    // Pos 6: 'I' (Italic only)
    {
        DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_NORMAL;
        DWRITE_FONT_STYLE s = DWRITE_FONT_STYLE_NORMAL;
        CHECK(SUCCEEDED(p_layout->GetFontWeight(6u, &w, nullptr)));
        CHECK(SUCCEEDED(p_layout->GetFontStyle(6u, &s, nullptr)));
        CHECK_EQ(s, DWRITE_FONT_STYLE_ITALIC);
        CHECK_EQ(w, DWRITE_FONT_WEIGHT_MEDIUM);
    }

    // Pos 8: 'S' (Strikethrough)
    {
        BOOL strike = FALSE;
        CHECK(SUCCEEDED(p_layout->GetStrikethrough(8u, &strike, nullptr)));
        CHECK(strike != FALSE);
    }

    // Pos 10..12: '\u00A0C\u00A0' (Inline code wrapped in bundled IBM Plex Sans NBSP padding at 14 DIP)
    {
        CHECK(query_family_name(p_layout, 10u) == fonts.sans_family_name());
        CHECK(query_family_name(p_layout, 11u) == fonts.mono_family_name());
        CHECK(query_family_name(p_layout, 12u) == fonts.sans_family_name());
        CHECK_EQ(query_font_size(p_layout, 10u), theme.typography.inline_code_dip);
        CHECK_EQ(query_font_size(p_layout, 11u), theme.typography.inline_code_dip);
        CHECK_EQ(query_font_size(p_layout, 12u), theme.typography.inline_code_dip);
        CHECK(!para->inline_code_rects.empty());
        for (const core::RectDip& r : para->inline_code_rects) {
            CHECK(!r.empty());
        }
    }

    // Pos 13: ' ' (restored to sans)
    CHECK(query_family_name(p_layout, 13u) == fonts.sans_family_name());

    // Pos 14: 'L' (Link underline + recorded link range)
    {
        BOOL underline = FALSE;
        CHECK(SUCCEEDED(p_layout->GetUnderline(14u, &underline, nullptr)));
        CHECK(underline != FALSE);

        bool found_link_range = false;
        for (const DWRITE_TEXT_RANGE& range : para->link_ranges) {
            if (range.startPosition == 14u && range.length == 1u) {
                found_link_range = true;
                break;
            }
        }
        CHECK(found_link_range);
    }

    // Pos 16: 'BI' (combined Bold + Italic)
    {
        DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_NORMAL;
        DWRITE_FONT_STYLE s = DWRITE_FONT_STYLE_NORMAL;
        CHECK(SUCCEEDED(p_layout->GetFontWeight(16u, &w, nullptr)));
        CHECK(SUCCEEDED(p_layout->GetFontStyle(16u, &s, nullptr)));
        CHECK_EQ(w, DWRITE_FONT_WEIGHT_BOLD);
        CHECK_EQ(s, DWRITE_FONT_STYLE_ITALIC);
    }

    // Assert: fenced CodeBlock well geometry and monospace font.
    REQUIRE(code_block != nullptr);
    REQUIRE(code_block->text_layout.get() != nullptr);
    CHECK(query_family_name(code_block->text_layout.get(), 0u) == fonts.mono_family_name());
    CHECK(query_font_size(code_block->text_layout.get(), 0u) >= 12.0f);
    CHECK(!code_block->well_rect.empty());
    CHECK(code_block->text_origin_x > code_block->well_rect.x);
    CHECK(code_block->text_origin_y > code_block->well_rect.y);

    // Assert: standalone HorizontalRule geometry inside bounds.
    REQUIRE(hr_block != nullptr);
    CHECK(!hr_block->rule_rect.empty());
    CHECK(hr_block->rule_rect.x >= hr_block->bounds.x);
    CHECK(hr_block->rule_rect.y >= hr_block->bounds.y);
    CHECK(hr_block->rule_rect.y + hr_block->rule_rect.height <=
          hr_block->bounds.y + hr_block->bounds.height);
}

TEST(Slice32_Contracts, CustomThemePaletteTypographyFloorAndSystemOnlyFontLoader) {
    // Arrange
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(dwrite.get() != nullptr);

    // Part A: System-only default-constructed FontLoader fallback.
    {
        ui::FontLoader sys_fonts{};
        CHECK(sys_fonts.dwrite_collection() == nullptr);

        ui::MarkdownRenderer sys_renderer(dwrite.get(), &sys_fonts, &ui::default_win98_theme());

        constexpr std::string_view kSysMd = "Body `code()`\n\n```\nblock\n```";
        const core::ParsedDocument sys_doc =
            core::parse_markdown(kSysMd, core::NoteFormat::Markdown);
        REQUIRE(sys_doc.ok);
        const ui::ViewLayout sys_layout =
            sys_renderer.build_layout(sys_doc, core::NoteFormat::Markdown, kSysMd, 500.0f);

        REQUIRE(sys_layout.blocks.size() == 2u);
        REQUIRE(sys_layout.blocks[0].text_layout.get() != nullptr);
        REQUIRE(sys_layout.blocks[1].text_layout.get() != nullptr);

        CHECK(query_family_name(sys_layout.blocks[0].text_layout.get(), 0u) == L"Segoe UI");
        CHECK(query_font_size(sys_layout.blocks[0].text_layout.get(), 0u) >= 12.0f);
        CHECK(query_family_name(sys_layout.blocks[0].text_layout.get(), 6u) == L"Consolas");
        CHECK_EQ(query_font_size(sys_layout.blocks[0].text_layout.get(), 6u),
                 ui::default_win98_theme().typography.inline_code_dip);
        CHECK(query_family_name(sys_layout.blocks[1].text_layout.get(), 0u) == L"Consolas");
        CHECK(query_font_size(sys_layout.blocks[1].text_layout.get(), 0u) >= 12.0f);

        constexpr std::string_view kPlain = "plain";
        const core::ParsedDocument plain_doc =
            core::parse_markdown(kPlain, core::NoteFormat::PlainText);
        REQUIRE(plain_doc.ok);
        const ui::ViewLayout plain_layout =
            sys_renderer.build_layout(plain_doc, core::NoteFormat::PlainText, kPlain, 500.0f);

        REQUIRE(plain_layout.blocks.size() == 1u);
        REQUIRE(plain_layout.blocks[0].text_layout.get() != nullptr);
        CHECK(query_family_name(plain_layout.blocks[0].text_layout.get(), 0u) == L"Consolas");
        CHECK(query_font_size(plain_layout.blocks[0].text_layout.get(), 0u) >= 12.0f);
    }

    // Part B: Custom Theme sub-floor clamp, base body bump to 24 DIP, and custom palette render.
    ui::FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));

    ui::Theme custom = ui::default_win98_theme();
    custom.typography.base_body_dip = 10.0f;
    custom.typography.code_dip = 12.0f;
    custom.typography.inline_code_dip = 10.0f;
    custom.typography.heading_dips = {24.0f, 20.0f, 18.0f, 17.0f, 16.0f, 10.0f};
    custom.palette.surface = RGB(248, 240, 224);
    custom.palette.code_well_bg = RGB(220, 235, 250);
    custom.palette.hyperlink = RGB(0, 140, 0);
    custom.palette.checkbox_check = RGB(210, 0, 0);
    custom.palette.text_checked = RGB(210, 0, 0);

    ui::MarkdownRenderer custom_renderer(dwrite.get(), &fonts, &custom);

    constexpr std::string_view kCustomMd =
        "###### H6\n\n"
        "Body `code` [GreenLink](https://example.com)\n\n"
        "- [x] Done\n\n"
        "```\nblk\n```\n";
    constexpr std::string_view kPlain = "plain";
    constexpr float kCanvasWidthDip = 520.0f;
    constexpr int kCanvasWidthPx = 520;
    constexpr int kCanvasHeightPx = 420;

    const core::ParsedDocument custom_doc =
        core::parse_markdown(kCustomMd, core::NoteFormat::Markdown);
    REQUIRE(custom_doc.ok);
    const core::ParsedDocument plain_doc =
        core::parse_markdown(kPlain, core::NoteFormat::PlainText);
    REQUIRE(plain_doc.ok);

    // Sub-floor clamp at default FontLoader base body size (16 DIP).
    {
        const ui::ViewLayout layout_16 =
            custom_renderer.build_layout(custom_doc, core::NoteFormat::Markdown, kCustomMd,
                                         kCanvasWidthDip);
        const ui::ViewLayout plain_16 =
            custom_renderer.build_layout(plain_doc, core::NoteFormat::PlainText, kPlain,
                                         kCanvasWidthDip);

        REQUIRE(layout_16.blocks.size() == 4u);
        REQUIRE(layout_16.blocks[0].text_layout.get() != nullptr);
        REQUIRE(layout_16.blocks[1].text_layout.get() != nullptr);
        REQUIRE(layout_16.blocks[3].text_layout.get() != nullptr);
        REQUIRE(plain_16.blocks.size() == 1u);
        REQUIRE(plain_16.blocks[0].text_layout.get() != nullptr);

        CHECK(query_font_size(layout_16.blocks[0].text_layout.get(), 0u) >=
              ui::kMinBaseBodyFontDip);
        CHECK(query_font_size(layout_16.blocks[1].text_layout.get(), 0u) >=
              ui::kMinBaseBodyFontDip);
        CHECK(query_font_size(layout_16.blocks[1].text_layout.get(), 5u) >= 10.5f);
        CHECK(query_font_size(layout_16.blocks[3].text_layout.get(), 0u) >=
              ui::kMinBaseBodyFontDip);
        CHECK(query_font_size(plain_16.blocks[0].text_layout.get(), 0u) >=
              ui::kMinBaseBodyFontDip);
    }

    // Bump base body size to 24 DIP and verify propagation across all text roles.
    fonts.set_base_body_font_dip(24.0f);
    CHECK_EQ(fonts.base_body_font_dip(), 24.0f);

    const ui::ViewLayout layout_24 =
        custom_renderer.build_layout(custom_doc, core::NoteFormat::Markdown, kCustomMd,
                                     kCanvasWidthDip);
    const ui::ViewLayout plain_24 =
        custom_renderer.build_layout(plain_doc, core::NoteFormat::PlainText, kPlain,
                                     kCanvasWidthDip);

    REQUIRE(layout_24.blocks.size() == 4u);
    REQUIRE(layout_24.blocks[0].text_layout.get() != nullptr);
    REQUIRE(layout_24.blocks[1].text_layout.get() != nullptr);
    REQUIRE(layout_24.blocks[3].text_layout.get() != nullptr);
    REQUIRE(plain_24.blocks.size() == 1u);
    REQUIRE(plain_24.blocks[0].text_layout.get() != nullptr);

    CHECK_EQ(query_font_size(layout_24.blocks[0].text_layout.get(), 0u), 24.0f);
    CHECK_EQ(query_font_size(layout_24.blocks[1].text_layout.get(), 0u), 24.0f);
    CHECK_EQ(query_font_size(layout_24.blocks[1].text_layout.get(), 5u), 24.0f * 0.875f);
    CHECK_EQ(query_font_size(layout_24.blocks[3].text_layout.get(), 0u), 24.0f);
    CHECK_EQ(query_font_size(plain_24.blocks[0].text_layout.get(), 0u), 24.0f);

    // Render onto offscreen 520x420 BGRA canvas using grayscale text AA.
    auto d2d = create_d2d_factory();
    REQUIRE(d2d.get() != nullptr);
    auto rt = ui::create_dc_render_target(d2d.get());
    REQUIRE(rt.get() != nullptr);
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    OffscreenBgraCanvas canvas(kCanvasWidthPx, kCanvasHeightPx);
    REQUIRE(canvas.valid());

    const RECT bind_rc{0, 0, canvas.width(), canvas.height()};
    REQUIRE(SUCCEEDED(rt->BindDC(canvas.dc(), &bind_rc)));

    rt->BeginDraw();
    custom_renderer.render(
        rt.get(),
        layout_24,
        core::RectDip{0.0f, 0.0f, static_cast<float>(kCanvasWidthPx),
                      static_cast<float>(kCanvasHeightPx)},
        0.0f);
    REQUIRE(SUCCEEDED(rt->EndDraw()));
    ::GdiFlush();

    std::size_t surface_pixels = 0u;
    std::size_t code_well_pixels = 0u;
    std::size_t green_link_pixels = 0u;
    std::size_t blue_dominant_pixels = 0u;

    for (int y = 0; y < canvas.height(); ++y) {
        for (int x = 0; x < canvas.width(); ++x) {
            const Rgb p = canvas.pixel_at(x, y);
            const int r = static_cast<int>(p.r);
            const int g = static_cast<int>(p.g);
            const int b = static_cast<int>(p.b);

            if (p.r == 248u && p.g == 240u && p.b == 224u) {
                ++surface_pixels;
            }
            if (p.r == 220u && p.g == 235u && p.b == 250u) {
                ++code_well_pixels;
            }
            if (g > r + 60 && g > b + 60) {
                ++green_link_pixels;
            }
            if (b > r + 80 && b > g + 80) {
                ++blue_dominant_pixels;
            }
        }
    }

    const ui::LaidOutBlock& task_block = layout_24.blocks[2];
    REQUIRE(task_block.is_task && task_block.task_checked);
    REQUIRE(!task_block.checkbox_rect.empty());

    const int cb_x0 = std::max(0, static_cast<int>(std::floor(task_block.checkbox_rect.x)));
    const int cb_y0 = std::max(0, static_cast<int>(std::floor(task_block.checkbox_rect.y)));
    const int cb_x1 = std::min(
        canvas.width(),
        static_cast<int>(std::ceil(task_block.checkbox_rect.x + task_block.checkbox_rect.width)));
    const int cb_y1 = std::min(
        canvas.height(),
        static_cast<int>(std::ceil(task_block.checkbox_rect.y + task_block.checkbox_rect.height)));

    std::size_t red_check_pixels = 0u;
    for (int y = cb_y0; y < cb_y1; ++y) {
        for (int x = cb_x0; x < cb_x1; ++x) {
            const Rgb p = canvas.pixel_at(x, y);
            const int r = static_cast<int>(p.r);
            const int g = static_cast<int>(p.g);
            const int b = static_cast<int>(p.b);
            if (r > g + 100 && r > b + 100) {
                ++red_check_pixels;
            }
        }
    }

    CHECK(surface_pixels > 1000u);
    CHECK(code_well_pixels > 200u);
    CHECK(green_link_pixels > 20u);
    CHECK(red_check_pixels > 5u);
    CHECK_EQ(blue_dominant_pixels, 0u);
}

TEST(Slice32_Contracts, BuildLayout_NestedContainersPreserveIndentAlignmentAndHitTargets) {
    // Arrange
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(dwrite.get() != nullptr);

    ui::FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));

    ui::MarkdownRenderer renderer(dwrite.get(), &fonts, &ui::default_win98_theme());

    constexpr std::string_view kNestedMd =
        "Top\n"
        "\n"
        "- [ ] TopTask\n"
        "\n"
        "- L0\n"
        "  - L1\n"
        "    - L2\n"
        "\n"
        "3. Third\n"
        "4. Fourth\n"
        "\n"
        "- Outer\n"
        "\n"
        "  Continuation\n"
        "\n"
        "  ```\n"
        "  nested()\n"
        "  ```\n"
        "\n"
        "  > NestedQuote\n"
        "\n"
        "> # QuotedHeading\n"
        ">\n"
        "> - [ ] QuotedTask\n"
        ">\n"
        "> ---\n";

    // Act
    const core::ParsedDocument doc = core::parse_markdown(kNestedMd, core::NoteFormat::Markdown);
    REQUIRE(doc.ok);
    const ui::ViewLayout layout =
        renderer.build_layout(doc, core::NoteFormat::Markdown, kNestedMd, 640.0f);

    // Assert
    REQUIRE(layout.blocks.size() == doc.blocks.size());

    const ui::LaidOutBlock* top =
        find_block_by_text(doc, layout, core::BlockKind::Paragraph, "Top");
    const ui::LaidOutBlock* top_task =
        find_block_by_text(doc, layout, core::BlockKind::ListItem, "TopTask");
    const ui::LaidOutBlock* l0 =
        find_block_by_text(doc, layout, core::BlockKind::ListItem, "L0");
    const ui::LaidOutBlock* l1 =
        find_block_by_text(doc, layout, core::BlockKind::ListItem, "L1");
    const ui::LaidOutBlock* l2 =
        find_block_by_text(doc, layout, core::BlockKind::ListItem, "L2");
    const ui::LaidOutBlock* third =
        find_block_by_text(doc, layout, core::BlockKind::ListItem, "Third");
    const ui::LaidOutBlock* fourth =
        find_block_by_text(doc, layout, core::BlockKind::ListItem, "Fourth");
    const ui::LaidOutBlock* continuation =
        find_block_by_text(doc, layout, core::BlockKind::Paragraph, "Continuation");
    const ui::LaidOutBlock* nested_quote =
        find_block_by_text(doc, layout, core::BlockKind::Paragraph, "NestedQuote");
    const ui::LaidOutBlock* quoted_heading =
        find_block_by_text(doc, layout, core::BlockKind::Heading, "QuotedHeading");
    const ui::LaidOutBlock* quoted_task =
        find_block_by_text(doc, layout, core::BlockKind::ListItem, "QuotedTask");

    const ui::LaidOutBlock* nested_code = nullptr;
    const ui::LaidOutBlock* quoted_hr = nullptr;
    for (std::size_t i = 0u; i < doc.blocks.size(); ++i) {
        if (doc.blocks[i].kind == core::BlockKind::CodeBlock &&
            doc.blocks[i].code_text.find("nested()") != std::string::npos) {
            nested_code = &layout.blocks[i];
        } else if (doc.blocks[i].kind == core::BlockKind::HorizontalRule &&
                   doc.blocks[i].quote_depth == 1u) {
            quoted_hr = &layout.blocks[i];
        }
    }

    REQUIRE(top != nullptr);
    REQUIRE(top_task != nullptr);
    REQUIRE(l0 != nullptr);
    REQUIRE(l1 != nullptr);
    REQUIRE(l2 != nullptr);
    REQUIRE(third != nullptr);
    REQUIRE(fourth != nullptr);
    REQUIRE(continuation != nullptr);
    REQUIRE(nested_code != nullptr);
    REQUIRE(nested_quote != nullptr);
    REQUIRE(quoted_heading != nullptr);
    REQUIRE(quoted_task != nullptr);
    REQUIRE(quoted_hr != nullptr);

    // Unordered nested list items: depths 0, 1, 2 with markers and strictly increasing indent.
    CHECK_EQ(l0->list_depth, 0u);
    CHECK_EQ(l1->list_depth, 1u);
    CHECK_EQ(l2->list_depth, 2u);
    CHECK(l0->marker_layout.get() != nullptr);
    CHECK(l1->marker_layout.get() != nullptr);
    CHECK(l2->marker_layout.get() != nullptr);
    CHECK(l0->text_origin_x < l1->text_origin_x);
    CHECK(l1->text_origin_x < l2->text_origin_x);

    // Ordered list starting at 3.
    CHECK(third->list_ordered);
    CHECK(fourth->list_ordered);
    CHECK_EQ(third->list_number, 3u);
    CHECK_EQ(fourth->list_number, 4u);
    CHECK(third->marker_layout.get() != nullptr);
    CHECK(fourth->marker_layout.get() != nullptr);

    // List continuation paragraph and nested fenced CodeBlock.
    CHECK_EQ(continuation->enclosing_list_count, 1u);
    CHECK_EQ(nested_code->enclosing_list_count, 1u);
    CHECK(continuation->text_origin_x > top->text_origin_x);
    CHECK(nested_code->well_rect.x > top->text_origin_x);

    // Blockquote nested inside a list item vs top-level blockquote.
    CHECK_EQ(nested_quote->quote_depth, 1u);
    CHECK_EQ(nested_quote->enclosing_list_count, 1u);
    CHECK(nested_quote->quote_bar_start_x > quoted_heading->quote_bar_start_x);

    // Quoted heading scroll target and indent relative to quote bar.
    REQUIRE(doc.headings.size() == 1u);
    REQUIRE(doc.headings[0].block_index < layout.blocks.size());
    const std::optional<float> heading_scroll = ui::heading_scroll_y(layout, 0u);
    REQUIRE(heading_scroll.has_value());
    CHECK_EQ(*heading_scroll, layout.blocks[doc.headings[0].block_index].bounds.y);
    CHECK(quoted_heading->text_origin_x > quoted_heading->quote_bar_start_x);

    // Task checkboxes and hit-testing.
    REQUIRE(doc.checkboxes.size() == 2u);
    REQUIRE(layout.checkbox_targets.size() == 2u);
    CHECK_EQ(layout.checkbox_targets[1].mark_offset, doc.checkboxes[1].mark_offset);
    CHECK(quoted_task->checkbox_rect.x > top_task->checkbox_rect.x);

    const float quoted_cb_cx =
        quoted_task->checkbox_rect.x + quoted_task->checkbox_rect.width * 0.5f;
    const float quoted_cb_cy =
        quoted_task->checkbox_rect.y + quoted_task->checkbox_rect.height * 0.5f;
    const std::optional<std::size_t> hit =
        ui::hit_test_checkbox(layout, quoted_cb_cx, quoted_cb_cy, 0.0f);
    REQUIRE(hit.has_value());
    CHECK_EQ(*hit, doc.checkboxes[1].mark_offset);

    const std::optional<std::size_t> miss =
        ui::hit_test_checkbox(layout, top_task->checkbox_rect.x + 2.0f,
                              quoted_task->checkbox_rect.y + 2.0f, 0.0f);
    CHECK(!miss.has_value());

    // Quoted horizontal rule aligned against quote bar start.
    CHECK_EQ(quoted_hr->quote_depth, 1u);
    CHECK_EQ(quoted_hr->bounds.x, quoted_hr->quote_bar_start_x);
    CHECK(quoted_hr->rule_rect.x > quoted_hr->quote_bar_start_x);
}

TEST(Slice32_Contracts, MultiLineTaskCheckboxCentersOnActualFirstLineHeight) {
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    ui::FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const ui::MarkdownRenderer renderer(dwrite.get(), &fonts, &ui::default_win98_theme());

    // Multi-line wrapping task item (> 8 lines at narrow width so GetLineMetrics hits heap retry too).
    const std::string md =
        "- [x] \xF0\x9F\x98\x80 `code_token` alpha bravo charlie delta echo foxtrot golf hotel "
        "india juliet kilo lima mike november oscar papa quebec romeo sierra tango uniform victor\n";
    const core::ParsedDocument doc = core::parse_markdown(md, core::NoteFormat::Markdown);
    REQUIRE(doc.ok);

    const ui::ViewLayout layout = renderer.build_layout(doc, core::NoteFormat::Markdown, md, 140.0f);
    REQUIRE(layout.blocks.size() == 1u);
    const ui::LaidOutBlock& blk = layout.blocks[0];
    REQUIRE(blk.is_task);
    REQUIRE(static_cast<bool>(blk.text_layout));

    UINT32 line_count = 0;
    const HRESULT probe_hr = blk.text_layout->GetLineMetrics(nullptr, 0, &line_count);
    REQUIRE(probe_hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) && line_count >= 2u);
    std::vector<DWRITE_LINE_METRICS> lines(line_count);
    UINT32 actual = 0;
    REQUIRE(SUCCEEDED(blk.text_layout->GetLineMetrics(lines.data(), line_count, &actual)));
    REQUIRE(actual >= 2u);

    const float expected_cb_y =
        blk.text_origin_y + std::max(0.0f, (lines[0].height - blk.checkbox_rect.height) * 0.5f);
    CHECK(std::fabs(blk.checkbox_rect.y - expected_cb_y) < 0.01f);
}

TEST(Slice32_Contracts, EmptyDestinationLinkAndHeadingInlineCodeAndInvalidUtf8Fallbacks) {
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    ui::FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const ui::Theme& theme = ui::default_win98_theme();
    const ui::MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    // 1. Empty-destination link [label]() produces neither link_ranges nor link_targets.
    {
        constexpr std::string_view kMd = "Dead [label]() link.\n";
        const core::ParsedDocument doc = core::parse_markdown(kMd, core::NoteFormat::Markdown);
        REQUIRE(doc.ok);
        const ui::ViewLayout layout =
            renderer.build_layout(doc, core::NoteFormat::Markdown, kMd, 400.0f);
        REQUIRE(layout.blocks.size() == 1u);
        CHECK(layout.blocks[0].link_ranges.empty());
        CHECK(layout.link_targets.empty());
        CHECK(!ui::hit_test_link(layout, layout.blocks[0].text_origin_x + 40.0f,
                                 layout.blocks[0].text_origin_y + 4.0f, 0.0f)
                   .has_value());
    }

    // 2. Inline code inside Heading uses monospace family at >= max(inline_code_dip, h1_dip * 0.875f).
    {
        constexpr std::string_view kMd = "# Title `fn()`\n";
        const core::ParsedDocument doc = core::parse_markdown(kMd, core::NoteFormat::Markdown);
        REQUIRE(doc.ok);
        const ui::ViewLayout layout =
            renderer.build_layout(doc, core::NoteFormat::Markdown, kMd, 500.0f);
        REQUIRE(layout.blocks.size() == 1u);
        REQUIRE(static_cast<bool>(layout.blocks[0].text_layout));
        // "Title " is 6 UTF-16 code units; index 6 is leading NBSP pad, "fn()" starts at index 7.
        CHECK(query_family_name(layout.blocks[0].text_layout.get(), 7u) == fonts.mono_family_name());
        FLOAT code_sz = 0.0f;
        REQUIRE(SUCCEEDED(layout.blocks[0].text_layout->GetFontSize(7u, &code_sz, nullptr)));
        const float expected_min =
            std::max(theme.typography.inline_code_dip, theme.typography.heading_dip(1) * 0.875f);
        CHECK(code_sz >= expected_min - 0.01f);
    }

    // 3. Synthetic CodeBlock trailing newline stripping ("a\r\n", "a\n", "a\n\n") + invalid UTF-8.
    {
        core::ParsedDocument doc{};
        doc.ok = true;
        const std::string samples[] = {
            std::string("a\r\n"),
            std::string("a\n"),
            std::string("a\n\n"),
            std::string("\xFF\xFE", 2u),
        };
        for (const std::string& s : samples) {
            core::RenderBlock blk{};
            blk.kind = core::BlockKind::CodeBlock;
            blk.code_text = s;
            doc.blocks.push_back(std::move(blk));
        }

        const ui::ViewLayout layout =
            renderer.build_layout(doc, core::NoteFormat::Markdown, "", 400.0f);
        REQUIRE(layout.blocks.size() == 4u);
        for (const ui::LaidOutBlock& b : layout.blocks) {
            REQUIRE(static_cast<bool>(b.text_layout));
        }

        const auto line_count_of = [](IDWriteTextLayout* tl) -> UINT32 {
            UINT32 count = 0;
            (void)tl->GetLineMetrics(nullptr, 0, &count);
            return count;
        };
        CHECK_EQ(line_count_of(layout.blocks[0].text_layout.get()), UINT32{1});  // "a\r\n" -> "a"
        CHECK_EQ(line_count_of(layout.blocks[1].text_layout.get()), UINT32{1});  // "a\n" -> "a"
        CHECK_EQ(line_count_of(layout.blocks[2].text_layout.get()), UINT32{2});  // "a\n\n" -> "a\n"
        CHECK_EQ(line_count_of(layout.blocks[3].text_layout.get()), UINT32{1});  // "\xFF\xFE" -> U+FFFD
    }

    // 4. PlainText with invalid UTF-8 degrades visibly to non-empty U+FFFD layout (not blank).
    {
        const std::string bad_plain("ok\xFF\xFE" "end", 7u);
        const core::ParsedDocument empty_doc{};
        const ui::ViewLayout layout =
            renderer.build_layout(empty_doc, core::NoteFormat::PlainText, bad_plain, 400.0f);
        REQUIRE(layout.blocks.size() == 1u);
        CHECK(static_cast<bool>(layout.blocks[0].text_layout));
        CHECK(layout.content_height_dip > 0.0f);
    }
}
