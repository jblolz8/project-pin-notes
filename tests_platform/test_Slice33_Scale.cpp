#include "TestFramework.hpp"
#include "NoteEditorTestHelpers.hpp"

#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/TextUtils.hpp"
#include "platform/Utf8Win32.hpp"
#include "ui/FontLoader.hpp"
#include "ui/NoteEditorHost.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <richedit.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using pin_notes::core::LineEnding;
using pin_notes::core::NoteEvent;
using pin_notes::core::NoteEventKind;
using pin_notes::core::NoteId;
using pin_notes::core::NoteKind;
using pin_notes::core::NoteRecord;
using pin_notes::core::NoteStore;
using pin_notes::core::fnv1a_64;
using pin_notes::core::kInvalidNoteId;
using pin_notes::core::kInvalidSubscriptionId;
using pin_notes::core::normalize_to_cr;
using pin_notes::platform::utf8_to_wide;
using pin_notes::test::TestContext;
using pin_notes::test_platform::ScopedCommandHost;
using pin_notes::test_platform::simulate_user_replace;
using pin_notes::ui::FontLoader;
using pin_notes::ui::NoteEditorHost;
using pin_notes::ui::Theme;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::kDefaultEditorMaxChars;

constexpr std::array<float, 7> kDpiScales = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.5f, 3.0f};

struct ScopedFlag {
    explicit ScopedFlag(bool& target) noexcept : target_(target), previous_(target) {
        target_ = true;
    }

    ~ScopedFlag() noexcept {
        target_ = previous_;
    }

    ScopedFlag(const ScopedFlag&) = delete;
    ScopedFlag& operator=(const ScopedFlag&) = delete;

private:
    bool& target_;
    bool previous_;
};

NoteRecord make_note(NoteId id,
                     std::string body,
                     LineEnding eol,
                     std::uint64_t revision = 1,
                     NoteKind kind = NoteKind::Opened) {
    return pin_notes::test_platform::make_editor_note(
        id, std::move(body), eol, revision, kind, "scale.md");
}

CHARRANGE get_selection(HWND edit_hwnd) {
    return pin_notes::test_platform::get_editor_selection(edit_hwnd);
}

LONG query_utf16_len(HWND hwnd) {
    GETTEXTLENGTHEX gtl{};
    gtl.flags = GTL_DEFAULT | GTL_NUMCHARS;
    gtl.codepage = 1200;
    const LRESULT len = ::SendMessageW(hwnd, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&gtl), 0);
    return (len > 0) ? static_cast<LONG>(len) : 0;
}

void hash_mix_u64(std::uint64_t& acc, std::uint64_t value) noexcept {
    constexpr std::uint64_t kPrime = 1099511628211ULL;
    for (int i = 0; i < 8; ++i) {
        const unsigned char byte = static_cast<unsigned char>((value >> (i * 8)) & 0xFFu);
        acc ^= byte;
        acc *= kPrime;
    }
}

void hash_mix_str(std::uint64_t& acc, std::string_view text) noexcept {
    hash_mix_u64(acc, static_cast<std::uint64_t>(text.size()));
    hash_mix_u64(acc, fnv1a_64(text));
}

bool is_low_surrogate(wchar_t ch) noexcept {
    const auto code = static_cast<std::uint16_t>(ch);
    return code >= 0xDC00u && code <= 0xDFFFu;
}

std::size_t snap_off_low_surrogate(const std::wstring& wide, std::size_t pos) noexcept {
    if (pos > wide.size()) {
        pos = wide.size();
    }
    if (pos > 0 && pos < wide.size() && is_low_surrogate(wide[pos])) {
        --pos;
    }
    return pos;
}

bool range_removes_all_cr(const std::wstring& wide, std::size_t start, std::size_t end) noexcept {
    for (std::size_t i = 0; i < wide.size(); ++i) {
        if (i >= start && i < end) {
            continue;
        }
        if (wide[i] == L'\r') {
            return false;
        }
    }
    return true;
}

std::string repeat_str(std::string_view unit, std::size_t count) {
    std::string out;
    out.reserve(unit.size() * count);
    for (std::size_t i = 0; i < count; ++i) {
        out.append(unit);
    }
    return out;
}

// Builds multi-line UTF-8 text mixing ASCII, "café", "日本語", and "😀" (2 UTF-16 code units)
// with exact normalized (bare-CR) UTF-16 code-unit length target_utf16 and trailing "😀" when
// target_utf16 >= 2.
std::string build_exact_utf16_doc(std::size_t target_utf16, LineEnding eol) {
    if (target_utf16 == 0u) {
        return {};
    }
    if (target_utf16 == 1u) {
        return "x";
    }

    constexpr std::string_view kEmojiUtf8 = "\xF0\x9F\x98\x80";  // U+1F600 (2 UTF-16 code units)
    constexpr std::string_view kLineBody =
        "abcde caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xF0\x9F\x98\x80";  // 17 units
    constexpr std::size_t kLineUnits = 18u;  // kLineBody (17) + normalized EOL (1)
    const std::string_view eol_bytes = (eol == LineEnding::Crlf) ? "\r\n" : "\n";

    const std::size_t prefix_units = target_utf16 - 2u;
    const std::size_t full_lines = prefix_units / kLineUnits;
    const std::size_t rem_units = prefix_units % kLineUnits;

    std::string out;
    out.reserve(full_lines * (kLineBody.size() + eol_bytes.size()) + rem_units + kEmojiUtf8.size());
    for (std::size_t i = 0; i < full_lines; ++i) {
        out.append(kLineBody);
        out.append(eol_bytes);
    }
    out.append(rem_units, 'x');
    out.append(kEmojiUtf8);
    return out;
}

