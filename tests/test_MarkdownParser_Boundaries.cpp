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

std::string make_with_nul(std::string_view prefix, std::size_t nul_count, std::string_view suffix) {
    std::string out;
    out.reserve(prefix.size() + nul_count + suffix.size());
    out.append(prefix);
    out.append(nul_count, '\0');
    out.append(suffix);
    return out;
}

bool has_no_raw_nul(const ParsedDocument& doc) {
    for (const auto& blk : doc.blocks) {
        if (blk.code_text.find('\0') != std::string::npos ||
            blk.code_language.find('\0') != std::string::npos) {
            return false;
        }
        for (const auto& span : blk.inlines) {
            if (span.text.find('\0') != std::string::npos ||
                span.href.find('\0') != std::string::npos) {
                return false;
            }
        }
    }
    for (const auto& heading : doc.headings) {
        if (heading.plain_text.find('\0') != std::string::npos) {
            return false;
        }
    }
    return true;
}

}  // namespace

TEST(MarkdownParser, NullBytesInCodeAndHtmlBlocks_ReplacedWithoutLeakingRawNul) {
    struct NullCase {
        std::string input;
        BlockKind expected_kind;
        bool is_code_text;
        std::string expected_text;
    };

    const std::vector<NullCase> cases = {
        {make_with_nul("```\na", 1, "b\n```\n"), BlockKind::CodeBlock, true,
         std::string("a\xEF\xBF\xBD" "b\n")},
        {make_with_nul("```\n", 2, "\n```\n"), BlockKind::CodeBlock, true,
         std::string("\xEF\xBF\xBD\xEF\xBF\xBD\n")},
        {make_with_nul("    a", 1, "\n"), BlockKind::CodeBlock, true,
         std::string("a\xEF\xBF\xBD\n")},
        {make_with_nul("<div>a", 1, "b</div>\n"), BlockKind::Paragraph, false,
         std::string("<div>a\xEF\xBF\xBD" "b</div>\n")},
        {make_with_nul("`a", 1, "b`"), BlockKind::Paragraph, false,
         std::string("a\xEF\xBF\xBD" "b")},
        {std::string(1, '\0'), BlockKind::Paragraph, false,
         std::string("\xEF\xBF\xBD")},
    };

    for (const auto& tc : cases) {
        const auto doc = parse_markdown(tc.input, NoteFormat::Markdown);
        CHECK(doc.ok);
        CHECK_EQ(doc.blocks.size(), std::size_t{1});
        if (!doc.ok || doc.blocks.size() != 1u) {
            continue;
        }
        const auto& blk = doc.blocks[0];
        CHECK_EQ(blk.kind, tc.expected_kind);
        const std::string actual = tc.is_code_text ? blk.code_text : join_inlines(blk);
        CHECK_EQ(actual, tc.expected_text);
        CHECK(actual.find('\0') == std::string::npos);
    }
}

