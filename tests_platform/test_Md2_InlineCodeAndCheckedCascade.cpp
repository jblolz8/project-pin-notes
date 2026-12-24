#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteTypes.hpp"
#include "core/TextUtils.hpp"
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
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pin_notes::core::BlockKind;
using pin_notes::core::InlineSpan;
using pin_notes::core::InlineStyle;
using pin_notes::core::NoteFormat;
using pin_notes::core::ParsedDocument;
using pin_notes::core::RectDip;
using pin_notes::core::RenderBlock;
using pin_notes::core::parse_markdown;
using pin_notes::core::patch_task_checkbox;
using pin_notes::platform::UniqueComPtr;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::test_platform::create_d2d_factory;
using pin_notes::test_platform::create_dwrite_factory;
using pin_notes::ui::CodeCopyHitTarget;
using pin_notes::ui::FontLoader;
using pin_notes::ui::LaidOutBlock;
using pin_notes::ui::LinkHitTarget;
using pin_notes::ui::MarkdownRenderer;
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

bool query_underline(IDWriteTextLayout* layout, UINT32 pos, BOOL& out) noexcept {
    out = FALSE;
    return layout != nullptr && SUCCEEDED(layout->GetUnderline(pos, &out, nullptr));
}

bool query_strikethrough(IDWriteTextLayout* layout, UINT32 pos, BOOL& out) noexcept {
    out = FALSE;
    return layout != nullptr && SUCCEEDED(layout->GetStrikethrough(pos, &out, nullptr));
}

bool query_font_weight(IDWriteTextLayout* layout, UINT32 pos, DWRITE_FONT_WEIGHT& out) noexcept {
    out = DWRITE_FONT_WEIGHT_NORMAL;
    return layout != nullptr && SUCCEEDED(layout->GetFontWeight(pos, &out, nullptr));
}

bool query_font_style(IDWriteTextLayout* layout, UINT32 pos, DWRITE_FONT_STYLE& out) noexcept {
    out = DWRITE_FONT_STYLE_NORMAL;
    return layout != nullptr && SUCCEEDED(layout->GetFontStyle(pos, &out, nullptr));
}

bool is_finite_non_empty_rect(const RectDip& r) noexcept {
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.width) &&
           std::isfinite(r.height) && r.width > 0.0f && r.height > 0.0f;
}

bool rects_overlap(const RectDip& a, const RectDip& b) noexcept {
    constexpr float kEps = 0.01f;
    if (a.empty() || b.empty()) {
        return false;
    }
    return (a.x < b.x + b.width - kEps) && (a.x + a.width > b.x + kEps) &&
           (a.y < b.y + b.height - kEps) && (a.y + a.height > b.y + kEps);
}

std::vector<bool> compute_expected_dimmed_oracle(const ParsedDocument& doc) {
    std::vector<bool> expected;
    expected.reserve(doc.blocks.size());

    std::optional<std::uint32_t> checked_ancestor_depth{};
    std::optional<std::uint32_t> checked_ancestor_quote_depth{};

    for (const RenderBlock& src : doc.blocks) {
        if (checked_ancestor_quote_depth.has_value() &&
            src.quote_depth < *checked_ancestor_quote_depth) {
            checked_ancestor_depth.reset();
            checked_ancestor_quote_depth.reset();
        }

        bool dimmed = false;
        if (src.kind == BlockKind::ListItem) {
            if (checked_ancestor_depth.has_value() && src.list_depth <= *checked_ancestor_depth) {
                checked_ancestor_depth.reset();
                checked_ancestor_quote_depth.reset();
            }
            if (checked_ancestor_depth.has_value()) {
                dimmed = true;
            } else if (src.is_task && src.task_checked) {
                dimmed = true;
                checked_ancestor_depth = src.list_depth;
                checked_ancestor_quote_depth = src.quote_depth;
            }
        } else if (checked_ancestor_depth.has_value()) {
            if (src.enclosing_list_count <= *checked_ancestor_depth) {
                checked_ancestor_depth.reset();
                checked_ancestor_quote_depth.reset();
            } else {
                dimmed = true;
            }
        }
        expected.push_back(dimmed);
    }

    return expected;
}

}  // namespace

