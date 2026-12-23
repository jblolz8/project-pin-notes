#include "TestFramework.hpp"
#include "core/MarkdownParser.hpp"
#include "core/TextUtils.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <random>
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

TEST(MarkdownParser, SeededCheckboxPatchSoakWithNullBytes_ZeroOffsetDrift) {
    constexpr std::size_t kSections = 8u;
    constexpr std::size_t kItemsPerSection = 32u;
    constexpr std::size_t kTotalCheckboxes = kSections * kItemsPerSection;
    constexpr char kMarks[3] = {' ', 'x', 'X'};
    constexpr const char* kMarkers[3] = {"- ", "* ", "1. "};

    // Arrange: 8 sections x 32 checkboxes with 8 embedded NUL bytes per section (64 total),
    // multi-byte UTF-8, alternating CRLF/LF, and fake headings/tasks in fenced & indented code.
    std::string body;
    body.reserve(12288u);
    for (std::size_t sec = 0u; sec < kSections; ++sec) {
        const std::string_view sec_eol = (sec % 2u == 0u) ? "\r\n" : "\n";

        // Heading: 2-, 3-, and 4-byte UTF-8 codepoints plus 2 embedded NUL bytes.
        body.append("# Section ");
        body.append(std::to_string(sec));
        body.append(" \xC3\xA9 \xE4\xB8\xAD \xF0\x9F\x93\x8C ");
        body.push_back('\0');
        body.append("h");
        body.push_back('\0');
        body.append(sec_eol);
        body.append(sec_eol);

        // Paragraph: 4 embedded NUL bytes in text + 2 embedded NUL bytes in <href>.
        body.append("Para ");
        body.push_back('\0');
        body.append("p");
        body.push_back('\0');
        body.append("q");
        body.push_back('\0');
        body.append("r");
        body.push_back('\0');
        body.append(" [l](<https://ex.test/s");
        body.append(std::to_string(sec));
        body.push_back('\0');
        body.append("a");
        body.push_back('\0');
        body.append("b>)");
        body.append(sec_eol);
        body.append(sec_eol);

        // Fenced code block without NUL bytes.
        body.append("```md");
        body.append(sec_eol);
        body.append("# Fake Heading");
        body.append(sec_eol);
        body.append("- [ ] fake fenced");
        body.append(sec_eol);
        body.append("```");
        body.append(sec_eol);
        body.append(sec_eol);

        // Indented code block (4 spaces, separated by blank lines) without NUL bytes.
        body.append("    # Fake Indented");
        body.append(sec_eol);
        body.append("    - [x] fake indented");
        body.append(sec_eol);
        body.append(sec_eol);

        // 32 real task checkboxes cycling [ ], [x], [X] and markers "- ", "* ", "1. ".
        for (std::size_t item = 0u; item < kItemsPerSection; ++item) {
            const std::size_t global_idx = sec * kItemsPerSection + item;
            const std::string_view item_eol = ((sec + item) % 2u == 0u) ? "\r\n" : "\n";
            body.append(kMarkers[item % 3u]);
            body.push_back('[');
            body.push_back(kMarks[global_idx % 3u]);
            body.append("] item ");
            body.append(std::to_string(global_idx));
            body.append(" \xC3\xA9");
            body.append(item_eol);
        }
        body.append(sec_eol);
    }

    CHECK_EQ(static_cast<std::size_t>(std::count(body.begin(), body.end(), '\0')), 64u);

    const std::size_t initial_size = body.size();
    const ParsedDocument initial = parse_markdown(body, NoteFormat::Markdown);
    REQUIRE(initial.ok);
    REQUIRE(initial.headings.size() == kSections);
    REQUIRE(initial.checkboxes.size() == kTotalCheckboxes);

    std::size_t headings_with_replacement = 0u;
    for (const auto& h : initial.headings) {
        CHECK(h.plain_text.find('\0') == std::string::npos);
        if (h.plain_text.find("\xEF\xBF\xBD") != std::string::npos) {
            ++headings_with_replacement;
        }
    }
    CHECK_EQ(headings_with_replacement, kSections);

    std::size_t links_with_replacement = 0u;
    for (const auto& blk : initial.blocks) {
        for (const auto& span : blk.inlines) {
            CHECK(span.text.find('\0') == std::string::npos);
            CHECK(span.href.find('\0') == std::string::npos);
            if (span.style == InlineStyle::Link) {
                const std::string expected_link_href =
                    std::string("https://ex.test/s") +
                    std::to_string(links_with_replacement) + "\xEF\xBF\xBD" "a\xEF\xBF\xBD" "b";
                CHECK_EQ(span.href, expected_link_href);
                if (span.href.find("\xEF\xBF\xBD") != std::string::npos) {
                    ++links_with_replacement;
                }
            }
        }
    }
    CHECK_EQ(links_with_replacement, kSections);

    std::vector<bool> expected_checked(kTotalCheckboxes, false);
    bool found_upper = false;
    std::size_t upper_idx = 0u;
    for (std::size_t i = 0u; i < kTotalCheckboxes; ++i) {
        const auto& cb = initial.checkboxes[i];
        REQUIRE(cb.block_index < initial.blocks.size());
        REQUIRE(cb.mark_offset > 0u && cb.mark_offset + 1u < body.size());
        CHECK_EQ(body[cb.mark_offset - 1u], '[');
        CHECK_EQ(body[cb.mark_offset + 1u], ']');
        CHECK_EQ(initial.blocks[cb.block_index].task_mark_offset, cb.mark_offset);
        CHECK_EQ(initial.blocks[cb.block_index].task_checked, cb.checked);
        if (i > 0u) {
            CHECK(cb.mark_offset > initial.checkboxes[i - 1u].mark_offset);
        }
        expected_checked[i] = cb.checked;
        if (!found_upper && body[cb.mark_offset] == 'X') {
            found_upper = true;
            upper_idx = i;
        }
    }
    REQUIRE(found_upper);

    // Act & Assert: 64 sequential single-checkbox toggle + re-parse cycles with zero drift.
    std::mt19937 rng(1337u);
    ParsedDocument cur = initial;
    for (std::size_t step = 0u; step < 64u; ++step) {
        const std::size_t pick =
            (step < 2u) ? upper_idx : static_cast<std::size_t>(rng() % kTotalCheckboxes);
        const std::size_t target_offset = cur.checkboxes[pick].mark_offset;
        const std::string prev_body = body;

        REQUIRE(patch_task_checkbox(body, target_offset));
        expected_checked[pick] = !expected_checked[pick];

        CHECK_EQ(body.size(), initial_size);
        std::size_t diff_count = 0u;
        std::size_t diff_index = 0u;
        for (std::size_t pos = 0u; pos < body.size(); ++pos) {
            if (body[pos] != prev_body[pos]) {
                ++diff_count;
                diff_index = pos;
            }
        }
        CHECK_EQ(diff_count, 1u);
        CHECK_EQ(diff_index, target_offset);

        if (step == 0u) {
            CHECK_EQ(body[initial.checkboxes[upper_idx].mark_offset], ' ');
        } else if (step == 1u) {
            CHECK_EQ(body[initial.checkboxes[upper_idx].mark_offset], 'x');
        }

        ParsedDocument next = parse_markdown(body, NoteFormat::Markdown);
        REQUIRE(next.ok);
        REQUIRE(next.blocks.size() == initial.blocks.size());
        CHECK(next.headings == initial.headings);
        REQUIRE(next.checkboxes.size() == kTotalCheckboxes);

        for (std::size_t i = 0u; i < kTotalCheckboxes; ++i) {
            CHECK_EQ(next.checkboxes[i].block_index, initial.checkboxes[i].block_index);
            CHECK_EQ(next.checkboxes[i].mark_offset, initial.checkboxes[i].mark_offset);
            const bool want = static_cast<bool>(expected_checked[i]);
            CHECK_EQ(next.checkboxes[i].checked, want);
            REQUIRE(next.checkboxes[i].block_index < next.blocks.size());
            CHECK_EQ(next.blocks[next.checkboxes[i].block_index].task_checked, want);
        }

        cur = std::move(next);
    }
}

