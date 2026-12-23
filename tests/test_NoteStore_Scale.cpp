#include "TestFramework.hpp"
#include "core/NoteStore.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace pin_notes::core;

namespace {

char ascii_lower(char ch) noexcept {
    if (ch >= 'A' && ch <= 'Z') {
        return static_cast<char>(ch - 'A' + 'a');
    }
    return ch;
}

bool ascii_iequals(std::string_view lhs, std::string_view rhs) noexcept {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (std::size_t pos = 0; pos < lhs.size(); ++pos) {
        if (ascii_lower(lhs[pos]) != ascii_lower(rhs[pos])) {
            return false;
        }
    }
    return true;
}

// Extracts canonical decimal digits (no leading zero) for case-insensitive "Untitled <N>.md".
std::string_view oracle_untitled_digits(std::string_view title) noexcept {
    constexpr std::string_view kPrefix = "Untitled ";
    constexpr std::string_view kSuffix = ".md";
    if (title.size() <= kPrefix.size() + kSuffix.size()) {
        return {};
    }
    if (!ascii_iequals(title.substr(0, kPrefix.size()), kPrefix) ||
        !ascii_iequals(title.substr(title.size() - kSuffix.size()), kSuffix)) {
        return {};
    }
    const std::string_view digits =
        title.substr(kPrefix.size(), title.size() - kPrefix.size() - kSuffix.size());
    if (digits.empty() || digits[0] == '0') {
        return {};
    }
    for (char ch : digits) {
        if (ch < '0' || ch > '9') {
            return {};
        }
    }
    return digits;
}

// Arbitrary-precision exact oracle: finds lowest unused positive integer N >= 1 among Temporary notes.
std::size_t oracle_lowest_untitled_index(const NoteStore& store) {
    std::set<std::string> used_digits;
    for (const NoteRecord& rec : store.notes()) {
        if (rec.kind != NoteKind::Temporary) {
            continue;
        }
        const std::string_view digits = oracle_untitled_digits(rec.title);
        if (!digits.empty()) {
            used_digits.emplace(digits);
        }
    }
    std::size_t candidate = 1;
    while (used_digits.contains(std::to_string(candidate))) {
        ++candidate;
    }
    return candidate;
}

std::size_t oracle_count_temp_slot(const NoteStore& store, std::size_t slot) {
    const std::string target = std::to_string(slot);
    std::size_t count = 0;
    for (const NoteRecord& rec : store.notes()) {
        if (rec.kind == NoteKind::Temporary && oracle_untitled_digits(rec.title) == target) {
            ++count;
        }
    }
    return count;
}

bool has_duplicate_unrenamed_auto_titles(const NoteStore& store,
                                         const std::set<NoteId>& manually_renamed) {
    std::set<std::string> seen_auto_titles;
    for (const NoteRecord& rec : store.notes()) {
        if (rec.kind != NoteKind::Temporary || manually_renamed.contains(rec.id)) {
            continue;
        }
        if (!seen_auto_titles.insert(rec.title).second) {
            return true;
        }
    }
    return false;
}

constexpr std::string_view kSoakPaths[8] = {
    "C:/Docs/Notes/../Alpha.MD",
    "c:\\docs\\./alpha.md",
    "C:\\Docs\\Beta.TXT",
    "c:/docs/sub/../BETA.txt",
    "\\\\Server\\Share\\Dir/../Gamma.md",
    "//server/SHARE/./gamma.MD",
    "D:\\Work\\Checklist.md",
    "d:/work/temp/../checklist.MD",
};

constexpr std::string_view kSoakBodies[8] = {
    "plain single line",
    "lf line 1\nlf line 2\n",
    "crlf line 1\r\ncrlf line 2\r\n",
    "mixed\r\nline\nthree\rfour",
    "\xEF\xBB\xBF" "# BOM header\r\n- [ ] item\r\n",
    "- [ ] alpha caf\xC3\xA9\r\n- [x] beta \xE2\x9C\x93\r\n- [X] pin \xF0\x9F\x93\x8C\r\n",
    "bad\xFF",
    "\xED\xA0\x80",
};

constexpr std::string_view kSoakTitles[6] = {
    "Draft.md",
    "   \t\r\n",
    "Untitled 2.md",
    "\xEF\xBB\xBF" "BomTitle.md",
    "bad\xFF",
    "Notes caf\xC3\xA9.md",
};

void apply_soak_op(NoteStore& store,
                   std::uint32_t bucket,
                   std::uint32_t arg1,
                   std::uint32_t arg2) {
    const auto& current = store.notes();
    const NoteId target_id = current.empty()
                                 ? NoteId{999999}
                                 : current[static_cast<std::size_t>(arg1) % current.size()].id;

    if (bucket < 14u) {
        (void)store.create_temporary_note();
    } else if (bucket < 22u) {
        const std::string_view new_title = kSoakTitles[arg2 % 6u];
        (void)store.rename_temporary_note(target_id, new_title);
    } else if (bucket < 28u) {
        (void)store.delete_temporary_note(target_id);
    } else if (bucket < 42u) {
        const std::size_t path_index = static_cast<std::size_t>(arg1 % 8u);
        const std::string_view display =
            (arg2 % 17u == 0u) ? std::string_view("bad\xFF") : kSoakPaths[path_index];
        const std::string_view key =
            (arg2 % 3u == 0u) ? kSoakPaths[path_index ^ std::size_t{1}] : std::string_view("");
        const std::string_view payload =
            (arg2 % 5u == 0u) ? std::string_view("bad\xFF") : kSoakBodies[arg2 % 6u];
        (void)store.open_note(display, key, payload);
    } else if (bucket < 48u) {
        (void)store.close_opened_note(target_id);
    } else if (bucket < 62u) {
        (void)store.update_body(target_id, kSoakBodies[arg2 % 8u]);
    } else if (bucket < 66u) {
        (void)store.mark_saved(target_id);
    } else if (bucket < 70u) {
        (void)store.mark_missing(target_id);
    } else if (bucket < 74u) {
        (void)store.mark_external_change_pending(target_id);
    } else if (bucket < 78u) {
        (void)store.clear_missing_and_mark_conflict(target_id);
    } else if (bucket < 84u) {
        (void)store.apply_external_reload(target_id, kSoakBodies[arg2 % 8u]);
    } else if (bucket < 92u) {
        std::size_t mark_offset = 0;
        std::uint64_t expected_rev = 0;
        if (const NoteRecord* rec = store.find(target_id); rec != nullptr) {
            const std::size_t bracket_pos = rec->body.find('[');
            if (bracket_pos != std::string::npos) {
                mark_offset = bracket_pos + 1;
            } else {
                mark_offset = static_cast<std::size_t>(arg2 % 8u);
            }
            if (arg2 % 2u == 0u) {
                expected_rev = rec->content_revision;
            } else {
                expected_rev =
                    (rec->content_revision > 0u) ? (rec->content_revision - 1u) : std::uint64_t{1};
            }
        }
        (void)store.toggle_checkbox(target_id, expected_rev, mark_offset);
    } else {
        const std::size_t path_index = static_cast<std::size_t>(arg2 % 8u);
        const std::string_view display =
            (arg1 % 19u == 0u) ? std::string_view("   ")
                               : ((arg1 % 23u == 0u) ? std::string_view("bad\xFF")
                                                     : kSoakPaths[path_index]);
        const std::string_view key =
            (arg1 % 3u == 0u) ? kSoakPaths[path_index ^ std::size_t{1}] : std::string_view("");
        (void)store.commit_save_as(target_id, display, key);
    }
}

}  // namespace

