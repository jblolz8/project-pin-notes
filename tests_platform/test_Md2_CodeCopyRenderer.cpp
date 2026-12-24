#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteTypes.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/Theme.hpp"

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
#include <utility>
#include <vector>

namespace {

using pin_notes::core::BlockKind;
using pin_notes::core::NoteFormat;
using pin_notes::core::ParsedDocument;
using pin_notes::core::RectDip;
using pin_notes::core::RenderBlock;
using pin_notes::core::parse_markdown;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::test_platform::create_d2d_factory;
using pin_notes::test_platform::create_dwrite_factory;
using pin_notes::ui::CodeCopyHitTarget;
using pin_notes::ui::FontLoader;
using pin_notes::ui::LaidOutBlock;
using pin_notes::ui::MarkdownRenderer;
using pin_notes::ui::Theme;
using pin_notes::ui::ViewLayout;
using pin_notes::ui::create_dc_render_target;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::hit_test_code_copy;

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

std::size_t count_diff_pixels(const OffscreenBgraCanvas& a,
                              const OffscreenBgraCanvas& b,
                              const RectDip& region) noexcept {
    if (!a.valid() || !b.valid() || region.empty()) {
        return 0u;
    }
    const int max_w = std::min(a.width, b.width);
    const int max_h = std::min(a.height, b.height);
    const int x0 = std::max(0, static_cast<int>(std::floor(region.x)));
    const int y0 = std::max(0, static_cast<int>(std::floor(region.y)));
    const int x1 = std::min(max_w, static_cast<int>(std::ceil(region.x + region.width)));
    const int y1 = std::min(max_h, static_cast<int>(std::ceil(region.y + region.height)));
    std::size_t diff = 0u;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const auto pa = a.pixel_at(x, y);
            const auto pb = b.pixel_at(x, y);
            if (pa.r != pb.r || pa.g != pb.g || pa.b != pb.b) {
                ++diff;
            }
        }
    }
    return diff;
}

bool render_to_canvas(ID2D1DCRenderTarget* rt,
                      OffscreenBgraCanvas& canvas,
                      const MarkdownRenderer& renderer,
                      const ViewLayout& layout,
                      float scroll_y_dip,
                      std::optional<std::size_t> copied_block_index) noexcept {
    if (rt == nullptr || !canvas.valid()) {
        return false;
    }
    const RECT bind_rc{0, 0, canvas.width, canvas.height};
    if (FAILED(rt->BindDC(canvas.dc.get(), &bind_rc))) {
        return false;
    }
    const RectDip vp{0.0f, 0.0f, static_cast<float>(canvas.width),
                     static_cast<float>(canvas.height)};
    rt->BeginDraw();
    renderer.render(rt, layout, vp, scroll_y_dip, copied_block_index);
    const HRESULT hr = rt->EndDraw();
    ::GdiFlush();
    return SUCCEEDED(hr);
}

bool near_eq(float a, float b, float eps = 0.01f) noexcept {
    return std::fabs(a - b) <= eps;
}

bool is_strictly_inside(const RectDip& inner, const RectDip& outer, float eps = 0.01f) noexcept {
    if (inner.empty() || outer.empty()) {
        return false;
    }
    return inner.x >= outer.x + eps &&
           inner.y >= outer.y + eps &&
           (inner.x + inner.width) <= (outer.x + outer.width) - eps &&
           (inner.y + inner.height) <= (outer.y + outer.height) - eps;
}

bool rects_overlap(const RectDip& a, const RectDip& b) noexcept {
    constexpr float kEps = 0.01f;
    if (a.empty() || b.empty()) {
        return false;
    }
    return (a.x < b.x + b.width - kEps) && (a.x + a.width > b.x + kEps) &&
           (a.y < b.y + b.height - kEps) && (a.y + a.height > b.y + kEps);
}

