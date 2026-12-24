#pragma once

#include "core/NoteTypes.hpp"

#include <span>
#include <string_view>
#include <vector>

namespace pin_notes::core {

// Searches across all notes (Temporary and Opened) using multi-token ASCII case-insensitive AND
// matching against note.title, note.display_alias (Opened notes only), and note.body (exact UTF-8
// byte matching for non-ASCII sequences).
//
// Whitespace splitting matches is_blank_utf8() (core/TextUtils.hpp): ASCII whitespace (' ', '\t',
// '\r', '\n', '\f', '\v'), UTF-8 NBSP (U+00A0), and UTF-8 Ideographic Space (U+3000).
//
// Behavior:
// - Empty or whitespace-only query returns all NoteIds in original input order.
// - Otherwise, query is split on whitespace and deduplicated after ASCII lowercasing. A note
//   matches iff every unique token appears in note.title, note.display_alias (Opened notes only),
//   or note.body.
// - Matching results are ranked by descending count of unique tokens matched in title/alias
//   (counting at most once per unique token):
//     * Rank 0 (highest): all unique tokens match in title/alias
//     * Rank 1 (middle):  some (1..K-1) unique tokens match in title/alias (more hits first)
//     * Rank 2 (lowest):  0 tokens match in title/alias (body-only match)
//   Ties preserve original input order (std::stable_sort).
std::vector<NoteId> search_notes(std::span<const NoteRecord> notes, std::string_view query);

}  // namespace pin_notes::core
