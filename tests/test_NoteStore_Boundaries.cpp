#include "TestFramework.hpp"
#include "core/NoteStore.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using namespace pin_notes::core;

namespace {

NoteRecord make_temp_record(NoteId id, std::string_view title) {
    NoteRecord rec;
    rec.id = id;
    rec.kind = NoteKind::Temporary;
    rec.title = std::string(title);
    return rec;
}

}  // namespace

TEST(NoteStore, ToggleCheckboxBoundaryOffsetsUtf8AndMultiFlagSync) {
    // 1. Invalid non-crashing offset boundaries on "- [ ] task\n" (size 11) and "" (size 0).
    struct InvalidOffsetCase {
        std::string_view body;
        std::size_t offset;
    };

    const InvalidOffsetCase invalid_cases[] = {
        {"- [ ] task\n", std::numeric_limits<std::size_t>::max() - 1},
        {"- [ ] task\n", std::size_t{11}},
        {"- [ ] task\n", std::size_t{10}},
        {"- [ ] task\n", std::size_t{0}},
        {"", std::size_t{0}},
        {"", std::size_t{1}},
        {"", std::numeric_limits<std::size_t>::max()},
    };

    for (const auto& tc : invalid_cases) {
        NoteStore store;
        const auto opened = store.open_note("C:\\Docs\\bounds.md", "", tc.body);
        REQUIRE(opened.ok);

        std::size_t event_count = 0;
        store.subscribe([&](const NoteEvent&) { ++event_count; });

        const auto res = store.toggle_checkbox(opened.note_id, std::uint64_t{0}, tc.offset);
        const NoteRecord* rec = store.find(opened.note_id);
        REQUIRE(rec != nullptr);

        CHECK(!res.patched);
        CHECK_EQ(res.action, CheckboxWriteAction::None);
        CHECK_EQ(rec->body, std::string(tc.body));
        CHECK_EQ(rec->content_revision, std::uint64_t{0});
        CHECK_EQ(event_count, std::size_t{0});
    }

    // 2. Minimal buffer & marker table on fresh Opened clean .md notes.
    struct MarkerCase {
        std::string_view body;
        std::size_t offset;
        bool expected_patched;
        CheckboxWriteAction expected_action;
        std::string_view expected_body;
    };

    const MarkerCase marker_cases[] = {
        {"[]", std::size_t{1}, false, CheckboxWriteAction::None, "[]"},
        {"[ ]", std::size_t{0}, false, CheckboxWriteAction::None, "[ ]"},
        {"[ ]", std::size_t{2}, false, CheckboxWriteAction::None, "[ ]"},
        {"[ ]", std::size_t{1}, true, CheckboxWriteAction::WriteOpenedNoteToDisk, "[x]"},
        {"[X]", std::size_t{1}, true, CheckboxWriteAction::WriteOpenedNoteToDisk, "[ ]"},
        {"[?]", std::size_t{1}, false, CheckboxWriteAction::None, "[?]"},
    };

    for (const auto& tc : marker_cases) {
        NoteStore store;
        const auto opened = store.open_note("C:\\Docs\\marker.md", "", tc.body);
        REQUIRE(opened.ok);

        std::size_t event_count = 0;
        store.subscribe([&](const NoteEvent&) { ++event_count; });

        const auto res = store.toggle_checkbox(opened.note_id, std::uint64_t{0}, tc.offset);
        const NoteRecord* rec = store.find(opened.note_id);
        REQUIRE(rec != nullptr);

        CHECK_EQ(res.patched, tc.expected_patched);
        CHECK_EQ(res.action, tc.expected_action);
        CHECK_EQ(rec->body, std::string(tc.expected_body));
        CHECK_EQ(rec->content_revision, tc.expected_patched ? std::uint64_t{1} : std::uint64_t{0});
        if (!tc.expected_patched) {
            CHECK_EQ(event_count, std::size_t{0});
        }
    }

    // 3. Multi-byte UTF-8 byte-offset vs. codepoint-index (emoji is bytes 0..3, mark is byte 8).
    {
        NoteStore store;
        const std::string_view initial = "\xF0\x9F\x93\x8C - [ ] item";
        const auto opened = store.open_note("C:\\Docs\\utf8.md", "", initial);
        REQUIRE(opened.ok);

        std::size_t event_count = 0;
        store.subscribe([&](const NoteEvent&) { ++event_count; });

        const auto wrong_offset = store.toggle_checkbox(opened.note_id, std::uint64_t{0}, std::size_t{4});
        const NoteRecord* rec = store.find(opened.note_id);
        REQUIRE(rec != nullptr);
        CHECK(!wrong_offset.patched);
        CHECK_EQ(wrong_offset.action, CheckboxWriteAction::None);
        CHECK_EQ(rec->body, std::string(initial));
        CHECK_EQ(rec->content_revision, std::uint64_t{0});
        CHECK_EQ(event_count, std::size_t{0});

        const auto exact_offset = store.toggle_checkbox(opened.note_id, std::uint64_t{0}, std::size_t{8});
        rec = store.find(opened.note_id);
        REQUIRE(rec != nullptr);
        CHECK(exact_offset.patched);
        CHECK_EQ(exact_offset.action, CheckboxWriteAction::WriteOpenedNoteToDisk);
        CHECK_EQ(rec->body, std::string("\xF0\x9F\x93\x8C - [x] item"));
        CHECK_EQ(rec->content_revision, std::uint64_t{1});
    }

    // 4. Multi-flag SyncFlags matrix on Opened .md note.
    struct SyncFlagCase {
        SyncFlags initial_flags;
        SyncFlags expected_flags;
        CheckboxWriteAction expected_action;
    };

    const SyncFlagCase sync_cases[] = {
        {SyncFlags{true, true, false}, SyncFlags{true, true, false}, CheckboxWriteAction::None},
        {SyncFlags{true, false, true}, SyncFlags{true, false, true}, CheckboxWriteAction::None},
        // Clean + external_change_pending must NOT overwrite un-reloaded disk bytes; marks dirty.
        {SyncFlags{false, false, true}, SyncFlags{true, false, true}, CheckboxWriteAction::None},
    };

    for (const auto& tc : sync_cases) {
        NoteStore store;
        const auto opened = store.open_note("C:\\Docs\\flags.md", "", "- [ ] task\n");
        REQUIRE(opened.ok);
        REQUIRE(store.set_sync_flags(opened.note_id, tc.initial_flags));

        const auto res = store.toggle_checkbox(opened.note_id, std::uint64_t{0}, std::size_t{3});
        const NoteRecord* rec = store.find(opened.note_id);
        REQUIRE(rec != nullptr);

        CHECK(res.patched);
        CHECK_EQ(res.action, tc.expected_action);
        CHECK_EQ(rec->body, std::string("- [x] task\n"));
        CHECK_EQ(rec->content_revision, std::uint64_t{1});
        CHECK(rec->sync == tc.expected_flags);
    }
}

