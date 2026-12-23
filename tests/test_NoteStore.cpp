#include "TestFramework.hpp"
#include "core/NoteStore.hpp"

#include <string>
#include <vector>

using namespace pin_notes::core;

TEST(NoteStore, DefaultConstructionAndFirstLaunchDefault) {
    NoteStore store;
    CHECK_EQ(store.next_note_id(), NoteId{1});
    CHECK(store.notes().empty());
    CHECK(!store.has_dirty_opened_notes());
    CHECK(store.find(1) == nullptr);
    CHECK(!store.effective_format(1).has_value());

    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });

    const NoteId first_id = store.create_first_launch_default();
    CHECK_EQ(first_id, NoteId{1});
    CHECK_EQ(store.next_note_id(), NoteId{2});
    CHECK_EQ(store.notes().size(), std::size_t{1});

    const NoteRecord* rec = store.find(first_id);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->id, NoteId{1});
    CHECK_EQ(rec->kind, NoteKind::Temporary);
    CHECK_EQ(rec->title, std::string("Untitled 1.md"));
    CHECK(rec->body.empty());
    CHECK(!rec->has_utf8_bom);
    CHECK_EQ(rec->line_ending, LineEnding::Crlf);
    CHECK(rec->sync == SyncFlags{});
    CHECK_EQ(rec->content_revision, std::uint64_t{0});

    const auto fmt = store.effective_format(first_id);
    REQUIRE(fmt.has_value());
    CHECK_EQ(*fmt, NoteFormat::Markdown);

    REQUIRE(events.size() == 1);
    CHECK_EQ(events[0].kind, NoteEventKind::NoteAdded);
    CHECK_EQ(events[0].note_id, NoteId{1});
}

TEST(NoteStore, RestoreSessionPreservesIdsAndClampsMonotonicNextId) {
    NoteStore store;

    NoteRecord temp_a;
    temp_a.id = 2;
    temp_a.kind = NoteKind::Temporary;
    temp_a.title = "Untitled 1.md";
    temp_a.body = "hello\nworld\n";

    NoteRecord temp_b;
    temp_b.id = 7;
    temp_b.kind = NoteKind::Temporary;
    temp_b.title = "Scratch.md";
    temp_b.body = "\xEF\xBB\xBF# With BOM\r\n";

    NoteRecord opened_txt;
    opened_txt.id = 10;
    opened_txt.kind = NoteKind::Opened;
    opened_txt.display_path = "C:\\Docs\\Notes.TXT";
    opened_txt.body = "plain text";

    NoteRecord invalid_utf8;
    invalid_utf8.id = 12;
    invalid_utf8.kind = NoteKind::Opened;
    invalid_utf8.display_path = "C:\\Docs\\bad.md";
    invalid_utf8.body = "bad\xFF" "bytes";

    // Snapshot next_note_id (4) is lower than max loaded ID (10) -> clamps to 11.
    store.restore_session(4, {temp_a, temp_b, opened_txt, invalid_utf8});

    CHECK_EQ(store.notes().size(), std::size_t{3});
    CHECK_EQ(store.next_note_id(), NoteId{11});
    CHECK(store.find(12) == nullptr);

    const NoteRecord* r2 = store.find(2);
    REQUIRE(r2 != nullptr);
    CHECK_EQ(r2->line_ending, LineEnding::Lf);

    const NoteRecord* r7 = store.find(7);
    REQUIRE(r7 != nullptr);
    CHECK(r7->has_utf8_bom);
    CHECK_EQ(r7->body, std::string("# With BOM\r\n"));

    const NoteRecord* r10 = store.find(10);
    REQUIRE(r10 != nullptr);
    CHECK_EQ(r10->title, std::string("Notes.TXT"));
    CHECK_EQ(r10->canonical_key, std::string("c:\\docs\\notes.txt"));
    CHECK(store.find_by_canonical_key("C:/Docs/notes.txt") == r10);
    const auto fmt10 = store.effective_format(10);
    REQUIRE(fmt10.has_value());
    CHECK_EQ(*fmt10, NoteFormat::PlainText);

    // Snapshot next_note_id (50) higher than max loaded ID -> preserves 50.
    store.restore_session(50, {temp_a});
    CHECK_EQ(store.next_note_id(), NoteId{50});
    const NoteId next_id = store.create_temporary_note();
    CHECK_EQ(next_id, NoteId{50});
    CHECK_EQ(store.next_note_id(), NoteId{51});
}