TEST(Md2_InlineCode, LinksContainingCodeEmojiCodeBoldCodeAndSyntheticEmptyOrInvalidUtf8) {
    // Arrange
    const Theme& theme = default_win98_theme();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    constexpr std::string_view kMd =
        "[pre `mid` post](https://docs.example)\n\n"
        "`" "\xF0\x9F\x9A\x80" "`[Go](https://go.example) `a`**`b`**\n";

    // Act
    const ParsedDocument doc = parse_markdown(kMd, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 2u);

    const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 680.0f);
    REQUIRE(layout.blocks.size() == 2u);

    // Assert Paragraph 0: [pre `mid` post](https://docs.example)
    // UTF-16: 0..3="pre ", 4..8="\u00A0mid\u00A0", 9..13=" post"
    {
        const LaidOutBlock& p0 = layout.blocks[0];
        REQUIRE(static_cast<bool>(p0.text_layout));
        IDWriteTextLayout* tl = p0.text_layout.get();

        REQUIRE(p0.link_ranges.size() == 3u);
        CHECK_EQ(p0.link_ranges[0].startPosition, UINT32{0});
        CHECK_EQ(p0.link_ranges[0].length, UINT32{4});
        CHECK_EQ(p0.link_ranges[1].startPosition, UINT32{4});
        CHECK_EQ(p0.link_ranges[1].length, UINT32{5});
        CHECK_EQ(p0.link_ranges[2].startPosition, UINT32{9});
        CHECK_EQ(p0.link_ranges[2].length, UINT32{5});

        for (UINT32 idx : std::array<UINT32, 5>{0u, 4u, 6u, 9u, 13u}) {
            BOOL ul = FALSE;
            CHECK(query_underline(tl, idx, ul));
            CHECK(ul != FALSE);
        }

        CHECK(query_family_name(tl, 5u) == fonts.mono_family_name());
        CHECK_EQ(query_font_size(tl, 5u), 11.0f);
        CHECK(query_family_name(tl, 0u) == fonts.sans_family_name());
        CHECK_EQ(query_font_size(tl, 0u), 12.0f);
        CHECK(query_family_name(tl, 10u) == fonts.sans_family_name());
        CHECK_EQ(query_font_size(tl, 10u), 12.0f);

        REQUIRE(p0.inline_code_rects.size() == 1u);
        const RectDip& mid_pill = p0.inline_code_rects[0];
        REQUIRE(is_finite_non_empty_rect(mid_pill));
        const auto hit = hit_test_link(
            layout, mid_pill.x + mid_pill.width * 0.5f, mid_pill.y + mid_pill.height * 0.5f, 0.0f);
        REQUIRE(hit.has_value());
        CHECK_EQ(*hit, std::string_view("https://docs.example"));
    }

    // Assert Paragraph 1: `🚀`[Go](https://go.example) `a`**`b`**
    // UTF-16: 0..3="\u00A0🚀\u00A0", 4..5="Go", 6=" ", 7..9="\u00A0a\u00A0", 10..12="\u00A0b\u00A0"
    {
        const LaidOutBlock& p1 = layout.blocks[1];
        REQUIRE(static_cast<bool>(p1.text_layout));
        IDWriteTextLayout* tl = p1.text_layout.get();

        REQUIRE(p1.link_ranges.size() == 1u);
        CHECK_EQ(p1.link_ranges[0].startPosition, UINT32{4});
        CHECK_EQ(p1.link_ranges[0].length, UINT32{2});

        BOOL ul_before = TRUE;
        BOOL ul_link = FALSE;
        CHECK(query_underline(tl, 3u, ul_before));
        CHECK(query_underline(tl, 4u, ul_link));
        CHECK(ul_before == FALSE);
        CHECK(ul_link != FALSE);

        CHECK_EQ(p1.inline_code_rects.size(), std::size_t{3});

        DWRITE_FONT_WEIGHT w_a = DWRITE_FONT_WEIGHT_NORMAL;
        DWRITE_FONT_WEIGHT w_b = DWRITE_FONT_WEIGHT_NORMAL;
        CHECK(query_family_name(tl, 8u) == fonts.mono_family_name());
        CHECK_EQ(query_font_size(tl, 8u), 11.0f);
        CHECK(query_font_weight(tl, 8u, w_a));
        CHECK_EQ(w_a, DWRITE_FONT_WEIGHT_MEDIUM);

        CHECK(query_family_name(tl, 11u) == fonts.mono_family_name());
        CHECK_EQ(query_font_size(tl, 11u), 11.0f);
        CHECK(query_font_weight(tl, 11u, w_b));
        CHECK_EQ(w_b, DWRITE_FONT_WEIGHT_BOLD);
    }

    // Synthetic document: empty Code span skipped, invalid UTF-8 replaced with U+FFFD inside thin spaces.
    ParsedDocument synth{};
    synth.ok = true;
    RenderBlock synth_para{};
    synth_para.kind = BlockKind::Paragraph;
    synth_para.inlines.push_back(InlineSpan{"", InlineStyle::Code, ""});
    synth_para.inlines.push_back(InlineSpan{"\xFF\xFE", InlineStyle::Code, ""});
    synth_para.inlines.push_back(InlineSpan{"OK", InlineStyle::Link, "https://example.org/ok"});
    synth.blocks.push_back(std::move(synth_para));

    const ViewLayout synth_layout = renderer.build_layout(synth, NoteFormat::Markdown, "", 480.0f);
    REQUIRE(synth_layout.blocks.size() == 1u);
    const LaidOutBlock& sp = synth_layout.blocks[0];
    REQUIRE(static_cast<bool>(sp.text_layout));
    CHECK_EQ(sp.inline_code_rects.size(), std::size_t{1});
    REQUIRE(sp.link_ranges.size() == 1u);
    CHECK_EQ(sp.link_ranges[0].startPosition, UINT32{3});
    CHECK_EQ(sp.link_ranges[0].length, UINT32{2});
    BOOL ul_ok = FALSE;
    CHECK(query_underline(sp.text_layout.get(), 3u, ul_ok));
    CHECK(ul_ok != FALSE);
}

TEST(Md2_InlineCode, AdjacentCodePillsAndCodeToLinkDoNotOverlap) {
    // Arrange
    const Theme& theme = default_win98_theme();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    constexpr std::string_view kMd =
        "**`a`**`b`\n\n"
        "`foo`[bar](https://example.com/adj)\n";

    // Act
    const ParsedDocument doc = parse_markdown(kMd, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 2u);

    const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 400.0f);
    REQUIRE(layout.blocks.size() == 2u);

    // Assert Paragraph 0: two directly adjacent distinct-style inline code pills do not overlap.
    const LaidOutBlock& p0 = layout.blocks[0];
    REQUIRE(p0.inline_code_rects.size() == 2u);
    CHECK(is_finite_non_empty_rect(p0.inline_code_rects[0]));
    CHECK(is_finite_non_empty_rect(p0.inline_code_rects[1]));
    CHECK(!rects_overlap(p0.inline_code_rects[0], p0.inline_code_rects[1]));

    // Assert Paragraph 1: inline code pill abutting hyperlink does not overlap link target rect.
    const LaidOutBlock& p1 = layout.blocks[1];
    REQUIRE(p1.inline_code_rects.size() == 1u);
    CHECK(is_finite_non_empty_rect(p1.inline_code_rects[0]));
    REQUIRE(layout.link_targets.size() >= 1u);
    CHECK(is_finite_non_empty_rect(layout.link_targets[0].rect));
    CHECK(!rects_overlap(p1.inline_code_rects[0], layout.link_targets[0].rect));
}

