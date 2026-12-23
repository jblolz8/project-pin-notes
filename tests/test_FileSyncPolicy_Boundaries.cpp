#include "TestFramework.hpp"
#include "core/FileSyncPolicy.hpp"
#include "core/TextUtils.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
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

TEST(FileSyncPolicy, TrackerNumericAndZeroHashBoundaries) {
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    const SyncFlags clean{false, false, false};

    // Empty tracker prune at epoch zero and uint64 max.
    SelfWriteTracker empty_tracker;
    CHECK_EQ(empty_tracker.prune_expired(0), std::size_t{0});
    CHECK_EQ(empty_tracker.prune_expired(kMax), std::size_t{0});
    CHECK(empty_tracker.empty());
    CHECK_EQ(empty_tracker.size(), std::size_t{0});

    // Zero, max, and empty-file hashes compared against nullopt and neighbors.
    SelfWriteTracker hash_tracker;
    constexpr std::string_view kZeroKey = "c:\\notes\\zero.md";
    hash_tracker.record_self_write(kZeroKey, std::uint64_t{0}, 1000, 500);  // expires at 1500
    CHECK(!hash_tracker.should_suppress(kZeroKey, std::nullopt, 1500));
    CHECK(!hash_tracker.should_suppress(kZeroKey, std::uint64_t{1}, 1500));
    CHECK(hash_tracker.should_suppress(kZeroKey, std::uint64_t{0}, 1500));

    check_decision(_ctx,
                   evaluate_watcher_event(hash_tracker, kZeroKey, clean,
                                          ExternalFileEvent::Modified, std::uint64_t{0}, 1500),
                   SyncAction::Ignore, clean);
    check_decision(_ctx,
                   evaluate_watcher_event(hash_tracker, kZeroKey, clean,
                                          ExternalFileEvent::Modified, std::nullopt, 1500),
                   SyncAction::AutoReload, clean);
    CHECK_EQ(hash_tracker.size(), std::size_t{1});
    check_decision(_ctx,
                   evaluate_watcher_event(hash_tracker, kZeroKey, clean,
                                          ExternalFileEvent::Modified, std::uint64_t{0}, 1501),
                   SyncAction::AutoReload, clean);
    CHECK(hash_tracker.empty());
    CHECK_EQ(hash_tracker.size(), std::size_t{0});

    constexpr std::string_view kMaxKey = "c:\\notes\\max.md";
    hash_tracker.record_self_write(kMaxKey, kMax, 1000);  // expires at 3000
    CHECK(!hash_tracker.should_suppress(kMaxKey, std::nullopt, 1000));
    CHECK(!hash_tracker.should_suppress(kMaxKey, kMax - 1, 1000));
    CHECK(hash_tracker.should_suppress(kMaxKey, kMax, 1000));
    check_decision(_ctx,
                   evaluate_watcher_event(hash_tracker, kMaxKey, clean,
                                          ExternalFileEvent::Modified, std::nullopt, 1500),
                   SyncAction::AutoReload, clean);
    check_decision(_ctx,
                   evaluate_watcher_event(hash_tracker, kMaxKey, clean,
                                          ExternalFileEvent::Modified, kMax, 1500),
                   SyncAction::Ignore, clean);
    check_decision(_ctx,
                   evaluate_watcher_event(hash_tracker, kMaxKey, clean,
                                          ExternalFileEvent::Modified, kMax - 1, 1500),
                   SyncAction::AutoReload, clean);

    constexpr std::string_view kEmptyKey = "c:\\notes\\empty.md";
    const std::uint64_t empty_hash = fnv1a_64("");
    hash_tracker.record_self_write(kEmptyKey, empty_hash, 1000);  // expires at 3000
    CHECK(!hash_tracker.should_suppress(kEmptyKey, std::uint64_t{0}, 1000));
    CHECK(!hash_tracker.should_suppress(kEmptyKey, std::nullopt, 1000));
    CHECK(hash_tracker.should_suppress(kEmptyKey, empty_hash, 1000));
    check_decision(_ctx,
                   evaluate_watcher_event(hash_tracker, kEmptyKey, clean,
                                          ExternalFileEvent::Modified, std::nullopt, 1500),
                   SyncAction::AutoReload, clean);
    check_decision(_ctx,
                   evaluate_watcher_event(hash_tracker, kEmptyKey, clean,
                                          ExternalFileEvent::Modified, empty_hash, 1500),
                   SyncAction::Ignore, clean);
    check_decision(_ctx,
                   evaluate_watcher_event(hash_tracker, kEmptyKey, clean,
                                          ExternalFileEvent::Modified, std::uint64_t{0}, 1500),
                   SyncAction::AutoReload, clean);

    // Epoch zero timestamp with zero TTL and const should_suppress non-mutation.
    SelfWriteTracker epoch_tracker;
    constexpr std::string_view kEpochKey = "c:\\notes\\epoch.md";
    epoch_tracker.record_self_write(kEpochKey, std::uint64_t{42}, 0, 0);
    const SelfWriteTracker& const_epoch = epoch_tracker;
    CHECK(const_epoch.should_suppress(kEpochKey, std::uint64_t{42}, 0));
    CHECK(!const_epoch.should_suppress(kEpochKey, std::uint64_t{42}, 1));
    CHECK_EQ(epoch_tracker.size(), std::size_t{1});
    CHECK_EQ(epoch_tracker.prune_expired(0), std::size_t{0});
    CHECK_EQ(epoch_tracker.size(), std::size_t{1});
    CHECK_EQ(epoch_tracker.prune_expired(1), std::size_t{1});
    CHECK(epoch_tracker.empty());

    // Exact a == kMax - b vs a == kMax - b + 1 saturation edges.
    struct SaturationRow {
        std::uint64_t now_ms;
        std::uint64_t ttl_ms;
    };
    const std::array<SaturationRow, 5> kSatRows = {{
        {kMax - kDefaultSelfWriteTtlMs, kDefaultSelfWriteTtlMs},
        {kMax - kDefaultSelfWriteTtlMs + 1, kDefaultSelfWriteTtlMs},
        {0, kMax},
        {1, kMax - 1},
        {2, kMax - 1},
    }};
    SelfWriteTracker sat_tracker;
    for (std::size_t idx = 0; idx < kSatRows.size(); ++idx) {
        const std::string sat_key = "c:\\notes\\sat_" + std::to_string(idx) + ".md";
        const std::uint64_t sat_hash = std::uint64_t{100} + static_cast<std::uint64_t>(idx);
        sat_tracker.record_self_write(sat_key, sat_hash, kSatRows[idx].now_ms,
                                      kSatRows[idx].ttl_ms);
        CHECK(sat_tracker.should_suppress(sat_key, sat_hash, kMax));
    }
    CHECK_EQ(sat_tracker.prune_expired(kMax), std::size_t{0});
    CHECK_EQ(sat_tracker.size(), std::size_t{5});

    // Shortened TTL overwrite and backward now_ms (no unsigned underflow).
    SelfWriteTracker shrink_tracker;
    shrink_tracker.record_self_write("c:\\notes\\shrink.md", std::uint64_t{7}, 1000, 5000);
    shrink_tracker.record_self_write("C:/NOTES/SHRINK.MD", std::uint64_t{7}, 1050, 50);
    CHECK_EQ(shrink_tracker.size(), std::size_t{1});
    const SelfWriteTracker& const_shrink = shrink_tracker;
    CHECK(const_shrink.should_suppress("c:\\notes\\shrink.md", std::uint64_t{7}, 1100));
    CHECK(!const_shrink.should_suppress("c:\\notes\\shrink.md", std::uint64_t{7}, 1101));
    CHECK(const_shrink.should_suppress("c:\\notes\\shrink.md", std::uint64_t{7}, 0));
    CHECK_EQ(shrink_tracker.size(), std::size_t{1});
}

