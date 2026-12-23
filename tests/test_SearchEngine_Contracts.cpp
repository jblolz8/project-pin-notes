#include "TestFramework.hpp"
#include "core/NoteStore.hpp"
#include "core/SearchEngine.hpp"
#include "core/TextUtils.hpp"

#include <cstddef>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace pin_notes::core;

namespace {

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

}  // namespace

TEST(SearchEngineContracts, IgnoresNonSearchableNoteRecordFieldsAndSyncFlags) {
    // Arrange
    NoteRecord n1 = make_note(1, NoteKind::Opened, "plain.md", "unrelated");
    n1.display_path = "C:\\Vault\\secret_token.md";
    n1.canonical_key = "c:\\vault\\secret_token.md";

    NoteRecord n2 = make_note(2, NoteKind::Opened, "gamma.md", "alpha beta");
    n2.has_utf8_bom = true;
    n2.line_ending = LineEnding::Lf;
    n2.sync = SyncFlags{false, true, false};
    n2.content_revision = 42;

    NoteRecord n3 = make_note(3, NoteKind::Opened, "alpha.md", "beta");
    n3.has_utf8_bom = true;
    n3.line_ending = LineEnding::Mixed;
    n3.sync = SyncFlags{true, true, true};
    n3.content_revision = 999;

    NoteRecord n4 = make_note(4, NoteKind::Temporary, "beta.md", "alpha");
    n4.has_utf8_bom = false;
    n4.line_ending = LineEnding::Crlf;
    n4.sync = SyncFlags{};
    n4.content_revision = 0;

    NoteRecord n5 = make_note(5, NoteKind::Opened, "alpha beta.md", "");
    n5.display_path = "C:\\Docs\\alpha_beta.md";
    n5.canonical_key = "c:\\docs\\alpha_beta.md";
    n5.sync = SyncFlags{};
    n5.content_revision = 7;

    NoteRecord n6 = make_note(6, NoteKind::Opened, "other.md", "alpha beta");
    n6.sync = SyncFlags{};
    n6.content_revision = 0;

    std::vector<NoteRecord> notes;
    notes.reserve(6);
    notes.push_back(std::move(n1));
    notes.push_back(std::move(n2));
    notes.push_back(std::move(n3));
    notes.push_back(std::move(n4));
    notes.push_back(std::move(n5));
    notes.push_back(std::move(n6));

    // Act & Assert
    CHECK(search_notes(notes, "secret_token").empty());
    CHECK(search_notes(notes, "vault").empty());
    CHECK(search_notes(notes, "alpha_beta").empty());
    check_id_order(_ctx, search_notes(notes, ""), {1, 2, 3, 4, 5, 6});
    // Rank 0: 5; Rank 1 ties in input order: 3, 4; Rank 2 ties in input order: 2, 6
    check_id_order(_ctx, search_notes(notes, "alpha beta"), {5, 3, 4, 2, 6});
}

TEST(SearchEngineContracts, CountsDistinctTitleTokensNotOccurrencesAndDoesNotConcatFields) {
    // Arrange
    const std::vector<NoteRecord> fixture_a = {
        make_note(3, NoteKind::Opened, "alpha.md", "alpha beta"),
        make_note(1, NoteKind::Temporary, "alpha alpha alpha ALPHA.md", "beta"),
        make_note(2, NoteKind::Opened, "alpha beta.md", ""),
        make_note(4, NoteKind::Opened, "notes.md", "alpha alpha beta"),
    };

    const std::vector<NoteRecord> fixture_b = {
        make_note(10, NoteKind::Temporary, "alpha", "beta"),
        make_note(20, NoteKind::Opened, "foo_", "bar"),
    };

    // Act & Assert
    check_id_order(_ctx, search_notes(fixture_a, "alpha beta"), {2, 3, 1, 4});
    check_id_order(_ctx, search_notes(fixture_a, "alpha"), {3, 1, 2, 4});
    CHECK(search_notes(fixture_b, "alphabeta").empty());
    CHECK(search_notes(fixture_b, "foo_bar").empty());
    check_id_order(_ctx, search_notes(fixture_b, "alpha beta"), {10});
}