TEST(NoteStore, ToggleCheckboxSizeMaxOffsetDoesNotOverflow) {
    NoteStore store;
    const auto opened = store.open_note("C:\\Docs\\overflow.md", "", "- [ ] task\n");
    REQUIRE(opened.ok);

    std::size_t event_count = 0;
    store.subscribe([&](const NoteEvent&) { ++event_count; });

    const auto res = store.toggle_checkbox(
        opened.note_id, std::uint64_t{0}, std::numeric_limits<std::size_t>::max());
    const NoteRecord* rec = store.find(opened.note_id);
    REQUIRE(rec != nullptr);

    CHECK(!res.patched);
    CHECK_EQ(res.action, CheckboxWriteAction::None);
    CHECK_EQ(rec->body, std::string("- [ ] task\n"));
    CHECK_EQ(rec->content_revision, std::uint64_t{0});
    CHECK_EQ(event_count, std::size_t{0});
}

TEST(NoteStore, NoteIdUint64MaxBoundaryPreventsInvalidIdAndCollision) {
    constexpr NoteId kMax = std::numeric_limits<NoteId>::max();

    // Zero snapshot next ID + empty list resets cleanly to next_note_id() == 1.
    NoteStore store;
    store.restore_session(NoteId{0}, {});
    CHECK(store.notes().empty());
    CHECK_EQ(store.next_note_id(), NoteId{1});

    // Subcase A: stepping across UINT64_MAX - 1 -> UINT64_MAX -> wrap.
    store.restore_session(
        NoteId{1},
        {make_temp_record(NoteId{1}, "One.md"), make_temp_record(kMax - 1, "NearMax.md")});
    CHECK_EQ(store.next_note_id(), kMax);

    const NoteId id_a = store.create_temporary_note();
    const NoteId id_b = store.create_temporary_note();
    const NoteId id_c = store.create_temporary_note();
    CHECK_EQ(id_a, kMax);
    CHECK(id_b != NoteId{1});
    CHECK(id_c != NoteId{1});
    CHECK(store.find(kInvalidNoteId) == nullptr);

    std::set<NoteId> unique_ids;
    for (const auto& rec : store.notes()) {
        CHECK(rec.id != kInvalidNoteId);
        unique_ids.insert(rec.id);
    }
    CHECK_EQ(unique_ids.size(), store.notes().size());

    // Subcase B: restoring id = UINT64_MAX directly with low snapshot_next_note_id = 1.
    NoteStore subcase_b;
    subcase_b.restore_session(
        NoteId{1},
        {make_temp_record(NoteId{1}, "One.md"), make_temp_record(kMax, "Max.md")});
    CHECK(subcase_b.next_note_id() >= kMax);
}