TEST(NoteStore, TemporaryNotesUntitledReuseRenameAndDelete) {
    NoteStore store;
    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });

    const NoteId id1 = store.create_temporary_note();
    const NoteId id2 = store.create_temporary_note();
    const NoteId id3 = store.create_temporary_note();
    CHECK_EQ(id1, NoteId{1});
    CHECK_EQ(id2, NoteId{2});
    CHECK_EQ(id3, NoteId{3});
    REQUIRE(store.find(id1) != nullptr);
    REQUIRE(store.find(id2) != nullptr);
    REQUIRE(store.find(id3) != nullptr);
    CHECK_EQ(store.find(id1)->title, std::string("Untitled 1.md"));
    CHECK_EQ(store.find(id2)->title, std::string("Untitled 2.md"));
    CHECK_EQ(store.find(id3)->title, std::string("Untitled 3.md"));

    // Deleting Untitled 2.md frees index 2, while NoteId remains strictly monotonic (4).
    CHECK(store.delete_temporary_note(id2));
    CHECK(store.find(id2) == nullptr);
    CHECK(!store.delete_temporary_note(id2));

    const NoteId id4 = store.create_temporary_note();
    CHECK_EQ(id4, NoteId{4});
    REQUIRE(store.find(id4) != nullptr);
    CHECK_EQ(store.find(id4)->title, std::string("Untitled 2.md"));

    // Renaming Untitled 1.md frees index 1.
    CHECK(store.rename_temporary_note(id1, "Daily Plan.md"));
    CHECK_EQ(store.find(id1)->title, std::string("Daily Plan.md"));

    const NoteId id5 = store.create_temporary_note();
    CHECK_EQ(id5, NoteId{5});
    REQUIRE(store.find(id5) != nullptr);
    CHECK_EQ(store.find(id5)->title, std::string("Untitled 1.md"));

    // Reject blank/whitespace/invalid UTF-8 renames without mutating or emitting.
    const std::size_t events_before = events.size();
    CHECK(!store.rename_temporary_note(id1, ""));
    CHECK(!store.rename_temporary_note(id1, "   \t\r\n"));
    CHECK(!store.rename_temporary_note(id1, "\xC2\xA0"));
    CHECK(!store.rename_temporary_note(id1, "bad\xFF"));
    CHECK_EQ(store.find(id1)->title, std::string("Daily Plan.md"));
    CHECK_EQ(events.size(), events_before);

    // Reject rename/delete on Opened notes.
    const auto opened = store.open_note("C:\\Docs\\todo.md", "", "# Todo\r\n");
    REQUIRE(opened.ok);
    const std::size_t events_after_open = events.size();
    CHECK(!store.rename_temporary_note(opened.note_id, "Other.md"));
    CHECK(!store.delete_temporary_note(opened.note_id));
    REQUIRE(store.find(opened.note_id) != nullptr);
    CHECK_EQ(store.find(opened.note_id)->title, std::string("todo.md"));
    CHECK_EQ(events.size(), events_after_open);
}

