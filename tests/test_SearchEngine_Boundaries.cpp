#include "TestFramework.hpp"
#include "core/SearchEngine.hpp"

#include <chrono>
#include <cstddef>
#include <limits>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace pin_notes::core;

namespace {

struct QueryCase {
    std::string_view query;
    std::vector<NoteId> expected;
};

NoteRecord make_note(NoteId id, NoteKind kind, std::string title, std::string body) {
    NoteRecord n;
    n.id = id;
    n.kind = kind;
    n.title = std::move(title);
    n.body = std::move(body);
    return n;
}

std::string format_ids(const std::vector<NoteId>& ids) {
    std::string out = "[";
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i != 0) {
            out += ", ";
        }
        out += std::to_string(ids[i]);
    }
    out += "]";
    return out;
}

void check_id_order(pin_notes::test::TestContext& ctx,
                    const std::vector<NoteId>& actual,
                    const std::vector<NoteId>& expected,
                    std::string_view label = {},
                    std::source_location loc = std::source_location::current()) {
    if (actual != expected) {
        std::string msg = "ID order mismatch";
        if (!label.empty()) {
            msg += " [";
            msg += label;
            msg += "]";
        }
        msg += " (actual: " + format_ids(actual) + ", expected: " + format_ids(expected) + ")";
        pin_notes::test::record_failure(ctx, loc.file_name(), static_cast<int>(loc.line()),
                                        std::move(msg));
    }
}

void check_elapsed_under(pin_notes::test::TestContext& ctx,
                         std::chrono::milliseconds::rep elapsed_ms,
                         std::chrono::milliseconds::rep limit_ms,
                         std::source_location loc = std::source_location::current()) {
    if (elapsed_ms >= limit_ms) {
        pin_notes::test::record_failure(
            ctx, loc.file_name(), static_cast<int>(loc.line()),
            "elapsed_ms=" + std::to_string(elapsed_ms) + " >= " + std::to_string(limit_ms));
    }
}

}  // namespace

TEST(SearchEngineBoundaries, SingleByteAndExactLengthBufferBounds_MatchesOnlyTrueBounds) {
    // Arrange
    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Temporary, "", ""),        // n == 0 in both fields
        make_note(2, NoteKind::Opened, "A", ""),          // m == n == 1 exact title hit
        make_note(3, NoteKind::Temporary, "", "z"),       // m == n == 1 exact body hit
        make_note(4, NoteKind::Opened, "0123a", ""),      // m == 1 hit strictly at n - 1
        make_note(5, NoteKind::Temporary, "", "Zxy"),     // m == 1 hit strictly at index 0
        make_note(6, NoteKind::Opened, "@[", "@["),       // 'A' - 1 (0x40), 'Z' + 1 (0x5B)
        make_note(7, NoteKind::Temporary, "`{", "`{"),    // 'a' - 1 (0x60), 'z' + 1 (0x7B)
        make_note(8, NoteKind::Opened, "AbC", ""),        // m == n == 3 exact match
        make_note(9, NoteKind::Temporary, "Ab", "aB"),    // m == n + 1 miss for "abc"
    };

    const std::vector<QueryCase> cases = {
        {std::string_view{}, {1, 2, 3, 4, 5, 6, 7, 8, 9}},
        {"a", {2, 4, 8, 9}},
        {"A", {2, 4, 8, 9}},
        {"z", {3, 5}},
        {"Z", {3, 5}},
        {"abc", {8}},
        {"abcd", {}},
        {"@", {6}},
        {"`", {7}},
        {"[", {6}},
        {"{", {7}},
    };

    // Act & Assert
    for (const auto& tc : cases) {
        check_id_order(_ctx, search_notes(notes, tc.query), tc.expected);
    }

    const std::span<const NoteRecord> empty_notes{};
    check_id_order(_ctx, search_notes(empty_notes, std::string_view{}), {});
    check_id_order(_ctx, search_notes(empty_notes, "a"), {});
}