TEST(NoteStore, UntitledBitvectorWordAndDecimalBoundariesMatchOracleUnderChurn) {
    NoteStore store;
    NoteId expected_next_id = 1;

    // Overflow guard: temp_count == 1, max_relevant == 2, 2^64 + 1 must be ignored.
    const NoteId overflow_id = store.create_temporary_note();
    CHECK_EQ(overflow_id, expected_next_id);
    ++expected_next_id;
    CHECK(store.rename_temporary_note(overflow_id, "Untitled 18446744073709551617.md"));

    const NoteId after_overflow_id = store.create_temporary_note();
    CHECK_EQ(after_overflow_id, expected_next_id);
    ++expected_next_id;
    REQUIRE(store.find(after_overflow_id) != nullptr);
    CHECK_EQ(store.find(after_overflow_id)->title, std::string("Untitled 1.md"));

    CHECK(store.delete_temporary_note(overflow_id));
    CHECK(store.delete_temporary_note(after_overflow_id));
    CHECK(store.notes().empty());
    CHECK_EQ(store.next_note_id(), expected_next_id);

    // Opened note named "Untitled 1.md" must never reserve Temporary slot 1.
    const auto opened_decoy = store.open_note("C:\\Docs\\Untitled 1.md", "", "# Decoy\r\n");
    REQUIRE(opened_decoy.ok);
    CHECK_EQ(opened_decoy.note_id, expected_next_id);
    ++expected_next_id;

    // Five Temporary decoy notes exercising leading zeros, case-insensitivity, word boundaries, and overflow.
    constexpr std::string_view kDecoyTitles[5] = {
        "Untitled 01.md",
        "Untitled 002.md",
        "untitled 64.MD",
        "Untitled 128.md",
        "Untitled 999999999999999999999999.md",
    };

    std::vector<NoteId> active_temps;
    std::set<NoteId> manually_renamed;
    for (std::size_t decoy_idx = 0; decoy_idx < std::size_t{5}; ++decoy_idx) {
        const NoteId decoy_id = store.create_temporary_note();
        CHECK_EQ(decoy_id, expected_next_id);
        ++expected_next_id;
        CHECK(store.rename_temporary_note(decoy_id, kDecoyTitles[decoy_idx]));
        active_temps.push_back(decoy_id);
        manually_renamed.insert(decoy_id);
    }

    // Grow active Temporary notes to 135, crossing 9->10, 63->64->65, 99->100, and 127->128->129.
    std::set<std::size_t> allocated_slots;
    while (active_temps.size() < std::size_t{135}) {
        const std::size_t expected_slot = oracle_lowest_untitled_index(store);
        const std::string expected_title = "Untitled " + std::to_string(expected_slot) + ".md";
        CHECK_EQ(oracle_count_temp_slot(store, expected_slot), std::size_t{0});

        const NoteId created_id = store.create_temporary_note();
        CHECK_EQ(created_id, expected_next_id);
        ++expected_next_id;
        REQUIRE(store.find(created_id) != nullptr);
        CHECK_EQ(store.find(created_id)->title, expected_title);
        CHECK_EQ(oracle_count_temp_slot(store, expected_slot), std::size_t{1});

        allocated_slots.insert(expected_slot);
        active_temps.push_back(created_id);
    }

    CHECK(allocated_slots.contains(std::size_t{1}));
    CHECK(allocated_slots.contains(std::size_t{2}));
    CHECK(allocated_slots.contains(std::size_t{9}));
    CHECK(allocated_slots.contains(std::size_t{10}));
    CHECK(allocated_slots.contains(std::size_t{63}));
    CHECK(!allocated_slots.contains(std::size_t{64}));
    CHECK(allocated_slots.contains(std::size_t{65}));
    CHECK(allocated_slots.contains(std::size_t{99}));
    CHECK(allocated_slots.contains(std::size_t{100}));
    CHECK(allocated_slots.contains(std::size_t{127}));
    CHECK(!allocated_slots.contains(std::size_t{128}));
    CHECK(allocated_slots.contains(std::size_t{129}));
    CHECK(!has_duplicate_unrenamed_auto_titles(store, manually_renamed));

    // Run 600 deterministic churn ops mixing create, delete, rename, and save-as promotion.
    std::mt19937 rng(0x5EED1001u);
    for (std::size_t churn_step = 0; churn_step < std::size_t{600}; ++churn_step) {
        const std::uint32_t roll = static_cast<std::uint32_t>(rng() % 100u);
        if (active_temps.empty() || roll < 40u) {
            const std::size_t expected_slot = oracle_lowest_untitled_index(store);
            const std::string expected_title = "Untitled " + std::to_string(expected_slot) + ".md";
            CHECK_EQ(oracle_count_temp_slot(store, expected_slot), std::size_t{0});

            const NoteId created_id = store.create_temporary_note();
            CHECK_EQ(created_id, expected_next_id);
            ++expected_next_id;
            REQUIRE(store.find(created_id) != nullptr);
            CHECK_EQ(store.find(created_id)->title, expected_title);
            CHECK_EQ(oracle_count_temp_slot(store, expected_slot), std::size_t{1});
            active_temps.push_back(created_id);
        } else if (roll < 65u) {
            const std::size_t pick = static_cast<std::size_t>(rng() % active_temps.size());
            const NoteId victim_id = active_temps[pick];
            CHECK(store.delete_temporary_note(victim_id));
            active_temps.erase(active_temps.begin() + static_cast<std::ptrdiff_t>(pick));
            manually_renamed.erase(victim_id);
        } else if (roll < 90u) {
            const std::size_t pick = static_cast<std::size_t>(rng() % active_temps.size());
            const NoteId target_id = active_temps[pick];
            std::string renamed_title;
            if (rng() % 2u == 0u) {
                const std::uint32_t slot_num = static_cast<std::uint32_t>((rng() % 140u) + 1u);
                renamed_title = "UNTITLED " + std::to_string(slot_num) + ".MD";
            } else {
                renamed_title = "Custom " + std::to_string(churn_step) + ".md";
            }
            CHECK(store.rename_temporary_note(target_id, renamed_title));
            manually_renamed.insert(target_id);
        } else {
            const std::size_t pick = static_cast<std::size_t>(rng() % active_temps.size());
            const NoteId promote_id = active_temps[pick];
            const std::string path =
                "C:\\Promoted\\note_" + std::to_string(churn_step) + ".md";
            const SaveAsCommitResult promote_res = store.commit_save_as(promote_id, path, "");
            CHECK(promote_res.ok);
            CHECK_EQ(promote_res.surviving_id, promote_id);
            CHECK_EQ(promote_res.evicted_id, kInvalidNoteId);
            CHECK_EQ(promote_res.obsolete_temp_file_id, promote_id);
            active_temps.erase(active_temps.begin() + static_cast<std::ptrdiff_t>(pick));
            manually_renamed.erase(promote_id);
        }

        CHECK(!has_duplicate_unrenamed_auto_titles(store, manually_renamed));
        CHECK_EQ(store.next_note_id(), expected_next_id);
    }

    // Opened decoy must have remained untouched throughout all Temporary churn.
    REQUIRE(store.find(opened_decoy.note_id) != nullptr);
    CHECK_EQ(store.find(opened_decoy.note_id)->kind, NoteKind::Opened);
}

