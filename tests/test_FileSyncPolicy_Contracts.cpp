#include "TestFramework.hpp"
#include "core/FileSyncPolicy.hpp"
#include "core/TextUtils.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

using namespace pin_notes::core;

namespace {

void check_decision(pin_notes::test::TestContext& _ctx,
                    const SyncDecision& actual,
                    SyncAction expected_action,
                    SyncFlags expected_flags) {
    CHECK_EQ(actual.action, expected_action);
    CHECK_EQ(actual.next_flags.dirty, expected_flags.dirty);
    CHECK_EQ(actual.next_flags.missing, expected_flags.missing);
    CHECK_EQ(actual.next_flags.external_change_pending, expected_flags.external_change_pending);
    CHECK(actual == (SyncDecision{expected_action, expected_flags}));
}

}  // namespace

TEST(FileSyncPolicy, MultiKeySameHashIsolationAndRecycle_NeverCrossSuppressesOrLeaksOldTtl) {
    SelfWriteTracker tracker;
    const std::uint64_t shared_hash = fnv1a_64("- [ ] template\r\n");
    const std::uint64_t h2 = fnv1a_64("- [x] overwritten\r\n");
    const std::uint64_t h3 = fnv1a_64("- [x] recycled\r\n");
    const SyncFlags clean{false, false, false};
    const SyncFlags dirty{true, false, false};

    const std::string_view key_a = "C:/Notes/Sub/../A.md";
    const std::string_view key_b = "C:\\Notes\\B.md";
    const std::string_view key_c = "C:\\Notes\\C.md";
    const std::string_view key_u = "//Server/Share/Dir/../U.md";
    const std::string_view key_u_alt = "\\\\SERVER\\share\\u.md";

    // Step 1: Record 4 distinct keys all sharing shared_hash at t = 1000.
    tracker.record_self_write(key_a, shared_hash, 1000, 2000);  // expires 3000
    tracker.record_self_write(key_b, shared_hash, 1000, 2000);  // expires 3000
    tracker.record_self_write(key_c, shared_hash, 1000, 2000);  // expires 3000
    tracker.record_self_write(key_u, shared_hash, 1000, 3000);  // expires 4000
    CHECK_EQ(tracker.size(), std::size_t{4});

    // Step 2: Untracked sibling with identical content hash must never be suppressed.
    const SyncDecision untracked_clean = evaluate_watcher_event(
        tracker, "C:\\Notes\\Untracked.md", clean, ExternalFileEvent::Modified, shared_hash, 1200);
    check_decision(_ctx, untracked_clean, SyncAction::AutoReload, SyncFlags{false, false, false});
    const SyncDecision untracked_dirty = evaluate_watcher_event(
        tracker, "C:\\Notes\\Untracked.md", dirty, ExternalFileEvent::Modified, shared_hash, 1200);
    check_decision(_ctx, untracked_dirty, SyncAction::SetExternalChangePending,
                   SyncFlags{true, false, true});
    CHECK_EQ(tracker.size(), std::size_t{4});

    // Step 3: Non-canonical Deleted on B with matching hash marks missing and clears only B.
    const SyncDecision del_b = evaluate_watcher_event(
        tracker, "c:/notes/../notes/B.MD", clean, ExternalFileEvent::Deleted, shared_hash, 1300);
    check_decision(_ctx, del_b, SyncAction::MarkMissing, SyncFlags{false, true, false});
    CHECK(!del_b.next_flags.is_clean());
    CHECK(!tracker.should_suppress("C:\\Notes\\b.md", shared_hash, 1300));
    CHECK(tracker.should_suppress("C:\\Notes\\a.md", shared_hash, 1300));
    CHECK(tracker.should_suppress(key_u_alt, shared_hash, 1300));
    CHECK_EQ(tracker.size(), std::size_t{3});

    // Step 4: Overwrite A via alternate spelling with h2 and shorter ttl_ms = 0 (deadline 1500 < 3000).
    tracker.record_self_write("c:\\notes\\a.md", h2, 1500, 0);
    CHECK_EQ(tracker.size(), std::size_t{3});
    CHECK(tracker.should_suppress(key_a, h2, 1500));
    CHECK(!tracker.should_suppress(key_a, shared_hash, 1500));
    CHECK(!tracker.should_suppress(key_a, h2, 1501));
    CHECK(tracker.should_suppress(key_c, shared_hash, 1501));
    CHECK(tracker.should_suppress(key_u_alt, shared_hash, 1501));

    // Step 5: Close C and issue unknown/blank no-op clears plus blank Deleted event.
    tracker.clear("c:/notes/./c.md");
    tracker.clear("C:\\Notes\\unknown.md");
    tracker.clear("");
    tracker.clear("   ");
    tracker.clear("a/..");
    const SyncDecision blank_del =
        evaluate_watcher_event(tracker, "   ", clean, ExternalFileEvent::Deleted, shared_hash, 1600);
    check_decision(_ctx, blank_del, SyncAction::MarkMissing, SyncFlags{false, true, false});
    CHECK_EQ(tracker.size(), std::size_t{2});  // expired A (not yet pruned) + live U
    const SyncDecision mod_c = evaluate_watcher_event(
        tracker, key_c, clean, ExternalFileEvent::Modified, shared_hash, 1600);
    check_decision(_ctx, mod_c, SyncAction::AutoReload, SyncFlags{false, false, false});

    // Step 6: Recycle C with h3 and verify prune + expiry leave U intact.
    tracker.record_self_write("C:\\NOTES\\C.MD", h3, 1600, 1000);  // expires 2600
    CHECK_EQ(tracker.size(), std::size_t{3});
    CHECK_EQ(tracker.prune_expired(1600), std::size_t{1});  // removes expired A
    CHECK_EQ(tracker.size(), std::size_t{2});
    CHECK(!tracker.should_suppress(key_c, shared_hash, 1600));
    CHECK(tracker.should_suppress(key_c, h3, 2600));

    const SyncDecision expired_c =
        evaluate_watcher_event(tracker, key_c, clean, ExternalFileEvent::Modified, h3, 2601);
    check_decision(_ctx, expired_c, SyncAction::AutoReload, SyncFlags{false, false, false});
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK(tracker.should_suppress(key_u_alt, shared_hash, 2601));
    CHECK(tracker.should_suppress(key_u_alt, shared_hash, 4000));
}