struct RunSummary {
    bool ok = false;
    std::uint64_t transcript_hash = 0;
    std::size_t edit_calls = 0;
    std::size_t peer_sync_applied = 0;
    std::size_t spurious_rejected = 0;
    std::size_t mixed_edits = 0;
    std::size_t self_echoes = 0;
    NoteId final_note_id = kInvalidNoteId;
    std::uint64_t final_revision = 0;
    LineEnding final_line_ending = LineEnding::Crlf;
    std::string final_cr_text;
    LONG final_sel_min = -1;
    LONG final_sel_max = -1;
};

void run_seeded_soak(TestContext& _ctx, std::uint32_t seed, RunSummary& out) {
    out = RunSummary{};
    out.transcript_hash = fnv1a_64("pin-notes-slice33-seeded-soak");

    FontLoader fonts{};
    fonts.load_default(nullptr);
    NoteStore store{};

    std::size_t edit_calls = 0;
    std::size_t peer_sync_applied = 0;
    std::size_t spurious_rejected = 0;
    std::size_t mixed_edits = 0;
    std::size_t self_echoes = 0;
    bool in_user_edit = false;

    NoteEditorHost editor{};
    ScopedCommandHost host(L"SeededSoak", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts));

    const auto open1 = store.open_note("C:\\notes\\crlf.md", "", "crlf\r\nseed");
    const auto open2 = store.open_note("C:\\notes\\lf.md", "", "lf\nseed");
    const auto open3 = store.open_note("C:\\notes\\mixed.md", "", "m1\r\nm2\nm3\r\n");
    REQUIRE(open1.ok && open2.ok && open3.ok);
    const NoteId id1 = open1.note_id;
    const NoteId id2 = open2.note_id;
    const NoteId id3 = open3.note_id;

    const auto sub_id = store.subscribe([&](const NoteEvent& ev) {
        if (ev.kind != NoteEventKind::NoteContentChanged &&
            ev.kind != NoteEventKind::NoteReloaded) {
            return;
        }
        const NoteRecord* rec = store.find(ev.note_id);
        if (rec == nullptr) {
            return;
        }
        if (editor.sync_from_store(*rec)) {
            if (in_user_edit) {
                ++self_echoes;
            } else {
                ++peer_sync_applied;
            }
        }
    });
    REQUIRE(sub_id != kInvalidSubscriptionId);

    editor.set_edit_callback([&](NoteId note_id, std::string restored) -> std::uint64_t {
        const std::size_t call_index = edit_calls++;
        if (note_id == id3) {
            ++mixed_edits;
        }
        if (note_id == id2) {
            CHECK(restored.find('\r') == std::string::npos);
        }

        hash_mix_u64(out.transcript_hash, note_id);
        hash_mix_str(out.transcript_hash, restored);

        ScopedFlag flag(in_user_edit);
        store.update_body(note_id, restored);
        const NoteRecord* updated = store.find(note_id);
        if (updated == nullptr) {
            return 0;
        }
        if ((call_index & 1u) != 0u) {
            editor.acknowledge_revision(note_id, updated->content_revision);
            return 0;
        }
        return updated->content_revision;
    });

    REQUIRE(editor.load_note(*store.find(id1)));

    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> op_dist(0, 99);
    std::uniform_int_distribution<std::size_t> payload_dist(0, 5);
    std::uniform_int_distribution<std::size_t> peer_dist(0, 3);

    constexpr std::array<const wchar_t*, 6> kInsertPayloads = {
        L"ab",
        L"\r",
        L"caf\u00E9",
        L"\u65E5\u672C\u8A9E",
        L"\xD83D\xDE00",
        L"",
    };
    constexpr std::array<std::string_view, 4> kPeerCrlfPayloads = {
        "a\r\n",
        "x\r\ny",
        "p\r\nq\r\nr",
        "crlf\r\n\xF0\x9F\x98\x80\r\n",
    };
    constexpr std::array<std::string_view, 4> kPeerLfPayloads = {
        "a\n",
        "x\ny",
        "p\nq\nr",
        "lf\n\xE6\x97\xA5\n",
    };

    std::size_t dpi_idx = 0;
    std::size_t spurious_hits = 0;

    for (std::size_t step = 0; step < 512u; ++step) {
        const int op = op_dist(rng);

        if (op < 40) {
            // Op 1: Valid user edit on Note 1 or Note 2 (keep body <= 2 KB, surrogate-safe offsets).
            NoteId active_id = editor.loaded_note_id();
            if (active_id == id3) {
                const NoteId target = ((rng() & 1u) == 0u) ? id1 : id2;
                REQUIRE(editor.load_note(*store.find(target)));
                active_id = target;
            }

            const std::string cr = editor.read_cr_text_utf8();
            const auto wide_opt = utf8_to_wide(cr);
            REQUIRE(wide_opt.has_value());
            const std::wstring& wide = *wide_opt;

            const bool has_cr = (wide.find(L'\r') != std::wstring::npos);
            const std::uint32_t branch_roll = rng();

            if (active_id == id2 && !has_cr) {
                // Recover from an undo that transiently landed on a single-line Note 2 snapshot.
                std::uniform_int_distribution<std::size_t> pos_dist(0u, wide.size());
                const std::size_t pos = snap_off_low_surrogate(wide, pos_dist(rng));
                simulate_user_replace(editor.hwnd(), static_cast<LONG>(pos), static_cast<LONG>(pos),
                                      L"\r");
                CHECK_EQ(editor.loaded_line_ending(), LineEnding::Lf);
                CHECK_EQ(store.find(id2)->line_ending, LineEnding::Lf);
            } else if (active_id == id2 && has_cr && (branch_roll % 9u == 0u)) {
                // Transiently delete all newlines in Note 2, then re-insert '\r' (must stay LF).
                std::wstring no_cr;
                no_cr.reserve(wide.size());
                for (wchar_t ch : wide) {
                    if (ch != L'\r') {
                        no_cr.push_back(ch);
                    }
                }
                simulate_user_replace(editor.hwnd(), 0, static_cast<LONG>(wide.size()),
                                      no_cr.c_str());
                CHECK_EQ(editor.loaded_line_ending(), LineEnding::Lf);
                CHECK(store.find(id2)->body.find('\r') == std::string::npos);

                std::uniform_int_distribution<std::size_t> pos_dist(0u, no_cr.size());
                const std::size_t pos = snap_off_low_surrogate(no_cr, pos_dist(rng));
                simulate_user_replace(editor.hwnd(), static_cast<LONG>(pos), static_cast<LONG>(pos),
                                      L"\r");
                CHECK_EQ(editor.loaded_line_ending(), LineEnding::Lf);
                CHECK_EQ(store.find(id2)->line_ending, LineEnding::Lf);
            } else if (cr.size() >= 1900u && !wide.empty()) {
                // Keep body bounded <= 2 KB by trimming up to 64 code units cleanly.
                std::uniform_int_distribution<std::size_t> start_dist(0u, wide.size() - 1u);
                std::size_t start = snap_off_low_surrogate(wide, start_dist(rng));
                std::size_t end = std::min<std::size_t>(wide.size(), start + 64u);
                end = snap_off_low_surrogate(wide, end);
                if (end < start) {
                    end = start;
                }
                if (active_id == id2 && range_removes_all_cr(wide, start, end)) {
                    const std::size_t cr_pos = wide.find(L'\r');
                    if (cr_pos != std::wstring::npos && cr_pos > 0u) {
                        start = 0u;
                        end = snap_off_low_surrogate(wide, std::min<std::size_t>(cr_pos, 64u));
                    } else if (cr_pos != std::wstring::npos && cr_pos + 1u < wide.size()) {
                        start = cr_pos + 1u;
                        end = snap_off_low_surrogate(
                            wide, std::min<std::size_t>(wide.size(), start + 64u));
                    } else {
                        end = start;
                    }
                }
                simulate_user_replace(editor.hwnd(), static_cast<LONG>(start),
                                      static_cast<LONG>(end), L"");
            } else {
                std::uniform_int_distribution<std::size_t> pos_dist(0u, wide.size());
                const std::size_t start = snap_off_low_surrogate(wide, pos_dist(rng));
                const std::size_t max_end = std::min<std::size_t>(wide.size(), start + 8u);
                std::uniform_int_distribution<std::size_t> end_dist(start, max_end);
                std::size_t end = snap_off_low_surrogate(wide, end_dist(rng));
                if (end < start) {
                    end = start;
                }
                if (active_id == id2 && end > start && range_removes_all_cr(wide, start, end)) {
                    end = start;
                }
                const std::size_t p_idx = payload_dist(rng);
                const wchar_t* replacement = kInsertPayloads[p_idx];
                if (p_idx == 5u && end == start) {
                    replacement = L"x";
                }
                simulate_user_replace(editor.hwnd(), static_cast<LONG>(start),
                                      static_cast<LONG>(end), replacement);
            }
        } else if (op < 55) {
            // Op 2: Peer update_body or apply_external_reload preserving EOL class.
            const bool target_lf = ((rng() & 1u) != 0u);
            const bool use_reload = ((rng() & 1u) != 0u);
            const std::size_t p_idx = peer_dist(rng);
            const NoteId target = target_lf ? id2 : id1;
            const std::string_view peer_body =
                target_lf ? kPeerLfPayloads[p_idx] : kPeerCrlfPayloads[p_idx];
            if (use_reload) {
                REQUIRE(store.apply_external_reload(target, peer_body));
            } else {
                REQUIRE(store.update_body(target, peer_body));
            }
        } else if (op < 63) {
            // Op 3: Redundant matching-revision sync_from_store and wrong-NoteId sync_from_store.
            const NoteId cur = editor.loaded_note_id();
            const NoteRecord* cur_rec = store.find(cur);
            REQUIRE(cur_rec != nullptr);
            CHECK(!editor.sync_from_store(*cur_rec));

            const NoteId other = (cur == id1) ? id2 : ((cur == id2) ? id3 : id1);
            const NoteRecord* other_rec = store.find(other);
            REQUIRE(other_rec != nullptr);
            CHECK(!editor.sync_from_store(*other_rec));
        } else if (op < 71) {
            // Op 4: View <-> Edit toggle with same-revision load_note (strict no-op).
            const std::size_t calls_before = edit_calls;
            const CHARRANGE sel_before = get_selection(editor.hwnd());
            const bool undo_before = editor.can_undo();
            const NoteRecord* cur_rec = store.find(editor.loaded_note_id());
            REQUIRE(cur_rec != nullptr);

            editor.set_visible(false);
            CHECK(editor.load_note(*cur_rec));
            editor.set_visible(true);

            CHECK_EQ(edit_calls, calls_before);
            const CHARRANGE sel_after = get_selection(editor.hwnd());
            CHECK_EQ(sel_after.cpMin, sel_before.cpMin);
            CHECK_EQ(sel_after.cpMax, sel_before.cpMax);
            CHECK_EQ(editor.can_undo(), undo_before);
        } else if (op < 81) {
            // Op 5: Spurious EN_CHANGE on unchanged buffer (including Note 3 Mixed guard).
            const bool can_leave_current =
                (editor.loaded_note_id() != id2) ||
                (store.find(id2)->body.find('\n') != std::string::npos);
            if ((spurious_hits++ & 1u) == 0u && editor.loaded_note_id() != id3 &&
                can_leave_current) {
                REQUIRE(editor.load_note(*store.find(id3)));
            }
            const std::size_t calls_before = edit_calls;
            const WPARAM wp = MAKEWPARAM(editor.control_id(), EN_CHANGE);
            const LPARAM lp = reinterpret_cast<LPARAM>(editor.hwnd());
            CHECK(!editor.handle_command(wp, lp));
            CHECK_EQ(edit_calls, calls_before);
            ++spurious_rejected;
        } else if (op < 89) {
            // Op 6: Live DPI scale cycling.
            const std::size_t calls_before = edit_calls;
            const float scale = kDpiScales[dpi_idx++ % kDpiScales.size()];
            editor.set_dpi_scale(scale);
            CHECK_EQ(editor.dpi_scale(), scale);
            CHECK_EQ(edit_calls, calls_before);
        } else {
            // Op 7: Undo / redo traversal.
            const bool prefer_undo = ((rng() & 1u) == 0u);
            if (prefer_undo && editor.can_undo()) {
                CHECK(editor.undo());
            } else if (!prefer_undo && editor.can_redo()) {
                CHECK(editor.redo());
            } else if (editor.can_undo()) {
                CHECK(editor.undo());
            } else if (editor.can_redo()) {
                CHECK(editor.redo());
            }
        }

        // Per-step global invariants.
        CHECK_EQ(self_echoes, std::size_t{0});
        CHECK_EQ(mixed_edits, std::size_t{0});

        const NoteId loaded_id = editor.loaded_note_id();
        const NoteRecord* loaded_rec = store.find(loaded_id);
        REQUIRE(loaded_rec != nullptr);
        const std::string cr_now = editor.read_cr_text_utf8();
        CHECK_EQ(cr_now, normalize_to_cr(loaded_rec->body));
        CHECK(cr_now.find('\n') == std::string::npos);
        CHECK(cr_now.find('\0') == std::string::npos);

        const LONG len_now = query_utf16_len(editor.hwnd());
        const CHARRANGE sel_now = get_selection(editor.hwnd());
        CHECK(sel_now.cpMin >= 0 && sel_now.cpMin <= len_now);
        CHECK(sel_now.cpMax >= 0 && sel_now.cpMax <= len_now);

        const NoteRecord* lf_rec = store.find(id2);
        REQUIRE(lf_rec != nullptr);
        CHECK(lf_rec->body.find('\r') == std::string::npos);
    }

    const CHARRANGE final_sel = get_selection(editor.hwnd());
    out.edit_calls = edit_calls;
    out.peer_sync_applied = peer_sync_applied;
    out.spurious_rejected = spurious_rejected;
    out.mixed_edits = mixed_edits;
    out.self_echoes = self_echoes;
    out.final_note_id = editor.loaded_note_id();
    out.final_revision = editor.loaded_revision();
    out.final_line_ending = editor.loaded_line_ending();
    out.final_cr_text = editor.read_cr_text_utf8();
    out.final_sel_min = final_sel.cpMin;
    out.final_sel_max = final_sel.cpMax;

    hash_mix_u64(out.transcript_hash, static_cast<std::uint64_t>(out.edit_calls));
    hash_mix_u64(out.transcript_hash, static_cast<std::uint64_t>(out.peer_sync_applied));
    hash_mix_u64(out.transcript_hash, static_cast<std::uint64_t>(out.spurious_rejected));
    hash_mix_u64(out.transcript_hash, out.final_note_id);
    hash_mix_u64(out.transcript_hash, out.final_revision);
    hash_mix_u64(out.transcript_hash, static_cast<std::uint64_t>(out.final_line_ending));
    hash_mix_str(out.transcript_hash, out.final_cr_text);
    hash_mix_u64(out.transcript_hash, static_cast<std::uint64_t>(out.final_sel_min));
    hash_mix_u64(out.transcript_hash, static_cast<std::uint64_t>(out.final_sel_max));

    editor.set_edit_callback({});
    store.unsubscribe(sub_id);
    out.ok = true;
}