TEST(NoteStore, SeededMicroSoakIsBitIdenticalAndPreservesUtf8BomRevisionInvariants) {
    // Part A: Dual-store 1,200-step determinism and structural invariant soak.
    std::vector<NoteEvent> events_a;
    std::vector<NoteEvent> events_b;
    NoteStore store_a;
    NoteStore store_b;
    (void)store_a.subscribe([&](const NoteEvent& ev_a) { events_a.push_back(ev_a); });
    (void)store_b.subscribe([&](const NoteEvent& ev_b) { events_b.push_back(ev_b); });

    std::mt19937 rng(0x5EED1337u);
    for (std::size_t step = 1; step <= std::size_t{1200}; ++step) {
        const std::uint32_t bucket = static_cast<std::uint32_t>(rng() % 100u);
        const std::uint32_t arg1 = static_cast<std::uint32_t>(rng());
        const std::uint32_t arg2 = static_cast<std::uint32_t>(rng());

        apply_soak_op(store_a, bucket, arg1, arg2);
        apply_soak_op(store_b, bucket, arg1, arg2);

        if (step % std::size_t{50} != std::size_t{0}) {
            continue;
        }

        CHECK_EQ(store_a.next_note_id(), store_b.next_note_id());
        CHECK_EQ(store_a.has_dirty_opened_notes(), store_b.has_dirty_opened_notes());

        const auto& notes_a = store_a.notes();
        const auto& notes_b = store_b.notes();
        REQUIRE(notes_a.size() == notes_b.size());

        std::set<NoteId> seen_ids;
        std::set<std::string> seen_keys;
        bool manual_dirty = false;
        NoteId max_active_id = 0;

        for (std::size_t rec_idx = 0; rec_idx < notes_a.size(); ++rec_idx) {
            const NoteRecord& ra = notes_a[rec_idx];
            const NoteRecord& rb = notes_b[rec_idx];

            CHECK_EQ(ra.id, rb.id);
            CHECK_EQ(ra.kind, rb.kind);
            CHECK_EQ(ra.title, rb.title);
            CHECK_EQ(ra.display_path, rb.display_path);
            CHECK_EQ(ra.canonical_key, rb.canonical_key);
            CHECK_EQ(ra.body, rb.body);
            CHECK_EQ(ra.has_utf8_bom, rb.has_utf8_bom);
            CHECK_EQ(ra.line_ending, rb.line_ending);
            CHECK(ra.sync == rb.sync);
            CHECK_EQ(ra.content_revision, rb.content_revision);
            CHECK(store_a.effective_format(ra.id) == store_b.effective_format(rb.id));
            CHECK_EQ(fnv1a_64(ra.body), fnv1a_64(rb.body));

            CHECK(seen_ids.insert(ra.id).second);
            max_active_id = std::max(max_active_id, ra.id);
            CHECK(is_valid_utf8(ra.body));
            CHECK(!split_utf8_bom(ra.body).has_bom);

            if (ra.kind == NoteKind::Opened) {
                CHECK(seen_keys.insert(ra.canonical_key).second);
                CHECK(store_a.find_by_canonical_key(ra.canonical_key) == &ra);
                if (ra.sync.dirty) {
                    manual_dirty = true;
                }
            } else {
                CHECK(!ra.sync.dirty);
                CHECK(ra.display_path.empty());
                CHECK(ra.canonical_key.empty());
                const auto temp_fmt = store_a.effective_format(ra.id);
                REQUIRE(temp_fmt.has_value());
                CHECK_EQ(*temp_fmt, NoteFormat::Markdown);
            }
        }

        CHECK_EQ(store_a.has_dirty_opened_notes(), manual_dirty);
        CHECK(store_a.next_note_id() > max_active_id);

        REQUIRE(events_a.size() == events_b.size());
        for (std::size_t ev_idx = 0; ev_idx < events_a.size(); ++ev_idx) {
            CHECK_EQ(events_a[ev_idx].kind, events_b[ev_idx].kind);
            CHECK_EQ(events_a[ev_idx].note_id, events_b[ev_idx].note_id);
        }
    }

    // Part B: 1,000-toggle 64-checkbox UTF-8/BOM/CRLF micro-soak.
    std::string bom_free_payload = "# Checklist caf\xC3\xA9 \xE2\x9C\x93 \xF0\x9F\x93\x8C\r\n";
    std::vector<std::size_t> offsets;
    std::vector<bool> checked_state;
    offsets.reserve(64);
    checked_state.reserve(64);

    for (std::size_t cb_i = 0; cb_i < std::size_t{64}; ++cb_i) {
        const char marker = (cb_i % std::size_t{3} == 0)
                                ? ' '
                                : ((cb_i % std::size_t{3} == 1) ? 'x' : 'X');
        offsets.push_back(bom_free_payload.size() + std::size_t{3});
        checked_state.push_back(marker != ' ');
        bom_free_payload += "- [";
        bom_free_payload.push_back(marker);
        bom_free_payload += "] task ";
        bom_free_payload += std::to_string(cb_i);
        bom_free_payload += " \xC3\xA9 \xE2\x9C\x93 \xF0\x9F\x93\x8C\r\n";
    }

    const std::string raw_payload = std::string("\xEF\xBB\xBF") + bom_free_payload;
    NoteStore cb_store;
    const OpenNoteResult cb_open = cb_store.open_note("C:\\Docs\\checklist64.md", "", raw_payload);
    REQUIRE(cb_open.ok);
    const NoteId cb_id = cb_open.note_id;

    const NoteRecord* initial_cb = cb_store.find(cb_id);
    REQUIRE(initial_cb != nullptr);
    CHECK(initial_cb->has_utf8_bom);
    CHECK_EQ(initial_cb->line_ending, LineEnding::Crlf);
    CHECK_EQ(initial_cb->body, bom_free_payload);
    const std::size_t initial_size = initial_cb->body.size();

    std::uint64_t expected_rev = 0;
    std::mt19937 cb_rng(0xC8EC8064u);
    for (std::size_t iter = 1; iter <= std::size_t{1000}; ++iter) {
        if (iter % std::size_t{10} == 0) {
            const NoteRecord* before_stale = cb_store.find(cb_id);
            REQUIRE(before_stale != nullptr);
            const std::uint64_t rev_now = before_stale->content_revision;
            const std::uint64_t hash_before = fnv1a_64(before_stale->body);
            const std::uint64_t stale_rev =
                (iter % std::size_t{20} == 0 && rev_now > 0u) ? (rev_now - 1u) : (rev_now + 1u);
            const std::size_t stale_idx = static_cast<std::size_t>(cb_rng() % offsets.size());
            const CheckboxToggleResult stale_res =
                cb_store.toggle_checkbox(cb_id, stale_rev, offsets[stale_idx]);
            CHECK(!stale_res.patched);
            CHECK_EQ(stale_res.action, CheckboxWriteAction::None);
            REQUIRE(cb_store.find(cb_id) != nullptr);
            CHECK_EQ(cb_store.find(cb_id)->content_revision, rev_now);
            CHECK_EQ(fnv1a_64(cb_store.find(cb_id)->body), hash_before);
        }

        if (iter % std::size_t{50} == 0) {
            const NoteRecord* before_bom = cb_store.find(cb_id);
            REQUIRE(before_bom != nullptr);
            const std::string bom_prefixed = std::string("\xEF\xBB\xBF") + before_bom->body;
            CHECK(cb_store.update_body(cb_id, bom_prefixed));
            ++expected_rev;
            CHECK(cb_store.mark_saved(cb_id));

            const NoteRecord* after_bom = cb_store.find(cb_id);
            REQUIRE(after_bom != nullptr);
            CHECK(after_bom->has_utf8_bom);
            CHECK(!split_utf8_bom(after_bom->body).has_bom);
            CHECK_EQ(after_bom->body.size(), initial_size);
            CHECK_EQ(after_bom->line_ending, LineEnding::Crlf);
        }

        const std::size_t cb_idx = static_cast<std::size_t>(cb_rng() % offsets.size());
        const NoteRecord* before_toggle = cb_store.find(cb_id);
        REQUIRE(before_toggle != nullptr);
        const CheckboxToggleResult tog_res =
            cb_store.toggle_checkbox(cb_id, before_toggle->content_revision, offsets[cb_idx]);
        checked_state[cb_idx] = !checked_state[cb_idx];
        ++expected_rev;

        CHECK(tog_res.patched);
        CHECK_EQ(tog_res.action, CheckboxWriteAction::WriteOpenedNoteToDisk);
        const NoteRecord* cur = cb_store.find(cb_id);
        REQUIRE(cur != nullptr);
        CHECK_EQ(cur->body.size(), initial_size);
        CHECK_EQ(cur->line_ending, LineEnding::Crlf);
        CHECK(cur->has_utf8_bom);
        CHECK(!split_utf8_bom(cur->body).has_bom);
        CHECK(is_valid_utf8(cur->body));
    }

    const NoteRecord* final_cb = cb_store.find(cb_id);
    REQUIRE(final_cb != nullptr);
    CHECK_EQ(final_cb->content_revision, expected_rev);
    for (std::size_t check_i = 0; check_i < offsets.size(); ++check_i) {
        const char expected_char = checked_state[check_i] ? 'x' : ' ';
        CHECK_EQ(final_cb->body[offsets[check_i]], expected_char);
    }
}