TEST(FileSyncPolicy, TransientNulloptRead_DoesNotDropEventOrBreakSubsequentBurstSuppression) {
    SelfWriteTracker tracker;
    const std::string_view key = "C:\\Notes\\todo.md";
    const std::uint64_t own_hash = fnv1a_64("- [x] item\r\n");
    const SyncFlags clean{false, false, false};
    const SyncFlags dirty{true, false, false};

    tracker.record_self_write(key, own_hash, 1000);  // expires 3000

    // Transient sharing-violation / AV lock yields std::nullopt -> must never suppress or evict.
    const SyncDecision nullopt_clean = evaluate_watcher_event(
        tracker, key, clean, ExternalFileEvent::Modified, std::nullopt, 1050);
    check_decision(_ctx, nullopt_clean, SyncAction::AutoReload, SyncFlags{false, false, false});
    const SyncDecision nullopt_dirty = evaluate_watcher_event(
        tracker, key, dirty, ExternalFileEvent::Modified, std::nullopt, 1050);
    check_decision(_ctx, nullopt_dirty, SyncAction::SetExternalChangePending,
                   SyncFlags{true, false, true});
    CHECK_EQ(tracker.size(), std::size_t{1});

    // Follow-up readable bursts within TTL remain suppressed.
    const SyncDecision burst_mod =
        evaluate_watcher_event(tracker, key, clean, ExternalFileEvent::Modified, own_hash, 1100);
    check_decision(_ctx, burst_mod, SyncAction::Ignore, SyncFlags{false, false, false});
    const SyncDecision burst_reappear =
        evaluate_watcher_event(tracker, key, clean, ExternalFileEvent::Reappeared, own_hash, 1100);
    check_decision(_ctx, burst_reappear, SyncAction::Ignore, SyncFlags{false, false, false});
    CHECK_EQ(tracker.size(), std::size_t{1});
}

