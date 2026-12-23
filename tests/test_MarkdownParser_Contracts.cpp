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

TEST(MarkdownParser, LinkExitSpanCoalescingAndAttributeExtractionContract) {
    // Arrange
    const std::string md =
        "[a](https://one.test)[b](https://two.test) plain <https://auto.test> "
        "[q](https://q.test/?a=1&amp;b=2) [pre ![alt](img.png) post](https://img-link.test) after\n"
        "\n"
        "```c\\+\\+ title=\"demo.cpp\"\n"
        "x = 1;\n"
        "```\n"
        "\n"
        "    indented();\n";

    // Act
    const auto doc = parse_markdown(md, NoteFormat::Markdown);

    // Assert
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 3u);

    CHECK_EQ(doc.blocks[0].kind, BlockKind::Paragraph);
    REQUIRE(doc.blocks[0].inlines.size() == 9u);
    CHECK((doc.blocks[0].inlines[0] == InlineSpan{"a", InlineStyle::Link, "https://one.test"}));
    CHECK((doc.blocks[0].inlines[1] == InlineSpan{"b", InlineStyle::Link, "https://two.test"}));
    CHECK((doc.blocks[0].inlines[2] == InlineSpan{" plain ", InlineStyle::None, ""}));
    CHECK((doc.blocks[0].inlines[3] ==
           InlineSpan{"https://auto.test", InlineStyle::Link, "https://auto.test"}));
    CHECK((doc.blocks[0].inlines[4] == InlineSpan{" ", InlineStyle::None, ""}));
    CHECK((doc.blocks[0].inlines[5] ==
           InlineSpan{"q", InlineStyle::Link, "https://q.test/?a=1&b=2"}));
    CHECK((doc.blocks[0].inlines[6] == InlineSpan{" ", InlineStyle::None, ""}));
    CHECK((doc.blocks[0].inlines[7] ==
           InlineSpan{"pre alt post", InlineStyle::Link, "https://img-link.test"}));
    CHECK((doc.blocks[0].inlines[8] == InlineSpan{" after", InlineStyle::None, ""}));

    CHECK_EQ(doc.blocks[1].kind, BlockKind::CodeBlock);
    CHECK_EQ(doc.blocks[1].code_language, std::string("c++"));
    CHECK_EQ(doc.blocks[1].code_text, std::string("x = 1;\n"));

    CHECK_EQ(doc.blocks[2].kind, BlockKind::CodeBlock);
    CHECK_EQ(doc.blocks[2].code_language, std::string(""));
    CHECK_EQ(doc.blocks[2].code_text, std::string("indented();\n"));
}

TEST(MarkdownParser, HtmlEntityDecodingInTextHeadingsLinksAndCode) {
    const std::string md =
        "# Tom &amp; Jerry &#x1F4CC;\n\n"
        "A &lt; B &gt; C &quot;q&quot; &apos;s&apos; &#65; &#0; &#xD800; &unknownentity; `&amp;`\n\n"
        "[go](https://ex.test/?x=1&amp;y=&#50;)\n";

    const auto doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.headings.size() == 1u);
    CHECK_EQ(doc.headings[0].plain_text, std::string("Tom & Jerry \xF0\x9F\x93\x8C"));

    REQUIRE(doc.blocks.size() == 3u);
    CHECK_EQ(doc.blocks[1].kind, BlockKind::Paragraph);
    REQUIRE(doc.blocks[1].inlines.size() == 2u);
    CHECK_EQ(doc.blocks[1].inlines[0].text,
             std::string("A < B > C \"q\" 's' A \xEF\xBF\xBD \xEF\xBF\xBD &unknownentity; "));
    // Inline code spans remain literal (not HTML-entity decoded).
    CHECK_EQ(doc.blocks[1].inlines[1].style, InlineStyle::Code);
    CHECK_EQ(doc.blocks[1].inlines[1].text, std::string("&amp;"));

    REQUIRE(doc.blocks[2].inlines.size() == 1u);
    CHECK_EQ(doc.blocks[2].inlines[0].href, std::string("https://ex.test/?x=1&y=2"));
}