TEST(Md2_InlineCode, ThinSpaceWrapSweepEmitsNoOrphanedMicroPill) {
    // Arrange
    const Theme& theme = default_win98_theme();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    constexpr std::string_view kMd = "aaaa `abcdefghij` z\n";
    const ParsedDocument doc = parse_markdown(kMd, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 1u);

    // Measure single leading '\u00A0' advance at UTF-16 index 5 (right after "aaaa ").
    const ViewLayout ref_layout = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 600.0f);
    REQUIRE(ref_layout.blocks.size() == 1u);
    REQUIRE(static_cast<bool>(ref_layout.blocks[0].text_layout));
    DWRITE_HIT_TEST_METRICS thin_metrics{};
    UINT32 hit_count = 0;
    const HRESULT hr = ref_layout.blocks[0].text_layout->HitTestTextRange(
        5u, 1u, ref_layout.blocks[0].text_origin_x, ref_layout.blocks[0].text_origin_y,
        &thin_metrics, 1u, &hit_count);
    REQUIRE(SUCCEEDED(hr) && hit_count >= 1u);
    REQUIRE(std::isfinite(thin_metrics.width) && thin_metrics.width > 0.0f);
    const float thin_w = thin_metrics.width;

    // Act & Assert: sweep narrow viewport widths and reject any orphaned single-thin-space micro-pill.
    constexpr std::array<float, 7> kWidths = {64.0f, 80.0f, 96.0f, 112.0f, 128.0f, 144.0f, 160.0f};
    for (float w : kWidths) {
        const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, kMd, w);
        REQUIRE(layout.blocks.size() == 1u);
        CHECK(!layout.blocks[0].inline_code_rects.empty());
        for (const RectDip& r : layout.blocks[0].inline_code_rects) {
            CHECK(is_finite_non_empty_rect(r));
            CHECK(r.width > thin_w + 5.0f);
        }
    }

    // Verify the leading padding space renders blank (no missing-glyph tofu box).
    auto d2d = create_d2d_factory();
    REQUIRE(static_cast<bool>(d2d));
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    OffscreenBgraCanvas canvas(320, 80);
    REQUIRE(canvas.valid());
    const RECT bind_rc{0, 0, 320, 80};
    REQUIRE(SUCCEEDED(rt->BindDC(canvas.dc.get(), &bind_rc)));
    rt->BeginDraw();
    renderer.render(rt.get(), ref_layout, RectDip{0.0f, 0.0f, 320.0f, 80.0f}, 0.0f);
    REQUIRE(SUCCEEDED(rt->EndDraw()));
    ::GdiFlush();

    REQUIRE(ref_layout.blocks[0].inline_code_rects.size() == 1u);
    const RectDip& pill = ref_layout.blocks[0].inline_code_rects[0];
    const int x0 = static_cast<int>(std::floor(thin_metrics.left + 1.0f));
    const int x1 = static_cast<int>(std::ceil(thin_metrics.left + thin_metrics.width - 1.0f));
    const int y0 = static_cast<int>(std::ceil(pill.y + 2.0f));
    const int y1 = static_cast<int>(std::floor(pill.y + pill.height - 2.0f));
    CHECK(x1 > x0);
    CHECK(y1 > y0);
    std::size_t dark_ink_in_pad = 0;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const auto p = canvas.pixel_at(x, y);
            if (p.r < 140 && p.g < 140 && p.b < 140) {
                ++dark_ink_in_pad;
            }
        }
    }
    CHECK_EQ(dark_ink_in_pad, std::size_t{0});
}