struct UndoRunSummary {
    bool ok = false;
    std::size_t undo_steps = 0;
    std::size_t redo_steps = 0;
    std::size_t peer_sync_applied = 0;
    std::size_t self_echoes = 0;
    std::uint64_t transcript_hash = 0;
    std::string final_cr_text;
    std::string expected_final_cr_text;
};

void run_undo_soak(TestContext& _ctx, UndoRunSummary& out) {
    out = UndoRunSummary{};
    out.transcript_hash = fnv1a_64("pin-notes-slice33-undo-soak");

    FontLoader fonts{};
    fonts.load_default(nullptr);
    NoteStore store{};

    std::size_t peer_sync_applied = 0;
    std::size_t self_echoes = 0;
    bool in_user_edit = false;

    NoteEditorHost editor{};
    ScopedCommandHost host(L"UndoSoak", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts));

    const auto opened = store.open_note("C:\\notes\\undo.md", "", "L000\n");
    REQUIRE(opened.ok);
    const NoteId id = opened.note_id;

    const auto sub_id = store.subscribe([&](const NoteEvent& ev) {
        if (ev.kind != NoteEventKind::NoteContentChanged &&
            ev.kind != NoteEventKind::NoteReloaded) {
            return;
        }
        const NoteRecord* rec = store.find(ev.note_id);
        if (rec == nullptr) {
            return;
        }
        if (editor.sync_from_store(*rec)) {
            if (in_user_edit) {
                ++self_echoes;
            } else {
                ++peer_sync_applied;
            }
        }
    });
    REQUIRE(sub_id != kInvalidSubscriptionId);

    editor.set_edit_callback([&](NoteId note_id, std::string restored) -> std::uint64_t {
        ScopedFlag flag(in_user_edit);
        store.update_body(note_id, restored);
        const NoteRecord* updated = store.find(note_id);
        return (updated != nullptr) ? updated->content_revision : 0;
    });

    REQUIRE(editor.load_note(*store.find(id)));

    std::vector<std::string> history;
    history.reserve(121u);
    history.push_back(editor.read_cr_text_utf8());

    // Edit #0: delete the lone '\n' so NoteStore transiently detects single-line Crlf.
    simulate_user_replace(editor.hwnd(), 4, 5, L"");
    const NoteRecord* after_e0 = store.find(id);
    REQUIRE(after_e0 != nullptr);
    CHECK_EQ(after_e0->body, std::string("L000"));
    CHECK_EQ(after_e0->line_ending, LineEnding::Crlf);
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Lf);
    history.push_back(editor.read_cr_text_utf8());

    // Edits #1..#119: alternate head {0, 0} and end {len, len} (non-adjacent discrete undo items).
    for (int i = 1; i < 120; ++i) {
        const LONG len = query_utf16_len(editor.hwnd());
        const LONG pos = ((i & 1) != 0) ? 0 : len;
        std::wstring payload = L"\rL" + std::to_wstring(i);
        if (i % 5 == 0) {
            payload += L"\xD83D\xDE00";
        }
        simulate_user_replace(editor.hwnd(), pos, pos, payload.c_str());

        const NoteRecord* rec = store.find(id);
        REQUIRE(rec != nullptr);
        CHECK_EQ(rec->line_ending, LineEnding::Lf);
        CHECK(rec->body.find('\r') == std::string::npos);
        history.push_back(editor.read_cr_text_utf8());
    }

    std::size_t cursor = history.size() - 1u;
    std::size_t undo_steps = 0;
    while (editor.can_undo()) {
        if (cursor == 0u) {
            CHECK(false);
            break;
        }
        REQUIRE(editor.undo());
        ++undo_steps;
        --cursor;

        const std::string cr = editor.read_cr_text_utf8();
        const NoteRecord* rec = store.find(id);
        REQUIRE(rec != nullptr);
        CHECK_EQ(cr, history[cursor]);
        CHECK_EQ(cr, normalize_to_cr(rec->body));
        CHECK(rec->body.find('\r') == std::string::npos);

        hash_mix_str(out.transcript_hash, cr);
        hash_mix_str(out.transcript_hash, rec->body);
    }

    std::size_t redo_steps = 0;
    while (editor.can_redo()) {
        if (cursor + 1u >= history.size()) {
            CHECK(false);
            break;
        }
        REQUIRE(editor.redo());
        ++redo_steps;
        ++cursor;

        const std::string cr = editor.read_cr_text_utf8();
        const NoteRecord* rec = store.find(id);
        REQUIRE(rec != nullptr);
        CHECK_EQ(cr, history[cursor]);
        CHECK_EQ(cr, normalize_to_cr(rec->body));
        CHECK(rec->body.find('\r') == std::string::npos);

        hash_mix_str(out.transcript_hash, cr);
        hash_mix_str(out.transcript_hash, rec->body);
    }

    out.undo_steps = undo_steps;
    out.redo_steps = redo_steps;
    out.peer_sync_applied = peer_sync_applied;
    out.self_echoes = self_echoes;
    out.final_cr_text = editor.read_cr_text_utf8();
    out.expected_final_cr_text = history.back();

    hash_mix_u64(out.transcript_hash, static_cast<std::uint64_t>(undo_steps));
    hash_mix_u64(out.transcript_hash, static_cast<std::uint64_t>(redo_steps));
    hash_mix_str(out.transcript_hash, out.final_cr_text);

    editor.set_edit_callback({});
    store.unsubscribe(sub_id);
    out.ok = true;
}

}  // namespace