TEST(SearchEngineBoundaries, TruncatedAndLookalikeUtf8Whitespace_TreatedAsLiteralTokens) {
    // Part A: Truncated non-null-terminated UTF-8 whitespace slices
    // (live continuation bytes remain immediately past size()).
    {
        // Arrange
        const std::vector<NoteRecord> truncated_notes = {
            make_note(1, NoteKind::Temporary, "a.md", "hello"),
            make_note(2, NoteKind::Opened, "b.md", "world"),
        };
        const std::vector<QueryCase> truncated_cases = {
            {std::string_view("\xC2\xA0", 1), {}},
            {std::string_view("\xE3\x80\x80", 1), {}},
            {std::string_view("\xE3\x80\x80", 2), {}},
            {std::string_view("\xC2\xA0\xE3\x80\x80", 4), {}},
        };

        // Act & Assert
        for (const auto& tc : truncated_cases) {
            check_id_order(_ctx, search_notes(truncated_notes, tc.query), tc.expected);
        }
    }

    // Part B: Stray lead bytes immediately before real UTF-8 whitespace.
    {
        // Arrange
        const std::vector<NoteRecord> stray_lead_notes = {
            make_note(1, NoteKind::Temporary, "a.md", "hello"),
            make_note(2, NoteKind::Opened, "b.md", "\xC2\xA1 hello"),
            make_note(3, NoteKind::Temporary, "c.md", "\xE3\x80\x81 hello"),
        };

        // Act & Assert
        check_id_order(_ctx, search_notes(stray_lead_notes, "\xC2\xC2\xA0hello"), {2});
        check_id_order(_ctx, search_notes(stray_lead_notes, "\xE3\x80\xE3\x80\x80hello"), {3});
    }

    // Part C: Lookalike Unicode, ASCII-control neighbors, BOM in title, and standalone NUL.
    // Every body preserves the valid RFC 3629 BOM-free UTF-8 invariant.
    {
        // Arrange
        const std::vector<NoteRecord> lookalike_notes = {
            make_note(1, NoteKind::Temporary, "plain.md", "hello world"),
            make_note(2, NoteKind::Opened, "u00a1.md", "mark \xC2\xA1 end"),
            make_note(3, NoteKind::Opened, "u3001.md", "mark \xE3\x80\x81 end"),
            make_note(4, NoteKind::Temporary, "u3042.md", "mark \xE3\x81\x82 end"),
            // Split literal so \x83 does not greedily consume 'b'.
            make_note(5, NoteKind::Opened, "u2003.md", "a\xE2\x80\x83" "b"),
            make_note(6, NoteKind::Temporary, "bom\xEF\xBB\xBF.md", "clean"),
            make_note(7, NoteKind::Opened, "ctrl.md", "\b\x0E\x1F"),
            make_note(8, NoteKind::Temporary, std::string("\0", 1), "nul title"),
            make_note(9, NoteKind::Opened, "nulbody.md", std::string("x\0y", 3)),
        };

        const std::vector<QueryCase> lookalike_cases = {
            {"\xC2\xA1", {2}},
            {"\xE3\x80\x81", {3}},
            {"\xE3\x81\x82", {4}},
            {"\xE2\x80\x83", {5}},
            {"\xEF\xBB\xBF", {6}},
            {"\b", {7}},
            {"\x0E", {7}},
            {"\x1F", {7}},
            {std::string_view("\0", 1), {8, 9}},
            {std::string_view("\0\0", 2), {}},
        };

        // Act & Assert
        for (const auto& tc : lookalike_cases) {
            check_id_order(_ctx, search_notes(lookalike_notes, tc.query), tc.expected);
        }
    }
}

