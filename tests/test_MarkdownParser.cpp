#include "TestFramework.hpp"
#include "core/MarkdownParser.hpp"
#include "core/TextUtils.hpp"

#include <limits>
#include <string>
#include <string_view>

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

TEST(MarkdownParser, PlainTextShortCircuitsAndValidatesUtf8) {
    const std::string md_like = "# Heading\r\n- [ ] task\r\n**bold**";
    const auto plain = parse_markdown(md_like, NoteFormat::PlainText);
    CHECK(plain.ok);
    CHECK(plain.blocks.empty());
    CHECK(plain.headings.empty());
    CHECK(plain.checkboxes.empty());

    const auto empty_plain = parse_markdown("", NoteFormat::PlainText);
    CHECK(empty_plain.ok);
    CHECK(empty_plain.blocks.empty());

    const auto invalid_plain = parse_markdown("hello\xFFworld", NoteFormat::PlainText);
    CHECK(!invalid_plain.ok);
    CHECK(invalid_plain.blocks.empty());
    CHECK(invalid_plain.headings.empty());
    CHECK(invalid_plain.checkboxes.empty());
}

TEST(MarkdownParser, InvalidUtf8AndBlankMarkdownHandledCleanly) {
    const auto invalid = parse_markdown("# Title\n\xED\xA0\x80", NoteFormat::Markdown);
    CHECK(!invalid.ok);
    CHECK(invalid.blocks.empty());
    CHECK(invalid.headings.empty());
    CHECK(invalid.checkboxes.empty());

    const auto empty_md = parse_markdown("", NoteFormat::Markdown);
    CHECK(empty_md.ok);
    CHECK(empty_md.blocks.empty());
    CHECK(empty_md.headings.empty());
    CHECK(empty_md.checkboxes.empty());

    const auto ws_md = parse_markdown("   \t\r\n\n  \t  ", NoteFormat::Markdown);
    CHECK(ws_md.ok);
    CHECK(ws_md.blocks.empty());
    CHECK(ws_md.headings.empty());
    CHECK(ws_md.checkboxes.empty());
}

TEST(MarkdownParser, HeadingsAndChaptersIgnoreCodeBlocks) {
    const std::string md =
        "# Title 1\n"
        "## **Hello** `world` *again*\n"
        "```md\n"
        "# Fake Heading Inside Fence\n"
        "```\n"
        "    # Fake Heading Inside Indented Code\n"
        "###### Deep Level 6\n";

    const auto doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.headings.size() == 3);

    CHECK_EQ(doc.headings[0].level, static_cast<std::uint8_t>(1));
    CHECK_EQ(doc.headings[0].plain_text, std::string("Title 1"));
    REQUIRE(doc.headings[0].block_index < doc.blocks.size());
    CHECK_EQ(doc.blocks[doc.headings[0].block_index].kind, BlockKind::Heading);
    CHECK_EQ(doc.blocks[doc.headings[0].block_index].heading_level, static_cast<std::uint8_t>(1));

    CHECK_EQ(doc.headings[1].level, static_cast<std::uint8_t>(2));
    CHECK_EQ(doc.headings[1].plain_text, std::string("Hello world again"));
    REQUIRE(doc.headings[1].block_index < doc.blocks.size());
    CHECK_EQ(doc.blocks[doc.headings[1].block_index].kind, BlockKind::Heading);
    CHECK_EQ(doc.blocks[doc.headings[1].block_index].heading_level, static_cast<std::uint8_t>(2));

    CHECK_EQ(doc.headings[2].level, static_cast<std::uint8_t>(6));
    CHECK_EQ(doc.headings[2].plain_text, std::string("Deep Level 6"));
    REQUIRE(doc.headings[2].block_index < doc.blocks.size());
    CHECK_EQ(doc.blocks[doc.headings[2].block_index].kind, BlockKind::Heading);
    CHECK_EQ(doc.blocks[doc.headings[2].block_index].heading_level, static_cast<std::uint8_t>(6));
}