TEST(NoteStore, ObserverBusNestedDispatchDeferredCompactionAndExceptionUnwind) {
    int sub_a_calls = 0;
    int sub_b_calls = 0;
    int sub_c_calls = 0;
    int sub_d_calls = 0;
    int sub_late_calls = 0;
    bool caught_nested = false;
    bool b_expired_mid_dispatch = true;
    int sub_late_calls_in_catch = -1;
    bool arm_outer_throw = false;

    SubscriptionId sub_b_id = kInvalidSubscriptionId;
    SubscriptionId sub_d_id = kInvalidSubscriptionId;
    SubscriptionId sub_late_id = kInvalidSubscriptionId;

    auto token_b = std::make_shared<int>(42);
    const std::weak_ptr<int> weak_b = token_b;
    auto token_d = std::make_shared<int>(99);
    const std::weak_ptr<int> weak_d = token_d;

    NoteStore store;

    const SubscriptionId sub_a_id = store.subscribe([&](const NoteEvent& ev_a) {
        ++sub_a_calls;
        if (ev_a.kind == NoteEventKind::NoteAdded) {
            try {
                (void)store.update_body(ev_a.note_id, "nested");
            } catch (const std::runtime_error&) {
                caught_nested = true;
                b_expired_mid_dispatch = weak_b.expired();
                sub_late_calls_in_catch = sub_late_calls;
            }
        } else if (ev_a.kind == NoteEventKind::NoteContentChanged) {
            store.unsubscribe(sub_b_id);
            sub_late_id = store.subscribe([&](const NoteEvent&) { ++sub_late_calls; });
        } else if (ev_a.kind == NoteEventKind::NoteMetadataChanged && arm_outer_throw) {
            store.unsubscribe(sub_d_id);
        }
    });

    sub_b_id = store.subscribe([&sub_b_calls, captured_b = token_b](const NoteEvent&) {
        (void)captured_b;
        ++sub_b_calls;
    });
    token_b.reset();

    const SubscriptionId sub_c_id = store.subscribe([&](const NoteEvent& ev_c) {
        ++sub_c_calls;
        if (ev_c.kind == NoteEventKind::NoteContentChanged) {
            throw std::runtime_error("nested boom");
        }
        if (ev_c.kind == NoteEventKind::NoteMetadataChanged && arm_outer_throw) {
            throw std::runtime_error("outer boom");
        }
    });

    CHECK(sub_a_id != kInvalidSubscriptionId);
    CHECK(sub_b_id != kInvalidSubscriptionId);
    CHECK(sub_c_id != kInvalidSubscriptionId);
    CHECK(!weak_b.expired());

    // Wave 1: NoteAdded triggers nested NoteContentChanged which unsubscribes subB, subscribes subLate, and throws.
    const NoteId id = store.create_temporary_note();
    CHECK(id != kInvalidNoteId);
    CHECK(caught_nested);
    CHECK(!b_expired_mid_dispatch);
    CHECK_EQ(sub_late_calls_in_catch, 0);
    CHECK(sub_late_id != kInvalidSubscriptionId);
    CHECK_EQ(sub_a_calls, 2);
    CHECK_EQ(sub_b_calls, 0);
    CHECK_EQ(sub_late_calls, 0);
    CHECK_EQ(sub_c_calls, 2);
    CHECK(weak_b.expired());

    // Outer-wave throw must still restore dispatch_depth_ == 0 and compact unsubscribed subD.
    sub_d_id = store.subscribe([&sub_d_calls, captured_d = token_d](const NoteEvent&) {
        (void)captured_d;
        ++sub_d_calls;
    });
    token_d.reset();
    CHECK(sub_d_id != kInvalidSubscriptionId);
    CHECK(!weak_d.expired());

    arm_outer_throw = true;
    bool caught_outer = false;
    try {
        (void)store.rename_temporary_note(id, "Throw.md");
    } catch (const std::runtime_error&) {
        caught_outer = true;
    }

    CHECK(caught_outer);
    CHECK(weak_d.expired());
    CHECK_EQ(sub_b_calls, 0);
    CHECK_EQ(sub_d_calls, 0);
    CHECK_EQ(sub_late_calls, 0);

    // Recovery wave delivers cleanly to subA, subC, and subLate only.
    arm_outer_throw = false;
    const int sub_a_before_recover = sub_a_calls;
    const int sub_c_before_recover = sub_c_calls;
    CHECK(store.rename_temporary_note(id, "Recovered.md"));

    CHECK_EQ(sub_a_calls, sub_a_before_recover + 1);
    CHECK_EQ(sub_c_calls, sub_c_before_recover + 1);
    CHECK_EQ(sub_late_calls, 1);
    CHECK_EQ(sub_b_calls, 0);
    CHECK_EQ(sub_d_calls, 0);
}