bool is_identity_matrix(const D2D1_MATRIX_3X2_F& m) noexcept {
    return m._11 == 1.0f && m._12 == 0.0f &&
           m._21 == 0.0f && m._22 == 1.0f &&
           m._31 == 0.0f && m._32 == 0.0f;
}

std::string make_120_block_markdown() {
    std::string lang64;
    lang64.reserve(64u);
    while (lang64.size() < 64u) {
        lang64.append("lang-tag-0123456");
    }
    lang64.resize(64u);

    std::string md;
    md.reserve(8192u);
    for (int i = 0; i < 60; ++i) {
        switch (i % 5) {
            case 0:
                // (a) empty body
                md.append("## Heading ");
                md.append(std::to_string(i));
                md.append("\n\n```\n```\n\n");
                break;
            case 1:
                // (b) 10-line body
                md.append("Paragraph ");
                md.append(std::to_string(i));
                md.append(".\n\n```cpp\n");
                for (int line = 0; line < 10; ++line) {
                    md.append("int v_");
                    md.append(std::to_string(i));
                    md.append("_");
                    md.append(std::to_string(line));
                    md.append(" = ");
                    md.append(std::to_string(line));
                    md.append(";\n");
                }
                md.append("```\n\n");
                break;
            case 2:
                // (c) 64-char language tag
                md.append("### Heading ");
                md.append(std::to_string(i));
                md.append("\n\n```");
                md.append(lang64);
                md.append("\nvalue = ");
                md.append(std::to_string(i));
                md.append(";\n```\n\n");
                break;
            case 3:
                // (d) quoted depth 2
                md.append("Paragraph ");
                md.append(std::to_string(i));
                md.append(".\n\n> > ```python\n> > val = ");
                md.append(std::to_string(i));
                md.append("\n> > ```\n\n");
                break;
            case 4:
            default:
                // (e) nested inside checked task item (dimmed == true)
                md.append("- [x] Done task ");
                md.append(std::to_string(i));
                md.append("\n\n  ```js\n  const n = ");
                md.append(std::to_string(i));
                md.append(";\n  ```\n\n");
                break;
        }
    }
    return md;
}

}  // namespace