TEST(MarkdownParser, InlineStylesNestedLinksBreaksNullCharAndImages) {
    const std::string md =
        "plain **bold** *italic* ~~strike~~ `code` ***both*** "
        "[**bold link**](https://example.com/a?b=1) ![alt text](img.png)\n"
        "soft line  \n"
        "hard line";

    const auto doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 1);
    const auto& blk = doc.blocks[0];
    CHECK_EQ(blk.kind, BlockKind::Paragraph);

    bool saw_bold = false;
    bool saw_italic = false;
    bool saw_strike = false;
    bool saw_code = false;
    bool saw_bold_italic = false;
    bool saw_bold_link = false;
    for (const auto& s : blk.inlines) {
        if (s.text == "bold" && s.style == InlineStyle::Bold) {
            saw_bold = true;
        }
        if (s.text == "italic" && s.style == InlineStyle::Italic) {
            saw_italic = true;
        }
        if (s.text == "strike" && s.style == InlineStyle::Strikethrough) {
            saw_strike = true;
        }
        if (s.text == "code" && s.style == InlineStyle::Code) {
            saw_code = true;
        }
        if (s.text == "both" && s.style == (InlineStyle::Bold | InlineStyle::Italic)) {
            saw_bold_italic = true;
        }
        if (s.text == "bold link" && s.style == (InlineStyle::Bold | InlineStyle::Link) &&
            s.href == "https://example.com/a?b=1") {
            saw_bold_link = true;
        }
    }
    CHECK(saw_bold);
    CHECK(saw_italic);
    CHECK(saw_strike);
    CHECK(saw_code);
    CHECK(saw_bold_italic);
    CHECK(saw_bold_link);

    const std::string joined = join_inlines(blk);
    CHECK(joined.find("alt text") != std::string::npos);
    CHECK(joined.find("alt text soft line\nhard line") != std::string::npos);

    // Embedded NUL byte maps cleanly to U+FFFD (\xEF\xBF\xBD)
    std::string with_nul = "a";
    with_nul.push_back('\0');
    with_nul.append("b");
    const auto nul_doc = parse_markdown(with_nul, NoteFormat::Markdown);
    REQUIRE(nul_doc.ok);
    REQUIRE(nul_doc.blocks.size() == 1);
    CHECK_EQ(join_inlines(nul_doc.blocks[0]), std::string("a\xEF\xBF\xBD" "b"));
}

TEST(MarkdownParser, ParagraphsBlockquotesHorizontalRulesAndCodeBlocks) {
    const std::string md =
        "Top para\n\n"
        "> Level 1\n"
        ">\n"
        ">> Level 2\n\n"
        "---\n\n"
        "```cpp\n"
        "int main() { return 0; }\n"
        "```\n";

    const auto doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 5);

    CHECK_EQ(doc.blocks[0].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[0].quote_depth, 0u);
    CHECK_EQ(join_inlines(doc.blocks[0]), std::string("Top para"));

    CHECK_EQ(doc.blocks[1].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[1].quote_depth, 1u);
    CHECK_EQ(join_inlines(doc.blocks[1]), std::string("Level 1"));

    CHECK_EQ(doc.blocks[2].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[2].quote_depth, 2u);
    CHECK_EQ(join_inlines(doc.blocks[2]), std::string("Level 2"));

    CHECK_EQ(doc.blocks[3].kind, BlockKind::HorizontalRule);
    CHECK_EQ(doc.blocks[3].quote_depth, 0u);

    CHECK_EQ(doc.blocks[4].kind, BlockKind::CodeBlock);
    CHECK_EQ(doc.blocks[4].code_language, std::string("cpp"));
    CHECK_EQ(doc.blocks[4].code_text, std::string("int main() { return 0; }\n"));
}

