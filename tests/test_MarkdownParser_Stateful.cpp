#include "TestFramework.hpp"
#include "core/MarkdownParser.hpp"
#include "core/TextUtils.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using namespace pin_notes::core;

namespace {

std::string join_inlines(const RenderBlock& block) {
    std::string out;
    for (const auto& span : block.inlines) {
        out.append(span.text);
    }
    return out;
}

}  // namespace

TEST(MarkdownParser, DeepContainerAndLooseListUnwinding_PreservesDepthsNumberingAndPrimaryIsolation) {
    // Arrange
    const std::string md =
        "5. > Quoted start\n"
        "   > ## Quote Heading\n"
        "   > 10. Inner A\n"
        "   >     - Inner Bullet\n"
        "   > 11. [x] Inner Task\n"
        "\n"
        "   Outer continuation after quote\n"
        "6. ***\n"
        "\n"
        "   Paragraph after hr\n"
        "7. <div>raw</div>\n"
        "\n"
        "   Paragraph after html\n"
        "8. [ ] Final outer task\n"
        "9. # Heading start\n"
        "\n"
        "   Paragraph after heading\n";

    // Act
    const auto doc = parse_markdown(md, NoteFormat::Markdown);

    // Assert
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 17u);

    CHECK_EQ(doc.blocks[0].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[0].quote_depth, 0u);
    CHECK_EQ(doc.blocks[0].list_depth, 0u);
    CHECK(doc.blocks[0].list_ordered);
    CHECK_EQ(doc.blocks[0].list_number, 5u);
    CHECK(!doc.blocks[0].is_task);
    CHECK(doc.blocks[0].inlines.empty());

    CHECK_EQ(doc.blocks[1].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[1].quote_depth, 1u);
    CHECK_EQ(doc.blocks[1].list_depth, 0u);
    CHECK_EQ(join_inlines(doc.blocks[1]), std::string("Quoted start"));

    CHECK_EQ(doc.blocks[2].kind, BlockKind::Heading);
    CHECK_EQ(doc.blocks[2].heading_level, static_cast<std::uint8_t>(2));
    CHECK_EQ(doc.blocks[2].quote_depth, 1u);
    CHECK_EQ(doc.blocks[2].list_depth, 0u);
    CHECK_EQ(join_inlines(doc.blocks[2]), std::string("Quote Heading"));

    CHECK_EQ(doc.blocks[3].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[3].quote_depth, 1u);
    CHECK_EQ(doc.blocks[3].list_depth, 1u);
    CHECK(doc.blocks[3].list_ordered);
    CHECK_EQ(doc.blocks[3].list_number, 10u);
    CHECK_EQ(join_inlines(doc.blocks[3]), std::string("Inner A"));

    CHECK_EQ(doc.blocks[4].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[4].quote_depth, 1u);
    CHECK_EQ(doc.blocks[4].list_depth, 2u);
    CHECK(!doc.blocks[4].list_ordered);
    CHECK_EQ(doc.blocks[4].list_number, 0u);
    CHECK_EQ(join_inlines(doc.blocks[4]), std::string("Inner Bullet"));

    CHECK_EQ(doc.blocks[5].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[5].quote_depth, 1u);
    CHECK_EQ(doc.blocks[5].list_depth, 1u);
    CHECK(doc.blocks[5].list_ordered);
    CHECK_EQ(doc.blocks[5].list_number, 11u);
    CHECK(doc.blocks[5].is_task);
    CHECK(doc.blocks[5].task_checked);
    CHECK_EQ(join_inlines(doc.blocks[5]), std::string("Inner Task"));

    CHECK_EQ(doc.blocks[6].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[6].quote_depth, 0u);
    CHECK_EQ(doc.blocks[6].list_depth, 0u);
    CHECK_EQ(join_inlines(doc.blocks[6]), std::string("Outer continuation after quote"));

    CHECK_EQ(doc.blocks[7].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[7].quote_depth, 0u);
    CHECK_EQ(doc.blocks[7].list_depth, 0u);
    CHECK(doc.blocks[7].list_ordered);
    CHECK_EQ(doc.blocks[7].list_number, 6u);
    CHECK(doc.blocks[7].inlines.empty());

    CHECK_EQ(doc.blocks[8].kind, BlockKind::HorizontalRule);
    CHECK_EQ(doc.blocks[8].quote_depth, 0u);
    CHECK_EQ(doc.blocks[8].list_depth, 0u);

    CHECK_EQ(doc.blocks[9].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[9].quote_depth, 0u);
    CHECK_EQ(doc.blocks[9].list_depth, 0u);
    CHECK_EQ(join_inlines(doc.blocks[9]), std::string("Paragraph after hr"));

    CHECK_EQ(doc.blocks[10].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[10].quote_depth, 0u);
    CHECK_EQ(doc.blocks[10].list_depth, 0u);
    CHECK(doc.blocks[10].list_ordered);
    CHECK_EQ(doc.blocks[10].list_number, 7u);
    CHECK(doc.blocks[10].inlines.empty());

    CHECK_EQ(doc.blocks[11].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[11].quote_depth, 0u);
    CHECK_EQ(doc.blocks[11].list_depth, 0u);
    CHECK(join_inlines(doc.blocks[11]).find("<div>raw</div>") != std::string::npos);

    CHECK_EQ(doc.blocks[12].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[12].quote_depth, 0u);
    CHECK_EQ(doc.blocks[12].list_depth, 0u);
    CHECK_EQ(join_inlines(doc.blocks[12]), std::string("Paragraph after html"));

    CHECK_EQ(doc.blocks[13].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[13].quote_depth, 0u);
    CHECK_EQ(doc.blocks[13].list_depth, 0u);
    CHECK(doc.blocks[13].list_ordered);
    CHECK_EQ(doc.blocks[13].list_number, 8u);
    CHECK(doc.blocks[13].is_task);
    CHECK(!doc.blocks[13].task_checked);
    CHECK_EQ(join_inlines(doc.blocks[13]), std::string("Final outer task"));

    CHECK_EQ(doc.blocks[14].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[14].quote_depth, 0u);
    CHECK_EQ(doc.blocks[14].list_depth, 0u);
    CHECK(doc.blocks[14].list_ordered);
    CHECK_EQ(doc.blocks[14].list_number, 9u);
    CHECK(doc.blocks[14].inlines.empty());

    CHECK_EQ(doc.blocks[15].kind, BlockKind::Heading);
    CHECK_EQ(doc.blocks[15].heading_level, static_cast<std::uint8_t>(1));
    CHECK_EQ(doc.blocks[15].quote_depth, 0u);
    CHECK_EQ(doc.blocks[15].list_depth, 0u);
    CHECK_EQ(join_inlines(doc.blocks[15]), std::string("Heading start"));

    CHECK_EQ(doc.blocks[16].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[16].quote_depth, 0u);
    CHECK_EQ(doc.blocks[16].list_depth, 0u);
    CHECK_EQ(join_inlines(doc.blocks[16]), std::string("Paragraph after heading"));

    REQUIRE(doc.headings.size() == 2u);
    CHECK((doc.headings[0] == ChapterHeading{2, "Quote Heading", 2}));
    CHECK((doc.headings[1] == ChapterHeading{1, "Heading start", 15}));

    REQUIRE(doc.checkboxes.size() == 2u);
    CHECK_EQ(doc.checkboxes[0].block_index, std::size_t{5});
    CHECK(doc.checkboxes[0].checked);
    CHECK_EQ(doc.checkboxes[1].block_index, std::size_t{13});
    CHECK(!doc.checkboxes[1].checked);
}