TEST(Slice33_Scale, Utf16BoundaryCrossingsAndDenseNewlineExpansion) {
    FontLoader fonts{};
    NoteEditorHost editor{};
    ScopedCommandHost host(L"BoundaryScale", &editor);
    REQUIRE(host.valid());
    REQUIRE(editor.create(host.hwnd(), &fonts));

    CHECK_EQ(::SendMessageW(editor.hwnd(), EM_GETLIMITTEXT, 0, 0),
             static_cast<LRESULT>(kDefaultEditorMaxChars));

    std::string last_body;
    std::size_t edit_calls = 0;
    std::uint64_t rev = 1;
    editor.set_edit_callback([&](NoteId, std::string body) -> std::uint64_t {
        ++edit_calls;
        last_body = std::move(body);
        return ++rev;
    });

    constexpr std::array<std::size_t, 5> kBoundaryTargets = {32767u, 32768u, 32769u, 65535u, 65536u};
    constexpr std::array<LineEnding, 2> kEndings = {LineEnding::Crlf, LineEnding::Lf};

    NoteId next_id = 1;
    for (const LineEnding eol : kEndings) {
        for (const std::size_t target_utf16 : kBoundaryTargets) {
            const std::string expected = build_exact_utf16_doc(target_utf16, eol);
            const std::string expected_cr = normalize_to_cr(expected);
            const auto expected_wide = utf8_to_wide(expected_cr);
            REQUIRE(expected_wide.has_value());
            CHECK_EQ(expected_wide->size(), target_utf16);

            const std::size_t calls_before = edit_calls;
            REQUIRE(editor.load_note(make_note(next_id++, expected, eol, 1)));
            CHECK_EQ(edit_calls, calls_before);
            CHECK_EQ(query_utf16_len(editor.hwnd()), static_cast<LONG>(target_utf16));

            const std::string actual_cr = editor.read_cr_text_utf8();
            CHECK_EQ(actual_cr, expected_cr);
            CHECK(actual_cr.find('\n') == std::string::npos);
            CHECK(actual_cr.find('\0') == std::string::npos);

            if (target_utf16 == 65536u) {
                simulate_user_replace(editor.hwnd(), 65536, 65536, L"!");
                CHECK_EQ(query_utf16_len(editor.hwnd()), static_cast<LONG>(65537));
                CHECK_EQ(edit_calls, calls_before + std::size_t{1});
                CHECK_EQ(last_body, expected + "!");
                if (eol == LineEnding::Crlf) {
                    CHECK(last_body.find("\r\n") != std::string::npos);
                } else {
                    CHECK(last_body.find('\r') == std::string::npos);
                }

                simulate_user_replace(editor.hwnd(), 65536, 65537, L"");
                CHECK_EQ(query_utf16_len(editor.hwnd()), static_cast<LONG>(65536));
                CHECK_EQ(edit_calls, calls_before + std::size_t{2});
                CHECK_EQ(last_body, expected);
                CHECK_EQ(editor.read_cr_text_utf8(), expected_cr);
            }
        }
    }

    // Shrink clamping across 16-bit seams from selection {65536, 65536}.
    const NoteId shrink_id = 100;
    const std::string shrink_base = build_exact_utf16_doc(65536u, LineEnding::Lf);
    REQUIRE(editor.load_note(make_note(shrink_id, shrink_base, LineEnding::Lf, 1)));
    CHARRANGE end_sel{65536, 65536};
    ::SendMessageW(editor.hwnd(), EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&end_sel));
    const CHARRANGE verified_sel = get_selection(editor.hwnd());
    CHECK_EQ(verified_sel.cpMin, static_cast<LONG>(65536));
    CHECK_EQ(verified_sel.cpMax, static_cast<LONG>(65536));

    const std::size_t calls_before_shrink = edit_calls;
    constexpr std::array<std::size_t, 3> kShrinkTargets = {65535u, 32767u, 0u};
    std::uint64_t shrink_rev = 2;
    for (const std::size_t new_len : kShrinkTargets) {
        const std::string shrunk = build_exact_utf16_doc(new_len, LineEnding::Lf);
        REQUIRE(editor.sync_from_store(make_note(shrink_id, shrunk, LineEnding::Lf, shrink_rev++)));
        CHECK_EQ(query_utf16_len(editor.hwnd()), static_cast<LONG>(new_len));
        const CHARRANGE after_sel = get_selection(editor.hwnd());
        CHECK_EQ(after_sel.cpMin, static_cast<LONG>(new_len));
        CHECK_EQ(after_sel.cpMax, static_cast<LONG>(new_len));
        CHECK_EQ(edit_calls, calls_before_shrink);
    }

    // Dense all-newline expansion probe (4,096 consecutive empty lines).
    const std::string crlf_4096 = repeat_str("\r\n", 4096u);
    REQUIRE(editor.load_note(make_note(200, crlf_4096, LineEnding::Crlf, 1)));
    CHECK_EQ(query_utf16_len(editor.hwnd()), static_cast<LONG>(4096));
    simulate_user_replace(editor.hwnd(), 2048, 2048, L"X");
    CHECK_EQ(last_body.size(), std::size_t{8193});
    CHECK_EQ(last_body[4096], 'X');

    const std::string lf_4096 = repeat_str("\n", 4096u);
    REQUIRE(editor.load_note(make_note(201, lf_4096, LineEnding::Lf, 1)));
    CHECK_EQ(query_utf16_len(editor.hwnd()), static_cast<LONG>(4096));
    simulate_user_replace(editor.hwnd(), 2048, 2048, L"X");
    CHECK_EQ(last_body.size(), std::size_t{4097});
    CHECK(last_body.find('\r') == std::string::npos);

    const std::string mixed_2048 = repeat_str("\r\n\n", 2048u);
    REQUIRE(editor.load_note(make_note(202, mixed_2048, LineEnding::Mixed, 1)));
    CHECK_EQ(editor.loaded_line_ending(), LineEnding::Mixed);
    const std::size_t calls_before_spurious = edit_calls;
    const WPARAM spurious_wparam = MAKEWPARAM(editor.control_id(), EN_CHANGE);
    const LPARAM spurious_lparam = reinterpret_cast<LPARAM>(editor.hwnd());
    CHECK(!editor.handle_command(spurious_wparam, spurious_lparam));
    CHECK_EQ(edit_calls, calls_before_spurious);
}