TEST(NoteStore, OpenedNotesValidationDeduplicationAndCloseSafety) {
    NoteStore store;
    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });

    // Reject invalid UTF-8 cleanly without mutating store or advancing next_note_id.
    const auto bad1 = store.open_note("C:\\Docs\\bad.md", "", "hello\xFF");
    CHECK(!bad1.ok);
    CHECK_EQ(bad1.note_id, kInvalidNoteId);
    CHECK(!bad1.already_open);
    CHECK(store.notes().empty());
    CHECK_EQ(store.next_note_id(), NoteId{1});
    CHECK(events.empty());

    const auto bad2 = store.open_note("C:\\Docs\\surrogate.md", "", "\xED\xA0\x80");
    CHECK(!bad2.ok);
    CHECK(store.notes().empty());

    // Valid open with UTF-8 BOM and LF line endings; canonical key derived when empty.
    const auto res1 = store.open_note("C:/Users/Test/../Notes/./Todo.MD", "", "\xEF\xBB\xBF# Todo\n- [ ] item\n");
    REQUIRE(res1.ok);
    CHECK(!res1.already_open);
    CHECK_EQ(res1.note_id, NoteId{1});

    const NoteRecord* rec = store.find(res1.note_id);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->kind, NoteKind::Opened);
    CHECK_EQ(rec->title, std::string("Todo.MD"));
    CHECK_EQ(rec->canonical_key, std::string("c:\\users\\notes\\todo.md"));
    CHECK(rec->has_utf8_bom);
    CHECK_EQ(rec->body, std::string("# Todo\n- [ ] item\n"));
    CHECK_EQ(rec->line_ending, LineEnding::Lf);
    CHECK(rec->sync == SyncFlags{});
    REQUIRE(events.size() == 1);
    CHECK_EQ(events[0].kind, NoteEventKind::NoteAdded);

    // Deduplication by canonical_key: must return existing_id, already_open=true, no overwrite, no event.
    const auto dup = store.open_note("c:\\users\\notes\\todo.md", "", "DIFFERENT CONTENT");
    CHECK(dup.ok);
    CHECK(dup.already_open);
    CHECK_EQ(dup.note_id, res1.note_id);
    CHECK_EQ(store.notes().size(), std::size_t{1});
    CHECK_EQ(store.find(res1.note_id)->body, std::string("# Todo\n- [ ] item\n"));
    CHECK_EQ(events.size(), std::size_t{1});

    // Close safety: Temporary note cannot be closed via close_opened_note.
    const NoteId temp_id = store.create_temporary_note();
    CHECK(!store.close_opened_note(temp_id));
    CHECK(store.find(temp_id) != nullptr);

    // Opened note closes cleanly and emits NoteClosed.
    CHECK(store.close_opened_note(res1.note_id));
    CHECK(store.find(res1.note_id) == nullptr);
    CHECK(store.find_by_canonical_key("c:\\users\\notes\\todo.md") == nullptr);
    CHECK(!store.close_opened_note(res1.note_id));
    CHECK_EQ(events.back().kind, NoteEventKind::NoteClosed);
    CHECK_EQ(events.back().note_id, res1.note_id);
}

TEST(NoteStore, BodyUpdatesSyncFlagsAndExternalReload) {
    NoteStore store;
    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });

    const NoteId temp_id = store.create_temporary_note();
    const auto opened = store.open_note("C:\\Docs\\work.md", "", "line1\r\nline2\r\n");
    REQUIRE(opened.ok);
    const NoteId open_id = opened.note_id;

    // Temporary note body update keeps dirty == false (never blocks Quit).
    CHECK(store.update_body(temp_id, "temp line\nline 2\n"));
    const NoteRecord* temp_rec = store.find(temp_id);
    REQUIRE(temp_rec != nullptr);
    CHECK_EQ(temp_rec->body, std::string("temp line\nline 2\n"));
    CHECK_EQ(temp_rec->line_ending, LineEnding::Lf);
    CHECK_EQ(temp_rec->content_revision, std::uint64_t{1});
    CHECK(!temp_rec->sync.dirty);
    CHECK(!store.has_dirty_opened_notes());
    CHECK_EQ(events.back().kind, NoteEventKind::NoteContentChanged);

    // Invalid UTF-8 update rejected cleanly without mutating.
    const std::size_t events_before_bad = events.size();
    CHECK(!store.update_body(open_id, "corrupt\x80utf8"));
    CHECK_EQ(store.find(open_id)->body, std::string("line1\r\nline2\r\n"));
    CHECK_EQ(store.find(open_id)->content_revision, std::uint64_t{0});
    CHECK(!store.has_dirty_opened_notes());
    CHECK_EQ(events.size(), events_before_bad);

    // Valid Opened note update sets dirty = true and increments content_revision.
    CHECK(store.update_body(open_id, "edited\nsecond\n"));
    const NoteRecord* open_rec = store.find(open_id);
    REQUIRE(open_rec != nullptr);
    CHECK_EQ(open_rec->line_ending, LineEnding::Lf);
    CHECK_EQ(open_rec->content_revision, std::uint64_t{1});
    CHECK(open_rec->sync.dirty);
    CHECK(store.has_dirty_opened_notes());
    CHECK_EQ(events.back().kind, NoteEventKind::NoteContentChanged);

    // Orthogonal SyncFlags: Dirty + Missing, then Clear Missing -> Dirty + external_change_pending.
    CHECK(store.mark_missing(open_id));
    CHECK(store.find(open_id)->sync.dirty);
    CHECK(store.find(open_id)->sync.missing);
    CHECK(!store.find(open_id)->sync.external_change_pending);
    CHECK_EQ(events.back().kind, NoteEventKind::NoteSyncChanged);

    CHECK(store.clear_missing_and_mark_conflict(open_id));
    CHECK(store.find(open_id)->sync.dirty);
    CHECK(!store.find(open_id)->sync.missing);
    CHECK(store.find(open_id)->sync.external_change_pending);
    CHECK_EQ(events.back().kind, NoteEventKind::NoteSyncChanged);

    // mark_saved clears all sync flags.
    CHECK(store.mark_saved(open_id));
    CHECK(store.find(open_id)->sync == SyncFlags{});
    CHECK(!store.has_dirty_opened_notes());
    CHECK_EQ(events.back().kind, NoteEventKind::NoteSyncChanged);

    // mark_external_change_pending + external reload (reject invalid UTF-8, accept valid BOM+CRLF).
    CHECK(store.update_body(open_id, "unsaved"));
    CHECK(store.mark_external_change_pending(open_id));
    CHECK(store.find(open_id)->sync.dirty);
    CHECK(store.find(open_id)->sync.external_change_pending);

    CHECK(!store.apply_external_reload(open_id, "bad\xFF"));
    CHECK_EQ(store.find(open_id)->body, std::string("unsaved"));
    CHECK(store.find(open_id)->sync.dirty);

    CHECK(store.apply_external_reload(open_id, "\xEF\xBB\xBFreloaded\r\nfrom disk\r\n"));
    open_rec = store.find(open_id);
    REQUIRE(open_rec != nullptr);
    CHECK(open_rec->has_utf8_bom);
    CHECK_EQ(open_rec->body, std::string("reloaded\r\nfrom disk\r\n"));
    CHECK_EQ(open_rec->line_ending, LineEnding::Crlf);
    CHECK(open_rec->sync == SyncFlags{});
    CHECK_EQ(open_rec->content_revision, std::uint64_t{3});
    CHECK_EQ(events.back().kind, NoteEventKind::NoteReloaded);
}