TEST(MarkdownParser, DeepMixedContainersAndAllocRealloc_ExactDepthAndNumberingUnwind) {
    // Sub-case A: 40-deep nested blockquotes (alloc_containers: 16 -> 24 -> 36 -> 54).
    std::string md_q;
    for (std::uint32_t d = 1u; d <= 40u; ++d) {
        md_q.append(static_cast<std::size_t>(d), '>');
        md_q.append(" Q");
        md_q.append(std::to_string(d));
        md_q.push_back('\n');
    }
    md_q.append("\nAFTER_Q\n");

    const ParsedDocument doc_q = parse_markdown(md_q, NoteFormat::Markdown);
    REQUIRE(doc_q.ok);
    REQUIRE(doc_q.blocks.size() == 41u);
    for (std::uint32_t d = 1u; d <= 40u; ++d) {
        const auto& blk = doc_q.blocks[d - 1u];
        CHECK_EQ(blk.kind, BlockKind::Paragraph);
        CHECK_EQ(blk.quote_depth, d);
        CHECK_EQ(blk.list_depth, 0u);
        CHECK_EQ(join_inlines(blk), std::string("Q") + std::to_string(d));
    }
    CHECK_EQ(doc_q.blocks[40].kind, BlockKind::Paragraph);
    CHECK_EQ(doc_q.blocks[40].quote_depth, 0u);
    CHECK_EQ(doc_q.blocks[40].list_depth, 0u);
    CHECK_EQ(join_inlines(doc_q.blocks[40]), std::string("AFTER_Q"));

    // Sub-case B: 26-deep alternating OL/UL-task climb & 25-step sibling unwind.
    std::vector<std::size_t> indents(27u, 0u);
    std::string md_l;
    for (std::uint32_t d = 0u; d < 26u; ++d) {
        if (d > 0u && d % 2u == 0u) {
            // CommonMark 5.2: an ordered list with start != 1 cannot interrupt a paragraph.
            md_l.push_back('\n');
        }
        md_l.append(indents[d], ' ');
        if (d % 2u == 0u) {
            md_l.append(std::to_string(10u + d));
            md_l.append(". D");
            md_l.append(std::to_string(d));
            md_l.push_back('\n');
            indents[d + 1u] = indents[d] + 4u;
        } else {
            const bool checked = (((d / 2u) % 2u) == 1u);
            md_l.append(checked ? "- [x] D" : "- [ ] D");
            md_l.append(std::to_string(d));
            md_l.push_back('\n');
            indents[d + 1u] = indents[d] + 2u;
        }
    }
    for (std::uint32_t step = 0u; step < 25u; ++step) {
        const std::uint32_t d = 24u - step;
        md_l.append(indents[d], ' ');
        if (d % 2u == 0u) {
            md_l.append("10. S");
            md_l.append(std::to_string(d));
            md_l.push_back('\n');
        } else {
            const bool checked = (((d / 2u) % 2u) == 0u);
            md_l.append(checked ? "- [x] S" : "- [ ] S");
            md_l.append(std::to_string(d));
            md_l.push_back('\n');
        }
    }
    md_l.append("\nAFTER_L\n\n> Q_FINAL\n");

    const ParsedDocument doc_l = parse_markdown(md_l, NoteFormat::Markdown);
    REQUIRE(doc_l.ok);
    REQUIRE(doc_l.blocks.size() == 53u);
    REQUIRE(doc_l.checkboxes.size() == 25u);

    for (std::uint32_t d = 0u; d < 26u; ++d) {
        const auto& blk = doc_l.blocks[d];
        const bool is_even = (d % 2u == 0u);
        CHECK_EQ(blk.kind, BlockKind::ListItem);
        CHECK_EQ(blk.list_depth, d);
        CHECK_EQ(blk.list_ordered, is_even);
        CHECK_EQ(blk.list_number, is_even ? (10u + d) : 0u);
        CHECK_EQ(blk.is_task, !is_even);
        if (!is_even) {
            CHECK_EQ(blk.task_checked, (((d / 2u) % 2u) == 1u));
        }
        CHECK_EQ(join_inlines(blk), std::string("D") + std::to_string(d));
    }

    for (std::uint32_t step = 0u; step < 25u; ++step) {
        const std::uint32_t d = 24u - step;
        const auto& blk = doc_l.blocks[26u + step];
        const bool is_even = (d % 2u == 0u);
        CHECK_EQ(blk.kind, BlockKind::ListItem);
        CHECK_EQ(blk.list_depth, d);
        CHECK_EQ(blk.list_ordered, is_even);
        CHECK_EQ(blk.list_number, is_even ? (11u + d) : 0u);
        CHECK_EQ(blk.is_task, !is_even);
        if (!is_even) {
            CHECK_EQ(blk.task_checked, (((d / 2u) % 2u) == 0u));
        }
        CHECK_EQ(join_inlines(blk), std::string("S") + std::to_string(d));
    }

    CHECK_EQ(doc_l.blocks[51].kind, BlockKind::Paragraph);
    CHECK_EQ(doc_l.blocks[51].quote_depth, 0u);
    CHECK_EQ(doc_l.blocks[51].list_depth, 0u);
    CHECK_EQ(join_inlines(doc_l.blocks[51]), std::string("AFTER_L"));

    CHECK_EQ(doc_l.blocks[52].kind, BlockKind::Paragraph);
    CHECK_EQ(doc_l.blocks[52].quote_depth, 1u);
    CHECK_EQ(doc_l.blocks[52].list_depth, 0u);
    CHECK_EQ(join_inlines(doc_l.blocks[52]), std::string("Q_FINAL"));

    for (std::size_t i = 0u; i < doc_l.checkboxes.size(); ++i) {
        if (i > 0u) {
            CHECK(doc_l.checkboxes[i].mark_offset > doc_l.checkboxes[i - 1u].mark_offset);
        }
        REQUIRE(patch_task_checkbox(md_l, doc_l.checkboxes[i].mark_offset));
    }

    const ParsedDocument reparsed_l = parse_markdown(md_l, NoteFormat::Markdown);
    REQUIRE(reparsed_l.ok);
    REQUIRE(reparsed_l.blocks.size() == 53u);
    REQUIRE(reparsed_l.checkboxes.size() == 25u);
    for (std::size_t i = 0u; i < 25u; ++i) {
        const auto& before_cb = doc_l.checkboxes[i];
        const auto& after_cb = reparsed_l.checkboxes[i];
        CHECK_EQ(after_cb.block_index, before_cb.block_index);
        CHECK_EQ(after_cb.mark_offset, before_cb.mark_offset);
        CHECK_EQ(after_cb.checked, !before_cb.checked);
        CHECK_EQ(reparsed_l.blocks[after_cb.block_index].task_checked, !before_cb.checked);
        CHECK_EQ(reparsed_l.blocks[after_cb.block_index].list_depth,
                 doc_l.blocks[before_cb.block_index].list_depth);
        CHECK_EQ(reparsed_l.blocks[after_cb.block_index].list_number,
                 doc_l.blocks[before_cb.block_index].list_number);
    }
    for (std::size_t blk_idx = 0u; blk_idx < 51u; ++blk_idx) {
        CHECK_EQ(reparsed_l.blocks[blk_idx].list_depth, doc_l.blocks[blk_idx].list_depth);
        CHECK_EQ(reparsed_l.blocks[blk_idx].list_number, doc_l.blocks[blk_idx].list_number);
    }
}

