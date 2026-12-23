#include "TestFramework.hpp"
#include "core/NoteStore.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using namespace pin_notes::core;

TEST(NoteStore, RestoreSessionSanitizesRecordsDeduplicatesAndIsSilent) {
    NoteStore store;

    // Seed pre-existing dirty opened note to verify restore_session clears prior state.
    const auto stale = store.open_note("C:\\Old\\stale.md", "", "old\n");
    REQUIRE(stale.ok);
    CHECK(store.update_body(stale.note_id, "dirty"));
    CHECK(store.has_dirty_opened_notes());

    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });

    NoteRecord rec_invalid_id;
    rec_invalid_id.id = kInvalidNoteId;
    rec_invalid_id.kind = NoteKind::Temporary;
    rec_invalid_id.title = "Bad.md";

    NoteRecord rec_temp_bom_flag;
    rec_temp_bom_flag.id = NoteId{2};
    rec_temp_bom_flag.kind = NoteKind::Temporary;
    rec_temp_bom_flag.title = "Untitled 1.md";
    rec_temp_bom_flag.body = "hi\n";
    rec_temp_bom_flag.has_utf8_bom = true;

    NoteRecord rec_temp_polluted;
    rec_temp_polluted.id = NoteId{3};
    rec_temp_polluted.kind = NoteKind::Temporary;
    rec_temp_polluted.title = "";
    rec_temp_polluted.display_path = "C:\\stale.txt";
    rec_temp_polluted.canonical_key = "c:\\stale.txt";
    rec_temp_polluted.sync = SyncFlags{true, true, true};

    NoteRecord rec_open_first;
    rec_open_first.id = NoteId{5};
    rec_open_first.kind = NoteKind::Opened;
    rec_open_first.display_path = "C:\\Docs\\Note.md";
    rec_open_first.title = "Note.md";
    rec_open_first.body = "first";

    NoteRecord rec_open_dup_id;
    rec_open_dup_id.id = NoteId{5};
    rec_open_dup_id.kind = NoteKind::Opened;
    rec_open_dup_id.display_path = "C:\\Docs\\Other.md";
    rec_open_dup_id.body = "dup id";

    NoteRecord rec_open_dup_key_high;
    rec_open_dup_key_high.id = NoteId{99};
    rec_open_dup_key_high.kind = NoteKind::Opened;
    rec_open_dup_key_high.display_path = "c:/DOCS/note.md";
    rec_open_dup_key_high.body = "dup key";

    NoteRecord rec_open_bad_utf8_high;
    rec_open_bad_utf8_high.id = NoteId{100};
    rec_open_bad_utf8_high.kind = NoteKind::Opened;
    rec_open_bad_utf8_high.display_path = "C:\\Docs\\bad.md";
    rec_open_bad_utf8_high.body = "bad\xFF";

    NoteRecord rec_open_blank_title;
    rec_open_blank_title.id = NoteId{7};
    rec_open_blank_title.kind = NoteKind::Opened;
    rec_open_blank_title.title = "   ";
    rec_open_blank_title.display_path = "C:\\Docs\\Derived.md";
    rec_open_blank_title.body = "ok\n";
    rec_open_blank_title.has_utf8_bom = true;

    NoteRecord rec_open_empty_path;
    rec_open_empty_path.id = NoteId{8};
    rec_open_empty_path.kind = NoteKind::Opened;
    rec_open_empty_path.display_path = "";
    rec_open_empty_path.canonical_key = "";

    store.restore_session(NoteId{4}, {
        rec_invalid_id,
        rec_temp_bom_flag,
        rec_temp_polluted,
        rec_open_first,
        rec_open_dup_id,
        rec_open_dup_key_high,
        rec_open_bad_utf8_high,
        rec_open_blank_title,
        rec_open_empty_path,
    });

    // Silent restore with zero observer churn and prior state cleared.
    CHECK(events.empty());
    CHECK(store.find_by_canonical_key("c:\\old\\stale.md") == nullptr);
    CHECK(!store.has_dirty_opened_notes());

    // Rejected entries absent and high rejected IDs do not inflate next_note_id.
    CHECK(store.find(kInvalidNoteId) == nullptr);
    CHECK(store.find(NoteId{99}) == nullptr);
    CHECK(store.find(NoteId{100}) == nullptr);
    CHECK(store.find(NoteId{8}) == nullptr);
    CHECK(store.find_by_canonical_key("c:\\docs\\other.md") == nullptr);

    CHECK_EQ(store.notes().size(), std::size_t{4});
    CHECK_EQ(store.next_note_id(), NoteId{8});

    const NoteRecord* r2 = store.find(NoteId{2});
    REQUIRE(r2 != nullptr);
    CHECK(r2->has_utf8_bom);

    const NoteRecord* r3 = store.find(NoteId{3});
    REQUIRE(r3 != nullptr);
    CHECK_EQ(r3->title, std::string("Untitled 2.md"));
    CHECK(r3->display_path.empty());
    CHECK(r3->canonical_key.empty());
    CHECK(r3->sync == SyncFlags{});
    const auto fmt3 = store.effective_format(NoteId{3});
    REQUIRE(fmt3.has_value());
    CHECK_EQ(*fmt3, NoteFormat::Markdown);

    const NoteRecord* r5 = store.find(NoteId{5});
    REQUIRE(r5 != nullptr);
    CHECK_EQ(r5->body, std::string("first"));

    const NoteRecord* r7 = store.find(NoteId{7});
    REQUIRE(r7 != nullptr);
    CHECK_EQ(r7->title, std::string("Derived.md"));
    CHECK_EQ(r7->canonical_key, std::string("c:\\docs\\derived.md"));
    CHECK(r7->has_utf8_bom);
    CHECK_EQ(r7->line_ending, LineEnding::Lf);
}

