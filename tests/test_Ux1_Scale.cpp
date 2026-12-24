#include "TestFramework.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SearchEngine.hpp"
#include "core/SessionPersistence.hpp"
#include "core/TextUtils.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace pin_notes::core;

namespace {

constexpr char ascii_tolower_byte(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

constexpr char ascii_toupper_byte(char c) noexcept {
    if (c >= 'a' && c <= 'z') {
        return static_cast<char>(c - 'a' + 'A');
    }
    return c;
}

bool is_valid_lock_mode_value(NoteLockMode mode) noexcept {
    return mode == NoteLockMode::Unlocked || mode == NoteLockMode::ViewOnly ||
           mode == NoteLockMode::ReadOnly;
}

std::string to_ascii_upper_copy(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        ch = ascii_toupper_byte(ch);
    }
    return out;
}

std::string make_nul_token(std::string_view prefix, std::string_view suffix) {
    std::string out;
    out.reserve(prefix.size() + 1 + suffix.size());
    out.append(prefix);
    out.push_back('\0');
    out.append(suffix);
    return out;
}

std::string make_bom_prefix(std::size_t bom_count) {
    std::string out;
    out.reserve(bom_count * 3);
    for (std::size_t i = 0; i < bom_count; ++i) {
        out.append("\xEF\xBB\xBF");
    }
    return out;
}

std::string escape_manifest_value_for_test(std::string_view raw) {
    std::string out;
    out.reserve(raw.size() + 8);
    for (char ch : raw) {
        switch (ch) {
            case '\\':
                out.append("\\\\");
                break;
            case '\n':
                out.append("\\n");
                break;
            case '\r':
                out.append("\\r");
                break;
            case '\t':
                out.append("\\t");
                break;
            case '=':
                out.append("\\=");
                break;
            default:
                out.push_back(ch);
                break;
        }
    }
    return out;
}

std::string convert_lf_to_crlf(std::string_view lf_text) {
    std::string out;
    out.reserve(lf_text.size() + 64);
    for (char ch : lf_text) {
        if (ch == '\n') {
            out.append("\r\n");
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

std::string join_lines(const std::vector<std::string>& lines) {
    std::size_t total = 0;
    for (const auto& line : lines) {
        total += line.size() + 1;
    }
    std::string out;
    out.reserve(total);
    for (const auto& line : lines) {
        out.append(line);
        out.push_back('\n');
    }
    return out;
}

std::string format_id_order_line(std::string_view key, const std::vector<NoteId>& ids) {
    std::string out(key);
    out.push_back('=');
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        out.append(std::to_string(ids[i]));
    }
    return out;
}

std::string_view lock_mode_token(NoteLockMode mode) noexcept {
    switch (mode) {
        case NoteLockMode::Unlocked:
            return "unlocked";
        case NoteLockMode::ViewOnly:
            return "view_only";
        case NoteLockMode::ReadOnly:
            return "read_only";
    }
    return "unlocked";
}

struct MemoryFs {
    std::map<std::string, std::string> files;
    std::vector<std::string> write_log;

    SessionIO make_io() {
        return SessionIO{
            [this](std::string_view rel_path) -> std::optional<std::string> {
                const auto it = files.find(std::string(rel_path));
                if (it == files.end()) {
                    return std::nullopt;
                }
                return it->second;
            },
            [this](std::string_view rel_path, std::string_view bytes) -> bool {
                std::string key(rel_path);
                write_log.push_back(key);
                files[std::move(key)] = std::string(bytes);
                return true;
            },
            [this](std::string_view rel_path) -> bool {
                files.erase(std::string(rel_path));
                return true;
            },
        };
    }
};

std::string verify_stores_and_logs(const NoteStore& store_a,
                                   const NoteStore& store_b,
                                   const std::vector<NoteEvent>& log_a,
                                   const std::vector<NoteEvent>& log_b) {
    const auto& notes_a = store_a.notes();
    const auto& notes_b = store_b.notes();
    if (notes_a.size() != notes_b.size()) {
        return "notes().size() mismatch: " + std::to_string(notes_a.size()) + " vs " +
               std::to_string(notes_b.size());
    }
    if (store_a.next_note_id() != store_b.next_note_id()) {
        return "next_note_id() mismatch: " + std::to_string(store_a.next_note_id()) + " vs " +
               std::to_string(store_b.next_note_id());
    }
    if (log_a.size() != log_b.size()) {
        return "event log size mismatch: " + std::to_string(log_a.size()) + " vs " +
               std::to_string(log_b.size());
    }
    for (std::size_t i = 0; i < log_a.size(); ++i) {
        if (log_a[i].kind != log_b[i].kind || log_a[i].note_id != log_b[i].note_id) {
            return "event mismatch at index " + std::to_string(i);
        }
    }
    for (std::size_t i = 0; i < notes_a.size(); ++i) {
        const NoteRecord& ra = notes_a[i];
        const NoteRecord& rb = notes_b[i];
        if (ra.id != rb.id || ra.kind != rb.kind || ra.title != rb.title ||
            ra.canonical_key != rb.canonical_key || fnv1a_64(ra.body) != fnv1a_64(rb.body) ||
            ra.content_revision != rb.content_revision || !(ra.sync == rb.sync) ||
            ra.lock_mode != rb.lock_mode || ra.display_alias != rb.display_alias) {
            return "record mismatch at index " + std::to_string(i) + " id " +
                   std::to_string(ra.id);
        }
        if (!is_valid_lock_mode_value(ra.lock_mode)) {
            return "invalid lock_mode on id " + std::to_string(ra.id);
        }
        if (ra.kind == NoteKind::Temporary && !ra.display_alias.empty()) {
            return "temporary note carries display_alias on id " + std::to_string(ra.id);
        }
        const NoteDisplayTitle disp = format_note_display_title(ra);
        const std::string full = format_note_full_display_title(ra);
        if (ra.kind == NoteKind::Opened && !ra.display_alias.empty()) {
            const std::string expected_secondary = "(" + ra.title + ")";
            const std::string expected_full = ra.display_alias + " " + expected_secondary;
            if (disp.primary != ra.display_alias || disp.secondary != expected_secondary ||
                full != expected_full) {
                return "aliased display title mismatch on id " + std::to_string(ra.id);
            }
        } else {
            if (disp.primary != ra.title || !disp.secondary.empty() || full != ra.title) {
                return "unaliased display title mismatch on id " + std::to_string(ra.id);
            }
        }
    }
    return {};
}

std::string vary_path_case_and_slashes(std::string_view base_path, std::uint32_t variant) {
    std::string out;
    out.reserve(base_path.size() + 6);
    for (char ch : base_path) {
        if (ch == '/' || ch == '\\') {
            out.push_back((variant & 1u) != 0 ? '\\' : '/');
        } else if ((variant & 2u) != 0) {
            out.push_back(ascii_toupper_byte(ch));
        } else {
            out.push_back(ascii_tolower_byte(ch));
        }
    }
    return out;
}

std::string make_cluster_variant_path(std::size_t cluster_idx, std::size_t slot_idx) {
    const std::string num = std::to_string(cluster_idx);
    switch (slot_idx) {
        case 0:
            return "C:/Clusters/Item_" + num + ".md";
        case 1:
            return "c:\\clusters\\Item_" + num + ".md";
        case 2:
            return "C:\\Clusters\\sub\\..\\item_" + num + ".MD";
        default:
            return "c:/clusters/./ITEM_" + num + ".md";
    }
}

std::string make_non_colliding_opened_alias(std::size_t idx) {
    return "Alias_" + std::to_string(idx) + " Caf\xC3\xA9 \xF0\x9F\x93\x8C a=b\\c \\n\\r\\t";
}

std::string make_cluster_alias(std::size_t cluster_idx, std::size_t slot_idx) {
    return "Cluster_" + std::to_string(cluster_idx) + "_Slot_" + std::to_string(slot_idx) +
           "=\xC3\xA9\\end";
}

NoteLockMode make_cluster_lock_mode(std::size_t cluster_idx, std::size_t slot_idx) noexcept {
    if (slot_idx == 0) {
        return NoteLockMode::ViewOnly;
    }
    if (slot_idx == 3) {
        return NoteLockMode::ReadOnly;
    }
    return static_cast<NoteLockMode>((cluster_idx + slot_idx) % 3);
}

std::size_t naive_whitespace_len(std::string_view text, std::size_t pos) noexcept {
    const auto b0 = static_cast<unsigned char>(text[pos]);
    if (b0 == ' ' || b0 == '\t' || b0 == '\r' || b0 == '\n' || b0 == '\f' || b0 == '\v') {
        return 1;
    }
    if (b0 == 0xC2 && pos + 1 < text.size() && static_cast<unsigned char>(text[pos + 1]) == 0xA0) {
        return 2;
    }
    if (b0 == 0xE3 && pos + 2 < text.size() &&
        static_cast<unsigned char>(text[pos + 1]) == 0x80 &&
        static_cast<unsigned char>(text[pos + 2]) == 0x80) {
        return 3;
    }
    return 0;
}

bool naive_contains_icase(std::string_view haystack, std::string_view lower_needle) noexcept {
    const std::size_t h_len = haystack.size();
    const std::size_t n_len = lower_needle.size();
    if (n_len == 0) {
        return true;
    }
    if (n_len > h_len) {
        return false;
    }
    const char first = lower_needle[0];
    const std::size_t limit = h_len - n_len;
    for (std::size_t i = 0; i <= limit; ++i) {
        if (ascii_tolower_byte(haystack[i]) != first) {
            continue;
        }
        bool matched = true;
        for (std::size_t j = 1; j < n_len; ++j) {
            if (ascii_tolower_byte(haystack[i + j]) != lower_needle[j]) {
                matched = false;
                break;
            }
        }
        if (matched) {
            return true;
        }
    }
    return false;
}

std::vector<NoteId> naive_search_oracle(std::span<const NoteRecord> notes, std::string_view query) {
    std::vector<std::string> tokens;
    std::size_t pos = 0;
    while (pos < query.size()) {
        const std::size_t ws = naive_whitespace_len(query, pos);
        if (ws > 0) {
            pos += ws;
            continue;
        }
        const std::size_t start = pos;
        while (pos < query.size() && naive_whitespace_len(query, pos) == 0) {
            ++pos;
        }
        std::string lower;
        lower.reserve(pos - start);
        for (std::size_t k = start; k < pos; ++k) {
            lower.push_back(ascii_tolower_byte(query[k]));
        }
        if (std::find(tokens.begin(), tokens.end(), lower) == tokens.end()) {
            tokens.push_back(std::move(lower));
        }
    }

    if (tokens.empty()) {
        std::vector<NoteId> all_ids;
        all_ids.reserve(notes.size());
        for (const NoteRecord& note : notes) {
            all_ids.push_back(note.id);
        }
        return all_ids;
    }

    struct OracleHit {
        NoteId id;
        std::size_t title_hits;
    };

    std::vector<OracleHit> hits;
    hits.reserve(notes.size());
    for (const NoteRecord& note : notes) {
        std::size_t title_hits = 0;
        bool all_found = true;
        for (const std::string& tok : tokens) {
            if (naive_contains_icase(note.title, tok) ||
                (note.kind == NoteKind::Opened &&
                 naive_contains_icase(note.display_alias, tok))) {
                ++title_hits;
            } else if (!naive_contains_icase(note.body, tok)) {
                all_found = false;
                break;
            }
        }
        if (all_found) {
            hits.push_back(OracleHit{note.id, title_hits});
        }
    }

    std::stable_sort(hits.begin(), hits.end(),
                     [](const OracleHit& lhs, const OracleHit& rhs) {
                         return lhs.title_hits > rhs.title_hits;
                     });

    std::vector<NoteId> ordered;
    ordered.reserve(hits.size());
    for (const OracleHit& item : hits) {
        ordered.push_back(item.id);
    }
    return ordered;
}

std::string format_tok_id(std::size_t idx) {
    std::string out = "tok";
    if (idx < 10) {
        out.push_back('0');
    }
    out.append(std::to_string(idx));
    return out;
}

void append_token_spaced(std::string& dst, std::string_view token) {
    if (!dst.empty()) {
        dst.push_back(' ');
    }
    dst.append(token);
}

}  // namespace

TEST(Ux1Scale, DualStoreLockAliasAndSaveAsCollisionSoak_BitIdenticalAndInvariantSafe) {
    const auto t_start = std::chrono::steady_clock::now();

    NoteStore store_a;
    NoteStore store_b;
    std::vector<NoteEvent> log_a;
    std::vector<NoteEvent> log_b;

    const SubscriptionId sub_a =
        store_a.subscribe([&log_a](const NoteEvent& ev) { log_a.push_back(ev); });
    const SubscriptionId sub_b =
        store_b.subscribe([&log_b](const NoteEvent& ev) { log_b.push_back(ev); });
    REQUIRE(sub_a != kInvalidSubscriptionId);
    REQUIRE(sub_b != kInvalidSubscriptionId);

    CHECK_EQ(verify_stores_and_logs(store_a, store_b, log_a, log_b), std::string{});

    std::mt19937 rng(0x5A11A001u);
    std::size_t open_seq = 0;
    std::size_t save_as_seq = 0;

    auto seed_one_note = [&](std::size_t idx) {
        const std::string body = "- [ ] task " + std::to_string(idx) + "\r\nsecond line\r\n";
        if (idx % 2 == 0) {
            const NoteId id_a = store_a.create_temporary_note();
            const NoteId id_b = store_b.create_temporary_note();
            CHECK_EQ(id_a, id_b);
            CHECK_EQ(store_a.update_body(id_a, body), store_b.update_body(id_b, body));
        } else {
            const std::string path = "C:/Soak/Seed_" + std::to_string(open_seq++) +
                                     ((idx % 6 == 1) ? ".txt" : ".md");
            const OpenNoteResult res_a = store_a.open_note(path, "", body);
            const OpenNoteResult res_b = store_b.open_note(path, "", body);
            CHECK_EQ(res_a.ok, res_b.ok);
            CHECK_EQ(res_a.note_id, res_b.note_id);
            CHECK_EQ(res_a.already_open, res_b.already_open);
        }
    };

    for (std::size_t i = 0; i < 64; ++i) {
        seed_one_note(i);
    }
    CHECK_EQ(store_a.notes().size(), std::size_t{64});
    CHECK_EQ(verify_stores_and_logs(store_a, store_b, log_a, log_b), std::string{});

    seed_one_note(64);
    CHECK_EQ(store_a.notes().size(), std::size_t{65});
    CHECK_EQ(verify_stores_and_logs(store_a, store_b, log_a, log_b), std::string{});

    // Leading multi-BOMs are always placed strictly before ASCII spaces.
    const std::vector<std::string> alias_pool = {
        "",
        "Alpha",
        "Caf\xC3\xA9 \xF0\x9F\x93\x8C",
        "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E",
        "\xEF\xBB\xBF\xEF\xBB\xBF  Trimmed  ",
        "\xEF\xBB\xBF\xEF\xBB\xBF\xEF\xBB\xBF  \xC2\xA0  \xE3\x80\x80  ",
        "\xC2\xA0\xE3\x80\x80",
        "  \xC2\xA0Wrap\xE3\x80\x80  ",
        "a=b\\c\\n\\r\\t",
        "bad\x01" "ctrl",
        "line\nbreak",
        "car\rret",
        "tab\tchar",
        "del\x7F" "x",
        make_nul_token("nul", "byte"),
        "bad\xFF" "utf8",
        "\xC0\xAF",
    };

    const NoteLockMode lock_choices[] = {
        NoteLockMode::Unlocked,
        NoteLockMode::ViewOnly,
        NoteLockMode::ReadOnly,
        static_cast<NoteLockMode>(3),
        static_cast<NoteLockMode>(99),
        static_cast<NoteLockMode>(255),
    };

    std::size_t collision_evictions = 0;
    std::size_t lock_blocked_updates = 0;
    std::size_t self_alias_calls = 0;

    for (std::size_t step = 0; step < 1200; ++step) {
        if ((step + 1) % 200 == 0) {
            const std::size_t events_before = log_a.size();
            std::vector<NoteRecord> snap_a = store_a.notes();
            std::vector<NoteRecord> snap_b = store_b.notes();
            const NoteId next_a = store_a.next_note_id();
            const NoteId next_b = store_b.next_note_id();

            bool injected_temp = false;
            NoteId injected_id = kInvalidNoteId;
            for (std::size_t idx = 0; idx < snap_a.size(); ++idx) {
                if (snap_a[idx].kind == NoteKind::Temporary) {
                    snap_a[idx].lock_mode = static_cast<NoteLockMode>(99);
                    snap_a[idx].display_alias = "DirtyTemp";
                    snap_b[idx].lock_mode = static_cast<NoteLockMode>(99);
                    snap_b[idx].display_alias = "DirtyTemp";
                    injected_id = snap_a[idx].id;
                    injected_temp = true;
                    break;
                }
            }
            if (!injected_temp) {
                NoteRecord dirty_temp;
                dirty_temp.id = next_a;
                dirty_temp.kind = NoteKind::Temporary;
                dirty_temp.title = "InjectedTemp.md";
                dirty_temp.body = "- [ ] injected\r\n";
                dirty_temp.lock_mode = static_cast<NoteLockMode>(99);
                dirty_temp.display_alias = "DirtyTemp";
                injected_id = dirty_temp.id;
                snap_a.push_back(dirty_temp);
                snap_b.push_back(dirty_temp);
            }

            store_a.restore_session(next_a, std::move(snap_a));
            store_b.restore_session(next_b, std::move(snap_b));

            CHECK_EQ(log_a.size(), events_before);
            const NoteRecord* sanitized = store_a.find(injected_id);
            REQUIRE(sanitized != nullptr);
            CHECK_EQ(sanitized->lock_mode, NoteLockMode::Unlocked);
            CHECK(sanitized->display_alias.empty());
        } else {
            const std::uint32_t roll = rng() % 100;
            const std::size_t count_now = store_a.notes().size();

            if (roll < 7 && count_now < 128) {
                const NoteId id_a = store_a.create_temporary_note();
                const NoteId id_b = store_b.create_temporary_note();
                CHECK_EQ(id_a, id_b);
            } else if (roll < 14 && count_now < 128) {
                const std::string path =
                    "C:/Soak/Open_" + std::to_string(open_seq++) + ((roll & 1u) ? ".md" : ".txt");
                const std::string body = "- [ ] open " + std::to_string(step) + "\r\n";
                const OpenNoteResult res_a = store_a.open_note(path, "", body);
                const OpenNoteResult res_b = store_b.open_note(path, "", body);
                CHECK_EQ(res_a.ok, res_b.ok);
                CHECK_EQ(res_a.note_id, res_b.note_id);
                CHECK_EQ(res_a.already_open, res_b.already_open);
            } else if (count_now > 0) {
                const std::size_t pick = rng() % count_now;
                const NoteId target_id = store_a.notes()[pick].id;

                if (roll < 30) {
                    const NoteRecord* cur = store_a.find(target_id);
                    REQUIRE(cur != nullptr);
                    const NoteLockMode mode =
                        (rng() % 4 == 0) ? cur->lock_mode : lock_choices[rng() % 6];
                    const bool ok_a = store_a.set_lock_mode(target_id, mode);
                    const bool ok_b = store_b.set_lock_mode(target_id, mode);
                    CHECK_EQ(ok_a, ok_b);
                } else if (roll < 52) {
                    if (rng() % 3 == 0) {
                        const NoteRecord* rec_a = store_a.find(target_id);
                        const NoteRecord* rec_b = store_b.find(target_id);
                        REQUIRE(rec_a != nullptr && rec_b != nullptr);
                        const std::size_t alias_len = rec_a->display_alias.size();
                        const bool use_full = (rng() % 2 == 0) || alias_len <= 1;
                        const std::size_t off = use_full ? 0 : (rng() % alias_len);
                        const std::size_t sub_len =
                            use_full ? alias_len : (1 + (rng() % (alias_len - off)));
                        const std::string_view slice_a =
                            std::string_view(rec_a->display_alias).substr(off, sub_len);
                        const std::string_view slice_b =
                            std::string_view(rec_b->display_alias).substr(off, sub_len);
                        const bool ok_a = store_a.set_display_alias(target_id, slice_a);
                        const bool ok_b = store_b.set_display_alias(target_id, slice_b);
                        CHECK_EQ(ok_a, ok_b);
                        ++self_alias_calls;
                    } else {
                        const std::string& raw = alias_pool[rng() % alias_pool.size()];
                        const bool ok_a = store_a.set_display_alias(target_id, raw);
                        const bool ok_b = store_b.set_display_alias(target_id, raw);
                        CHECK_EQ(ok_a, ok_b);
                    }
                } else if (roll < 64) {
                    const NoteRecord* cur = store_a.find(target_id);
                    REQUIRE(cur != nullptr);
                    const bool was_locked = (cur->lock_mode != NoteLockMode::Unlocked);
                    const std::string next_body = (rng() % 8 == 0)
                                                      ? std::string("bad\xFF")
                                                      : ("- [ ] step " + std::to_string(step) +
                                                         "\r\nbody\r\n");
                    const bool ok_a = store_a.update_body(target_id, next_body);
                    const bool ok_b = store_b.update_body(target_id, next_body);
                    CHECK_EQ(ok_a, ok_b);
                    if (was_locked && !ok_a) {
                        ++lock_blocked_updates;
                    }
                } else if (roll < 74) {
                    const NoteRecord* cur = store_a.find(target_id);
                    REQUIRE(cur != nullptr);
                    const std::uint64_t exp_rev =
                        (rng() % 5 == 0) ? (cur->content_revision + 1) : cur->content_revision;
                    const CheckboxToggleResult res_a = store_a.toggle_checkbox(target_id, exp_rev, 3);
                    const CheckboxToggleResult res_b = store_b.toggle_checkbox(target_id, exp_rev, 3);
                    CHECK_EQ(res_a.patched, res_b.patched);
                    CHECK_EQ(res_a.action, res_b.action);
                } else if (roll < 82) {
                    const std::uint32_t reload_kind = rng() % 3;
                    const std::string payload =
                        (reload_kind == 0)
                            ? ("\xEF\xBB\xBF" "- [ ] reloaded " + std::to_string(step) + "\r\n")
                            : ((reload_kind == 1)
                                   ? ("- [ ] lf " + std::to_string(step) + "\n")
                                   : std::string("invalid\xFF"));
                    const bool ok_a = store_a.apply_external_reload(target_id, payload);
                    const bool ok_b = store_b.apply_external_reload(target_id, payload);
                    CHECK_EQ(ok_a, ok_b);
                } else if (roll < 95) {
                    std::vector<std::size_t> opened_indices;
                    for (std::size_t idx = 0; idx < store_a.notes().size(); ++idx) {
                        if (store_a.notes()[idx].kind == NoteKind::Opened) {
                            opened_indices.push_back(idx);
                        }
                    }
                    std::string dest_path;
                    std::string dest_key;
                    if (!opened_indices.empty() && (rng() % 10 < 7)) {
                        const std::size_t victim_idx = opened_indices[rng() % opened_indices.size()];
                        const NoteRecord& victim = store_a.notes()[victim_idx];
                        dest_path = vary_path_case_and_slashes(victim.display_path, rng());
                        dest_key = vary_path_case_and_slashes(victim.canonical_key, rng());
                    } else {
                        dest_path = "C:/Soak/SaveAs_" + std::to_string(save_as_seq++) +
                                    ((rng() % 4 == 0) ? ".txt" : ".md");
                    }
                    const SaveAsCommitResult res_a =
                        store_a.commit_save_as(target_id, dest_path, dest_key);
                    const SaveAsCommitResult res_b =
                        store_b.commit_save_as(target_id, dest_path, dest_key);
                    CHECK_EQ(res_a.ok, res_b.ok);
                    CHECK_EQ(res_a.surviving_id, res_b.surviving_id);
                    CHECK_EQ(res_a.evicted_id, res_b.evicted_id);
                    CHECK_EQ(res_a.format_changed, res_b.format_changed);
                    CHECK_EQ(res_a.obsolete_temp_file_id, res_b.obsolete_temp_file_id);
                    if (res_a.evicted_id != kInvalidNoteId) {
                        ++collision_evictions;
                    }
                } else if (count_now > 65) {
                    const NoteRecord* cur = store_a.find(target_id);
                    REQUIRE(cur != nullptr);
                    if (cur->kind == NoteKind::Temporary) {
                        CHECK_EQ(store_a.delete_temporary_note(target_id),
                                 store_b.delete_temporary_note(target_id));
                    } else {
                        CHECK_EQ(store_a.close_opened_note(target_id),
                                 store_b.close_opened_note(target_id));
                    }
                }
            }
        }

        if ((step + 1) % 50 == 0) {
            CHECK_EQ(verify_stores_and_logs(store_a, store_b, log_a, log_b), std::string{});
        }
    }

    CHECK_EQ(verify_stores_and_logs(store_a, store_b, log_a, log_b), std::string{});
    CHECK(collision_evictions > 0);
    CHECK(lock_blocked_updates > 0);
    CHECK(self_alias_calls > 0);

    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                              t_start)
            .count();
    CHECK(elapsed_ms < 200);
}

TEST(Ux1Scale, ShuffledManifestWithLocksAliasesAndOrphans_RehashOrderIndependent) {
    const auto t_start = std::chrono::steady_clock::now();
    std::mt19937_64 rng(0x01C05E55ULL);

    // Part A: Rehash & Orphan Storm
    constexpr std::size_t kTempCount = 256;
    constexpr std::size_t kOpenedCount = 256;
    constexpr std::size_t kClusterCount = 16;
    constexpr std::size_t kClusterSize = 4;
    constexpr NoteId kOrphanBase = 10000;

    std::vector<NoteId> temp_order;
    std::vector<NoteId> opened_order_a;
    std::vector<NoteId> opened_order_b;
    std::vector<NoteId> popout_order;
    std::vector<std::string> payload_lines;

    payload_lines.push_back("format_version=1");
    payload_lines.push_back("next_note_id=1");
    payload_lines.push_back("active_note_id=" + std::to_string(kOrphanBase + 192));
    payload_lines.push_back("main.left_panel_collapsed=true");

    for (std::size_t i = 0; i < kTempCount; ++i) {
        const NoteId id = static_cast<NoteId>(1 + i);
        const NoteLockMode mode = static_cast<NoteLockMode>(i % 3);
        temp_order.push_back(id);
        payload_lines.push_back("temp." + std::to_string(id) + ".title=Temp_" + std::to_string(i) +
                                ".md");
        if (mode != NoteLockMode::Unlocked) {
            payload_lines.push_back("temp." + std::to_string(id) + ".lock_mode=" +
                                    std::string(lock_mode_token(mode)));
        }
    }

    for (std::size_t i = 0; i < kOpenedCount; ++i) {
        const NoteId id = static_cast<NoteId>(1 + kTempCount + i);
        const NoteLockMode mode = static_cast<NoteLockMode>(i % 3);
        const std::string path = "C:/Notes/Note_" + std::to_string(i) + ".md";
        const std::string alias = make_non_colliding_opened_alias(i);
        opened_order_a.push_back(id);
        opened_order_b.push_back(id);
        payload_lines.push_back("opened." + std::to_string(id) + ".path=" +
                                escape_manifest_value_for_test(path));
        payload_lines.push_back("opened." + std::to_string(id) + ".alias=" +
                                escape_manifest_value_for_test(alias));
        if (mode != NoteLockMode::Unlocked) {
            payload_lines.push_back("opened." + std::to_string(id) + ".lock_mode=" +
                                    std::string(lock_mode_token(mode)));
        }
    }

    for (std::size_t cluster = 0; cluster < kClusterCount; ++cluster) {
        std::vector<NoteId> cluster_ids;
        for (std::size_t slot = 0; slot < kClusterSize; ++slot) {
            const NoteId id =
                static_cast<NoteId>(1 + kTempCount + kOpenedCount + cluster * kClusterSize + slot);
            const std::string path = make_cluster_variant_path(cluster, slot);
            const std::string alias = make_cluster_alias(cluster, slot);
            const NoteLockMode mode = make_cluster_lock_mode(cluster, slot);
            cluster_ids.push_back(id);
            opened_order_a.push_back(id);
            payload_lines.push_back("opened." + std::to_string(id) + ".path=" +
                                    escape_manifest_value_for_test(path));
            payload_lines.push_back("opened." + std::to_string(id) + ".alias=" +
                                    escape_manifest_value_for_test(alias));
            if (mode != NoteLockMode::Unlocked) {
                payload_lines.push_back("opened." + std::to_string(id) + ".lock_mode=" +
                                        std::string(lock_mode_token(mode)));
            }
        }
        std::reverse(cluster_ids.begin(), cluster_ids.end());
        for (NoteId rev_id : cluster_ids) {
            opened_order_b.push_back(rev_id);
        }
    }

    for (std::size_t k = 0; k < 64; ++k) {
        const NoteId id_temp_only = kOrphanBase + static_cast<NoteId>(k);
        const NoteId id_alias_only = kOrphanBase + static_cast<NoteId>(64 + k);
        const NoteId id_lock_only = kOrphanBase + static_cast<NoteId>(128 + k);
        const NoteId id_both_missing_path = kOrphanBase + static_cast<NoteId>(192 + k);
        payload_lines.push_back("temp." + std::to_string(id_temp_only) + ".lock_mode=read_only");
        payload_lines.push_back("opened." + std::to_string(id_alias_only) + ".alias=OrphanAlias_" +
                                std::to_string(k));
        payload_lines.push_back("opened." + std::to_string(id_lock_only) + ".lock_mode=view_only");
        payload_lines.push_back("opened." + std::to_string(id_both_missing_path) +
                                ".alias=OrphanBoth_" + std::to_string(k));
        payload_lines.push_back("opened." + std::to_string(id_both_missing_path) +
                                ".lock_mode=read_only");
    }

    const NoteId orphan_popouts[] = {kOrphanBase, kOrphanBase + 64, kOrphanBase + 128,
                                     kOrphanBase + 192};
    for (NoteId pop_id : orphan_popouts) {
        popout_order.push_back(pop_id);
        const std::string pfx = "popout." + std::to_string(pop_id) + ".";
        payload_lines.push_back(pfx + "layer=normal");
        payload_lines.push_back(pfx + "bounds=10,10,400,300");
        payload_lines.push_back(pfx + "chapters_collapsed=true");
    }

    const std::string temp_order_line = format_id_order_line("temp.order", temp_order);
    const std::string opened_order_line_a = format_id_order_line("opened.order", opened_order_a);
    const std::string opened_order_line_b = format_id_order_line("opened.order", opened_order_b);
    const std::string popout_order_line = format_id_order_line("popout.order", popout_order);

    std::vector<std::string> perm_a = payload_lines;
    std::vector<std::string> perm_b = payload_lines;
    std::shuffle(perm_a.begin(), perm_a.end(), rng);
    std::shuffle(perm_b.begin(), perm_b.end(), rng);
    if (perm_a == perm_b && perm_b.size() >= 2) {
        std::swap(perm_b[0], perm_b[1]);
    }

    perm_a.push_back(temp_order_line);
    perm_a.push_back(opened_order_line_a);
    perm_a.push_back(popout_order_line);

    perm_b.push_back(temp_order_line);
    perm_b.push_back(opened_order_line_b);
    perm_b.push_back(popout_order_line);

    const ManifestParseResult parsed_a = parse_manifest(join_lines(perm_a));
    const ManifestParseResult parsed_b = parse_manifest(join_lines(perm_b));

    REQUIRE(parsed_a.status == ManifestStatus::Ok);
    REQUIRE(parsed_b.status == ManifestStatus::Ok);
    CHECK(parsed_a.snapshot.main_window.left_panel_collapsed);
    CHECK(parsed_b.snapshot.main_window.left_panel_collapsed);
    CHECK_EQ(parsed_a.snapshot.active_note_id, kInvalidNoteId);
    CHECK_EQ(parsed_b.snapshot.active_note_id, kInvalidNoteId);
    CHECK(parsed_a.snapshot.popouts.empty());
    CHECK(parsed_b.snapshot.popouts.empty());
    CHECK_EQ(parsed_a.snapshot.next_note_id,
             static_cast<NoteId>(1 + kTempCount + kOpenedCount + (kClusterCount - 1) * kClusterSize + 1));
    CHECK_EQ(parsed_b.snapshot.next_note_id,
             static_cast<NoteId>(kTempCount + kOpenedCount + kClusterCount * kClusterSize + 1));

    REQUIRE(parsed_a.snapshot.temp_notes.size() == kTempCount);
    REQUIRE(parsed_b.snapshot.temp_notes.size() == kTempCount);
    for (std::size_t i = 0; i < kTempCount; ++i) {
        const NoteRecord& ta = parsed_a.snapshot.temp_notes[i];
        const NoteRecord& tb = parsed_b.snapshot.temp_notes[i];
        CHECK(ta.id < kOrphanBase);
        CHECK_EQ(ta.id, tb.id);
        CHECK_EQ(ta.title, tb.title);
        CHECK_EQ(ta.lock_mode, tb.lock_mode);
        CHECK_EQ(ta.lock_mode, static_cast<NoteLockMode>(i % 3));
    }

    REQUIRE(parsed_a.snapshot.opened_notes.size() == kOpenedCount + kClusterCount);
    REQUIRE(parsed_b.snapshot.opened_notes.size() == kOpenedCount + kClusterCount);
    for (std::size_t i = 0; i < kOpenedCount; ++i) {
        const OpenedNoteEntry& oa = parsed_a.snapshot.opened_notes[i];
        const OpenedNoteEntry& ob = parsed_b.snapshot.opened_notes[i];
        CHECK(oa.id < kOrphanBase);
        CHECK_EQ(oa.id, ob.id);
        CHECK_EQ(oa.display_alias, ob.display_alias);
        CHECK_EQ(oa.display_alias, make_non_colliding_opened_alias(i));
        CHECK_EQ(oa.lock_mode, ob.lock_mode);
        CHECK_EQ(oa.lock_mode, static_cast<NoteLockMode>(i % 3));
    }

    for (std::size_t cluster = 0; cluster < kClusterCount; ++cluster) {
        const OpenedNoteEntry& win_a = parsed_a.snapshot.opened_notes[kOpenedCount + cluster];
        const OpenedNoteEntry& win_b = parsed_b.snapshot.opened_notes[kOpenedCount + cluster];
        const NoteId expected_id_a =
            static_cast<NoteId>(1 + kTempCount + kOpenedCount + cluster * kClusterSize);
        const NoteId expected_id_b =
            static_cast<NoteId>(1 + kTempCount + kOpenedCount + cluster * kClusterSize + 3);
        CHECK_EQ(win_a.id, expected_id_a);
        CHECK_EQ(win_a.display_alias, make_cluster_alias(cluster, 0));
        CHECK_EQ(win_a.lock_mode, make_cluster_lock_mode(cluster, 0));
        CHECK_EQ(win_b.id, expected_id_b);
        CHECK_EQ(win_b.display_alias, make_cluster_alias(cluster, 3));
        CHECK_EQ(win_b.lock_mode, make_cluster_lock_mode(cluster, 3));
    }

    // Pure line-shuffle test with identical opened.order must serialize bit-identically.
    std::vector<std::string> shuffle_1 = payload_lines;
    std::vector<std::string> shuffle_2 = payload_lines;
    std::shuffle(shuffle_1.begin(), shuffle_1.end(), rng);
    std::shuffle(shuffle_2.begin(), shuffle_2.end(), rng);
    if (shuffle_1 == shuffle_2 && shuffle_2.size() >= 2) {
        std::swap(shuffle_2[0], shuffle_2[1]);
    }
    shuffle_1.push_back(temp_order_line);
    shuffle_1.push_back(opened_order_line_a);
    shuffle_1.push_back(popout_order_line);
    shuffle_2.push_back(temp_order_line);
    shuffle_2.push_back(opened_order_line_a);
    shuffle_2.push_back(popout_order_line);

    const ManifestParseResult pure_a = parse_manifest(join_lines(shuffle_1));
    const ManifestParseResult pure_b = parse_manifest(join_lines(shuffle_2));
    REQUIRE(pure_a.status == ManifestStatus::Ok);
    REQUIRE(pure_b.status == ManifestStatus::Ok);
    CHECK_EQ(serialize_manifest(pure_a.snapshot), serialize_manifest(pure_b.snapshot));

    // Part B: Tail-Entry Atomic Gate
    SessionSnapshot gate_snap;
    gate_snap.format_version = kSessionFormatVersion;
    gate_snap.next_note_id = 129;
    for (std::size_t i = 0; i < 64; ++i) {
        NoteRecord temp;
        temp.id = static_cast<NoteId>(1 + i);
        temp.kind = NoteKind::Temporary;
        temp.title = "Temp_" + std::to_string(i) + ".md";
        temp.body = "valid temp body\r\n";
        gate_snap.temp_notes.push_back(std::move(temp));

        OpenedNoteEntry opened;
        opened.id = static_cast<NoteId>(65 + i);
        opened.display_path = "C:/Gate/Note_" + std::to_string(i) + ".md";
        opened.display_alias = "Ok_" + std::to_string(i);
        gate_snap.opened_notes.push_back(std::move(opened));
    }

    struct InvalidAliasCase {
        std::string payload;
        SessionSaveError expected_code;
    };
    const InvalidAliasCase bad_cases[] = {
        {"bad\xFF", SessionSaveError::InvalidUtf8},
        {"a\nb", SessionSaveError::InvalidArgument},
        {"a\rb", SessionSaveError::InvalidArgument},
        {"a\tb", SessionSaveError::InvalidArgument},
        {make_nul_token("a", "b"), SessionSaveError::InvalidArgument},
        {"a\x7F" "b", SessionSaveError::InvalidArgument},
    };

    for (const auto& bad : bad_cases) {
        gate_snap.opened_notes[63].display_alias = bad.payload;
        MemoryFs fs;
        const SessionSaveResult save_res = save_session(fs.make_io(), gate_snap);
        CHECK(!save_res.ok);
        CHECK_EQ(save_res.code, bad.expected_code);
        CHECK(fs.write_log.empty());
        CHECK(fs.files.empty());
    }

    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                              t_start)
            .count();
    CHECK(elapsed_ms < 200);
}

