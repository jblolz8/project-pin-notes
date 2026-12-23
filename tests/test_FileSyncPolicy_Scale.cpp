#include "TestFramework.hpp"
#include "core/FileSyncPolicy.hpp"
#include "core/TextUtils.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

using namespace pin_notes::core;

namespace {

constexpr std::uint64_t kMaxU64 = std::numeric_limits<std::uint64_t>::max();

constexpr std::uint64_t saturating_add_u64(std::uint64_t a, std::uint64_t b) noexcept {
    return (a > kMaxU64 - b) ? kMaxU64 : (a + b);
}

std::string make_canonical_path(bool is_unc, std::size_t bucket, std::size_t index) {
    const std::string bucket_str = std::to_string(bucket);
    const std::string index_str = std::to_string(index);
    if (is_unc) {
        return "\\\\fileserver\\share\\bucket_" + bucket_str + "\\note_" + index_str + ".md";
    }
    return "c:\\notes\\bucket_" + bucket_str + "\\note_" + index_str + ".md";
}

std::string make_display_path(bool is_unc, std::size_t bucket, std::size_t index) {
    const std::string bucket_str = std::to_string(bucket);
    const std::string index_str = std::to_string(index);
    if (is_unc) {
        return "\\\\Fileserver\\Share\\Bucket_" + bucket_str + "\\Note_" + index_str + ".md";
    }
    return "C:\\Notes\\Bucket_" + bucket_str + "\\Note_" + index_str + ".md";
}

std::string make_alias_path(bool is_unc,
                            std::size_t bucket,
                            std::size_t index,
                            std::size_t variant) {
    const std::string bucket_str = std::to_string(bucket);
    const std::string index_str = std::to_string(index);
    switch (variant % 4) {
        case 0:
            return make_display_path(is_unc, bucket, index);
        case 1:
            if (is_unc) {
                return "//fileserver/share/BUCKET_" + bucket_str + "/NOTE_" + index_str + ".MD";
            }
            return "c:/NOTES/BUCKET_" + bucket_str + "/NOTE_" + index_str + ".MD";
        case 2:
            if (is_unc) {
                return "//FileServer/SHARE/./Bucket_" + bucket_str + "/sub/../note_" + index_str +
                       ".md";
            }
            return "C:/Notes/./bucket_" + bucket_str + "/sub/../Note_" + index_str + ".MD";
        case 3:
        default:
            if (is_unc) {
                return "\\\\FILESERVER/share/./BUCKET_" + bucket_str + "/temp/../Note_" +
                       index_str + ".mD";
            }
            return "c:\\notes\\temp\\..\\bucket_" + bucket_str + "\\./note_" + index_str + ".Md";
    }
}

std::string make_deep_alias_path(bool is_unc,
                                 std::size_t bucket,
                                 std::size_t index,
                                 std::size_t depth_pairs) {
    std::string out;
    out.reserve(64 + depth_pairs * 12 + 32);
    if (is_unc) {
        out.append("//Fileserver/Share/Bucket_");
    } else {
        out.append("C:/Notes/Bucket_");
    }
    out.append(std::to_string(bucket));
    out.push_back('/');
    for (std::size_t seg = 0; seg < depth_pairs; ++seg) {
        out.append("dir_");
        out.append(std::to_string(seg));
        out.append("/../");
    }
    out.append("Note_");
    out.append(std::to_string(index));
    out.append(".md");
    return out;
}

std::uint64_t pack_decision(const SyncDecision& decision) noexcept {
    std::uint64_t bits = static_cast<std::uint64_t>(decision.action) << 3;
    if (decision.next_flags.dirty) {
        bits |= 1ULL;
    }
    if (decision.next_flags.missing) {
        bits |= 2ULL;
    }
    if (decision.next_flags.external_change_pending) {
        bits |= 4ULL;
    }
    return bits;
}

enum class OracleOpKind : std::uint64_t {
    RecordSelfWrite = 0,
    ShouldSuppress = 1,
    Clear = 2,
    PruneExpired = 3,
    EvaluateWatcherEvent = 4,
};

enum class TimeMode {
    Raw,
    EntryExpiry,
    EntryExpiryPlusOne,
};

enum class SuppressHashMode {
    Current,
    CurrentXorOne,
    Zero,
    MaxU64,
    NullOpt,
};

enum class EvalHashMode {
    NullOpt,
    MatchCurrent,
    MismatchCurrent,
    ExpiredLookup,
};

struct OracleEntry {
    std::uint64_t expires_at_ms = 0;
    std::uint64_t content_hash = 0;
};

struct ScheduledOp {
    OracleOpKind kind = OracleOpKind::RecordSelfWrite;
    bool is_noop = false;
    std::size_t noop_idx = 0;
    std::size_t key_idx = 0;
    std::size_t alias_idx = 0;
    TimeMode time_mode = TimeMode::Raw;
    std::uint64_t raw_now_ms = 0;
    std::uint64_t ttl_ms = 0;
    std::uint64_t content_hash = 0;
    std::uint64_t fallback_hash = 0;
    SuppressHashMode suppress_hash_mode = SuppressHashMode::Current;
    ExternalFileEvent event = ExternalFileEvent::Modified;
    SyncFlags flags{};
    EvalHashMode eval_hash_mode = EvalHashMode::NullOpt;
};

constexpr std::array<std::string_view, 7> kNoopKeys{{
    "",
    "   \t\r\n",
    "\xC2\xA0",
    "\xE3\x80\x80",
    ".",
    "./.",
    " \xC2\xA0\xE3\x80\x80 ",
}};

std::uint64_t resolve_timestamp(const std::map<std::string, OracleEntry>& oracle,
                                const std::string& canonical_key,
                                const ScheduledOp& op) {
    if (op.time_mode == TimeMode::Raw || canonical_key.empty()) {
        return op.raw_now_ms;
    }
    const auto it = oracle.find(canonical_key);
    if (it == oracle.end()) {
        return op.raw_now_ms;
    }
    if (op.time_mode == TimeMode::EntryExpiry) {
        return it->second.expires_at_ms;
    }
    return (it->second.expires_at_ms < kMaxU64) ? (it->second.expires_at_ms + 1ULL)
                                                : op.raw_now_ms;
}

std::optional<std::uint64_t> resolve_suppress_hash(
    const std::map<std::string, OracleEntry>& oracle,
    const std::string& canonical_key,
    const ScheduledOp& op) {
    std::uint64_t base_hash = op.fallback_hash;
    if (!canonical_key.empty()) {
        const auto it = oracle.find(canonical_key);
        if (it != oracle.end()) {
            base_hash = it->second.content_hash;
        }
    }
    switch (op.suppress_hash_mode) {
        case SuppressHashMode::Current:
            return base_hash;
        case SuppressHashMode::CurrentXorOne:
            return base_hash ^ 1ULL;
        case SuppressHashMode::Zero:
            return std::uint64_t{0};
        case SuppressHashMode::MaxU64:
            return kMaxU64;
        case SuppressHashMode::NullOpt:
            return std::nullopt;
    }
    return std::nullopt;
}

SyncDecision oracle_evaluate_event(std::map<std::string, OracleEntry>& oracle,
                                   const std::string& canonical_key,
                                   SyncFlags current,
                                   ExternalFileEvent event,
                                   std::optional<std::uint64_t> disk_hash,
                                   std::uint64_t now_ms) {
    bool suppressed = false;
    if (event == ExternalFileEvent::Deleted) {
        if (!canonical_key.empty()) {
            oracle.erase(canonical_key);
        }
    } else if (!canonical_key.empty()) {
        const auto it = oracle.find(canonical_key);
        if (it != oracle.end()) {
            if (now_ms > it->second.expires_at_ms) {
                oracle.erase(it);
            } else if (disk_hash.has_value()) {
                if (*disk_hash == it->second.content_hash) {
                    suppressed = true;
                } else {
                    oracle.erase(it);
                }
            }
        }
    }

    switch (event) {
        case ExternalFileEvent::Modified:
            if (suppressed && !current.missing) {
                return SyncDecision{SyncAction::Ignore, current};
            }
            if (current.missing) {
                return current.dirty ? SyncDecision{SyncAction::ClearMissingAndSetConflict,
                                                    SyncFlags{true, false, true}}
                                     : SyncDecision{SyncAction::ClearMissingAndAutoReload,
                                                    SyncFlags{false, false, false}};
            }
            return current.dirty
                       ? SyncDecision{SyncAction::SetExternalChangePending,
                                      SyncFlags{true, false, true}}
                       : SyncDecision{SyncAction::AutoReload, SyncFlags{false, false, false}};

        case ExternalFileEvent::Deleted: {
            const SyncFlags next{current.dirty, true, false};
            return (current == next) ? SyncDecision{SyncAction::Ignore, next}
                                     : SyncDecision{SyncAction::MarkMissing, next};
        }

        case ExternalFileEvent::Reappeared:
            if (suppressed && !current.missing) {
                return SyncDecision{SyncAction::Ignore, current};
            }
            return current.dirty ? SyncDecision{SyncAction::ClearMissingAndSetConflict,
                                                SyncFlags{true, false, true}}
                                 : SyncDecision{SyncAction::ClearMissingAndAutoReload,
                                                SyncFlags{false, false, false}};
    }
    return SyncDecision{SyncAction::Ignore, current};
}

std::vector<std::uint64_t> execute_differential_schedule(
    pin_notes::test::TestContext& _ctx,
    const std::vector<ScheduledOp>& ops,
    const std::vector<std::string>& canonical_keys,
    const std::vector<std::array<std::string, 4>>& alias_tables,
    SelfWriteTracker& tracker) {
    std::map<std::string, OracleEntry> oracle;
    std::vector<std::uint64_t> transcript;
    transcript.reserve(ops.size() * 4);

    for (const ScheduledOp& op : ops) {
        const std::string empty_key;
        const std::string& oracle_key = op.is_noop ? empty_key : canonical_keys[op.key_idx];
        const std::string_view alias_key =
            op.is_noop ? kNoopKeys[op.noop_idx]
                       : std::string_view{alias_tables[op.key_idx][op.alias_idx]};
        const std::uint64_t now_ms = resolve_timestamp(oracle, oracle_key, op);
        std::uint64_t outcome_word = 0;

        switch (op.kind) {
            case OracleOpKind::RecordSelfWrite:
                tracker.record_self_write(alias_key, op.content_hash, now_ms, op.ttl_ms);
                if (!oracle_key.empty()) {
                    oracle.insert_or_assign(
                        oracle_key,
                        OracleEntry{saturating_add_u64(now_ms, op.ttl_ms), op.content_hash});
                }
                break;

            case OracleOpKind::ShouldSuppress: {
                const std::optional<std::uint64_t> disk_hash =
                    resolve_suppress_hash(oracle, oracle_key, op);
                const bool actual = tracker.should_suppress(alias_key, disk_hash, now_ms);
                bool expected = false;
                if (!oracle_key.empty()) {
                    const auto it = oracle.find(oracle_key);
                    if (it != oracle.end() && now_ms <= it->second.expires_at_ms &&
                        disk_hash.has_value() && *disk_hash == it->second.content_hash) {
                        expected = true;
                    }
                }
                CHECK_EQ(actual, expected);
                outcome_word = actual ? 1ULL : 0ULL;
                break;
            }

            case OracleOpKind::Clear:
                tracker.clear(alias_key);
                if (!oracle_key.empty()) {
                    oracle.erase(oracle_key);
                }
                break;

            case OracleOpKind::PruneExpired: {
                const std::size_t actual_erased = tracker.prune_expired(now_ms);
                std::size_t expected_erased = 0;
                for (auto it = oracle.begin(); it != oracle.end();) {
                    if (now_ms > it->second.expires_at_ms) {
                        it = oracle.erase(it);
                        ++expected_erased;
                    } else {
                        ++it;
                    }
                }
                CHECK_EQ(actual_erased, expected_erased);
                outcome_word = static_cast<std::uint64_t>(actual_erased);
                break;
            }

            case OracleOpKind::EvaluateWatcherEvent: {
                std::uint64_t eval_now_ms = now_ms;
                std::optional<std::uint64_t> disk_hash = std::nullopt;
                if (op.event == ExternalFileEvent::Deleted) {
                    disk_hash = resolve_suppress_hash(oracle, oracle_key, op);
                } else {
                    const auto it =
                        oracle_key.empty() ? oracle.end() : oracle.find(oracle_key);
                    switch (op.eval_hash_mode) {
                        case EvalHashMode::NullOpt:
                            disk_hash = std::nullopt;
                            break;
                        case EvalHashMode::MatchCurrent:
                            disk_hash = (it != oracle.end())
                                            ? std::optional<std::uint64_t>{it->second.content_hash}
                                            : std::optional<std::uint64_t>{op.fallback_hash};
                            break;
                        case EvalHashMode::MismatchCurrent:
                            disk_hash =
                                (it != oracle.end())
                                    ? std::optional<std::uint64_t>{it->second.content_hash ^ 1ULL}
                                    : std::optional<std::uint64_t>{op.fallback_hash};
                            break;
                        case EvalHashMode::ExpiredLookup:
                            if (it != oracle.end() && it->second.expires_at_ms < kMaxU64) {
                                eval_now_ms = it->second.expires_at_ms + 1ULL;
                                disk_hash = op.fallback_hash;
                            } else {
                                disk_hash = std::nullopt;
                            }
                            break;
                    }
                }

                const SyncDecision actual = evaluate_watcher_event(
                    tracker, alias_key, op.flags, op.event, disk_hash, eval_now_ms);
                const SyncDecision expected = oracle_evaluate_event(
                    oracle, oracle_key, op.flags, op.event, disk_hash, eval_now_ms);
                CHECK_EQ(actual.action, expected.action);
                CHECK_EQ(actual.next_flags.dirty, expected.next_flags.dirty);
                CHECK_EQ(actual.next_flags.missing, expected.next_flags.missing);
                CHECK_EQ(actual.next_flags.external_change_pending,
                         expected.next_flags.external_change_pending);
                CHECK(actual == expected);
                outcome_word = pack_decision(actual);
                break;
            }
        }

        CHECK_EQ(tracker.size(), oracle.size());
        CHECK_EQ(tracker.empty(), oracle.empty());
        transcript.push_back(static_cast<std::uint64_t>(op.kind));
        transcript.push_back(outcome_word);
        transcript.push_back(static_cast<std::uint64_t>(tracker.size()));
        transcript.push_back(tracker.empty() ? 1ULL : 0ULL);
    }

    return transcript;
}

void check_transition_invariants(pin_notes::test::TestContext& _ctx,
                                 SyncFlags prev_flags,
                                 const SyncDecision& decision) {
    CHECK(!(decision.next_flags.missing && decision.next_flags.external_change_pending));
    CHECK(!decision.next_flags.external_change_pending || decision.next_flags.dirty);
    CHECK_EQ(decision.next_flags.dirty, prev_flags.dirty);

    switch (decision.action) {
        case SyncAction::Ignore:
            CHECK(decision.next_flags == prev_flags);
            break;
        case SyncAction::AutoReload:
            CHECK(!prev_flags.dirty && !prev_flags.missing && !decision.next_flags.dirty &&
                  !decision.next_flags.missing && !decision.next_flags.external_change_pending);
            break;
        case SyncAction::SetExternalChangePending:
            CHECK(prev_flags.dirty && !prev_flags.missing && decision.next_flags.dirty &&
                  !decision.next_flags.missing && decision.next_flags.external_change_pending);
            break;
        case SyncAction::MarkMissing:
            CHECK(decision.next_flags.missing && !decision.next_flags.external_change_pending);
            break;
        case SyncAction::ClearMissingAndAutoReload:
            CHECK(!decision.next_flags.dirty && !decision.next_flags.missing &&
                  !decision.next_flags.external_change_pending);
            break;
        case SyncAction::ClearMissingAndSetConflict:
            CHECK(decision.next_flags.dirty && !decision.next_flags.missing &&
                  decision.next_flags.external_change_pending);
            break;
    }
}

}  // namespace