TEST(Slice33_Scale, SeededInterleavedOperationsAreBitDeterministicAndEchoFree) {
    RunSummary run_a{};
    RunSummary run_b{};
    run_seeded_soak(_ctx, 1337u, run_a);
    run_seeded_soak(_ctx, 1337u, run_b);

    REQUIRE(run_a.ok);
    REQUIRE(run_b.ok);
    CHECK(run_a.edit_calls > std::size_t{40});
    CHECK_EQ(run_a.transcript_hash, run_b.transcript_hash);
    CHECK_EQ(run_a.edit_calls, run_b.edit_calls);
    CHECK_EQ(run_a.peer_sync_applied, run_b.peer_sync_applied);
    CHECK_EQ(run_a.spurious_rejected, run_b.spurious_rejected);
    CHECK_EQ(run_a.mixed_edits, std::size_t{0});
    CHECK_EQ(run_b.mixed_edits, std::size_t{0});
    CHECK_EQ(run_a.self_echoes, std::size_t{0});
    CHECK_EQ(run_b.self_echoes, std::size_t{0});
    CHECK_EQ(run_a.final_note_id, run_b.final_note_id);
    CHECK_EQ(run_a.final_revision, run_b.final_revision);
    CHECK_EQ(run_a.final_line_ending, run_b.final_line_ending);
    CHECK_EQ(run_a.final_cr_text, run_b.final_cr_text);
    CHECK_EQ(run_a.final_sel_min, run_b.final_sel_min);
    CHECK_EQ(run_a.final_sel_max, run_b.final_sel_max);
}