TEST(MarkdownParser, OrderedUnorderedNestedAndLooseLists) {
    const std::string md =
        "3. First ordered\n"
        "   - Nested bullet\n"
        "     1. Deep ordered\n"
        "4. Second ordered\n\n"
        "- Loose item one\n\n"
        "  Second paragraph in item one\n\n"
        "  ```txt\n"
        "  code inside item\n"
        "  ```\n\n"
        "- Loose item two\n";

    const auto doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 8);

    // 3. First ordered
    CHECK_EQ(doc.blocks[0].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[0].list_depth, 0u);
    CHECK(doc.blocks[0].list_ordered);
    CHECK_EQ(doc.blocks[0].list_number, 3u);
    CHECK(!doc.blocks[0].is_task);
    CHECK_EQ(join_inlines(doc.blocks[0]), std::string("First ordered"));

    // - Nested bullet
    CHECK_EQ(doc.blocks[1].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[1].list_depth, 1u);
    CHECK(!doc.blocks[1].list_ordered);
    CHECK_EQ(doc.blocks[1].list_number, 0u);
    CHECK_EQ(join_inlines(doc.blocks[1]), std::string("Nested bullet"));

    // 1. Deep ordered
    CHECK_EQ(doc.blocks[2].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[2].list_depth, 2u);
    CHECK(doc.blocks[2].list_ordered);
    CHECK_EQ(doc.blocks[2].list_number, 1u);
    CHECK_EQ(join_inlines(doc.blocks[2]), std::string("Deep ordered"));

    // 4. Second ordered
    CHECK_EQ(doc.blocks[3].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[3].list_depth, 0u);
    CHECK(doc.blocks[3].list_ordered);
    CHECK_EQ(doc.blocks[3].list_number, 4u);
    CHECK_EQ(join_inlines(doc.blocks[3]), std::string("Second ordered"));

    // Loose list items with continuation paragraph and code block
    CHECK_EQ(doc.blocks[4].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[4].list_depth, 0u);
    CHECK_EQ(join_inlines(doc.blocks[4]), std::string("Loose item one"));

    CHECK_EQ(doc.blocks[5].kind, BlockKind::Paragraph);
    CHECK_EQ(join_inlines(doc.blocks[5]), std::string("Second paragraph in item one"));

    CHECK_EQ(doc.blocks[6].kind, BlockKind::CodeBlock);
    CHECK_EQ(doc.blocks[6].code_language, std::string("txt"));
    CHECK_EQ(doc.blocks[6].code_text, std::string("code inside item\n"));

    CHECK_EQ(doc.blocks[7].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[7].list_depth, 0u);
    CHECK_EQ(join_inlines(doc.blocks[7]), std::string("Loose item two"));

    CHECK(doc.checkboxes.empty());
}

TEST(MarkdownParser, TaskCheckboxesRoundTripWithPatchAcrossLineEndingsAndUtf8) {
    // Mixed CRLF and LF, multi-byte UTF-8 before checkboxes, nested lists, blockquotes,
    // ordered tasks, and fake tasks inside inline code / fenced code / indented code.
    std::string body =
        "# Caf\xC3\xA9 \xF0\x9F\x93\x8C Tasks\r\n"
        "- [ ] Unchecked CRLF\r\n"
        "- [x] Checked LF\n"
        "  * [X] Nested upper-X\r\n"
        "> 1. [ ] Quoted ordered task\n"
        "- Regular non-task item with `- [ ]` inline code\r\n"
        "```\r\n"
        "- [ ] Fenced fake task\r\n"
        "```\n"
        "\n"
        "    - [x] Indented fake task\n";

    const auto doc = parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.checkboxes.size() == 4);

    CHECK(!doc.checkboxes[0].checked);
    CHECK(doc.checkboxes[1].checked);
    CHECK(doc.checkboxes[2].checked);
    CHECK(!doc.checkboxes[3].checked);

    for (const auto& cb : doc.checkboxes) {
        REQUIRE(cb.block_index < doc.blocks.size());
        const auto& blk = doc.blocks[cb.block_index];
        CHECK_EQ(blk.kind, BlockKind::ListItem);
        CHECK(blk.is_task);
        CHECK_EQ(blk.task_checked, cb.checked);
        CHECK_EQ(blk.task_mark_offset, cb.mark_offset);
        REQUIRE(cb.mark_offset > 0 && cb.mark_offset + 1 < body.size());
        CHECK_EQ(body[cb.mark_offset - 1], '[');
        CHECK_EQ(body[cb.mark_offset + 1], ']');
    }

    // Verify nested depth & quote depth on task items
    CHECK_EQ(doc.blocks[doc.checkboxes[2].block_index].list_depth, 1u);
    CHECK_EQ(doc.blocks[doc.checkboxes[3].block_index].quote_depth, 1u);
    CHECK(doc.blocks[doc.checkboxes[3].block_index].list_ordered);

    // Patch every checkbox via TextUtils::patch_task_checkbox and verify surgical round-trip
    const std::string original = body;
    for (const auto& cb : doc.checkboxes) {
        CHECK(patch_task_checkbox(body, cb.mark_offset));
    }

    // Exact same length; only the 4 checkbox mark bytes changed; all CRLF/LF bytes untouched
    CHECK_EQ(body.size(), original.size());
    std::size_t diff_count = 0;
    for (std::size_t i = 0; i < body.size(); ++i) {
        if (body[i] != original[i]) {
            ++diff_count;
        }
    }
    CHECK_EQ(diff_count, 4u);

    const auto reparsed = parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(reparsed.ok);
    REQUIRE(reparsed.checkboxes.size() == 4);
    CHECK(reparsed.checkboxes[0].checked);
    CHECK(!reparsed.checkboxes[1].checked);
    CHECK(!reparsed.checkboxes[2].checked);
    CHECK(reparsed.checkboxes[3].checked);
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK_EQ(reparsed.checkboxes[i].mark_offset, doc.checkboxes[i].mark_offset);
    }
}