TEST(NoteStore, PathCanonicalizationEmptyDotAndInvalidUtf8Rejections) {
    NoteStore store;
    const NoteId valid_id = store.create_temporary_note();
    REQUIRE(valid_id != kInvalidNoteId);

    std::size_t event_count = 0;
    store.subscribe([&](const NoteEvent&) { ++event_count; });

    struct OpenRejectCase {
        std::string_view display_path;
        std::string_view canonical_key;
        std::string_view body;
    };

    const OpenRejectCase open_cases[] = {
        {"", "", "x"},
        {".", "", "x"},
        {"././.", "", "x"},
        {"C:\\Docs\\bad\xFF.md", "", "x"},
        {"C:\\Docs\\ok.md", "bad\x80", "x"},
    };

    for (const auto& tc : open_cases) {
        const auto res = store.open_note(tc.display_path, tc.canonical_key, tc.body);
        CHECK(!res.ok);
        CHECK_EQ(res.note_id, kInvalidNoteId);
        CHECK(!res.already_open);
    }

    struct SaveAsRejectCase {
        NoteId source_id;
        std::string_view display_path;
        std::string_view canonical_key;
    };

    const SaveAsRejectCase save_as_cases[] = {
        {kInvalidNoteId, "C:\\Docs\\a.md", ""},
        {NoteId{9999}, "C:\\Docs\\a.md", ""},
        {valid_id, "", ""},
        {valid_id, ".", ""},
        {valid_id, "./.", ""},
        {valid_id, "   \t\r\n", ""},
        {valid_id, "bad\xFF.md", ""},
        {valid_id, "C:\\Docs\\ok.md", "bad\x80"},
    };

    for (const auto& tc : save_as_cases) {
        const auto res = store.commit_save_as(tc.source_id, tc.display_path, tc.canonical_key);
        CHECK(!res.ok);
    }

    const std::string_view bad_lookup_keys[] = {"", "././.", "bad\xFF"};
    for (const auto key : bad_lookup_keys) {
        CHECK(store.find_by_canonical_key(key) == nullptr);
    }

    const std::string_view bad_preview_keys[] = {"", ".", "bad\xFF"};
    for (const auto key : bad_preview_keys) {
        CHECK(!store.preview_save_as_collision(valid_id, key).has_value());
    }

    CHECK_EQ(store.notes().size(), std::size_t{1});
    CHECK_EQ(store.next_note_id(), NoteId{2});
    CHECK_EQ(event_count, std::size_t{0});
}

