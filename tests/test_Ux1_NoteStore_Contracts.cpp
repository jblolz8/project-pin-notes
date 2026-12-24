#include "TestFramework.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SearchEngine.hpp"

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace pin_notes::core;

namespace {

std::string format_ids(const std::vector<NoteId>& ids) {
    std::ostringstream oss;
    oss << '[';
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i > 0) {
            oss << ", ";
        }
        oss << ids[i];
    }
    oss << ']';
    return oss.str();
}

}  // namespace

TEST(Ux1NoteStore, CommitSaveAsCollision_PreservesOwnerLockAliasWithoutEvictedBleed) {
    // Arrange — Case A: Opened -> Opened collision with non-SSO target path
    NoteStore store;
    const OpenNoteResult src_open = store.open_note("C:\\Docs\\src.md", "", "- [ ] s\r\n");
    REQUIRE(src_open.ok);
    const NoteId src = src_open.note_id;
    CHECK(store.set_lock_mode(src, NoteLockMode::ViewOnly));
    CHECK(store.set_display_alias(src, "Src Alias"));

    const OpenNoteResult target_open = store.open_note(
        "C:\\Users\\PinNotesDev\\Documents\\LongCollidingTarget_2026.md", "", "- [ ] t\r\n");
    REQUIRE(target_open.ok);
    const NoteId target = target_open.note_id;
    CHECK(store.set_lock_mode(target, NoteLockMode::ReadOnly));
    CHECK(store.set_display_alias(target, "Evicted Label"));

    std::vector<NoteEvent> events;
    bool saw_target_closed = false;
    bool mid_target_gone = false;
    bool mid_src_present = false;
    NoteLockMode mid_src_lock = NoteLockMode::Unlocked;
    std::string mid_src_alias;
    std::string mid_src_title;
    std::string mid_src_display_path;
    SyncFlags mid_src_sync{true, true, true};

    const SubscriptionId sub_id = store.subscribe([&](const NoteEvent& ev) {
        events.push_back(ev);
        if (ev.kind == NoteEventKind::NoteClosed && ev.note_id == target) {
            saw_target_closed = true;
            mid_target_gone = (store.find(target) == nullptr);
            if (const NoteRecord* mid_src = store.find(src); mid_src != nullptr) {
                mid_src_present = true;
                mid_src_lock = mid_src->lock_mode;
                mid_src_alias = mid_src->display_alias;
                mid_src_title = mid_src->title;
                mid_src_display_path = mid_src->display_path;
                mid_src_sync = mid_src->sync;
            }
        }
    });
    CHECK(sub_id != kInvalidSubscriptionId);

    const NoteRecord* target_rec = store.find(target);
    REQUIRE(target_rec != nullptr);
    const std::string target_path = target_rec->display_path;

    // Act — pass views directly into the evicted record's non-SSO strings
    const SaveAsCommitResult res_a =
        store.commit_save_as(src, target_rec->display_path, target_rec->canonical_key);

    // Assert — Case A
    CHECK(res_a.ok);
    CHECK_EQ(res_a.surviving_id, src);
    CHECK_EQ(res_a.evicted_id, target);
    CHECK_EQ(res_a.obsolete_temp_file_id, kInvalidNoteId);

    REQUIRE(events.size() == std::size_t{2});
    CHECK_EQ(events[0].kind, NoteEventKind::NoteClosed);
    CHECK_EQ(events[0].note_id, target);
    CHECK_EQ(events[1].kind, NoteEventKind::NoteMetadataChanged);
    CHECK_EQ(events[1].note_id, src);

    CHECK(saw_target_closed);
    CHECK(mid_target_gone);
    CHECK(mid_src_present);
    CHECK_EQ(mid_src_lock, NoteLockMode::ViewOnly);
    CHECK_EQ(mid_src_alias, std::string("Src Alias"));
    CHECK_EQ(mid_src_title, std::string("LongCollidingTarget_2026.md"));
    CHECK_EQ(mid_src_display_path, target_path);
    CHECK(mid_src_sync == SyncFlags{});

    CHECK(store.find(target) == nullptr);
    const NoteRecord* src_after = store.find(src);
    REQUIRE(src_after != nullptr);
    CHECK_EQ(src_after->lock_mode, NoteLockMode::ViewOnly);
    CHECK_EQ(src_after->display_alias, std::string("Src Alias"));
    CHECK_EQ(src_after->title, std::string("LongCollidingTarget_2026.md"));
    CHECK_EQ(src_after->display_path, target_path);
    CHECK(src_after->sync == SyncFlags{});
    CHECK((format_note_display_title(*src_after) ==
           NoteDisplayTitle{"Src Alias", "(LongCollidingTarget_2026.md)"}));
    CHECK_EQ(format_ids(search_notes(store.notes(), "Evicted Label")), std::string("[]"));
    CHECK_EQ(format_ids(search_notes(store.notes(), "Src Alias")), format_ids({src}));

    // Case B: Opened unaliased/unlocked -> Opened aliased/ReadOnly
    const OpenNoteResult plain_open = store.open_note("C:\\Docs\\plain.md", "", "plain\r\n");
    REQUIRE(plain_open.ok);
    const NoteId plain_src = plain_open.note_id;

    const OpenNoteResult aliased_open = store.open_note("C:\\Docs\\evict_me.md", "", "evict\r\n");
    REQUIRE(aliased_open.ok);
    const NoteId aliased_target = aliased_open.note_id;
    CHECK(store.set_lock_mode(aliased_target, NoteLockMode::ReadOnly));
    CHECK(store.set_display_alias(aliased_target, "Evicted Alias"));

    const NoteRecord* aliased_rec = store.find(aliased_target);
    REQUIRE(aliased_rec != nullptr);
    const SaveAsCommitResult res_b =
        store.commit_save_as(plain_src, aliased_rec->display_path, aliased_rec->canonical_key);

    CHECK(res_b.ok);
    CHECK_EQ(res_b.surviving_id, plain_src);
    CHECK_EQ(res_b.evicted_id, aliased_target);
    CHECK(store.find(aliased_target) == nullptr);
    const NoteRecord* plain_after = store.find(plain_src);
    REQUIRE(plain_after != nullptr);
    CHECK_EQ(plain_after->lock_mode, NoteLockMode::Unlocked);
    CHECK(plain_after->display_alias.empty());
    CHECK_EQ(format_ids(search_notes(store.notes(), "Evicted Alias")), std::string("[]"));

    // Case C: Temporary -> Opened collision
    const NoteId temp = store.create_temporary_note();
    REQUIRE(temp != kInvalidNoteId);
    CHECK(store.update_body(temp, "- [ ] temp\r\n"));
    CHECK(store.set_lock_mode(temp, NoteLockMode::ReadOnly));

    const NoteRecord* src_for_c = store.find(src);
    REQUIRE(src_for_c != nullptr);
    const SaveAsCommitResult res_c =
        store.commit_save_as(temp, src_for_c->display_path, src_for_c->canonical_key);

    CHECK(res_c.ok);
    CHECK_EQ(res_c.surviving_id, temp);
    CHECK_EQ(res_c.evicted_id, src);
    CHECK_EQ(res_c.obsolete_temp_file_id, temp);
    CHECK(store.find(src) == nullptr);

    const NoteRecord* temp_after = store.find(temp);
    REQUIRE(temp_after != nullptr);
    CHECK_EQ(temp_after->kind, NoteKind::Opened);
    CHECK_EQ(temp_after->lock_mode, NoteLockMode::ReadOnly);
    CHECK(temp_after->display_alias.empty());
    const std::uint64_t temp_rev = temp_after->content_revision;
    CHECK(!store.update_body(temp, "blocked\r\n"));
    const CheckboxToggleResult temp_toggle = store.toggle_checkbox(temp, temp_rev, std::size_t{3});
    CHECK(!temp_toggle.patched);
    CHECK_EQ(temp_toggle.action, CheckboxWriteAction::None);
    CHECK_EQ(format_ids(search_notes(store.notes(), "Src Alias")), std::string("[]"));

    // Case D: Duplicate open_note & close+reopen reset
    events.clear();
    const OpenNoteResult dup_open = store.open_note(
        "c:/users/pinnotesdev/documents/longcollidingtarget_2026.md", "", "ignored\r\n");
    CHECK(dup_open.ok);
    CHECK(dup_open.already_open);
    CHECK_EQ(dup_open.note_id, temp);
    CHECK_EQ(events.size(), std::size_t{0});
    const NoteRecord* temp_dup = store.find(temp);
    REQUIRE(temp_dup != nullptr);
    CHECK_EQ(temp_dup->lock_mode, NoteLockMode::ReadOnly);

    CHECK(store.close_opened_note(temp));
    const OpenNoteResult reopen = store.open_note(target_path, "", "fresh\r\n");
    CHECK(reopen.ok);
    CHECK(!reopen.already_open);
    CHECK(reopen.note_id > temp);
    const NoteRecord* reopened_rec = store.find(reopen.note_id);
    REQUIRE(reopened_rec != nullptr);
    CHECK_EQ(reopened_rec->lock_mode, NoteLockMode::Unlocked);
    CHECK(reopened_rec->display_alias.empty());
    CHECK(store.update_body(reopen.note_id, "updated fresh\r\n"));
    const NoteRecord* reopened_after = store.find(reopen.note_id);
    REQUIRE(reopened_after != nullptr);
    CHECK_EQ(reopened_after->body, std::string("updated fresh\r\n"));
}