TEST(Slice33_Scale, DpiThemeMonospaceAndRecreateChurnZeroLeakNoDrift) {
    FontLoader fonts{};
    fonts.load_default(nullptr);

    Theme alt_theme = default_win98_theme();
    alt_theme.palette.surface = RGB(238, 240, 245);
    alt_theme.palette.text_primary = RGB(20, 28, 40);

    NoteEditorHost editor{};
    ScopedCommandHost host(L"DpiThemeChurn", &editor);
    REQUIRE(host.valid());

    // Warmup cycle so one-time OS / Msftedit.dll caches settle before leak baselining.
    REQUIRE(editor.create(host.hwnd(), &fonts, &default_win98_theme(), 1.0f, 1001, false));
    editor.set_dpi_scale(1.25f);
    editor.set_theme(&alt_theme);
    editor.set_monospace(true);
    editor.destroy();

    std::size_t edit_calls = 0;
    std::uint64_t rev = 1;
    editor.set_edit_callback([&](NoteId, std::string) -> std::uint64_t {
        ++edit_calls;
        return ++rev;
    });

    const HANDLE proc = ::GetCurrentProcess();

    // Phase A: 256-step live DPI / theme / monospace churn with undo preservation and zero drift.
    REQUIRE(editor.create(host.hwnd(), &fonts, &default_win98_theme(), 1.0f, 1001, false));
    REQUIRE(editor.load_note(make_note(1, "alpha\nbeta", LineEnding::Lf, 1)));
    simulate_user_replace(editor.hwnd(), 5, 5, L"!");
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK(editor.can_undo());

    REQUIRE(editor.font_handle() != nullptr);
    LOGFONTW lf0{};
    REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf0), &lf0) == sizeof(lf0));
    const LONG h100 = std::abs(lf0.lfHeight);
    CHECK(h100 >= 16);

    // Warm up RichEdit's bounded internal font-metric cache across the 7 DPI scales x 2 families
    // so steady-state leak detection below catches any unbounded HFONT/GDI handle leak.
    for (const float scale : kDpiScales) {
        editor.set_dpi_scale(scale);
        editor.set_monospace(true);
        editor.set_monospace(false);
    }
    editor.set_dpi_scale(1.0f);
    CHECK_EQ(edit_calls, std::size_t{1});
    CHECK(editor.can_undo());

    const DWORD gdi_base_a = ::GetGuiResources(proc, GR_GDIOBJECTS);
    const DWORD user_base_a = ::GetGuiResources(proc, GR_USEROBJECTS);
    CHECK(gdi_base_a > DWORD{0});
    CHECK(user_base_a > DWORD{0});

    std::mt19937 rng(0x33D91u);
    for (std::size_t step = 0; step < 256u; ++step) {
        const std::size_t scale_offset = static_cast<std::size_t>(rng()) % kDpiScales.size();
        const float expected_scale = kDpiScales[(step + scale_offset) % kDpiScales.size()];
        const bool use_alt_theme = ((step & 1u) != 0u);
        const bool use_mono = ((step & 1u) != 0u);

        editor.set_dpi_scale(expected_scale);
        editor.set_theme(use_alt_theme ? &alt_theme : &default_win98_theme());
        editor.set_monospace(use_mono);

        CHECK_EQ(editor.dpi_scale(), expected_scale);
        REQUIRE(editor.font_handle() != nullptr);
        LOGFONTW lf{};
        REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf), &lf) == sizeof(lf));
        CHECK(std::abs(lf.lfHeight) >= 16);
        CHECK_EQ(edit_calls, std::size_t{1});
        CHECK(editor.can_undo());
    }

    editor.set_dpi_scale(1.0f);
    editor.set_monospace(false);
    REQUIRE(editor.font_handle() != nullptr);
    LOGFONTW lf_end{};
    REQUIRE(::GetObjectW(editor.font_handle(), sizeof(lf_end), &lf_end) == sizeof(lf_end));
    CHECK_EQ(std::abs(lf_end.lfHeight), h100);

    CHECK_EQ(::GetGuiResources(proc, GR_GDIOBJECTS), gdi_base_a);
    CHECK_EQ(::GetGuiResources(proc, GR_USEROBJECTS), user_base_a);

    // Phase B: 16-cycle RAII recreate churn alternating font_loader between &fonts and nullptr.
    editor.destroy();
    const DWORD gdi_base_b = ::GetGuiResources(proc, GR_GDIOBJECTS);
    const DWORD user_base_b = ::GetGuiResources(proc, GR_USEROBJECTS);
    CHECK(gdi_base_b > DWORD{0});
    CHECK(user_base_b > DWORD{0});

    for (std::size_t i = 0; i < 16u; ++i) {
        const FontLoader* loader = ((i & 1u) == 0u) ? &fonts : nullptr;
        REQUIRE(editor.create(host.hwnd(), loader, &default_win98_theme(), 1.0f, 1001, false));
        const HWND captured = editor.hwnd();
        REQUIRE(captured != nullptr);
        REQUIRE(editor.load_note(make_note(100u + i, "line1\nline2", LineEnding::Lf, 1)));
        simulate_user_replace(captured, 5, 5, L"+");
        editor.set_dpi_scale(1.5f);
        editor.destroy();
        CHECK(::IsWindow(captured) == FALSE);
    }

    CHECK_EQ(::GetGuiResources(proc, GR_GDIOBJECTS), gdi_base_b);
    CHECK_EQ(::GetGuiResources(proc, GR_USEROBJECTS), user_base_b);
    editor.set_edit_callback({});
}

TEST(Slice33_Scale, MultiLevelUndoQueueUnwindRewindPreservesEolWithoutEcho) {
    UndoRunSummary pass_a{};
    UndoRunSummary pass_b{};
    run_undo_soak(_ctx, pass_a);
    run_undo_soak(_ctx, pass_b);

    REQUIRE(pass_a.ok);
    REQUIRE(pass_b.ok);
    CHECK(pass_a.undo_steps >= std::size_t{50});
    CHECK_EQ(pass_a.redo_steps, pass_a.undo_steps);
    CHECK_EQ(pass_a.peer_sync_applied, std::size_t{0});
    CHECK_EQ(pass_a.self_echoes, std::size_t{0});
    CHECK_EQ(pass_a.final_cr_text, pass_a.expected_final_cr_text);

    CHECK_EQ(pass_a.undo_steps, pass_b.undo_steps);
    CHECK_EQ(pass_a.redo_steps, pass_b.redo_steps);
    CHECK_EQ(pass_a.transcript_hash, pass_b.transcript_hash);
}
