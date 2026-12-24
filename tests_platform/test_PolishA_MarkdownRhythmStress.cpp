#include "PlatformTestHelpers.hpp"
#include "TestFramework.hpp"

#include "core/LayoutModel.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/Theme.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace {

namespace core = pin_notes::core;
namespace test = pin_notes::test;
namespace test_platform = pin_notes::test_platform;
namespace ui = pin_notes::ui;

constexpr float kGeomEps = 0.001f;
constexpr float kGapTol = 0.01f;

bool rects_overlap(const core::RectDip& a, const core::RectDip& b) noexcept {
    return !a.empty() && !b.empty() && (a.x < b.x + b.width) && (b.x < a.x + a.width) &&
           (a.y < b.y + b.height) && (b.y < a.y + a.height);
}

bool rect_contained_in(const core::RectDip& inner, const core::RectDip& outer) noexcept {
    return !inner.empty() && !outer.empty() && inner.x >= outer.x - kGeomEps &&
           inner.y >= outer.y - kGeomEps &&
           (inner.x + inner.width) <= (outer.x + outer.width + kGeomEps) &&
           (inner.y + inner.height) <= (outer.y + outer.height + kGeomEps);
}

bool is_finite_non_negative(float value) noexcept {
    return std::isfinite(value) && value >= 0.0f;
}

bool rect_is_finite_non_negative(const core::RectDip& r) noexcept {
    return is_finite_non_negative(r.x) && is_finite_non_negative(r.y) &&
           is_finite_non_negative(r.width) && is_finite_non_negative(r.height);
}

bool same_float_bits(float a, float b) noexcept {
    return std::memcmp(&a, &b, sizeof(float)) == 0;
}

bool same_rect_bits(const core::RectDip& a, const core::RectDip& b) noexcept {
    return same_float_bits(a.x, b.x) && same_float_bits(a.y, b.y) &&
           same_float_bits(a.width, b.width) && same_float_bits(a.height, b.height);
}

void verify_all_target_hit_tests(test::TestContext& _ctx,
                                 const ui::ViewLayout& layout,
                                 float scroll_y) {
    for (const ui::CheckboxHitTarget& target : layout.checkbox_targets) {
        const float cx = target.rect.x + target.rect.width * 0.5f;
        const float cy = target.rect.y + target.rect.height * 0.5f;
        const auto hit = ui::hit_test_checkbox(layout, cx, cy - scroll_y, scroll_y);
        CHECK(hit.has_value());
        if (hit.has_value()) {
            CHECK_EQ(*hit, target.mark_offset);
        }
    }

    for (const ui::LinkHitTarget& target : layout.link_targets) {
        const float cx = target.rect.x + target.rect.width * 0.5f;
        const float cy = target.rect.y + target.rect.height * 0.5f;
        const auto hit = ui::hit_test_link(layout, cx, cy - scroll_y, scroll_y);
        CHECK(hit.has_value());
        if (hit.has_value()) {
            CHECK_EQ(*hit, std::string_view{target.href});
        }
    }
}

void verify_checkbox_and_link_non_overlap(test::TestContext& _ctx,
                                          const ui::ViewLayout& layout) {
    for (std::size_t i = 0u; i < layout.checkbox_targets.size(); ++i) {
        for (std::size_t j = i + 1u; j < layout.checkbox_targets.size(); ++j) {
            CHECK(!rects_overlap(layout.checkbox_targets[i].rect,
                                 layout.checkbox_targets[j].rect));
        }
        for (const ui::LinkHitTarget& link : layout.link_targets) {
            CHECK(!rects_overlap(layout.checkbox_targets[i].rect, link.rect));
        }
    }
}