TEST(Md2_InlineCode, Scale64CyclesUtf16DriftHeadingScalingReflowAndDeviceLoss) {
    // Arrange
    const Theme& theme = default_win98_theme();
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const MarkdownRenderer renderer1(dwrite.get(), &fonts, &theme);
    const MarkdownRenderer renderer2(dwrite.get(), &fonts, &theme);

    struct CycleOffsets {
        UINT32 code_pos = 0;
        UINT32 bold_pos = 0;
        UINT32 italic_pos = 0;
        UINT32 strike_pos = 0;
        UINT32 link_pos = 0;
    };

    constexpr std::size_t kCycleCount = 64u;
    std::string md;
    std::vector<CycleOffsets> offsets;
    offsets.reserve(kCycleCount);
    UINT32 utf16_cursor = 0u;

    for (std::size_t i = 0; i < kCycleCount; ++i) {
        const std::string i_str = std::to_string(i);
        CycleOffsets co{};
        // "\xF0\x9F\x9A\x80 " => 2 UTF-16 units (surrogate pair) + 1 space = 3 units.
        utf16_cursor += 3u;
        // "`c<i>()`" => '\u00A0' + 'c' + i_str + "()" + '\u00A0'.
        co.code_pos = utf16_cursor + 1u;
        utf16_cursor += static_cast<UINT32>(i_str.size()) + 5u;
        // " "
        utf16_cursor += 1u;
        // "**B**"
        co.bold_pos = utf16_cursor;
        utf16_cursor += 1u;
        // " "
        utf16_cursor += 1u;
        // "*I*"
        co.italic_pos = utf16_cursor;
        utf16_cursor += 1u;
        // " "
        utf16_cursor += 1u;
        // "~~S~~"
        co.strike_pos = utf16_cursor;
        utf16_cursor += 1u;
        // " "
        utf16_cursor += 1u;
        // "[L](https://example.com/<i>)"
        co.link_pos = utf16_cursor;
        utf16_cursor += 1u;
        // " "
        utf16_cursor += 1u;
        offsets.push_back(co);

        md += "\xF0\x9F\x9A\x80";
        md += " `c" + i_str + "()` **B** *I* ~~S~~ [L](https://example.com/" + i_str + ") ";
    }
    md += "\n\n"
          "# H1 `c`\n\n"
          "## H2 `c`\n\n"
          "### H3 `c`\n\n"
          "#### H4 `c`\n\n"
          "##### H5 `c`\n\n"
          "###### H6 `c`\n\n"
          "`long_identifier_token_for_wrapping_check()` "
          "[run `cmd()`](https://example.org/a) [after](https://example.org/b)\n";

    const ParsedDocument doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 8u);

    // Act: build wide layout on two independent MarkdownRenderer instances.
    const ViewLayout wide1 = renderer1.build_layout(doc, NoteFormat::Markdown, md, 680.0f);
    const ViewLayout wide_dup = renderer2.build_layout(doc, NoteFormat::Markdown, md, 680.0f);
    REQUIRE(wide1.blocks.size() == 8u);
    REQUIRE(wide_dup.blocks.size() == 8u);

    // Assert Block 0 UTF-16 offset integrity at cycles 0, 31, and 63.
    const LaidOutBlock& b0 = wide1.blocks[0];
    REQUIRE(static_cast<bool>(b0.text_layout));
    REQUIRE(b0.link_ranges.size() == kCycleCount);
    IDWriteTextLayout* b0_tl = b0.text_layout.get();
    for (std::size_t c : std::array<std::size_t, 3>{0u, 31u, 63u}) {
        const CycleOffsets& co = offsets[c];
        CHECK(query_family_name(b0_tl, co.code_pos) == fonts.mono_family_name());
        CHECK_EQ(query_font_size(b0_tl, co.code_pos), 11.0f);

        DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_NORMAL;
        CHECK(query_font_weight(b0_tl, co.bold_pos, w));
        CHECK_EQ(w, DWRITE_FONT_WEIGHT_BOLD);

        DWRITE_FONT_STYLE st = DWRITE_FONT_STYLE_NORMAL;
        CHECK(query_font_style(b0_tl, co.italic_pos, st));
        CHECK_EQ(st, DWRITE_FONT_STYLE_ITALIC);

        BOOL strike = FALSE;
        CHECK(query_strikethrough(b0_tl, co.strike_pos, strike));
        CHECK(strike != FALSE);

        BOOL ul = FALSE;
        CHECK(query_underline(b0_tl, co.link_pos, ul));
        CHECK(ul != FALSE);
        CHECK_EQ(b0.link_ranges[c].startPosition, co.link_pos);
        CHECK_EQ(b0.link_ranges[c].length, UINT32{1});
    }

    // Assert Blocks 1..6 heading inline code scaling ("H1 " = 3 units, index 4u is 'c').
    for (int lvl = 1; lvl <= 6; ++lvl) {
        const LaidOutBlock& hblk = wide1.blocks[static_cast<std::size_t>(lvl)];
        REQUIRE(static_cast<bool>(hblk.text_layout));
        const float expected_sz =
            std::max(theme.typography.inline_code_dip, theme.typography.heading_dip(lvl) * 0.875f);
        CHECK_EQ(query_font_size(hblk.text_layout.get(), 4u), expected_sz);
        CHECK(query_family_name(hblk.text_layout.get(), 4u) == fonts.mono_family_name());
    }

    // Assert deterministic parity across two independent renderer instances.
    CHECK_EQ(wide1.content_height_dip, wide_dup.content_height_dip);
    for (std::size_t i = 0; i < wide1.blocks.size(); ++i) {
        CHECK(wide1.blocks[i].inline_code_rects == wide_dup.blocks[i].inline_code_rects);
    }
    CHECK(wide1.link_targets == wide_dup.link_targets);

    // Assert device-loss render survival and LinkDrawingEffectGuard cleanup on Block 7.
    constexpr int kW = 680;
    constexpr int kH = 480;
    OffscreenBgraCanvas canvas(kW, kH);
    REQUIRE(canvas.valid());
    const RECT bind_rc{0, 0, kW, kH};
    const RectDip vp{0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)};
    const float b7_scroll = std::max(0.0f, wide1.blocks[7].bounds.y - 16.0f);

    auto rt1 = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt1));
    REQUIRE(SUCCEEDED(rt1->BindDC(canvas.dc.get(), &bind_rc)));
    rt1->BeginDraw();
    renderer1.render(rt1.get(), wide1, vp, b7_scroll);
    REQUIRE(SUCCEEDED(rt1->EndDraw()));
    rt1.reset();

    auto rt2 = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt2));
    REQUIRE(SUCCEEDED(rt2->BindDC(canvas.dc.get(), &bind_rc)));
    rt2->BeginDraw();
    renderer1.render(rt2.get(), wide1, vp, b7_scroll);
    REQUIRE(SUCCEEDED(rt2->EndDraw()));

    const LaidOutBlock& b7_wide = wide1.blocks[7];
    REQUIRE(static_cast<bool>(b7_wide.text_layout));
    REQUIRE(!b7_wide.link_ranges.empty());
    for (const DWRITE_TEXT_RANGE& r : b7_wide.link_ranges) {
        UniqueComPtr<IUnknown> effect{};
        CHECK(SUCCEEDED(b7_wide.text_layout->GetDrawingEffect(
            r.startPosition, effect.put(), nullptr)));
        CHECK(!effect);
    }

    // Assert narrow reflow (80.0f DIP) splits long inline code and keeps link targets hittable.
    const ViewLayout narrow = renderer1.build_layout(doc, NoteFormat::Markdown, md, 80.0f);
    REQUIRE(narrow.blocks.size() == 8u);
    CHECK(narrow.blocks[7].inline_code_rects.size() >= 2u);
    for (const RectDip& r : narrow.blocks[7].inline_code_rects) {
        CHECK(is_finite_non_empty_rect(r));
    }

    bool hit_a = false;
    bool hit_b = false;
    for (const LinkHitTarget& target : narrow.link_targets) {
        if (target.href == "https://example.org/a" || target.href == "https://example.org/b") {
            const auto hit = hit_test_link(
                narrow, target.rect.x + target.rect.width * 0.5f,
                target.rect.y + target.rect.height * 0.5f, 0.0f);
            REQUIRE(hit.has_value());
            CHECK_EQ(*hit, std::string_view(target.href));
            if (target.href == "https://example.org/a") {
                hit_a = true;
            } else {
                hit_b = true;
            }
        }
    }
    CHECK(hit_a);
    CHECK(hit_b);

    // Assert round-trip reflow back to 680.0f DIP matches wide1 exactly.
    const ViewLayout wide2 = renderer1.build_layout(doc, NoteFormat::Markdown, md, 680.0f);
    CHECK_EQ(wide2.content_height_dip, wide1.content_height_dip);
    REQUIRE(wide2.blocks.size() == wide1.blocks.size());
    for (std::size_t i = 0; i < wide1.blocks.size(); ++i) {
        CHECK(wide2.blocks[i].inline_code_rects == wide1.blocks[i].inline_code_rects);
    }
    CHECK(wide2.link_targets == wide1.link_targets);
}