TEST(Ux1NoteStore, SetDisplayAlias_SelfAliasingNonSsoSlicesRejectPreservationAndLockMetadata) {
    // Arrange
    NoteStore store;
    const OpenNoteResult open_res = store.open_note("C:\\Docs\\ROADMAP.md", "", "body\r\n");
    REQUIRE(open_res.ok);
    const NoteId open_id = open_res.note_id;
    const NoteId temp_id = store.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);

    const std::string long_alias = "Long Heap   Alias Value Exceeding SSO Buffer";
    REQUIRE(long_alias.size() == std::size_t{44});
    CHECK(store.set_display_alias(open_id, long_alias));

    std::vector<NoteEvent> events;
    const SubscriptionId sub_id =
        store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });
    CHECK(sub_id != kInvalidSubscriptionId);

    // Act & Assert — reject invalid targets and inputs without mutating existing alias
    CHECK(!store.set_display_alias(temp_id, ""));
    CHECK(!store.set_display_alias(open_id, "bad\xFF"));
    CHECK(!store.set_display_alias(open_id, "x\ny"));
    CHECK(!store.set_display_alias(open_id, std::string_view("a\0b", 3)));
    CHECK_EQ(events.size(), std::size_t{0});
    const NoteRecord* after_reject = store.find(open_id);
    REQUIRE(after_reject != nullptr);
    CHECK_EQ(after_reject->display_alias, long_alias);

    // Full self-view
    const NoteRecord* rec_full = store.find(open_id);
    REQUIRE(rec_full != nullptr);
    CHECK(store.set_display_alias(open_id, std::string_view(rec_full->display_alias)));
    CHECK_EQ(events.size(), std::size_t{0});
    const NoteRecord* after_full = store.find(open_id);
    REQUIRE(after_full != nullptr);
    CHECK_EQ(after_full->display_alias, long_alias);

    // Interior non-SSO sub-slice ("Alias Value")
    events.clear();
    const NoteRecord* rec_mid = store.find(open_id);
    REQUIRE(rec_mid != nullptr);
    CHECK(store.set_display_alias(open_id,
                                  std::string_view(rec_mid->display_alias).substr(12, 11)));
    REQUIRE(events.size() == std::size_t{1});
    CHECK_EQ(events[0].kind, NoteEventKind::NoteMetadataChanged);
    CHECK_EQ(events[0].note_id, open_id);
    const NoteRecord* after_mid = store.find(open_id);
    REQUIRE(after_mid != nullptr);
    CHECK_EQ(after_mid->display_alias, std::string("Alias Value"));

    // Internal space-only sub-slice ("   ") clears alias
    CHECK(store.set_display_alias(open_id, long_alias));
    events.clear();
    const NoteRecord* rec_ws = store.find(open_id);
    REQUIRE(rec_ws != nullptr);
    CHECK(
        store.set_display_alias(open_id, std::string_view(rec_ws->display_alias).substr(9, 3)));
    REQUIRE(events.size() == std::size_t{1});
    CHECK_EQ(events[0].kind, NoteEventKind::NoteMetadataChanged);
    CHECK_EQ(events[0].note_id, open_id);
    const NoteRecord* after_ws = store.find(open_id);
    REQUIRE(after_ws != nullptr);
    CHECK(after_ws->display_alias.empty());

    // Null-backed default std::string_view clears alias, and repeat is a no-op
    CHECK(store.set_display_alias(open_id, "Keep"));
    events.clear();
    const std::string_view null_view{};
    REQUIRE(null_view.data() == nullptr);
    REQUIRE(null_view.size() == std::size_t{0});
    CHECK(store.set_display_alias(open_id, null_view));
    REQUIRE(events.size() == std::size_t{1});
    CHECK_EQ(events[0].kind, NoteEventKind::NoteMetadataChanged);
    CHECK_EQ(events[0].note_id, open_id);
    const NoteRecord* after_null = store.find(open_id);
    REQUIRE(after_null != nullptr);
    CHECK(after_null->display_alias.empty());

    events.clear();
    CHECK(store.set_display_alias(open_id, null_view));
    CHECK_EQ(events.size(), std::size_t{0});

    // Metadata updates succeed under ViewOnly and ReadOnly; non-ASCII spaces stay intact
    const std::string nbsp_tag = "\xC2\xA0Tag\xE3\x80\x80";
    CHECK(store.set_lock_mode(open_id, NoteLockMode::ViewOnly));
    events.clear();
    CHECK(store.set_display_alias(open_id, nbsp_tag));
    REQUIRE(events.size() == std::size_t{1});
    CHECK_EQ(events[0].kind, NoteEventKind::NoteMetadataChanged);
    CHECK_EQ(events[0].note_id, open_id);
    const NoteRecord* after_view_only = store.find(open_id);
    REQUIRE(after_view_only != nullptr);
    CHECK_EQ(after_view_only->display_alias, nbsp_tag);

    CHECK(store.set_lock_mode(open_id, NoteLockMode::ReadOnly));
    events.clear();
    CHECK(store.set_display_alias(open_id, "ReadOnlyLabel"));
    REQUIRE(events.size() == std::size_t{1});
    CHECK_EQ(events[0].kind, NoteEventKind::NoteMetadataChanged);
    CHECK_EQ(events[0].note_id, open_id);
    const NoteRecord* after_read_only = store.find(open_id);
    REQUIRE(after_read_only != nullptr);
    CHECK_EQ(after_read_only->display_alias, std::string("ReadOnlyLabel"));
}

