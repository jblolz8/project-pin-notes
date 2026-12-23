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
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace core = pin_notes::core;
namespace platform = pin_notes::platform;
namespace ui = pin_notes::ui;
namespace test_platform = pin_notes::test_platform;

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

        void* raw_bits = nullptr;
        platform::UniqueGdiObject<HBITMAP> bitmap(
            ::CreateDIBSection(dc.get(), &bmi, DIB_RGB_COLORS, &raw_bits, nullptr, 0));
        if (!bitmap || raw_bits == nullptr) {
            return;
        }

        const HGDIOBJ prev = ::SelectObject(dc.get(), bitmap.get());
        if (prev == nullptr || prev == HGDI_ERROR) {
            return;
        }

        dc_ = std::move(dc);
        bitmap_ = std::move(bitmap);
        prev_obj_ = prev;
        pixels_ = static_cast<std::uint8_t*>(raw_bits);
        width_ = width;
        height_ = height;
        byte_size_ = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
    }

    ~OffscreenBgraCanvas() noexcept {
        if (dc_ && prev_obj_ != nullptr && prev_obj_ != HGDI_ERROR) {
            ::SelectObject(dc_.get(), prev_obj_);
            prev_obj_ = nullptr;
        }
        bitmap_.reset();
        dc_.reset();
        pixels_ = nullptr;
        width_ = 0;
        height_ = 0;
        byte_size_ = 0;
    }

    OffscreenBgraCanvas(const OffscreenBgraCanvas&) = delete;
    OffscreenBgraCanvas& operator=(const OffscreenBgraCanvas&) = delete;
    OffscreenBgraCanvas(OffscreenBgraCanvas&&) = delete;
    OffscreenBgraCanvas& operator=(OffscreenBgraCanvas&&) = delete;

    bool valid() const noexcept {
        return dc_ && bitmap_ && pixels_ != nullptr && byte_size_ > 0;
    }

    HDC dc() const noexcept { return dc_.get(); }
    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }
    const std::uint8_t* pixels() const noexcept { return pixels_; }
    std::uint8_t* pixels() noexcept { return pixels_; }
    std::size_t byte_size() const noexcept { return byte_size_; }

    void fill_rgb(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept {
        if (pixels_ == nullptr) {
            return;
        }
        for (std::size_t i = 0; i < byte_size_; i += 4u) {
            pixels_[i + 0u] = b;
            pixels_[i + 1u] = g;
            pixels_[i + 2u] = r;
            pixels_[i + 3u] = 0xFFu;
        }
    }

private:
    platform::UniqueMemoryDc dc_{};
    platform::UniqueGdiObject<HBITMAP> bitmap_{};
    HGDIOBJ prev_obj_ = nullptr;
    std::uint8_t* pixels_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    std::size_t byte_size_ = 0;
};

bool is_finite_rect(const core::RectDip& r) noexcept {
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.width) &&
           std::isfinite(r.height);
}

bool is_finite_non_negative_rect(const core::RectDip& r) noexcept {
    return is_finite_rect(r) && r.x >= 0.0f && r.y >= 0.0f && r.width >= 0.0f && r.height >= 0.0f;
}

bool same_float_bits(float a, float b) noexcept {
    std::uint32_t bits_a = 0;
    std::uint32_t bits_b = 0;
    std::memcpy(&bits_a, &a, sizeof(bits_a));
    std::memcpy(&bits_b, &b, sizeof(bits_b));
    return bits_a == bits_b;
}

bool same_rect_bits(const core::RectDip& a, const core::RectDip& b) noexcept {
    return same_float_bits(a.x, b.x) && same_float_bits(a.y, b.y) &&
           same_float_bits(a.width, b.width) && same_float_bits(a.height, b.height);
}

bool is_identity_transform(const D2D1_MATRIX_3X2_F& tx) noexcept {
    return tx._11 == 1.0f && tx._12 == 0.0f && tx._21 == 0.0f && tx._22 == 1.0f &&
           tx._31 == 0.0f && tx._32 == 0.0f;
}

std::string make_numbered_words(std::string_view prefix, int count) {
    std::string out;
    for (int i = 1; i <= count; ++i) {
        if (i > 1) {
            out.push_back(' ');
        }
        out.append(prefix);
        const int d100 = (i / 100) % 10;
        const int d10 = (i / 10) % 10;
        const int d1 = i % 10;
        out.push_back(static_cast<char>('0' + d100));
        out.push_back(static_cast<char>('0' + d10));
        out.push_back(static_cast<char>('0' + d1));
    }
    return out;
}