TEST(FileSyncPolicy, TrackerMultiRehashAliasChurnAndStaggeredPrune_MatchesExactCounts) {
    constexpr std::size_t kEntryCount = 4096;
    constexpr std::size_t kRefillCount = 1024;
    std::mt19937_64 rng(0x5374656C6C6101ULL);

    struct RefRow {
        std::string display_path;
        std::string alias_path;
        std::uint64_t now_ms = 0;
        std::uint64_t ttl_ms = 0;
        std::uint64_t expires_at_ms = 0;
        std::uint64_t content_hash = 0;
        std::uint64_t old_hash = 0;
        bool overwritten = false;
        bool alive = true;
    };

    SelfWriteTracker tracker;
    std::vector<RefRow> rows;
    rows.reserve(kEntryCount);

    for (std::size_t i = 0; i < kEntryCount; ++i) {
        const bool is_unc = (i % 8 == 3);
        const std::size_t bucket = i % 64;
        const std::uint64_t now_ms = 1000ULL + static_cast<std::uint64_t>(i);
        const std::uint64_t ttl_ms =
            (i % 4 == 3) ? kDefaultSelfWriteTtlMs : static_cast<std::uint64_t>((i % 4) * 500);
        const std::uint64_t hash = rng();

        RefRow row{};
        row.display_path = make_display_path(is_unc, bucket, i);
        row.alias_path = make_alias_path(is_unc, bucket, i, 1 + (i % 3));
        row.now_ms = now_ms;
        row.ttl_ms = ttl_ms;
        row.expires_at_ms = saturating_add_u64(now_ms, ttl_ms);
        row.content_hash = hash;
        row.alive = true;

        tracker.record_self_write(row.display_path, row.content_hash, row.now_ms, row.ttl_ms);
        rows.push_back(row);
    }

    REQUIRE(rows.size() == kEntryCount);
    CHECK_EQ(tracker.size(), kEntryCount);

    std::size_t overwrite_count = 0;
    for (std::size_t i = 0; i < kEntryCount; i += 8) {
        RefRow& row = rows[i];
        std::uint64_t new_hash = rng();
        if (new_hash == row.content_hash) {
            new_hash ^= 1ULL;
        }
        row.old_hash = row.content_hash;
        row.content_hash = new_hash;
        row.overwritten = true;
        tracker.record_self_write(row.alias_path, row.content_hash, row.now_ms, row.ttl_ms);
        ++overwrite_count;
    }

    CHECK_EQ(overwrite_count, std::size_t{512});
    CHECK_EQ(tracker.size(), kEntryCount);

    for (std::size_t i = 0; i < kEntryCount; i += 8) {
        const RefRow& row = rows[i];
        CHECK(row.overwritten);
        CHECK(!tracker.should_suppress(row.display_path, row.old_hash, row.expires_at_ms));
        CHECK(tracker.should_suppress(row.alias_path, row.content_hash, row.expires_at_ms));
        CHECK(!tracker.should_suppress(row.display_path, row.content_hash, row.expires_at_ms + 1ULL));
    }
    CHECK_EQ(tracker.size(), kEntryCount);

    constexpr std::array<std::uint64_t, 6> kCheckpoints{
        {2000ULL, 2001ULL, 3500ULL, 5000ULL, 7095ULL, 7096ULL}};
    for (const std::uint64_t t : kCheckpoints) {
        std::size_t expected_erased = 0;
        std::size_t expected_alive = 0;
        for (RefRow& row : rows) {
            if (row.alive && t > row.expires_at_ms) {
                row.alive = false;
                ++expected_erased;
            }
            if (row.alive) {
                ++expected_alive;
            }
        }

        const std::size_t erased = tracker.prune_expired(t);
        CHECK_EQ(erased, expected_erased);
        CHECK_EQ(tracker.size(), expected_alive);

        if (t == 2001ULL || t == 5000ULL) {
            for (const RefRow& row : rows) {
                if (row.alive) {
                    CHECK(tracker.should_suppress(row.alias_path, row.content_hash, t));
                    CHECK(!tracker.should_suppress(row.display_path, row.content_hash ^ 1ULL, t));
                } else {
                    CHECK(!tracker.should_suppress(row.display_path, row.content_hash, t));
                }
            }
        }

        if (t == 7095ULL) {
            CHECK_EQ(expected_alive, std::size_t{1});
            const RefRow& last = rows[kEntryCount - 1];
            CHECK(last.alive);
            CHECK_EQ(last.expires_at_ms, std::uint64_t{7095});
            CHECK(tracker.should_suppress(last.display_path, last.content_hash, t));
            CHECK(tracker.should_suppress(last.alias_path, last.content_hash, t));
            CHECK(!tracker.should_suppress(last.display_path, last.content_hash ^ 1ULL, t));
            CHECK(!tracker.should_suppress(last.display_path, std::nullopt, t));
        }

        if (t == 7096ULL) {
            CHECK(tracker.empty());
            CHECK_EQ(tracker.size(), std::size_t{0});
        }
    }

    std::vector<std::string> refill_clear_aliases;
    refill_clear_aliases.reserve(kRefillCount);
    for (std::size_t i = 0; i < kRefillCount; ++i) {
        const bool is_unc = (i % 8 == 3);
        const std::size_t bucket = i % 32;
        const std::size_t idx = kEntryCount + i;
        const std::string insert_path = make_display_path(is_unc, bucket, idx);
        tracker.record_self_write(insert_path, rng(), 10000ULL + static_cast<std::uint64_t>(i));
        refill_clear_aliases.push_back(make_alias_path(is_unc, bucket, idx, 1 + (i % 3)));
    }
    CHECK_EQ(tracker.size(), kRefillCount);

    for (const std::string& clear_alias : refill_clear_aliases) {
        tracker.clear(clear_alias);
    }
    CHECK(tracker.empty());
    CHECK_EQ(tracker.size(), std::size_t{0});
}