TEST(MarkdownParser, InterleavedInlineStacksAndSetextHeading_UnwindsStylesAndPreventsLinkCoalescing) {
    // Arrange
    const std::string md =
        "~~del **bold *em* tail `code` after** "
        "[link1 **b1** ![img **ib**](x.png)](https://a.test)"
        "[link2](https://b.test)~~ plain\n"
        "\n"
        "Heading **one**  \n"
        "`two` ![alt](i.png)\n"
        "===\n"
        "\n"
        "Next paragraph";

    // Act
    const auto doc = parse_markdown(md, NoteFormat::Markdown);

    // Assert
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 3u);

    REQUIRE(doc.blocks[0].inlines.size() == 13u);
    CHECK((doc.blocks[0].inlines[0] == InlineSpan{"del ", InlineStyle::Strikethrough, ""}));
    CHECK((doc.blocks[0].inlines[1] ==
           InlineSpan{"bold ", InlineStyle::Strikethrough | InlineStyle::Bold, ""}));
    CHECK((doc.blocks[0].inlines[2] ==
           InlineSpan{"em", InlineStyle::Strikethrough | InlineStyle::Bold | InlineStyle::Italic,
                      ""}));
    CHECK((doc.blocks[0].inlines[3] ==
           InlineSpan{" tail ", InlineStyle::Strikethrough | InlineStyle::Bold, ""}));
    CHECK((doc.blocks[0].inlines[4] ==
           InlineSpan{"code", InlineStyle::Strikethrough | InlineStyle::Bold | InlineStyle::Code,
                      ""}));
    CHECK((doc.blocks[0].inlines[5] ==
           InlineSpan{" after", InlineStyle::Strikethrough | InlineStyle::Bold, ""}));
    CHECK((doc.blocks[0].inlines[6] == InlineSpan{" ", InlineStyle::Strikethrough, ""}));
    CHECK((doc.blocks[0].inlines[7] ==
           InlineSpan{"link1 ", InlineStyle::Strikethrough | InlineStyle::Link, "https://a.test"}));
    CHECK((doc.blocks[0].inlines[8] ==
           InlineSpan{"b1", InlineStyle::Strikethrough | InlineStyle::Link | InlineStyle::Bold,
                      "https://a.test"}));
    CHECK((doc.blocks[0].inlines[9] ==
           InlineSpan{" img ", InlineStyle::Strikethrough | InlineStyle::Link, "https://a.test"}));
    CHECK((doc.blocks[0].inlines[10] ==
           InlineSpan{"ib", InlineStyle::Strikethrough | InlineStyle::Link | InlineStyle::Bold,
                      "https://a.test"}));
    CHECK((doc.blocks[0].inlines[11] ==
           InlineSpan{"link2", InlineStyle::Strikethrough | InlineStyle::Link, "https://b.test"}));
    CHECK((doc.blocks[0].inlines[12] == InlineSpan{" plain", InlineStyle::None, ""}));

    REQUIRE(doc.headings.size() == 1u);
    CHECK((doc.headings[0] == ChapterHeading{1, "Heading one two alt", 1}));

    REQUIRE(doc.blocks[2].inlines.size() == 1u);
    CHECK((doc.blocks[2].inlines[0] == InlineSpan{"Next paragraph", InlineStyle::None, ""}));
}