TEST(Ux1NoteStore, ViewOnlyCheckboxToggle_Adr0003SyncMatrixAndPlainTextRejection) {
    // Arrange
    NoteStore store;
    const OpenNoteResult md_open = store.open_note("C:\\Docs\\tasks.md", "", "- [ ] one\r\n");
    REQUIRE(md_open.ok);
    const NoteId md_id = md_open.note_id;

    const OpenNoteResult txt_open = store.open_note("C:\\Docs\\plain.txt", "", "- [ ] plain\r\n");
    REQUIRE(txt_open.ok);
    const NoteId txt_id = txt_open.note_id;

    CHECK(store.set_lock_mode(md_id, NoteLockMode::ViewOnly));
    CHECK(store.set_lock_mode(txt_id, NoteLockMode::ViewOnly));

    std::vector<NoteEvent> events;
    const SubscriptionId sub_id =
        store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });
    CHECK(sub_id != kInvalidSubscriptionId);

    // Act & Assert — PlainText .txt under ViewOnly rejects checkbox toggle
    const NoteRecord* txt_before = store.find(txt_id);
    REQUIRE(txt_before != nullptr);
    const std::uint64_t txt_rev = txt_before->content_revision;
    const CheckboxToggleResult txt_res = store.toggle_checkbox(txt_id, txt_rev, std::size_t{3});
    CHECK(!txt_res.patched);
    CHECK_EQ(txt_res.action, CheckboxWriteAction::None);
    CHECK_EQ(events.size(), std::size_t{0});
    const NoteRecord* txt_after = store.find(txt_id);
    REQUIRE(txt_after != nullptr);
    CHECK_EQ(txt_after->body, std::string("- [ ] plain\r\n"));
    CHECK_EQ(txt_after->content_revision, txt_rev);

    // Missing (!dirty) .md under ViewOnly patches in-memory and marks dirty with no disk write
    CHECK(store.mark_missing(md_id));
    events.clear();
    const NoteRecord* md_missing = store.find(md_id);
    REQUIRE(md_missing != nullptr);
    const std::uint64_t rev_missing = md_missing->content_revision;
    const CheckboxToggleResult res_missing =
        store.toggle_checkbox(md_id, rev_missing, std::size_t{3});
    CHECK(res_missing.patched);
    CHECK_EQ(res_missing.action, CheckboxWriteAction::None);
    REQUIRE(events.size() == std::size_t{1});
    CHECK_EQ(events[0].kind, NoteEventKind::NoteContentChanged);
    CHECK_EQ(events[0].note_id, md_id);

    const NoteRecord* md_after_missing = store.find(md_id);
    REQUIRE(md_after_missing != nullptr);
    CHECK_EQ(md_after_missing->body, std::string("- [x] one\r\n"));
    CHECK((md_after_missing->sync == SyncFlags{true, true, false}));
    CHECK(store.has_dirty_opened_notes());
    CHECK_EQ(md_after_missing->lock_mode, NoteLockMode::ViewOnly);
    const std::uint64_t rev_after_missing = md_after_missing->content_revision;
    CHECK_EQ(rev_after_missing, rev_missing + std::uint64_t{1});

    events.clear();
    CHECK(!store.update_body(md_id, "blocked"));
    CHECK_EQ(events.size(), std::size_t{0});
    const NoteRecord* md_after_blocked = store.find(md_id);
    REQUIRE(md_after_blocked != nullptr);
    CHECK_EQ(md_after_blocked->body, std::string("- [x] one\r\n"));
    CHECK_EQ(md_after_blocked->content_revision, rev_after_missing);

    // external_change_pending (!dirty) .md under ViewOnly sets dirty while keeping conflict flag
    CHECK(store.set_sync_flags(md_id, SyncFlags{false, false, true}));
    events.clear();
    const NoteRecord* md_ext = store.find(md_id);
    REQUIRE(md_ext != nullptr);
    const std::uint64_t rev_ext = md_ext->content_revision;
    const CheckboxToggleResult res_ext = store.toggle_checkbox(md_id, rev_ext, std::size_t{3});
    CHECK(res_ext.patched);
    CHECK_EQ(res_ext.action, CheckboxWriteAction::None);
    REQUIRE(events.size() == std::size_t{1});
    CHECK_EQ(events[0].kind, NoteEventKind::NoteContentChanged);
    CHECK_EQ(events[0].note_id, md_id);
    const NoteRecord* md_after_ext = store.find(md_id);
    REQUIRE(md_after_ext != nullptr);
    CHECK_EQ(md_after_ext->body, std::string("- [ ] one\r\n"));
    CHECK((md_after_ext->sync == SyncFlags{true, false, true}));

    // dirty + external_change_pending .md under ViewOnly preserves both flags with no disk write
    events.clear();
    const std::uint64_t rev_dirty_ext = md_after_ext->content_revision;
    const CheckboxToggleResult res_dirty_ext =
        store.toggle_checkbox(md_id, rev_dirty_ext, std::size_t{3});
    CHECK(res_dirty_ext.patched);
    CHECK_EQ(res_dirty_ext.action, CheckboxWriteAction::None);
    REQUIRE(events.size() == std::size_t{1});
    CHECK_EQ(events[0].kind, NoteEventKind::NoteContentChanged);
    CHECK_EQ(events[0].note_id, md_id);
    const NoteRecord* md_after_dirty_ext = store.find(md_id);
    REQUIRE(md_after_dirty_ext != nullptr);
    CHECK_EQ(md_after_dirty_ext->body, std::string("- [x] one\r\n"));
    CHECK((md_after_dirty_ext->sync == SyncFlags{true, false, true}));
}

