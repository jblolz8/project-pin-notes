#include "TestFramework.hpp"
#include "core/SearchEngine.hpp"

#include <chrono>
#include <cstddef>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace pin_notes::core;

namespace {

NoteRecord make_note(NoteId id,
                     NoteKind kind,
                     std::string title,
                     std::string body,
                     std::string display_path = {},
                     std::string canonical_key = {}) {
    NoteRecord n;
    n.id = id;
    n.kind = kind;
    n.title = std::move(title);
    n.body = std::move(body);
    n.display_path = std::move(display_path);
    n.canonical_key = std::move(canonical_key);
    return n;
}

std::string format_ids(const std::vector<NoteId>& ids) {
    std::ostringstream oss;
    oss << "[";
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i > 0) {
            oss << ", ";
        }
        oss << ids[i];
    }
    oss << "]";
    return oss.str();
}

}  // namespace

TEST(SearchEngine, EmptyNotesSpanReturnsEmpty) {
    const std::vector<NoteRecord> empty_notes;
    CHECK_EQ(format_ids(search_notes(empty_notes, "")), std::string("[]"));
    CHECK_EQ(format_ids(search_notes(empty_notes, "   \t\r\n\xC2\xA0\xE3\x80\x80")),
             std::string("[]"));
    CHECK_EQ(format_ids(search_notes(empty_notes, "todo")), std::string("[]"));
}

TEST(SearchEngine, EmptyAndWhitespaceOnlyQueriesReturnAllInInputOrder) {
    std::vector<NoteRecord> notes;
    notes.push_back(make_note(10, NoteKind::Temporary, "Untitled 1.md", ""));
    notes.push_back(make_note(3, NoteKind::Opened, "notes.txt", "hello world"));
    notes.push_back(make_note(7, NoteKind::Temporary, "", ""));
    notes.back().sync.dirty = true;
    notes.push_back(make_note(42, NoteKind::Opened, "missing.md", "cached body"));
    notes.back().sync.missing = true;

    const std::string expected = "[10, 3, 7, 42]";
    CHECK_EQ(format_ids(search_notes(notes, "")), expected);
    CHECK_EQ(format_ids(search_notes(notes, "   ")), expected);
    CHECK_EQ(format_ids(search_notes(notes, "\t\r\n\f\v")), expected);
    CHECK_EQ(format_ids(search_notes(notes, "\xC2\xA0")), expected);
    CHECK_EQ(format_ids(search_notes(notes, "\xE3\x80\x80")), expected);
    CHECK_EQ(format_ids(search_notes(notes, " \t\xC2\xA0\xE3\x80\x80\r\n\f\v ")), expected);
}

TEST(SearchEngine, SingleTokenCaseInsensitiveAcrossTemporaryAndOpened) {
    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Temporary, "Shopping.md", "buy milk and TODO list"),
        make_note(2, NoteKind::Opened, "ToDo.txt", "plain file content",
                  "C:\\Work\\secret_path\\ToDo.txt", "c:\\work\\secret_path\\todo.txt"),
        make_note(3, NoteKind::Opened, "readme.md", "nothing relevant here",
                  "C:\\Docs\\todo_only_in_path\\readme.md", "c:\\docs\\todo_only_in_path\\readme.md"),
        make_note(4, NoteKind::Temporary, "Project Plan.md", "Replanning milestones"),
    };

    // Title match (2) ranks above body-only match (1); path-only (3) does not match.
    CHECK_EQ(format_ids(search_notes(notes, "todo")), std::string("[2, 1]"));
    CHECK_EQ(format_ids(search_notes(notes, "TODO")), std::string("[2, 1]"));
    CHECK_EQ(format_ids(search_notes(notes, "ToDo")), std::string("[2, 1]"));

    // Substring match
    CHECK_EQ(format_ids(search_notes(notes, "PLAN")), std::string("[4]"));
    CHECK_EQ(format_ids(search_notes(notes, "secret_path")), std::string("[]"));
    CHECK_EQ(format_ids(search_notes(notes, "nonexistent")), std::string("[]"));
}