core::RenderBlock make_text_block(core::BlockKind kind,
                                  std::string_view text,
                                  std::uint8_t heading_level = 0,
                                  std::uint32_t quote_depth = 0,
                                  std::uint32_t list_depth = 0,
                                  std::uint32_t enclosing_list_count = 0) {
    core::RenderBlock blk{};
    blk.kind = kind;
    blk.heading_level = heading_level;
    blk.quote_depth = quote_depth;
    blk.list_depth = list_depth;
    blk.enclosing_list_count = enclosing_list_count;
    if (!text.empty()) {
        blk.inlines.push_back(core::InlineSpan{std::string(text), core::InlineStyle::None, ""});
    }
    return blk;
}

core::ParsedDocument build_nesting_cap_doc() {
    core::ParsedDocument doc{};
    doc.ok = true;
    doc.blocks.reserve(20u);

    // Blocks 0-2: unordered ListItem at list_depth 15, 16, 24 (all use U+25AA bullet).
    doc.blocks.push_back(
        make_text_block(core::BlockKind::ListItem, "Deep item", 0u, 0u, 15u, 0u));
    doc.blocks.push_back(
        make_text_block(core::BlockKind::ListItem, "Deep item", 0u, 0u, 16u, 0u));
    doc.blocks.push_back(
        make_text_block(core::BlockKind::ListItem, "Deep item", 0u, 0u, 24u, 0u));

    // Blocks 3-7: Paragraph with enclosing_list_count 0, 1, 15, 16, 24.
    doc.blocks.push_back(
        make_text_block(core::BlockKind::Paragraph, "Nested paragraph", 0u, 0u, 0u, 0u));
    doc.blocks.push_back(
        make_text_block(core::BlockKind::Paragraph, "Nested paragraph", 0u, 0u, 0u, 1u));
    doc.blocks.push_back(
        make_text_block(core::BlockKind::Paragraph, "Nested paragraph", 0u, 0u, 0u, 15u));
    doc.blocks.push_back(
        make_text_block(core::BlockKind::Paragraph, "Nested paragraph", 0u, 0u, 0u, 16u));
    doc.blocks.push_back(
        make_text_block(core::BlockKind::Paragraph, "Nested paragraph", 0u, 0u, 0u, 24u));

    // Blocks 8-9: CodeBlock with enclosing_list_count 16, 24.
    for (std::uint32_t enc : {16u, 24u}) {
        core::RenderBlock code{};
        code.kind = core::BlockKind::CodeBlock;
        code.code_text = "x = 1\n";
        code.enclosing_list_count = enc;
        doc.blocks.push_back(std::move(code));
    }

    // Blocks 10-12: Paragraph with quote_depth 7, 8, 12.
    doc.blocks.push_back(
        make_text_block(core::BlockKind::Paragraph, "Quoted paragraph", 0u, 7u, 0u, 0u));
    doc.blocks.push_back(
        make_text_block(core::BlockKind::Paragraph, "Quoted paragraph", 0u, 8u, 0u, 0u));
    doc.blocks.push_back(
        make_text_block(core::BlockKind::Paragraph, "Quoted paragraph", 0u, 12u, 0u, 0u));

    // Block 13: HorizontalRule with quote_depth 12.
    doc.blocks.push_back(make_text_block(core::BlockKind::HorizontalRule, "", 0u, 12u, 0u, 0u));

    // Block 14: ListItem with list_depth 16 and quote_depth 8 (clamps quote_depth to 0 at 220 DIP).
    doc.blocks.push_back(
        make_text_block(core::BlockKind::ListItem, "Tight combo", 0u, 8u, 16u, 0u));

    // Blocks 15-19: Headings with levels 0, 1, 2, 6, 7.
    constexpr std::array<std::uint8_t, 5> kHeadingLevels = {0u, 1u, 2u, 6u, 7u};
    for (std::uint8_t lvl : kHeadingLevels) {
        const std::size_t idx = doc.blocks.size();
        const std::string label = "Heading level " + std::to_string(static_cast<unsigned>(lvl));
        doc.blocks.push_back(make_text_block(core::BlockKind::Heading, label, lvl, 0u, 0u, 0u));
        doc.headings.push_back(core::ChapterHeading{lvl, label, idx});
    }

    return doc;
}