TEST(NoteStore, RestoreSessionBlankTempBeforeExplicitUntitledAndBomBlankTitle) {
    NoteStore store;

    NoteRecord temp_blank_first;
    temp_blank_first.id = NoteId{1};
    temp_blank_first.kind = NoteKind::Temporary;
    temp_blank_first.title = "";
    temp_blank_first.body = "a";

    NoteRecord temp_explicit_u1;
    temp_explicit_u1.id = NoteId{2};
    temp_explicit_u1.kind = NoteKind::Temporary;
    temp_explicit_u1.title = "Untitled 1.md";
    temp_explicit_u1.body = "b";

    NoteRecord temp_bom_blank;
    temp_bom_blank.id = NoteId{3};
    temp_bom_blank.kind = NoteKind::Temporary;
    temp_bom_blank.title = "\xEF\xBB\xBF   ";
    temp_bom_blank.body = "c";

    store.restore_session(NoteId{1}, {temp_blank_first, temp_explicit_u1, temp_bom_blank});
    const NoteId next_id = store.create_temporary_note();

    REQUIRE(store.find(NoteId{1}) != nullptr);
    REQUIRE(store.find(NoteId{2}) != nullptr);
    REQUIRE(store.find(NoteId{3}) != nullptr);
    REQUIRE(store.find(next_id) != nullptr);

    CHECK_EQ(store.find(NoteId{2})->title, std::string("Untitled 1.md"));
    CHECK(store.find(NoteId{1})->title != store.find(NoteId{2})->title);
    CHECK_EQ(store.find(NoteId{1})->title, std::string("Untitled 2.md"));
    CHECK_EQ(store.find(NoteId{3})->title, std::string("Untitled 3.md"));
    CHECK_EQ(store.find(next_id)->title, std::string("Untitled 4.md"));
}