TEST(MarkdownParser, ChapterHeadingSetextHardBreakContainerAndOrderContract) {
    // Arrange
    const std::string md =
        "Setext One  \n"
        "Line Two\n"
        "===\n"
        "\n"
        "Setext Two\n"
        "---\n"
        "\n"
        "### [Docs](https://secret.test) ~~old~~ ![badge](pic.png)\n"
        "\n"
        "> #### Quoted Heading\n"
        "\n"
        "- ##### Listed Heading\n";

    // Act
    const auto doc = parse_markdown(md, NoteFormat::Markdown);

    // Assert
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 6u);
    REQUIRE(doc.headings.size() == 5u);

    CHECK((doc.headings[0] == ChapterHeading{1, "Setext One Line Two", 0}));
    CHECK_EQ(join_inlines(doc.blocks[0]), std::string("Setext One\nLine Two"));

    CHECK((doc.headings[1] == ChapterHeading{2, "Setext Two", 1}));

    CHECK((doc.headings[2] == ChapterHeading{3, "Docs old badge", 2}));
    CHECK(doc.headings[2].plain_text.find("secret.test") == std::string::npos);
    CHECK(doc.headings[2].plain_text.find("pic.png") == std::string::npos);
    CHECK(doc.headings[2].plain_text.find("~~") == std::string::npos);
    CHECK(doc.headings[2].plain_text.find("[]") == std::string::npos);

    CHECK((doc.headings[3] == ChapterHeading{4, "Quoted Heading", 3}));
    CHECK_EQ(doc.blocks[3].quote_depth, 1u);
    CHECK_EQ(doc.blocks[3].list_depth, 0u);

    CHECK_EQ(doc.blocks[4].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[4].list_depth, 0u);
    CHECK((doc.headings[4] == ChapterHeading{5, "Listed Heading", 5}));
    CHECK_EQ(doc.blocks[5].quote_depth, 0u);
    CHECK_EQ(doc.blocks[5].list_depth, 0u);

    bool has_prev = false;
    std::size_t prev_block_index = 0u;
    for (const auto& heading : doc.headings) {
        REQUIRE(heading.block_index < doc.blocks.size());
        CHECK_EQ(doc.blocks[heading.block_index].kind, BlockKind::Heading);
        CHECK(doc.blocks[heading.block_index].heading_level == heading.level);
        if (has_prev) {
            CHECK(heading.block_index > prev_block_index);
        }
        prev_block_index = heading.block_index;
        has_prev = true;
    }

    std::size_t heading_block_count = 0u;
    for (const auto& block : doc.blocks) {
        if (block.kind == BlockKind::Heading) {
            ++heading_block_count;
        }
    }
    CHECK_EQ(heading_block_count, doc.headings.size());
}