core::ParsedDocument build_seeded_200_block_doc() {
    std::mt19937 rng(1337u);
    std::uniform_int_distribution<int> quote_dist(0, 4);
    std::uniform_int_distribution<int> list_depth_dist(0, 3);
    std::uniform_int_distribution<int> heading_lvl_dist(1, 6);
    std::uniform_int_distribution<int> list_mode_dist(0, 2);
    std::uniform_int_distribution<int> style_dist(0, 7);

    constexpr std::array<core::BlockKind, 5> kKinds = {
        core::BlockKind::Heading,
        core::BlockKind::Paragraph,
        core::BlockKind::CodeBlock,
        core::BlockKind::ListItem,
        core::BlockKind::HorizontalRule,
    };

    core::ParsedDocument doc{};
    doc.ok = true;
    doc.blocks.reserve(200u);

    std::uint32_t next_ordinal = 1u;
    std::size_t next_task_offset = 100u;

    for (std::size_t i = 0; i < 200u; ++i) {
        core::RenderBlock blk{};
        blk.kind = kKinds[i % kKinds.size()];
        blk.quote_depth = static_cast<std::uint32_t>(quote_dist(rng));

        if (blk.kind == core::BlockKind::HorizontalRule) {
            doc.blocks.push_back(std::move(blk));
            continue;
        }

        if (blk.kind == core::BlockKind::CodeBlock) {
            blk.code_language = "cpp";
            blk.code_text =
                "int v" + std::to_string(i) + " = " + std::to_string(i * 3u) + ";\n"
                "// caf\xC3\xA9 \xF0\x9F\x98\x80\n";
            if ((i % 10u) == 2u) {
                blk.enclosing_list_count = 1u;
            }
            doc.blocks.push_back(std::move(blk));
            continue;
        }

        if (blk.kind == core::BlockKind::Heading) {
            const std::uint8_t lvl = static_cast<std::uint8_t>(heading_lvl_dist(rng));
            blk.heading_level = lvl;
            const std::string text =
                "Section " + std::to_string(i) + " caf\xC3\xA9 \xF0\x9F\x98\x80";
            blk.inlines.push_back(core::InlineSpan{text, core::InlineStyle::None, ""});
            blk.inlines.push_back(core::InlineSpan{" tag", core::InlineStyle::Code, ""});
            doc.headings.push_back(core::ChapterHeading{lvl, text + " tag", i});
            doc.blocks.push_back(std::move(blk));
            continue;
        }

        if (blk.kind == core::BlockKind::ListItem) {
            blk.list_depth = static_cast<std::uint32_t>(list_depth_dist(rng));
            const int mode = list_mode_dist(rng);
            if (mode == 1) {
                blk.list_ordered = true;
                blk.list_number = next_ordinal++;
            } else if (mode == 2) {
                blk.is_task = true;
                blk.task_checked = ((i / kKinds.size()) % 2u) == 0u;
                blk.task_mark_offset = next_task_offset;
                next_task_offset += 17u;
                doc.checkboxes.push_back(
                    core::CheckboxSpan{i, blk.task_mark_offset, blk.task_checked});
            }
        }

        // Compose rich mixed inline spans combining all 5 styles plus emoji and accented Latin.
        blk.inlines.push_back(core::InlineSpan{
            "Block " + std::to_string(i) + " caf\xC3\xA9 \xF0\x9F\x98\x80 ",
            core::InlineStyle::None,
            ""});

        const int style_pick = style_dist(rng);
        switch (style_pick) {
            case 0:
                blk.inlines.push_back(core::InlineSpan{"bold", core::InlineStyle::Bold, ""});
                break;
            case 1:
                blk.inlines.push_back(core::InlineSpan{"italic", core::InlineStyle::Italic, ""});
                break;
            case 2:
                blk.inlines.push_back(
                    core::InlineSpan{"strike", core::InlineStyle::Strikethrough, ""});
                break;
            case 3:
                blk.inlines.push_back(core::InlineSpan{"inline_fn()", core::InlineStyle::Code, ""});
                break;
            case 4:
                blk.inlines.push_back(core::InlineSpan{
                    "ref",
                    core::InlineStyle::Link,
                    "https://example.org/item-" + std::to_string(i)});
                break;
            case 5:
                blk.inlines.push_back(core::InlineSpan{
                    "bi",
                    core::InlineStyle::Bold | core::InlineStyle::Italic,
                    ""});
                break;
            case 6:
                blk.inlines.push_back(core::InlineSpan{
                    "b-link",
                    core::InlineStyle::Bold | core::InlineStyle::Link,
                    "https://example.org/bold-" + std::to_string(i)});
                break;
            default:
                blk.inlines.push_back(core::InlineSpan{
                    "s-code",
                    core::InlineStyle::Strikethrough | core::InlineStyle::Code,
                    ""});
                break;
        }

        blk.inlines.push_back(core::InlineSpan{
            " end \xF0\x9F\x98\x80 caf\xC3\xA9",
            core::InlineStyle::None,
            ""});

        doc.blocks.push_back(std::move(blk));
    }

    return doc;
}

}  // namespace