TEST(MarkdownParser, TaskCheckboxesPureCrlfAndPureLfRoundTrip) {
    // Pure CRLF
    std::string crlf = "- [ ] one\r\n- [x] two\r\n";
    CHECK_EQ(detect_line_ending(crlf), LineEnding::Crlf);
    const auto d_crlf = parse_markdown(crlf, NoteFormat::Markdown);
    REQUIRE(d_crlf.ok);
    REQUIRE(d_crlf.checkboxes.size() == 2);
    CHECK(patch_task_checkbox(crlf, d_crlf.checkboxes[0].mark_offset));
    CHECK_EQ(crlf, std::string("- [x] one\r\n- [x] two\r\n"));
    CHECK_EQ(detect_line_ending(crlf), LineEnding::Crlf);

    // Pure LF
    std::string lf = "- [ ] one\n- [x] two\n";
    CHECK_EQ(detect_line_ending(lf), LineEnding::Lf);
    const auto d_lf = parse_markdown(lf, NoteFormat::Markdown);
    REQUIRE(d_lf.ok);
    REQUIRE(d_lf.checkboxes.size() == 2);
    CHECK(patch_task_checkbox(lf, d_lf.checkboxes[1].mark_offset));
    CHECK_EQ(lf, std::string("- [ ] one\n- [ ] two\n"));
    CHECK_EQ(detect_line_ending(lf), LineEnding::Lf);
}

TEST(MarkdownParser, NestedSameInlineStyleAndListStartingWithCodeBlock) {
    const std::string md =
        "**outer __inner__ still-outer**\n\n"
        "- ```\n"
        "  first code\n"
        "  ```\n\n"
        "  after code\n";

    const auto doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 4);

    // Nested bold must stay bold for "still-outer"
    CHECK_EQ(doc.blocks[0].kind, BlockKind::Paragraph);
    REQUIRE(!doc.blocks[0].inlines.empty());
    CHECK_EQ(join_inlines(doc.blocks[0]), std::string("outer inner still-outer"));
    for (const auto& span : doc.blocks[0].inlines) {
        CHECK(has_style(span.style, InlineStyle::Bold));
    }

    // List item starting with code block preserves document order: ListItem -> CodeBlock -> Paragraph
    CHECK_EQ(doc.blocks[1].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[2].kind, BlockKind::CodeBlock);
    CHECK_EQ(doc.blocks[2].code_text, std::string("first code\n"));
    CHECK_EQ(doc.blocks[3].kind, BlockKind::Paragraph);
    CHECK_EQ(join_inlines(doc.blocks[3]), std::string("after code"));
}