TEST(Md2_CodeCopy, LazyCopyLabelsSourceBlockIsolationMoveAndDeviceLossSurvival) {
    // Arrange
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const Theme& theme = default_win98_theme();
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    // Part A: Lazy COM label allocation on code-free Markdown document.
    constexpr std::string_view kNoCodeMd = "# Only Heading\n\nBody paragraph.\n";
    const ParsedDocument no_code_doc = parse_markdown(kNoCodeMd, NoteFormat::Markdown);
    REQUIRE(no_code_doc.ok);

    const ViewLayout no_code_layout =
        renderer.build_layout(no_code_doc, NoteFormat::Markdown, kNoCodeMd, 520.0f);
    CHECK(no_code_layout.code_copy_targets.empty());
    CHECK(no_code_layout.copy_label_layout.get() == nullptr);
    CHECK(no_code_layout.copied_label_layout.get() == nullptr);

    // Part B: source_block_index isolation, move semantics, and render-target replacement.
    constexpr std::string_view kMd =
        "# Title\n\n"
        "```cpp\n"
        "int a = 1;\n"
        "```\n\n"
        "Between.\n\n"
        "```json\n"
        "{\"b\":2}\n"
        "```\n\n"
        "> ```python\n"
        "> x = 1\n"
        "> ```\n";
    const ParsedDocument doc = parse_markdown(kMd, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 5u);

    ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 520.0f);
    REQUIRE(layout.blocks.size() == 5u);
    REQUIRE(layout.code_copy_targets.size() == 3u);

    constexpr std::array<std::size_t, 3> kExpectedIndices = {1u, 3u, 4u};
    for (std::size_t i = 0u; i < kExpectedIndices.size(); ++i) {
        const CodeCopyHitTarget& target = layout.code_copy_targets[i];
        CHECK_EQ(target.block_index, kExpectedIndices[i]);
        REQUIRE(target.block_index < layout.blocks.size());
        CHECK_EQ(layout.blocks[target.block_index].source_block_index, target.block_index);
        CHECK_EQ(doc.blocks[target.block_index].kind, BlockKind::CodeBlock);
    }
    CHECK(layout.copy_label_layout.get() != nullptr);
    CHECK(layout.copied_label_layout.get() != nullptr);

    const CodeCopyHitTarget t0 = layout.code_copy_targets[0];  // block 1
    const CodeCopyHitTarget t1 = layout.code_copy_targets[1];  // block 3
    const CodeCopyHitTarget t2 = layout.code_copy_targets[2];  // block 4

    constexpr int kW = 520;
    constexpr int kH = 480;
    REQUIRE(layout.content_height_dip <= static_cast<float>(kH));

    auto rt1 = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt1));

    OffscreenBgraCanvas base_pixels(kW, kH);
    OffscreenBgraCanvas copied3_pixels(kW, kH);
    OffscreenBgraCanvas copied0_pixels(kW, kH);
    OffscreenBgraCanvas copied_max_pixels(kW, kH);
    REQUIRE(base_pixels.valid());
    REQUIRE(copied3_pixels.valid());
    REQUIRE(copied0_pixels.valid());
    REQUIRE(copied_max_pixels.valid());

    // Act
    REQUIRE(render_to_canvas(rt1.get(), base_pixels, renderer, layout, 0.0f, std::nullopt));
    REQUIRE(render_to_canvas(rt1.get(), copied3_pixels, renderer, layout, 0.0f, std::size_t{3}));
    REQUIRE(render_to_canvas(rt1.get(), copied0_pixels, renderer, layout, 0.0f, std::size_t{0}));
    REQUIRE(render_to_canvas(rt1.get(), copied_max_pixels, renderer, layout, 0.0f,
                             std::numeric_limits<std::size_t>::max()));

    // Assert isolation of copied state by source_block_index.
    CHECK(count_diff_pixels(copied3_pixels, base_pixels, t1.rect) > 25u);
    CHECK_EQ(count_diff_pixels(copied3_pixels, base_pixels, t0.rect), std::size_t{0});
    CHECK_EQ(count_diff_pixels(copied3_pixels, base_pixels, t2.rect), std::size_t{0});

    CHECK_EQ(count_diff_pixels(copied0_pixels, base_pixels, t0.rect), std::size_t{0});
    CHECK_EQ(count_diff_pixels(copied0_pixels, base_pixels, t1.rect), std::size_t{0});
    CHECK_EQ(count_diff_pixels(copied0_pixels, base_pixels, t2.rect), std::size_t{0});

    CHECK_EQ(count_diff_pixels(copied_max_pixels, base_pixels, t0.rect), std::size_t{0});
    CHECK_EQ(count_diff_pixels(copied_max_pixels, base_pixels, t1.rect), std::size_t{0});
    CHECK_EQ(count_diff_pixels(copied_max_pixels, base_pixels, t2.rect), std::size_t{0});

    // Move ViewLayout, destroy rt1, recreate rt2, and verify pixel-identical output in t1.rect.
    ViewLayout moved = std::move(layout);
    rt1.reset();
    auto rt2 = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt2));

    OffscreenBgraCanvas moved_pixels(kW, kH);
    REQUIRE(moved_pixels.valid());
    REQUIRE(render_to_canvas(rt2.get(), moved_pixels, renderer, moved, 0.0f, std::size_t{3}));
    CHECK_EQ(count_diff_pixels(moved_pixels, copied3_pixels, t1.rect), std::size_t{0});

    // Quoted block 4 containment and hit-test checks in moved layout.
    REQUIRE(moved.blocks.size() == 5u);
    const LaidOutBlock& quoted_blk = moved.blocks[4];
    CHECK(quoted_blk.well_rect.x > quoted_blk.quote_bar_start_x);
    CHECK(is_strictly_inside(quoted_blk.copy_btn_rect, quoted_blk.code_header_rect));
    CHECK(is_strictly_inside(quoted_blk.copy_btn_rect, quoted_blk.well_rect));

    const float q_btn_cx = quoted_blk.copy_btn_rect.x + quoted_blk.copy_btn_rect.width * 0.5f;
    const float q_btn_cy = quoted_blk.copy_btn_rect.y + quoted_blk.copy_btn_rect.height * 0.5f;
    const auto hit_q = hit_test_code_copy(moved, q_btn_cx, q_btn_cy, 0.0f);
    REQUIRE(hit_q.has_value());
    CHECK_EQ(*hit_q, std::size_t{4});
    CHECK(!hit_test_code_copy(moved, quoted_blk.quote_bar_start_x + 2.0f, q_btn_cy, 0.0f)
               .has_value());
}