TEST(SearchEngineBoundaries, MultiHopKmpFallbackAndNearMissTail_MatchesExactlyAtEnd) {
    // Arrange
    // Body-only id=6 is intentionally placed before title-match id=3 so ranking must reorder.
    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Temporary, "AbAbAc", ""),
        make_note(2, NoteKind::Opened, "AbAbA", ""),
        make_note(6, NoteKind::Opened, "miss.md", "AaBaAbAaAaBaAbAaAc"),
        make_note(3, NoteKind::Temporary, "aabaabaaaAbaabaaac", ""),
        make_note(4, NoteKind::Opened, "aabaabaaaAbaabaaa", ""),
        make_note(5, NoteKind::Temporary, "aabaabaaaAbaabaaab", ""),
    };

    // Act & Assert
    check_id_order(_ctx, search_notes(notes, "aBaC"), {1});
    check_id_order(_ctx, search_notes(notes, "aBaX"), {});
    check_id_order(_ctx, search_notes(notes, "AaBaAbAaAc"), {3, 6});
}

TEST(SearchEngineBoundaries, OverlappingTokensExtremeNoteIdsAndLiteralMetacharacters) {
    // Sub-case A: Overlapping tokens ("ab a") and extreme NoteIds (0, UINT64_MAX).
    // Rank 1 id=6 intentionally precedes Rank 0 id=5.
    {
        // Arrange
        const NoteId max_id = std::numeric_limits<NoteId>::max();
        const std::vector<NoteRecord> notes_a = {
            make_note(6, NoteKind::Opened, "a", "ab"),
            make_note(kInvalidNoteId, NoteKind::Opened, "alpha", "beta"),
            make_note(max_id, NoteKind::Temporary, "alpha beta", ""),
            make_note(5, NoteKind::Temporary, "ab", ""),
        };

        // Act & Assert
        check_id_order(_ctx, search_notes(notes_a, "ab a"), {5, 6});
        check_id_order(_ctx, search_notes(notes_a, "alpha beta"), {max_id, kInvalidNoteId});
        check_id_order(_ctx, search_notes(notes_a, ""), {6, kInvalidNoteId, max_id, 5});
    }

    // Sub-case B: Adversarial literal metacharacters.
    {
        // Arrange
        const std::vector<NoteRecord> notes_b = {
            make_note(10, NoteKind::Temporary, "plain.md", "normal text 100%"),
            make_note(11, NoteKind::Opened, "meta.md",
                      ".* [a-z]+ %s%n <script>{{x}}</script> \"'\\"),
        };

        const std::vector<QueryCase> meta_cases = {
            {".*", {11}},
            {"[a-z]+", {11}},
            {"%s%n", {11}},
            {"<SCRIPT>{{X}}</script>", {11}},
            {"\"'\\", {11}},
            {"100%", {10}},
        };

        // Act & Assert
        for (const auto& tc : meta_cases) {
            check_id_order(_ctx, search_notes(notes_b, tc.query), tc.expected);
        }
    }
}

TEST(SearchEngineBoundaries, NonNullTerminatedMatchingQuerySlices_RespectExplicitSize) {
    // Arrange
    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Temporary, "alpha", ""),
        make_note(2, NoteKind::Opened, "alphaBETA", ""),
        make_note(3, NoteKind::Opened, "BETA", ""),
    };

    // Slices stop at 5 bytes while live suffix bytes remain immediately after size().
    const std::string_view slice_ascii("alphaBETA", 5);
    const std::string_view slice_before_nbsp("alpha\xC2\xA0" "BETA", 5);

    // Act & Assert
    check_id_order(_ctx, search_notes(notes, slice_ascii), {1, 2});
    check_id_order(_ctx, search_notes(notes, slice_before_nbsp), {1, 2});
}