TEST(FileSyncPolicy, TrackerAdversarialAndUncPathKeyBoundaries) {
    SelfWriteTracker tracker;
    const std::uint64_t h_unc = fnv1a_64("unc");

    // Collapsed-to-empty relative spellings must never insert or match.
    const std::array<std::string_view, 3> kCollapsedKeys = {"./sub/..", "a/..", ".\\./."};
    for (std::string_view collapsed : kCollapsedKeys) {
        tracker.record_self_write(collapsed, h_unc, 1000);
        CHECK(tracker.empty());
        CHECK_EQ(tracker.size(), std::size_t{0});
        CHECK(!tracker.should_suppress(collapsed, h_unc, 1000));
        tracker.clear(collapsed);
        CHECK(tracker.empty());
    }

    // UNC share-root '..' clamping and slash/case normalization.
    tracker.record_self_write("\\\\Server\\Share\\sub\\..\\..\\note.md", h_unc, 1000);
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK(tracker.should_suppress("//SERVER/SHARE/./NOTE.MD", h_unc, 1500));
    CHECK(tracker.should_suppress("\\\\\\server\\\\share\\\\note.md", h_unc, 1500));
    tracker.clear("//server/share/note.md");
    CHECK(tracker.empty());

    // Embedded NUL byte isolation (length-preserving std::string_view keys).
    const std::string_view nul_key("C:\\notes\\a.md\0b.md", 18);
    const std::string_view prefix_key("C:\\notes\\a.md", 13);
    const std::uint64_t h_nul = fnv1a_64("nul-content");
    const std::uint64_t h_prefix = fnv1a_64("prefix-content");
    tracker.record_self_write(nul_key, h_nul, 1000);
    tracker.record_self_write(prefix_key, h_prefix, 1000);
    CHECK_EQ(tracker.size(), std::size_t{2});
    CHECK(tracker.should_suppress(nul_key, h_nul, 1500));
    CHECK(!tracker.should_suppress(nul_key, h_prefix, 1500));
    CHECK(tracker.should_suppress(prefix_key, h_prefix, 1500));
    CHECK(!tracker.should_suppress(prefix_key, h_nul, 1500));
    tracker.clear(prefix_key);
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK(!tracker.should_suppress(prefix_key, h_prefix, 1500));
    CHECK(tracker.should_suppress(nul_key, h_nul, 1500));
    tracker.clear(nul_key);
    CHECK(tracker.empty());

    // Format/XSS/template metacharacters and non-ASCII UTF-8 (ASCII-lowercase-only contract).
    const std::uint64_t h_meta = fnv1a_64("meta");
    tracker.record_self_write("C:\\Notes\\100%s%n<script>{{x}}'q'.md", h_meta, 1000);
    CHECK(tracker.should_suppress("c:/notes/100%s%n<script>{{x}}'q'.md", h_meta, 1500));
    tracker.clear("c:/notes/100%s%n<script>{{x}}'q'.md");

    const std::uint64_t h_utf8 = fnv1a_64("utf8");
    tracker.record_self_write("C:\\Notes\\caf\xC3\xA9.md", h_utf8, 1000);
    CHECK(tracker.should_suppress("c:/notes/caf\xC3\xA9.md", h_utf8, 1500));
    CHECK(!tracker.should_suppress("c:/notes/CAF\xC3\x89.md", h_utf8, 1500));
    tracker.clear("c:/notes/caf\xC3\xA9.md");
    CHECK(tracker.empty());

    // Truncated UTF-8 whitespace lead bytes must not read past end in is_blank_utf8.
    const std::uint64_t h_c2 = fnv1a_64("c2");
    const std::uint64_t h_e3 = fnv1a_64("e3");
    tracker.record_self_write("\xC2", h_c2, 1000);
    tracker.record_self_write("\xE3\x80", h_e3, 1000);
    CHECK_EQ(tracker.size(), std::size_t{2});
    CHECK(tracker.should_suppress("\xC2", h_c2, 1500));
    CHECK(!tracker.should_suppress("\xE3\x80", h_c2, 1500));
    CHECK(tracker.should_suppress("\xE3\x80", h_e3, 1500));
    tracker.clear("\xC2");
    tracker.clear("\xE3\x80");
    CHECK(tracker.empty());

    // Non-matching and blank clear() calls leave stored entries intact.
    const std::uint64_t h_keep = fnv1a_64("keep");
    tracker.record_self_write("C:\\Notes\\keep.md", h_keep, 1000);
    tracker.clear("");
    tracker.clear("   ");
    tracker.clear("./sub/..");
    tracker.clear("C:\\Notes\\other.md");
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK(tracker.should_suppress("C:\\Notes\\keep.md", h_keep, 1500));
}