TEST(SearchEngine, MultiTokenAndCrossFieldAndWhitespaceSplitting) {
    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Temporary, "Sprint Notes.md", "Fix parser crash before release"),
        make_note(2, NoteKind::Opened, "Release.md", "Checklist for deployment"),
        make_note(3, NoteKind::Temporary, "Untitled 1.md", "sprint planning and release checklist"),
        make_note(4, NoteKind::Opened, "Sprint Release.txt", "Done"),
    };

    // Cross-field AND: note 1 has "sprint" in title and "release" in body.
    // Note 4 has both in title (Rank 0) -> Note 1 has one in title (Rank 1) -> Note 3 body-only (Rank 2).
    // Note 2 lacks "sprint" -> excluded.
    const std::string expected = "[4, 1, 3]";
    CHECK_EQ(format_ids(search_notes(notes, "sprint release")), expected);
    CHECK_EQ(format_ids(search_notes(notes, "  SPRINT   \t\r\n  release  ")), expected);
    CHECK_EQ(format_ids(search_notes(notes, "\xC2\xA0sprint\xC2\xA0\xE3\x80\x80RELEASE\xE3\x80\x80")),
             expected);
}

TEST(SearchEngine, DeterministicTitleOverBodyRankingAndStableTies) {
    const std::vector<NoteRecord> notes = {
        make_note(101, NoteKind::Temporary, "misc.md", "alpha beta gamma"),          // Rank 2 (0/3)
        make_note(102, NoteKind::Opened, "alpha.md", "beta gamma"),                  // Rank 1 (1/3)
        make_note(103, NoteKind::Temporary, "alpha beta.md", "gamma"),               // Rank 1 (2/3)
        make_note(104, NoteKind::Opened, "other.txt", "gamma alpha beta"),           // Rank 2 (0/3)
        make_note(105, NoteKind::Temporary, "gamma alpha beta.md", ""),              // Rank 0 (3/3)
        make_note(106, NoteKind::Opened, "gamma.txt", "alpha beta"),                 // Rank 1 (1/3)
        make_note(107, NoteKind::Temporary, "beta gamma.md", "alpha"),               // Rank 1 (2/3)
        make_note(108, NoteKind::Opened, "Alpha Beta Gamma.md", "extra body"),       // Rank 0 (3/3)
        make_note(109, NoteKind::Temporary, "alpha beta.md", "missing third token"), // No match
    };

    // Rank 0 (3/3): 105, 108
    // Rank 1 (2/3): 103, 107
    // Rank 1 (1/3): 102, 106
    // Rank 2 (0/3): 101, 104
    CHECK_EQ(format_ids(search_notes(notes, "alpha beta gamma")),
             std::string("[105, 108, 103, 107, 102, 106, 101, 104]"));

    // 2-token query: Rank 0 (2/2) > Rank 1 (1/2) > Rank 2 (0/2), stable within each tier.
    CHECK_EQ(format_ids(search_notes(notes, "alpha beta")),
             std::string("[103, 105, 108, 109, 102, 107, 101, 104, 106]"));
}

TEST(SearchEngine, RepeatedIdenticalTokensAndCaseVariantsDeduplicated) {
    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Temporary, "beta.md", "alpha"),
        make_note(2, NoteKind::Opened, "alpha.md", "beta"),
        make_note(3, NoteKind::Temporary, "other.md", "alpha beta"),
        make_note(4, NoteKind::Opened, "alpha beta.md", ""),
    };

    // Repeating "alpha" in the query must NOT inflate note 2's title match count above note 1.
    // Unique tokens are {"alpha", "beta"}:
    //   Rank 0 (2/2): 4
    //   Rank 1 (1/2): 1, 2 (preserving original input order!)
    //   Rank 2 (0/2): 3
    CHECK_EQ(format_ids(search_notes(notes, "alpha ALPHA alpha beta BETA")),
             std::string("[4, 1, 2, 3]"));

    // Single repeated token
    CHECK_EQ(format_ids(search_notes(notes, "todo TODO ToDo")), std::string("[]"));
    CHECK_EQ(format_ids(search_notes(notes, "alpha ALPHA")), std::string("[2, 4, 1, 3]"));
}