TEST(Md2_CodeCopy, NarrowViewportWidthThresholdsContainmentQuotedAndDegenerateBlocks) {
    // Arrange
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const Theme& theme = default_win98_theme();
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    constexpr std::string_view kDocAMd =
        "```powershell-script-with-a-very-long-language-identifier-to-test-clipping-and-thresholds\n"
        "x\n"
        "```\n";
    const ParsedDocument doc_a = parse_markdown(kDocAMd, NoteFormat::Markdown);
    REQUIRE(doc_a.ok);
    REQUIRE(doc_a.blocks.size() == 1u);

    ParsedDocument doc_b{};
    doc_b.ok = true;
    {
        RenderBlock b0{};
        b0.kind = BlockKind::CodeBlock;
        b0.quote_depth = 2u;
        b0.enclosing_list_count = 1u;
        b0.code_language = "typescript";
        b0.code_text = "const a = 1;\n";
        doc_b.blocks.push_back(std::move(b0));

        RenderBlock b1{};
        b1.kind = BlockKind::CodeBlock;
        b1.code_language = "cpp";
        b1.code_text = "";
        doc_b.blocks.push_back(std::move(b1));

        RenderBlock b2{};
        b2.kind = BlockKind::CodeBlock;
        b2.code_language = "";
        b2.code_text = "\n";
        doc_b.blocks.push_back(std::move(b2));

        RenderBlock b3{};
        b3.kind = BlockKind::CodeBlock;
        b3.code_language = "\xFF\xFE";
        b3.code_text = "";
        doc_b.blocks.push_back(std::move(b3));
    }

    auto verify_code_block_invariants = [&](const ViewLayout& layout) {
        for (const LaidOutBlock& blk : layout.blocks) {
            if (blk.kind != BlockKind::CodeBlock) {
                continue;
            }
            CHECK(!blk.copy_btn_rect.empty());
            CHECK(blk.copy_btn_rect.width >= 24.0f - 0.01f);
            CHECK(is_strictly_inside(blk.copy_btn_rect, blk.code_header_rect));
            CHECK(is_strictly_inside(blk.copy_btn_rect, blk.well_rect));
            CHECK(blk.copy_btn_rect.y + blk.copy_btn_rect.height <= blk.text_origin_y + 0.01f);
            CHECK(blk.well_rect.x + blk.well_rect.width <= blk.bounds.x + blk.bounds.width + 0.01f);
            if (blk.code_lang_layout.get() != nullptr) {
                const float lang_right = blk.copy_btn_rect.x - 4.0f;
                CHECK(blk.text_origin_x < lang_right);
                CHECK(blk.code_lang_layout->GetMaxWidth() <=
                      (lang_right - blk.text_origin_x) + 0.01f);
            }
        }
    };

    // Act & Assert: Doc A width threshold sweep.
    constexpr std::array<float, 13> kDocAWidths = {
        -0.0f, 0.0f, 40.0f, 63.0f, 64.0f, 79.0f, 80.0f, 87.0f, 88.0f, 105.0f, 106.0f, 160.0f,
        680.0f};
    for (const float vp : kDocAWidths) {
        const ViewLayout layout = renderer.build_layout(doc_a, NoteFormat::Markdown, kDocAMd, vp);
        REQUIRE(layout.blocks.size() == 1u);
        CHECK_EQ(layout.code_copy_targets.size(), std::size_t{1});
        verify_code_block_invariants(layout);

        const LaidOutBlock& blk = layout.blocks[0];
        if (vp <= 64.0f) {
            CHECK(near_eq(blk.copy_btn_rect.width, 24.0f));
            CHECK(blk.code_lang_layout.get() == nullptr);
        } else if (vp == 87.0f) {
            CHECK(near_eq(blk.copy_btn_rect.width, 47.0f));
        } else if (vp == 88.0f) {
            CHECK(near_eq(blk.copy_btn_rect.width, 48.0f));
        } else if (vp == 105.0f) {
            CHECK(blk.code_lang_layout.get() == nullptr);
        } else if (vp == 106.0f) {
            CHECK(blk.code_lang_layout.get() != nullptr);
        }
    }

    // Act & Assert: Doc B synthetic degenerate blocks sweep.
    constexpr std::array<float, 5> kDocBWidths = {64.0f, 80.0f, 120.0f, 240.0f, 520.0f};
    for (const float vp : kDocBWidths) {
        const ViewLayout layout = renderer.build_layout(doc_b, NoteFormat::Markdown, "", vp);
        REQUIRE(layout.blocks.size() == 4u);
        CHECK_EQ(layout.code_copy_targets.size(), std::size_t{4});
        verify_code_block_invariants(layout);
    }

    // Detailed assertions on Doc B at 240.0f DIP + clean offscreen render.
    const ViewLayout layout_b240 = renderer.build_layout(doc_b, NoteFormat::Markdown, "", 240.0f);
    REQUIRE(layout_b240.blocks.size() == 4u);
    CHECK(layout_b240.blocks[1].text_layout.get() == nullptr);
    bool block1_target_found = false;
    for (const CodeCopyHitTarget& target : layout_b240.code_copy_targets) {
        if (target.block_index == 1u) {
            block1_target_found = !target.rect.empty();
            break;
        }
    }
    CHECK(block1_target_found);
    CHECK(layout_b240.blocks[3].code_lang_layout.get() != nullptr);

    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    OffscreenBgraCanvas canvas(240, 360);
    REQUIRE(canvas.valid());
    CHECK(render_to_canvas(rt.get(), canvas, renderer, layout_b240, 0.0f, std::nullopt));
}