TEST(FileSyncPolicy, SaveThenLocalEditConflictDeleteRecreate_PreservesDirtyAndClearsStaleToken) {
    SelfWriteTracker tracker;
    const std::string_view key = "C:/Notes/Work.md";
    const std::uint64_t h1 = fnv1a_64("saved v1");
    const std::uint64_t h2 = fnv1a_64("external v2");

    // Step 1: Record self-write h1 at t = 1000 (expires 3000).
    tracker.record_self_write(key, h1, 1000);

    // Step 2: User edits locally (dirty); delayed OS burst for h1 must be ignored without conflict.
    const SyncFlags local_dirty{true, false, false};
    const SyncDecision d2 = evaluate_watcher_event(
        tracker, "c:\\notes\\work.md", local_dirty, ExternalFileEvent::Modified, h1, 1100);
    check_decision(_ctx, d2, SyncAction::Ignore, SyncFlags{true, false, false});
    CHECK_EQ(tracker.size(), std::size_t{1});

    // Step 3: External editor writes h2 -> raises conflict banner while preserving dirty.
    const SyncDecision d3 =
        evaluate_watcher_event(tracker, key, d2.next_flags, ExternalFileEvent::Modified, h2, 1200);
    check_decision(_ctx, d3, SyncAction::SetExternalChangePending, SyncFlags{true, false, true});

    // Step 4: Deleted preserves dirty, clears external_change_pending, and clears token.
    const SyncDecision d4 = evaluate_watcher_event(
        tracker, key, d3.next_flags, ExternalFileEvent::Deleted, std::nullopt, 1300);
    check_decision(_ctx, d4, SyncAction::MarkMissing, SyncFlags{true, true, false});
    CHECK(tracker.empty());

    // Step 5: Fresh token + duplicate Deleted must be idempotent Ignore AND still erase the token.
    tracker.record_self_write(key, h1, 1320);
    CHECK_EQ(tracker.size(), std::size_t{1});
    const SyncDecision d5 =
        evaluate_watcher_event(tracker, key, d4.next_flags, ExternalFileEvent::Deleted, h1, 1350);
    check_decision(_ctx, d5, SyncAction::Ignore, SyncFlags{true, true, false});
    CHECK(tracker.empty());

    // Step 6: File recreated on disk with h1 via Modified -> clears missing and sets conflict.
    const SyncDecision d6 =
        evaluate_watcher_event(tracker, key, d5.next_flags, ExternalFileEvent::Modified, h1, 1400);
    check_decision(_ctx, d6, SyncAction::ClearMissingAndSetConflict, SyncFlags{true, false, true});

    // Step 7: Follow-up Reappeared with h1 must NOT be ignored (duplicate Deleted cleared token).
    const SyncDecision d7 = evaluate_watcher_event(
        tracker, key, d6.next_flags, ExternalFileEvent::Reappeared, h1, 1450);
    check_decision(_ctx, d7, SyncAction::ClearMissingAndSetConflict, SyncFlags{true, false, true});
}