TEST(Ux1Scale, AliasEscapeAndLockPersistenceFixedPoint_ZeroDriftAcross25Cycles) {
    const auto t_start = std::chrono::steady_clock::now();
    std::mt19937_64 rng(0xE5CA9E25ULL);

    // Part A: 25-Cycle Escape Fixed-Point
    SessionSnapshot snap;
    snap.format_version = kSessionFormatVersion;
    snap.main_window.left_panel_collapsed = true;
    snap.active_note_id = 19;
    snap.next_note_id = 37;

    for (std::size_t i = 0; i < 18; ++i) {
        NoteRecord temp;
        temp.id = static_cast<NoteId>(1 + i);
        temp.kind = NoteKind::Temporary;
        temp.title = "Temp_" + std::to_string(i) + ".md";
        temp.body = "- [ ] fixed " + std::to_string(i) + "\r\n";
        temp.has_utf8_bom = (i % 3 == 0);
        temp.line_ending = LineEnding::Crlf;
        temp.lock_mode = static_cast<NoteLockMode>(i % 3);
        snap.temp_notes.push_back(std::move(temp));
    }

    std::string repeated_slash_eq;
    repeated_slash_eq.reserve(1024);
    for (std::size_t i = 0; i < 512; ++i) {
        repeated_slash_eq.append("\\=");
    }
    REQUIRE(repeated_slash_eq.size() == std::size_t{1024});

    const std::vector<std::string> fixed_aliases = {
        repeated_slash_eq,
        "\\n",
        "\\r",
        "\\t",
        "\\=",
        "trail\\",
        "\\",
        "\xC2\xA0" "NBSPWrap" "\xC2\xA0",
        "\xE3\x80\x80" "WideWrap" "\xE3\x80\x80",
        "\xC2\xA0" "Mix" "\xE3\x80\x80" "Mid" "\xC2\xA0",
        "Caf\xC3\xA9",
        "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E",
        "\xF0\x9F\x93\x8C",
        "Caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xF0\x9F\x93\x8C =\\n\\",
        "===",
        "\\\\\\",
        "\\n\\r\\t\\=",
        "",
    };
    REQUIRE(fixed_aliases.size() == std::size_t{18});

    for (std::size_t i = 0; i < 18; ++i) {
        OpenedNoteEntry opened;
        opened.id = static_cast<NoteId>(19 + i);
        opened.display_path = "C:/Fixed/Opened_" + std::to_string(i) + ".md";
        opened.display_alias = fixed_aliases[i];
        opened.lock_mode = static_cast<NoteLockMode>(i % 3);
        snap.opened_notes.push_back(std::move(opened));
    }

    const std::string canonical_manifest = serialize_manifest(snap);
    SessionSnapshot current = snap;

    for (std::size_t cycle = 0; cycle < 25; ++cycle) {
        MemoryFs fs;
        const SessionSaveResult saved = save_session(fs.make_io(), current);
        REQUIRE(saved.ok);

        if (cycle % 2 == 0) {
            std::string& manifest_ref = fs.files[std::string(kSessionManifestRelPath)];
            manifest_ref = "\xEF\xBB\xBF" + convert_lf_to_crlf(manifest_ref);
        }

        const SessionLoadResult loaded = load_session(fs.make_io());
        REQUIRE(loaded.status == SessionLoadStatus::Ok);
        CHECK(loaded.warnings.empty());
        CHECK_EQ(serialize_manifest(loaded.snapshot), canonical_manifest);
        CHECK(loaded.snapshot.main_window.left_panel_collapsed);

        REQUIRE(loaded.snapshot.temp_notes.size() == snap.temp_notes.size());
        for (std::size_t i = 0; i < snap.temp_notes.size(); ++i) {
            CHECK_EQ(loaded.snapshot.temp_notes[i].lock_mode, snap.temp_notes[i].lock_mode);
            CHECK_EQ(loaded.snapshot.temp_notes[i].body, snap.temp_notes[i].body);
            CHECK_EQ(loaded.snapshot.temp_notes[i].has_utf8_bom, snap.temp_notes[i].has_utf8_bom);
        }

        REQUIRE(loaded.snapshot.opened_notes.size() == snap.opened_notes.size());
        for (std::size_t i = 0; i < snap.opened_notes.size(); ++i) {
            CHECK_EQ(loaded.snapshot.opened_notes[i].lock_mode, snap.opened_notes[i].lock_mode);
            CHECK_EQ(loaded.snapshot.opened_notes[i].display_alias,
                     snap.opened_notes[i].display_alias);
        }

        current = loaded.snapshot;
    }

    // Part B: 500-Input Cross-Module Normalization Parity
    const std::string fragments[] = {
        "Note",
        "Caf\xC3\xA9",
        "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E",
        "\xF0\x9F\x93\x8C",
        "\xC2\xA0",
        "\xE3\x80\x80",
        "\\",
        "=",
        " ",
    };
    const std::string ctrl_bytes[] = {
        std::string(1, '\0'),
        std::string(1, '\x01'),
        std::string(1, '\t'),
        std::string(1, '\n'),
        std::string(1, '\r'),
        std::string(1, '\x1F'),
        std::string(1, '\x7F'),
    };
    const std::string invalid_utf8_bytes[] = {
        "\xFF",
        "\xC0\xAF",
        "\xED\xA0\x80",
    };

    NoteStore parity_store;
    const OpenNoteResult open_res = parity_store.open_note("C:/Parity/a.md", "", "body");
    REQUIRE(open_res.ok);
    const NoteId parity_id = open_res.note_id;
    const std::string sentinel = "__sentinel__";

    std::size_t accepted_non_empty = 0;
    std::size_t accepted_cleared = 0;
    std::size_t rejected_ctrl = 0;
    std::size_t rejected_utf8 = 0;

    for (std::size_t i = 0; i < 500; ++i) {
        // Leading BOMs strictly precede any leading ASCII spaces.
        std::string raw = make_bom_prefix(static_cast<std::size_t>(rng() % 21));
        const std::size_t lead_spaces = static_cast<std::size_t>(rng() % 5);
        raw.append(lead_spaces, ' ');

        const std::uint64_t mode = rng() % 10;
        if (mode < 2) {
            // Blank-only payload (optional NBSP/U+3000)
            const std::size_t blanks = static_cast<std::size_t>(rng() % 4);
            for (std::size_t b = 0; b < blanks; ++b) {
                raw.append((rng() % 2 == 0) ? "\xC2\xA0" : "\xE3\x80\x80");
            }
        } else {
            const std::size_t parts = 1 + static_cast<std::size_t>(rng() % 5);
            for (std::size_t p = 0; p < parts; ++p) {
                raw.append(fragments[rng() % 9]);
            }
            if (mode == 8) {
                raw.append(ctrl_bytes[rng() % 7]);
            } else if (mode == 9) {
                raw.append(invalid_utf8_bytes[rng() % 3]);
            }
        }

        const std::size_t trail_spaces = static_cast<std::size_t>(rng() % 5);
        raw.append(trail_spaces, ' ');

        REQUIRE(parity_store.set_display_alias(parity_id, sentinel));
        const bool store_ok = parity_store.set_display_alias(parity_id, raw);
        const std::string store_alias = parity_store.find(parity_id)->display_alias;

        if (!is_valid_utf8(raw)) {
            const std::string manifest =
                "format_version=1\nopened.1.path=C:/Test/a.md\nopened.1.alias=" + raw + "\n";
            const ManifestParseResult parsed = parse_manifest(manifest);
            CHECK(!store_ok);
            CHECK_EQ(store_alias, sentinel);
            CHECK_EQ(parsed.status, ManifestStatus::InvalidUtf8);
            ++rejected_utf8;
        } else {
            const std::string manifest =
                "format_version=1\nopened.1.path=C:/Test/a.md\nopened.1.alias=" +
                escape_manifest_value_for_test(raw) + "\n";
            const ManifestParseResult parsed = parse_manifest(manifest);
            REQUIRE(parsed.status == ManifestStatus::Ok);
            REQUIRE(parsed.snapshot.opened_notes.size() == std::size_t{1});

            const bool manifest_ok = parsed.warnings.empty();
            CHECK_EQ(store_ok, manifest_ok);
            if (store_ok && manifest_ok) {
                CHECK_EQ(parsed.snapshot.opened_notes[0].display_alias, store_alias);
                if (store_alias.empty()) {
                    ++accepted_cleared;
                } else {
                    ++accepted_non_empty;
                }
            } else {
                CHECK_EQ(store_alias, sentinel);
                CHECK(parsed.snapshot.opened_notes[0].display_alias.empty());
                ++rejected_ctrl;
            }
        }
    }

    CHECK(accepted_non_empty > 0);
    CHECK(accepted_cleared > 0);
    CHECK(rejected_ctrl > 0);
    CHECK(rejected_utf8 > 0);

    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                              t_start)
            .count();
    CHECK(elapsed_ms < 200);
}