TEST(SearchEngineBoundaries, MultibyteUtf8RepeatingPrefixKmpFallback_MatchesExactEndOnly) {
    // Arrange
    // 2-byte UTF-8 repeating prefix: ééè (C3 A9, C3 A9, C3 A8)
    // 4-byte UTF-8 repeating prefix: 📌📌📍 (F0 9F 93 8C, F0 9F 93 8C, F0 9F 93 8D)
    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Opened, "body_2b.md", "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA8"),
        make_note(2, NoteKind::Temporary, "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA8", ""),
        make_note(3, NoteKind::Opened, "miss_2b_rep.md", "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9"),
        make_note(4, NoteKind::Temporary, "miss_2b_last.md", "\xC3\xA9\xC3\xA9\xC3\xAA"),
        make_note(5, NoteKind::Opened, "body_4b.md",
                  "\xF0\x9F\x93\x8C\xF0\x9F\x93\x8C\xF0\x9F\x93\x8C\xF0\x9F\x93\x8D"),
        make_note(6, NoteKind::Temporary,
                  "\xF0\x9F\x93\x8C\xF0\x9F\x93\x8C\xF0\x9F\x93\x8C\xF0\x9F\x93\x8D", ""),
        make_note(7, NoteKind::Opened, "miss_4b_rep.md",
                  "\xF0\x9F\x93\x8C\xF0\x9F\x93\x8C\xF0\x9F\x93\x8C\xF0\x9F\x93\x8C"),
        make_note(8, NoteKind::Temporary, "miss_4b_last.md",
                  "\xF0\x9F\x93\x8C\xF0\x9F\x93\x8C\xF0\x9F\x93\x8E"),
    };

    // Act & Assert
    check_id_order(_ctx, search_notes(notes, "\xC3\xA9\xC3\xA9\xC3\xA8"), {2, 1});
    check_id_order(
        _ctx,
        search_notes(notes, "\xF0\x9F\x93\x8C\xF0\x9F\x93\x8C\xF0\x9F\x93\x8D"),
        {6, 5});
}

TEST(SearchEngineBoundaries, CrlfBodyBoundaryAndMultilineCrlfQuery_PreservesLineBreakSemantics) {
    // Arrange
    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Opened, "doc.md", "foo\r\nbar"),
        make_note(2, NoteKind::Temporary, "bar.md", "foo"),
    };

    // Act & Assert
    check_id_order(_ctx, search_notes(notes, "foo bar"), {2, 1});
    check_id_order(_ctx, search_notes(notes, "foobar"), {});
    check_id_order(_ctx, search_notes(notes, "foo\r\nbar"), {2, 1});
}

TEST(SearchEngineBoundaries, NonNullTerminatedQuerySlicesAndSingleElementSubspans_RespectExactBounds) {
    // Part A: Non-null-terminated std::string_view query slices with live bytes past size().
    {
        // Arrange
        const std::vector<NoteRecord> notes = {
            make_note(1, NoteKind::Temporary, "alpha", "plain"),
            make_note(2, NoteKind::Opened, "beta", "alpha\xE3\x80\x80"),
            make_note(3, NoteKind::Temporary, "gamma", "alpha\xC2\xA0"),
            make_note(4, NoteKind::Opened, "alpha beta.md", ""),
            make_note(5, NoteKind::Temporary, "plan.md", "alpha beta"),
        };

        const std::string b0 = "todo";
        const std::string b1 = " \xC2\xA0" "todo";
        const std::string b2 = "ALPHA beta";
        const std::string b3 = "alpha beta EXCLUDE";
        const std::string b4 = "alpha\xC2\xA0" "beta";
        const std::string b5 = "ALPHA\xE3\x80\x80";
        const std::string b6 = "ALPHA\xE3\x80\x80";
        const std::string b7 = "ALPHA\xC2\xA0";
        const std::string b8 = "planx";

        const std::vector<QueryCase> cases = {
            {std::string_view(b0.data(), 0), {1, 2, 3, 4, 5}},
            {std::string_view(b1.data(), 3), {1, 2, 3, 4, 5}},
            {std::string_view(b2.data(), 6), {1, 4, 2, 3, 5}},
            {std::string_view(b3.data(), 10), {4, 2, 5}},
            {std::string_view(b4.data(), 7), {1, 4, 2, 3, 5}},
            {std::string_view(b5.data(), 5), {1, 4, 2, 3, 5}},
            {std::string_view(b6.data(), 7), {2}},
            {std::string_view(b7.data(), 6), {3}},
            {std::string_view(b8.data(), 4), {5}},
        };

        // Act & Assert
        for (const auto& tc : cases) {
            check_id_order(_ctx, search_notes(notes, tc.query), tc.expected);
        }
    }

    // Part B: Non-null empty and single-element (size() == 1) std::span<const NoteRecord> slices.
    {
        // Arrange
        const std::vector<NoteRecord> backing = {
            make_note(10, NoteKind::Temporary, "alpha", "pre"),
            make_note(20, NoteKind::Opened, "alpha", "beta"),
            make_note(30, NoteKind::Temporary, "gamma", "alpha"),
        };
        const std::span<const NoteRecord> full(backing);
        const std::span<const NoteRecord> empty_slice = full.subspan(1, 0);
        const std::span<const NoteRecord> first = full.subspan(0, 1);
        const std::span<const NoteRecord> middle = full.subspan(1, 1);
        const std::span<const NoteRecord> last = full.subspan(2, 1);

        // Act & Assert
        check_id_order(_ctx, search_notes(empty_slice, ""), {});
        check_id_order(_ctx, search_notes(empty_slice, "alpha"), {});

        check_id_order(_ctx, search_notes(first, ""), {10});
        check_id_order(_ctx, search_notes(first, "pre"), {10});
        check_id_order(_ctx, search_notes(first, "beta"), {});

        check_id_order(_ctx, search_notes(middle, ""), {20});
        check_id_order(_ctx, search_notes(middle, " \xC2\xA0"), {20});
        check_id_order(_ctx, search_notes(middle, "alpha"), {20});
        check_id_order(_ctx, search_notes(middle, "beta"), {20});
        check_id_order(_ctx, search_notes(middle, "gamma"), {});

        check_id_order(_ctx, search_notes(last, ""), {30});
        check_id_order(_ctx, search_notes(last, "alpha"), {30});
        check_id_order(_ctx, search_notes(last, "gamma"), {30});
        check_id_order(_ctx, search_notes(last, "beta"), {});
    }
}