TEST(Slice32_Scale, HitTestStackToHeapOverflowAbove8WrappedLines) {
    // Arrange
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));
    auto d2d = create_d2d_factory();
    REQUIRE(static_cast<bool>(d2d));

    ui::FontLoader fonts;
    (void)fonts.load_default(dwrite.get());
    const ui::MarkdownRenderer renderer(dwrite.get(), &fonts, &ui::default_win98_theme());

    const std::string md =
        "[short wrapped link label](https://example.org/ctrl) and `short inline code`\n\n"
        "\xF0\x9F\x98\x80\xF0\x9F\x9A\x80 `" +
        make_numbered_words("code", 22) +
        "`\n\n"
        "\xF0\x9F\x98\x80\xF0\x9F\x9A\x80 [" +
        make_numbered_words("word", 22) + "](https://example.org/deep-wrap)";

    const core::ParsedDocument doc = core::parse_markdown(md, core::NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 3u);

    constexpr float kViewportWidth = 140.0f;
    constexpr int kCanvasWidth = 140;
    constexpr int kCanvasHeight = 640;

    // Act
    const ui::ViewLayout layout =
        renderer.build_layout(doc, core::NoteFormat::Markdown, md, kViewportWidth);

    OffscreenBgraCanvas canvas(kCanvasWidth, kCanvasHeight);
    REQUIRE(canvas.valid());
    canvas.fill_rgb(0x20u, 0x20u, 0x20u);

    auto rt = ui::create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));

    const RECT bind_rc{0, 0, kCanvasWidth, kCanvasHeight};
    REQUIRE(SUCCEEDED(rt->BindDC(canvas.dc(), &bind_rc)));
    rt->BeginDraw();
    renderer.render(
        rt.get(),
        layout,
        core::RectDip{0.0f, 0.0f, static_cast<float>(kCanvasWidth), static_cast<float>(kCanvasHeight)},
        0.0f);
    const HRESULT end_hr = rt->EndDraw();

    // Assert
    CHECK(SUCCEEDED(end_hr));
    REQUIRE(layout.blocks.size() == 3u);

    // Control block 0: fits within the 8-element stack buffer.
    const auto& ctrl_code_rects = layout.blocks[0].inline_code_rects;
    CHECK(ctrl_code_rects.size() >= 1u && ctrl_code_rects.size() <= 8u);
    for (const core::RectDip& r : ctrl_code_rects) {
        CHECK(is_finite_rect(r) && r.width > 0.0f && r.height > 0.0f);
    }

    std::size_t ctrl_link_count = 0u;
    std::vector<core::RectDip> deep_link_rects;
    for (const ui::LinkHitTarget& target : layout.link_targets) {
        if (target.href == "https://example.org/ctrl") {
            ++ctrl_link_count;
            CHECK(is_finite_rect(target.rect) && target.rect.width > 0.0f &&
                  target.rect.height > 0.0f);
        } else if (target.href == "https://example.org/deep-wrap") {
            deep_link_rects.push_back(target.rect);
        }
    }
    CHECK(ctrl_link_count >= 1u && ctrl_link_count <= 8u);

    // Overflow block 1: inline code exceeds 8 wrapped lines and retries on the heap.
    const auto& overflow_code_rects = layout.blocks[1].inline_code_rects;
    CHECK(overflow_code_rects.size() >= 10u);
    for (std::size_t i = 0; i < overflow_code_rects.size(); ++i) {
        const core::RectDip& r = overflow_code_rects[i];
        CHECK(is_finite_rect(r) && r.width > 0.0f && r.height > 0.0f);
        if (i > 0u) {
            CHECK(r.y >= overflow_code_rects[i - 1u].y);
        }
    }

    // Overflow block 2: link exceeds 8 wrapped lines and every rect is hit-testable.
    CHECK(deep_link_rects.size() >= 10u);
    for (std::size_t i = 0; i < deep_link_rects.size(); ++i) {
        const core::RectDip& r = deep_link_rects[i];
        CHECK(is_finite_rect(r) && r.width > 0.0f && r.height > 0.0f);
        if (i > 0u) {
            CHECK(r.y >= deep_link_rects[i - 1u].y);
        }

        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        const auto hit_zero = ui::hit_test_link(layout, cx, cy, 0.0f);
        CHECK(hit_zero.has_value());
        if (hit_zero.has_value()) {
            CHECK(*hit_zero == "https://example.org/deep-wrap");
        }

        const float scrolled_y = r.y - 4.0f;
        const auto hit_scrolled = ui::hit_test_link(layout, cx, cy - scrolled_y, scrolled_y);
        CHECK(hit_scrolled.has_value());
        if (hit_scrolled.has_value()) {
            CHECK(*hit_scrolled == "https://example.org/deep-wrap");
        }
    }
}