TEST(MarkdownParser, TaskCheckboxOffsetExtremesBareCrAndNearMisses_ExactRoundTrip) {
    // EOF-exact 5-byte task items (zero trailing text or newline).
    struct EofTaskCase {
        std::string_view initial;
        bool expected_checked;
        std::string_view after_first_patch;
        std::string_view after_second_patch;
    };

    const std::vector<EofTaskCase> eof_cases = {
        {"- [ ]", false, "- [x]", "- [ ]"},
        {"- [x]", true, "- [ ]", "- [x]"},
        {"- [X]", true, "- [ ]", "- [x]"},
    };

    for (const auto& ec : eof_cases) {
        std::string eof_body(ec.initial);
        const auto eof_doc = parse_markdown(eof_body, NoteFormat::Markdown);
        CHECK(eof_doc.ok);
        CHECK_EQ(eof_doc.checkboxes.size(), std::size_t{1});
        if (!eof_doc.ok || eof_doc.checkboxes.size() != 1u) {
            continue;
        }
        CHECK_EQ(eof_doc.checkboxes[0].mark_offset, std::size_t{3});
        CHECK_EQ(eof_doc.checkboxes[0].checked, ec.expected_checked);

        CHECK(patch_task_checkbox(eof_body, eof_doc.checkboxes[0].mark_offset));
        CHECK_EQ(eof_body, std::string(ec.after_first_patch));

        CHECK(patch_task_checkbox(eof_body, eof_doc.checkboxes[0].mark_offset));
        CHECK_EQ(eof_body, std::string(ec.after_second_patch));
    }

    // Valid tab and 4-space indent boundaries.
    struct IndentTaskCase {
        std::string_view initial;
        std::size_t expected_offset;
        std::string_view after_patch;
    };

    const std::vector<IndentTaskCase> indent_cases = {
        {"-\t[ ] tab", std::size_t{3}, "-\t[x] tab"},
        {"-    [ ] four", std::size_t{6}, "-    [x] four"},
    };

    for (const auto& ic : indent_cases) {
        std::string indent_body(ic.initial);
        const auto indent_doc = parse_markdown(indent_body, NoteFormat::Markdown);
        CHECK(indent_doc.ok);
        CHECK_EQ(indent_doc.checkboxes.size(), std::size_t{1});
        if (!indent_doc.ok || indent_doc.checkboxes.size() != 1u) {
            continue;
        }
        CHECK_EQ(indent_doc.checkboxes[0].mark_offset, ic.expected_offset);
        CHECK(!indent_doc.checkboxes[0].checked);

        CHECK(patch_task_checkbox(indent_body, indent_doc.checkboxes[0].mark_offset));
        CHECK_EQ(indent_body, std::string(ic.after_patch));
        const auto indent_reparsed = parse_markdown(indent_body, NoteFormat::Markdown);
        CHECK(indent_reparsed.ok);
        CHECK_EQ(indent_reparsed.checkboxes.size(), std::size_t{1});
        if (indent_reparsed.ok && indent_reparsed.checkboxes.size() == 1u) {
            CHECK_EQ(indent_reparsed.checkboxes[0].mark_offset, ic.expected_offset);
            CHECK(indent_reparsed.checkboxes[0].checked);
        }

        CHECK(patch_task_checkbox(indent_body, indent_doc.checkboxes[0].mark_offset));
        CHECK_EQ(indent_body, std::string(ic.initial));
        const auto indent_restored = parse_markdown(indent_body, NoteFormat::Markdown);
        CHECK(indent_restored.ok);
        CHECK_EQ(indent_restored.checkboxes.size(), std::size_t{1});
        if (indent_restored.ok && indent_restored.checkboxes.size() == 1u) {
            CHECK_EQ(indent_restored.checkboxes[0].mark_offset, ic.expected_offset);
            CHECK(!indent_restored.checkboxes[0].checked);
        }
    }

    // Near-miss non-task items must parse cleanly with zero checkboxes and is_task == false.
    const std::vector<std::string_view> near_misses = {
        "-     [ ] five",
        "- [ ]no-space",
        "- [] empty",
        "- [?] unknown",
        "- [xx] double",
        "- [\t] tab-mark",
        "- \\[ ] escaped",
        "- [ ]\xC2\xA0" "nbsp",
        "- > [ ] quoted",
    };

    for (const auto nm : near_misses) {
        const auto nm_doc = parse_markdown(nm, NoteFormat::Markdown);
        CHECK(nm_doc.ok);
        CHECK(nm_doc.checkboxes.empty());
        for (const auto& nm_blk : nm_doc.blocks) {
            CHECK(!nm_blk.is_task);
        }
    }

    // Bare-CR mixed line endings.
    std::string cr = "# CR\r- [ ] a\r- [x] b\r\n- [X] c\n- [ ] d";
    CHECK_EQ(cr.size(), std::size_t{37});
    CHECK_EQ(detect_line_ending(cr), LineEnding::Mixed);

    const auto cr_doc = parse_markdown(cr, NoteFormat::Markdown);
    REQUIRE(cr_doc.ok);
    REQUIRE(cr_doc.checkboxes.size() == 4u);

    const std::size_t expected_offsets[4] = {8u, 16u, 25u, 33u};
    const bool expected_initial_checked[4] = {false, true, true, false};
    const bool expected_toggled_checked[4] = {true, false, false, true};

    for (std::size_t i = 0; i < 4u; ++i) {
        CHECK_EQ(cr_doc.checkboxes[i].mark_offset, expected_offsets[i]);
        CHECK_EQ(cr_doc.checkboxes[i].checked, expected_initial_checked[i]);
    }

    const std::string cr_original = cr;
    for (const auto& cb : cr_doc.checkboxes) {
        CHECK(patch_task_checkbox(cr, cb.mark_offset));
    }

    CHECK_EQ(cr.size(), std::size_t{37});
    std::size_t cr_diff_count = 0;
    for (std::size_t i = 0; i < cr.size(); ++i) {
        if (cr[i] != cr_original[i]) {
            ++cr_diff_count;
            const bool is_mark_offset =
                (i == expected_offsets[0] || i == expected_offsets[1] ||
                 i == expected_offsets[2] || i == expected_offsets[3]);
            CHECK(is_mark_offset);
        }
    }
    CHECK_EQ(cr_diff_count, std::size_t{4});
    CHECK_EQ(detect_line_ending(cr), LineEnding::Mixed);

    const auto cr_reparsed = parse_markdown(cr, NoteFormat::Markdown);
    REQUIRE(cr_reparsed.ok);
    REQUIRE(cr_reparsed.checkboxes.size() == 4u);
    for (std::size_t i = 0; i < 4u; ++i) {
        CHECK_EQ(cr_reparsed.checkboxes[i].mark_offset, expected_offsets[i]);
        CHECK_EQ(cr_reparsed.checkboxes[i].checked, expected_toggled_checked[i]);
    }
}