TEST(FileSyncPolicy, SeededDifferentialOracleAndDeterminism_BitIdenticalOver2500Ops) {
    constexpr std::size_t kKeyCount = 64;
    constexpr std::size_t kOpCount = 2500;
    constexpr std::array<std::uint64_t, 6> kTtls{
        {0ULL, 1ULL, 50ULL, kDefaultSelfWriteTtlMs, kMaxU64 - 2000ULL, kMaxU64}};
    std::mt19937_64 rng(0x5374656C6C614D53ULL);

    std::vector<std::string> canonical_keys;
    std::vector<std::array<std::string, 4>> alias_tables;
    canonical_keys.reserve(kKeyCount);
    alias_tables.reserve(kKeyCount);

    for (std::size_t k = 0; k < kKeyCount; ++k) {
        const bool is_unc = (k % 8 == 0);
        const std::size_t bucket = k % 16;
        canonical_keys.push_back(make_canonical_path(is_unc, bucket, k));
        std::array<std::string, 4> aliases;
        for (std::size_t v = 0; v < 4; ++v) {
            aliases[v] = make_alias_path(is_unc, bucket, k, v);
        }
        alias_tables.push_back(aliases);
    }

    std::vector<ScheduledOp> ops;
    ops.reserve(kOpCount);
    std::size_t noop_count = 0;
    std::size_t eval_count = 0;

    for (std::size_t step = 0; step < kOpCount; ++step) {
        ScheduledOp op{};
        const std::uint64_t kind_roll = rng() % 100ULL;
        if (kind_roll < 35ULL) {
            op.kind = OracleOpKind::RecordSelfWrite;
        } else if (kind_roll < 65ULL) {
            op.kind = OracleOpKind::ShouldSuppress;
        } else if (kind_roll < 80ULL) {
            op.kind = OracleOpKind::Clear;
        } else if (kind_roll < 90ULL) {
            op.kind = OracleOpKind::PruneExpired;
        } else {
            op.kind = OracleOpKind::EvaluateWatcherEvent;
            ++eval_count;
        }

        op.is_noop = (rng() % 100ULL) < 5ULL;
        if (op.is_noop) {
            op.noop_idx = static_cast<std::size_t>(rng() % kNoopKeys.size());
            ++noop_count;
        } else {
            op.key_idx = static_cast<std::size_t>(rng() % kKeyCount);
            op.alias_idx = static_cast<std::size_t>(rng() % 4ULL);
        }

        const std::uint64_t time_roll = rng() % 100ULL;
        if (time_roll < 40ULL) {
            op.time_mode = TimeMode::Raw;
            op.raw_now_ms = rng() % 10001ULL;
        } else if (time_roll < 65ULL) {
            op.time_mode = TimeMode::Raw;
            op.raw_now_ms = (kMaxU64 - 4096ULL) + (rng() % 4097ULL);
        } else if (time_roll < 82ULL) {
            op.time_mode = TimeMode::EntryExpiry;
            op.raw_now_ms = rng() % 10001ULL;
        } else {
            op.time_mode = TimeMode::EntryExpiryPlusOne;
            op.raw_now_ms = rng() % 10001ULL;
        }

        op.ttl_ms = kTtls[static_cast<std::size_t>(rng() % kTtls.size())];
        op.content_hash = rng();
        op.fallback_hash = rng();

        const std::uint64_t hash_roll = rng() % 5ULL;
        switch (hash_roll) {
            case 0ULL:
                op.suppress_hash_mode = SuppressHashMode::Current;
                break;
            case 1ULL:
                op.suppress_hash_mode = SuppressHashMode::CurrentXorOne;
                break;
            case 2ULL:
                op.suppress_hash_mode = SuppressHashMode::Zero;
                break;
            case 3ULL:
                op.suppress_hash_mode = SuppressHashMode::MaxU64;
                break;
            case 4ULL:
            default:
                op.suppress_hash_mode = SuppressHashMode::NullOpt;
                break;
        }

        const std::uint64_t event_roll = rng() % 3ULL;
        if (event_roll == 0ULL) {
            op.event = ExternalFileEvent::Modified;
        } else if (event_roll == 1ULL) {
            op.event = ExternalFileEvent::Deleted;
        } else {
            op.event = ExternalFileEvent::Reappeared;
        }

        const std::uint64_t flag_bits = rng() % 8ULL;
        op.flags = SyncFlags{(flag_bits & 1ULL) != 0ULL, (flag_bits & 2ULL) != 0ULL,
                             (flag_bits & 4ULL) != 0ULL};

        const std::uint64_t eval_hash_roll = rng() % 4ULL;
        if (eval_hash_roll == 0ULL) {
            op.eval_hash_mode = EvalHashMode::NullOpt;
        } else if (eval_hash_roll == 1ULL) {
            op.eval_hash_mode = EvalHashMode::MatchCurrent;
        } else if (eval_hash_roll == 2ULL) {
            op.eval_hash_mode = EvalHashMode::MismatchCurrent;
        } else {
            op.eval_hash_mode = EvalHashMode::ExpiredLookup;
        }

        ops.push_back(op);
    }

    CHECK_EQ(ops.size(), kOpCount);
    CHECK(noop_count > std::size_t{0});
    CHECK(eval_count > std::size_t{0});

    SelfWriteTracker run_a;
    SelfWriteTracker run_b;
    const std::vector<std::uint64_t> transcript_a =
        execute_differential_schedule(_ctx, ops, canonical_keys, alias_tables, run_a);
    const std::vector<std::uint64_t> transcript_b =
        execute_differential_schedule(_ctx, ops, canonical_keys, alias_tables, run_b);

    CHECK(transcript_a == transcript_b);
    CHECK_EQ(run_a.size(), run_b.size());
    CHECK_EQ(run_a.empty(), run_b.empty());

    // Explicit coexistence test: UINT64_MAX-saturated tokens survive normal and kMax prunes.
    SelfWriteTracker sat_tracker;
    const std::uint64_t h_norm_old = rng();
    const std::uint64_t h_norm_edge = rng();
    const std::uint64_t h_sat_a = rng();
    const std::uint64_t h_sat_b = rng();
    const std::uint64_t h_sat_c = rng();

    sat_tracker.record_self_write("C:\\Sat\\Old.md", h_norm_old, 1000ULL, 500ULL);
    sat_tracker.record_self_write("C:\\Sat\\Edge.md", h_norm_edge, 5000ULL, 5000ULL);
    sat_tracker.record_self_write("C:\\Sat\\SatA.md", h_sat_a, kMaxU64 - 100ULL,
                                  kDefaultSelfWriteTtlMs);
    sat_tracker.record_self_write("\\\\Fileserver\\Share\\SatB.md", h_sat_b, 1000ULL, kMaxU64);
    sat_tracker.record_self_write("C:\\Sat\\SatC.md", h_sat_c, kMaxU64, kMaxU64);
    CHECK_EQ(sat_tracker.size(), std::size_t{5});

    CHECK_EQ(sat_tracker.prune_expired(10000ULL), std::size_t{1});
    CHECK_EQ(sat_tracker.size(), std::size_t{4});
    CHECK(!sat_tracker.should_suppress("c:/sat/old.md", h_norm_old, 10000ULL));
    CHECK(sat_tracker.should_suppress("c:/sat/edge.md", h_norm_edge, 10000ULL));
    CHECK(sat_tracker.should_suppress("c:/sat/sata.md", h_sat_a, 10000ULL));
    CHECK(sat_tracker.should_suppress("//fileserver/share/satb.md", h_sat_b, 10000ULL));
    CHECK(sat_tracker.should_suppress("c:/sat/satc.md", h_sat_c, 10000ULL));

    CHECK_EQ(sat_tracker.prune_expired(kMaxU64), std::size_t{1});
    CHECK_EQ(sat_tracker.size(), std::size_t{3});
    CHECK(!sat_tracker.should_suppress("c:/sat/edge.md", h_norm_edge, kMaxU64));
    CHECK(sat_tracker.should_suppress("c:/sat/sata.md", h_sat_a, kMaxU64));
    CHECK(sat_tracker.should_suppress("//fileserver/share/satb.md", h_sat_b, kMaxU64));
    CHECK(sat_tracker.should_suppress("c:/sat/satc.md", h_sat_c, kMaxU64));
}

