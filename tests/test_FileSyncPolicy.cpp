#include "TestFramework.hpp"
#include "core/FileSyncPolicy.hpp"
#include "core/TextUtils.hpp"

#include <cstdint>
#include <limits>
#include <optional>
#include <string>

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

TEST(FileSyncPolicy, ExhaustiveTruthTableModified) {
    for (int d = 0; d < 2; ++d) {
        for (int m = 0; m < 2; ++m) {
            for (int p = 0; p < 2; ++p) {
                for (int s = 0; s < 2; ++s) {
                    const SyncFlags current{d != 0, m != 0, p != 0};
                    const bool suppressed = (s != 0);
                    const SyncDecision decision =
                        evaluate_external_event(current, ExternalFileEvent::Modified, suppressed);

                    if (suppressed && !current.missing) {
                        check_decision(_ctx, decision, SyncAction::Ignore, current);
                    } else if (current.missing) {
                        if (!current.dirty) {
                            check_decision(_ctx, decision, SyncAction::ClearMissingAndAutoReload,
                                           SyncFlags{false, false, false});
                        } else {
                            check_decision(_ctx, decision, SyncAction::ClearMissingAndSetConflict,
                                           SyncFlags{true, false, true});
                        }
                    } else if (!current.dirty) {
                        check_decision(_ctx, decision, SyncAction::AutoReload,
                                       SyncFlags{false, false, false});
                    } else {
                        check_decision(_ctx, decision, SyncAction::SetExternalChangePending,
                                       SyncFlags{true, false, true});
                    }
                }
            }
        }
    }
}

TEST(FileSyncPolicy, ExhaustiveTruthTableDeleted) {
    for (int d = 0; d < 2; ++d) {
        for (int m = 0; m < 2; ++m) {
            for (int p = 0; p < 2; ++p) {
                for (int s = 0; s < 2; ++s) {
                    const SyncFlags current{d != 0, m != 0, p != 0};
                    const bool suppressed = (s != 0);
                    const SyncFlags expected_flags{current.dirty, true, false};
                    const SyncAction expected_action =
                        (current == expected_flags) ? SyncAction::Ignore : SyncAction::MarkMissing;

                    const SyncDecision decision =
                        evaluate_external_event(current, ExternalFileEvent::Deleted, suppressed);
                    check_decision(_ctx, decision, expected_action, expected_flags);
                }
            }
        }
    }
}

TEST(FileSyncPolicy, ExhaustiveTruthTableReappeared) {
    for (int d = 0; d < 2; ++d) {
        for (int m = 0; m < 2; ++m) {
            for (int p = 0; p < 2; ++p) {
                for (int s = 0; s < 2; ++s) {
                    const SyncFlags current{d != 0, m != 0, p != 0};
                    const bool suppressed = (s != 0);
                    const SyncDecision decision =
                        evaluate_external_event(current, ExternalFileEvent::Reappeared, suppressed);

                    if (suppressed && !current.missing) {
                        check_decision(_ctx, decision, SyncAction::Ignore, current);
                    } else if (!current.dirty) {
                        check_decision(_ctx, decision, SyncAction::ClearMissingAndAutoReload,
                                       SyncFlags{false, false, false});
                    } else {
                        check_decision(_ctx, decision, SyncAction::ClearMissingAndSetConflict,
                                       SyncFlags{true, false, true});
                    }
                }
            }
        }
    }
}

TEST(FileSyncPolicy, TrackerCanonicalizesPathsAndIgnoresBlankKeys) {
    SelfWriteTracker tracker;
    CHECK(tracker.empty());
    CHECK_EQ(tracker.size(), std::size_t{0});

    const std::uint64_t hash = fnv1a_64("- [x] bought milk\r\n");

    // Blank / empty / dot-only keys are ignored safely without inserting.
    tracker.record_self_write("", hash, 1000);
    tracker.record_self_write("   \t\r\n", hash, 1000);
    tracker.record_self_write("\xC2\xA0\xE3\x80\x80", hash, 1000);
    tracker.record_self_write(".", hash, 1000);
    CHECK(tracker.empty());
    CHECK_EQ(tracker.size(), std::size_t{0});
    CHECK(!tracker.should_suppress("", hash, 1000));
    CHECK(!tracker.should_suppress("   ", hash, 1000));
    CHECK(!tracker.should_suppress(".", hash, 1000));

    // Path canonicalization matches across slash direction, case, and dot segments.
    tracker.record_self_write("C:/Users/Test/../Notes/./Todo.MD", hash, 1000);
    CHECK(!tracker.empty());
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK(tracker.should_suppress("c:\\users\\notes\\todo.md", hash, 1500));
    CHECK(tracker.should_suppress("C:\\USERS\\NOTES\\TODO.MD", hash, 3000));

    // Updating the same canonical path replaces the entry instead of duplicating.
    const std::uint64_t hash2 = fnv1a_64("- [ ] bought milk\r\n");
    tracker.record_self_write("c:\\users\\notes\\todo.md", hash2, 2000);
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK(!tracker.should_suppress("C:/Users/Notes/Todo.md", hash, 2500));
    CHECK(tracker.should_suppress("C:/Users/Notes/Todo.md", hash2, 4000));

    // Clearing with an equivalent non-canonical spelling removes the entry.
    tracker.clear("C:/Users/Notes/./TODO.MD");
    CHECK(tracker.empty());
    CHECK_EQ(tracker.size(), std::size_t{0});
}