TEST(FileSyncPolicy, SaveRecreatingMissingNote_ClearsMissingThenSuppressesFollowUpBursts) {
    SelfWriteTracker tracker;
    const std::string_view key1 = "C:/Notes/CleanMissing.md";
    const std::string_view key2 = "C:/Notes/DirtyMissing.md";
    const std::uint64_t h1 = fnv1a_64("- [x] clean\r\n");
    const std::uint64_t h2 = fnv1a_64("- [x] dirty\r\n");
    const SyncFlags clean_missing{false, true, false};
    const SyncFlags dirty_missing{true, true, false};

    // Step 1: Record self-write for key1 at t = 1000 (expires 3000).
    tracker.record_self_write(key1, h1, 1000);

    // Step 2: Modified on Clean+Missing clears missing and keeps token live.
    const SyncDecision d2 = evaluate_watcher_event(
        tracker, "c:\\notes\\CLEANMISSING.MD", clean_missing, ExternalFileEvent::Modified, h1, 1020);
    check_decision(_ctx, d2, SyncAction::ClearMissingAndAutoReload,
                   SyncFlags{false, false, false});
    CHECK(d2.next_flags.is_clean());
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK(tracker.should_suppress(key1, h1, 1020));

    // Step 3: Follow-up bursts on key1 once missing is cleared are suppressed.
    const SyncDecision d3_reappear = evaluate_watcher_event(
        tracker, key1, d2.next_flags, ExternalFileEvent::Reappeared, h1, 1040);
    check_decision(_ctx, d3_reappear, SyncAction::Ignore, SyncFlags{false, false, false});
    const SyncDecision d3_mod =
        evaluate_watcher_event(tracker, key1, d2.next_flags, ExternalFileEvent::Modified, h1, 1060);
    check_decision(_ctx, d3_mod, SyncAction::Ignore, SyncFlags{false, false, false});
    CHECK_EQ(tracker.size(), std::size_t{1});

    // Step 4: Record self-write for key2 at t = 2000 (expires 4000).
    tracker.record_self_write(key2, h2, 2000);

    // Step 5: Reappeared on Dirty+Missing clears missing, sets conflict, and follow-up Modified is ignored.
    const SyncDecision d5 = evaluate_watcher_event(
        tracker, key2, dirty_missing, ExternalFileEvent::Reappeared, h2, 2020);
    check_decision(_ctx, d5, SyncAction::ClearMissingAndSetConflict, SyncFlags{true, false, true});
    CHECK(!d5.next_flags.is_clean());
    CHECK_EQ(tracker.size(), std::size_t{2});
    const SyncDecision d5_followup =
        evaluate_watcher_event(tracker, key2, d5.next_flags, ExternalFileEvent::Modified, h2, 2040);
    check_decision(_ctx, d5_followup, SyncAction::Ignore, SyncFlags{true, false, true});

    // Step 6: Missing flag overrides suppression for both Reappeared (clean) and Modified (dirty).
    const SyncDecision d6_reappear = evaluate_watcher_event(
        tracker, key1, clean_missing, ExternalFileEvent::Reappeared, h1, 1080);
    check_decision(_ctx, d6_reappear, SyncAction::ClearMissingAndAutoReload,
                   SyncFlags{false, false, false});
    const SyncDecision d6_mod = evaluate_watcher_event(
        tracker, key1, dirty_missing, ExternalFileEvent::Modified, h1, 1080);
    check_decision(_ctx, d6_mod, SyncAction::ClearMissingAndSetConflict,
                   SyncFlags{true, false, true});
    CHECK_EQ(tracker.size(), std::size_t{2});

    // Step 7: Past both expiries (t = 4001), accessing key2 evicts only key2; prune removes key1.
    const SyncFlags dirty_conflict{true, false, true};
    const SyncDecision d7 = evaluate_watcher_event(
        tracker, key2, dirty_conflict, ExternalFileEvent::Reappeared, h2, 4001);
    check_decision(_ctx, d7, SyncAction::ClearMissingAndSetConflict, SyncFlags{true, false, true});
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK_EQ(tracker.prune_expired(4001), std::size_t{1});
    CHECK(tracker.empty());
}

TEST(FileSyncPolicy, ExternalHashMismatchInvalidatesTokenBeforeRevert_ReloadsRevertedContent) {
    SelfWriteTracker tracker;
    const std::string_view key = "C:/Notes/Revert.md";
    const std::string_view other_key = "C:/Notes/Other.md";
    const std::uint64_t h1 = fnv1a_64("- [x] v1\r\n");
    const std::uint64_t h2 = fnv1a_64("- [x] v2\r\n");
    const SyncFlags clean{false, false, false};

    // Step 1: Record h1 at t = 1000 (default TTL -> expires 3000) for both keys.
    tracker.record_self_write(key, h1, 1000);
    tracker.record_self_write(other_key, h1, 1000);
    CHECK_EQ(tracker.size(), std::size_t{2});

    // Step 2: Self-write burst on key with h1 stays suppressed.
    const SyncDecision burst = evaluate_watcher_event(
        tracker, "c:\\notes\\revert.md", clean, ExternalFileEvent::Modified, h1, 1050);
    check_decision(_ctx, burst, SyncAction::Ignore, clean);
    CHECK_EQ(tracker.size(), std::size_t{2});

    // Step 3: External overwrite with h2 inside TTL reloads and invalidates key's stale h1 token.
    const SyncDecision overwrite = evaluate_watcher_event(
        tracker, "C:/Notes/./REVERT.MD", clean, ExternalFileEvent::Modified, h2, 1300);
    check_decision(_ctx, overwrite, SyncAction::AutoReload, clean);
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK(!tracker.should_suppress(key, h1, 1300));

    // Step 4: External revert back to h1 inside original TTL must reload (NOT be silently ignored).
    const SyncDecision revert =
        evaluate_watcher_event(tracker, key, clean, ExternalFileEvent::Modified, h1, 1500);
    check_decision(_ctx, revert, SyncAction::AutoReload, clean);

    // Step 5: other_key remained isolated until its own hash mismatch invalidates its token.
    const SyncDecision other_burst =
        evaluate_watcher_event(tracker, other_key, clean, ExternalFileEvent::Modified, h1, 1500);
    check_decision(_ctx, other_burst, SyncAction::Ignore, clean);

    const SyncDecision other_reappear_ext =
        evaluate_watcher_event(tracker, other_key, clean, ExternalFileEvent::Reappeared, h2, 1600);
    check_decision(_ctx, other_reappear_ext, SyncAction::ClearMissingAndAutoReload, clean);
    CHECK(tracker.empty());

    const SyncDecision other_reappear_orig =
        evaluate_watcher_event(tracker, other_key, clean, ExternalFileEvent::Reappeared, h1, 1700);
    check_decision(_ctx, other_reappear_orig, SyncAction::ClearMissingAndAutoReload, clean);
}