TEST(NoteStore, PathBlankBomBlankAndTrailingSlashFormatBoundaries) {
    NoteStore store;

    // 1. Whitespace-only display_path and canonical_key in open_note.
    const auto blank_disp = store.open_note("   ", "", "first");
    CHECK(!blank_disp.ok);

    const auto blank_key_a = store.open_note("C:\\Docs\\a.md", "   ", "file A");
    const auto blank_key_b = store.open_note("C:\\Docs\\b.md", "   ", "file B");
    CHECK(!blank_key_a.ok || !blank_key_b.already_open);

    // 2. BOM-blank display_path in commit_save_as.
    const NoteId tid = store.create_temporary_note();
    REQUIRE(tid != kInvalidNoteId);
    const auto bom_blank_res = store.commit_save_as(tid, "\xEF\xBB\xBF   ", "");
    CHECK(!bom_blank_res.ok);

    // 3. Trailing slash on .txt path format consistency.
    const auto trailing = store.open_note("C:\\Docs\\notes.txt/", "", "plain");
    REQUIRE(trailing.ok);
    const NoteRecord* rec = store.find(trailing.note_id);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->title, std::string("notes.txt"));
    CHECK_EQ(rec->canonical_key, std::string("c:\\docs\\notes.txt"));

    const auto fmt = store.effective_format(trailing.note_id);
    REQUIRE(fmt.has_value());
    CHECK_EQ(*fmt, NoteFormat::PlainText);
}

TEST(NoteStore, NullStringViewBomOnlyLineEndingsAndUntitledEdgeTitles) {
    NoteStore store;

    // 1. Default-constructed null-backed std::string_view{} (data() == nullptr, size() == 0).
    const NoteId temp_id = store.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);

    const auto opened_bom = store.open_note("C:\\Docs\\nullsv.md", "", "\xEF\xBB\xBFline\n");
    REQUIRE(opened_bom.ok);
    const NoteId bom_id = opened_bom.note_id;

    const std::string_view null_sv{};
    CHECK(null_sv.data() == nullptr);
    CHECK_EQ(null_sv.size(), std::size_t{0});

    CHECK(store.update_body(temp_id, null_sv));
    const NoteRecord* temp_rec = store.find(temp_id);
    REQUIRE(temp_rec != nullptr);
    CHECK(temp_rec->body.empty());
    CHECK_EQ(temp_rec->line_ending, LineEnding::Crlf);
    CHECK_EQ(temp_rec->content_revision, std::uint64_t{1});

    CHECK(store.update_body(bom_id, null_sv));
    const NoteRecord* bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK(bom_rec->body.empty());
    CHECK_EQ(bom_rec->line_ending, LineEnding::Crlf);
    CHECK_EQ(bom_rec->content_revision, std::uint64_t{1});
    CHECK(bom_rec->has_utf8_bom);

    CHECK(store.apply_external_reload(bom_id, null_sv));
    bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK(bom_rec->body.empty());
    CHECK_EQ(bom_rec->line_ending, LineEnding::Crlf);
    CHECK_EQ(bom_rec->content_revision, std::uint64_t{2});
    CHECK(!bom_rec->has_utf8_bom);
    CHECK(bom_rec->sync == SyncFlags{});

    // 2. BOM-only 3-byte payload "\xEF\xBB\xBF".
    const auto bom_only = store.open_note("C:\\Docs\\bom_only.md", "", "\xEF\xBB\xBF");
    REQUIRE(bom_only.ok);
    const NoteRecord* bom_only_rec = store.find(bom_only.note_id);
    REQUIRE(bom_only_rec != nullptr);
    CHECK(bom_only_rec->has_utf8_bom);
    CHECK(bom_only_rec->body.empty());
    CHECK_EQ(bom_only_rec->line_ending, LineEnding::Crlf);

    CHECK(store.apply_external_reload(bom_id, "\xEF\xBB\xBF"));
    bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK(bom_rec->has_utf8_bom);
    CHECK(bom_rec->body.empty());
    CHECK_EQ(bom_rec->line_ending, LineEnding::Crlf);

    // 3. Bare-CR & Mixed line endings + reset + Temporary reload rejection.
    CHECK(store.update_body(bom_id, "a\rb"));
    bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK_EQ(bom_rec->line_ending, LineEnding::Mixed);

    CHECK(store.update_body(bom_id, "a\r\nb\n"));
    bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK_EQ(bom_rec->line_ending, LineEnding::Mixed);

    CHECK(store.update_body(bom_id, ""));
    bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK_EQ(bom_rec->line_ending, LineEnding::Crlf);

    CHECK(!store.apply_external_reload(temp_id, "ignored"));
    temp_rec = store.find(temp_id);
    REQUIRE(temp_rec != nullptr);
    CHECK(temp_rec->body.empty());
    CHECK_EQ(temp_rec->content_revision, std::uint64_t{1});

    // 4. Adversarial Untitled titles, Temporary .txt rename, and BOM-stripped rename.
    NoteStore untitled_store;
    const NoteId tid = untitled_store.create_temporary_note();
    REQUIRE(tid != kInvalidNoteId);

    const std::string_view non_matching_titles[] = {
        "Untitled 0.md",
        "Untitled 01.md",
        "Untitled .md",
        "Untitled 1.txt",
        "Untitled -1.md",
        "Untitled 1.md ",
        "Untitled 99999999999999999999999999.md",
        "notes.txt",
    };

    for (const auto candidate : non_matching_titles) {
        CHECK(untitled_store.rename_temporary_note(tid, candidate));
        const NoteId probe = untitled_store.create_temporary_note();
        const NoteRecord* probe_rec = untitled_store.find(probe);
        REQUIRE(probe_rec != nullptr);
        CHECK_EQ(probe_rec->title, std::string("Untitled 1.md"));
        CHECK(untitled_store.delete_temporary_note(probe));
    }

    const auto txt_fmt = untitled_store.effective_format(tid);
    REQUIRE(txt_fmt.has_value());
    CHECK_EQ(*txt_fmt, NoteFormat::Markdown);

    CHECK(untitled_store.rename_temporary_note(tid, "UNTITLED 1.MD"));
    const NoteId probe2 = untitled_store.create_temporary_note();
    const NoteRecord* probe2_rec = untitled_store.find(probe2);
    REQUIRE(probe2_rec != nullptr);
    CHECK_EQ(probe2_rec->title, std::string("Untitled 2.md"));
    CHECK(untitled_store.delete_temporary_note(probe2));

    CHECK(!untitled_store.rename_temporary_note(tid, "\xEF\xBB\xBF\xC2\xA0  "));
    CHECK(untitled_store.rename_temporary_note(tid, "\xEF\xBB\xBFTitle.md"));
    const NoteRecord* tid_rec = untitled_store.find(tid);
    REQUIRE(tid_rec != nullptr);
    CHECK_EQ(tid_rec->title, std::string("Title.md"));
}