TEST(FileSyncPolicy, TrackerTtlBoundariesAndHashVerification) {
    SelfWriteTracker tracker;
    const std::string_view key = "c:\\docs\\plan.md";
    const std::uint64_t own_hash = fnv1a_64("pin notes content");
    const std::uint64_t external_hash = fnv1a_64("external editor content");

    tracker.record_self_write(key, own_hash, 1000);  // default 2000ms -> expires at 3000

    // Inside TTL with matching hash -> suppressed (inclusive boundary at 3000).
    CHECK(tracker.should_suppress(key, own_hash, 1000));
    CHECK(tracker.should_suppress(key, own_hash, 2999));
    CHECK(tracker.should_suppress(key, own_hash, 3000));

    // Inside TTL with mismatched hash or nullopt -> NEVER suppressed!
    CHECK(!tracker.should_suppress(key, external_hash, 1500));
    CHECK(!tracker.should_suppress(key, std::nullopt, 1500));

    // Past TTL (even 1ms after) -> never suppressed even with matching hash.
    CHECK(!tracker.should_suppress(key, own_hash, 3001));

    // Explicit zero TTL matches only at exact timestamp and expires at +1.
    tracker.record_self_write(key, own_hash, 5000, 0);
    CHECK(tracker.should_suppress(key, own_hash, 5000));
    CHECK(!tracker.should_suppress(key, own_hash, 5001));
}

TEST(FileSyncPolicy, TrackerSaturatingTtlPreventsUint64Overflow) {
    SelfWriteTracker tracker;
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    const std::uint64_t hash = fnv1a_64("overflow-safe");

    // Near UINT64_MAX + default 2000ms must saturate at UINT64_MAX, never wrap around.
    tracker.record_self_write("c:\\notes\\a.md", hash, kMax - 500);
    CHECK(tracker.should_suppress("c:\\notes\\a.md", hash, kMax - 500));
    CHECK(tracker.should_suppress("c:\\notes\\a.md", hash, kMax - 1));
    CHECK(tracker.should_suppress("c:\\notes\\a.md", hash, kMax));

    // Arbitrary now_ms + UINT64_MAX ttl must also saturate safely.
    tracker.record_self_write("c:\\notes\\b.md", hash, 12345, kMax);
    CHECK(tracker.should_suppress("c:\\notes\\b.md", hash, kMax));

    // UINT64_MAX + UINT64_MAX must saturate safely.
    tracker.record_self_write("c:\\notes\\c.md", hash, kMax, kMax);
    CHECK(tracker.should_suppress("c:\\notes\\c.md", hash, kMax));
    CHECK_EQ(tracker.prune_expired(kMax), std::size_t{0});
    CHECK_EQ(tracker.size(), std::size_t{3});
}

TEST(FileSyncPolicy, TrackerPruneExpiredOnlyRemovesExpiredEntries) {
    SelfWriteTracker tracker;
    const std::uint64_t h1 = fnv1a_64("one");
    const std::uint64_t h2 = fnv1a_64("two");
    const std::uint64_t h3 = fnv1a_64("three");

    tracker.record_self_write("c:\\notes\\1.md", h1, 1000, 500);   // expires 1500
    tracker.record_self_write("c:\\notes\\2.md", h2, 1000, 1000);  // expires 2000
    tracker.record_self_write("c:\\notes\\3.md", h3, 1000, 2000);  // expires 3000
    CHECK_EQ(tracker.size(), std::size_t{3});

    // At t=1500, entry 1 is still valid (inclusive boundary).
    CHECK_EQ(tracker.prune_expired(1500), std::size_t{0});
    CHECK_EQ(tracker.size(), std::size_t{3});

    // At t=2000, entry 1 is expired (1500 < 2000), entries 2 and 3 remain.
    CHECK_EQ(tracker.prune_expired(2000), std::size_t{1});
    CHECK_EQ(tracker.size(), std::size_t{2});
    CHECK(!tracker.should_suppress("c:\\notes\\1.md", h1, 2000));
    CHECK(tracker.should_suppress("c:\\notes\\2.md", h2, 2000));
    CHECK(tracker.should_suppress("c:\\notes\\3.md", h3, 2000));

    // At t=3001, all remaining entries are expired.
    CHECK_EQ(tracker.prune_expired(3001), std::size_t{2});
    CHECK(tracker.empty());
}