TEST(SearchEngine, Utf8ExactMatchingNonWhitespaceUnicodeAndEmbeddedNul) {
    std::string nul_title = "ab";
    nul_title.push_back('\0');
    nul_title.append("CD");

    std::string nul_body = "xx";
    nul_body.push_back('\0');
    nul_body.append("yy");

    std::string nul_query = "AB";
    nul_query.push_back('\0');
    nul_query.append("cd");

    const std::vector<NoteRecord> notes = {
        make_note(1, NoteKind::Temporary, "Caf\xC3\xA9 Menu.md", "espresso \xF0\x9F\x93\x8C"),
        make_note(2, NoteKind::Opened, "CAF\xC3\x89.md", "uppercase e-acute U+00C9"),
        make_note(3, NoteKind::Temporary, "punct.md", "foo\xC2\xA1" "bar baz\xE3\x80\x81" "qux"),
        make_note(4, NoteKind::Temporary, nul_title, "normal body"),
        make_note(5, NoteKind::Opened, "normal.txt", nul_body),
    };

    // ASCII portion folds ('C' <-> 'c'), non-ASCII UTF-8 bytes match strictly (\xC3\xA9 != \xC3\x89).
    CHECK_EQ(format_ids(search_notes(notes, "caf\xC3\xA9 \xF0\x9F\x93\x8C")), std::string("[1]"));
    CHECK_EQ(format_ids(search_notes(notes, "CAF\xC3\xA9")), std::string("[1]"));
    CHECK_EQ(format_ids(search_notes(notes, "caf\xC3\x89")), std::string("[2]"));

    // U+00A1 (\xC2\xA1) and U+3001 (\xE3\x80\x81) are NOT whitespace splitters.
    CHECK_EQ(format_ids(search_notes(notes, "foo\xC2\xA1" "bar")), std::string("[3]"));
    CHECK_EQ(format_ids(search_notes(notes, "baz\xE3\x80\x81" "qux")), std::string("[3]"));

    // Embedded NUL bytes are respected and ASCII-folded properly.
    CHECK_EQ(format_ids(search_notes(notes, nul_query)), std::string("[4]"));
    std::string nul_only(1, '\0');
    CHECK_EQ(format_ids(search_notes(notes, nul_only)), std::string("[4, 5]"));
}

TEST(SearchEngine, AdversarialRepetitiveInputAndThousandNoteMicroSoakBudget) {
    // 1. Adversarial repetitive pattern (catches quadratic substring backtracking)
    const std::string long_a_body = std::string(10000, 'A') + "b";
    const std::string long_match_query = std::string(500, 'a') + "B";
    const std::string long_miss_query = std::string(500, 'a') + "c";

    const std::vector<NoteRecord> adv_notes = {
        make_note(1, NoteKind::Temporary, "rep.md", long_a_body),
    };
    CHECK_EQ(format_ids(search_notes(adv_notes, long_match_query)), std::string("[1]"));
    CHECK_EQ(format_ids(search_notes(adv_notes, long_miss_query)), std::string("[]"));

    // 2. 1,000-note micro-soak budget (<200ms)
    std::vector<NoteRecord> corpus;
    corpus.reserve(1000);
    const std::string filler(900, 'x');
    for (std::size_t i = 0; i < 1000; ++i) {
        const NoteId id = static_cast<NoteId>(i + 1);
        const NoteKind kind = (i % 2 == 0) ? NoteKind::Temporary : NoteKind::Opened;
        std::string title = "Note_" + std::to_string(i) + ".md";
        std::string body = filler + " line " + std::to_string(i);
        if (i == 950) {
            title = "Pinned Release Checklist.md";
            body = filler + " final signoff";
        } else if (i == 500) {
            title = "Pinned Draft.md";
            body = filler + " release checklist notes";
        } else if (i == 100) {
            title = "Archive.txt";
            body = filler + " pinned release checklist inside body";
        }
        corpus.push_back(make_note(id, kind, std::move(title), std::move(body)));
    }

    const auto start = std::chrono::steady_clock::now();
    const auto results = search_notes(corpus, "PINNED release CHECKLIST");
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - start)
                                .count();

    CHECK_EQ(format_ids(results), std::string("[951, 501, 101]"));
    CHECK(elapsed_ms < 200);
}