TEST(NoteStore, TwoPhaseSaveAsPromoteRebindAndCollisionEviction) {
    NoteStore store;
    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });

    const NoteId temp_id = store.create_temporary_note();
    CHECK(store.update_body(temp_id, "# Draft\r\n"));

    // Promote Temporary -> Opened (.txt): format changes Markdown -> PlainText, obsolete temp file reported.
    CHECK(!store.preview_save_as_collision(temp_id, "c:\\docs\\promoted.txt").has_value());
    const auto promote_res = store.commit_save_as(temp_id, "C:\\Docs\\promoted.txt", "");
    CHECK(promote_res.ok);
    CHECK_EQ(promote_res.surviving_id, temp_id);
    CHECK_EQ(promote_res.evicted_id, kInvalidNoteId);
    CHECK(promote_res.format_changed);
    CHECK_EQ(promote_res.obsolete_temp_file_id, temp_id);

    const NoteRecord* promoted = store.find(temp_id);
    REQUIRE(promoted != nullptr);
    CHECK_EQ(promoted->kind, NoteKind::Opened);
    CHECK_EQ(promoted->title, std::string("promoted.txt"));
    CHECK_EQ(promoted->display_path, std::string("C:\\Docs\\promoted.txt"));
    CHECK_EQ(promoted->canonical_key, std::string("c:\\docs\\promoted.txt"));
    CHECK(promoted->sync == SyncFlags{});
    const auto fmt = store.effective_format(temp_id);
    REQUIRE(fmt.has_value());
    CHECK_EQ(*fmt, NoteFormat::PlainText);
    CHECK_EQ(events.back().kind, NoteEventKind::NoteMetadataChanged);
    CHECK_EQ(events.back().note_id, temp_id);

    // Self-path preview must NOT report collision.
    CHECK(!store.preview_save_as_collision(temp_id, "C:/DOCS/PROMOTED.TXT").has_value());

    // Open a second note and Save As onto the first note's path -> collision detected & evicted!
    const auto second = store.open_note("C:\\Docs\\second.md", "", "# Second\r\n");
    REQUIRE(second.ok);
    CHECK(store.update_body(second.note_id, "# Second edited\r\n"));

    const auto collision = store.preview_save_as_collision(second.note_id, "C:/docs/PROMOTED.txt");
    REQUIRE(collision.has_value());
    CHECK_EQ(*collision, temp_id);

    events.clear();
    const auto rebind_res = store.commit_save_as(second.note_id, "C:\\Docs\\promoted.txt", "");
    CHECK(rebind_res.ok);
    CHECK_EQ(rebind_res.surviving_id, second.note_id);
    CHECK_EQ(rebind_res.evicted_id, temp_id);
    CHECK(rebind_res.format_changed);  // .md -> .txt
    CHECK_EQ(rebind_res.obsolete_temp_file_id, kInvalidNoteId);

    CHECK(store.find(temp_id) == nullptr);
    REQUIRE(store.find(second.note_id) != nullptr);
    CHECK(store.find(second.note_id)->sync == SyncFlags{});
    CHECK(store.find_by_canonical_key("c:\\docs\\promoted.txt") == store.find(second.note_id));

    // Must emit NoteClosed(evicted_id) first, then NoteMetadataChanged(surviving_id).
    REQUIRE(events.size() == 2);
    CHECK_EQ(events[0].kind, NoteEventKind::NoteClosed);
    CHECK_EQ(events[0].note_id, temp_id);
    CHECK_EQ(events[1].kind, NoteEventKind::NoteMetadataChanged);
    CHECK_EQ(events[1].note_id, second.note_id);
}