TEST(NoteStore, UpdateBodyReloadAndSyncStateMachinePreserveBomAndOrthogonalFlags) {
    NoteStore store;

    const NoteId temp_id = store.create_temporary_note();
    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });

    // All Opened-only mutations on a Temporary note must reject cleanly with zero side effects.
    CHECK(!store.mark_missing(temp_id));
    CHECK(!store.mark_external_change_pending(temp_id));
    CHECK(!store.clear_missing_and_mark_conflict(temp_id));
    CHECK(!store.set_sync_flags(temp_id, SyncFlags{true, true, true}));
    CHECK(!store.apply_external_reload(temp_id, "overwritten"));

    const NoteRecord* temp_rec = store.find(temp_id);
    REQUIRE(temp_rec != nullptr);
    CHECK(temp_rec->sync == SyncFlags{});
    CHECK(temp_rec->body.empty());
    CHECK_EQ(temp_rec->content_revision, std::uint64_t{0});
    CHECK(events.empty());

    const auto bom_open =
        store.open_note("C:\\Docs\\bom.md", "", "\xEF\xBB\xBF- [ ] a\r\n- [ ] b\r\n");
    REQUIRE(bom_open.ok);
    const NoteId bom_id = bom_open.note_id;

    const auto nobom_open = store.open_note("C:\\Docs\\nobom.md", "", "plain\nline\n");
    REQUIRE(nobom_open.ok);
    const NoteId nobom_id = nobom_open.note_id;

    const NoteRecord* bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK_EQ(join_utf8_bom(bom_rec->body, bom_rec->has_utf8_bom),
             std::string("\xEF\xBB\xBF- [ ] a\r\n- [ ] b\r\n"));

    // Mark clean note missing, then toggle checkbox -> Dirty + Missing, Action::None.
    CHECK(store.mark_missing(bom_id));
    const auto t1 = store.toggle_checkbox(bom_id, std::uint64_t{0}, std::size_t{3});
    CHECK(t1.patched);
    CHECK_EQ(t1.action, CheckboxWriteAction::None);
    bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK((bom_rec->sync == SyncFlags{true, true, false}));
    CHECK_EQ(bom_rec->content_revision, std::uint64_t{1});
    CHECK(store.has_dirty_opened_notes());

    // update_body strips leading BOM while preserving each note's original has_utf8_bom flag.
    CHECK(store.update_body(bom_id, "\xEF\xBB\xBF- [x] a\n- [ ] b\n"));
    CHECK(store.update_body(nobom_id, "\xEF\xBB\xBF" "edited\r\nline\r\n"));

    bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK_EQ(bom_rec->body, std::string("- [x] a\n- [ ] b\n"));
    CHECK(bom_rec->has_utf8_bom);
    CHECK_EQ(bom_rec->line_ending, LineEnding::Lf);
    CHECK((bom_rec->sync == SyncFlags{true, true, false}));
    CHECK_EQ(bom_rec->content_revision, std::uint64_t{2});

    const NoteRecord* nobom_rec = store.find(nobom_id);
    REQUIRE(nobom_rec != nullptr);
    CHECK_EQ(nobom_rec->body, std::string("edited\r\nline\r\n"));
    CHECK(!nobom_rec->has_utf8_bom);
    CHECK_EQ(nobom_rec->line_ending, LineEnding::Crlf);

    // Dirty + conflict: stale revision rejected, valid toggle at offset 11 preserves conflict flag.
    CHECK(store.set_sync_flags(bom_id, SyncFlags{true, false, true}));
    const auto stale_toggle = store.toggle_checkbox(bom_id, std::uint64_t{1}, std::size_t{11});
    CHECK(!stale_toggle.patched);
    CHECK_EQ(stale_toggle.action, CheckboxWriteAction::None);
    CHECK_EQ(store.find(bom_id)->content_revision, std::uint64_t{2});

    const auto t2 = store.toggle_checkbox(bom_id, std::uint64_t{2}, std::size_t{11});
    CHECK(t2.patched);
    CHECK_EQ(t2.action, CheckboxWriteAction::None);
    bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK_EQ(bom_rec->body, std::string("- [x] a\n- [x] b\n"));
    CHECK_EQ(bom_rec->content_revision, std::uint64_t{3});
    CHECK((bom_rec->sync == SyncFlags{true, false, true}));

    // update_body preserves conflict flag; invalid UTF-8 external reload leaves state untouched.
    CHECK(store.update_body(bom_id, "- [x] a\n- [x] b\n"));
    bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK((bom_rec->sync == SyncFlags{true, false, true}));
    CHECK_EQ(bom_rec->content_revision, std::uint64_t{4});

    const std::size_t events_before_bad_reload = events.size();
    CHECK(!store.apply_external_reload(bom_id, "invalid\xFF"));
    bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK_EQ(bom_rec->body, std::string("- [x] a\n- [x] b\n"));
    CHECK(bom_rec->has_utf8_bom);
    CHECK((bom_rec->sync == SyncFlags{true, false, true}));
    CHECK_EQ(bom_rec->content_revision, std::uint64_t{4});
    CHECK_EQ(events.size(), events_before_bad_reload);

    // Valid BOM-less reload flips has_utf8_bom to false and clears sync flags.
    CHECK(store.apply_external_reload(bom_id, "- [ ] disk\n- [ ] two\n"));
    bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK(!bom_rec->has_utf8_bom);
    CHECK_EQ(join_utf8_bom(bom_rec->body, bom_rec->has_utf8_bom),
             std::string("- [ ] disk\n- [ ] two\n"));
    CHECK_EQ(bom_rec->line_ending, LineEnding::Lf);
    CHECK(bom_rec->sync == SyncFlags{});
    CHECK_EQ(bom_rec->content_revision, std::uint64_t{5});
    REQUIRE(!events.empty());
    CHECK_EQ(events.back().kind, NoteEventKind::NoteReloaded);
    CHECK_EQ(events.back().note_id, bom_id);

    const auto t3 = store.toggle_checkbox(bom_id, std::uint64_t{5}, std::size_t{3});
    CHECK(t3.patched);
    CHECK_EQ(t3.action, CheckboxWriteAction::WriteOpenedNoteToDisk);
    bom_rec = store.find(bom_id);
    REQUIRE(bom_rec != nullptr);
    CHECK_EQ(bom_rec->body, std::string("- [x] disk\n- [ ] two\n"));
    CHECK_EQ(bom_rec->content_revision, std::uint64_t{6});
    CHECK(!bom_rec->sync.dirty);
}