TEST(FileSyncPolicy, BurstStormAndStateMachineInvariants_ZeroFalseDropsOver2000Steps) {
    constexpr std::size_t kNoteCount = 16;
    constexpr std::size_t kStepCount = 2000;
    constexpr std::size_t kDeepPairs = 128;
    std::mt19937_64 rng(0x42555253543031ULL);

    struct SimulatedNote {
        std::array<std::string, 4> aliases;
        std::string local_body;
        std::string disk_body;
        std::size_t mark_offset = 0;
        std::uint64_t disk_hash = 0;
        std::optional<std::uint64_t> active_self_hash = std::nullopt;
        std::uint64_t self_expires_at = 0;
        SyncFlags flags{};
    };

    SelfWriteTracker tracker;
    std::vector<SimulatedNote> notes;
    notes.reserve(kNoteCount);
    std::uint64_t now_ms = 1000ULL;

    for (std::size_t n = 0; n < kNoteCount; ++n) {
        const bool is_unc = (n % 8 == 3);
        const std::size_t bucket = n % 4;
        SimulatedNote note{};
        note.aliases[0] = make_display_path(is_unc, bucket, n);
        note.aliases[1] = make_alias_path(is_unc, bucket, n, 1);
        note.aliases[2] = make_alias_path(is_unc, bucket, n, 2);
        note.aliases[3] = make_deep_alias_path(is_unc, bucket, n, kDeepPairs);

        std::string body = "# Note " + std::to_string(n) + "\r\n\r\n";
        note.mark_offset = body.size() + 3;
        body.append("- [ ] task item\r\n");
        std::size_t para = 0;
        while (body.size() < 4096) {
            body.append("- filler line for note ");
            body.append(std::to_string(n));
            body.append(" paragraph ");
            body.append(std::to_string(para));
            body.append(": alpha beta gamma delta epsilon zeta eta theta\r\n");
            ++para;
        }
        REQUIRE(note.mark_offset > 0 && note.mark_offset + 1 < body.size());
        REQUIRE(body[note.mark_offset - 1] == '[' && body[note.mark_offset] == ' ' &&
                body[note.mark_offset + 1] == ']');

        note.local_body = body;
        note.disk_body = body;
        note.disk_hash = fnv1a_64(note.disk_body);
        note.flags = SyncFlags{false, false, false};

        tracker.record_self_write(note.aliases[0], note.disk_hash, now_ms, kDefaultSelfWriteTtlMs);
        note.active_self_hash = note.disk_hash;
        note.self_expires_at = saturating_add_u64(now_ms, kDefaultSelfWriteTtlMs);
        notes.push_back(note);
    }

    auto find_active_note = [&](std::size_t start_idx) -> std::optional<std::size_t> {
        for (std::size_t off = 0; off < kNoteCount; ++off) {
            const std::size_t cand = (start_idx + off) % kNoteCount;
            if (!notes[cand].flags.missing && notes[cand].active_self_hash.has_value() &&
                now_ms <= notes[cand].self_expires_at) {
                return cand;
            }
        }
        return std::nullopt;
    };

    auto perform_self_write = [&](std::size_t idx, std::size_t alias_idx) {
        SimulatedNote& target = notes[idx];
        target.disk_body = target.local_body;
        target.disk_hash = fnv1a_64(target.disk_body);
        target.flags = SyncFlags{false, false, false};
        tracker.record_self_write(target.aliases[alias_idx], target.disk_hash, now_ms,
                                  kDefaultSelfWriteTtlMs);
        target.active_self_hash = target.disk_hash;
        target.self_expires_at = saturating_add_u64(now_ms, kDefaultSelfWriteTtlMs);
    };

    std::size_t external_edit_inside_ttl_count = 0;
    std::size_t external_drop_count = 0;
    std::size_t self_burst_count = 0;
    std::size_t deep_burst_count = 0;
    std::size_t false_reload_count = 0;
    std::size_t refresh_count = 0;
    std::size_t delete_count = 0;
    std::size_t reappeared_count = 0;

    for (std::size_t step = 0; step < kStepCount; ++step) {
        now_ms += 1ULL + (rng() % 150ULL);
        const std::size_t chosen_idx = static_cast<std::size_t>(rng() % kNoteCount);
        const std::uint64_t roll = rng() % 100ULL;

        if (roll < 18ULL) {
            perform_self_write(chosen_idx, step % 3);
        } else if (roll < 48ULL) {
            const std::optional<std::size_t> active_idx = find_active_note(chosen_idx);
            if (!active_idx.has_value()) {
                perform_self_write(chosen_idx, step % 3);
                continue;
            }
            SimulatedNote& target = notes[*active_idx];
            const bool use_deep = (self_burst_count % 2 == 0);
            const std::size_t alias_idx = use_deep ? std::size_t{3} : (self_burst_count % 3);
            const ExternalFileEvent burst_event = (self_burst_count % 2 == 0)
                                                      ? ExternalFileEvent::Modified
                                                      : ExternalFileEvent::Reappeared;
            const SyncFlags prev_flags = target.flags;
            const SyncDecision decision = evaluate_watcher_event(
                tracker, target.aliases[alias_idx], prev_flags, burst_event,
                *target.active_self_hash, now_ms);
            check_transition_invariants(_ctx, prev_flags, decision);
            if (decision.action != SyncAction::Ignore) {
                ++false_reload_count;
            }
            target.flags = decision.next_flags;
            if (decision.action == SyncAction::AutoReload ||
                decision.action == SyncAction::ClearMissingAndAutoReload) {
                target.local_body = target.disk_body;
            }
            ++self_burst_count;
            if (use_deep) {
                ++deep_burst_count;
            }
        } else if (roll < 58ULL) {
            const std::optional<std::size_t> active_idx = find_active_note(chosen_idx);
            const std::size_t target_idx = active_idx.has_value() ? *active_idx : chosen_idx;
            perform_self_write(target_idx, step % 3);
            if (active_idx.has_value()) {
                ++refresh_count;
            }
        } else if (roll < 70ULL) {
            notes[chosen_idx].flags.dirty = true;
        } else if (roll < 88ULL) {
            const std::optional<std::size_t> active_idx = find_active_note(chosen_idx);
            if (!active_idx.has_value()) {
                perform_self_write(chosen_idx, step % 3);
                continue;
            }
            SimulatedNote& target = notes[*active_idx];
            const bool patched = patch_task_checkbox(target.disk_body, target.mark_offset);
            CHECK(patched);
            const std::uint64_t new_disk_hash = fnv1a_64(target.disk_body);
            CHECK(new_disk_hash != target.disk_hash);
            target.disk_hash = new_disk_hash;
            target.active_self_hash = std::nullopt;

            const SyncFlags prev_flags = target.flags;
            const SyncDecision decision = evaluate_watcher_event(
                tracker, target.aliases[step % 4], prev_flags, ExternalFileEvent::Modified,
                target.disk_hash, now_ms);
            check_transition_invariants(_ctx, prev_flags, decision);
            if (decision.action == SyncAction::Ignore) {
                ++external_drop_count;
            }
            target.flags = decision.next_flags;
            if (decision.action == SyncAction::AutoReload ||
                decision.action == SyncAction::ClearMissingAndAutoReload) {
                target.local_body = target.disk_body;
            }
            ++external_edit_inside_ttl_count;
        } else {
            std::optional<std::size_t> missing_idx = std::nullopt;
            if (notes[chosen_idx].flags.missing) {
                missing_idx = chosen_idx;
            } else if (step % 2 == 0) {
                for (std::size_t off = 0; off < kNoteCount; ++off) {
                    const std::size_t cand = (chosen_idx + off) % kNoteCount;
                    if (notes[cand].flags.missing) {
                        missing_idx = cand;
                        break;
                    }
                }
            }

            if (missing_idx.has_value()) {
                SimulatedNote& target = notes[*missing_idx];
                const SyncFlags prev_flags = target.flags;
                if (step % 3 == 0) {
                    const SyncDecision decision = evaluate_watcher_event(
                        tracker, target.aliases[step % 3], prev_flags, ExternalFileEvent::Deleted,
                        std::nullopt, now_ms);
                    check_transition_invariants(_ctx, prev_flags, decision);
                    CHECK_EQ(decision.action, SyncAction::Ignore);
                    target.flags = decision.next_flags;
                } else {
                    const SyncDecision decision = evaluate_watcher_event(
                        tracker, target.aliases[step % 3], prev_flags,
                        ExternalFileEvent::Reappeared, target.disk_hash, now_ms);
                    check_transition_invariants(_ctx, prev_flags, decision);
                    target.flags = decision.next_flags;
                    if (decision.action == SyncAction::ClearMissingAndAutoReload) {
                        target.local_body = target.disk_body;
                    }
                    ++reappeared_count;
                }
            } else {
                SimulatedNote& target = notes[chosen_idx];
                const SyncFlags prev_flags = target.flags;
                const SyncDecision decision = evaluate_watcher_event(
                    tracker, target.aliases[step % 3], prev_flags, ExternalFileEvent::Deleted,
                    std::nullopt, now_ms);
                check_transition_invariants(_ctx, prev_flags, decision);
                CHECK_EQ(decision.action, SyncAction::MarkMissing);
                target.flags = decision.next_flags;
                target.active_self_hash = std::nullopt;
                CHECK(target.flags.missing);
                CHECK(!tracker.should_suppress(target.aliases[0], target.disk_hash, now_ms));

                for (std::size_t other_idx = 0; other_idx < kNoteCount; ++other_idx) {
                    if (other_idx == chosen_idx) {
                        continue;
                    }
                    const SimulatedNote& other = notes[other_idx];
                    if (!other.flags.missing && other.active_self_hash.has_value() &&
                        now_ms <= other.self_expires_at) {
                        CHECK(tracker.should_suppress(other.aliases[0], *other.active_self_hash,
                                                      now_ms));
                    }
                }
                ++delete_count;
            }
        }
    }

    CHECK_EQ(external_drop_count, std::size_t{0});
    CHECK_EQ(false_reload_count, std::size_t{0});
    CHECK(external_edit_inside_ttl_count >= std::size_t{100});
    CHECK(self_burst_count >= std::size_t{200});
    CHECK(deep_burst_count >= std::size_t{100});
    CHECK(refresh_count > std::size_t{0});
    CHECK(delete_count > std::size_t{0});
    CHECK(reappeared_count > std::size_t{0});

    // Explicit sliding-TTL verification: record at t0, refresh at t0+1000, expire at t0+3001.
    const std::uint64_t t0 = now_ms + 1000ULL;
    const std::string_view slide_key = "C:\\Notes\\Sliding\\Note.md";
    const std::string_view slide_alias = "c:/notes/sliding/./sub/../note.md";
    const std::uint64_t slide_hash = fnv1a_64("- [ ] sliding ttl test\r\n");

    const std::size_t size_before = tracker.size();
    tracker.record_self_write(slide_key, slide_hash, t0);
    const std::size_t size_after_insert = tracker.size();
    CHECK_EQ(size_after_insert, size_before + 1);

    tracker.record_self_write(slide_alias, slide_hash, t0 + 1000ULL);
    CHECK_EQ(tracker.size(), size_after_insert);
    CHECK(tracker.should_suppress(slide_key, slide_hash, t0 + 2001ULL));
    CHECK(tracker.should_suppress(slide_alias, slide_hash, t0 + 3000ULL));

    const SyncFlags clean_flags{false, false, false};
    const SyncDecision slide_expired = evaluate_watcher_event(
        tracker, slide_key, clean_flags, ExternalFileEvent::Modified, slide_hash, t0 + 3001ULL);
    check_transition_invariants(_ctx, clean_flags, slide_expired);
    CHECK_EQ(slide_expired.action, SyncAction::AutoReload);
    CHECK_EQ(tracker.size(), size_after_insert - 1);
    CHECK_EQ(tracker.size(), size_before);
}