TEST(Ux1NoteStore, DisplayAlias_SpaceBeforeBomAndInterleavedBom_SinglePassFixedPoint) {
    struct AliasProbeCase {
        std::string_view raw;
        std::string_view expected_restored;
    };

    static constexpr std::size_t kProbeCount = 6;
    const AliasProbeCase probe_cases[kProbeCount] = {
        {"  \xEF\xBB\xBF  ", ""},
        {"  \xEF\xBB\xBF\xEF\xBB\xBF\xC2\xA0  ", ""},
        {"\xEF\xBB\xBF   \xEF\xBB\xBF\xC2\xA0\xE3\x80\x80  ", ""},
        {"  \xEF\xBB\xBF  Alias  ", "Alias"},
        {"\xEF\xBB\xBF   \xEF\xBB\xBF  Alias  ", "Alias"},
        {std::string_view("\xEF\xBB\xBF\x00", 4), ""},
    };

    // Part A: set_display_alias single-pass normalization and fixed-point behavior
    NoteStore store;
    const OpenNoteResult open_res = store.open_note("C:\\Docs\\A.md", "", "body\r\n");
    REQUIRE(open_res.ok);
    const NoteId open_id = open_res.note_id;

    std::vector<NoteEvent> events;
    const SubscriptionId sub_id =
        store.subscribe([&](const NoteEvent& ev) { events.push_back(ev); });
    CHECK(sub_id != kInvalidSubscriptionId);

    // Cases 1-3: blank after stripping spaces and BOMs -> ""
    for (std::size_t i = 0; i < std::size_t{3}; ++i) {
        CHECK(store.set_display_alias(open_id, "Prior"));
        events.clear();
        CHECK(store.set_display_alias(open_id, probe_cases[i].raw));
        const NoteRecord* rec_blank = store.find(open_id);
        REQUIRE(rec_blank != nullptr);
        CHECK(rec_blank->display_alias.empty());
        CHECK_EQ(format_note_full_display_title(*rec_blank), std::string("A.md"));

        events.clear();
        CHECK(store.set_display_alias(open_id, rec_blank->display_alias));
        CHECK_EQ(events.size(), std::size_t{0});
    }

    // Cases 4-5: non-blank after stripping spaces and BOMs -> "Alias"
    for (std::size_t i = std::size_t{3}; i < std::size_t{5}; ++i) {
        CHECK(store.set_display_alias(open_id, ""));
        events.clear();
        CHECK(store.set_display_alias(open_id, probe_cases[i].raw));
        const NoteRecord* rec_value = store.find(open_id);
        REQUIRE(rec_value != nullptr);
        CHECK_EQ(rec_value->display_alias, std::string("Alias"));

        events.clear();
        CHECK(store.set_display_alias(open_id, rec_value->display_alias));
        CHECK_EQ(events.size(), std::size_t{0});

        events.clear();
        CHECK(store.set_display_alias(open_id, probe_cases[i].raw));
        CHECK_EQ(events.size(), std::size_t{0});
    }

    // Case 6: control byte after BOM is rejected without changing prior alias
    CHECK(store.set_display_alias(open_id, "Prior"));
    events.clear();
    CHECK(!store.set_display_alias(open_id, probe_cases[5].raw));
    CHECK_EQ(events.size(), std::size_t{0});
    const NoteRecord* rec_rejected = store.find(open_id);
    REQUIRE(rec_rejected != nullptr);
    CHECK_EQ(rec_rejected->display_alias, std::string("Prior"));

    // Part B: restore_session normalization and strict idempotency across repeated restores
    std::vector<NoteRecord> restored_input;
    restored_input.reserve(kProbeCount);
    for (std::size_t i = 0; i < kProbeCount; ++i) {
        NoteRecord rec;
        rec.id = static_cast<NoteId>(i + std::size_t{1});
        rec.kind = NoteKind::Opened;
        rec.title = "r" + std::to_string(i + std::size_t{1}) + ".md";
        rec.display_path = "C:\\Docs\\r" + std::to_string(i + std::size_t{1}) + ".md";
        rec.body = "body\r\n";
        rec.display_alias = std::string(probe_cases[i].raw);
        restored_input.push_back(rec);
    }

    NoteStore restored_store;
    restored_store.restore_session(static_cast<NoteId>(kProbeCount + std::size_t{1}),
                                   restored_input);
    REQUIRE(restored_store.notes().size() == kProbeCount);

    for (std::size_t i = 0; i < kProbeCount; ++i) {
        const NoteId id = static_cast<NoteId>(i + std::size_t{1});
        const NoteRecord* rec_first = restored_store.find(id);
        REQUIRE(rec_first != nullptr);
        CHECK_EQ(rec_first->display_alias, std::string(probe_cases[i].expected_restored));
    }

    const std::vector<NoteRecord> first_pass_notes = restored_store.notes();
    restored_store.restore_session(restored_store.next_note_id(), first_pass_notes);
    REQUIRE(restored_store.notes().size() == first_pass_notes.size());

    for (std::size_t i = 0; i < kProbeCount; ++i) {
        CHECK_EQ(restored_store.notes()[i].id, first_pass_notes[i].id);
        CHECK_EQ(restored_store.notes()[i].display_alias, first_pass_notes[i].display_alias);
    }
}