TEST(NoteStore, ToggleCheckboxPoliciesAndRejections) {
    NoteStore store;
    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });

    // 1. Temporary note -> PersistTempNote
    const NoteId temp_id = store.create_temporary_note();
    CHECK(store.update_body(temp_id, "- [ ] buy milk\r\n"));
    const std::uint64_t temp_rev = store.find(temp_id)->content_revision;

    // Stale revision rejected
    const auto stale = store.toggle_checkbox(temp_id, temp_rev + 1, 3);
    CHECK(!stale.patched);
    CHECK_EQ(stale.action, CheckboxWriteAction::None);
    CHECK_EQ(store.find(temp_id)->body, std::string("- [ ] buy milk\r\n"));

    // Invalid offset rejected
    const auto bad_off = store.toggle_checkbox(temp_id, temp_rev, 0);
    CHECK(!bad_off.patched);
    CHECK_EQ(store.find(temp_id)->content_revision, temp_rev);

    // Valid toggle on Temporary note
    const auto temp_res = store.toggle_checkbox(temp_id, temp_rev, 3);
    CHECK(temp_res.patched);
    CHECK_EQ(temp_res.action, CheckboxWriteAction::PersistTempNote);
    CHECK_EQ(store.find(temp_id)->body, std::string("- [x] buy milk\r\n"));
    CHECK_EQ(store.find(temp_id)->content_revision, temp_rev + 1);
    CHECK(!store.find(temp_id)->sync.dirty);
    CHECK_EQ(events.back().kind, NoteEventKind::NoteContentChanged);

    // 2. PlainText (.txt) Opened note rejected
    const auto txt = store.open_note("C:\\Docs\\plain.txt", "", "- [ ] not markdown\r\n");
    REQUIRE(txt.ok);
    const auto txt_res = store.toggle_checkbox(txt.note_id, 0, 3);
    CHECK(!txt_res.patched);
    CHECK_EQ(txt_res.action, CheckboxWriteAction::None);
    CHECK_EQ(store.find(txt.note_id)->body, std::string("- [ ] not markdown\r\n"));

    // 3. Opened & Clean -> WriteOpenedNoteToDisk
    const auto md = store.open_note("C:\\Docs\\tasks.md", "", "- [ ] task 1\n- [x] task 2\n");
    REQUIRE(md.ok);
    const auto clean_res = store.toggle_checkbox(md.note_id, 0, 3);
    CHECK(clean_res.patched);
    CHECK_EQ(clean_res.action, CheckboxWriteAction::WriteOpenedNoteToDisk);
    CHECK_EQ(store.find(md.note_id)->body, std::string("- [x] task 1\n- [x] task 2\n"));
    CHECK(!store.find(md.note_id)->sync.dirty);
    CHECK_EQ(store.find(md.note_id)->content_revision, std::uint64_t{1});

    // 4. Opened & Missing (even if !dirty) -> transitions to Dirty + Missing, Action::None
    CHECK(store.mark_missing(md.note_id));
    const auto missing_res = store.toggle_checkbox(md.note_id, 1, 3);
    CHECK(missing_res.patched);
    CHECK_EQ(missing_res.action, CheckboxWriteAction::None);
    CHECK_EQ(store.find(md.note_id)->body, std::string("- [ ] task 1\n- [x] task 2\n"));
    CHECK(store.find(md.note_id)->sync.dirty);
    CHECK(store.find(md.note_id)->sync.missing);
    CHECK_EQ(store.find(md.note_id)->content_revision, std::uint64_t{2});

    // 5. Opened & Dirty -> patches in-memory only, Action::None
    CHECK(store.mark_saved(md.note_id));
    CHECK(store.update_body(md.note_id, "- [ ] dirty task\n"));
    const std::uint64_t dirty_rev = store.find(md.note_id)->content_revision;
    const auto dirty_res = store.toggle_checkbox(md.note_id, dirty_rev, 3);
    CHECK(dirty_res.patched);
    CHECK_EQ(dirty_res.action, CheckboxWriteAction::None);
    CHECK_EQ(store.find(md.note_id)->body, std::string("- [x] dirty task\n"));
    CHECK(store.find(md.note_id)->sync.dirty);
    CHECK_EQ(store.find(md.note_id)->content_revision, dirty_rev + 1);

    // 6. Unknown ID rejected
    CHECK(!store.toggle_checkbox(9999, 0, 3).patched);
}

