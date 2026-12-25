#pragma once

#include "core/NoteTypes.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace pin_notes::core {

struct BomSplitResult {
    bool has_bom = false;
    std::string_view body;
};

// ASCII-only lowercase fold (leaves non-ASCII UTF-8 bytes untouched).
constexpr char ascii_tolower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// Strict RFC 3629 UTF-8 validation (rejects overlongs, UTF-16 surrogates, >U+10FFFF, truncated).
bool is_valid_utf8(std::string_view bytes) noexcept;

// Splits a leading UTF-8 BOM (EF BB BF) if present; does not allocate.
BomSplitResult split_utf8_bom(std::string_view bytes) noexcept;

// Re-prepends UTF-8 BOM when has_bom is true.
std::string join_utf8_bom(std::string_view bom_free_body, bool has_bom);

// Detects dominant line ending. Empty or single-line buffers default to LineEnding::Crlf (ADR-0004).
LineEnding detect_line_ending(std::string_view bom_free_body) noexcept;

// Converts CRLF / LF to bare CR ('\r') for Stage 3 RICHEDIT50W host input.
std::string normalize_to_cr(std::string_view bom_free_body);

// Restores bare CR ('\r') (or mixed breaks) back to target line ending (Crlf/Mixed -> "\r\n", Lf -> "\n").
std::string restore_from_cr(std::string_view cr_text, LineEnding target);

// Returns byte length of UTF-8 whitespace at text[pos] (1 for ASCII whitespace, 2 for NBSP
// U+00A0, 3 for Ideographic Space U+3000), or 0 if not whitespace / out of bounds.
std::size_t whitespace_prefix_len_utf8(std::string_view text, std::size_t pos) noexcept;

// True if empty or contains only whitespace (ASCII whitespace or UTF-8 NBSP/U+3000).
bool is_blank_utf8(std::string_view bom_free_body) noexcept;

// Validates and normalizes an Opened note display alias in a single fixed-point pass:
// - Rejects (returns std::nullopt) invalid UTF-8 or ASCII control characters (< 0x20, 0x7F).
// - Iteratively trims outer ASCII spaces (' ') and strips leading UTF-8 BOMs (EF BB BF).
// - Returns an empty string_view when only whitespace (per whitespace_prefix_len_utf8) and/or
//   UTF-8 BOM sequences remain; preserves outer NBSP/U+3000 when visible content is present.
// Non-allocating: returned string_view aliases raw_alias (or is empty).
std::optional<std::string_view> normalize_display_alias(std::string_view raw_alias) noexcept;

// Temporary notes are always Markdown; Opened notes are PlainText iff ASCII case-insensitive ".txt".
NoteFormat detect_note_format(NoteKind kind, std::string_view title_or_path) noexcept;

// Lexical Windows path canonicalization (UTF-8): '/'->'\', '.'/'..' collapse, UNC preserved, ASCII lowercase.
std::string canonicalize_windows_path_key_utf8(std::string_view path);

// Extracts the trailing filename component from a Windows/POSIX path.
std::string extract_filename_utf8(std::string_view path);

// 64-bit FNV-1a content hash for self-write suppression comparisons.
std::uint64_t fnv1a_64(std::string_view data) noexcept;

// Bounds-checked surgical toggle of a GFM task checkbox marker at mark_offset (' ' <-> 'x', 'X' -> ' ').
// Returns true iff mark_offset is valid and surrounded by '[' and ']'.
bool patch_task_checkbox(std::string& bom_free_body, std::size_t mark_offset) noexcept;

// Strictly allowlists case-insensitive http://, https://, and mailto: URLs (<= 32767 bytes,
// valid UTF-8, no outer spaces or ASCII control chars < 0x20 / 0x7F), rejecting dangerous
// schemes, UNC paths, and blank/hostless targets.
bool is_safe_hyperlink_url(std::string_view href) noexcept;

}  // namespace pin_notes::core