TEST(NoteStore, SaveAsLifecycleFormatFlipDirtyEvictionAndUntitledPoolRecycling) {
    NoteStore store;

    const NoteId id1 = store.create_temporary_note();
    const NoteId id2 = store.create_temporary_note();
    REQUIRE(store.find(id1) != nullptr);
    REQUIRE(store.find(id2) != nullptr);
    CHECK_EQ(store.find(id1)->title, std::string("Untitled 1.md"));
    CHECK_EQ(store.find(id2)->title, std::string("Untitled 2.md"));

    // Temporary note renamed to .txt remains Markdown and supports checkbox toggling.
    CHECK(store.rename_temporary_note(id2, "draft.txt"));
    const auto fmt2 = store.effective_format(id2);
    REQUIRE(fmt2.has_value());
    CHECK_EQ(*fmt2, NoteFormat::Markdown);
    CHECK(store.update_body(id2, "- [ ] t\n"));
    const auto temp_toggle = store.toggle_checkbox(id2, std::uint64_t{1}, std::size_t{3});
    CHECK(temp_toggle.patched);
    CHECK_EQ(temp_toggle.action, CheckboxWriteAction::PersistTempNote);

    // Promote id1 from Temporary (.md) to Opened (.txt).
    CHECK(store.update_body(id1, "- [ ] draft\n"));
    const auto t_draft = store.toggle_checkbox(id1, std::uint64_t{1}, std::size_t{3});
    CHECK(t_draft.patched);
    CHECK_EQ(store.find(id1)->body, std::string("- [x] draft\n"));
    CHECK_EQ(store.find(id1)->content_revision, std::uint64_t{2});

    const auto promote = store.commit_save_as(id1, "C:\\Docs\\Untitled 1.txt", "");
    CHECK(promote.ok);
    CHECK_EQ(promote.surviving_id, id1);
    CHECK_EQ(promote.evicted_id, kInvalidNoteId);
    CHECK(promote.format_changed);
    CHECK_EQ(promote.obsolete_temp_file_id, id1);
    const auto fmt1_txt = store.effective_format(id1);
    REQUIRE(fmt1_txt.has_value());
    CHECK_EQ(*fmt1_txt, NoteFormat::PlainText);
    CHECK_EQ(store.find(id1)->content_revision, std::uint64_t{2});
    CHECK(store.find(id1)->sync == SyncFlags{});

    // Untitled 1.md recycled after promotion; promoted note rejects temp-only & checkbox ops.
    const NoteId id3 = store.create_temporary_note();
    REQUIRE(store.find(id3) != nullptr);
    CHECK_EQ(store.find(id3)->title, std::string("Untitled 1.md"));
    CHECK(!store.delete_temporary_note(id1));
    CHECK(!store.rename_temporary_note(id1, "X.md"));
    const auto plain_toggle = store.toggle_checkbox(id1, std::uint64_t{2}, std::size_t{3});
    CHECK(!plain_toggle.patched);
    CHECK_EQ(plain_toggle.action, CheckboxWriteAction::None);
    CHECK_EQ(store.find(id1)->content_revision, std::uint64_t{2});

    // Dirty + missing Opened (.txt) rebound back to .md clears flags and restores checkbox toggling.
    CHECK(store.update_body(id1, "- [x] edited\r\n"));
    CHECK(store.mark_missing(id1));
    CHECK((store.find(id1)->sync == SyncFlags{true, true, false}));
    CHECK(store.has_dirty_opened_notes());

    const auto rebind_md = store.commit_save_as(id1, "C:\\Docs\\Untitled 1.md", "");
    CHECK(rebind_md.ok);
    CHECK(rebind_md.format_changed);
    CHECK_EQ(rebind_md.obsolete_temp_file_id, kInvalidNoteId);
    CHECK(store.find(id1)->sync == SyncFlags{});
    CHECK(!store.has_dirty_opened_notes());
    const auto fmt1_md = store.effective_format(id1);
    REQUIRE(fmt1_md.has_value());
    CHECK_EQ(*fmt1_md, NoteFormat::Markdown);

    const auto md_toggle = store.toggle_checkbox(id1, std::uint64_t{3}, std::size_t{3});
    CHECK(md_toggle.patched);
    CHECK_EQ(md_toggle.action, CheckboxWriteAction::WriteOpenedNoteToDisk);
    CHECK_EQ(store.find(id1)->body, std::string("- [ ] edited\r\n"));
    CHECK_EQ(store.find(id1)->content_revision, std::uint64_t{4});

    // Opened note literally titled "Untitled 1.md" does not block the Temporary Untitled pool.
    CHECK(store.delete_temporary_note(id3));
    const NoteId id4 = store.create_temporary_note();
    REQUIRE(store.find(id4) != nullptr);
    CHECK_EQ(store.find(id4)->title, std::string("Untitled 1.md"));

    // Save As colliding with a dirty Opened note evicts it and releases old canonical key.
    const auto other = store.open_note("C:\\Docs\\other.md", "", "\xEF\xBB\xBF" "target\n");
    REQUIRE(other.ok);
    CHECK(store.update_body(other.note_id, "unsaved"));
    const auto evict = store.commit_save_as(id1, "C:\\Docs\\OTHER.md", "");
    CHECK(evict.ok);
    CHECK_EQ(evict.evicted_id, other.note_id);
    CHECK(!store.has_dirty_opened_notes());
    CHECK(store.find_by_canonical_key("c:\\docs\\untitled 1.md") == nullptr);

    const auto reopen_old = store.open_note("C:\\Docs\\Untitled 1.md", "", "fresh\n");
    CHECK(reopen_old.ok);
    CHECK(!reopen_old.already_open);

    const auto reopen_new = store.open_note("c:/docs/other.md", "", "ignored\n");
    CHECK(reopen_new.ok);
    CHECK(reopen_new.already_open);
    CHECK_EQ(reopen_new.note_id, id1);

    // Case-change self-rebind preserves BOM, line ending, and content_revision while clearing sync.
    CHECK(store.apply_external_reload(id1, "\xEF\xBB\xBF# BOM\n"));
    CHECK_EQ(store.find(id1)->content_revision, std::uint64_t{5});
    CHECK(store.update_body(id1, "# BOM edited\n"));
    CHECK(store.mark_missing(id1));
    CHECK(store.mark_external_change_pending(id1));
    CHECK_EQ(store.find(id1)->content_revision, std::uint64_t{6});

    const auto self_rebind = store.commit_save_as(id1, "c:/docs/Other.MD", "");
    CHECK(self_rebind.ok);
    CHECK_EQ(self_rebind.evicted_id, kInvalidNoteId);
    CHECK(!self_rebind.format_changed);
    CHECK_EQ(self_rebind.obsolete_temp_file_id, kInvalidNoteId);

    const NoteRecord* rebound = store.find(id1);
    REQUIRE(rebound != nullptr);
    CHECK_EQ(rebound->title, std::string("Other.MD"));
    CHECK_EQ(rebound->display_path, std::string("c:/docs/Other.MD"));
    CHECK_EQ(rebound->canonical_key, std::string("c:\\docs\\other.md"));
    CHECK(rebound->has_utf8_bom);
    CHECK_EQ(rebound->line_ending, LineEnding::Lf);
    CHECK_EQ(rebound->content_revision, std::uint64_t{6});
    CHECK(rebound->sync == SyncFlags{});
    CHECK(!store.has_dirty_opened_notes());
}