TEST(NoteStore, ObserverBusCapacityGrowthAndDeepReentrancyRemainOrderSafe) {
    constexpr std::size_t kInitialCount = 64;
    constexpr std::size_t kLateCount = 65;
    constexpr std::size_t kDeepCount = 12;

    std::vector<SubscriptionId> initial_ids(kInitialCount, kInvalidSubscriptionId);
    std::vector<int> initial_wave1_calls(kInitialCount, 0);
    std::vector<int> initial_wave2_calls(kInitialCount, 0);
    std::vector<bool> unsubbed_by_zero(kInitialCount, false);
    std::vector<bool> unsubbed_by_deep(kInitialCount, false);

    std::vector<SubscriptionId> late65_ids(kLateCount, kInvalidSubscriptionId);
    std::vector<int> late65_added_calls(kLateCount, 0);
    std::vector<int> late65_content_calls(kLateCount, 0);
    std::vector<int> late65_wave2_calls(kLateCount, 0);

    std::vector<SubscriptionId> deep_ids(kDeepCount, kInvalidSubscriptionId);
    std::vector<int> deep_wave2_calls(kDeepCount, 0);

    std::vector<std::size_t> candidates;
    candidates.reserve(kInitialCount - 2);
    for (std::size_t cand = 1; cand < kInitialCount - 1; ++cand) {
        candidates.push_back(cand);
    }
    std::mt19937 rng(0xB0550064u);
    std::shuffle(candidates.begin(), candidates.end(), rng);
    const std::size_t zero_drop_count = candidates.size() / std::size_t{2};

    int deep_level = 0;
    int max_deep_level_seen = 0;

    NoteStore store;

    // Listener #0 unsubscribes itself and half of 1..62, then adds 65 listeners to force reallocation.
    initial_ids[0] = store.subscribe([&](const NoteEvent& ev_zero) {
        if (ev_zero.kind == NoteEventKind::NoteMetadataChanged) {
            ++initial_wave2_calls[0];
            return;
        }
        ++initial_wave1_calls[0];
        store.unsubscribe(initial_ids[0]);
        unsubbed_by_zero[0] = true;

        for (std::size_t drop_i = 0; drop_i < zero_drop_count; ++drop_i) {
            const std::size_t victim_idx = candidates[drop_i];
            store.unsubscribe(initial_ids[victim_idx]);
            unsubbed_by_zero[victim_idx] = true;
        }

        for (std::size_t late_i = 0; late_i < kLateCount; ++late_i) {
            const std::size_t captured_late = late_i;
            late65_ids[captured_late] = store.subscribe([&, captured_late](const NoteEvent& ev_l) {
                if (ev_l.kind == NoteEventKind::NoteAdded) {
                    ++late65_added_calls[captured_late];
                } else if (ev_l.kind == NoteEventKind::NoteContentChanged) {
                    ++late65_content_calls[captured_late];
                } else if (ev_l.kind == NoteEventKind::NoteMetadataChanged) {
                    ++late65_wave2_calls[captured_late];
                }
            });
        }
    });

    // Listeners #1..#62 record Wave 1 vs Wave 2 deliveries.
    for (std::size_t mid_i = 1; mid_i < kInitialCount - 1; ++mid_i) {
        const std::size_t captured_mid = mid_i;
        initial_ids[captured_mid] = store.subscribe([&, captured_mid](const NoteEvent& ev_m) {
            if (ev_m.kind == NoteEventKind::NoteMetadataChanged) {
                ++initial_wave2_calls[captured_mid];
            } else {
                ++initial_wave1_calls[captured_mid];
            }
        });
    }

    // Listener #63 drives a 12-level recursive chain of update_body calls (dispatch_depth_ reaches 13).
    initial_ids[kInitialCount - 1] = store.subscribe([&](const NoteEvent& ev_d) {
        if (ev_d.kind == NoteEventKind::NoteMetadataChanged) {
            ++initial_wave2_calls[kInitialCount - 1];
            return;
        }
        ++initial_wave1_calls[kInitialCount - 1];

        if ((ev_d.kind == NoteEventKind::NoteAdded ||
             ev_d.kind == NoteEventKind::NoteContentChanged) &&
            deep_level < static_cast<int>(kDeepCount)) {
            const std::size_t slot = static_cast<std::size_t>(deep_level);
            ++deep_level;
            max_deep_level_seen = std::max(max_deep_level_seen, deep_level);

            const std::size_t deep_victim_idx = candidates[zero_drop_count + slot];
            store.unsubscribe(initial_ids[deep_victim_idx]);
            unsubbed_by_deep[deep_victim_idx] = true;

            deep_ids[slot] = store.subscribe([&, slot](const NoteEvent& ev_nested) {
                if (ev_nested.kind == NoteEventKind::NoteMetadataChanged) {
                    ++deep_wave2_calls[slot];
                }
            });

            (void)store.update_body(ev_d.note_id, "depth_" + std::to_string(deep_level));
        }
    });

    // Wave 1: triggers power-of-two capacity growth (64 -> 129+) and 12-level recursion.
    const NoteId id = store.create_temporary_note();
    CHECK(id != kInvalidNoteId);
    CHECK_EQ(max_deep_level_seen, static_cast<int>(kDeepCount));
    CHECK_EQ(initial_wave1_calls[0], 1);

    for (std::size_t chk_i = 1; chk_i < kInitialCount - 1; ++chk_i) {
        if (unsubbed_by_zero[chk_i]) {
            CHECK_EQ(initial_wave1_calls[chk_i], 0);
        }
    }
    for (std::size_t late_chk = 0; late_chk < kLateCount; ++late_chk) {
        CHECK(late65_ids[late_chk] != kInvalidSubscriptionId);
        CHECK_EQ(late65_added_calls[late_chk], 0);
        CHECK_EQ(late65_content_calls[late_chk], static_cast<int>(kDeepCount));
    }

    // Wave 2: after unwinding to dispatch_depth_ == 0, every active listener fires once, unsubscribed 0.
    CHECK(store.rename_temporary_note(id, "AfterDeep.md"));
    for (std::size_t w2_i = 0; w2_i < kInitialCount; ++w2_i) {
        const int expected_w2 = (unsubbed_by_zero[w2_i] || unsubbed_by_deep[w2_i]) ? 0 : 1;
        CHECK_EQ(initial_wave2_calls[w2_i], expected_w2);
    }
    for (std::size_t late_w2 = 0; late_w2 < kLateCount; ++late_w2) {
        CHECK_EQ(late65_wave2_calls[late_w2], 1);
    }
    for (std::size_t deep_w2 = 0; deep_w2 < kDeepCount; ++deep_w2) {
        CHECK(deep_ids[deep_w2] != kInvalidSubscriptionId);
        CHECK_EQ(deep_wave2_calls[deep_w2], 1);
    }

    // 500 deterministic churn rounds verifying exact per-event SubscriptionId delivery order.
    std::vector<SubscriptionId> active_oracle;
    std::vector<SubscriptionId> delivered;
    NoteStore churn_store;
    const NoteId churn_note_id = churn_store.create_temporary_note();
    std::mt19937 churn_rng(0xC4050500u);

    for (std::size_t round = 0; round < std::size_t{500}; ++round) {
        for (std::size_t add_i = 0; add_i < std::size_t{2}; ++add_i) {
            auto self_id = std::make_shared<SubscriptionId>(kInvalidSubscriptionId);
            const SubscriptionId added_sub =
                churn_store.subscribe([&delivered, self_id](const NoteEvent&) {
                    delivered.push_back(*self_id);
                });
            *self_id = added_sub;
            active_oracle.push_back(added_sub);
        }

        delivered.clear();
        CHECK(churn_store.update_body(churn_note_id, "round_" + std::to_string(round)));
        CHECK_EQ(delivered.size(), active_oracle.size());
        CHECK(delivered == active_oracle);

        for (std::size_t rem_i = 0; rem_i < std::size_t{2}; ++rem_i) {
            const std::size_t pick_pos = static_cast<std::size_t>(churn_rng() % active_oracle.size());
            const SubscriptionId dead_sub = active_oracle[pick_pos];
            churn_store.unsubscribe(dead_sub);
            active_oracle.erase(active_oracle.begin() + static_cast<std::ptrdiff_t>(pick_pos));
        }
    }
    CHECK(active_oracle.empty());
}