TEST(MarkdownParser, BomMixedEolAndCheckboxToggleSequence_RoundTripsOffsetsAndRejectsStaleRewriteOffsets) {
    // Step 1: Arrange raw bytes with UTF-8 BOM, multibyte UTF-8, mixed CRLF/LF, and EOF checkbox.
    const std::string raw =
        "\xEF\xBB\xBF# Caf\xC3\xA9 \xF0\x9F\x93\x8C\r\n"
        "- [ ] first\r\n"
        "- [X] second\n"
        "  * [x] nested\r\n"
        "- [ ]";

    // Step 2: Strip BOM and parse initial checkbox offsets.
    const BomSplitResult split = split_utf8_bom(raw);
    REQUIRE(split.has_bom);
    std::string body(split.body);

    const auto d1 = parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(d1.ok);
    REQUIRE(d1.checkboxes.size() == 4u);
    REQUIRE(d1.checkboxes[0].mark_offset < body.size());
    REQUIRE(d1.checkboxes[1].mark_offset < body.size());
    REQUIRE(d1.checkboxes[2].mark_offset < body.size());
    REQUIRE(d1.checkboxes[3].mark_offset < body.size());
    CHECK_EQ(body[d1.checkboxes[0].mark_offset], ' ');
    CHECK_EQ(body[d1.checkboxes[1].mark_offset], 'X');
    CHECK_EQ(body[d1.checkboxes[2].mark_offset], 'x');
    CHECK_EQ(body[d1.checkboxes[3].mark_offset], ' ');
    CHECK_EQ(d1.checkboxes[3].mark_offset, body.size() - 2u);

    // Step 3: Toggle only checkbox [1] ('X' -> ' ') and verify surgical isolation.
    REQUIRE(patch_task_checkbox(body, d1.checkboxes[1].mark_offset));
    const auto d2 = parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(d2.ok);
    REQUIRE(d2.checkboxes.size() == 4u);
    REQUIRE(body.size() == split.body.size());
    std::size_t diff_count = 0;
    for (std::size_t i = 0; i < body.size(); ++i) {
        if (body[i] != split.body[i]) {
            ++diff_count;
        }
    }
    CHECK_EQ(diff_count, std::size_t{1});
    CHECK(!d2.checkboxes[1].checked);
    REQUIRE(d2.checkboxes[1].mark_offset < body.size());
    CHECK_EQ(body[d2.checkboxes[1].mark_offset], ' ');
    CHECK(d2.checkboxes[0] == d1.checkboxes[0]);
    CHECK(d2.checkboxes[2] == d1.checkboxes[2]);
    CHECK(d2.checkboxes[3] == d1.checkboxes[3]);

    // Step 4: Toggle checkbox [1] again (' ' -> 'x') and checkbox [3] (' ' -> 'x'), then rejoin BOM.
    REQUIRE(patch_task_checkbox(body, d2.checkboxes[1].mark_offset));
    REQUIRE(patch_task_checkbox(body, d2.checkboxes[3].mark_offset));
    const auto d3 = parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(d3.ok);
    REQUIRE(d3.checkboxes.size() == 4u);
    CHECK(d3.checkboxes[1].checked);
    REQUIRE(d3.checkboxes[1].mark_offset < body.size());
    CHECK_EQ(body[d3.checkboxes[1].mark_offset], 'x');
    CHECK(d3.checkboxes[3].checked);
    REQUIRE(d3.checkboxes[3].mark_offset < body.size());
    CHECK_EQ(body[d3.checkboxes[3].mark_offset], 'x');
    CHECK_EQ(detect_line_ending(body), LineEnding::Mixed);

    const std::string rejoined = join_utf8_bom(body, split.has_bom);
    REQUIRE(rejoined.size() == raw.size());
    const std::string_view bom_prefix(rejoined.data(), 3);
    CHECK_EQ(bom_prefix, std::string_view("\xEF\xBB\xBF"));
    std::vector<std::size_t> raw_diffs;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (rejoined[i] != raw[i]) {
            raw_diffs.push_back(i);
        }
    }
    REQUIRE(raw_diffs.size() == 2u);
    CHECK_EQ(raw_diffs[0], std::size_t{3} + d3.checkboxes[1].mark_offset);
    CHECK_EQ(raw_diffs[1], std::size_t{3} + d3.checkboxes[3].mark_offset);

    // Step 5: Rewrite line endings to pure LF; stale offsets must fail before re-parsing.
    std::string lf_body = restore_from_cr(normalize_to_cr(body), LineEnding::Lf);
    CHECK(!patch_task_checkbox(lf_body, d3.checkboxes[2].mark_offset));

    const auto d4 = parse_markdown(lf_body, NoteFormat::Markdown);
    REQUIRE(d4.ok);
    REQUIRE(d4.checkboxes.size() == 4u);
    CHECK_EQ(d4.checkboxes[2].mark_offset, d3.checkboxes[2].mark_offset - 2u);
    CHECK_EQ(d4.checkboxes[3].mark_offset, d3.checkboxes[3].mark_offset - 3u);

    CHECK(patch_task_checkbox(lf_body, d4.checkboxes[2].mark_offset));
    CHECK(patch_task_checkbox(lf_body, d4.checkboxes[3].mark_offset));
    const auto d5 = parse_markdown(lf_body, NoteFormat::Markdown);
    REQUIRE(d5.ok);
    REQUIRE(d5.checkboxes.size() == 4u);
    CHECK(!d5.checkboxes[2].checked);
    CHECK(!d5.checkboxes[3].checked);
    CHECK_EQ(detect_line_ending(lf_body), LineEnding::Lf);
}