TEST(NoteStore, CommitSaveAsAliasedTargetPathAndTempPromotionToDirtyOpened) {
    NoteStore store;

    // Non-SSO path (> 24 chars) to exercise heap buffer lifetime across notes_.erase(collision_it).
    const std::string long_path =
        "C:\\Users\\PinNotesDeveloper\\Documents\\Projects\\LongTargetFileName_2026.md";
    const auto opened = store.open_note(long_path, "", "# Old Target\r\n");
    REQUIRE(opened.ok);
    CHECK(store.update_body(opened.note_id, "# Dirty Target\r\n"));
    CHECK(store.has_dirty_opened_notes());

    const NoteId temp_id = store.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);
    CHECK_EQ(store.find(temp_id)->title, std::string("Untitled 1.md"));
    CHECK(store.update_body(temp_id, "# Promoted Body\n"));

    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });

    const auto collision = store.preview_save_as_collision(temp_id, long_path);
    REQUIRE(collision.has_value());
    CHECK_EQ(*collision, opened.note_id);

    const NoteRecord* target_rec = store.find(*collision);
    REQUIRE(target_rec != nullptr);

    // Pass string_views directly aliasing the soon-to-be-erased target record's heap buffers.
    const auto res =
        store.commit_save_as(temp_id, target_rec->display_path, target_rec->canonical_key);
    CHECK(res.ok);
    CHECK_EQ(res.surviving_id, temp_id);
    CHECK_EQ(res.evicted_id, opened.note_id);
    CHECK(!res.format_changed);
    CHECK_EQ(res.obsolete_temp_file_id, temp_id);
    CHECK(!store.has_dirty_opened_notes());
    CHECK(store.find(opened.note_id) == nullptr);

    const NoteRecord* promoted = store.find(temp_id);
    REQUIRE(promoted != nullptr);
    CHECK_EQ(promoted->kind, NoteKind::Opened);
    CHECK_EQ(promoted->display_path, long_path);
    CHECK_EQ(promoted->title, std::string("LongTargetFileName_2026.md"));
    CHECK_EQ(promoted->canonical_key, canonicalize_windows_path_key_utf8(long_path));
    CHECK(promoted->sync == SyncFlags{});

    REQUIRE(events.size() == std::size_t{2});
    CHECK_EQ(events[0].kind, NoteEventKind::NoteClosed);
    CHECK_EQ(events[0].note_id, opened.note_id);
    CHECK_EQ(events[1].kind, NoteEventKind::NoteMetadataChanged);
    CHECK_EQ(events[1].note_id, temp_id);

    // "Untitled 1.md" slot recycled cleanly after promotion.
    const NoteId next_temp = store.create_temporary_note();
    REQUIRE(store.find(next_temp) != nullptr);
    CHECK_EQ(store.find(next_temp)->title, std::string("Untitled 1.md"));
}