TEST(MarkdownParser, AttributesAdversarialStringsAndEmptyConstructs_PreservedSafely) {
    // 1. Angle-bracketed link href with embedded NUL.
    const std::string nul_href_input = make_with_nul("[nul](<https://ex.com/a", 1, "b>)");
    const auto nul_href_doc = parse_markdown(nul_href_input, NoteFormat::Markdown);
    CHECK(nul_href_doc.ok);
    CHECK(has_no_raw_nul(nul_href_doc));
    if (nul_href_doc.ok && nul_href_doc.blocks.size() == 1u &&
        nul_href_doc.blocks[0].inlines.size() == 1u) {
        CHECK_EQ(nul_href_doc.blocks[0].inlines[0].style, InlineStyle::Link);
        CHECK_EQ(nul_href_doc.blocks[0].inlines[0].href,
                 std::string("https://ex.com/a\xEF\xBF\xBD" "b"));
    } else {
        CHECK_EQ(nul_href_doc.blocks.size(), std::size_t{1});
        if (!nul_href_doc.blocks.empty()) {
            CHECK_EQ(nul_href_doc.blocks[0].inlines.size(), std::size_t{1});
        }
    }

    // 2. Fenced code lang with embedded NUL.
    const std::string nul_lang_input = make_with_nul("```c", 1, "pp\nx\n```\n");
    const auto nul_lang_doc = parse_markdown(nul_lang_input, NoteFormat::Markdown);
    CHECK(nul_lang_doc.ok);
    CHECK(has_no_raw_nul(nul_lang_doc));
    CHECK_EQ(nul_lang_doc.blocks.size(), std::size_t{1});
    if (nul_lang_doc.ok && nul_lang_doc.blocks.size() == 1u) {
        CHECK_EQ(nul_lang_doc.blocks[0].kind, BlockKind::CodeBlock);
        CHECK_EQ(nul_lang_doc.blocks[0].code_language, std::string("c\xEF\xBF\xBD" "pp"));
        CHECK_EQ(nul_lang_doc.blocks[0].code_text, std::string("x\n"));
    }

    // 3. Empty links and empty-alt image.
    const auto empty_link_doc = parse_markdown("[empty]()", NoteFormat::Markdown);
    CHECK(empty_link_doc.ok);
    CHECK(has_no_raw_nul(empty_link_doc));
    CHECK_EQ(empty_link_doc.blocks.size(), std::size_t{1});
    if (empty_link_doc.ok && empty_link_doc.blocks.size() == 1u) {
        CHECK_EQ(empty_link_doc.blocks[0].inlines.size(), std::size_t{1});
        if (empty_link_doc.blocks[0].inlines.size() == 1u) {
            CHECK_EQ(empty_link_doc.blocks[0].inlines[0].text, std::string("empty"));
            CHECK_EQ(empty_link_doc.blocks[0].inlines[0].style, InlineStyle::Link);
            CHECK(empty_link_doc.blocks[0].inlines[0].href.empty());
        }
    }

    const auto bare_empty_link_doc = parse_markdown("[]()", NoteFormat::Markdown);
    CHECK(bare_empty_link_doc.ok);
    CHECK(has_no_raw_nul(bare_empty_link_doc));

    const auto img_no_alt_doc = parse_markdown("![](img.png)", NoteFormat::Markdown);
    CHECK(img_no_alt_doc.ok);
    CHECK(has_no_raw_nul(img_no_alt_doc));
    for (const auto& img_blk : img_no_alt_doc.blocks) {
        for (const auto& img_span : img_blk.inlines) {
            CHECK(img_span.text.find("img.png") == std::string::npos);
        }
    }

    // 4. Escaped parentheses and HTML entity in href.
    const auto escaped_href_doc =
        parse_markdown(R"([e](https://ex.com/a\(b\)?x=1&amp;y=2))", NoteFormat::Markdown);
    CHECK(escaped_href_doc.ok);
    CHECK(has_no_raw_nul(escaped_href_doc));
    CHECK_EQ(escaped_href_doc.blocks.size(), std::size_t{1});
    if (escaped_href_doc.ok && escaped_href_doc.blocks.size() == 1u) {
        CHECK_EQ(escaped_href_doc.blocks[0].inlines.size(), std::size_t{1});
        if (escaped_href_doc.blocks[0].inlines.size() == 1u) {
            CHECK_EQ(escaped_href_doc.blocks[0].inlines[0].style, InlineStyle::Link);
            CHECK_EQ(escaped_href_doc.blocks[0].inlines[0].href,
                     std::string("https://ex.com/a(b)?x=1&amp;y=2"));
        }
    }

    // 5. All 5 inline style flags combined on a single span.
    const InlineStyle combo_style = InlineStyle::Bold | InlineStyle::Italic |
                                    InlineStyle::Strikethrough | InlineStyle::Code |
                                    InlineStyle::Link;
    const auto combo_doc =
        parse_markdown("[***~~`combo`~~***](https://ex.com)", NoteFormat::Markdown);
    CHECK(combo_doc.ok);
    CHECK(has_no_raw_nul(combo_doc));
    CHECK_EQ(combo_doc.blocks.size(), std::size_t{1});
    if (combo_doc.ok && combo_doc.blocks.size() == 1u) {
        CHECK_EQ(combo_doc.blocks[0].inlines.size(), std::size_t{1});
        if (combo_doc.blocks[0].inlines.size() == 1u) {
            CHECK_EQ(combo_doc.blocks[0].inlines[0].text, std::string("combo"));
            CHECK_EQ(combo_doc.blocks[0].inlines[0].style, combo_style);
            CHECK_EQ(combo_doc.blocks[0].inlines[0].href, std::string("https://ex.com"));
        }
    }

    // 6. Tilde fence with extra info string and format/template tokens.
    const auto tilde_doc = parse_markdown(
        "~~~   python   title=\"hi\"\nprint(\"%s {{x}}\")\n~~~", NoteFormat::Markdown);
    CHECK(tilde_doc.ok);
    CHECK(has_no_raw_nul(tilde_doc));
    CHECK_EQ(tilde_doc.blocks.size(), std::size_t{1});
    if (tilde_doc.ok && tilde_doc.blocks.size() == 1u) {
        CHECK_EQ(tilde_doc.blocks[0].kind, BlockKind::CodeBlock);
        CHECK_EQ(tilde_doc.blocks[0].code_language, std::string("python"));
        CHECK_EQ(tilde_doc.blocks[0].code_text, std::string("print(\"%s {{x}}\")\n"));
    }

    // 7. Unclosed fenced code block at EOF without trailing newline.
    const auto unclosed_doc = parse_markdown("```rust\nlet x = 1;", NoteFormat::Markdown);
    CHECK(unclosed_doc.ok);
    CHECK(has_no_raw_nul(unclosed_doc));
    CHECK_EQ(unclosed_doc.blocks.size(), std::size_t{1});
    if (unclosed_doc.ok && unclosed_doc.blocks.size() == 1u) {
        CHECK_EQ(unclosed_doc.blocks[0].kind, BlockKind::CodeBlock);
        CHECK_EQ(unclosed_doc.blocks[0].code_language, std::string("rust"));
        CHECK_EQ(unclosed_doc.blocks[0].code_text, std::string("let x = 1;\n"));
    }

    // 8. Raw HTML script block treated as plain paragraph text.
    const auto html_doc =
        parse_markdown("<script>alert('x')</script>\n", NoteFormat::Markdown);
    CHECK(html_doc.ok);
    CHECK(has_no_raw_nul(html_doc));
    CHECK_EQ(html_doc.blocks.size(), std::size_t{1});
    if (html_doc.ok && html_doc.blocks.size() == 1u) {
        CHECK_EQ(html_doc.blocks[0].kind, BlockKind::Paragraph);
        CHECK_EQ(join_inlines(html_doc.blocks[0]), std::string("<script>alert('x')</script>\n"));
    }

    // 9. Adversarial format tokens, templates, quotes, and UTF-8 scalar boundaries.
    const std::string adversarial_input =
        std::string(R"(%s %n 100% Normal {{tmpl}} "quoted"val )") +
        "\xED\x9F\xBF\xEE\x80\x80\xF4\x8F\xBF\xBF";
    const auto adversarial_doc = parse_markdown(adversarial_input, NoteFormat::Markdown);
    CHECK(adversarial_doc.ok);
    CHECK(has_no_raw_nul(adversarial_doc));
    CHECK_EQ(adversarial_doc.blocks.size(), std::size_t{1});
    if (adversarial_doc.ok && adversarial_doc.blocks.size() == 1u) {
        CHECK_EQ(adversarial_doc.blocks[0].kind, BlockKind::Paragraph);
        CHECK_EQ(join_inlines(adversarial_doc.blocks[0]), adversarial_input);
    }
}