TEST(FileSyncPolicy, EvaluateWatcherEventMultiBurstAndConcurrentExternalEdit) {
    SelfWriteTracker tracker;
    const std::string_view key = "C:/Notes/Todo.md";
    const std::uint64_t own_hash = fnv1a_64("- [x] item\r\n");
    const std::uint64_t ext_hash = fnv1a_64("- [x] item\r\n- [ ] added externally\r\n");
    const SyncFlags clean{false, false, false};
    const SyncFlags dirty{true, false, false};

    tracker.record_self_write(key, own_hash, 1000);  // expires at 3000

    // Multiple consecutive OS watcher bursts for the same self-write stay suppressed.
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, "c:\\notes\\todo.md", clean,
                                          ExternalFileEvent::Modified, own_hash, 1010),
                   SyncAction::Ignore, clean);
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, "c:\\notes\\todo.md", clean,
                                          ExternalFileEvent::Reappeared, own_hash, 1040),
                   SyncAction::Ignore, clean);
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, "c:\\notes\\todo.md", clean,
                                          ExternalFileEvent::Modified, own_hash, 3000),
                   SyncAction::Ignore, clean);
    CHECK_EQ(tracker.size(), std::size_t{1});

    // Concurrent external edit INSIDE TTL with different hash is NOT suppressed!
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, key, clean, ExternalFileEvent::Modified,
                                          ext_hash, 1500),
                   SyncAction::AutoReload, SyncFlags{false, false, false});
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, key, dirty, ExternalFileEvent::Modified,
                                          ext_hash, 1500),
                   SyncAction::SetExternalChangePending, SyncFlags{true, false, true});

    // Unreadable/missing hash (nullopt) inside TTL is NOT suppressed.
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, key, clean, ExternalFileEvent::Modified,
                                          std::nullopt, 1600),
                   SyncAction::AutoReload, SyncFlags{false, false, false});

    // Past TTL: notification is NOT suppressed AND expired token is evicted on access.
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, key, clean, ExternalFileEvent::Modified,
                                          own_hash, 3001),
                   SyncAction::AutoReload, SyncFlags{false, false, false});
    CHECK(tracker.empty());
}

TEST(FileSyncPolicy, EvaluateWatcherEventDeleteClearsTokenAndAllowsRecovery) {
    SelfWriteTracker tracker;
    const std::string_view key = "C:\\Notes\\Daily.md";
    const std::uint64_t own_hash = fnv1a_64("saved text");
    const SyncFlags clean{false, false, false};

    tracker.record_self_write(key, own_hash, 1000);  // expires at 3000
    CHECK_EQ(tracker.size(), std::size_t{1});

    // Deleted inside TTL is NEVER suppressed and immediately clears the self-write token.
    const SyncDecision del =
        evaluate_watcher_event(tracker, key, clean, ExternalFileEvent::Deleted, std::nullopt, 1200);
    check_decision(_ctx, del, SyncAction::MarkMissing, SyncFlags{false, true, false});
    CHECK(tracker.empty());

    // Duplicate Deleted notification is idempotent.
    const SyncDecision dup_del = evaluate_watcher_event(
        tracker, key, del.next_flags, ExternalFileEvent::Deleted, std::nullopt, 1250);
    check_decision(_ctx, dup_del, SyncAction::Ignore, SyncFlags{false, true, false});

    // Reappearing after delete recovers cleanly even if content hash matches old self-write.
    const SyncDecision reappeared = evaluate_watcher_event(
        tracker, key, del.next_flags, ExternalFileEvent::Reappeared, own_hash, 1300);
    check_decision(_ctx, reappeared, SyncAction::ClearMissingAndAutoReload,
                   SyncFlags{false, false, false});

    // Dirty + Missing reappearing clears missing and raises conflict banner.
    const SyncFlags dirty_missing{true, true, false};
    const SyncDecision dirty_reappeared = evaluate_watcher_event(
        tracker, key, dirty_missing, ExternalFileEvent::Reappeared, own_hash, 1400);
    check_decision(_ctx, dirty_reappeared, SyncAction::ClearMissingAndSetConflict,
                   SyncFlags{true, false, true});
}