TEST(MarkdownParser, ContainerDepthResetAndOrderedListNumberingContract) {
    // Arrange
    const std::string md =
        "> Outer\n"
        ">\n"
        ">> Deep\n"
        ">>\n"
        ">> ---\n"
        ">>\n"
        ">> ```py\n"
        ">> x = 1\n"
        ">> ```\n"
        ">\n"
        "> Back to outer\n"
        "\n"
        "5. Five\n"
        "99. Should be six\n"
        "    - Child depth 1\n"
        "      - Grandchild depth 2\n"
        "    - Sibling depth 1\n"
        "\n"
        "- Item with quote\n"
        "\n"
        "  > Quoted in list\n"
        "\n"
        "0. Zero start\n"
        "42. Should be one\n"
        "\n"
        "Top reset\n";

    // Act
    const auto doc = parse_markdown(md, NoteFormat::Markdown);

    // Assert
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 15u);

    CHECK_EQ(doc.blocks[0].kind, BlockKind::Paragraph);
    CHECK_EQ(join_inlines(doc.blocks[0]), std::string("Outer"));
    CHECK_EQ(doc.blocks[0].quote_depth, 1u);
    CHECK_EQ(doc.blocks[0].list_depth, 0u);

    CHECK_EQ(doc.blocks[1].kind, BlockKind::Paragraph);
    CHECK_EQ(join_inlines(doc.blocks[1]), std::string("Deep"));
    CHECK_EQ(doc.blocks[1].quote_depth, 2u);
    CHECK_EQ(doc.blocks[1].list_depth, 0u);

    CHECK_EQ(doc.blocks[2].kind, BlockKind::HorizontalRule);
    CHECK_EQ(doc.blocks[2].quote_depth, 2u);
    CHECK_EQ(doc.blocks[2].list_depth, 0u);

    CHECK_EQ(doc.blocks[3].kind, BlockKind::CodeBlock);
    CHECK_EQ(doc.blocks[3].code_language, std::string("py"));
    CHECK_EQ(doc.blocks[3].code_text, std::string("x = 1\n"));
    CHECK_EQ(doc.blocks[3].quote_depth, 2u);
    CHECK_EQ(doc.blocks[3].list_depth, 0u);

    CHECK_EQ(doc.blocks[4].kind, BlockKind::Paragraph);
    CHECK_EQ(join_inlines(doc.blocks[4]), std::string("Back to outer"));
    CHECK_EQ(doc.blocks[4].quote_depth, 1u);
    CHECK_EQ(doc.blocks[4].list_depth, 0u);

    CHECK_EQ(doc.blocks[5].kind, BlockKind::ListItem);
    CHECK_EQ(join_inlines(doc.blocks[5]), std::string("Five"));
    CHECK_EQ(doc.blocks[5].list_depth, 0u);
    CHECK(doc.blocks[5].list_ordered);
    CHECK_EQ(doc.blocks[5].list_number, 5u);

    CHECK_EQ(doc.blocks[6].kind, BlockKind::ListItem);
    CHECK_EQ(join_inlines(doc.blocks[6]), std::string("Should be six"));
    CHECK_EQ(doc.blocks[6].list_depth, 0u);
    CHECK(doc.blocks[6].list_ordered);
    CHECK_EQ(doc.blocks[6].list_number, 6u);

    CHECK_EQ(doc.blocks[7].kind, BlockKind::ListItem);
    CHECK_EQ(join_inlines(doc.blocks[7]), std::string("Child depth 1"));
    CHECK_EQ(doc.blocks[7].list_depth, 1u);
    CHECK(!doc.blocks[7].list_ordered);
    CHECK_EQ(doc.blocks[7].list_number, 0u);

    CHECK_EQ(doc.blocks[8].kind, BlockKind::ListItem);
    CHECK_EQ(join_inlines(doc.blocks[8]), std::string("Grandchild depth 2"));
    CHECK_EQ(doc.blocks[8].list_depth, 2u);
    CHECK(!doc.blocks[8].list_ordered);
    CHECK_EQ(doc.blocks[8].list_number, 0u);

    CHECK_EQ(doc.blocks[9].kind, BlockKind::ListItem);
    CHECK_EQ(join_inlines(doc.blocks[9]), std::string("Sibling depth 1"));
    CHECK_EQ(doc.blocks[9].list_depth, 1u);
    CHECK(!doc.blocks[9].list_ordered);
    CHECK_EQ(doc.blocks[9].list_number, 0u);

    CHECK_EQ(doc.blocks[10].kind, BlockKind::ListItem);
    CHECK_EQ(join_inlines(doc.blocks[10]), std::string("Item with quote"));
    CHECK_EQ(doc.blocks[10].quote_depth, 0u);
    CHECK_EQ(doc.blocks[10].list_depth, 0u);
    CHECK(!doc.blocks[10].list_ordered);

    CHECK_EQ(doc.blocks[11].kind, BlockKind::Paragraph);
    CHECK_EQ(join_inlines(doc.blocks[11]), std::string("Quoted in list"));
    CHECK_EQ(doc.blocks[11].quote_depth, 1u);
    CHECK_EQ(doc.blocks[11].list_depth, 0u);

    CHECK_EQ(doc.blocks[12].kind, BlockKind::ListItem);
    CHECK_EQ(join_inlines(doc.blocks[12]), std::string("Zero start"));
    CHECK_EQ(doc.blocks[12].list_depth, 0u);
    CHECK(doc.blocks[12].list_ordered);
    CHECK_EQ(doc.blocks[12].list_number, 0u);

    CHECK_EQ(doc.blocks[13].kind, BlockKind::ListItem);
    CHECK_EQ(join_inlines(doc.blocks[13]), std::string("Should be one"));
    CHECK_EQ(doc.blocks[13].list_depth, 0u);
    CHECK(doc.blocks[13].list_ordered);
    CHECK_EQ(doc.blocks[13].list_number, 1u);

    CHECK_EQ(doc.blocks[14].kind, BlockKind::Paragraph);
    CHECK_EQ(join_inlines(doc.blocks[14]), std::string("Top reset"));
    CHECK_EQ(doc.blocks[14].quote_depth, 0u);
    CHECK_EQ(doc.blocks[14].list_depth, 0u);
    CHECK(!doc.blocks[14].list_ordered);
    CHECK_EQ(doc.blocks[14].list_number, 0u);
}