std::string build_dense_240_block_markdown() {
    std::string md;
    md.reserve(32768u);
    for (std::size_t k = 0u; k < 30u; ++k) {
        const std::string idx = std::to_string(k);
        const std::size_t depth = (k % 8u) + 1u;

        // 1. H1 heading
        md.append("# S");
        md.append(idx);
        md.append("\n\n");

        // 2-3. Two consecutive non-quoted flat multi-line wrapped paragraphs
        md.append("Alpha ");
        md.append(idx);
        md.append(" wraps cleanly across lines with steady spacing and clear rhythm.\n\n");

        md.append("Beta ");
        md.append(idx);
        md.append(" follows alpha directly to verify five DIP vertical block spacing.\n\n");

        // 4. H2 heading
        md.append("## T");
        md.append(idx);
        md.append("\n\n");

        // 5-7. Three consecutive flat task items with inline code and links
        md.append("- [ ] T");
        md.append(idx);
        md.append("a `c");
        md.append(idx);
        md.append("` [l");
        md.append(idx);
        md.append("a](https://example.com/");
        md.append(idx);
        md.append("a)\n");

        md.append("- [x] T");
        md.append(idx);
        md.append("b `c");
        md.append(idx);
        md.append("` [l");
        md.append(idx);
        md.append("b](https://example.com/");
        md.append(idx);
        md.append("b)\n");

        md.append("- [ ] T");
        md.append(idx);
        md.append("c `c");
        md.append(idx);
        md.append("` [l");
        md.append(idx);
        md.append("c](https://example.com/");
        md.append(idx);
        md.append("c)\n\n");

        // 8. Nested blockquote cycling depths 1..8
        md.append(depth, '>');
        md.append(" Q");
        md.append(std::to_string(depth));
        md.append(" #");
        md.append(idx);
        md.append(" nested quote block.\n\n");
    }
    return md;
}

}  // namespace

