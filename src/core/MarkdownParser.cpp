#include "core/MarkdownParser.hpp"

#include "core/TextUtils.hpp"
#include "md4c.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pin_notes::core {

namespace {

constexpr std::size_t kNoBlock = std::numeric_limits<std::size_t>::max();
constexpr std::string_view kUtf8Replacement = "\xEF\xBF\xBD";
// Cap Markdown input well below md4c's internal 32-bit unsigned MD_TEMP_BUFFER (~2.67 GiB) and
// signed 32-bit n_block_bytes overflow thresholds.
constexpr std::size_t kMaxMarkdownBytes =
    std::min<std::size_t>(std::numeric_limits<MD_SIZE>::max(), 256u * 1024u * 1024u);

void append_utf8_codepoint(std::string& out, std::uint32_t cp) {
    if (cp == 0 || (cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) {
        out.append(kUtf8Replacement);
        return;
    }
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

void append_decoded_entity(std::string& out, std::string_view entity) {
    if (entity.size() < 3 || entity.front() != '&' || entity.back() != ';') {
        out.append(entity);
        return;
    }
    const std::string_view inner = entity.substr(1, entity.size() - 2);
    if (!inner.empty() && inner[0] == '#') {
        if (inner.size() >= 2 && (inner[1] == 'x' || inner[1] == 'X')) {
            const std::string_view digits = inner.substr(2);
            if (!digits.empty() && digits.size() <= 6) {
                std::uint32_t cp = 0;
                bool valid = true;
                for (char c : digits) {
                    std::uint32_t d = 0;
                    if (c >= '0' && c <= '9') {
                        d = static_cast<std::uint32_t>(c - '0');
                    } else if (c >= 'a' && c <= 'f') {
                        d = static_cast<std::uint32_t>(10 + (c - 'a'));
                    } else if (c >= 'A' && c <= 'F') {
                        d = static_cast<std::uint32_t>(10 + (c - 'A'));
                    } else {
                        valid = false;
                        break;
                    }
                    cp = (cp << 4) | d;
                }
                if (valid) {
                    append_utf8_codepoint(out, cp);
                    return;
                }
            }
        } else {
            const std::string_view digits = inner.substr(1);
            if (!digits.empty() && digits.size() <= 7) {
                std::uint32_t cp = 0;
                bool valid = true;
                for (char c : digits) {
                    if (c < '0' || c > '9') {
                        valid = false;
                        break;
                    }
                    cp = cp * 10u + static_cast<std::uint32_t>(c - '0');
                }
                if (valid) {
                    append_utf8_codepoint(out, cp);
                    return;
                }
            }
        }
        out.append(entity);
        return;
    }

    struct NamedEntity {
        std::string_view name;
        std::string_view utf8;
    };
    static constexpr NamedEntity kNamedEntities[] = {
        {"amp", "&"},
        {"lt", "<"},
        {"gt", ">"},
        {"quot", "\""},
        {"apos", "'"},
        {"nbsp", "\xC2\xA0"},
        {"ndash", "\xE2\x80\x93"},
        {"mdash", "\xE2\x80\x94"},
        {"hellip", "\xE2\x80\xA6"},
        {"copy", "\xC2\xA9"},
        {"reg", "\xC2\xAE"},
        {"trade", "\xE2\x84\xA2"},
        {"bull", "\xE2\x80\xA2"},
        {"middot", "\xC2\xB7"},
        {"lsquo", "\xE2\x80\x98"},
        {"rsquo", "\xE2\x80\x99"},
        {"ldquo", "\xE2\x80\x9C"},
        {"rdquo", "\xE2\x80\x9D"},
    };
    for (const auto& entry : kNamedEntities) {
        if (entry.name == inner) {
            out.append(entry.utf8);
            return;
        }
    }
    out.append(entity);
}

std::string extract_attribute(const MD_ATTRIBUTE& attr) {
    if (attr.text == nullptr || attr.size == 0) {
        return {};
    }
    if (attr.substr_offsets == nullptr || attr.substr_types == nullptr) {
        return std::string(attr.text, static_cast<std::size_t>(attr.size));
    }

    std::string out;
    out.reserve(static_cast<std::size_t>(attr.size));
    for (std::size_t i = 0; attr.substr_offsets[i] < attr.size; ++i) {
        const MD_OFFSET start = attr.substr_offsets[i];
        const MD_OFFSET end = attr.substr_offsets[i + 1];
        if (end < start || end > attr.size) {
            break;
        }
        const std::string_view part(attr.text + start, static_cast<std::size_t>(end - start));
        if (attr.substr_types[i] == MD_TEXT_NULLCHAR) {
            out.append(kUtf8Replacement);
        } else if (attr.substr_types[i] == MD_TEXT_ENTITY) {
            append_decoded_entity(out, part);
        } else {
            out.append(part);
        }
    }
    return out;
}

struct ListFrame {
    bool ordered = false;
    std::uint32_t next_number = 0;
};

enum class ContainerKind : std::uint8_t {
    Quote,
    List,
    ListItem,
};

struct ContainerFrame {
    ContainerKind kind = ContainerKind::Quote;
    std::size_t block_index = kNoBlock;
    bool used_primary = false;
};

struct ParserState {
    std::string_view source;
    ParsedDocument doc;
    std::size_t active_block_idx = kNoBlock;
    std::uint32_t quote_depth = 0;
    std::vector<ListFrame> list_stack;
    std::vector<ContainerFrame> container_stack;
    std::uint32_t strong_depth = 0;
    std::uint32_t em_depth = 0;
    std::uint32_t del_depth = 0;
    std::uint32_t code_depth = 0;
    std::vector<std::string> href_stack;
    bool last_was_nullchar = false;
    bool failed = false;

    std::uint32_t current_list_depth() const noexcept {
        return list_stack.empty() ? 0u : static_cast<std::uint32_t>(list_stack.size() - 1);
    }

    std::uint32_t current_enclosing_list_count() const noexcept {
        return static_cast<std::uint32_t>(list_stack.size());
    }

    void mark_enclosing_list_item_used() noexcept {
        if (!container_stack.empty() && container_stack.back().kind == ContainerKind::ListItem) {
            container_stack.back().used_primary = true;
        }
    }

    InlineStyle current_inline_style() const noexcept {
        InlineStyle style = InlineStyle::None;
        if (strong_depth > 0) {
            style |= InlineStyle::Bold;
        }
        if (em_depth > 0) {
            style |= InlineStyle::Italic;
        }
        if (del_depth > 0) {
            style |= InlineStyle::Strikethrough;
        }
        if (code_depth > 0) {
            style |= InlineStyle::Code;
        }
        if (!href_stack.empty()) {
            style |= InlineStyle::Link;
        }
        return style;
    }

    std::string_view current_href() const noexcept {
        return href_stack.empty() ? std::string_view{} : std::string_view{href_stack.back()};
    }

    std::size_t push_block(RenderBlock block) {
        const std::size_t idx = doc.blocks.size();
        doc.blocks.push_back(std::move(block));
        return idx;
    }

    void append_text(std::string_view chunk) {
        if (chunk.empty()) {
            return;
        }
        if (active_block_idx == kNoBlock || active_block_idx >= doc.blocks.size()) {
            RenderBlock para{};
            para.kind = BlockKind::Paragraph;
            para.quote_depth = quote_depth;
            para.list_depth = current_list_depth();
            para.enclosing_list_count = current_enclosing_list_count();
            active_block_idx = push_block(std::move(para));
        }

        RenderBlock& blk = doc.blocks[active_block_idx];
        if (blk.kind == BlockKind::CodeBlock) {
            blk.code_text.append(chunk);
            return;
        }

        if (!container_stack.empty() && container_stack.back().kind == ContainerKind::ListItem &&
            container_stack.back().block_index == active_block_idx) {
            container_stack.back().used_primary = true;
        }

        const InlineStyle style = current_inline_style();
        const std::string_view href = current_href();
        if (!blk.inlines.empty() && blk.inlines.back().style == style &&
            blk.inlines.back().href == href) {
            blk.inlines.back().text.append(chunk);
        } else {
            blk.inlines.push_back(InlineSpan{std::string(chunk), style, std::string(href)});
        }
    }

    void append_sanitized_chunk(std::string_view chunk) {
        // Work around vendored md4c v0.5.2 md_text_with_null_replacement bug (off++ instead of
        // str++; size--), which emits a duplicate leading '\0' right after MD_TEXT_NULLCHAR.
        if (last_was_nullchar) {
            last_was_nullchar = false;
            if (!chunk.empty() && chunk.front() == '\0') {
                chunk.remove_prefix(1);
            }
        }
        if (chunk.empty()) {
            return;
        }
        // Also replace any raw '\0' bytes delivered directly (e.g., inside inline code spans).
        std::size_t pos = 0;
        while (pos < chunk.size()) {
            const std::size_t nul = chunk.find('\0', pos);
            if (nul == std::string_view::npos) {
                append_text(chunk.substr(pos));
                break;
            }
            if (nul > pos) {
                append_text(chunk.substr(pos, nul - pos));
            }
            append_text(kUtf8Replacement);
            pos = nul + 1;
        }
    }

    int on_enter_block(MD_BLOCKTYPE type, void* detail) {
        last_was_nullchar = false;
        switch (type) {
            case MD_BLOCK_DOC:
                return 0;

            case MD_BLOCK_QUOTE:
                mark_enclosing_list_item_used();
                active_block_idx = kNoBlock;
                ++quote_depth;
                container_stack.push_back(ContainerFrame{ContainerKind::Quote, kNoBlock, false});
                return 0;

            case MD_BLOCK_UL:
                mark_enclosing_list_item_used();
                active_block_idx = kNoBlock;
                list_stack.push_back(ListFrame{false, 0u});
                container_stack.push_back(ContainerFrame{ContainerKind::List, kNoBlock, false});
                return 0;

            case MD_BLOCK_OL: {
                mark_enclosing_list_item_used();
                active_block_idx = kNoBlock;
                std::uint32_t start_num = 1u;
                if (detail != nullptr) {
                    const auto* ol = static_cast<const MD_BLOCK_OL_DETAIL*>(detail);
                    start_num = static_cast<std::uint32_t>(ol->start);
                }
                list_stack.push_back(ListFrame{true, start_num});
                container_stack.push_back(ContainerFrame{ContainerKind::List, kNoBlock, false});
                return 0;
            }

            case MD_BLOCK_LI: {
                RenderBlock item{};
                item.kind = BlockKind::ListItem;
                item.quote_depth = quote_depth;
                item.list_depth = current_list_depth();
                item.enclosing_list_count = current_enclosing_list_count();
                if (!list_stack.empty() && list_stack.back().ordered) {
                    item.list_ordered = true;
                    item.list_number = list_stack.back().next_number;
                    if (list_stack.back().next_number < std::numeric_limits<std::uint32_t>::max()) {
                        ++list_stack.back().next_number;
                    }
                }
                if (detail != nullptr) {
                    const auto* li = static_cast<const MD_BLOCK_LI_DETAIL*>(detail);
                    if (li->is_task != 0) {
                        const std::size_t off = static_cast<std::size_t>(li->task_mark_offset);
                        if (off > 0 && off + 1 < source.size() && source[off - 1] == '[' &&
                            source[off + 1] == ']') {
                            item.is_task = true;
                            item.task_checked = (li->task_mark == 'x' || li->task_mark == 'X');
                            item.task_mark_offset = off;
                        }
                    }
                }

                const std::size_t idx = push_block(std::move(item));
                if (doc.blocks[idx].is_task) {
                    doc.checkboxes.push_back(CheckboxSpan{idx, doc.blocks[idx].task_mark_offset,
                                                          doc.blocks[idx].task_checked});
                }
                container_stack.push_back(ContainerFrame{ContainerKind::ListItem, idx, false});
                active_block_idx = idx;
                return 0;
            }

            case MD_BLOCK_HR: {
                mark_enclosing_list_item_used();
                active_block_idx = kNoBlock;
                RenderBlock hr{};
                hr.kind = BlockKind::HorizontalRule;
                hr.quote_depth = quote_depth;
                hr.list_depth = current_list_depth();
                hr.enclosing_list_count = current_enclosing_list_count();
                (void)push_block(std::move(hr));
                return 0;
            }

            case MD_BLOCK_H: {
                mark_enclosing_list_item_used();
                active_block_idx = kNoBlock;
                std::uint8_t level = 1;
                if (detail != nullptr) {
                    const auto* h = static_cast<const MD_BLOCK_H_DETAIL*>(detail);
                    const unsigned clamped = std::clamp(h->level, 1u, 6u);
                    level = static_cast<std::uint8_t>(clamped);
                }
                RenderBlock heading{};
                heading.kind = BlockKind::Heading;
                heading.heading_level = level;
                heading.quote_depth = quote_depth;
                heading.list_depth = current_list_depth();
                heading.enclosing_list_count = current_enclosing_list_count();
                active_block_idx = push_block(std::move(heading));
                return 0;
            }

            case MD_BLOCK_CODE: {
                mark_enclosing_list_item_used();
                active_block_idx = kNoBlock;
                RenderBlock code{};
                code.kind = BlockKind::CodeBlock;
                code.quote_depth = quote_depth;
                code.list_depth = current_list_depth();
                code.enclosing_list_count = current_enclosing_list_count();
                if (detail != nullptr) {
                    const auto* cd = static_cast<const MD_BLOCK_CODE_DETAIL*>(detail);
                    code.code_language = extract_attribute(cd->lang);
                }
                active_block_idx = push_block(std::move(code));
                return 0;
            }

            case MD_BLOCK_P: {
                if (!container_stack.empty() &&
                    container_stack.back().kind == ContainerKind::ListItem &&
                    !container_stack.back().used_primary &&
                    container_stack.back().block_index < doc.blocks.size()) {
                    container_stack.back().used_primary = true;
                    active_block_idx = container_stack.back().block_index;
                    return 0;
                }
                RenderBlock para{};
                para.kind = BlockKind::Paragraph;
                para.quote_depth = quote_depth;
                para.list_depth = current_list_depth();
                para.enclosing_list_count = current_enclosing_list_count();
                active_block_idx = push_block(std::move(para));
                return 0;
            }

            case MD_BLOCK_HTML: {
                mark_enclosing_list_item_used();
                active_block_idx = kNoBlock;
                RenderBlock html{};
                html.kind = BlockKind::Paragraph;
                html.quote_depth = quote_depth;
                html.list_depth = current_list_depth();
                html.enclosing_list_count = current_enclosing_list_count();
                active_block_idx = push_block(std::move(html));
                return 0;
            }

            default:
                return 0;
        }
    }

    int on_leave_block(MD_BLOCKTYPE type) {
        last_was_nullchar = false;
        switch (type) {
            case MD_BLOCK_DOC:
                return 0;

            case MD_BLOCK_QUOTE:
                if (!container_stack.empty()) {
                    container_stack.pop_back();
                }
                if (quote_depth > 0) {
                    --quote_depth;
                }
                active_block_idx = kNoBlock;
                return 0;

            case MD_BLOCK_UL:
            case MD_BLOCK_OL:
                if (!list_stack.empty()) {
                    list_stack.pop_back();
                }
                if (!container_stack.empty()) {
                    container_stack.pop_back();
                }
                active_block_idx = kNoBlock;
                return 0;

            case MD_BLOCK_LI:
                if (!container_stack.empty()) {
                    container_stack.pop_back();
                }
                active_block_idx = kNoBlock;
                return 0;

            case MD_BLOCK_H:
                if (active_block_idx < doc.blocks.size() &&
                    doc.blocks[active_block_idx].kind == BlockKind::Heading) {
                    const RenderBlock& blk = doc.blocks[active_block_idx];
                    std::string plain;
                    for (const auto& span : blk.inlines) {
                        for (char c : span.text) {
                            plain.push_back(c == '\n' ? ' ' : c);
                        }
                    }
                    doc.headings.push_back(
                        ChapterHeading{blk.heading_level, std::move(plain), active_block_idx});
                }
                active_block_idx = kNoBlock;
                return 0;

            case MD_BLOCK_CODE:
            case MD_BLOCK_P:
            case MD_BLOCK_HTML:
                active_block_idx = kNoBlock;
                return 0;

            default:
                return 0;
        }
    }

    int on_enter_span(MD_SPANTYPE type, void* detail) {
        last_was_nullchar = false;
        switch (type) {
            case MD_SPAN_STRONG:
                ++strong_depth;
                return 0;
            case MD_SPAN_EM:
                ++em_depth;
                return 0;
            case MD_SPAN_DEL:
                ++del_depth;
                return 0;
            case MD_SPAN_CODE:
                ++code_depth;
                return 0;
            case MD_SPAN_A: {
                std::string href;
                if (detail != nullptr) {
                    const auto* link = static_cast<const MD_SPAN_A_DETAIL*>(detail);
                    href = extract_attribute(link->href);
                }
                href_stack.push_back(std::move(href));
                return 0;
            }
            case MD_SPAN_IMG:
                // Deferred post-v1: degrade safely by letting md4c emit alt text as normal spans.
                return 0;
            default:
                return 0;
        }
    }

    int on_leave_span(MD_SPANTYPE type) {
        last_was_nullchar = false;
        switch (type) {
            case MD_SPAN_STRONG:
                if (strong_depth > 0) {
                    --strong_depth;
                }
                return 0;
            case MD_SPAN_EM:
                if (em_depth > 0) {
                    --em_depth;
                }
                return 0;
            case MD_SPAN_DEL:
                if (del_depth > 0) {
                    --del_depth;
                }
                return 0;
            case MD_SPAN_CODE:
                if (code_depth > 0) {
                    --code_depth;
                }
                return 0;
            case MD_SPAN_A:
                if (!href_stack.empty()) {
                    href_stack.pop_back();
                }
                return 0;
            case MD_SPAN_IMG:
                return 0;
            default:
                return 0;
        }
    }

    int on_text(MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size) {
        switch (type) {
            case MD_TEXT_BR:
                last_was_nullchar = false;
                append_text("\n");
                return 0;
            case MD_TEXT_SOFTBR:
                last_was_nullchar = false;
                append_text(" ");
                return 0;
            case MD_TEXT_NULLCHAR:
                append_text(kUtf8Replacement);
                last_was_nullchar = true;
                return 0;
            case MD_TEXT_ENTITY:
                last_was_nullchar = false;
                if (text != nullptr && size > 0) {
                    std::string decoded;
                    decoded.reserve(static_cast<std::size_t>(size));
                    append_decoded_entity(
                        decoded, std::string_view(text, static_cast<std::size_t>(size)));
                    append_text(decoded);
                }
                return 0;
            case MD_TEXT_NORMAL:
            case MD_TEXT_CODE:
            case MD_TEXT_HTML:
            case MD_TEXT_LATEXMATH:
                if (text != nullptr && size > 0) {
                    append_sanitized_chunk(
                        std::string_view(text, static_cast<std::size_t>(size)));
                } else {
                    last_was_nullchar = false;
                }
                return 0;
            default:
                last_was_nullchar = false;
                return 0;
        }
    }
};

}  // namespace

extern "C" {

static int md4c_enter_block_cb(MD_BLOCKTYPE type, void* detail, void* userdata) {
    auto* state = static_cast<ParserState*>(userdata);
    try {
        return state->on_enter_block(type, detail);
    } catch (...) {
        state->failed = true;
        return -1;
    }
}

static int md4c_leave_block_cb(MD_BLOCKTYPE type, void* /*detail*/, void* userdata) {
    auto* state = static_cast<ParserState*>(userdata);
    try {
        return state->on_leave_block(type);
    } catch (...) {
        state->failed = true;
        return -1;
    }
}

static int md4c_enter_span_cb(MD_SPANTYPE type, void* detail, void* userdata) {
    auto* state = static_cast<ParserState*>(userdata);
    try {
        return state->on_enter_span(type, detail);
    } catch (...) {
        state->failed = true;
        return -1;
    }
}

static int md4c_leave_span_cb(MD_SPANTYPE type, void* /*detail*/, void* userdata) {
    auto* state = static_cast<ParserState*>(userdata);
    try {
        return state->on_leave_span(type);
    } catch (...) {
        state->failed = true;
        return -1;
    }
}

static int md4c_text_cb(MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size, void* userdata) {
    auto* state = static_cast<ParserState*>(userdata);
    try {
        return state->on_text(type, text, size);
    } catch (...) {
        state->failed = true;
        return -1;
    }
}

}  // extern "C"

ParsedDocument parse_markdown(std::string_view bom_free_body, NoteFormat format) {
    ParsedDocument empty{};
    if (format == NoteFormat::Markdown && bom_free_body.size() > kMaxMarkdownBytes) {
        return empty;
    }
    if (!is_valid_utf8(bom_free_body)) {
        return empty;
    }
    if (format == NoteFormat::PlainText) {
        empty.ok = true;
        return empty;
    }
    if (is_blank_utf8(bom_free_body)) {
        empty.ok = true;
        return empty;
    }

    ParserState state{};
    state.source = bom_free_body;

    MD_PARSER parser{};
    parser.abi_version = 0;
    parser.flags = MD_DIALECT_COMMONMARK | MD_FLAG_TASKLISTS | MD_FLAG_STRIKETHROUGH;
    parser.enter_block = &md4c_enter_block_cb;
    parser.leave_block = &md4c_leave_block_cb;
    parser.enter_span = &md4c_enter_span_cb;
    parser.leave_span = &md4c_leave_span_cb;
    parser.text = &md4c_text_cb;
    parser.debug_log = nullptr;
    parser.syntax = nullptr;

    const int rc = md_parse(bom_free_body.data(), static_cast<MD_SIZE>(bom_free_body.size()),
                            &parser, &state);
    if (rc != 0 || state.failed) {
        return empty;
    }

    state.doc.ok = true;
    return std::move(state.doc);
}

}  // namespace pin_notes::core