TEST(SearchEngineBoundaries, WhitespaceWrappedNulAndPrefixNulTokens_NeverTruncateOrMisrank) {
    // Arrange
    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Temporary, "alpha", "plain"),
        make_note(2, NoteKind::Opened, "alpha", std::string("alpha\0", 6)),
        make_note(3, NoteKind::Temporary, std::string("alpha\0", 6), "beta"),
        make_note(7, NoteKind::Opened, "gamma", std::string("\0alpha", 6)),
        make_note(4, NoteKind::Temporary, std::string("\0alpha", 6), "gamma"),
        make_note(5, NoteKind::Opened, "plain", std::string("x\0y", 3)),
        make_note(6, NoteKind::Temporary, "plain", "no nul here"),
    };

    const std::string q1 =
        std::string(" \t\r\n\f\v\xC2\xA0\xE3\x80\x80") + std::string(1, '\0') + " \xC2\xA0";
    const std::string q2 = std::string("alpha ") + std::string("alpha\0", 6);
    const std::string q3 = std::string("\0ALPHA ", 7) + std::string("\0alpha", 6) + " gamma";
    const std::string q4 = std::string("ALPHA\0", 6) + " " + std::string("alpha\0", 6);

    // Act & Assert
    check_id_order(_ctx, search_notes(notes, q1), {3, 4, 2, 7, 5});
    check_id_order(_ctx, search_notes(notes, q2), {3, 2});
    check_id_order(_ctx, search_notes(notes, q3), {7, 4});
    check_id_order(_ctx, search_notes(notes, q4), {3, 2});
}

