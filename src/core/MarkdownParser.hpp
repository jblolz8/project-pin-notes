#pragma once

#include "core/NoteTypes.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pin_notes::core {

enum class BlockKind : std::uint8_t {
    Heading,
    Paragraph,
    CodeBlock,
    ListItem,
    HorizontalRule,
};

enum class InlineStyle : std::uint8_t {
    None = 0,
    Bold = 1u << 0,
    Italic = 1u << 1,
    Strikethrough = 1u << 2,
    Code = 1u << 3,
    Link = 1u << 4,
};

constexpr InlineStyle operator|(InlineStyle a, InlineStyle b) noexcept {
    return static_cast<InlineStyle>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}

constexpr InlineStyle operator&(InlineStyle a, InlineStyle b) noexcept {
    return static_cast<InlineStyle>(static_cast<std::uint8_t>(a) & static_cast<std::uint8_t>(b));
}

constexpr InlineStyle& operator|=(InlineStyle& a, InlineStyle b) noexcept {
    a = a | b;
    return a;
}

constexpr InlineStyle& operator&=(InlineStyle& a, InlineStyle b) noexcept {
    a = a & b;
    return a;
}

constexpr bool has_style(InlineStyle flags, InlineStyle flag) noexcept {
    return (static_cast<std::uint8_t>(flags) & static_cast<std::uint8_t>(flag)) != 0;
}

struct InlineSpan {
    std::string text;
    InlineStyle style = InlineStyle::None;
    std::string href;

    bool operator==(const InlineSpan&) const = default;
};

struct RenderBlock {
    BlockKind kind = BlockKind::Paragraph;
    std::vector<InlineSpan> inlines;
    std::string code_text;
    std::string code_language;
    std::uint8_t heading_level = 0;
    std::uint32_t quote_depth = 0;
    // 0-based list nesting depth for BlockKind::ListItem (0 for top-level list items, 1 for nested,
    // etc.). For non-ListItem blocks, use enclosing_list_count to distinguish top-level blocks (0)
    // from blocks nested inside a depth-0 list item (1), depth-1 list item (2), etc.
    std::uint32_t list_depth = 0;
    std::uint32_t enclosing_list_count = 0;
    bool list_ordered = false;
    std::uint32_t list_number = 0;
    bool is_task = false;
    bool task_checked = false;
    std::size_t task_mark_offset = 0;

    bool operator==(const RenderBlock&) const = default;
};

struct ChapterHeading {
    std::uint8_t level = 1;
    std::string plain_text;
    std::size_t block_index = 0;

    bool operator==(const ChapterHeading&) const = default;
};

struct CheckboxSpan {
    std::size_t block_index = 0;
    std::size_t mark_offset = 0;
    bool checked = false;

    bool operator==(const CheckboxSpan&) const = default;
};

struct ParsedDocument {
    bool ok = false;
    std::vector<RenderBlock> blocks;
    std::vector<ChapterHeading> headings;
    std::vector<CheckboxSpan> checkboxes;
};

// Parses BOM-free UTF-8 Markdown into flat render blocks, chapter headings, and exact-offset
// task checkbox spans. Short-circuits immediately for NoteFormat::PlainText (.txt) without
// invoking md4c. Returns ok = false cleanly on invalid UTF-8 or oversize inputs.
ParsedDocument parse_markdown(std::string_view bom_free_body, NoteFormat format);

}  // namespace pin_notes::core