TEST(Md2_CheckedTasks, NestedSubTaskBlockquoteCodeBlockUppercaseXEmptyTaskAndH6InkPrecedence) {
    // Arrange
    const Theme& theme = default_win98_theme();
    CHECK_EQ(theme.palette.text_checked, RGB(122, 122, 122));
    CHECK_EQ(theme.palette.text_muted, RGB(96, 96, 96));

    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    const std::string md =
        "- [ ] Outer\n"
        "  - [X] SubDone [Dim](https://d.example)\n"
        "    > QuotedNote\n"
        "    >\n"
        "    > - [ ] QuotedChild\n"
        "    >\n"
        "    > ```cpp\n"
        "    > int q = 1;\n"
        "    > ```\n"
        "\n"
        "    ###### SubH6\n"
        "\n"
        "    SubTail\n"
        "  - [ ] SubActive\n"
        "\n"
        "  OuterTail\n"
        "\n"
        "> - [x] QDone\n"
        ">   - QChild\n"
        ">   > QDeep\n"
        "\n"
        "AfterQuote\n"
        "\n"
        "- [ ] AfterTask\n"
        "\n"
        "###### NormalH6\n"
        "\n"
        "- [x]\n"
        "  ```cpp\n"
        "  int u = 1;\n"
        "  ```\n"
        "- [ ] AfterEmpty\n";

    constexpr std::size_t kOuter = 0u;
    constexpr std::size_t kSubDone = 1u;
    constexpr std::size_t kQuotedNote = 2u;
    constexpr std::size_t kQuotedChild = 3u;
    constexpr std::size_t kQuotedCode = 4u;
    constexpr std::size_t kSubH6 = 5u;
    constexpr std::size_t kSubTail = 6u;
    constexpr std::size_t kSubActive = 7u;
    constexpr std::size_t kOuterTail = 8u;
    constexpr std::size_t kQDone = 9u;
    constexpr std::size_t kQChild = 10u;
    constexpr std::size_t kQDeep = 11u;
    constexpr std::size_t kAfterQuote = 12u;
    constexpr std::size_t kAfterTask = 13u;
    constexpr std::size_t kNormalH6 = 14u;
    constexpr std::size_t kEmptyTask = 15u;
    constexpr std::size_t kEmptyCode = 16u;
    constexpr std::size_t kAfterEmpty = 17u;
    constexpr std::size_t kExpectedBlockCount = 18u;

    // Act
    const ParsedDocument doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == kExpectedBlockCount);

    REQUIRE(doc.blocks[kOuter].is_task && !doc.blocks[kOuter].task_checked);
    REQUIRE(doc.blocks[kSubDone].is_task && doc.blocks[kSubDone].task_checked);
    REQUIRE(doc.blocks[kQuotedNote].kind == BlockKind::Paragraph);
    REQUIRE(doc.blocks[kQuotedChild].is_task && !doc.blocks[kQuotedChild].task_checked);
    REQUIRE(doc.blocks[kQuotedCode].kind == BlockKind::CodeBlock);
    REQUIRE(doc.blocks[kSubH6].kind == BlockKind::Heading &&
            doc.blocks[kSubH6].heading_level == 6u);
    REQUIRE(doc.blocks[kSubTail].kind == BlockKind::Paragraph);
    REQUIRE(doc.blocks[kQDone].is_task && doc.blocks[kQDone].task_checked);
    REQUIRE(doc.blocks[kQChild].kind == BlockKind::ListItem);
    REQUIRE(doc.blocks[kQDeep].kind == BlockKind::Paragraph);
    REQUIRE(doc.blocks[kNormalH6].kind == BlockKind::Heading &&
            doc.blocks[kNormalH6].heading_level == 6u);
    REQUIRE(doc.blocks[kEmptyTask].kind == BlockKind::ListItem &&
            doc.blocks[kEmptyTask].is_task && doc.blocks[kEmptyTask].task_checked);
    REQUIRE(doc.blocks[kEmptyCode].kind == BlockKind::CodeBlock);
    REQUIRE(doc.blocks[kAfterEmpty].is_task && !doc.blocks[kAfterEmpty].task_checked);

    const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, md, 640.0f);
    REQUIRE(layout.blocks.size() == kExpectedBlockCount);

    auto has_strike0 = [](IDWriteTextLayout* tl) -> bool {
        if (tl == nullptr) {
            return false;
        }
        BOOL st = FALSE;
        return query_strikethrough(tl, 0u, st) && st != FALSE;
    };

    const std::array<bool, kExpectedBlockCount> expected_dimmed = {
        false,  // kOuter
        true,   // kSubDone
        true,   // kQuotedNote
        true,   // kQuotedChild
        true,   // kQuotedCode
        true,   // kSubH6
        true,   // kSubTail
        false,  // kSubActive
        false,  // kOuterTail
        true,   // kQDone
        true,   // kQChild
        true,   // kQDeep
        false,  // kAfterQuote
        false,  // kAfterTask
        false,  // kNormalH6
        true,   // kEmptyTask
        true,   // kEmptyCode
        false,  // kAfterEmpty
    };

    for (std::size_t i = 0; i < kExpectedBlockCount; ++i) {
        CHECK_EQ(layout.blocks[i].dimmed, expected_dimmed[i]);
        if (layout.blocks[i].kind == BlockKind::ListItem && layout.blocks[i].text_layout) {
            CHECK_EQ(has_strike0(layout.blocks[i].text_layout.get()), expected_dimmed[i]);
        }
    }

    // Dimmed non-ListItem Paragraphs do NOT receive strikethrough.
    CHECK(!has_strike0(layout.blocks[kQuotedNote].text_layout.get()));
    CHECK(!has_strike0(layout.blocks[kSubTail].text_layout.get()));

    // Empty checked task's nested CodeBlock is dimmed AND still emits a live CodeCopyHitTarget.
    bool found_empty_code_copy = false;
    for (const CodeCopyHitTarget& t : layout.code_copy_targets) {
        if (t.block_index == kEmptyCode) {
            const auto hit = hit_test_code_copy(
                layout, t.rect.x + t.rect.width * 0.5f, t.rect.y + t.rect.height * 0.5f, 0.0f);
            REQUIRE(hit.has_value());
            CHECK_EQ(*hit, kEmptyCode);
            found_empty_code_copy = true;
        }
    }
    CHECK(found_empty_code_copy);

    // Offscreen grayscale DIB: NormalH6 (#606060) vs SubH6 inside SubDone (#7A7A7A).
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    constexpr int kW = 640;
    constexpr int kH = 760;
    OffscreenBgraCanvas canvas(kW, kH);
    REQUIRE(canvas.valid());
    const RECT bind_rc{0, 0, kW, kH};
    REQUIRE(SUCCEEDED(rt->BindDC(canvas.dc.get(), &bind_rc)));

    rt->BeginDraw();
    renderer.render(rt.get(), layout,
                    RectDip{0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)}, 0.0f);
    REQUIRE(SUCCEEDED(rt->EndDraw()));
    ::GdiFlush();

    REQUIRE(layout.blocks[kSubH6].bounds.y + layout.blocks[kSubH6].bounds.height <=
            static_cast<float>(kH));
    REQUIRE(layout.blocks[kNormalH6].bounds.y + layout.blocks[kNormalH6].bounds.height <=
            static_cast<float>(kH));

    auto scan_h6_ink = [&](const RectDip& b,
                           std::size_t& near_black,
                           std::size_t& below_112,
                           std::size_t& band_85_115,
                           std::size_t& band_115_150) {
        near_black = 0;
        below_112 = 0;
        band_85_115 = 0;
        band_115_150 = 0;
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
                if (p.r < 112 && p.g < 112 && p.b < 112) {
                    ++below_112;
                }
                if (p.r >= 85 && p.r <= 115 && p.g >= 85 && p.g <= 115 &&
                    p.b >= 85 && p.b <= 115) {
                    ++band_85_115;
                }
                if (p.r >= 115 && p.r <= 150 && p.g >= 115 && p.g <= 150 &&
                    p.b >= 115 && p.b <= 150) {
                    ++band_115_150;
                }
            }
        }
    };

    std::size_t norm_black = 0, norm_below112 = 0, norm_85_115 = 0, norm_115_150 = 0;
    scan_h6_ink(layout.blocks[kNormalH6].bounds, norm_black, norm_below112, norm_85_115,
                norm_115_150);
    CHECK_EQ(norm_black, std::size_t{0});
    CHECK(norm_85_115 > 20u);

    std::size_t sub_black = 0, sub_below112 = 0, sub_85_115 = 0, sub_115_150 = 0;
    scan_h6_ink(layout.blocks[kSubH6].bounds, sub_black, sub_below112, sub_85_115, sub_115_150);
    CHECK_EQ(sub_black, std::size_t{0});
    CHECK_EQ(sub_below112, std::size_t{0});
    CHECK(sub_115_150 > 20u);

    // Multi-step surgical toggle sequence via patch_task_checkbox.
    std::string md_mut = md;
    const std::size_t outer_off = doc.blocks[kOuter].task_mark_offset;
    const std::size_t subdone_off = doc.blocks[kSubDone].task_mark_offset;
    const std::size_t qdone_off = doc.blocks[kQDone].task_mark_offset;
    const std::size_t empty_off = doc.blocks[kEmptyTask].task_mark_offset;

    // Step 1: Check Outer while SubDone stays [X] -> entire Outer subtree dimmed.
    REQUIRE(patch_task_checkbox(md_mut, outer_off));
    {
        const ParsedDocument d1 = parse_markdown(md_mut, NoteFormat::Markdown);
        REQUIRE(d1.ok && d1.blocks.size() == kExpectedBlockCount);
        const ViewLayout l1 = renderer.build_layout(d1, NoteFormat::Markdown, md_mut, 640.0f);
        REQUIRE(l1.blocks.size() == kExpectedBlockCount);
        for (std::size_t i = kOuter; i <= kOuterTail; ++i) {
            CHECK(l1.blocks[i].dimmed);
        }
        for (std::size_t i : std::array<std::size_t, 4>{kAfterQuote, kAfterTask, kNormalH6,
                                                        kAfterEmpty}) {
            CHECK(!l1.blocks[i].dimmed);
        }
    }

    // Step 2: Uncheck Outer while SubDone stays [X] -> Outer/SubActive/OuterTail restore; SubDone stays dimmed.
    REQUIRE(patch_task_checkbox(md_mut, outer_off));
    {
        const ParsedDocument d2 = parse_markdown(md_mut, NoteFormat::Markdown);
        REQUIRE(d2.ok && d2.blocks.size() == kExpectedBlockCount);
        const ViewLayout l2 = renderer.build_layout(d2, NoteFormat::Markdown, md_mut, 640.0f);
        REQUIRE(l2.blocks.size() == kExpectedBlockCount);
        for (std::size_t i = 0; i < kExpectedBlockCount; ++i) {
            CHECK_EQ(l2.blocks[i].dimmed, expected_dimmed[i]);
        }
        for (std::size_t i : std::array<std::size_t, 3>{kOuter, kSubActive, kOuterTail}) {
            CHECK(!has_strike0(l2.blocks[i].text_layout.get()));
        }
    }

    // Step 3: Uncheck SubDone, QDone, and EmptyTask -> all blocks undimmed and zero strikethrough.
    REQUIRE(patch_task_checkbox(md_mut, subdone_off));
    REQUIRE(patch_task_checkbox(md_mut, qdone_off));
    REQUIRE(patch_task_checkbox(md_mut, empty_off));
    {
        const ParsedDocument d3 = parse_markdown(md_mut, NoteFormat::Markdown);
        REQUIRE(d3.ok && d3.blocks.size() == kExpectedBlockCount);
        const ViewLayout l3 = renderer.build_layout(d3, NoteFormat::Markdown, md_mut, 640.0f);
        REQUIRE(l3.blocks.size() == kExpectedBlockCount);
        for (std::size_t i = 0; i < kExpectedBlockCount; ++i) {
            CHECK(!l3.blocks[i].dimmed);
            if (l3.blocks[i].kind == BlockKind::ListItem && l3.blocks[i].text_layout) {
                CHECK(!has_strike0(l3.blocks[i].text_layout.get()));
            }
        }
    }
}