TEST(MarkdownParser, PathologicalInlineSpansAndCodespanBoundary_ExactStyleUnwindAndTiming) {
    // Part A: 256-cycle inline churn with embedded NUL in <href>.
    std::string md_a;
    md_a.reserve(16384u);
    for (std::size_t i = 0u; i < 256u; ++i) {
        md_a.append("**B** *I* ~~S~~ `C` [L](<https://ex.test/p");
        md_a.push_back('\0');
        md_a.append(std::to_string(i));
        md_a.append(">) ");
    }
    md_a.append("TAIL_PLAIN");

    const ParsedDocument doc_a = parse_markdown(md_a, NoteFormat::Markdown);
    REQUIRE(doc_a.ok);
    REQUIRE(doc_a.blocks.size() == 1u);
    REQUIRE(!doc_a.blocks[0].inlines.empty());

    std::size_t bold_count = 0u;
    std::size_t italic_count = 0u;
    std::size_t strike_count = 0u;
    std::size_t code_count = 0u;
    std::size_t link_count = 0u;
    for (const auto& span : doc_a.blocks[0].inlines) {
        CHECK(span.text.find('\0') == std::string::npos);
        CHECK(span.href.find('\0') == std::string::npos);
        if (span.style == InlineStyle::Bold && span.text == "B") {
            ++bold_count;
        } else if (span.style == InlineStyle::Italic && span.text == "I") {
            ++italic_count;
        } else if (span.style == InlineStyle::Strikethrough && span.text == "S") {
            ++strike_count;
        } else if (span.style == InlineStyle::Code && span.text == "C") {
            ++code_count;
        } else if (span.style == InlineStyle::Link && span.text == "L") {
            const std::string expected_link_href =
                std::string("https://ex.test/p\xEF\xBF\xBD") + std::to_string(link_count);
            CHECK_EQ(span.href, expected_link_href);
            ++link_count;
        }
    }
    CHECK_EQ(bold_count, 256u);
    CHECK_EQ(italic_count, 256u);
    CHECK_EQ(strike_count, 256u);
    CHECK_EQ(code_count, 256u);
    CHECK_EQ(link_count, 256u);

    const auto& tail_a = doc_a.blocks[0].inlines.back();
    CHECK_EQ(tail_a.style, InlineStyle::None);
    CHECK(tail_a.href.empty());
    CHECK(std::string_view(tail_a.text).ends_with("TAIL_PLAIN"));

    // Part B: 16-deep nested **, *, ~~ coalescing & symmetric unwind.
    std::string md_b;
    for (std::size_t i = 0u; i < 16u; ++i) {
        md_b.append("**a");
        md_b.append(std::to_string(i));
        md_b.push_back(' ');
    }
    for (std::size_t i = 0u; i < 16u; ++i) {
        md_b.append("*b");
        md_b.append(std::to_string(i));
        md_b.push_back(' ');
    }
    for (std::size_t i = 0u; i < 16u; ++i) {
        md_b.append("~~c");
        md_b.append(std::to_string(i));
        md_b.push_back(' ');
    }
    md_b.append("CORE ");
    for (std::size_t step = 0u; step < 16u; ++step) {
        md_b.push_back('c');
        md_b.append(std::to_string(15u - step));
        md_b.append("~~ ");
    }
    for (std::size_t step = 0u; step < 16u; ++step) {
        md_b.push_back('b');
        md_b.append(std::to_string(15u - step));
        md_b.append("* ");
    }
    for (std::size_t step = 0u; step < 16u; ++step) {
        md_b.push_back('a');
        md_b.append(std::to_string(15u - step));
        md_b.append("** ");
    }
    md_b.append("TAIL_UNWOUND");

    const ParsedDocument doc_b = parse_markdown(md_b, NoteFormat::Markdown);
    REQUIRE(doc_b.ok);
    REQUIRE(doc_b.blocks.size() == 1u);
    const auto& inlines_b = doc_b.blocks[0].inlines;
    REQUIRE(inlines_b.size() == 6u);

    const InlineStyle style_bi = InlineStyle::Bold | InlineStyle::Italic;
    const InlineStyle style_bis = style_bi | InlineStyle::Strikethrough;
    CHECK_EQ(inlines_b[0].style, InlineStyle::Bold);
    CHECK_EQ(inlines_b[1].style, style_bi);
    CHECK_EQ(inlines_b[2].style, style_bis);
    CHECK(inlines_b[2].text.find("CORE") != std::string::npos);
    CHECK_EQ(inlines_b[3].style, style_bi);
    CHECK_EQ(inlines_b[4].style, InlineStyle::Bold);
    CHECK_EQ(inlines_b[5].style, InlineStyle::None);
    CHECK(std::string_view(inlines_b[5].text).ends_with("TAIL_UNWOUND"));
    for (const auto& span : inlines_b) {
        CHECK(span.href.empty());
    }

    // Part C: CODESPAN_MARK_MAXLEN (32) boundary -- backtick runs 1..34.
    std::string md_c;
    for (std::size_t k = 1u; k <= 34u; ++k) {
        md_c.append(k, '`');
        md_c.append(" cb");
        md_c.append(std::to_string(k));
        md_c.append(" - [ ] fake ");
        md_c.append(k, '`');
        md_c.push_back('\n');
    }
    md_c.append("\n- [ ] AFTER_BACKTICKS\n");

    const ParsedDocument doc_c = parse_markdown(md_c, NoteFormat::Markdown);
    REQUIRE(doc_c.ok);
    REQUIRE(doc_c.checkboxes.size() == 1u);
    REQUIRE(doc_c.checkboxes[0].block_index < doc_c.blocks.size());
    CHECK(!doc_c.checkboxes[0].checked);
    CHECK_EQ(join_inlines(doc_c.blocks[doc_c.checkboxes[0].block_index]),
             std::string("AFTER_BACKTICKS"));

    REQUIRE(patch_task_checkbox(md_c, doc_c.checkboxes[0].mark_offset));
    const ParsedDocument reparsed_c = parse_markdown(md_c, NoteFormat::Markdown);
    REQUIRE(reparsed_c.ok);
    REQUIRE(reparsed_c.checkboxes.size() == 1u);
    CHECK(reparsed_c.checkboxes[0].checked);
    CHECK_EQ(reparsed_c.checkboxes[0].mark_offset, doc_c.checkboxes[0].mark_offset);
    CHECK_EQ(join_inlines(reparsed_c.blocks[reparsed_c.checkboxes[0].block_index]),
             std::string("AFTER_BACKTICKS"));

    // Part D: 64-NUL link destination forcing extract_attribute reallocation.
    const std::string md_d = "[nulls](<https://ex.test/" + std::string(64u, '\0') + "end>)";
    const ParsedDocument doc_d = parse_markdown(md_d, NoteFormat::Markdown);
    REQUIRE(doc_d.ok);
    REQUIRE(doc_d.blocks.size() == 1u);
    REQUIRE(doc_d.blocks[0].inlines.size() == 1u);

    std::string expected_href = "https://ex.test/";
    expected_href.reserve(211u);
    for (std::size_t i = 0u; i < 64u; ++i) {
        expected_href.append("\xEF\xBF\xBD");
    }
    expected_href.append("end");

    const auto& link_d = doc_d.blocks[0].inlines[0];
    CHECK_EQ(link_d.style, InlineStyle::Link);
    CHECK_EQ(link_d.text, std::string("nulls"));
    CHECK_EQ(link_d.href.size(), 211u);
    CHECK_EQ(link_d.href, expected_href);
    CHECK(link_d.href.find('\0') == std::string::npos);
}