TEST(MarkdownParser, EmptyHeadingClosingHashesTenDigitListAndNullStringView_HandledCleanly) {
    const NoteFormat formats[] = {NoteFormat::Markdown, NoteFormat::PlainText};

    // Default-constructed string_view (data() == nullptr, size() == 0).
    const std::string_view null_sv{};
    CHECK(null_sv.data() == nullptr);
    CHECK_EQ(null_sv.size(), std::size_t{0});
    for (const NoteFormat fmt : formats) {
        const auto null_doc = parse_markdown(null_sv, fmt);
        CHECK(null_doc.ok);
        CHECK(null_doc.blocks.empty());
        CHECK(null_doc.headings.empty());
        CHECK(null_doc.checkboxes.empty());
    }

    // Empty ATX heading.
    const auto empty_h_doc = parse_markdown("#\n", NoteFormat::Markdown);
    CHECK(empty_h_doc.ok);
    CHECK_EQ(empty_h_doc.headings.size(), std::size_t{1});
    if (empty_h_doc.ok && empty_h_doc.headings.size() == 1u) {
        CHECK_EQ(empty_h_doc.headings[0].level, static_cast<std::uint8_t>(1));
        CHECK(empty_h_doc.headings[0].plain_text.empty());
        CHECK(empty_h_doc.headings[0].block_index < empty_h_doc.blocks.size());
        if (empty_h_doc.headings[0].block_index < empty_h_doc.blocks.size()) {
            CHECK_EQ(empty_h_doc.blocks[empty_h_doc.headings[0].block_index].kind,
                     BlockKind::Heading);
        }
    }

    // Closing hashes with surrounding padding.
    const auto trim_h_doc = parse_markdown("###   Trim   ###\n", NoteFormat::Markdown);
    CHECK(trim_h_doc.ok);
    CHECK_EQ(trim_h_doc.headings.size(), std::size_t{1});
    if (trim_h_doc.ok && trim_h_doc.headings.size() == 1u) {
        CHECK_EQ(trim_h_doc.headings[0].level, static_cast<std::uint8_t>(3));
        CHECK_EQ(trim_h_doc.headings[0].plain_text, std::string("Trim"));
    }

    // 10-digit ordered list boundary (must stay a Paragraph per CommonMark).
    const auto ten_digit_doc = parse_markdown("1000000000. ten", NoteFormat::Markdown);
    CHECK(ten_digit_doc.ok);
    CHECK_EQ(ten_digit_doc.blocks.size(), std::size_t{1});
    if (ten_digit_doc.ok && ten_digit_doc.blocks.size() == 1u) {
        CHECK_EQ(ten_digit_doc.blocks[0].kind, BlockKind::Paragraph);
        CHECK_EQ(join_inlines(ten_digit_doc.blocks[0]), std::string("1000000000. ten"));
    }

    // Invalid UTF-8 boundary sequences rejected in both Markdown and PlainText modes.
    const std::vector<std::string_view> invalid_utf8_cases = {
        "\xC0\xAF",             // overlong 2-byte sequence
        "\xF4\x90\x80\x80",     // code point above U+10FFFF
        "\xE2\x82",             // truncated 3-byte sequence
    };
    for (const auto bad : invalid_utf8_cases) {
        for (const NoteFormat fmt : formats) {
            const auto bad_doc = parse_markdown(bad, fmt);
            CHECK(!bad_doc.ok);
            CHECK(bad_doc.blocks.empty());
            CHECK(bad_doc.headings.empty());
            CHECK(bad_doc.checkboxes.empty());
        }
    }
}
