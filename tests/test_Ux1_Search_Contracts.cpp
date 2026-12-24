#include "TestFramework.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SearchEngine.hpp"

#include <cstddef>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace pin_notes::core;

namespace {

NoteRecord make_note(NoteId id,
                     NoteKind kind,
                     std::string title,
                     std::string display_alias,
                     std::string body,
                     NoteLockMode lock_mode = NoteLockMode::Unlocked) {
    NoteRecord note;
    note.id = id;
    note.kind = kind;
    note.title = std::move(title);
    note.display_alias = std::move(display_alias);
    note.body = std::move(body);
    note.lock_mode = lock_mode;
    return note;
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

TEST(Ux1Search, DisplayAliasBoundsUtf8SeamLockModesAndLifecycle) {
    // Part A: 1-byte and exact-length display_alias with empty title, plus null-backed empty query.
    const std::vector<NoteRecord> part_a = {
        make_note(1, NoteKind::Opened, "", "A", ""),
    };
    const std::string_view null_query{};
    CHECK(null_query.data() == nullptr);
    CHECK_EQ(null_query.size(), static_cast<std::size_t>(0));
    CHECK_EQ(format_ids(search_notes(part_a, "a")), std::string("[1]"));
    CHECK_EQ(format_ids(search_notes(part_a, "A")), std::string("[1]"));
    CHECK_EQ(format_ids(search_notes(part_a, null_query)), std::string("[1]"));
    CHECK_EQ(format_ids(search_notes(part_a, "ab")), std::string("[]"));

    // Part B: UTF-8 exact byte match, ASCII-only folding, and KMP repeating prefix in display_alias.
    const std::vector<NoteRecord> part_b = {
        make_note(2, NoteKind::Opened, "t.md",
                  "Caf\xC3\x89 \xF0\x9F\x93\x8C\xF0\x9F\x93\x8C\xF0\x9F\x93\x8D", ""),
    };
    CHECK_EQ(format_ids(search_notes(part_b, "caf\xC3\x89")), std::string("[2]"));
    CHECK_EQ(format_ids(search_notes(part_b, "caf\xC3\xA9")), std::string("[]"));
    CHECK_EQ(format_ids(search_notes(
                 part_b, "\xF0\x9F\x93\x8C\xF0\x9F\x93\x8C\xF0\x9F\x93\x8D")),
             std::string("[2]"));

    // Part C: Formatted-title seam non-match (do not match synthesized delimiters or concatenation).
    const std::vector<NoteRecord> part_c = {
        make_note(3, NoteKind::Opened, "Reality.md", "Voxel", ""),
    };
    CHECK_EQ(format_note_full_display_title(part_c[0]), std::string("Voxel (Reality.md)"));
    CHECK_EQ(format_ids(search_notes(part_c, "voxel reality")), std::string("[3]"));
    CHECK_EQ(format_ids(search_notes(part_c, "(")), std::string("[]"));
    CHECK_EQ(format_ids(search_notes(part_c, ")")), std::string("[]"));
    CHECK_EQ(format_ids(search_notes(part_c, "voxel (reality")), std::string("[]"));
    CHECK_EQ(format_ids(search_notes(part_c, "voxelreality")), std::string("[]"));

    // Part D: 3-token AND spanning display_alias + title + body and lock-mode visibility.
    // Expected title hits: 4 (2, alias+title), 5 (2, alias+alias, stable after 4), 6 (1), 7 (0).
    const std::vector<NoteRecord> part_d = {
        make_note(4, NoteKind::Opened, "roadmap.md", "voxel", "sprint", NoteLockMode::ReadOnly),
        make_note(5, NoteKind::Opened, "x.md", "voxel roadmap", "sprint", NoteLockMode::ViewOnly),
        make_note(6, NoteKind::Opened, "roadmap.md", "other", "voxel sprint",
                  NoteLockMode::Unlocked),
        make_note(7, NoteKind::Temporary, "n.md", "", "voxel roadmap sprint",
                  NoteLockMode::ReadOnly),
    };
    CHECK_EQ(format_ids(search_notes(part_d, "voxel roadmap sprint")), std::string("[4, 5, 6, 7]"));

    // Part E: NoteStore live alias mutation lifecycle.
    NoteStore store;
    const OpenNoteResult opened = store.open_note("C:\\Docs\\plan.md", "", "plain body");
    REQUIRE(opened.ok);
    REQUIRE(opened.note_id != kInvalidNoteId);
    const NoteId open_id = opened.note_id;
    const std::string expected_open = "[" + std::to_string(open_id) + "]";

    CHECK(store.set_lock_mode(open_id, NoteLockMode::ReadOnly));
    CHECK(store.set_display_alias(open_id, "TempAlias"));
    REQUIRE(store.find(open_id) != nullptr);
    CHECK_EQ(store.find(open_id)->display_alias, std::string("TempAlias"));
    CHECK_EQ(format_ids(search_notes(store.notes(), "tempalias")), expected_open);

    CHECK(store.set_display_alias(open_id, "NewAlias"));
    CHECK_EQ(format_ids(search_notes(store.notes(), "TempAlias")), std::string("[]"));
    CHECK_EQ(format_ids(search_notes(store.notes(), "NewAlias")), expected_open);

    CHECK(store.set_display_alias(open_id, ""));
    CHECK_EQ(format_ids(search_notes(store.notes(), "NewAlias")), std::string("[]"));
    CHECK_EQ(format_ids(search_notes(store.notes(), "plan")), expected_open);
}

TEST(Ux1Search, TemporaryNoteWithStaleDisplayAlias_IgnoredToMatchFormatDisplayTitle) {
    const NoteRecord temp_stale =
        make_note(1, NoteKind::Temporary, "Scratch.md", "GhostAlias", "plain");
    const NoteRecord opened_body_hit =
        make_note(2, NoteKind::Opened, "log.md", "", "ghostalias");

    const NoteDisplayTitle expected_display{"Scratch.md", ""};
    const NoteDisplayTitle actual_display = format_note_display_title(temp_stale);
    CHECK(actual_display == expected_display);
    CHECK_EQ(actual_display.primary, std::string("Scratch.md"));
    CHECK_EQ(actual_display.secondary, std::string(""));
    CHECK_EQ(format_note_full_display_title(temp_stale), std::string("Scratch.md"));

    const std::vector<NoteRecord> single_temp = {temp_stale};
    CHECK_EQ(format_ids(search_notes(single_temp, "GhostAlias")), std::string("[]"));

    const std::vector<NoteRecord> combined = {temp_stale, opened_body_hit};
    CHECK_EQ(format_ids(search_notes(combined, "ghostalias")), std::string("[2]"));
}