TEST(MarkdownParser, DeterministicAndReentrantAcrossRepeatedCalls) {
    const std::string md1 = "# One\n- [ ] Task A\n";
    const std::string md2 = "## Two\n- [x] Task B\n- [ ] Task C\n";

    const auto d1a = parse_markdown(md1, NoteFormat::Markdown);
    const auto d2 = parse_markdown(md2, NoteFormat::Markdown);
    const auto d1b = parse_markdown(md1, NoteFormat::Markdown);

    REQUIRE(d1a.ok && d2.ok && d1b.ok);
    CHECK(d1a.blocks == d1b.blocks);
    CHECK(d1a.headings == d1b.headings);
    CHECK(d1a.checkboxes == d1b.checkboxes);
    CHECK_EQ(d2.checkboxes.size(), 2u);
}

TEST(MarkdownParser, EnclosingListCountDisambiguatesTopLevelAndNestedBlocks) {
    const std::string md =
        "Top paragraph\n\n"
        "- Depth-0 item\n\n"
        "  Depth-0 continuation\n\n"
        "  ```txt\n"
        "  depth0 code\n"
        "  ```\n\n"
        "  ---\n\n"
        "  ## Depth-0 heading\n\n"
        "  > Depth-0 quote\n\n"
        "  - Depth-1 item\n\n"
        "    Depth-1 continuation\n\n"
        "    > Depth-1 quote\n\n"
        "Back to top\n";

    const auto doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 11u);

    // Top-level paragraph
    CHECK_EQ(doc.blocks[0].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[0].list_depth, 0u);
    CHECK_EQ(doc.blocks[0].enclosing_list_count, 0u);

    // Depth-0 list item and nested child blocks all carry enclosing_list_count == 1
    CHECK_EQ(doc.blocks[1].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[1].list_depth, 0u);
    CHECK_EQ(doc.blocks[1].enclosing_list_count, 1u);

    CHECK_EQ(doc.blocks[2].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[2].list_depth, 0u);
    CHECK_EQ(doc.blocks[2].enclosing_list_count, 1u);

    CHECK_EQ(doc.blocks[3].kind, BlockKind::CodeBlock);
    CHECK_EQ(doc.blocks[3].list_depth, 0u);
    CHECK_EQ(doc.blocks[3].enclosing_list_count, 1u);

    CHECK_EQ(doc.blocks[4].kind, BlockKind::HorizontalRule);
    CHECK_EQ(doc.blocks[4].list_depth, 0u);
    CHECK_EQ(doc.blocks[4].enclosing_list_count, 1u);

    CHECK_EQ(doc.blocks[5].kind, BlockKind::Heading);
    CHECK_EQ(doc.blocks[5].list_depth, 0u);
    CHECK_EQ(doc.blocks[5].enclosing_list_count, 1u);

    CHECK_EQ(doc.blocks[6].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[6].quote_depth, 1u);
    CHECK_EQ(doc.blocks[6].list_depth, 0u);
    CHECK_EQ(doc.blocks[6].enclosing_list_count, 1u);

    // Depth-1 list item and its child blocks carry enclosing_list_count == 2
    CHECK_EQ(doc.blocks[7].kind, BlockKind::ListItem);
    CHECK_EQ(doc.blocks[7].list_depth, 1u);
    CHECK_EQ(doc.blocks[7].enclosing_list_count, 2u);

    CHECK_EQ(doc.blocks[8].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[8].list_depth, 1u);
    CHECK_EQ(doc.blocks[8].enclosing_list_count, 2u);

    CHECK_EQ(doc.blocks[9].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[9].quote_depth, 1u);
    CHECK_EQ(doc.blocks[9].list_depth, 1u);
    CHECK_EQ(doc.blocks[9].enclosing_list_count, 2u);

    // Reset back to top-level after leaving lists
    CHECK_EQ(doc.blocks[10].kind, BlockKind::Paragraph);
    CHECK_EQ(doc.blocks[10].list_depth, 0u);
    CHECK_EQ(doc.blocks[10].enclosing_list_count, 0u);
}