TEST(SearchEngineContracts, WhitespaceParityWithIsBlankUtf8AndPunctuationStaysIntact) {
    // Arrange
    const std::vector<NoteRecord> parity_notes = {
        make_note(1, NoteKind::Temporary, "Alpha.md", "plain"),
        make_note(2, NoteKind::Opened, "Beta.md", "word"),
    };

    const std::vector<std::string_view> probes = {
        "",
        " ",
        "\t",
        "\r",
        "\n",
        "\f",
        "\v",
        "\xC2\xA0",
        "\xE3\x80\x80",
        " \f\v\xC2\xA0\xE3\x80\x80",
        "\xEF\xBB\xBF",
        "\xE2\x80\x83",
        "\xC2\xA1",
        "\xE3\x80\x81",
        "z",
    };

    const std::vector<NoteRecord> delim_notes = {
        make_note(1, NoteKind::Opened, "alpha.md", "beta gamma"),
        make_note(2, NoteKind::Temporary, "todo", "md"),
        make_note(3, NoteKind::Opened, "notes.md", "literal alpha,beta and todo.md and foo-bar"),
    };

    // Act & Assert
    for (const std::string_view probe : probes) {
        const auto res = search_notes(parity_notes, probe);
        if (is_blank_utf8(probe)) {
            check_id_order(_ctx, res, {1, 2});
        } else {
            CHECK(res.empty());
        }
    }

    check_id_order(_ctx, search_notes(delim_notes, "alpha\fbeta\vgamma"), {1});
    check_id_order(_ctx, search_notes(delim_notes, "alpha,beta"), {3});
    check_id_order(_ctx, search_notes(delim_notes, "todo.md"), {3});
    check_id_order(_ctx, search_notes(delim_notes, "foo-bar"), {3});
}

TEST(SearchEngineContracts, QueryTokenOrderInvarianceIdempotencyAndSubspanIsolation) {
    // Arrange
    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Temporary, "gamma.md", "alpha beta"),
        make_note(2, NoteKind::Opened, "alpha.md", "beta gamma"),
        make_note(3, NoteKind::Opened, "beta.md", "gamma alpha"),
        make_note(4, NoteKind::Temporary, "alpha beta gamma.md", ""),
        make_note(5, NoteKind::Opened, "other.md", "gamma beta alpha"),
    };
    const std::vector<NoteId> expected_order = {4, 1, 2, 3, 5};

    // Act & Assert
    check_id_order(_ctx, search_notes(notes, "alpha beta gamma"), expected_order);
    check_id_order(_ctx, search_notes(notes, "gamma beta alpha"), expected_order);
    check_id_order(_ctx, search_notes(notes, "beta gamma alpha"), expected_order);

    CHECK(search_notes(notes, "nomatch").empty());
    check_id_order(_ctx, search_notes(notes, ""), {1, 2, 3, 4, 5});
    check_id_order(_ctx, search_notes(notes, "alpha beta gamma"), expected_order);

    const auto middle = std::span<const NoteRecord>(notes).subspan(1, 3);
    check_id_order(_ctx, search_notes(middle, "alpha beta gamma"), {4, 2, 3});
    check_id_order(_ctx, search_notes(middle, "   "), {2, 3, 4});
}