TEST(NoteStore, ObserverBusReentrancyAndUnsubscribeSafety) {
    NoteStore store;

    // Null callback returns invalid ID; invalid unsubscribes are safe no-ops.
    CHECK_EQ(store.subscribe(nullptr), kInvalidSubscriptionId);
    store.unsubscribe(kInvalidSubscriptionId);
    store.unsubscribe(9999);

    int sub1_calls = 0;
    int sub2_calls = 0;
    int sub3_calls = 0;
    int late_sub_calls = 0;
    SubscriptionId sub1_id = kInvalidSubscriptionId;
    SubscriptionId sub2_id = kInvalidSubscriptionId;
    SubscriptionId late_sub_id = kInvalidSubscriptionId;

    // sub1 unsubscribes itself AND unsubscribes sub2 mid-dispatch, AND subscribes a new listener!
    sub1_id = store.subscribe([&](const NoteEvent&) {
        ++sub1_calls;
        store.unsubscribe(sub1_id);
        store.unsubscribe(sub2_id);
        late_sub_id = store.subscribe([&](const NoteEvent&) { ++late_sub_calls; });
    });

    // sub2 must NOT be called in this same dispatch wave because sub1 unsubscribed it.
    sub2_id = store.subscribe([&](const NoteEvent&) { ++sub2_calls; });

    // sub3 stays active and triggers a nested mutation on the first event.
    bool did_nested = false;
    const SubscriptionId sub3_id = store.subscribe([&](const NoteEvent& ev) {
        ++sub3_calls;
        if (!did_nested && ev.kind == NoteEventKind::NoteAdded) {
            did_nested = true;
            store.update_body(ev.note_id, "nested edit");
        }
    });

    CHECK(sub1_id != kInvalidSubscriptionId);
    CHECK(sub2_id != kInvalidSubscriptionId);
    CHECK(sub3_id != kInvalidSubscriptionId);

    // Wave 1: NoteAdded -> sub1 fires (unsubscribes sub1 & sub2, adds late_sub), sub2 skipped,
    // sub3 fires and triggers nested NoteContentChanged -> late_sub & sub3 receive nested event.
    const NoteId id = store.create_temporary_note();
    CHECK(id != kInvalidNoteId);

    CHECK_EQ(sub1_calls, 1);
    CHECK_EQ(sub2_calls, 0);
    CHECK_EQ(sub3_calls, 2);      // NoteAdded + nested NoteContentChanged
    CHECK_EQ(late_sub_calls, 1);  // Only nested NoteContentChanged (NOT Wave 1 NoteAdded)
    CHECK(late_sub_id != kInvalidSubscriptionId);

    // Wave 2: only sub3 and late_sub receive this event.
    CHECK(store.rename_temporary_note(id, "After Reentrancy.md"));
    CHECK_EQ(sub1_calls, 1);
    CHECK_EQ(sub2_calls, 0);
    CHECK_EQ(sub3_calls, 3);
    CHECK_EQ(late_sub_calls, 2);

    store.unsubscribe(sub3_id);
    store.unsubscribe(late_sub_id);
    CHECK(store.rename_temporary_note(id, "Silent.md"));
    CHECK_EQ(sub3_calls, 3);
    CHECK_EQ(late_sub_calls, 2);
}