TEST(Ux1NoteStore, DisplayAlias_NbspIdeographicSpaceAndBomOnly_NormalizesToEmpty) {
    const std::string blank_bom_inputs[] = {
        "\xC2\xA0\xEF\xBB\xBF\xE3\x80\x80",
        "\xC2\xA0\xEF\xBB\xBF",
        "  \xC2\xA0\xEF\xBB\xBF  ",
        "\xE3\x80\x80\xEF\xBB\xBF\xC2\xA0\xEF\xBB\xBF",
    };
    const std::string preserved_outer_nbsp = "\xC2\xA0Tag\xE3\x80\x80";

    NoteStore store;
    const OpenNoteResult open_res = store.open_note("C:\\Docs\\Visible.md", "", "body\r\n");
    REQUIRE(open_res.ok);
    const NoteId open_id = open_res.note_id;

    for (const std::string& raw : blank_bom_inputs) {
        CHECK(store.set_display_alias(open_id, "Prior"));
        CHECK(store.set_display_alias(open_id, raw));
        const NoteRecord* rec = store.find(open_id);
        REQUIRE(rec != nullptr);
        CHECK(rec->display_alias.empty());
        CHECK((format_note_display_title(*rec) == NoteDisplayTitle{"Visible.md", ""}));
        CHECK_EQ(format_note_full_display_title(*rec), std::string("Visible.md"));
    }

    CHECK(store.set_display_alias(open_id, preserved_outer_nbsp));
    const NoteRecord* kept = store.find(open_id);
    REQUIRE(kept != nullptr);
    CHECK_EQ(kept->display_alias, preserved_outer_nbsp);

    // restore_session must enforce the exact same blank-NBSP+BOM clearing rule.
    std::vector<NoteRecord> restored_notes;
    for (std::size_t i = 0; i < std::size_t{4}; ++i) {
        NoteRecord rec;
        rec.id = static_cast<NoteId>(i + std::size_t{1});
        rec.kind = NoteKind::Opened;
        rec.title = "F" + std::to_string(i + std::size_t{1}) + ".md";
        rec.display_path = "C:\\Docs\\F" + std::to_string(i + std::size_t{1}) + ".md";
        rec.display_alias = blank_bom_inputs[i];
        restored_notes.push_back(std::move(rec));
    }
    NoteRecord kept_rec;
    kept_rec.id = NoteId{5};
    kept_rec.kind = NoteKind::Opened;
    kept_rec.title = "Kept.md";
    kept_rec.display_path = "C:\\Docs\\Kept.md";
    kept_rec.display_alias = preserved_outer_nbsp;
    restored_notes.push_back(std::move(kept_rec));

    NoteStore restored_store;
    restored_store.restore_session(NoteId{6}, std::move(restored_notes));
    REQUIRE(restored_store.notes().size() == std::size_t{5});
    for (std::size_t i = 0; i < std::size_t{4}; ++i) {
        const NoteRecord* rec = restored_store.find(static_cast<NoteId>(i + std::size_t{1}));
        REQUIRE(rec != nullptr);
        CHECK(rec->display_alias.empty());
    }
    const NoteRecord* restored_kept = restored_store.find(NoteId{5});
    REQUIRE(restored_kept != nullptr);
    CHECK_EQ(restored_kept->display_alias, preserved_outer_nbsp);
}