TEST(FileSyncPolicy, EvaluateWatcherEventLazyEvictionAndBlankKeyBoundaries) {
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    const std::uint64_t own_hash = fnv1a_64("own");
    const std::uint64_t ext_hash = fnv1a_64("ext");

    SelfWriteTracker tracker;

    // Idempotent Deleted clears active token using alternate spelling and isolates sibling.
    tracker.record_self_write("C:\\Notes\\A.md", own_hash, 1000);
    tracker.record_self_write("C:\\Notes\\B.md", own_hash, 1000);
    CHECK_EQ(tracker.size(), std::size_t{2});

    check_decision(_ctx,
                   evaluate_watcher_event(tracker, "c:/notes/a.md", SyncFlags{true, true, false},
                                          ExternalFileEvent::Deleted, own_hash, 1200),
                   SyncAction::Ignore, SyncFlags{true, true, false});
    CHECK(!tracker.should_suppress("C:\\Notes\\A.md", own_hash, 1200));
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK(tracker.should_suppress("C:\\Notes\\B.md", own_hash, 1200));

    check_decision(_ctx,
                   evaluate_watcher_event(tracker, "C:\\Notes\\B.md", SyncFlags{true, false, true},
                                          ExternalFileEvent::Deleted, own_hash, 1250),
                   SyncAction::MarkMissing, SyncFlags{true, true, false});
    CHECK(tracker.empty());

    // Lazy eviction on Reappeared + nullopt, Modified + ext_hash, and kMax non-eviction.
    tracker.record_self_write("C:\\Notes\\E1.md", own_hash, 1000, 2000);  // expires at 3000
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, "C:\\Notes\\E1.md",
                                          SyncFlags{false, false, false},
                                          ExternalFileEvent::Reappeared, std::nullopt, 3001),
                   SyncAction::ClearMissingAndAutoReload, SyncFlags{false, false, false});
    CHECK(tracker.empty());

    tracker.record_self_write("C:\\Notes\\E2.md", own_hash, 1000, 2000);  // expires at 3000
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, "C:\\Notes\\E2.md",
                                          SyncFlags{true, false, false},
                                          ExternalFileEvent::Modified, ext_hash, 3001),
                   SyncAction::SetExternalChangePending, SyncFlags{true, false, true});
    CHECK(tracker.empty());

    tracker.record_self_write("C:\\Notes\\Max.md", own_hash, kMax, kMax);  // saturates at kMax
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, "C:\\Notes\\Max.md",
                                          SyncFlags{false, false, false},
                                          ExternalFileEvent::Modified, own_hash, kMax),
                   SyncAction::Ignore, SyncFlags{false, false, false});
    CHECK_EQ(tracker.size(), std::size_t{1});

    // Blank and dot-collapsing keys leave unrelated entries untouched.
    const std::array<std::string_view, 2> kBlankOrCollapsed = {"", "./sub/.."};
    for (std::string_view key : kBlankOrCollapsed) {
        check_decision(_ctx,
                       evaluate_watcher_event(tracker, key, SyncFlags{false, false, false},
                                              ExternalFileEvent::Modified, own_hash, 1500),
                       SyncAction::AutoReload, SyncFlags{false, false, false});
        check_decision(_ctx,
                       evaluate_watcher_event(tracker, key, SyncFlags{false, false, false},
                                              ExternalFileEvent::Deleted, std::nullopt, 1500),
                       SyncAction::MarkMissing, SyncFlags{false, true, false});
    }
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK(tracker.should_suppress("C:\\Notes\\Max.md", own_hash, kMax));
}