TEST(Md2_CodeCopy, HalfOpenHitTestEdgesFloatOverflowAndPlainTextSuppression) {
    // Arrange
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const Theme& theme = default_win98_theme();
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &theme);

    constexpr std::string_view kMd = "```cpp\nint x = 1;\n```\n";
    const ParsedDocument doc = parse_markdown(kMd, NoteFormat::Markdown);
    REQUIRE(doc.ok);

    const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 520.0f);
    REQUIRE(layout.code_copy_targets.size() == 1u);

    const RectDip r = layout.code_copy_targets[0].rect;
    const std::size_t idx = layout.code_copy_targets[0].block_index;

    // Act & Assert: Exact half-open inclusion probes.
    const auto hit_tl = hit_test_code_copy(layout, r.x, r.y, 0.0f);
    REQUIRE(hit_tl.has_value());
    CHECK_EQ(*hit_tl, idx);

    const auto hit_neg_zero = hit_test_code_copy(layout, r.x, r.y, -0.0f);
    REQUIRE(hit_neg_zero.has_value());
    CHECK_EQ(*hit_neg_zero, idx);

    const float inside_right = std::nextafter(r.x + r.width, r.x);
    const float inside_bottom = std::nextafter(r.y + r.height, r.y);
    const auto hit_br_in = hit_test_code_copy(layout, inside_right, inside_bottom, 0.0f);
    REQUIRE(hit_br_in.has_value());
    CHECK_EQ(*hit_br_in, idx);

    // Exact half-open exclusion and float overflow probes.
    const float float_max = std::numeric_limits<float>::max();
    CHECK(!hit_test_code_copy(layout, std::nextafter(r.x, -1.0f), r.y, 0.0f).has_value());
    CHECK(!hit_test_code_copy(layout, r.x, std::nextafter(r.y, -1.0f), 0.0f).has_value());
    CHECK(!hit_test_code_copy(layout, r.x + r.width, r.y, 0.0f).has_value());
    CHECK(!hit_test_code_copy(layout, r.x, r.y + r.height, 0.0f).has_value());
    CHECK(!hit_test_code_copy(layout, r.x + r.width * 0.5f, float_max, float_max).has_value());
    CHECK(!hit_test_code_copy(layout, r.x + r.width * 0.5f, -float_max, -float_max).has_value());

    // PlainText suppression.
    const ViewLayout plain_layout = renderer.build_layout(doc, NoteFormat::PlainText, kMd, 520.0f);
    CHECK(plain_layout.code_copy_targets.empty());
    CHECK(plain_layout.copy_label_layout.get() == nullptr);
    CHECK(!hit_test_code_copy(plain_layout, r.x + r.width * 0.5f, r.y + r.height * 0.5f, 0.0f)
               .has_value());
}