TEST(Ux1NoteStore, CommitSaveAsFormatFlip_ViewOnlyPreservesLockAliasAndUpdatesCheckboxGating) {
    NoteStore store;

    // 1. Promote a ViewOnly Temporary Markdown note to a .txt Opened note.
    const NoteId temp_id = store.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);
    CHECK(store.update_body(temp_id, "- [ ] task\r\n"));
    CHECK(store.set_lock_mode(temp_id, NoteLockMode::ViewOnly));

    const SaveAsCommitResult to_txt = store.commit_save_as(temp_id, "C:\\Docs\\plain.txt", "");
    CHECK(to_txt.ok);
    CHECK(to_txt.format_changed);
    CHECK_EQ(to_txt.surviving_id, temp_id);
    CHECK_EQ(to_txt.obsolete_temp_file_id, temp_id);

    const NoteRecord* promoted = store.find(temp_id);
    REQUIRE(promoted != nullptr);
    CHECK_EQ(promoted->kind, NoteKind::Opened);
    CHECK_EQ(promoted->lock_mode, NoteLockMode::ViewOnly);
    CHECK(promoted->display_alias.empty());
    const std::optional<NoteFormat> promoted_fmt = store.effective_format(temp_id);
    REQUIRE(promoted_fmt.has_value());
    CHECK_EQ(*promoted_fmt, NoteFormat::PlainText);

    const std::uint64_t txt_rev = promoted->content_revision;
    CHECK(!store.update_body(temp_id, "blocked\r\n"));
    const CheckboxToggleResult txt_toggle = store.toggle_checkbox(temp_id, txt_rev, std::size_t{3});
    CHECK(!txt_toggle.patched);
    CHECK_EQ(txt_toggle.action, CheckboxWriteAction::None);

    // 2. Rebind an aliased ViewOnly Opened .txt note to .md -> checkbox toggle now permitted.
    CHECK(store.set_display_alias(temp_id, "FlipAlias"));
    const SaveAsCommitResult to_md = store.commit_save_as(temp_id, "C:\\Docs\\tasks.md", "");
    CHECK(to_md.ok);
    CHECK(to_md.format_changed);
    CHECK_EQ(to_md.surviving_id, temp_id);

    const NoteRecord* rebound = store.find(temp_id);
    REQUIRE(rebound != nullptr);
    CHECK_EQ(rebound->lock_mode, NoteLockMode::ViewOnly);
    CHECK_EQ(rebound->display_alias, std::string("FlipAlias"));
    const std::optional<NoteFormat> rebound_fmt = store.effective_format(temp_id);
    REQUIRE(rebound_fmt.has_value());
    CHECK_EQ(*rebound_fmt, NoteFormat::Markdown);
    CHECK(!store.update_body(temp_id, "still blocked\r\n"));

    const CheckboxToggleResult md_toggle =
        store.toggle_checkbox(temp_id, rebound->content_revision, std::size_t{3});
    CHECK(md_toggle.patched);
    CHECK_EQ(md_toggle.action, CheckboxWriteAction::WriteOpenedNoteToDisk);
    CHECK_EQ(store.find(temp_id)->body, std::string("- [x] task\r\n"));
}