TEST(Ux1Scale, SearchWithDisplayAlias65TokensAnd1000Notes_RanksAndSortsWithinBudget) {
    // Part A: 65-Token Sort-Threshold & No-Double-Count Ranking
    {
        std::mt19937 rng(0xA11A5065u);
        constexpr std::size_t kTokenCount = 65;
        std::vector<std::string> tokens;
        tokens.reserve(kTokenCount);
        for (std::size_t i = 0; i < kTokenCount; ++i) {
            tokens.push_back(format_tok_id(i));
        }

        std::string query;
        for (std::size_t i = 0; i < kTokenCount; ++i) {
            if (i > 0) {
                if (i % 3 == 0) {
                    query.append("\xC2\xA0");
                } else if (i % 3 == 1) {
                    query.append("\xE3\x80\x80");
                } else {
                    query.push_back(' ');
                }
            }
            query.append((i % 2 == 0) ? to_ascii_upper_copy(tokens[i]) : tokens[i]);
            if (i % 13 == 0) {
                query.push_back(' ');
                query.append(tokens[i]);  // Duplicate token to verify deduplication at 65 unique.
            }
        }

        const std::size_t tiers[] = {0, 1, 2, 16, 31, 32, 33, 63, 64, 65};
        std::vector<NoteRecord> rank_notes;
        rank_notes.reserve(384);
        NoteId next_id = 1;

        for (std::size_t tier : tiers) {
            for (std::size_t n_idx = 0; n_idx < 32; ++n_idx) {
                std::vector<std::size_t> perm(kTokenCount);
                for (std::size_t p = 0; p < kTokenCount; ++p) {
                    perm[p] = p;
                }
                std::shuffle(perm.begin(), perm.end(), rng);

                NoteRecord rec;
                rec.id = next_id++;
                rec.kind = NoteKind::Opened;

                std::size_t in_title = tier / 2;
                if (tier == 1) {
                    in_title = (n_idx % 2 == 1) ? 1 : 0;
                } else if (tier >= 2 && in_title == 0) {
                    in_title = 1;
                }

                for (std::size_t p = 0; p < in_title; ++p) {
                    append_token_spaced(rec.title, tokens[perm[p]]);
                }
                for (std::size_t p = in_title; p < tier; ++p) {
                    append_token_spaced(rec.display_alias, tokens[perm[p]]);
                }
                if (n_idx % 2 == 1 && tier >= 1 && tier <= 64 && in_title > 0) {
                    // Repeat an already-matched title token in display_alias (must not double-count).
                    append_token_spaced(rec.display_alias, to_ascii_upper_copy(tokens[perm[0]]));
                }
                for (std::size_t p = tier; p < kTokenCount; ++p) {
                    const std::string& tok = tokens[perm[p]];
                    append_token_spaced(rec.body,
                                        (p % 2 == 0) ? to_ascii_upper_copy(tok) : tok);
                }
                rank_notes.push_back(std::move(rec));
            }
        }

        // 64 near-miss decoys missing exactly 1 token.
        for (std::size_t d = 0; d < 64; ++d) {
            std::vector<std::size_t> perm(kTokenCount);
            for (std::size_t p = 0; p < kTokenCount; ++p) {
                perm[p] = p;
            }
            std::shuffle(perm.begin(), perm.end(), rng);

            NoteRecord decoy;
            decoy.id = next_id++;
            decoy.kind = NoteKind::Opened;
            for (std::size_t p = 0; p < 22; ++p) {
                append_token_spaced(decoy.title, tokens[perm[p]]);
            }
            for (std::size_t p = 22; p < 44; ++p) {
                append_token_spaced(decoy.display_alias, tokens[perm[p]]);
            }
            for (std::size_t p = 44; p < 64; ++p) {
                append_token_spaced(decoy.body, tokens[perm[p]]);
            }
            rank_notes.push_back(std::move(decoy));
        }

        std::shuffle(rank_notes.begin(), rank_notes.end(), rng);
        const std::vector<NoteId> actual = search_notes(rank_notes, query);
        const std::vector<NoteId> expected = naive_search_oracle(rank_notes, query);
        CHECK_EQ(actual.size(), std::size_t{320});
        CHECK(actual == expected);
    }

    // Part B: 1,000-Note Periodic/Long Alias Micro-Soak
    {
        std::mt19937 rng(0xA11A5100u);
        std::vector<NoteRecord> soak_notes;
        soak_notes.reserve(1000);

        const std::string nul_tok = make_nul_token("nul", "tok");
        const std::string nul_tok_upper = make_nul_token("NUL", "TOK");
        const std::string nul_tok_x = make_nul_token("tok", "x");

        auto make_periodic_body = [&](std::size_t idx, bool include_alpha, bool include_beta) {
            std::string body;
            body.reserve(1088);
            while (body.size() < 960) {
                body.append("ababababab ");
            }
            if (idx % 7 == 0) {
                body.append("pin_note ");
            }
            if (include_alpha) {
                body.append("alpha ");
            }
            if (include_beta) {
                body.append("beta ");
            }
            if (idx % 11 == 0) {
                body.append("body_tail ");
            }
            if (idx % 19 == 0) {
                body.append("z ");
            }
            body.append("end_");
            body.append(std::to_string(idx));
            return body;
        };

        for (std::size_t i = 0; i < 500; ++i) {
            NoteRecord temp;
            temp.id = static_cast<NoteId>(1 + i);
            temp.kind = NoteKind::Temporary;
            temp.title = (i % 10 == 0) ? ("temp_pin_note_" + std::to_string(i))
                                       : ("temp_note_" + std::to_string(i));
            temp.body = make_periodic_body(i, (i % 3 == 0), (i % 4 == 0));
            soak_notes.push_back(std::move(temp));
        }

        for (std::size_t i = 0; i < 500; ++i) {
            NoteRecord opened;
            opened.id = static_cast<NoteId>(501 + i);
            opened.kind = NoteKind::Opened;
            const bool empty_title = (i % 5 == 0);
            opened.title = empty_title ? std::string{} : ("opened_" + std::to_string(i) + ".md");

            const std::size_t target_len = 256 + static_cast<std::size_t>(rng() % 256);
            std::string suffix;
            if (i % 6 == 0) {
                suffix.push_back(' ');
                suffix.append(nul_tok);
            }
            if (empty_title) {
                suffix.append(" empty_title_hit alias_only");
            }
            if (i % 9 == 0) {
                suffix.append(" \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E");
            }
            if (i % 13 == 0) {
                suffix.push_back(' ');
                suffix.append(nul_tok_x);
            }
            if (i % 17 == 0) {
                suffix.append(" periodic_end");
            }
            if (i % 23 == 0) {
                suffix.append(" ababac");
            }

            const std::size_t prefix_target = target_len - suffix.size();
            std::string alias;
            alias.reserve(target_len);
            while (alias.size() + 11 <= prefix_target) {
                if ((alias.size() & 31u) == 0) {
                    alias.append("Caf\xC3\xA9 \xF0\x9F\x93\x8C ");
                } else {
                    alias.append("ababa");
                }
            }
            while (alias.size() < prefix_target) {
                alias.push_back('a');
            }
            alias.append(suffix);
            opened.display_alias = std::move(alias);
            opened.body = make_periodic_body(500 + i, (i % 2 == 0), (i % 5 == 0));
            soak_notes.push_back(std::move(opened));
        }

        const std::vector<std::string> queries = {
            "AbAbAc",
            "pin_note",
            "PIN_NOTE\xC2\xA0" "alpha",
            "alpha\xE3\x80\x80" "BETA",
            nul_tok,
            nul_tok_upper + "\xC2\xA0" "AbAb",
            "alpha ALPHA\xC2\xA0" "Alpha\xE3\x80\x80" "aLpHa",
            "abababababZ",
            "abababababababY",
            "Caf\xC3\xA9",
            "\xF0\x9F\x93\x8C",
            "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xC2\xA0" "Caf\xC3\xA9",
            "empty_title_hit",
            "EMPTY_TITLE_HIT\xE3\x80\x80" "alias_only",
            "body_tail",
            "BODY_TAIL alpha",
            "periodic_end",
            "z",
            "Z\xC2\xA0" "A",
            "no_such_token_xyz",
            "alpha no_such_token_xyz",
            "  \xC2\xA0\t\r\n\f\v\xE3\x80\x80  ",
            "ababa\xC2\xA0" "ababab\xE3\x80\x80" "pin_note",
            nul_tok_x + " " + to_ascii_upper_copy(nul_tok_x) + "\xE3\x80\x80" "abab",
        };
        REQUIRE(queries.size() == std::size_t{24});

        std::vector<std::vector<NoteId>> run1(queries.size());
        std::vector<std::vector<NoteId>> run2(queries.size());

        const auto t_start = std::chrono::steady_clock::now();
        for (std::size_t q = 0; q < queries.size(); ++q) {
            run1[q] = search_notes(soak_notes, queries[q]);
        }
        for (std::size_t q = 0; q < queries.size(); ++q) {
            run2[q] = search_notes(soak_notes, queries[q]);
        }
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                  t_start)
                .count();
        CHECK(elapsed_ms < 200);

        CHECK_EQ(run1[21].size(), std::size_t{1000});
        for (std::size_t q = 0; q < queries.size(); ++q) {
            CHECK(run1[q] == run2[q]);
            const std::vector<NoteId> expected = naive_search_oracle(soak_notes, queries[q]);
            CHECK(run1[q] == expected);
        }
    }
}