TEST(SearchEngineBoundaries, RawHighBitQueryBytesMaxUtf8AndStrayLeadCombo_NeverFoldOrBlankOut) {
    // Part A: Raw high-bit query bytes and max Unicode scalar U+10FFFF.
    {
        // Arrange
        const std::vector<NoteRecord> notes_a = {
            make_note(1, NoteKind::Temporary, "A", "a"),
            make_note(2, NoteKind::Opened, "\xC3\x81", "upper a-acute"),
            make_note(3, NoteKind::Temporary, "\xC3\xA1", "lower a-acute"),
            make_note(4, NoteKind::Opened, "max.md", "\xF4\x8F\xBF\xBF"),
        };
        const std::vector<QueryCase> cases_a = {
            {"\xC1", {}},
            {"\xE1", {}},
            {"\x80", {}},
            {"\xFF", {}},
            {"\xC3\x81", {2}},
            {"\xC3\xA1", {3}},
            {"\xF4\x8F\xBF\xBF", {4}},
        };

        // Act & Assert
        for (const auto& tc : cases_a) {
            check_id_order(_ctx, search_notes(notes_a, tc.query), tc.expected);
        }
    }

    // Part B: Stray lead bytes mixed with real UTF-8 whitespace never collapse to blank.
    {
        // Arrange
        const std::vector<NoteRecord> notes_b = {
            make_note(1, NoteKind::Temporary, "a", "\xC2\xA0"),
            make_note(2, NoteKind::Opened, "b", "\xE3\x80\x80"),
        };

        // Act & Assert
        check_id_order(_ctx, search_notes(notes_b, "\xC2 \xE3\x80\xE3\x80\x80"), {});
    }
}

TEST(SearchEngineBoundaries, OversizedQueryTokenAtExactFieldLengths_HandlesGuardAndTailMatchesFast) {
    // Arrange
    const std::vector<NoteRecord> notes = {
        make_note(4, NoteKind::Opened, "", std::string(4096, 'A') + 'b'),
        make_note(2, NoteKind::Temporary, std::string(4095, 'A'), std::string(4095, 'A') + 'b'),
        make_note(3, NoteKind::Opened, std::string(4094, 'A') + 'b', std::string(4095, 'A') + 'c'),
        make_note(1, NoteKind::Temporary, std::string(4095, 'A') + 'b', ""),
        make_note(5, NoteKind::Opened, "", std::string(4095, 'a')),
    };

    const std::string q1 = std::string(4095, 'a') + 'B';
    const std::string q2(8192, 'a');
    const std::string q3(4095, 'A');

    // Act
    const auto start = std::chrono::steady_clock::now();
    const std::vector<NoteId> r1 = search_notes(notes, q1);
    const std::vector<NoteId> r2 = search_notes(notes, q2);
    const std::vector<NoteId> r3 = search_notes(notes, q3);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();

    // Assert
    check_id_order(_ctx, r1, {1, 4, 2});
    check_id_order(_ctx, r2, {});
    check_id_order(_ctx, r3, {2, 1, 4, 3, 5});
    check_elapsed_under(_ctx, elapsed_ms, 200);
}

TEST(SearchEngineBoundaries, TwoByteNeedleKmpFallback_MatchesRepeatedFirstByteAndExactTail) {
    // Arrange
    // Exercises m == 2 KMP prefix table (lps = {0, 0} for "ab" and {0, 1} for "aa"),
    // including repeated-first-byte fallback at i == n - m ("AAB" for "aB").
    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Temporary, "AAB", ""),     // matches "aB" (fallback) and "aA"
        make_note(2, NoteKind::Opened, "", "xAa"),        // matches "aA" at tail only
        make_note(3, NoteKind::Temporary, "a", ""),       // too short (n < m)
        make_note(4, NoteKind::Opened, "aBa", ""),        // matches "aB" at index 0, misses "aA"
        make_note(5, NoteKind::Temporary, "bA", "bA"),    // reversed bytes, misses both
        make_note(6, NoteKind::Opened, "aCb", "aaB"),     // body-only match for both "aB" and "aA"
        make_note(7, NoteKind::Temporary, "aa", ""),      // exact m == n == 2 for "aA", misses "aB"
    };

    // Act & Assert
    // "aB": title hits {1, 4}, body-only {6}
    check_id_order(_ctx, search_notes(notes, "aB"), {1, 4, 6});
    // "aA": title hits {1, 7}, body-only {2, 6}
    check_id_order(_ctx, search_notes(notes, "aA"), {1, 7, 2, 6});
}