TEST(Ux1NoteStore, LockModeParity_RenameTemporaryAndReentrantEscalation) {
    NoteStore store;
    const NoteId temp_id = store.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);
    CHECK(store.update_body(temp_id, "- [ ] check\r\n"));
    const std::uint64_t rev_before = store.find(temp_id)->content_revision;

    // rename_temporary_note succeeds under ViewOnly and ReadOnly without mutating lock/revision.
    CHECK(store.set_lock_mode(temp_id, NoteLockMode::ViewOnly));
    CHECK(store.rename_temporary_note(temp_id, "RenamedInViewOnly.md"));
    CHECK_EQ(store.find(temp_id)->title, std::string("RenamedInViewOnly.md"));
    CHECK_EQ(store.find(temp_id)->lock_mode, NoteLockMode::ViewOnly);
    CHECK_EQ(store.find(temp_id)->content_revision, rev_before);

    CHECK(store.set_lock_mode(temp_id, NoteLockMode::ReadOnly));
    CHECK(store.rename_temporary_note(temp_id, "RenamedInReadOnly.md"));
    CHECK_EQ(store.find(temp_id)->title, std::string("RenamedInReadOnly.md"));
    CHECK_EQ(store.find(temp_id)->lock_mode, NoteLockMode::ReadOnly);
    CHECK_EQ(store.find(temp_id)->content_revision, rev_before);

    // Re-entrant lock escalation inside NoteMetadataChanged listener immediately enforces ReadOnly.
    CHECK(store.set_lock_mode(temp_id, NoteLockMode::Unlocked));
    bool escalated = false;
    const SubscriptionId sub_id = store.subscribe([&](const NoteEvent& ev) {
        if (!escalated && ev.kind == NoteEventKind::NoteMetadataChanged && ev.note_id == temp_id) {
            escalated = true;
            CHECK(store.set_lock_mode(temp_id, NoteLockMode::ReadOnly));
        }
    });
    REQUIRE(sub_id != kInvalidSubscriptionId);

    CHECK(store.set_lock_mode(temp_id, NoteLockMode::ViewOnly));
    CHECK(escalated);
    const NoteRecord* after_escalation = store.find(temp_id);
    REQUIRE(after_escalation != nullptr);
    CHECK_EQ(after_escalation->lock_mode, NoteLockMode::ReadOnly);
    CHECK(!store.update_body(temp_id, "blocked after reentrant escalation\r\n"));
    const CheckboxToggleResult ro_toggle =
        store.toggle_checkbox(temp_id, after_escalation->content_revision, std::size_t{3});
    CHECK(!ro_toggle.patched);
    CHECK_EQ(ro_toggle.action, CheckboxWriteAction::None);

    store.unsubscribe(sub_id);
}