TEST(NoteStore, SaveAsInvalidNoOpsAndAtomicEvictionSnapshot) {
    NoteStore store;

    const auto src_open = store.open_note("C:\\Docs\\src.md", "", "# Source\n");
    REQUIRE(src_open.ok);
    const NoteId src = src_open.note_id;

    const auto target_open = store.open_note("C:\\Docs\\target.md", "", "# Target\r\n");
    REQUIRE(target_open.ok);
    const NoteId target = target_open.note_id;

    CHECK(store.update_body(src, "# Source edited\n"));

    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });

    // Invalid commits must fail cleanly with zero mutations and zero events.
    const auto bad_id = store.commit_save_as(NoteId{9999}, "C:\\Docs\\target.md", "");
    CHECK(!bad_id.ok);
    CHECK_EQ(bad_id.evicted_id, kInvalidNoteId);

    const auto bad_blank = store.commit_save_as(src, "   \t  ", "c:\\docs\\target.md");
    CHECK(!bad_blank.ok);
    CHECK_EQ(bad_blank.evicted_id, kInvalidNoteId);

    const auto bad_display_utf8 =
        store.commit_save_as(src, "C:\\Docs\\bad\xFF.md", "c:\\docs\\target.md");
    CHECK(!bad_display_utf8.ok);
    CHECK_EQ(bad_display_utf8.evicted_id, kInvalidNoteId);

    const auto bad_key_utf8 = store.commit_save_as(src, "C:\\Docs\\target.md", "bad\xFF");
    CHECK(!bad_key_utf8.ok);
    CHECK_EQ(bad_key_utf8.evicted_id, kInvalidNoteId);

    CHECK(events.empty());
    CHECK(store.find(target) != nullptr);
    const NoteRecord* src_after_invalid = store.find(src);
    REQUIRE(src_after_invalid != nullptr);
    CHECK_EQ(src_after_invalid->display_path, std::string("C:\\Docs\\src.md"));
    CHECK(src_after_invalid->sync.dirty);

    // Mid-dispatch snapshot during NoteClosed(target) must see the store already atomically updated.
    int snapshot_count = 0;
    bool saw_target_absent = false;
    bool saw_src_present = false;
    std::string mid_display_path;
    std::string mid_canonical_key;
    SyncFlags mid_sync{true, true, true};
    bool saw_target_key_points_to_src = false;
    bool saw_src_key_absent = false;
    std::size_t mid_notes_size = 0;

    store.subscribe([&](const NoteEvent& ev) {
        if (ev.kind == NoteEventKind::NoteClosed && ev.note_id == target) {
            ++snapshot_count;
            saw_target_absent = (store.find(target) == nullptr);
            const NoteRecord* src_mid = store.find(src);
            if (src_mid != nullptr) {
                saw_src_present = true;
                mid_display_path = src_mid->display_path;
                mid_canonical_key = src_mid->canonical_key;
                mid_sync = src_mid->sync;
                saw_target_key_points_to_src =
                    (store.find_by_canonical_key("c:\\docs\\target.md") == src_mid);
            }
            saw_src_key_absent = (store.find_by_canonical_key("c:\\docs\\src.md") == nullptr);
            mid_notes_size = store.notes().size();
        }
    });

    const auto commit = store.commit_save_as(src, "C:\\Docs\\target.md", "");
    CHECK(commit.ok);
    CHECK_EQ(commit.surviving_id, src);
    CHECK_EQ(commit.evicted_id, target);

    CHECK_EQ(snapshot_count, 1);
    CHECK(saw_target_absent);
    CHECK(saw_src_present);
    CHECK_EQ(mid_display_path, std::string("C:\\Docs\\target.md"));
    CHECK_EQ(mid_canonical_key, std::string("c:\\docs\\target.md"));
    CHECK(mid_sync == SyncFlags{});
    CHECK(saw_target_key_points_to_src);
    CHECK(saw_src_key_absent);
    CHECK_EQ(mid_notes_size, std::size_t{1});
}

TEST(NoteStore, CommitSaveAsReentrantCloseSuppressesZombieMetadataEvent) {
    NoteStore store;

    const auto a = store.open_note("C:\\Docs\\a.md", "", "A\n");
    const auto b = store.open_note("C:\\Docs\\b.md", "", "B\n");
    REQUIRE(a.ok);
    REQUIRE(b.ok);

    std::vector<NoteEvent> events;
    store.subscribe([&](const NoteEvent& ev) {
        events.push_back(ev);
        if (ev.kind == NoteEventKind::NoteClosed && ev.note_id == b.note_id) {
            store.close_opened_note(a.note_id);
        }
    });

    store.commit_save_as(a.note_id, "C:\\Docs\\b.md", "");

    CHECK(store.find(b.note_id) == nullptr);
    CHECK(store.find(a.note_id) == nullptr);
    REQUIRE(events.size() == std::size_t{2});
    CHECK_EQ(events[0].kind, NoteEventKind::NoteClosed);
    CHECK_EQ(events[0].note_id, b.note_id);
    CHECK_EQ(events[1].kind, NoteEventKind::NoteClosed);
    CHECK_EQ(events[1].note_id, a.note_id);
}