TEST(FileSyncPolicy, EvaluateExternalEventAndWatcherUnknownEnumFallback) {
    const std::array<ExternalFileEvent, 5> kUnknownEvents = {
        static_cast<ExternalFileEvent>(-1),
        static_cast<ExternalFileEvent>(3),
        static_cast<ExternalFileEvent>(99),
        static_cast<ExternalFileEvent>(std::numeric_limits<int>::min()),
        static_cast<ExternalFileEvent>(std::numeric_limits<int>::max()),
    };
    const std::array<SyncFlags, 2> kFlagStates = {
        SyncFlags{false, false, false},
        SyncFlags{true, true, true},
    };
    const std::array<bool, 2> kSuppressedStates = {false, true};

    for (ExternalFileEvent event : kUnknownEvents) {
        for (const SyncFlags& current : kFlagStates) {
            for (bool suppressed : kSuppressedStates) {
                check_decision(_ctx, evaluate_external_event(current, event, suppressed),
                               SyncAction::Ignore, current);
            }
        }
    }

    SelfWriteTracker tracker;
    constexpr std::string_view kKey = "C:\\Notes\\Unknown.md";
    const std::uint64_t hash = fnv1a_64("unknown-event");
    const SyncFlags flags{true, false, true};
    const auto unknown_event = static_cast<ExternalFileEvent>(99);

    tracker.record_self_write(kKey, hash, 1000, 2000);  // expires at 3000
    check_decision(_ctx, evaluate_watcher_event(tracker, kKey, flags, unknown_event, hash, 1500),
                   SyncAction::Ignore, flags);
    CHECK_EQ(tracker.size(), std::size_t{1});

    check_decision(_ctx, evaluate_watcher_event(tracker, kKey, flags, unknown_event, hash, 3001),
                   SyncAction::Ignore, flags);
    CHECK(tracker.empty());
}