TEST(SearchEngineContracts, NoteStoreLifecycle_ReflectsBomStrippingRenamesSaveAsEvictionAndCheckboxes) {
    // Arrange
    NoteStore store;

    const NoteId temp_id = store.create_temporary_note();
    REQUIRE(store.update_body(temp_id, "sprint roadmap\r\n- [ ] release"));
    REQUIRE(store.rename_temporary_note(temp_id, "Sprint Plan.md"));

    const auto opened_bom =
        store.open_note("C:\\Docs\\Roadmap.md", "c:\\docs\\roadmap.md", "\xEF\xBB\xBF" "Roadmap details");
    REQUIRE(opened_bom.ok);

    const auto opened_dup =
        store.open_note("C:\\Docs\\archive.txt", "c:\\docs\\archive.txt", "sprint archive body");
    REQUIRE(opened_dup.ok);

    // Act & Assert: initial state (BOM stripped, title ranks above body)
    CHECK(search_notes(store.notes(), "\xEF\xBB\xBF").empty());
    check_id_order(_ctx, search_notes(store.notes(), "sprint"), {temp_id, opened_dup.note_id});
    check_id_order(_ctx, search_notes(store.notes(), "roadmap"), {opened_bom.note_id, temp_id});
    CHECK(search_notes(store.notes(), "[x]").empty());

    // Toggle checkbox on temporary note
    const NoteRecord* rec = store.find(temp_id);
    REQUIRE(rec != nullptr);
    const std::size_t box_pos = rec->body.find("[ ]");
    REQUIRE(box_pos != std::string::npos);
    REQUIRE(store.toggle_checkbox(temp_id, rec->content_revision, box_pos + 1).patched);
    check_id_order(_ctx, search_notes(store.notes(), "[x]"), {temp_id});

    // Promote temporary note onto colliding opened path (evicts opened_dup)
    const auto save_as = store.commit_save_as(temp_id, "C:\\Docs\\archive.txt", "c:\\docs\\archive.txt");
    REQUIRE(save_as.ok);
    CHECK_EQ(save_as.evicted_id, opened_dup.note_id);
    check_id_order(_ctx, search_notes(store.notes(), "sprint"), {temp_id});
    CHECK(search_notes(store.notes(), "plan").empty());
    check_id_order(_ctx, search_notes(store.notes(), "archive"), {temp_id});

    // External reload with BOM strips BOM and replaces indexed body
    REQUIRE(store.apply_external_reload(opened_bom.note_id, "\xEF\xBB\xBF" "updated disk body"));
    CHECK(search_notes(store.notes(), "\xEF\xBB\xBF").empty());
    check_id_order(_ctx, search_notes(store.notes(), "updated"), {opened_bom.note_id});
    CHECK(search_notes(store.notes(), "details").empty());

    // Close promoted note
    REQUIRE(store.close_opened_note(temp_id));
    check_id_order(_ctx, search_notes(store.notes(), ""), {opened_bom.note_id});
}

TEST(SearchEngineContracts, DelimiterSplitParityWithIsBlankUtf8_AllAsciiAndExtendedUnicodeSpaces) {
    // Arrange
    std::vector<std::string> delimiters;
    delimiters.reserve(128 + 14);
    for (int byte = 0; byte <= 0x7F; ++byte) {
        delimiters.emplace_back(std::size_t{1}, static_cast<char>(byte));
    }

    const std::vector<std::string_view> extended_utf8 = {
        "\xC2\x80",      // U+0080
        "\xC2\x85",      // U+0085 NEL
        "\xC2\xA0",      // U+00A0 NBSP
        "\xE1\x9A\x80",  // U+1680
        "\xE2\x80\x80",  // U+2000
        "\xE2\x80\x82",  // U+2002
        "\xE2\x80\x8A",  // U+200A
        "\xE2\x80\x8B",  // U+200B ZWSP
        "\xE2\x80\xA8",  // U+2028
        "\xE2\x80\xA9",  // U+2029
        "\xE2\x80\xAF",  // U+202F
        "\xE2\x81\x9F",  // U+205F
        "\xE3\x80\x80",  // U+3000
        "\xE3\x81\x80",  // U+3040
    };
    for (const std::string_view seq : extended_utf8) {
        delimiters.emplace_back(seq);
    }

    // Act & Assert
    for (const std::string& d : delimiters) {
        const std::vector<NoteRecord> notes = {
            make_note(1, NoteKind::Temporary, "px", "qy"),
            make_note(2, NoteKind::Opened, "", std::string("px") + d + "qy"),
        };

        const std::string query = std::string("px") + d + "qy";
        const auto actual = search_notes(notes, query);
        if (is_blank_utf8(d)) {
            check_id_order(_ctx, actual, {1, 2});
        } else {
            check_id_order(_ctx, actual, {2});
        }

        if (d.size() > 1) {
            const auto standalone = search_notes(notes, d);
            if (is_blank_utf8(d)) {
                check_id_order(_ctx, standalone, {1, 2});
            } else {
                check_id_order(_ctx, standalone, {2});
            }
        }
    }
}