TEST(Slice32_Scale, ViewportAndNestingCapCrossingsStayBounded) {
    // Arrange
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    ui::FontLoader fonts;
    (void)fonts.load_default(dwrite.get());
    const ui::MarkdownRenderer renderer(dwrite.get(), &fonts, &ui::default_win98_theme());

    const core::ParsedDocument doc = build_nesting_cap_doc();
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 20u);
    REQUIRE(doc.headings.size() == 5u);

    constexpr std::array<float, 9> kWidths = {
        63.0f, 64.0f, 65.0f, 199.0f, 220.0f, 800.0f, 32767.0f, 32768.0f, 32769.0f};

    // Act
    std::vector<ui::ViewLayout> layouts;
    layouts.reserve(kWidths.size());
    for (float w : kWidths) {
        layouts.push_back(renderer.build_layout(doc, core::NoteFormat::Markdown, "", w));
    }

    // Assert viewport width clamping at both ends.
    const ui::ViewLayout& l63 = layouts[0];
    const ui::ViewLayout& l64 = layouts[1];
    const ui::ViewLayout& l65 = layouts[2];
    const ui::ViewLayout& l220 = layouts[4];
    const ui::ViewLayout& l800 = layouts[5];
    const ui::ViewLayout& l32767 = layouts[6];
    const ui::ViewLayout& l32768 = layouts[7];
    const ui::ViewLayout& l32769 = layouts[8];

    CHECK_EQ(l63.viewport_width_dip, 64.0f);
    CHECK_EQ(l64.viewport_width_dip, 64.0f);
    CHECK(same_float_bits(l63.content_height_dip, l64.content_height_dip));
    CHECK_EQ(l65.viewport_width_dip, 65.0f);

    CHECK_EQ(l32767.viewport_width_dip, 32767.0f);
    CHECK_EQ(l32768.viewport_width_dip, 32768.0f);
    CHECK_EQ(l32769.viewport_width_dip, 32768.0f);
    CHECK(same_float_bits(l32768.content_height_dip, l32769.content_height_dip));

    // Assert nesting depth caps at 800 DIP.
    REQUIRE(l800.blocks.size() == doc.blocks.size());
    CHECK(l800.blocks[1].text_origin_x > l800.blocks[0].text_origin_x);
    CHECK(same_float_bits(l800.blocks[2].text_origin_x, l800.blocks[1].text_origin_x));

    CHECK(l800.blocks[4].text_origin_x > l800.blocks[3].text_origin_x);
    CHECK(l800.blocks[5].text_origin_x > l800.blocks[4].text_origin_x);
    CHECK(l800.blocks[6].text_origin_x > l800.blocks[5].text_origin_x);
    CHECK(same_float_bits(l800.blocks[7].text_origin_x, l800.blocks[6].text_origin_x));

    CHECK(same_float_bits(l800.blocks[9].well_rect.x, l800.blocks[8].well_rect.x));

    CHECK_EQ(l800.blocks[10].quote_depth, 7u);
    CHECK_EQ(l800.blocks[11].quote_depth, 8u);
    CHECK_EQ(l800.blocks[12].quote_depth, 8u);
    CHECK(same_float_bits(l800.blocks[12].text_origin_x, l800.blocks[11].text_origin_x));

    // Assert quote depth collapses to 0 when list indent consumes available width at 220 DIP.
    REQUIRE(l220.blocks.size() == doc.blocks.size());
    CHECK_EQ(l220.blocks[14].quote_depth, 0u);

    // Assert geometry invariants across all 9 widths and all blocks.
    for (const ui::ViewLayout& layout : layouts) {
        CHECK(std::isfinite(layout.content_height_dip) && layout.content_height_dip >= 0.0f);
        REQUIRE(layout.blocks.size() == doc.blocks.size());
        CHECK_EQ(layout.heading_y_offsets.size(), doc.headings.size());

        for (std::size_t i = 0; i < layout.blocks.size(); ++i) {
            const ui::LaidOutBlock& b = layout.blocks[i];
            CHECK(is_finite_non_negative_rect(b.bounds));
            CHECK(is_finite_non_negative_rect(b.well_rect));
            CHECK(is_finite_non_negative_rect(b.rule_rect));
            if (i > 0u) {
                const ui::LaidOutBlock& prev = layout.blocks[i - 1u];
                CHECK(b.bounds.y >= prev.bounds.y + prev.bounds.height);
            }
            if (b.kind == core::BlockKind::Heading) {
                if (b.heading_level == 1u || b.heading_level == 2u) {
                    CHECK(!b.rule_rect.empty());
                } else {
                    CHECK(b.rule_rect.empty());
                }
            }
        }

        for (std::size_t h = 0; h < doc.headings.size(); ++h) {
            const auto scroll_y = ui::heading_scroll_y(layout, h);
            CHECK(scroll_y.has_value());
            if (scroll_y.has_value()) {
                CHECK(same_float_bits(*scroll_y, layout.blocks[doc.headings[h].block_index].bounds.y));
            }
        }
    }
}