TEST(SlicePolishA_MarkdownAlignment,
     PlainTextPaddingAndTightenedMixedTargets_DisjointAndExactHitTests) {
    namespace core = pin_notes::core;
    namespace test_platform = pin_notes::test_platform;
    namespace ui = pin_notes::ui;

    // Arrange
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(dwrite.get() != nullptr);

    ui::FontLoader font_loader;
    (void)font_loader.load_default(dwrite.get());
    const ui::MarkdownRenderer renderer(dwrite.get(), &font_loader, &ui::default_win98_theme());

    // Part A: PlainText padding origin
    constexpr std::string_view kPlainBody = "Plain line 1\nPlain line 2\n";
    const core::ParsedDocument plain_doc =
        core::parse_markdown(kPlainBody, core::NoteFormat::PlainText);
    const ui::ViewLayout plain_layout =
        renderer.build_layout(plain_doc, core::NoteFormat::PlainText, kPlainBody, 460.0f);

    REQUIRE(!plain_layout.blocks.empty());
    CHECK_EQ(plain_layout.blocks[0].bounds.x, ui::kNotePagePaddingXDip);
    CHECK_EQ(plain_layout.blocks[0].bounds.y, ui::kNotePagePaddingYDip);

    // Part B: Markdown tightened mixed targets across narrow and wide widths
    constexpr std::string_view kMixedMarkdown =
        "# Heading One With `code`\n\n"
        "- [ ] [Alpha Link](https://a.example) with `x`\n"
        "- [x] [Beta Link](https://b.example)\n"
        "- [ ] \n\n"
        "## Second Heading\n\n"
        "Paragraph with [Gamma](https://c.example).\n";

    const core::ParsedDocument md_doc =
        core::parse_markdown(kMixedMarkdown, core::NoteFormat::Markdown);
    REQUIRE(md_doc.ok);
    REQUIRE(!md_doc.blocks.empty());
    REQUIRE(!md_doc.headings.empty());

    constexpr std::array<float, 4> kWidths = {0.0f, 64.0f, 120.0f, 460.0f};
    for (const float raw_width : kWidths) {
        // Act
        const ui::ViewLayout layout =
            renderer.build_layout(md_doc, core::NoteFormat::Markdown, kMixedMarkdown, raw_width);

        // Assert
        if (raw_width == 0.0f) {
            CHECK_EQ(layout.viewport_width_dip, 64.0f);
        }
        REQUIRE(!layout.blocks.empty());
        CHECK_EQ(layout.blocks[0].bounds.x, ui::kNotePagePaddingXDip);
        CHECK_EQ(layout.blocks[0].bounds.y, ui::kNotePagePaddingYDip);

        for (std::size_t i = 0u; i + 1u < layout.blocks.size(); ++i) {
            const core::RectDip& curr = layout.blocks[i].bounds;
            const core::RectDip& next = layout.blocks[i + 1u].bounds;
            CHECK(curr.y + curr.height < next.y);
        }

        for (const ui::LaidOutBlock& block : layout.blocks) {
            if (block.kind == core::BlockKind::Heading &&
                (block.heading_level == 1u || block.heading_level == 2u)) {
                CHECK(!block.rule_rect.empty());
                CHECK(rect_contained_in(block.rule_rect, block.bounds));
            }
        }

        CHECK_EQ(layout.heading_y_offsets.size(), md_doc.headings.size());
        for (std::size_t h = 0u; h < md_doc.headings.size(); ++h) {
            const std::size_t block_idx = md_doc.headings[h].block_index;
            CHECK(block_idx < layout.blocks.size());
            const auto scroll_opt = ui::heading_scroll_y(layout, h);
            CHECK(scroll_opt.has_value());
            if (scroll_opt.has_value() && block_idx < layout.blocks.size()) {
                CHECK_EQ(*scroll_opt, layout.blocks[block_idx].bounds.y);
            }
        }

        CHECK_EQ(layout.checkbox_targets.size(), std::size_t{3});
        CHECK(layout.link_targets.size() >= std::size_t{3});

        verify_checkbox_and_link_non_overlap(_ctx, layout);

        if (layout.checkbox_targets.size() == std::size_t{3}) {
            for (std::size_t i = 0u; i + 1u < layout.checkbox_targets.size(); ++i) {
                const core::RectDip& curr = layout.checkbox_targets[i].rect;
                const core::RectDip& next = layout.checkbox_targets[i + 1u].rect;
                CHECK(curr.y + curr.height + 2.0f <= next.y + kGeomEps);
            }
        }

        for (const ui::CheckboxHitTarget& cb : layout.checkbox_targets) {
            for (const ui::LaidOutBlock& block : layout.blocks) {
                for (const core::RectDip& code_rc : block.inline_code_rects) {
                    CHECK(!rects_overlap(cb.rect, code_rc));
                }
                if (block.kind == core::BlockKind::Heading && !block.rule_rect.empty()) {
                    CHECK(!rects_overlap(cb.rect, block.rule_rect));
                }
            }
        }

        for (std::size_t i = 0u; i < layout.link_targets.size(); ++i) {
            for (std::size_t j = i + 1u; j < layout.link_targets.size(); ++j) {
                if (layout.link_targets[i].href != layout.link_targets[j].href) {
                    CHECK(!rects_overlap(layout.link_targets[i].rect,
                                         layout.link_targets[j].rect));
                }
            }
        }

        verify_all_target_hit_tests(_ctx, layout, 0.0f);
    }
}