TEST(MarkdownParser, Layer0CouplingBomFormatUtf8BlankAndSingleCheckboxIsolation) {
    // Step 1: UTF-8-only whitespace (NBSP + ASCII space + U+3000) is blank Markdown
    const auto utf8_blank = parse_markdown("\xC2\xA0 \xE3\x80\x80\r\n", NoteFormat::Markdown);
    CHECK(utf8_blank.ok);
    CHECK(utf8_blank.blocks.empty());
    CHECK(utf8_blank.headings.empty());
    CHECK(utf8_blank.checkboxes.empty());

    // Step 2: BOM split, format detection, parse, single-checkbox patch, and BOM re-join
    const std::string raw =
        "\xEF\xBB\xBF# Caf\xC3\xA9\r\n+ [ ] first item\n1) [x] second item\r\n";

    const BomSplitResult split = split_utf8_bom(raw);
    REQUIRE(split.has_bom);

    const auto opened_txt =
        parse_markdown(split.body, detect_note_format(NoteKind::Opened, "C:\\Docs\\NOTES.TXT"));
    CHECK(opened_txt.ok);
    CHECK(opened_txt.blocks.empty());
    CHECK(opened_txt.headings.empty());
    CHECK(opened_txt.checkboxes.empty());

    const auto doc =
        parse_markdown(split.body, detect_note_format(NoteKind::Temporary, "scratch.txt"));
    REQUIRE(doc.ok);
    REQUIRE(doc.checkboxes.size() == 2u);

    std::size_t task_block_count = 0u;
    for (const auto& block : doc.blocks) {
        if (block.is_task) {
            ++task_block_count;
        }
    }
    CHECK_EQ(task_block_count, 2u);

    CHECK(!doc.checkboxes[0].checked);
    CHECK(doc.checkboxes[1].checked);
    REQUIRE(doc.checkboxes[1].block_index < doc.blocks.size());
    CHECK(doc.blocks[doc.checkboxes[1].block_index].list_ordered);
    CHECK_EQ(doc.blocks[doc.checkboxes[1].block_index].list_number, 1u);

    std::string patched_body(split.body);
    REQUIRE(patch_task_checkbox(patched_body, doc.checkboxes[1].mark_offset));
    const std::string patched_raw = join_utf8_bom(patched_body, split.has_bom);

    REQUIRE(patched_raw.size() == raw.size());
    CHECK_EQ(detect_line_ending(patched_body), LineEnding::Mixed);

    std::size_t diff_count = 0u;
    std::size_t diff_index = 0u;
    for (std::size_t idx = 0u; idx < raw.size(); ++idx) {
        if (raw[idx] != patched_raw[idx]) {
            ++diff_count;
            diff_index = idx;
        }
    }
    CHECK_EQ(diff_count, 1u);
    CHECK_EQ(diff_index, 3u + doc.checkboxes[1].mark_offset);

    const BomSplitResult reparsed_split = split_utf8_bom(patched_raw);
    CHECK(reparsed_split.has_bom);
    const auto reparsed = parse_markdown(reparsed_split.body, NoteFormat::Markdown);
    REQUIRE(reparsed.ok);
    REQUIRE(reparsed.checkboxes.size() == 2u);
    CHECK(reparsed.checkboxes[0] == doc.checkboxes[0]);
    CHECK_EQ(reparsed.checkboxes[1].mark_offset, doc.checkboxes[1].mark_offset);
    CHECK(!reparsed.checkboxes[1].checked);
}