TEST(Md2_CheckedTasks, ScaleDeepNestingCapAndViewportWidthInvariance) {
    // Arrange
    const Theme& theme = default_win98_theme();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const MarkdownRenderer renderer1(dwrite.get(), &fonts, &theme);
    const MarkdownRenderer renderer2(dwrite.get(), &fonts, &theme);

    ParsedDocument doc{};
    doc.ok = true;

    auto make_list_item = [&](std::uint32_t list_depth, std::uint32_t enclosing_count,
                              std::uint32_t quote_depth, bool is_task, bool task_checked,
                              std::size_t idx) -> RenderBlock {
        RenderBlock blk{};
        blk.kind = BlockKind::ListItem;
        blk.list_depth = list_depth;
        blk.enclosing_list_count = enclosing_count;
        blk.quote_depth = quote_depth;
        blk.is_task = is_task;
        blk.task_checked = is_task && task_checked;
        blk.task_mark_offset = is_task ? (idx * 10u + 3u) : 0u;
        blk.inlines.push_back(InlineSpan{"Item " + std::to_string(idx), InlineStyle::None, ""});
        return blk;
    };

    auto make_para = [&](std::uint32_t list_depth, std::uint32_t enclosing_count,
                         std::uint32_t quote_depth, std::size_t idx) -> RenderBlock {
        RenderBlock blk{};
        blk.kind = BlockKind::Paragraph;
        blk.list_depth = list_depth;
        blk.enclosing_list_count = enclosing_count;
        blk.quote_depth = quote_depth;
        blk.inlines.push_back(InlineSpan{"Para " + std::to_string(idx), InlineStyle::None, ""});
        return blk;
    };

    auto make_code = [&](std::uint32_t list_depth, std::uint32_t enclosing_count,
                         std::uint32_t quote_depth, std::size_t idx) -> RenderBlock {
        RenderBlock blk{};
        blk.kind = BlockKind::CodeBlock;
        blk.list_depth = list_depth;
        blk.enclosing_list_count = enclosing_count;
        blk.quote_depth = quote_depth;
        blk.code_language = "txt";
        blk.code_text = "x = " + std::to_string(idx) + ";\n";
        return blk;
    };

    auto make_hr = [&](std::uint32_t list_depth, std::uint32_t enclosing_count,
                       std::uint32_t quote_depth) -> RenderBlock {
        RenderBlock blk{};
        blk.kind = BlockKind::HorizontalRule;
        blk.list_depth = list_depth;
        blk.enclosing_list_count = enclosing_count;
        blk.quote_depth = quote_depth;
        return blk;
    };

    // First 20 blocks explicitly cross list_depth 15->16->17, quote_depth 7->8->9,
    // and quote_depth drops below checked_ancestor_quote_depth while enclosing_list_count stays high.
    doc.blocks.reserve(80u);
    doc.blocks.push_back(make_list_item(15u, 15u, 7u, true, true, 0u));
    doc.blocks.push_back(make_list_item(16u, 16u, 8u, true, false, 1u));
    doc.blocks.push_back(make_para(16u, 17u, 9u, 2u));
    doc.blocks.push_back(make_code(17u, 18u, 9u, 3u));
    doc.blocks.push_back(make_hr(16u, 17u, 8u));
    doc.blocks.push_back(make_list_item(17u, 17u, 7u, false, false, 5u));
    doc.blocks.push_back(make_para(17u, 18u, 6u, 6u));  // quote_depth drop resets ancestor
    doc.blocks.push_back(make_list_item(16u, 16u, 8u, true, true, 7u));
    doc.blocks.push_back(make_list_item(17u, 17u, 8u, true, false, 8u));
    doc.blocks.push_back(make_code(17u, 17u, 9u, 9u));
    doc.blocks.push_back(make_list_item(16u, 16u, 8u, false, false, 10u));  // sibling resets
    doc.blocks.push_back(make_list_item(15u, 15u, 7u, false, false, 11u));
    doc.blocks.push_back(make_list_item(15u, 15u, 8u, true, true, 12u));
    doc.blocks.push_back(make_para(15u, 16u, 9u, 13u));
    doc.blocks.push_back(make_hr(15u, 16u, 7u));  // quote_depth drop resets ancestor
    doc.blocks.push_back(make_list_item(17u, 17u, 9u, true, true, 15u));
    doc.blocks.push_back(make_para(17u, 17u, 9u, 16u));  // enclosing_list_count 17 <= cad 17 resets
    doc.blocks.push_back(make_list_item(15u, 15u, 7u, true, true, 17u));
    doc.blocks.push_back(make_list_item(16u, 16u, 8u, true, true, 18u));  // nested checked keeps outer
    doc.blocks.push_back(make_list_item(16u, 16u, 7u, true, false, 19u));

    std::mt19937 rng(1337u);
    std::uniform_int_distribution<int> kind_dist(0, 3);
    std::uniform_int_distribution<int> task_dist(0, 2);
    std::uniform_int_distribution<std::uint32_t> list_dist(0u, 18u);
    std::uniform_int_distribution<std::uint32_t> encl_dist(0u, 19u);
    std::uniform_int_distribution<std::uint32_t> quote_dist(0u, 10u);

    for (std::size_t i = 20u; i < 80u; ++i) {
        const int k = kind_dist(rng);
        const std::uint32_t ld = list_dist(rng);
        const std::uint32_t ec = encl_dist(rng);
        const std::uint32_t qd = quote_dist(rng);
        if (k == 0) {
            const int tm = task_dist(rng);
            doc.blocks.push_back(make_list_item(ld, ec, qd, tm != 0, tm == 2, i));
        } else if (k == 1) {
            doc.blocks.push_back(make_para(ld, ec, qd, i));
        } else if (k == 2) {
            doc.blocks.push_back(make_code(ld, ec, qd, i));
        } else {
            doc.blocks.push_back(make_hr(ld, ec, qd));
        }
    }
    REQUIRE(doc.blocks.size() == 80u);

    const std::vector<bool> expected_dimmed = compute_expected_dimmed_oracle(doc);

    // Act
    const ViewLayout layout64 = renderer1.build_layout(doc, NoteFormat::Markdown, "", 64.0f);
    const ViewLayout layout640 = renderer1.build_layout(doc, NoteFormat::Markdown, "", 640.0f);
    const ViewLayout layout640_dup = renderer2.build_layout(doc, NoteFormat::Markdown, "", 640.0f);

    REQUIRE(layout64.blocks.size() == 80u);
    REQUIRE(layout640.blocks.size() == 80u);
    REQUIRE(layout640_dup.blocks.size() == 80u);

    // Confirm quote_depth visual clamping actually engaged (0 at 64px, <= 8 at 640px).
    CHECK_EQ(layout64.blocks[2].quote_depth, std::uint32_t{0});
    CHECK_EQ(layout640.blocks[2].quote_depth, std::uint32_t{8});

    // Assert oracle parity, viewport invariance, and ListItem strikethrough consistency.
    std::vector<bool> dimmed_a;
    std::vector<bool> dimmed_b;
    dimmed_a.reserve(80u);
    dimmed_b.reserve(80u);

    for (std::size_t i = 0; i < 80u; ++i) {
        const LaidOutBlock& b64 = layout64.blocks[i];
        const LaidOutBlock& b640 = layout640.blocks[i];
        const bool exp_d = expected_dimmed[i];
        CHECK_EQ(b640.dimmed, exp_d);
        CHECK_EQ(b64.dimmed, b640.dimmed);
        dimmed_a.push_back(b640.dimmed);
        dimmed_b.push_back(layout640_dup.blocks[i].dimmed);

        if (b640.kind == BlockKind::ListItem && b640.text_layout) {
            BOOL st = FALSE;
            CHECK(query_strikethrough(b640.text_layout.get(), 0u, st));
            CHECK_EQ(st != FALSE, b640.dimmed);
        }
    }

    CHECK_EQ(layout640.content_height_dip, layout640_dup.content_height_dip);
    CHECK(dimmed_a == dimmed_b);
}