TEST(SlicePolishA_MarkdownAlignment, TightGapChecklistReflowAndToggleRoundTrip_ExactLayoutIdentity) {
    namespace core = pin_notes::core;
    namespace test_platform = pin_notes::test_platform;
    namespace ui = pin_notes::ui;

    // Arrange
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(dwrite.get() != nullptr);

    ui::FontLoader font_loader;
    (void)font_loader.load_default(dwrite.get());
    const ui::MarkdownRenderer renderer(dwrite.get(), &font_loader, &ui::default_win98_theme());

    constexpr std::string_view kMarkdown =
        "- [ ] `a` [One](https://one.example)\n"
        "- [x] `b` [Two](https://two.example)\n"
        "- [ ] [Wrapped link text here](https://three.example)\n\n"
        "Paragraph [Four](https://four.example)\n\n"
        "## Head\n\n"
        "- [ ] [Five](https://five.example)\n";

    core::NoteStore store;
    const core::NoteId note_id = store.create_temporary_note();
    REQUIRE(note_id != core::kInvalidNoteId);
    CHECK(store.effective_format(note_id) == core::NoteFormat::Markdown);
    REQUIRE(store.update_body(note_id, kMarkdown));

    const core::NoteRecord* rec = store.find(note_id);
    REQUIRE(rec != nullptr);
    const core::ParsedDocument doc_initial =
        core::parse_markdown(rec->body, core::NoteFormat::Markdown);
    REQUIRE(doc_initial.ok);

    // Act 1: Initial narrow layout at 260 DIP
    const ui::ViewLayout layout_narrow_initial =
        renderer.build_layout(doc_initial, core::NoteFormat::Markdown, rec->body, 260.0f);

    // Assert 1: Padding origin, non-overlap, inline code separation, and scroll-offset hit-tests
    REQUIRE(layout_narrow_initial.blocks.size() >= std::size_t{2});
    CHECK_EQ(layout_narrow_initial.blocks[0].bounds.x, ui::kNotePagePaddingXDip);
    CHECK_EQ(layout_narrow_initial.blocks[0].bounds.y, ui::kNotePagePaddingYDip);
    REQUIRE(layout_narrow_initial.checkbox_targets.size() == std::size_t{4});
    verify_checkbox_and_link_non_overlap(_ctx, layout_narrow_initial);

    CHECK(!layout_narrow_initial.blocks[0].inline_code_rects.empty());
    for (const core::RectDip& code0 : layout_narrow_initial.blocks[0].inline_code_rects) {
        CHECK(!rects_overlap(code0, layout_narrow_initial.blocks[1].bounds));
        for (const core::RectDip& code1 : layout_narrow_initial.blocks[1].inline_code_rects) {
            CHECK(!rects_overlap(code0, code1));
        }
    }

    verify_all_target_hit_tests(_ctx, layout_narrow_initial, 0.0f);
    verify_all_target_hit_tests(_ctx, layout_narrow_initial, 37.5f);

    // Act 2: Toggle checkbox 0 ([ ] -> [x]), re-parse, and reflow wide at 640 DIP
    const core::CheckboxToggleResult toggle_on = store.toggle_checkbox(
        note_id, rec->content_revision, layout_narrow_initial.checkbox_targets[0].mark_offset);
    REQUIRE(toggle_on.patched);
    CHECK(toggle_on.action == core::CheckboxWriteAction::PersistTempNote);

    rec = store.find(note_id);
    REQUIRE(rec != nullptr);
    const core::ParsedDocument doc_toggled =
        core::parse_markdown(rec->body, core::NoteFormat::Markdown);
    REQUIRE(doc_toggled.ok);
    const ui::ViewLayout layout_wide_toggled =
        renderer.build_layout(doc_toggled, core::NoteFormat::Markdown, rec->body, 640.0f);

    // Assert 2: Toggled states {true, true, false, false}, non-overlap, and scroll hit-tests
    REQUIRE(layout_wide_toggled.checkbox_targets.size() == std::size_t{4});
    CHECK_EQ(layout_wide_toggled.checkbox_targets[0].checked, true);
    CHECK_EQ(layout_wide_toggled.checkbox_targets[1].checked, true);
    CHECK_EQ(layout_wide_toggled.checkbox_targets[2].checked, false);
    CHECK_EQ(layout_wide_toggled.checkbox_targets[3].checked, false);
    verify_checkbox_and_link_non_overlap(_ctx, layout_wide_toggled);
    verify_all_target_hit_tests(_ctx, layout_wide_toggled, 0.0f);
    verify_all_target_hit_tests(_ctx, layout_wide_toggled, 37.5f);

    // Act 3: Toggle checkbox 0 back ([x] -> [ ]), re-parse, and rebuild narrow at 260 DIP
    const core::CheckboxToggleResult toggle_off = store.toggle_checkbox(
        note_id, rec->content_revision, layout_wide_toggled.checkbox_targets[0].mark_offset);
    REQUIRE(toggle_off.patched);
    CHECK(toggle_off.action == core::CheckboxWriteAction::PersistTempNote);

    rec = store.find(note_id);
    REQUIRE(rec != nullptr);
    CHECK_EQ(std::string_view{rec->body}, kMarkdown);
    const core::ParsedDocument doc_final =
        core::parse_markdown(rec->body, core::NoteFormat::Markdown);
    REQUIRE(doc_final.ok);
    const ui::ViewLayout layout_narrow_final =
        renderer.build_layout(doc_final, core::NoteFormat::Markdown, rec->body, 260.0f);

    // Assert 3: Exact layout identity after round-trip
    CHECK(same_float_bits(layout_narrow_final.content_height_dip,
                          layout_narrow_initial.content_height_dip));
    CHECK(layout_narrow_final.checkbox_targets == layout_narrow_initial.checkbox_targets);
    CHECK(layout_narrow_final.link_targets == layout_narrow_initial.link_targets);
    REQUIRE(layout_narrow_final.blocks.size() == layout_narrow_initial.blocks.size());
    for (std::size_t i = 0u; i < layout_narrow_initial.blocks.size(); ++i) {
        CHECK(layout_narrow_final.blocks[i].bounds == layout_narrow_initial.blocks[i].bounds);
        CHECK(layout_narrow_final.blocks[i].inline_code_rects ==
              layout_narrow_initial.blocks[i].inline_code_rects);
    }
}