TEST(FileSyncPolicy, LeadingUtf8BomPathKeysNormalizedAndBlankBomIgnored) {
    SelfWriteTracker tracker;
    const std::uint64_t h1 = fnv1a_64("bom-drive");
    const std::uint64_t h2 = fnv1a_64("bom-unc");
    const SyncFlags clean{false, false, false};

    // Single/double UTF-8 BOM alone or with whitespace must be ignored safely without inserting.
    const std::array<std::string_view, 4> kBlankBomKeys = {
        "\xEF\xBB\xBF",
        "\xEF\xBB\xBF   \t\r\n",
        "\xEF\xBB\xBF\xEF\xBB\xBF",
        "\xEF\xBB\xBF\xEF\xBB\xBF \xC2\xA0\xE3\x80\x80",
    };
    for (std::string_view blank_key : kBlankBomKeys) {
        tracker.record_self_write(blank_key, h1, 1000);
        CHECK(tracker.empty());
        CHECK_EQ(tracker.size(), std::size_t{0});
        CHECK(!tracker.should_suppress(blank_key, h1, 1000));
        check_decision(_ctx,
                       evaluate_watcher_event(tracker, blank_key, clean,
                                              ExternalFileEvent::Modified, h1, 1000),
                       SyncAction::AutoReload, clean);
        tracker.clear(blank_key);
    }

    // BOM-prefixed drive and UNC paths must match their BOM-free canonical keys across all ops.
    tracker.record_self_write("\xEF\xBB\xBF" "C:\\Notes\\Todo.md", h1, 1000);
    tracker.record_self_write("\xEF\xBB\xBF\xEF\xBB\xBF" "//Server/Share/Dir/../Todo.md", h2, 1000);
    CHECK_EQ(tracker.size(), std::size_t{2});

    CHECK(tracker.should_suppress("c:\\notes\\todo.md", h1, 1500));
    CHECK(tracker.should_suppress("\xEF\xBB\xBF\xEF\xBB\xBF" "c:/notes/./TODO.MD", h1, 1500));
    CHECK(tracker.should_suppress("\\\\server\\share\\todo.md", h2, 1500));
    CHECK(tracker.should_suppress("\xEF\xBB\xBF" "\\\\SERVER\\SHARE\\TODO.MD", h2, 1500));

    check_decision(_ctx,
                   evaluate_watcher_event(tracker, "c:\\notes\\todo.md", clean,
                                          ExternalFileEvent::Modified, h1, 1600),
                   SyncAction::Ignore, clean);
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, "\xEF\xBB\xBF" "\\\\server\\share\\todo.md",
                                          clean, ExternalFileEvent::Reappeared, h2, 1600),
                   SyncAction::Ignore, clean);

    tracker.clear("\xEF\xBB\xBF" "c:/notes/todo.md");
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK(!tracker.should_suppress("c:\\notes\\todo.md", h1, 1600));
    CHECK(tracker.should_suppress("\\\\server\\share\\todo.md", h2, 1600));

    tracker.clear("\\\\server\\share\\todo.md");
    CHECK(tracker.empty());
}

TEST(FileSyncPolicy, SaturatedMaxTokenImmediatelyEvictedByMismatchOrDelete) {
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    const std::uint64_t own_hash = fnv1a_64("max-own");
    const std::uint64_t ext_hash = fnv1a_64("max-ext");
    const SyncFlags clean{false, false, false};

    SelfWriteTracker tracker;
    constexpr std::string_view kKeyA = "C:\\Notes\\MaxMismatch.md";
    constexpr std::string_view kKeyB = "C:\\Notes\\MaxDelete.md";

    tracker.record_self_write(kKeyA, own_hash, kMax, kMax);
    tracker.record_self_write(kKeyB, own_hash, kMax, kMax);
    CHECK_EQ(tracker.size(), std::size_t{2});
    CHECK_EQ(tracker.prune_expired(kMax), std::size_t{0});

    // Concrete hash mismatch immediately evicts key A even at UINT64_MAX.
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, kKeyA, clean, ExternalFileEvent::Modified,
                                          ext_hash, kMax),
                   SyncAction::AutoReload, clean);
    CHECK_EQ(tracker.size(), std::size_t{1});
    CHECK(!tracker.should_suppress(kKeyA, own_hash, kMax));
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, kKeyA, clean, ExternalFileEvent::Modified,
                                          own_hash, kMax),
                   SyncAction::AutoReload, clean);

    // Deleted immediately evicts key B even at UINT64_MAX.
    check_decision(_ctx,
                   evaluate_watcher_event(tracker, kKeyB, clean, ExternalFileEvent::Deleted,
                                          own_hash, kMax),
                   SyncAction::MarkMissing, SyncFlags{false, true, false});
    CHECK(tracker.empty());
    CHECK(!tracker.should_suppress(kKeyB, own_hash, kMax));
}