TEST(MarkdownParser, SameLineNestedTaskAndLiteralContinuation_AssignsCheckboxStrictlyToInnerBlock) {
    // Step 1: Arrange and parse nested task item followed by literal checkbox text in continuation.
    std::string body =
        "- - [x] Inner on same line\n"
        "\n"
        "  [x] Literal continuation\n"
        "- [ ] Outer sibling\n";

    const auto d1 = parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(d1.ok);
    REQUIRE(d1.blocks.size() == 4u);
    REQUIRE(d1.checkboxes.size() == 2u);

    CHECK_EQ(d1.blocks[0].kind, BlockKind::ListItem);
    CHECK_EQ(d1.blocks[0].list_depth, 0u);
    CHECK(!d1.blocks[0].is_task);

    CHECK_EQ(d1.blocks[1].kind, BlockKind::ListItem);
    CHECK_EQ(d1.blocks[1].list_depth, 1u);
    CHECK(d1.blocks[1].is_task);
    CHECK(d1.blocks[1].task_checked);
    CHECK_EQ(join_inlines(d1.blocks[1]), std::string("Inner on same line"));

    CHECK_EQ(d1.blocks[2].kind, BlockKind::Paragraph);
    CHECK_EQ(d1.blocks[2].list_depth, 0u);
    CHECK_EQ(join_inlines(d1.blocks[2]), std::string("[x] Literal continuation"));

    CHECK_EQ(d1.blocks[3].kind, BlockKind::ListItem);
    CHECK_EQ(d1.blocks[3].list_depth, 0u);
    CHECK(d1.blocks[3].is_task);
    CHECK(!d1.blocks[3].task_checked);
    CHECK_EQ(join_inlines(d1.blocks[3]), std::string("Outer sibling"));

    CHECK_EQ(d1.checkboxes[0].block_index, std::size_t{1});
    CHECK(d1.checkboxes[0].checked);
    CHECK_EQ(d1.checkboxes[1].block_index, std::size_t{3});
    CHECK(!d1.checkboxes[1].checked);

    // Step 2: Patch inner checkbox and verify literal continuation and outer sibling stay intact.
    REQUIRE(patch_task_checkbox(body, d1.checkboxes[0].mark_offset));
    const auto d2 = parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(d2.ok);
    REQUIRE(d2.blocks.size() == 4u);
    REQUIRE(d2.checkboxes.size() == 2u);
    CHECK(!d2.blocks[0].is_task);
    CHECK(!d2.blocks[1].task_checked);
    CHECK_EQ(join_inlines(d2.blocks[2]), std::string("[x] Literal continuation"));
    CHECK(!d2.blocks[3].task_checked);
    CHECK_EQ(d2.checkboxes[1].mark_offset, d1.checkboxes[1].mark_offset);

    // Step 3: Patch outer sibling checkbox and verify inner block and literal continuation stay intact.
    REQUIRE(patch_task_checkbox(body, d2.checkboxes[1].mark_offset));
    const auto d3 = parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(d3.ok);
    REQUIRE(d3.blocks.size() == 4u);
    REQUIRE(d3.checkboxes.size() == 2u);
    CHECK(!d3.blocks[1].task_checked);
    CHECK_EQ(join_inlines(d3.blocks[2]), std::string("[x] Literal continuation"));
    CHECK(d3.blocks[3].task_checked);
}