TEST(NoteStore, DoubleBomCanonicalKeyDedupAndCompactListenersDestructorReentrancy) {
    // 1. Double-BOM path/key must deduplicate idempotently and remain findable by canonical_key.
    NoteStore store;
    const std::string double_bom_path = "\xEF\xBB\xBF\xEF\xBB\xBF" "C:\\Docs\\DoubleBom.md";
    const auto first = store.open_note(double_bom_path, "", "# First\n");
    REQUIRE(first.ok);
    CHECK(!first.already_open);

    const NoteRecord* rec = store.find(first.note_id);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->display_path, std::string("C:\\Docs\\DoubleBom.md"));
    CHECK_EQ(rec->canonical_key, std::string("c:\\docs\\doublebom.md"));
    CHECK(store.find_by_canonical_key(rec->canonical_key) == rec);
    CHECK(store.find_by_canonical_key(double_bom_path) == rec);

    const auto second = store.open_note(double_bom_path, "", "# Duplicate\n");
    CHECK(second.ok);
    CHECK(second.already_open);
    CHECK_EQ(second.note_id, first.note_id);
    CHECK_EQ(store.notes().size(), std::size_t{1});

    // 2. Callback destructor mutating listeners_ during compact_listeners() must be UB-free.
    NoteStore bus_store;
    SubscriptionId doomed_id = kInvalidSubscriptionId;
    SubscriptionId sibling_to_unsub = kInvalidSubscriptionId;
    SubscriptionId survivor_id = kInvalidSubscriptionId;
    SubscriptionId added_in_dtor_id = kInvalidSubscriptionId;
    int sibling_calls = 0;
    int survivor_calls = 0;
    int added_in_dtor_calls = 0;
    bool dtor_ran = false;

    struct ReentrantGuard {
        NoteStore* store = nullptr;
        SubscriptionId* sibling_id = nullptr;
        SubscriptionId* added_id = nullptr;
        int* added_calls = nullptr;
        bool* ran = nullptr;
        ~ReentrantGuard() {
            if (store != nullptr && ran != nullptr) {
                *ran = true;
                store->unsubscribe(*sibling_id);
                *added_id = store->subscribe([calls = added_calls](const NoteEvent&) { ++(*calls); });
            }
        }
    };

    auto guard = std::make_shared<ReentrantGuard>();
    guard->store = &bus_store;
    guard->sibling_id = &sibling_to_unsub;
    guard->added_id = &added_in_dtor_id;
    guard->added_calls = &added_in_dtor_calls;
    guard->ran = &dtor_ran;

    doomed_id = bus_store.subscribe([&bus_store, &doomed_id, owned_guard = std::move(guard)](
                                        const NoteEvent&) {
        bus_store.unsubscribe(doomed_id);
    });
    sibling_to_unsub = bus_store.subscribe([&](const NoteEvent&) { ++sibling_calls; });
    survivor_id = bus_store.subscribe([&](const NoteEvent&) { ++survivor_calls; });

    REQUIRE(doomed_id != kInvalidSubscriptionId);
    REQUIRE(sibling_to_unsub != kInvalidSubscriptionId);
    REQUIRE(survivor_id != kInvalidSubscriptionId);

    // Wave 1: doomed unsubscribes itself; sibling & survivor run; on unwind compact_listeners()
    // destroys guard -> unsubscribes sibling_to_unsub and subscribes added_in_dtor_id safely.
    const NoteId n1 = bus_store.create_temporary_note();
    REQUIRE(n1 != kInvalidNoteId);
    CHECK(dtor_ran);
    CHECK_EQ(sibling_calls, 1);
    CHECK_EQ(survivor_calls, 1);
    CHECK_EQ(added_in_dtor_calls, 0);
    CHECK(added_in_dtor_id != kInvalidSubscriptionId);

    // Wave 2: survivor and added_in_dtor_id fire once each; unsubscribed sibling does not fire.
    CHECK(bus_store.rename_temporary_note(n1, "AfterCompaction.md"));
    CHECK_EQ(sibling_calls, 1);
    CHECK_EQ(survivor_calls, 2);
    CHECK_EQ(added_in_dtor_calls, 1);
}