TEST(MarkdownParser, BackslashHardBreakAndSetextSoftBreak) {
    const std::string md = "alpha\nbeta\\\ngamma\n\nTop\nSub\n===\n";
    const auto doc = parse_markdown(md, NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 2u);

    CHECK_EQ(doc.blocks[0].kind, BlockKind::Paragraph);
    CHECK_EQ(join_inlines(doc.blocks[0]), std::string("alpha beta\ngamma"));

    CHECK_EQ(doc.blocks[1].kind, BlockKind::Heading);
    CHECK_EQ(doc.blocks[1].heading_level, static_cast<std::uint8_t>(1));
    CHECK_EQ(join_inlines(doc.blocks[1]), std::string("Top Sub"));
    REQUIRE(doc.headings.size() == 1u);
    CHECK_EQ(doc.headings[0].plain_text, std::string("Top Sub"));
    CHECK_EQ(doc.headings[0].block_index, std::size_t{1});
}

TEST(MarkdownParser, ReferenceLinksMailtoAutolinkAndDeferredPipeTableBeforeCheckbox) {
    // 1. Reference-style link + mailto autolink + hidden reference definition preceding checkbox
    std::string ref_md =
        "[ref][k] <user@ex.test>\n\n"
        "[k]: https://ref.test/p\n\n"
        "- [ ] after\n";

    const auto ref_doc = parse_markdown(ref_md, NoteFormat::Markdown);
    REQUIRE(ref_doc.ok);
    REQUIRE(ref_doc.blocks.size() == 2u);
    CHECK_EQ(ref_doc.blocks[0].kind, BlockKind::Paragraph);

    bool saw_ref_link = false;
    bool saw_mailto = false;
    for (const auto& span : ref_doc.blocks[0].inlines) {
        if (span.text == "ref" && span.style == InlineStyle::Link &&
            span.href == "https://ref.test/p") {
            saw_ref_link = true;
        }
        if (span.text == "user@ex.test" && span.style == InlineStyle::Link &&
            span.href == "mailto:user@ex.test") {
            saw_mailto = true;
        }
    }
    CHECK(saw_ref_link);
    CHECK(saw_mailto);

    REQUIRE(ref_doc.checkboxes.size() == 1u);
    CHECK(!ref_doc.checkboxes[0].checked);
    CHECK(patch_task_checkbox(ref_md, ref_doc.checkboxes[0].mark_offset));
    const auto ref_reparsed = parse_markdown(ref_md, NoteFormat::Markdown);
    REQUIRE(ref_reparsed.ok);
    REQUIRE(ref_reparsed.checkboxes.size() == 1u);
    CHECK(ref_reparsed.checkboxes[0].checked);
    CHECK_EQ(ref_reparsed.checkboxes[0].mark_offset, ref_doc.checkboxes[0].mark_offset);

    // 2. Deferred GFM pipe-table stays literal Paragraph text and keeps checkbox offset exact
    std::string tbl_md =
        "| A | B |\n"
        "| - | - |\n"
        "| 1 | 2 |\n\n"
        "- [ ] after\n";

    const auto tbl_doc = parse_markdown(tbl_md, NoteFormat::Markdown);
    REQUIRE(tbl_doc.ok);
    REQUIRE(tbl_doc.blocks.size() == 2u);
    CHECK_EQ(tbl_doc.blocks[0].kind, BlockKind::Paragraph);
    CHECK_EQ(join_inlines(tbl_doc.blocks[0]), std::string("| A | B | | - | - | | 1 | 2 |"));

    REQUIRE(tbl_doc.checkboxes.size() == 1u);
    CHECK(!tbl_doc.checkboxes[0].checked);
    CHECK(patch_task_checkbox(tbl_md, tbl_doc.checkboxes[0].mark_offset));
    const auto tbl_reparsed = parse_markdown(tbl_md, NoteFormat::Markdown);
    REQUIRE(tbl_reparsed.ok);
    REQUIRE(tbl_reparsed.checkboxes.size() == 1u);
    CHECK(tbl_reparsed.checkboxes[0].checked);
    CHECK_EQ(tbl_reparsed.checkboxes[0].mark_offset, tbl_doc.checkboxes[0].mark_offset);
}
