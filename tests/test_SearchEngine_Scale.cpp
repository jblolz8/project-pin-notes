#include "TestFramework.hpp"
#include "core/SearchEngine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <random>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace pin_notes::core;

namespace {

constexpr std::array<std::string_view, 8> kAllWhitespace = {
    " ", "\t", "\r", "\n", "\f", "\v", "\xC2\xA0", "\xE3\x80\x80",
};

NoteRecord make_note(NoteId id, NoteKind kind, std::string title, std::string body) {
    NoteRecord n;
    n.id = id;
    n.kind = kind;
    n.title = std::move(title);
    n.body = std::move(body);
    return n;
}

std::string format_ids(const std::vector<NoteId>& ids) {
    std::string out = "[";
    for (std::size_t idx = 0; idx < ids.size(); ++idx) {
        if (idx != 0) {
            out += ", ";
        }
        out += std::to_string(ids[idx]);
    }
    out += "]";
    return out;
}

void check_id_order(pin_notes::test::TestContext& ctx,
                    const std::vector<NoteId>& actual,
                    const std::vector<NoteId>& expected,
                    std::string_view label = {},
                    std::source_location loc = std::source_location::current()) {
    if (actual != expected) {
        std::string msg = "ID order mismatch";
        if (!label.empty()) {
            msg += " [";
            msg += label;
            msg += "]";
        }
        msg += " (actual: " + format_ids(actual) + ", expected: " + format_ids(expected) + ")";
        pin_notes::test::record_failure(ctx, loc.file_name(), static_cast<int>(loc.line()),
                                        std::move(msg));
    }
}

void check_elapsed_under(pin_notes::test::TestContext& ctx,
                         std::chrono::milliseconds::rep elapsed_ms,
                         std::chrono::milliseconds::rep limit_ms,
                         std::source_location loc = std::source_location::current()) {
    if (elapsed_ms >= limit_ms) {
        pin_notes::test::record_failure(
            ctx, loc.file_name(), static_cast<int>(loc.line()),
            "elapsed_ms=" + std::to_string(elapsed_ms) + " >= " + std::to_string(limit_ms));
    }
}

constexpr char ascii_tolower_byte(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

std::string fold_ascii_copy(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        out.push_back(ascii_tolower_byte(ch));
    }
    return out;
}

std::string random_ascii_case(std::string_view s, std::mt19937& rng) {
    std::string out;
    out.reserve(s.size());
    std::uniform_int_distribution<int> coin(0, 1);
    for (char ch : s) {
        if (ch >= 'a' && ch <= 'z') {
            out.push_back(coin(rng) == 0 ? ch : static_cast<char>(ch - 'a' + 'A'));
        } else if (ch >= 'A' && ch <= 'Z') {
            out.push_back(coin(rng) == 0 ? ch : static_cast<char>(ch - 'A' + 'a'));
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

std::string zero_pad_2(std::size_t value) {
    std::string s = std::to_string(value);
    if (s.size() < 2) {
        s.insert(0, 2 - s.size(), '0');
    }
    return s;
}

std::string zero_pad_3(std::size_t value) {
    std::string s = std::to_string(value);
    if (s.size() < 3) {
        s.insert(0, 3 - s.size(), '0');
    }
    return s;
}

std::string join_range_random_case(const std::vector<std::string>& tokens,
                                   std::size_t begin_idx,
                                   std::size_t end_idx,
                                   std::mt19937& rng) {
    std::string out;
    for (std::size_t idx = begin_idx; idx < end_idx; ++idx) {
        if (idx > begin_idx) {
            out.push_back(' ');
        }
        out.append(random_ascii_case(tokens[idx], rng));
    }
    return out;
}

std::pair<std::string, std::string> split_excluding_token(const std::vector<std::string>& tokens,
                                                          std::size_t omit_idx,
                                                          std::mt19937& rng) {
    std::string title;
    std::string body;
    for (std::size_t idx = 0; idx < tokens.size(); ++idx) {
        if (idx == omit_idx) {
            continue;
        }
        std::string& dest = (idx % 2 == 0) ? title : body;
        if (!dest.empty()) {
            dest.push_back(' ');
        }
        dest.append(random_ascii_case(tokens[idx], rng));
    }
    return {std::move(title), std::move(body)};
}

std::string join_with_all_whitespace(const std::vector<std::string>& raw_tokens,
                                     std::mt19937& rng) {
    if (raw_tokens.empty()) {
        return {};
    }
    const std::size_t gap_count = raw_tokens.size() - 1;
    std::vector<std::size_t> ws_indices;
    ws_indices.reserve(gap_count);
    std::uniform_int_distribution<std::size_t> ws_dist(0, kAllWhitespace.size() - 1);
    for (std::size_t gap = 0; gap < gap_count; ++gap) {
        if (gap < kAllWhitespace.size()) {
            ws_indices.push_back(gap);
        } else {
            ws_indices.push_back(ws_dist(rng));
        }
    }
    std::shuffle(ws_indices.begin(), ws_indices.end(), rng);

    std::string out;
    out.append(kAllWhitespace[ws_dist(rng)]);
    for (std::size_t idx = 0; idx < raw_tokens.size(); ++idx) {
        if (idx > 0) {
            out.append(kAllWhitespace[ws_indices[idx - 1]]);
        }
        out.append(random_ascii_case(raw_tokens[idx], rng));
    }
    out.append(kAllWhitespace[ws_dist(rng)]);
    return out;
}

std::size_t oracle_ws_len(std::string_view s, std::size_t pos) noexcept {
    const auto b0 = static_cast<unsigned char>(s[pos]);
    if (b0 == ' ' || b0 == '\t' || b0 == '\r' || b0 == '\n' || b0 == '\f' || b0 == '\v') {
        return 1;
    }
    if (b0 == 0xC2 && pos + 1 < s.size() && static_cast<unsigned char>(s[pos + 1]) == 0xA0) {
        return 2;
    }
    if (b0 == 0xE3 && pos + 2 < s.size() && static_cast<unsigned char>(s[pos + 1]) == 0x80 &&
        static_cast<unsigned char>(s[pos + 2]) == 0x80) {
        return 3;
    }
    return 0;
}

std::vector<NoteId> naive_search_oracle(const std::vector<NoteRecord>& notes,
                                        const std::vector<std::string>& folded_titles,
                                        const std::vector<std::string>& folded_bodies,
                                        std::string_view query) {
    if (notes.empty()) {
        return {};
    }

    std::vector<std::string> unique_tokens;
    std::size_t pos = 0;
    while (pos < query.size()) {
        const std::size_t ws = oracle_ws_len(query, pos);
        if (ws > 0) {
            pos += ws;
            continue;
        }
        const std::size_t start = pos;
        while (pos < query.size() && oracle_ws_len(query, pos) == 0) {
            ++pos;
        }
        std::string folded = fold_ascii_copy(query.substr(start, pos - start));
        if (std::find(unique_tokens.begin(), unique_tokens.end(), folded) == unique_tokens.end()) {
            unique_tokens.push_back(std::move(folded));
        }
    }

    if (unique_tokens.empty()) {
        std::vector<NoteId> all_ids;
        all_ids.reserve(notes.size());
        for (const NoteRecord& note : notes) {
            all_ids.push_back(note.id);
        }
        return all_ids;
    }

    std::vector<std::vector<NoteId>> buckets(unique_tokens.size() + 1);
    for (std::size_t note_idx = 0; note_idx < notes.size(); ++note_idx) {
        std::size_t title_hits = 0;
        bool matched_all = true;
        for (const std::string& tok : unique_tokens) {
            if (folded_titles[note_idx].find(tok) != std::string::npos) {
                ++title_hits;
            } else if (folded_bodies[note_idx].find(tok) == std::string::npos) {
                matched_all = false;
                break;
            }
        }
        if (matched_all) {
            buckets[title_hits].push_back(notes[note_idx].id);
        }
    }

    std::vector<NoteId> ranked;
    ranked.reserve(notes.size());
    for (std::size_t rem = buckets.size(); rem > 0; --rem) {
        const auto& bucket = buckets[rem - 1];
        ranked.insert(ranked.end(), bucket.begin(), bucket.end());
    }
    return ranked;
}

std::string build_random_utf8_text(const std::vector<std::string>& vocab,
                                   const std::vector<std::string_view>& seps,
                                   std::size_t min_len,
                                   std::size_t max_len,
                                   std::mt19937& rng) {
    std::uniform_int_distribution<std::size_t> target_dist(min_len, max_len);
    std::uniform_int_distribution<std::size_t> vocab_dist(0, vocab.size() - 1);
    std::uniform_int_distribution<std::size_t> sep_dist(0, seps.size() - 1);

    const std::size_t target = target_dist(rng);
    std::string out;
    out.reserve(target);

    for (std::size_t attempt = 0; attempt < 96 && out.size() < target; ++attempt) {
        const std::string atom = random_ascii_case(vocab[vocab_dist(rng)], rng);
        const std::string_view sep = out.empty() ? std::string_view{} : seps[sep_dist(rng)];
        if (out.size() + sep.size() + atom.size() <= max_len) {
            out.append(sep);
            out.append(atom);
        }
    }
    while (out.size() < min_len) {
        out.push_back('a');
    }
    return out;
}

}  // namespace

TEST(SearchEngineScale, Ranking65TokensAnd320Matches_PreservesStableOrderAcrossSortThresholds) {
    std::mt19937 rng(0x5EA1C065u);

    constexpr std::size_t kTokenCount = 65;
    constexpr std::size_t kTotalNotes = 384;
    constexpr std::size_t kTiesPerTier = 32;
    constexpr std::array<int, 10> kTierHits = {0, 1, 2, 16, 31, 32, 33, 63, 64, 65};

    std::vector<std::string> tokens;
    tokens.reserve(kTokenCount);
    for (std::size_t tok_idx = 0; tok_idx < kTokenCount; ++tok_idx) {
        tokens.push_back("t" + zero_pad_2(tok_idx) + "z");
    }

    std::vector<NoteId> ids(kTotalNotes);
    std::iota(ids.begin(), ids.end(), NoteId{1000});
    std::shuffle(ids.begin(), ids.end(), rng);

    std::vector<int> slot_tier;
    slot_tier.reserve(kTotalNotes);
    for (int tier_hits : kTierHits) {
        for (std::size_t tie = 0; tie < kTiesPerTier; ++tie) {
            slot_tier.push_back(tier_hits);
        }
    }
    for (std::size_t decoy = 0; decoy < 32; ++decoy) {
        slot_tier.push_back(-1);  // Missing only "t64z"
    }
    for (std::size_t decoy = 0; decoy < 32; ++decoy) {
        slot_tier.push_back(-2);  // Missing only "t00z"
    }
    std::shuffle(slot_tier.begin(), slot_tier.end(), rng);
    REQUIRE(slot_tier.size() == kTotalNotes);

    std::vector<std::size_t> tok_order(kTokenCount);
    std::iota(tok_order.begin(), tok_order.end(), std::size_t{0});

    std::vector<NoteRecord> notes;
    notes.reserve(kTotalNotes);

    for (std::size_t note_idx = 0; note_idx < kTotalNotes; ++note_idx) {
        const NoteKind kind = (note_idx % 2 == 0) ? NoteKind::Temporary : NoteKind::Opened;
        const int tier = slot_tier[note_idx];
        std::string title;
        std::string body;

        if (tier >= 0) {
            std::shuffle(tok_order.begin(), tok_order.end(), rng);
            const auto hit_count = static_cast<std::size_t>(tier);
            for (std::size_t pos = 0; pos < kTokenCount; ++pos) {
                std::string& dest = (pos < hit_count) ? title : body;
                if (!dest.empty()) {
                    dest.push_back(' ');
                }
                dest.append(random_ascii_case(tokens[tok_order[pos]], rng));
            }
        } else {
            const std::size_t omitted = (tier == -1) ? std::size_t{64} : std::size_t{0};
            std::vector<std::size_t> present;
            present.reserve(kTokenCount - 1);
            for (std::size_t tok_idx = 0; tok_idx < kTokenCount; ++tok_idx) {
                if (tok_idx != omitted) {
                    present.push_back(tok_idx);
                }
            }
            std::shuffle(present.begin(), present.end(), rng);
            for (std::size_t pos = 0; pos < present.size(); ++pos) {
                std::string& dest = (pos < 32) ? title : body;
                if (!dest.empty()) {
                    dest.push_back(' ');
                }
                dest.append(random_ascii_case(tokens[present[pos]], rng));
            }
        }

        notes.push_back(make_note(ids[note_idx], kind, std::move(title), std::move(body)));
    }

    const std::string query = join_range_random_case(tokens, 0, tokens.size(), rng);

    std::array<std::vector<NoteId>, kTokenCount + 1> buckets;
    for (std::size_t note_idx = 0; note_idx < kTotalNotes; ++note_idx) {
        if (slot_tier[note_idx] >= 0) {
            buckets[static_cast<std::size_t>(slot_tier[note_idx])].push_back(notes[note_idx].id);
        }
    }
    std::vector<NoteId> oracle_expected;
    oracle_expected.reserve(320);
    for (std::size_t rem = buckets.size(); rem > 0; --rem) {
        const auto& bucket = buckets[rem - 1];
        oracle_expected.insert(oracle_expected.end(), bucket.begin(), bucket.end());
    }
    REQUIRE(oracle_expected.size() == std::size_t{320});

    const auto t0 = std::chrono::steady_clock::now();
    const auto run1 = search_notes(notes, query);
    const auto run2 = search_notes(notes, query);
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();

    CHECK_EQ(run1.size(), std::size_t{320});
    check_id_order(_ctx, run1, oracle_expected);
    CHECK(run1 == run2);
    check_elapsed_under(_ctx, elapsed_ms, 200);
}

TEST(SearchEngineScale, TokenizationRehashSsoNulCollisionsAndDuplicateStorm_IsPermutationInvariant) {
    std::mt19937 rng(0x708E0257u);
    std::chrono::steady_clock::duration total_dur = std::chrono::steady_clock::duration::zero();

    // Part 1: Rehash + SSO + NUL-prefix stress (257 unique tokens).
    std::vector<std::string> tokens;
    tokens.reserve(257);

    // 64 embedded-NUL tokens sharing an identical 21-byte prefix (length 26 each).
    for (std::size_t nul_idx = 0; nul_idx < 64; ++nul_idx) {
        std::string tok = "!" + std::string(20, 'q') + std::string("\0", 1) + zero_pad_3(nul_idx) + "~";
        tokens.push_back(std::move(tok));
    }

    // 4 UTF-8 tokens distinct after ASCII-only case-folding.
    tokens.emplace_back("!caf\xC3\xA9~");
    tokens.emplace_back("!CAF\xC3\x89~");
    tokens.emplace_back("!u\xC3\xA0~");
    tokens.emplace_back("!u\xE3\x80\x81~");

    // 189 ASCII tokens cycling total lengths 14, 15, 16, 17 bytes across libstdc++ SSO boundary.
    constexpr std::array<std::size_t, 4> kSsoLens = {14, 15, 16, 17};
    for (std::size_t sso_idx = 0; sso_idx < 189; ++sso_idx) {
        const std::size_t target_len = kSsoLens[sso_idx % kSsoLens.size()];
        const std::size_t pad_len = target_len - 6;  // "!s" (2) + 3 digits (3) + "~" (1)
        const char pad_ch = static_cast<char>('a' + (sso_idx % 26));
        tokens.push_back("!s" + zero_pad_3(sso_idx) + std::string(pad_len, pad_ch) + "~");
    }
    REQUIRE(tokens.size() == std::size_t{257});

    auto decoy0 = split_excluding_token(tokens, 0, rng);
    auto decoy127 = split_excluding_token(tokens, 127, rng);
    auto decoy128 = split_excluding_token(tokens, 128, rng);
    auto decoy256 = split_excluding_token(tokens, 256, rng);

    const std::vector<NoteRecord> part1_notes = {
        make_note(901, NoteKind::Temporary, std::move(decoy0.first), std::move(decoy0.second)),
        make_note(144, NoteKind::Opened, std::move(decoy127.first), std::move(decoy127.second)),
        make_note(712, NoteKind::Temporary, "", join_range_random_case(tokens, 0, 257, rng)),
        make_note(38, NoteKind::Opened, "", join_range_random_case(tokens, 0, 257, rng)),
        make_note(605,
                  NoteKind::Temporary,
                  join_range_random_case(tokens, 0, 1, rng),
                  join_range_random_case(tokens, 1, 257, rng)),
        make_note(229,
                  NoteKind::Opened,
                  join_range_random_case(tokens, 0, 128, rng),
                  join_range_random_case(tokens, 128, 257, rng)),
        make_note(811,
                  NoteKind::Temporary,
                  join_range_random_case(tokens, 0, 129, rng),
                  join_range_random_case(tokens, 129, 257, rng)),
        make_note(55,
                  NoteKind::Opened,
                  join_range_random_case(tokens, 0, 256, rng),
                  join_range_random_case(tokens, 256, 257, rng)),
        make_note(490, NoteKind::Temporary, join_range_random_case(tokens, 0, 257, rng), ""),
        make_note(17, NoteKind::Opened, join_range_random_case(tokens, 0, 257, rng), ""),
        make_note(733, NoteKind::Temporary, std::move(decoy128.first), std::move(decoy128.second)),
        make_note(286, NoteKind::Opened, std::move(decoy256.first), std::move(decoy256.second)),
    };

    const std::string part1_query = join_range_random_case(tokens, 0, tokens.size(), rng);
    const std::vector<NoteId> part1_expected = {490, 17, 55, 811, 229, 605, 712, 38};

    const auto p1_t0 = std::chrono::steady_clock::now();
    const auto part1_actual = search_notes(part1_notes, part1_query);
    total_dur += std::chrono::steady_clock::now() - p1_t0;

    // Part 2: 2,000-raw-token duplicate storm & 16 seeded query permutations.
    constexpr std::size_t kStormVocab = 12;
    constexpr std::size_t kPart2NoteCount = 64;
    std::vector<std::string> storm_vocab;
    storm_vocab.reserve(kStormVocab);
    for (std::size_t tok_idx = 0; tok_idx < kStormVocab; ++tok_idx) {
        storm_vocab.push_back("!tokAA" + zero_pad_2(tok_idx) + "~");
    }

    std::vector<NoteId> part2_ids(kPart2NoteCount);
    std::iota(part2_ids.begin(), part2_ids.end(), NoteId{2000});
    std::shuffle(part2_ids.begin(), part2_ids.end(), rng);

    std::vector<std::size_t> storm_order(kStormVocab);
    std::iota(storm_order.begin(), storm_order.end(), std::size_t{0});

    std::vector<NoteRecord> part2_notes;
    part2_notes.reserve(kPart2NoteCount);
    for (std::size_t note_idx = 0; note_idx < kPart2NoteCount; ++note_idx) {
        const NoteKind kind = (note_idx % 2 == 0) ? NoteKind::Temporary : NoteKind::Opened;
        std::string title;
        std::string body;
        if (note_idx < 40) {
            std::shuffle(storm_order.begin(), storm_order.end(), rng);
            const std::size_t title_count = note_idx % (kStormVocab + 1);
            for (std::size_t pos = 0; pos < kStormVocab; ++pos) {
                std::string& dest = (pos < title_count) ? title : body;
                if (!dest.empty()) {
                    dest.push_back(' ');
                }
                dest.append(random_ascii_case(storm_vocab[storm_order[pos]], rng));
            }
        } else {
            auto decoy = split_excluding_token(storm_vocab, note_idx % kStormVocab, rng);
            title = std::move(decoy.first);
            body = std::move(decoy.second);
        }
        part2_notes.push_back(make_note(part2_ids[note_idx], kind, std::move(title), std::move(body)));
    }
    std::shuffle(part2_notes.begin(), part2_notes.end(), rng);

    std::string canonical_query;
    for (std::size_t tok_idx = 0; tok_idx < kStormVocab; ++tok_idx) {
        if (tok_idx > 0) {
            canonical_query.push_back(' ');
        }
        canonical_query.append(storm_vocab[tok_idx]);
    }

    std::uniform_int_distribution<std::size_t> storm_dist(0, kStormVocab - 1);
    std::vector<std::string> storm_raw;
    storm_raw.reserve(2000);
    for (std::size_t tok_idx = 0; tok_idx < kStormVocab; ++tok_idx) {
        storm_raw.push_back(storm_vocab[tok_idx]);
    }
    for (std::size_t extra = kStormVocab; extra < 2000; ++extra) {
        storm_raw.push_back(storm_vocab[storm_dist(rng)]);
    }
    std::shuffle(storm_raw.begin(), storm_raw.end(), rng);
    const std::string storm_query = join_with_all_whitespace(storm_raw, rng);

    std::vector<std::string> perm_queries;
    perm_queries.reserve(16);
    for (std::size_t perm_idx = 0; perm_idx < 16; ++perm_idx) {
        std::vector<std::string> raw36;
        raw36.reserve(36);
        for (std::size_t tok_idx = 0; tok_idx < kStormVocab; ++tok_idx) {
            raw36.push_back(storm_vocab[tok_idx]);
        }
        for (std::size_t dup = 0; dup < 24; ++dup) {
            raw36.push_back(random_ascii_case(storm_vocab[storm_dist(rng)], rng));
        }
        std::shuffle(raw36.begin(), raw36.end(), rng);
        perm_queries.push_back(join_with_all_whitespace(raw36, rng));
    }

    const auto p2_t0 = std::chrono::steady_clock::now();
    const auto canonical_res = search_notes(part2_notes, canonical_query);
    const auto storm_res = search_notes(part2_notes, storm_query);
    std::vector<std::vector<NoteId>> perm_results;
    perm_results.reserve(perm_queries.size());
    for (const std::string& pq : perm_queries) {
        perm_results.push_back(search_notes(part2_notes, pq));
    }
    total_dur += std::chrono::steady_clock::now() - p2_t0;

    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(total_dur).count();

    check_id_order(_ctx, part1_actual, part1_expected);
    CHECK_EQ(canonical_res.size(), std::size_t{40});
    check_id_order(_ctx, storm_res, canonical_res);
    for (const auto& perm_res : perm_results) {
        check_id_order(_ctx, perm_res, canonical_res);
    }
    check_elapsed_under(_ctx, elapsed_ms, 200);
}

TEST(SearchEngineScale, DeepCascadingLpsFallbacksAndEndBoundaries_StayLinearAndExact) {
    std::mt19937 rng(0x4B4D5009u);

    std::string p8 = "a";
    for (int step = 1; step <= 8; ++step) {
        std::string next;
        next.reserve(p8.size() * 2 + 1);
        next.append(p8);
        next.push_back(static_cast<char>('a' + step));
        next.append(p8);
        p8 = std::move(next);
    }
    REQUIRE(p8.size() == std::size_t{511});

    const std::string zimin_query = p8 + 'z';
    const std::string block_b = p8 + 'b';
    const std::string block_y = p8 + 'y';
    const std::string block_z = p8 + 'z';

    std::string body_near_miss;
    body_near_miss.reserve(129 * block_b.size());
    std::string body_exact_end;
    body_exact_end.reserve(129 * block_b.size());
    for (std::size_t rep = 0; rep < 128; ++rep) {
        body_near_miss.append(random_ascii_case(block_b, rng));
        body_exact_end.append(random_ascii_case(block_b, rng));
    }
    body_near_miss.append(random_ascii_case(block_y, rng));
    body_exact_end.append(random_ascii_case(block_z, rng));

    std::vector<NoteRecord> zimin_notes;
    zimin_notes.reserve(19);
    zimin_notes.push_back(make_note(1, NoteKind::Temporary, "", std::move(body_near_miss)));
    zimin_notes.push_back(make_note(2, NoteKind::Opened, "", std::move(body_exact_end)));
    zimin_notes.push_back(make_note(3, NoteKind::Temporary, "", random_ascii_case(p8, rng)));
    for (NoteId decoy_id = 4; decoy_id <= 19; ++decoy_id) {
        std::string decoy_body;
        decoy_body.reserve(129 * block_b.size());
        for (std::size_t rep = 0; rep < 129; ++rep) {
            decoy_body.append(random_ascii_case(block_b, rng));
        }
        const NoteKind kind = (decoy_id % 2 == 0) ? NoteKind::Opened : NoteKind::Temporary;
        zimin_notes.push_back(make_note(decoy_id, kind, "", std::move(decoy_body)));
    }

    const std::vector<NoteRecord> single_notes = {
        make_note(20, NoteKind::Temporary, "", std::string(65535, 'q') + 'z'),
        make_note(21, NoteKind::Opened, "", std::string(65536, 'q')),
    };

    const std::string nul_unit("a\0", 2);
    std::string nul_needle;
    nul_needle.reserve(200 * nul_unit.size() + 1);
    std::string nul_near_miss;
    nul_near_miss.reserve(200 * nul_unit.size() + 1);
    for (std::size_t rep = 0; rep < 200; ++rep) {
        nul_needle.append(nul_unit);
        nul_near_miss.append(nul_unit);
    }
    nul_needle.push_back('z');
    nul_near_miss.push_back('y');

    std::string nul_exact_end;
    nul_exact_end.reserve(300 * nul_unit.size() + 1);
    for (std::size_t rep = 0; rep < 300; ++rep) {
        nul_exact_end.append(nul_unit);
    }
    nul_exact_end.push_back('z');

    const std::vector<NoteRecord> nul_notes = {
        make_note(30, NoteKind::Temporary, "", std::move(nul_near_miss)),
        make_note(31, NoteKind::Opened, "", std::move(nul_exact_end)),
    };

    const auto t0 = std::chrono::steady_clock::now();
    const auto zimin_res = search_notes(zimin_notes, zimin_query);
    const auto single_res = search_notes(single_notes, "Z");
    const auto nul_res = search_notes(nul_notes, nul_needle);
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();

    check_id_order(_ctx, zimin_res, {2});
    check_id_order(_ctx, single_res, {20});
    check_id_order(_ctx, nul_res, {31});
    check_elapsed_under(_ctx, elapsed_ms, 200);
}

TEST(SearchEngineScale, Seeded1000Note40QueryMicroSoak_MatchesNaiveOracleDeterministically) {
    std::mt19937 rng(0x5EA1C400u);

    constexpr std::size_t kNoteCount = 1000;
    const std::vector<std::string> vocab = {
        "alpha", "al", "pha", "ab", "aba", "ba", "pin", "note", "todo", "parse",
        "search", "rank", "q", "x", "z",
        "caf\xC3\xA9", "CAF\xC3\x89", "\xF0\x9F\x93\x8C", "a\xC3\xA0", "\xE3\x80\x81",
        std::string("pre\0post", 8),
    };
    const std::vector<std::string_view> title_seps = {" ", "\t", "\xC2\xA0", "\xE3\x80\x80", "-"};
    const std::vector<std::string_view> body_seps = {" ", "\t", "\n", "\xC2\xA0", "\xE3\x80\x80", "-"};

    std::vector<NoteId> ids(kNoteCount);
    std::iota(ids.begin(), ids.end(), NoteId{10000});
    std::shuffle(ids.begin(), ids.end(), rng);

    std::uniform_int_distribution<int> pct_dist(0, 99);
    std::uniform_int_distribution<int> coin(0, 1);

    std::vector<NoteRecord> notes;
    notes.reserve(kNoteCount);
    for (std::size_t note_idx = 0; note_idx < kNoteCount; ++note_idx) {
        const NoteKind kind = (coin(rng) == 0) ? NoteKind::Temporary : NoteKind::Opened;
        std::string title =
            (pct_dist(rng) < 5) ? std::string{} : build_random_utf8_text(vocab, title_seps, 12, 64, rng);
        std::string body =
            (pct_dist(rng) < 5) ? std::string{} : build_random_utf8_text(vocab, body_seps, 1, 320, rng);
        notes.push_back(make_note(ids[note_idx], kind, std::move(title), std::move(body)));
    }

    std::vector<std::string> queries = {
        "",
        " ",
        " \t\r\n\f\v\xC2\xA0\xE3\x80\x80 ",
        "\xC2\xA0\xC2\xA0\xE3\x80\x80",
        "a",
        "Z",
        std::string("\0", 1),
        "q",
        "x",
        std::string("pre\0post", 8),
        std::string("PRE\0POST", 8),
        std::string("pre\0post", 8) + " " + std::string("PRE\0POST", 8) + "\talpha",
        "caf\xC3\xA9",
        "CAF\xC3\x89",
        "caf\xC3\x89",
        "CAF\xC3\xA9",
        "\xF0\x9F\x93\x8C",
        "a\xC3\xA0 \xE3\x80\x81",
        "\xC2",
        "alpha\xC2",
        "\xE3\x80",
        "caf\xC3\xA9\xE3\x80\x80\xE3\x80",
        std::string("alpha\xC2\xA0") + "ALPHA\xE3\x80\x80" + "al pha",
        "al alpha pha ALPHA",
        "ab aba ba AB",
        "pin note TODO",
        "nonexistent_token_zzz",
        std::string("pre\0post", 8) + "\xC2\xA0" + "caf\xC3\xA9" + "\xE3\x80\x80" + "PIN" + "\t\xC2",
    };

    std::uniform_int_distribution<std::size_t> count_dist(2, 6);
    std::uniform_int_distribution<std::size_t> vocab_dist(0, vocab.size() - 1);
    std::uniform_int_distribution<std::size_t> ws_dist(0, kAllWhitespace.size() - 1);
    for (std::size_t q_gen = 0; q_gen < 12; ++q_gen) {
        const std::size_t tok_count = count_dist(rng);
        std::vector<std::string> chosen;
        chosen.reserve(tok_count);
        for (std::size_t t_idx = 0; t_idx < tok_count; ++t_idx) {
            if (!chosen.empty() && pct_dist(rng) < 30) {
                std::uniform_int_distribution<std::size_t> dup_dist(0, chosen.size() - 1);
                chosen.push_back(random_ascii_case(chosen[dup_dist(rng)], rng));
            } else {
                chosen.push_back(random_ascii_case(vocab[vocab_dist(rng)], rng));
            }
        }
        std::string generated;
        for (std::size_t t_idx = 0; t_idx < chosen.size(); ++t_idx) {
            if (t_idx > 0) {
                generated.append(kAllWhitespace[ws_dist(rng)]);
            }
            generated.append(chosen[t_idx]);
        }
        if (q_gen == 10) {
            generated.append("\xC2");
        } else if (q_gen == 11) {
            generated.append("\xE3\x80");
        }
        queries.push_back(std::move(generated));
    }
    REQUIRE(queries.size() == std::size_t{40});

    std::vector<std::string> folded_titles;
    std::vector<std::string> folded_bodies;
    folded_titles.reserve(kNoteCount);
    folded_bodies.reserve(kNoteCount);
    for (const NoteRecord& note : notes) {
        folded_titles.push_back(fold_ascii_copy(note.title));
        folded_bodies.push_back(fold_ascii_copy(note.body));
    }

    std::vector<std::vector<NoteId>> oracle;
    oracle.reserve(queries.size());
    for (const std::string& q : queries) {
        oracle.push_back(naive_search_oracle(notes, folded_titles, folded_bodies, q));
    }

    std::vector<std::vector<NoteId>> run1(queries.size());
    std::vector<std::vector<NoteId>> run2(queries.size());

    const auto t0 = std::chrono::steady_clock::now();
    for (std::size_t q_idx = 0; q_idx < queries.size(); ++q_idx) {
        run1[q_idx] = search_notes(notes, queries[q_idx]);
    }
    for (std::size_t q_idx = 0; q_idx < queries.size(); ++q_idx) {
        run2[q_idx] = search_notes(notes, queries[q_idx]);
    }
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();

    for (std::size_t q_idx = 0; q_idx < queries.size(); ++q_idx) {
        CHECK(run1[q_idx] == run2[q_idx]);
        check_id_order(_ctx, run1[q_idx], oracle[q_idx]);
    }
    check_elapsed_under(_ctx, elapsed_ms, 200);
}

TEST(SearchEngineScale, MultiHopNonZeroLpsResumeAtEndBoundary_MatchesExactRungsAndCaseFolds) {
    std::mt19937 rng(0x4B4D5017u);

    std::string p7 = "a";
    for (int step = 1; step <= 7; ++step) {
        std::string next;
        next.reserve(p7.size() * 2 + 1);
        next.append(p7);
        next.push_back(static_cast<char>('a' + step));
        next.append(p7);
        p7 = std::move(next);
    }
    REQUIRE(p7.size() == std::size_t{255});

    const std::string needle = p7 + 'z';
    const std::string mixed_query = random_ascii_case(needle, rng);

    constexpr std::size_t kRungCount = 7;
    std::array<std::string, kRungCount> haystacks;
    for (std::size_t r = 0; r < kRungCount; ++r) {
        const std::size_t resume_offset = std::size_t{1} << (r + 1);
        const char bridge = static_cast<char>('a' + r + 1);
        haystacks[r].reserve(p7.size() + 1 + (needle.size() - resume_offset));
        haystacks[r].append(p7);
        haystacks[r].push_back(bridge);
        haystacks[r].append(needle, resume_offset, std::string::npos);
    }

    std::vector<NoteRecord> notes;
    notes.reserve(kRungCount * 5);

    // Body-only hits (IDs 100..106).
    for (std::size_t r = 0; r < kRungCount; ++r) {
        notes.push_back(make_note(NoteId{100} + static_cast<NoteId>(r),
                                  NoteKind::Temporary,
                                  "",
                                  random_ascii_case(haystacks[r], rng)));
    }

    // Title-only hits (IDs 200..206).
    for (std::size_t r = 0; r < kRungCount; ++r) {
        notes.push_back(make_note(NoteId{200} + static_cast<NoteId>(r),
                                  NoteKind::Opened,
                                  random_ascii_case(haystacks[r], rng),
                                  ""));
    }

    // Decoys (IDs 300..320): 3 per rung.
    for (std::size_t r = 0; r < kRungCount; ++r) {
        const std::size_t resume_offset = std::size_t{1} << (r + 1);
        const NoteId base_id = NoteId{300} + static_cast<NoteId>(r * 3);

        std::string truncated = haystacks[r].substr(0, haystacks[r].size() - 1);
        notes.push_back(make_note(base_id,
                                  NoteKind::Temporary,
                                  "",
                                  random_ascii_case(truncated, rng)));

        std::string wrong_end = haystacks[r];
        wrong_end.back() = 'y';
        notes.push_back(make_note(base_id + 1,
                                  NoteKind::Opened,
                                  "",
                                  random_ascii_case(wrong_end, rng)));

        std::string broken_bridge;
        broken_bridge.reserve(p7.size() + 1 + (needle.size() - resume_offset));
        broken_bridge.append(p7);
        broken_bridge.push_back('w');
        broken_bridge.append(needle, resume_offset, std::string::npos);
        notes.push_back(make_note(base_id + 2,
                                  NoteKind::Temporary,
                                  "",
                                  random_ascii_case(broken_bridge, rng)));
    }
    REQUIRE(notes.size() == std::size_t{35});

    const auto run1 = search_notes(notes, mixed_query);
    const auto run2 = search_notes(notes, mixed_query);

    check_id_order(_ctx, run1, {200, 201, 202, 203, 204, 205, 206, 100, 101, 102, 103, 104, 105, 106});
    CHECK(run1 == run2);
}

TEST(SearchEngineScale, NonShortCircuitingThousandNote1KbBodySoak_StaysWithinBudgetAndStable) {
    std::mt19937 rng(0x5EA1C100u);

    constexpr std::size_t kTokenCount = 8;
    constexpr std::size_t kNoteCount = 1000;
    constexpr std::size_t kTiesPerTier = 60;
    constexpr std::size_t kMatchCount = (kTokenCount + 1) * kTiesPerTier;
    constexpr std::size_t kDecoyCount = kNoteCount - kMatchCount;
    constexpr std::size_t kFillerLen = 1024;

    std::vector<std::string> tokens;
    tokens.reserve(kTokenCount);
    for (std::size_t tok_idx = 0; tok_idx < kTokenCount; ++tok_idx) {
        tokens.push_back("k" + zero_pad_2(tok_idx) + "_end");
    }

    std::vector<std::string> shuffled_tokens = tokens;
    std::shuffle(shuffled_tokens.begin(), shuffled_tokens.end(), rng);
    const std::string query = join_with_all_whitespace(shuffled_tokens, rng);

    std::vector<int> slot_tier;
    slot_tier.reserve(kNoteCount);
    for (int tier = 0; tier <= static_cast<int>(kTokenCount); ++tier) {
        for (std::size_t tie = 0; tie < kTiesPerTier; ++tie) {
            slot_tier.push_back(tier);
        }
    }
    for (std::size_t decoy = 0; decoy < kDecoyCount; ++decoy) {
        slot_tier.push_back(-1);  // Missing only lexicographically last token "k07_end"
    }
    REQUIRE(slot_tier.size() == kNoteCount);
    std::shuffle(slot_tier.begin(), slot_tier.end(), rng);

    std::vector<NoteId> ids(kNoteCount);
    std::iota(ids.begin(), ids.end(), NoteId{5000});
    std::shuffle(ids.begin(), ids.end(), rng);

    constexpr std::string_view kFillerAlphabet = "vwxy";
    std::uniform_int_distribution<std::size_t> filler_dist(0, kFillerAlphabet.size() - 1);
    std::string filler;
    filler.reserve(kFillerLen);
    for (std::size_t pos = 0; pos < kFillerLen; ++pos) {
        filler.push_back(kFillerAlphabet[filler_dist(rng)]);
    }

    std::vector<std::size_t> tok_order(kTokenCount);
    std::iota(tok_order.begin(), tok_order.end(), std::size_t{0});

    std::vector<NoteRecord> notes;
    notes.reserve(kNoteCount);
    for (std::size_t note_idx = 0; note_idx < kNoteCount; ++note_idx) {
        const NoteKind kind = (note_idx % 2 == 0) ? NoteKind::Temporary : NoteKind::Opened;
        const int tier = slot_tier[note_idx];
        std::string title = "n" + std::to_string(note_idx) + ".md";
        std::string body = filler;

        if (tier >= 0) {
            std::shuffle(tok_order.begin(), tok_order.end(), rng);
            const auto hit_count = static_cast<std::size_t>(tier);
            for (std::size_t pos = 0; pos < kTokenCount; ++pos) {
                std::string& dest = (pos < hit_count) ? title : body;
                dest.push_back(' ');
                dest.append(random_ascii_case(tokens[tok_order[pos]], rng));
            }
        } else {
            for (std::size_t tok_idx = 0; tok_idx + 1 < kTokenCount; ++tok_idx) {
                body.push_back(' ');
                body.append(random_ascii_case(tokens[tok_idx], rng));
            }
        }

        notes.push_back(make_note(ids[note_idx], kind, std::move(title), std::move(body)));
    }

    std::array<std::vector<NoteId>, kTokenCount + 1> buckets;
    for (std::size_t note_idx = 0; note_idx < kNoteCount; ++note_idx) {
        if (slot_tier[note_idx] >= 0) {
            buckets[static_cast<std::size_t>(slot_tier[note_idx])].push_back(notes[note_idx].id);
        }
    }
    std::vector<NoteId> oracle_expected;
    oracle_expected.reserve(kMatchCount);
    for (std::size_t rem = buckets.size(); rem > 0; --rem) {
        const auto& bucket = buckets[rem - 1];
        oracle_expected.insert(oracle_expected.end(), bucket.begin(), bucket.end());
    }
    REQUIRE(oracle_expected.size() == std::size_t{540});

    const auto t0 = std::chrono::steady_clock::now();
    const auto run1 = search_notes(notes, query);
    const auto run2 = search_notes(notes, query);
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();

    CHECK_EQ(run1.size(), std::size_t{540});
    check_id_order(_ctx, run1, oracle_expected);
    CHECK(run1 == run2);
    check_elapsed_under(_ctx, elapsed_ms, 200);
}