TEST(MarkdownParser, SeededCorpusDeterminismAndReentrancy_BitIdenticalAcrossRuns) {
    struct CorpusEntry {
        std::string body;
        NoteFormat format = NoteFormat::Markdown;
        bool expect_ok = true;
    };

    std::vector<CorpusEntry> corpus;
    corpus.reserve(72u);

    // Entry 0: 10-item 9-digit ordered list rollover under Markdown.
    {
        std::string ol_doc = "999999999. item0\n";
        for (std::uint32_t k = 1u; k < 10u; ++k) {
            ol_doc.append("1. item");
            ol_doc.append(std::to_string(k));
            ol_doc.push_back('\n');
        }
        corpus.push_back(CorpusEntry{std::move(ol_doc), NoteFormat::Markdown, true});
    }

    // Entries 1..63: 63 deterministic valid UTF-8 documents mixing Markdown & PlainText.
    std::mt19937 gen(20261223u);
    for (std::size_t entry_idx = 1u; entry_idx <= 63u; ++entry_idx) {
        const NoteFormat fmt =
            (entry_idx % 4u == 0u) ? NoteFormat::PlainText : NoteFormat::Markdown;
        const std::uint32_t eol_mode = static_cast<std::uint32_t>(gen() % 3u);
        auto next_eol = [&]() -> std::string_view {
            if (eol_mode == 0u) {
                return "\r\n";
            }
            if (eol_mode == 1u) {
                return "\n";
            }
            return (gen() % 2u == 0u) ? "\r\n" : "\n";
        };

        std::string doc_body;
        const std::uint32_t frag_count = 3u + static_cast<std::uint32_t>(gen() % 10u);
        for (std::uint32_t f = 0u; f < frag_count; ++f) {
            const std::uint32_t kind = static_cast<std::uint32_t>(gen() % 8u);
            if (kind == 0u) {
                const std::uint32_t level = 1u + static_cast<std::uint32_t>(gen() % 6u);
                doc_body.append(static_cast<std::size_t>(level), '#');
                doc_body.append(" Heading **");
                doc_body.append(std::to_string(f));
                doc_body.append("** `c` \xC3\xA9 \xE4\xB8\xAD \xF0\x9F\x93\x8C");
                doc_body.append(next_eol());
                doc_body.append(next_eol());
            } else if (kind == 1u) {
                doc_body.append("Text **b** *i* ~~s~~ `k` ");
                if (gen() % 2u == 0u) {
                    doc_body.push_back('\0');
                }
                doc_body.append("end");
                doc_body.append(next_eol());
                doc_body.append(next_eol());
            } else if (kind == 2u) {
                doc_body.append("[lnk](<https://ex.test/x");
                if (gen() % 2u == 0u) {
                    doc_body.push_back('\0');
                }
                doc_body.append(std::to_string(f));
                doc_body.append(">) ![alt](img.png)");
                doc_body.append(next_eol());
                doc_body.append(next_eol());
            } else if (kind == 3u) {
                const std::size_t depth = 1u + static_cast<std::size_t>(gen() % 4u);
                doc_body.append(depth, '>');
                doc_body.append(" quoted ");
                doc_body.append(std::to_string(f));
                doc_body.append(next_eol());
                doc_body.append(next_eol());
            } else if (kind == 4u) {
                constexpr const char* kTaskPrefixes[4] = {"- [ ] ", "- [x] ", "* [X] ", "1. [ ] "};
                doc_body.append(kTaskPrefixes[gen() % 4u]);
                doc_body.append("task ");
                doc_body.append(std::to_string(f));
                doc_body.append(next_eol());
            } else if (kind == 5u) {
                constexpr const char* kListPrefixes[3] = {"- ", "* ", "3. "};
                doc_body.append(kListPrefixes[gen() % 3u]);
                doc_body.append("plain item ");
                doc_body.append(std::to_string(f));
                doc_body.append(next_eol());
            } else if (kind == 6u) {
                doc_body.append(next_eol());
                doc_body.append("```txt");
                doc_body.append(next_eol());
                doc_body.append("# H");
                doc_body.append(next_eol());
                doc_body.append("- [ ] decoy");
                doc_body.append(next_eol());
                doc_body.append("```");
                doc_body.append(next_eol());
                doc_body.append(next_eol());
            } else {
                doc_body.append(next_eol());
                doc_body.append("---");
                doc_body.append(next_eol());
                doc_body.append(next_eol());
            }
        }
        corpus.push_back(CorpusEntry{std::move(doc_body), fmt, true});
    }

    // Entries 64..71: 8 invalid UTF-8 buffers alternating Markdown and PlainText.
    const std::string invalid_samples[8] = {
        std::string("trunc2 \xC3"),
        std::string("trunc3 \xE4\xB8"),
        std::string("trunc4 \xF0\x9F\x93"),
        std::string("# Surr\n\xED\xA0\x80"),
        std::string("# Surr\n\xED\xBF\xBF"),
        std::string("overlong \xC0\x80"),
        std::string("above \xF4\x90\x80\x80"),
        std::string("cont \x80x"),
    };
    for (std::size_t inv = 0u; inv < 8u; ++inv) {
        const NoteFormat fmt = (inv % 2u == 0u) ? NoteFormat::Markdown : NoteFormat::PlainText;
        corpus.push_back(CorpusEntry{invalid_samples[inv], fmt, false});
    }

    REQUIRE(corpus.size() == 72u);

    // Pass 1: forward order 0..71.
    std::vector<ParsedDocument> pass1(corpus.size());
    for (std::size_t i = 0u; i < corpus.size(); ++i) {
        pass1[i] = parse_markdown(corpus[i].body, corpus[i].format);
    }

    // Pass 2: deterministic shuffled permutation.
    std::vector<std::size_t> order(corpus.size(), 0u);
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::mt19937 perm_rng(9991u);
    std::shuffle(order.begin(), order.end(), perm_rng);

    std::vector<ParsedDocument> pass2(corpus.size());
    for (std::size_t idx : order) {
        pass2[idx] = parse_markdown(corpus[idx].body, corpus[idx].format);
    }

    // Assert bit-identical outputs and full cross-index integrity.
    for (std::size_t i = 0u; i < corpus.size(); ++i) {
        CHECK_EQ(pass1[i].ok, corpus[i].expect_ok);
        CHECK_EQ(pass2[i].ok, pass1[i].ok);
        CHECK(pass1[i].blocks == pass2[i].blocks);
        CHECK(pass1[i].headings == pass2[i].headings);
        CHECK(pass1[i].checkboxes == pass2[i].checkboxes);

        if (!corpus[i].expect_ok || corpus[i].format == NoteFormat::PlainText) {
            CHECK(pass1[i].blocks.empty());
            CHECK(pass1[i].headings.empty());
            CHECK(pass1[i].checkboxes.empty());
        } else {
            for (const auto& h : pass1[i].headings) {
                REQUIRE(h.block_index < pass1[i].blocks.size());
                CHECK_EQ(pass1[i].blocks[h.block_index].kind, BlockKind::Heading);
                CHECK_EQ(pass1[i].blocks[h.block_index].heading_level, h.level);
            }
            for (std::size_t c = 0u; c < pass1[i].checkboxes.size(); ++c) {
                const auto& cb = pass1[i].checkboxes[c];
                REQUIRE(cb.block_index < pass1[i].blocks.size());
                const auto& blk = pass1[i].blocks[cb.block_index];
                CHECK_EQ(blk.kind, BlockKind::ListItem);
                CHECK(blk.is_task);
                CHECK_EQ(blk.task_mark_offset, cb.mark_offset);
                CHECK_EQ(blk.task_checked, cb.checked);
                REQUIRE(cb.mark_offset > 0u && cb.mark_offset + 1u < corpus[i].body.size());
                CHECK_EQ(corpus[i].body[cb.mark_offset - 1u], '[');
                CHECK_EQ(corpus[i].body[cb.mark_offset + 1u], ']');
                if (c > 0u) {
                    CHECK(cb.mark_offset > pass1[i].checkboxes[c - 1u].mark_offset);
                }
            }
        }
    }

    // Entry 0: explicit 9-digit ordered list rollover verification.
    REQUIRE(pass1[0].ok);
    REQUIRE(pass1[0].blocks.size() == 10u);
    for (std::uint32_t k = 0u; k < 10u; ++k) {
        CHECK_EQ(pass1[0].blocks[k].kind, BlockKind::ListItem);
        CHECK(pass1[0].blocks[k].list_ordered);
        CHECK_EQ(pass1[0].blocks[k].list_number, 999999999u + k);
    }
}