TEST(Slice32_Scale, SeededDocumentDeterminismAndScrollCullingParity) {
    // Arrange
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));
    auto d2d = create_d2d_factory();
    REQUIRE(static_cast<bool>(d2d));

    ui::FontLoader fonts;
    (void)fonts.load_default(dwrite.get());

    const ui::MarkdownRenderer renderer_a(dwrite.get(), &fonts, &ui::default_win98_theme());
    const ui::MarkdownRenderer renderer_b(dwrite.get(), &fonts, &ui::default_win98_theme());

    const core::ParsedDocument doc = build_seeded_200_block_doc();
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 200u);
    REQUIRE(!doc.headings.empty());

    constexpr float kLayoutWidth = 480.0f;
    constexpr int kCanvasWidth = 480;
    constexpr int kCanvasHeight = 360;

    // Act: independent layout passes.
    const ui::ViewLayout layout_a =
        renderer_a.build_layout(doc, core::NoteFormat::Markdown, "", kLayoutWidth);
    const ui::ViewLayout layout_b =
        renderer_b.build_layout(doc, core::NoteFormat::Markdown, "", kLayoutWidth);

    // Assert bit-for-bit layout determinism.
    CHECK(same_float_bits(layout_a.viewport_width_dip, layout_b.viewport_width_dip));
    CHECK(same_float_bits(layout_a.content_height_dip, layout_b.content_height_dip));
    CHECK_EQ(layout_a.heading_y_offsets.size(), layout_b.heading_y_offsets.size());
    if (layout_a.heading_y_offsets.size() == layout_b.heading_y_offsets.size()) {
        for (std::size_t h = 0; h < layout_a.heading_y_offsets.size(); ++h) {
            CHECK(same_float_bits(layout_a.heading_y_offsets[h], layout_b.heading_y_offsets[h]));
        }
    }

    CHECK_EQ(layout_a.checkbox_targets.size(), layout_b.checkbox_targets.size());
    if (layout_a.checkbox_targets.size() == layout_b.checkbox_targets.size()) {
        for (std::size_t i = 0; i < layout_a.checkbox_targets.size(); ++i) {
            CHECK(same_rect_bits(layout_a.checkbox_targets[i].rect,
                                 layout_b.checkbox_targets[i].rect));
            CHECK_EQ(layout_a.checkbox_targets[i].mark_offset,
                     layout_b.checkbox_targets[i].mark_offset);
            CHECK_EQ(layout_a.checkbox_targets[i].checked, layout_b.checkbox_targets[i].checked);
        }
    }

    CHECK_EQ(layout_a.link_targets.size(), layout_b.link_targets.size());
    if (layout_a.link_targets.size() == layout_b.link_targets.size()) {
        for (std::size_t i = 0; i < layout_a.link_targets.size(); ++i) {
            CHECK(same_rect_bits(layout_a.link_targets[i].rect, layout_b.link_targets[i].rect));
            CHECK(layout_a.link_targets[i].href == layout_b.link_targets[i].href);
        }
    }

    REQUIRE(layout_a.blocks.size() == 200u);
    REQUIRE(layout_b.blocks.size() == 200u);
    for (std::size_t i = 0; i < layout_a.blocks.size(); ++i) {
        const ui::LaidOutBlock& ba = layout_a.blocks[i];
        const ui::LaidOutBlock& bb = layout_b.blocks[i];
        CHECK(same_rect_bits(ba.bounds, bb.bounds));
        CHECK(same_rect_bits(ba.well_rect, bb.well_rect));
        CHECK(same_rect_bits(ba.checkbox_rect, bb.checkbox_rect));
        CHECK(same_rect_bits(ba.rule_rect, bb.rule_rect));
        CHECK(same_float_bits(ba.text_origin_x, bb.text_origin_x));
        CHECK(same_float_bits(ba.text_origin_y, bb.text_origin_y));
        CHECK(same_float_bits(ba.marker_origin_x, bb.marker_origin_x));
        CHECK(same_float_bits(ba.marker_origin_y, bb.marker_origin_y));
        CHECK(same_float_bits(ba.quote_bar_start_x, bb.quote_bar_start_x));
        CHECK_EQ(ba.inline_code_rects.size(), bb.inline_code_rects.size());
        if (ba.inline_code_rects.size() == bb.inline_code_rects.size()) {
            for (std::size_t j = 0; j < ba.inline_code_rects.size(); ++j) {
                CHECK(same_rect_bits(ba.inline_code_rects[j], bb.inline_code_rects[j]));
            }
        }
    }

    // Assert accumulator invariants.
    CHECK(same_float_bits(layout_a.blocks[0].bounds.y, 12.0f));
    for (std::size_t i = 0; i < layout_a.blocks.size(); ++i) {
        CHECK(is_finite_non_negative_rect(layout_a.blocks[i].bounds));
        if (i > 0u) {
            const ui::LaidOutBlock& prev = layout_a.blocks[i - 1u];
            CHECK(layout_a.blocks[i].bounds.y >= prev.bounds.y + prev.bounds.height);
        }
    }
    REQUIRE(layout_a.heading_y_offsets.size() == doc.headings.size());
    for (std::size_t h = 0; h < doc.headings.size(); ++h) {
        CHECK(same_float_bits(layout_a.heading_y_offsets[h],
                              layout_a.blocks[doc.headings[h].block_index].bounds.y));
    }
    const ui::LaidOutBlock& last_block = layout_a.blocks.back();
    CHECK(same_float_bits(layout_a.content_height_dip,
                          last_block.bounds.y + last_block.bounds.height + 12.0f));

    // Scroll culling sweep & render parity.
    const float mid_scroll = layout_a.heading_y_offsets[layout_a.heading_y_offsets.size() / 2u];
    const RECT bind_rc{0, 0, kCanvasWidth, kCanvasHeight};
    const core::RectDip viewport_dip{
        0.0f, 0.0f, static_cast<float>(kCanvasWidth), static_cast<float>(kCanvasHeight)};

    OffscreenBgraCanvas before_canvas(kCanvasWidth, kCanvasHeight);
    OffscreenBgraCanvas sweep_canvas(kCanvasWidth, kCanvasHeight);
    OffscreenBgraCanvas after_canvas(kCanvasWidth, kCanvasHeight);
    REQUIRE(before_canvas.valid());
    REQUIRE(sweep_canvas.valid());
    REQUIRE(after_canvas.valid());

    before_canvas.fill_rgb(0x30u, 0x40u, 0x50u);
    sweep_canvas.fill_rgb(0x30u, 0x40u, 0x50u);
    after_canvas.fill_rgb(0x30u, 0x40u, 0x50u);

    auto rt = ui::create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));

    // Baseline render before sweep.
    REQUIRE(SUCCEEDED(rt->BindDC(before_canvas.dc(), &bind_rc)));
    rt->BeginDraw();
    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    renderer_a.render(rt.get(), layout_a, viewport_dip, mid_scroll);
    D2D1_MATRIX_3X2_F tx{};
    rt->GetTransform(&tx);
    CHECK(is_identity_transform(tx));
    CHECK(SUCCEEDED(rt->EndDraw()));
    ::GdiFlush();

    // Non-vacuity check: opaque surface fill replaced the BGRA sentinel (0x50, 0x40, 0x30).
    CHECK(before_canvas.pixels()[0] != 0x50u || before_canvas.pixels()[1] != 0x40u ||
          before_canvas.pixels()[2] != 0x30u);

    // Build deterministic 64-step scroll sweep covering exact culling seams and non-finite inputs.
    const ui::LaidOutBlock& first_b = layout_a.blocks.front();
    const ui::LaidOutBlock& mid_b = layout_a.blocks[layout_a.blocks.size() / 2u];
    const float first_top = first_b.bounds.y;
    const float first_bottom = first_b.bounds.y + first_b.bounds.height;
    const float mid_top = mid_b.bounds.y;
    const float mid_bottom = mid_b.bounds.y + mid_b.bounds.height;
    const float last_top = last_block.bounds.y;
    const float last_bottom = last_block.bounds.y + last_block.bounds.height;
    const float vp_h = static_cast<float>(kCanvasHeight);

    std::vector<float> scroll_samples = {
        first_top,
        first_bottom,
        first_bottom - 0.5f,
        first_top + 0.5f,
        mid_top,
        mid_bottom,
        mid_bottom - 0.5f,
        mid_top + 0.5f,
        mid_top - vp_h,
        mid_bottom - vp_h,
        mid_top - vp_h + 0.5f,
        mid_bottom - vp_h - 0.5f,
        last_top,
        last_bottom,
        last_bottom - 0.5f,
        last_top + 0.5f,
        last_top - vp_h,
        last_bottom - vp_h,
        -50.0f,
        0.0f,
        layout_a.content_height_dip,
        layout_a.content_height_dip + 500.0f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };
    const std::size_t extra_steps = 64u - scroll_samples.size();
    for (std::size_t s = 0; s < extra_steps; ++s) {
        const float t = static_cast<float>(s) / static_cast<float>(std::max<std::size_t>(1u, extra_steps - 1u));
        scroll_samples.push_back(t * layout_a.content_height_dip);
    }
    REQUIRE(scroll_samples.size() == 64u);

    // Execute 64-step culling sweep and assert exact identity transform after every render call.
    REQUIRE(SUCCEEDED(rt->BindDC(sweep_canvas.dc(), &bind_rc)));
    rt->BeginDraw();
    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    for (float sy : scroll_samples) {
        renderer_a.render(rt.get(), layout_a, viewport_dip, sy);
        D2D1_MATRIX_3X2_F step_tx{};
        rt->GetTransform(&step_tx);
        CHECK(is_identity_transform(step_tx));
    }
    CHECK(SUCCEEDED(rt->EndDraw()));
    ::GdiFlush();

    // Re-render baseline after sweep and verify byte-for-byte parity.
    REQUIRE(SUCCEEDED(rt->BindDC(after_canvas.dc(), &bind_rc)));
    rt->BeginDraw();
    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    renderer_a.render(rt.get(), layout_a, viewport_dip, mid_scroll);
    D2D1_MATRIX_3X2_F after_tx{};
    rt->GetTransform(&after_tx);
    CHECK(is_identity_transform(after_tx));
    CHECK(SUCCEEDED(rt->EndDraw()));
    ::GdiFlush();

    REQUIRE(before_canvas.byte_size() == after_canvas.byte_size());
    CHECK(std::memcmp(before_canvas.pixels(), after_canvas.pixels(), before_canvas.byte_size()) ==
          0);
}