TEST(SlicePolishA_MarkdownAlignment,
     Dense240BlockTightRhythmStress_NonOverlapScrollHitTestsAndDeterminism) {
    namespace core = pin_notes::core;
    namespace test_platform = pin_notes::test_platform;
    namespace ui = pin_notes::ui;

    // Arrange
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(dwrite.get() != nullptr);

    ui::FontLoader font_loader;
    (void)font_loader.load_default(dwrite.get());
    const ui::MarkdownRenderer renderer(dwrite.get(), &font_loader, &ui::default_win98_theme());

    const std::string md = build_dense_240_block_markdown();
    const core::ParsedDocument doc = core::parse_markdown(md, core::NoteFormat::Markdown);
    REQUIRE(doc.ok);
    CHECK_EQ(doc.blocks.size(), std::size_t{240});

    constexpr std::array<float, 4> kWidths = {64.0f, 128.0f, 268.0f, 500.0f};
    for (const float width : kWidths) {
        // Act: Two independent layout builds for bit-identity check
        const ui::ViewLayout run_a =
            renderer.build_layout(doc, core::NoteFormat::Markdown, md, width);
        const ui::ViewLayout run_b =
            renderer.build_layout(doc, core::NoteFormat::Markdown, md, width);

        // Assert: Geometry finiteness & non-negativity
        REQUIRE(run_a.blocks.size() == doc.blocks.size());
        CHECK(is_finite_non_negative(run_a.content_height_dip));
        CHECK_EQ(run_a.heading_y_offsets.size(), doc.headings.size());

        std::uint32_t max_quote_depth_seen = 0u;
        bool all_rects_finite = true;
        bool all_rules_contained = true;
        for (const ui::LaidOutBlock& block : run_a.blocks) {
            max_quote_depth_seen = std::max(max_quote_depth_seen, block.quote_depth);
            if (!rect_is_finite_non_negative(block.bounds) ||
                !rect_is_finite_non_negative(block.rule_rect)) {
                all_rects_finite = false;
            }
            for (const core::RectDip& code_rc : block.inline_code_rects) {
                if (!rect_is_finite_non_negative(code_rc)) {
                    all_rects_finite = false;
                }
            }
            if (block.kind == core::BlockKind::Heading &&
                (block.heading_level == 1u || block.heading_level == 2u)) {
                if (!rect_contained_in(block.rule_rect, block.bounds)) {
                    all_rules_contained = false;
                }
            }
        }
        for (const ui::CheckboxHitTarget& cb : run_a.checkbox_targets) {
            if (!rect_is_finite_non_negative(cb.rect)) {
                all_rects_finite = false;
            }
        }
        for (const ui::LinkHitTarget& link : run_a.link_targets) {
            if (!rect_is_finite_non_negative(link.rect)) {
                all_rects_finite = false;
            }
        }
        for (const float offset : run_a.heading_y_offsets) {
            if (!is_finite_non_negative(offset)) {
                all_rects_finite = false;
            }
        }
        CHECK(all_rects_finite);
        CHECK(all_rules_contained);
        if (width >= 500.0f) {
            CHECK_EQ(max_quote_depth_seen, 8u);
        }

        // Assert: Vertical ordering and exact tightened gaps
        std::size_t flat_paragraph_pairs = 0u;
        std::size_t flat_list_pairs = 0u;
        bool all_blocks_ordered = true;
        bool all_paragraph_gaps_exact = true;
        bool all_list_gaps_exact = true;
        for (std::size_t i = 0u; i + 1u < run_a.blocks.size(); ++i) {
            const float prev_bottom = run_a.blocks[i].bounds.y + run_a.blocks[i].bounds.height;
            const float next_top = run_a.blocks[i + 1u].bounds.y;
            const float gap = next_top - prev_bottom;
            if (prev_bottom > next_top + kGeomEps) {
                all_blocks_ordered = false;
            }

            const core::RenderBlock& prev_src = doc.blocks[i];
            const core::RenderBlock& next_src = doc.blocks[i + 1u];
            if (prev_src.kind == core::BlockKind::Paragraph &&
                next_src.kind == core::BlockKind::Paragraph &&
                prev_src.quote_depth == 0u && next_src.quote_depth == 0u &&
                prev_src.enclosing_list_count == 0u && next_src.enclosing_list_count == 0u) {
                ++flat_paragraph_pairs;
                if (std::fabs(gap - 5.0f) > kGapTol) {
                    all_paragraph_gaps_exact = false;
                }
            }
            if (prev_src.kind == core::BlockKind::ListItem &&
                next_src.kind == core::BlockKind::ListItem &&
                prev_src.quote_depth == 0u && next_src.quote_depth == 0u &&
                prev_src.list_depth == 0u && next_src.list_depth == 0u) {
                ++flat_list_pairs;
                if (std::fabs(gap - 2.0f) > kGapTol) {
                    all_list_gaps_exact = false;
                }
            }
        }
        CHECK(flat_paragraph_pairs > 0u);
        CHECK(flat_list_pairs > 0u);
        CHECK(all_blocks_ordered);
        CHECK(all_paragraph_gaps_exact);
        CHECK(all_list_gaps_exact);

        // Assert: Zero pairwise checkbox overlap & checkbox-vs-link overlap
        CHECK_EQ(run_a.checkbox_targets.size(), std::size_t{90});
        CHECK(run_a.link_targets.size() >= std::size_t{90});
        bool checkboxes_disjoint = true;
        bool checkboxes_links_disjoint = true;
        for (std::size_t i = 0u; i < run_a.checkbox_targets.size(); ++i) {
            for (std::size_t j = i + 1u; j < run_a.checkbox_targets.size(); ++j) {
                if (rects_overlap(run_a.checkbox_targets[i].rect,
                                  run_a.checkbox_targets[j].rect)) {
                    checkboxes_disjoint = false;
                }
            }
            for (const ui::LinkHitTarget& link : run_a.link_targets) {
                if (rects_overlap(run_a.checkbox_targets[i].rect, link.rect)) {
                    checkboxes_links_disjoint = false;
                }
            }
        }
        CHECK(checkboxes_disjoint);
        CHECK(checkboxes_links_disjoint);

        // Assert: Exact hit-tests across sampled scroll offsets
        const float h_dip = run_a.content_height_dip;
        const std::array<float, 5> scroll_samples = {
            0.0f,
            0.25f * h_dip,
            0.5f * h_dip,
            0.75f * h_dip,
            std::max(0.0f, h_dip - 1.0f),
        };
        bool all_scroll_hits_exact = true;
        for (const float scroll : scroll_samples) {
            for (const ui::CheckboxHitTarget& cb : run_a.checkbox_targets) {
                const float cx = cb.rect.x + cb.rect.width * 0.5f;
                const float cy = cb.rect.y + cb.rect.height * 0.5f;
                const auto hit = ui::hit_test_checkbox(run_a, cx, cy - scroll, scroll);
                if (!hit.has_value() || *hit != cb.mark_offset) {
                    all_scroll_hits_exact = false;
                }
            }
            for (const ui::LinkHitTarget& link : run_a.link_targets) {
                const float cx = link.rect.x + link.rect.width * 0.5f;
                const float cy = link.rect.y + link.rect.height * 0.5f;
                const auto hit = ui::hit_test_link(run_a, cx, cy - scroll, scroll);
                if (!hit.has_value() || *hit != std::string_view{link.href}) {
                    all_scroll_hits_exact = false;
                }
            }
        }
        CHECK(all_scroll_hits_exact);

        // Assert: Bit-identical determinism between independent build_layout runs
        CHECK(same_float_bits(run_a.content_height_dip, run_b.content_height_dip));
        REQUIRE(run_a.blocks.size() == run_b.blocks.size());
        bool block_bounds_identical = true;
        for (std::size_t i = 0u; i < run_a.blocks.size(); ++i) {
            if (!same_rect_bits(run_a.blocks[i].bounds, run_b.blocks[i].bounds)) {
                block_bounds_identical = false;
            }
        }
        CHECK(block_bounds_identical);

        REQUIRE(run_a.checkbox_targets.size() == run_b.checkbox_targets.size());
        bool checkboxes_identical = true;
        for (std::size_t i = 0u; i < run_a.checkbox_targets.size(); ++i) {
            const ui::CheckboxHitTarget& a = run_a.checkbox_targets[i];
            const ui::CheckboxHitTarget& b = run_b.checkbox_targets[i];
            if (!same_rect_bits(a.rect, b.rect) || a.mark_offset != b.mark_offset ||
                a.checked != b.checked) {
                checkboxes_identical = false;
            }
        }
        CHECK(checkboxes_identical);

        REQUIRE(run_a.link_targets.size() == run_b.link_targets.size());
        bool links_identical = true;
        for (std::size_t i = 0u; i < run_a.link_targets.size(); ++i) {
            const ui::LinkHitTarget& a = run_a.link_targets[i];
            const ui::LinkHitTarget& b = run_b.link_targets[i];
            if (!same_rect_bits(a.rect, b.rect) || a.href != b.href) {
                links_identical = false;
            }
        }
        CHECK(links_identical);

        REQUIRE(run_a.heading_y_offsets.size() == run_b.heading_y_offsets.size());
        bool heading_offsets_identical = true;
        for (std::size_t i = 0u; i < run_a.heading_y_offsets.size(); ++i) {
            if (!same_float_bits(run_a.heading_y_offsets[i], run_b.heading_y_offsets[i])) {
                heading_offsets_identical = false;
            }
        }
        CHECK(heading_offsets_identical);
    }
}