TEST(Md2_CodeCopy, Scale120BlocksScrollCullingDeterminismAndClipTransformBalance) {
    // Arrange
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const Theme& theme = default_win98_theme();
    const MarkdownRenderer renderer1(dwrite.get(), &fonts, &theme);
    const MarkdownRenderer renderer2(dwrite.get(), &fonts, &theme);

    const std::string md = make_120_block_markdown();
    const ParsedDocument doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 120u);

    // Act
    const ViewLayout l1 = renderer1.build_layout(doc, NoteFormat::Markdown, md, 480.0f);
    const ViewLayout l2 = renderer2.build_layout(doc, NoteFormat::Markdown, md, 480.0f);

    // Assert: counts, determinism, monotonic ordering, zero overlap, and source_block_index match.
    REQUIRE(l1.blocks.size() == 120u);
    REQUIRE(l2.blocks.size() == 120u);
    REQUIRE(l1.code_copy_targets.size() == 60u);
    REQUIRE(l2.code_copy_targets.size() == 60u);

    CHECK_EQ(l1.content_height_dip, l2.content_height_dip);
    CHECK(l1.code_copy_targets == l2.code_copy_targets);

    std::size_t dimmed_code_blocks = 0u;
    std::size_t quote2_code_blocks = 0u;
    std::optional<std::size_t> first_non_code_idx{};
    for (std::size_t i = 0u; i < l1.blocks.size(); ++i) {
        if (l1.blocks[i].kind == BlockKind::CodeBlock) {
            CHECK(l1.blocks[i].code_header_rect == l2.blocks[i].code_header_rect);
            CHECK(l1.blocks[i].copy_btn_rect == l2.blocks[i].copy_btn_rect);
            if (l1.blocks[i].dimmed) {
                ++dimmed_code_blocks;
            }
            if (l1.blocks[i].quote_depth == 2u) {
                ++quote2_code_blocks;
            }
        } else if (!first_non_code_idx.has_value()) {
            first_non_code_idx = i;
        }
    }
    CHECK_EQ(dimmed_code_blocks, std::size_t{12});
    CHECK_EQ(quote2_code_blocks, std::size_t{12});
    REQUIRE(first_non_code_idx.has_value());

    for (std::size_t i = 0u; i < l1.code_copy_targets.size(); ++i) {
        const CodeCopyHitTarget& ti = l1.code_copy_targets[i];
        REQUIRE(ti.block_index < l1.blocks.size());
        CHECK_EQ(ti.block_index, l1.blocks[ti.block_index].source_block_index);
        if (i > 0u) {
            CHECK(l1.code_copy_targets[i - 1u].rect.y < ti.rect.y);
        }
        for (std::size_t j = i + 1u; j < l1.code_copy_targets.size(); ++j) {
            CHECK(!rects_overlap(ti.rect, l1.code_copy_targets[j].rect));
        }
    }

    // Reusable 32bpp DIB (480x360) render matrix checking EndDraw success, identity transform,
    // and scroll-offset hit-testing.
    constexpr int kW = 480;
    constexpr int kH = 360;
    OffscreenBgraCanvas canvas(kW, kH);
    REQUIRE(canvas.valid());
    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    const RECT bind_rc{0, 0, kW, kH};
    const RectDip vp{0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)};
    REQUIRE(SUCCEEDED(rt->BindDC(canvas.dc.get(), &bind_rc)));

    const std::size_t first_idx = l1.code_copy_targets.front().block_index;
    const std::size_t mid_idx = l1.code_copy_targets[l1.code_copy_targets.size() / 2u].block_index;
    const std::size_t last_idx = l1.code_copy_targets.back().block_index;

    const std::array<std::optional<std::size_t>, 6> copied_cases = {
        std::nullopt,
        first_idx,
        mid_idx,
        last_idx,
        std::size_t{999999},
        *first_non_code_idx,
    };
    const std::array<float, 5> scroll_offsets = {
        0.0f,
        l1.content_height_dip * 0.25f,
        l1.content_height_dip * 0.5f,
        l1.content_height_dip,
        std::numeric_limits<float>::quiet_NaN(),
    };

    for (const float scroll_y : scroll_offsets) {
        for (const std::optional<std::size_t> copied_idx : copied_cases) {
            rt->SetTransform(D2D1::Matrix3x2F::Identity());
            rt->BeginDraw();
            renderer1.render(rt.get(), l1, vp, scroll_y, copied_idx);
            D2D1_MATRIX_3X2_F xf{};
            rt->GetTransform(&xf);
            const HRESULT hr = rt->EndDraw();
            CHECK(SUCCEEDED(hr));
            CHECK(is_identity_matrix(xf));
        }

        if (std::isfinite(scroll_y)) {
            const float vp_center_doc_y = scroll_y + static_cast<float>(kH) * 0.5f;
            const CodeCopyHitTarget* nearest = &l1.code_copy_targets.front();
            float best_dist = std::fabs((nearest->rect.y + nearest->rect.height * 0.5f) -
                                        vp_center_doc_y);
            for (const CodeCopyHitTarget& t : l1.code_copy_targets) {
                const float dist =
                    std::fabs((t.rect.y + t.rect.height * 0.5f) - vp_center_doc_y);
                if (dist < best_dist) {
                    best_dist = dist;
                    nearest = &t;
                }
            }
            const float cx = nearest->rect.x + nearest->rect.width * 0.5f;
            const float cy_vp = (nearest->rect.y + nearest->rect.height * 0.5f) - scroll_y;
            const auto hit = hit_test_code_copy(l1, cx, cy_vp, scroll_y);
            REQUIRE(hit.has_value());
            CHECK_EQ(*hit, nearest->block_index);
            CHECK(!hit_test_code_copy(l1, nearest->rect.x - 2.0f, cy_vp, scroll_y).has_value());
            CHECK(!hit_test_code_copy(
                       l1, cx, (nearest->rect.y + nearest->rect.height + 2.0f) - scroll_y, scroll_y)
                       .has_value());
        }
    }
}