TEST(SearchEngineContracts, RawMarkdownSyntaxAndCrossLineCrlfLfMixedMatching_PreservesSourceSemantics) {
    // Arrange
    NoteRecord n1 =
        make_note(1, NoteKind::Temporary, "crlf.md", "## Heading\r\n**bold** `code`\r\ntop\r\nbottom\r\n- [ ] open");
    n1.line_ending = LineEnding::Crlf;

    NoteRecord n2 = make_note(2, NoteKind::Opened, "lf.md", "top\nmiddle\nbottom\n- [x] done");
    n2.line_ending = LineEnding::Lf;

    NoteRecord n3 = make_note(3, NoteKind::Opened, "mixed.md", "top\rmiddle\nbottom");
    n3.line_ending = LineEnding::Mixed;

    NoteRecord n4 = make_note(4, NoteKind::Temporary, "plain.md", "top only; a-b [c]");
    n4.line_ending = LineEnding::Crlf;

    std::vector<NoteRecord> notes;
    notes.reserve(4);
    notes.push_back(std::move(n1));
    notes.push_back(std::move(n2));
    notes.push_back(std::move(n3));
    notes.push_back(std::move(n4));

    // Act & Assert
    check_id_order(_ctx, search_notes(notes, "##"), {1});
    check_id_order(_ctx, search_notes(notes, "**BOLD**"), {1});
    check_id_order(_ctx, search_notes(notes, "`CODE`"), {1});
    check_id_order(_ctx, search_notes(notes, "[x]"), {2});
    check_id_order(_ctx, search_notes(notes, "- [ ]"), {1, 2, 4});
    check_id_order(_ctx, search_notes(notes, "top\r\nbottom"), {1, 2, 3});
}

TEST(SearchEngineContracts, MixedAsciiCaseAndNonAsciiUtf8Dedup_FoldsAsciiOnlyWithoutCollapsingDistinctUtf8) {
    // Arrange
    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Temporary, "beta.md", "caf\xC3\xA9"),
        make_note(2, NoteKind::Opened, "caf\xC3\xA9.md", "beta"),
        make_note(3, NoteKind::Temporary, "other.md", "caf\xC3\xA9 beta"),
        make_note(4, NoteKind::Opened, "CAF\xC3\xA9 beta.md", ""),
        make_note(5, NoteKind::Temporary, "CAF\xC3\xA9.md", "caf\xC3\x89"),
        make_note(6, NoteKind::Opened, "caf\xC3\xA9 CAF\xC3\x89.md", ""),
    };

    // Act & Assert
    // 1. "CAFé café beta" folds ASCII only -> deduplicates to {"café", "beta"} (2 unique tokens).
    //    Note 2 ("café.md") must NOT get double title credit over earlier Note 1 ("beta.md").
    check_id_order(_ctx, search_notes(notes, "CAF\xC3\xA9 caf\xC3\xA9 beta"), {4, 1, 2, 3});

    // 2. "CAFé cafÉ" must remain 2 distinct tokens (non-ASCII \xC3\xA9 != \xC3\x89).
    //    Notes with only lowercase é (1..4) are excluded; Note 6 (2/2 title) ranks above Note 5 (1/2).
    check_id_order(_ctx, search_notes(notes, "CAF\xC3\xA9 caf\xC3\x89"), {6, 5});
}