TEST(Md2_InlineCode, BundledFontPaddingIsolatesSansPaddingFromMonoGlyphs) {
    // Arrange
    const Theme& theme = default_win98_theme();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    // Three inline code spans: multi-char, single-char, and surrogate-pair emoji.
    constexpr std::string_view kMd = "`foo()` `x` `" "\xF0\x9F\x9A\x80" "`\n";
    const ParsedDocument doc = parse_markdown(kMd, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 1u);

    // Act
    const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 520.0f);
    REQUIRE(layout.blocks.size() == 1u);
    const LaidOutBlock& blk = layout.blocks[0];
    REQUIRE(static_cast<bool>(blk.text_layout));
    REQUIRE(blk.inline_code_rects.size() == 3u);

    // UTF-16 layout:
    //   0: '\u00A0', 1..5: "foo()", 6: '\u00A0', 7: ' '
    //   8: '\u00A0', 9: 'x', 10: '\u00A0', 11: ' '
    //   12: '\u00A0', 13..14: "🚀" (surrogate pair), 15: '\u00A0'
    IDWriteTextLayout* tl = blk.text_layout.get();
    struct SpanRange {
        UINT32 lead_pad = 0;
        UINT32 inner_start = 0;
        UINT32 inner_len = 0;
        UINT32 trail_pad = 0;
    };
    constexpr std::array<SpanRange, 3> kSpans = {{
        {0u, 1u, 5u, 6u},
        {8u, 9u, 1u, 10u},
        {12u, 13u, 2u, 15u},
    }};

    for (std::size_t i = 0; i < kSpans.size(); ++i) {
        const SpanRange& sp = kSpans[i];
        // Outer padding stays in bundled IBM Plex Sans at inline_code_dip (zero OS fallback).
        CHECK(query_family_name(tl, sp.lead_pad) == fonts.sans_family_name());
        CHECK(query_family_name(tl, sp.trail_pad) == fonts.sans_family_name());
        CHECK_EQ(query_font_size(tl, sp.lead_pad), theme.typography.inline_code_dip);
        CHECK_EQ(query_font_size(tl, sp.trail_pad), theme.typography.inline_code_dip);

        // Inner code glyphs shape in bundled IBM Plex Mono at inline_code_dip.
        CHECK(query_family_name(tl, sp.inner_start) == fonts.mono_family_name());
        CHECK_EQ(query_font_size(tl, sp.inner_start), theme.typography.inline_code_dip);

        // Pill rect spans the full padded range [lead_pad .. trail_pad].
        DWRITE_HIT_TEST_METRICS full_m{};
        UINT32 count = 0;
        const HRESULT hr = tl->HitTestTextRange(
            sp.lead_pad, sp.inner_len + 2u, blk.text_origin_x, blk.text_origin_y, &full_m, 1u,
            &count);
        REQUIRE(SUCCEEDED(hr) && count >= 1u);
        const RectDip& pill = blk.inline_code_rects[i];
        CHECK(std::fabs(pill.x - full_m.left) <= 0.05f);
        CHECK(std::fabs(pill.width - full_m.width) <= 0.05f);
    }
}