TEST(Md2_CodeCopy, CustomThemePaletteTokensHonoredForInlineCodeCheckedLinkAndCodeHeaders) {
    // Arrange: override all MD-2 palette tokens with distinct sentinel RGB values.
    Theme custom = default_win98_theme();
    custom.palette.inline_code_bg = RGB(12, 234, 45);
    custom.palette.inline_code_border = RGB(210, 34, 220);
    custom.palette.hyperlink_checked = RGB(20, 175, 235);
    custom.palette.code_header_bg = RGB(240, 130, 20);
    custom.palette.code_header_bg_dimmed = RGB(165, 95, 215);

    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    const MarkdownRenderer renderer(dwrite.get(), &fonts, &custom);

    constexpr std::string_view kMd =
        "Inline `pill()` sample\n\n"
        "```cpp\nint normal = 1;\n```\n\n"
        "- [x] Done [DimLink](https://example.com)\n"
        "  ```txt\n"
        "  dimmed_code();\n"
        "  ```\n";
    const ParsedDocument doc = parse_markdown(kMd, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 4u);

    const ViewLayout layout = renderer.build_layout(doc, NoteFormat::Markdown, kMd, 520.0f);
    REQUIRE(layout.blocks.size() == 4u);
    REQUIRE(layout.blocks[0].inline_code_rects.size() == 1u);
    REQUIRE(!layout.blocks[1].code_header_rect.empty());
    REQUIRE(layout.blocks[2].dimmed);
    REQUIRE(!layout.blocks[3].code_header_rect.empty());
    REQUIRE(layout.blocks[3].dimmed);

    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    constexpr int kW = 520;
    constexpr int kH = 360;
    OffscreenBgraCanvas canvas(kW, kH);
    REQUIRE(canvas.valid());
    REQUIRE(render_to_canvas(rt.get(), canvas, renderer, layout, 0.0f, std::nullopt));

    auto count_near_rgb = [&](const RectDip& r, COLORREF target, int tol) -> std::size_t {
        const int tr = static_cast<int>(GetRValue(target));
        const int tg = static_cast<int>(GetGValue(target));
        const int tb = static_cast<int>(GetBValue(target));
        const int x0 = std::max(0, static_cast<int>(std::floor(r.x)) - 1);
        const int y0 = std::max(0, static_cast<int>(std::floor(r.y)) - 1);
        const int x1 = std::min(kW, static_cast<int>(std::ceil(r.x + r.width)) + 1);
        const int y1 = std::min(kH, static_cast<int>(std::ceil(r.y + r.height)) + 1);
        std::size_t hits = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const auto p = canvas.pixel_at(x, y);
                if (std::abs(static_cast<int>(p.r) - tr) <= tol &&
                    std::abs(static_cast<int>(p.g) - tg) <= tol &&
                    std::abs(static_cast<int>(p.b) - tb) <= tol) {
                    ++hits;
                }
            }
        }
        return hits;
    };

    // Assert every custom sentinel token is visibly honored in its region.
    CHECK(count_near_rgb(layout.blocks[0].inline_code_rects[0], custom.palette.inline_code_bg, 2) >
          20u);
    {
        // The 0.75 DIP pill border is antialiased against white/green; count magenta-shifted
        // perimeter pixels (r,b both exceed g by >20) which cannot come from text, white, or fill.
        const RectDip& pill = layout.blocks[0].inline_code_rects[0];
        const int x0 = std::max(0, static_cast<int>(std::floor(pill.x)) - 1);
        const int y0 = std::max(0, static_cast<int>(std::floor(pill.y)) - 1);
        const int x1 = std::min(kW, static_cast<int>(std::ceil(pill.x + pill.width)) + 1);
        const int y1 = std::min(kH, static_cast<int>(std::ceil(pill.y + pill.height)) + 1);
        std::size_t border_hits = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const auto p = canvas.pixel_at(x, y);
                if (static_cast<int>(p.r) > static_cast<int>(p.g) + 20 &&
                    static_cast<int>(p.b) > static_cast<int>(p.g) + 20) {
                    ++border_hits;
                }
            }
        }
        CHECK(border_hits > 20u);
    }
    CHECK(count_near_rgb(layout.blocks[1].code_header_rect, custom.palette.code_header_bg, 2) >
          200u);
    CHECK(count_near_rgb(layout.blocks[2].bounds, custom.palette.hyperlink_checked, 40) > 15u);
    CHECK(count_near_rgb(layout.blocks[3].code_header_rect, custom.palette.code_header_bg_dimmed,
                         2) > 200u);
}