TEST(NoteStore, MarkSavedOpenedOnlyAndRestoreSessionTempPathResilience) {
    NoteStore store;
    const NoteId temp_id = store.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);

    std::size_t events = 0;
    store.subscribe([&](const NoteEvent&) { ++events; });

    CHECK(!store.mark_saved(temp_id));
    CHECK(!store.mark_saved(kInvalidNoteId));
    CHECK(!store.mark_saved(NoteId{9999}));
    CHECK_EQ(events, std::size_t{0});

    // restore_session must keep valid Temporary notes even if unused path fields have bad UTF-8.
    NoteRecord polluted_temp;
    polluted_temp.id = NoteId{4};
    polluted_temp.kind = NoteKind::Temporary;
    polluted_temp.title = "KeepMe.md";
    polluted_temp.body = "valid body\n";
    polluted_temp.display_path = "ignored\xFFpath";
    polluted_temp.canonical_key = "ignored\x80key";

    store.restore_session(NoteId{1}, {polluted_temp});
    const NoteRecord* kept = store.find(NoteId{4});
    REQUIRE(kept != nullptr);
    CHECK_EQ(kept->title, std::string("KeepMe.md"));
    CHECK_EQ(kept->body, std::string("valid body\n"));
    CHECK(kept->display_path.empty());
    CHECK(kept->canonical_key.empty());
}

TEST(NoteStore, OpenNoteUnderUint64MaxExhaustionAndRestoreSessionRecovery) {
    constexpr NoteId kMax = std::numeric_limits<NoteId>::max();

    NoteStore store;
    NoteRecord max_opened;
    max_opened.id = kMax;
    max_opened.kind = NoteKind::Opened;
    max_opened.display_path = "C:\\Docs\\Existing.md";
    max_opened.body = "# Existing\n";

    store.restore_session(NoteId{1}, {max_opened});
    CHECK_EQ(store.next_note_id(), kMax);

    std::size_t events = 0;
    store.subscribe([&](const NoteEvent&) { ++events; });

    // New path fails cleanly under exhaustion without emitting events or inserting zombies.
    const auto failed_new = store.open_note("C:\\Docs\\NewFile.md", "", "# New\n");
    CHECK(!failed_new.ok);
    CHECK_EQ(failed_new.note_id, kInvalidNoteId);
    CHECK(!failed_new.already_open);
    CHECK_EQ(store.notes().size(), std::size_t{1});
    CHECK_EQ(events, std::size_t{0});

    // Existing path still deduplicates cleanly even when NoteId space is exhausted.
    const auto dedup = store.open_note("c:/docs/existing.md", "", "# Ignored\n");
    CHECK(dedup.ok);
    CHECK(dedup.already_open);
    CHECK_EQ(dedup.note_id, kMax);
    CHECK_EQ(events, std::size_t{0});

    // Subsequent restore_session clears exhaustion cleanly.
    store.restore_session(NoteId{1}, {make_temp_record(NoteId{1}, "Recovered.md")});
    CHECK_EQ(store.next_note_id(), NoteId{2});
    const NoteId fresh_id = store.create_temporary_note();
    CHECK_EQ(fresh_id, NoteId{2});
}