TEST(FileSyncPolicy, DirtyAndMissingHashMismatchInvalidatesTokenBeforeRevert) {
    SelfWriteTracker tracker;
    const std::string_view dirty_key = "C:/Notes/DirtyRevert.md";
    const std::string_view missing_key = "C:/Notes/MissingRevert.md";
    const std::uint64_t h1 = fnv1a_64("saved v1");
    const std::uint64_t h2 = fnv1a_64("external v2");
    const SyncFlags dirty{true, false, false};
    const SyncFlags clean_missing{false, true, false};

    // Dirty note: concrete hash mismatch sets conflict and invalidates active h1 token.
    tracker.record_self_write(dirty_key, h1, 1000);
    const SyncDecision dirty_ext =
        evaluate_watcher_event(tracker, dirty_key, dirty, ExternalFileEvent::Modified, h2, 1200);
    check_decision(_ctx, dirty_ext, SyncAction::SetExternalChangePending,
                   SyncFlags{true, false, true});
    CHECK(tracker.empty());
    CHECK(!tracker.should_suppress(dirty_key, h1, 1200));

    // Subsequent external revert back to h1 while still dirty must NOT be suppressed.
    const SyncDecision dirty_revert =
        evaluate_watcher_event(tracker, dirty_key, dirty, ExternalFileEvent::Modified, h1, 1300);
    check_decision(_ctx, dirty_revert, SyncAction::SetExternalChangePending,
                   SyncFlags{true, false, true});

    // Missing note: concrete hash mismatch clears missing, auto-reloads, and invalidates h1 token.
    tracker.record_self_write(missing_key, h1, 1000);
    const SyncDecision missing_ext = evaluate_watcher_event(
        tracker, missing_key, clean_missing, ExternalFileEvent::Modified, h2, 1200);
    check_decision(_ctx, missing_ext, SyncAction::ClearMissingAndAutoReload,
                   SyncFlags{false, false, false});
    CHECK(tracker.empty());
    CHECK(!tracker.should_suppress(missing_key, h1, 1200));

    // Subsequent external revert back to h1 now that missing is cleared must reload, not ignore.
    const SyncDecision missing_revert = evaluate_watcher_event(
        tracker, missing_key, missing_ext.next_flags, ExternalFileEvent::Modified, h1, 1300);
    check_decision(_ctx, missing_revert, SyncAction::AutoReload, SyncFlags{false, false, false});
}

TEST(FileSyncPolicy, BomInclusiveDiskSelfWriteHash_SuppressesBomBytesAndReloadsBomlessBytes) {
    SelfWriteTracker tracker;
    const std::string_view key = "C:\\Notes\\Utf8Bom.md";
    const std::string_view bom_free_body = "- [x] task with BOM\r\n";
    const std::string raw_disk_bytes = join_utf8_bom(bom_free_body, true);

    const std::uint64_t bom_inclusive_hash = fnv1a_64(raw_disk_bytes);
    const std::uint64_t bom_free_hash = fnv1a_64(bom_free_body);
    CHECK(bom_inclusive_hash != bom_free_hash);

    const SyncFlags clean{false, false, false};
    tracker.record_self_write(key, bom_inclusive_hash, 1000);

    // Raw BOM-prefixed disk read matching Pin Notes' own write must be suppressed.
    const SyncDecision self_burst = evaluate_watcher_event(
        tracker, key, clean, ExternalFileEvent::Modified, bom_inclusive_hash, 1100);
    check_decision(_ctx, self_burst, SyncAction::Ignore, clean);
    CHECK_EQ(tracker.size(), std::size_t{1});

    // External write with identical body but stripped BOM must mismatch and auto-reload.
    const SyncDecision bom_stripped = evaluate_watcher_event(
        tracker, key, clean, ExternalFileEvent::Modified, bom_free_hash, 1200);
    check_decision(_ctx, bom_stripped, SyncAction::AutoReload, clean);
    CHECK(tracker.empty());
}
