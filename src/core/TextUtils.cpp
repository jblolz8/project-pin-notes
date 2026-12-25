#include "core/TextUtils.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pin_notes::core {

namespace {

constexpr unsigned char kBom0 = 0xEF;
constexpr unsigned char kBom1 = 0xBB;
constexpr unsigned char kBom2 = 0xBF;

bool is_ascii_alpha(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool starts_with_ascii_icase(std::string_view text, std::string_view prefix) noexcept {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (ascii_tolower(text[i]) != ascii_tolower(prefix[i])) {
            return false;
        }
    }
    return true;
}

bool contains_ascii_control_char(std::string_view text) noexcept {
    for (char c : text) {
        const auto b = static_cast<unsigned char>(c);
        if (b < 0x20 || b == 0x7F) {
            return true;
        }
    }
    return false;
}

std::string_view trim_ascii_spaces(std::string_view text) noexcept {
    while (!text.empty() && text.front() == ' ') {
        text.remove_prefix(1);
    }
    while (!text.empty() && text.back() == ' ') {
        text.remove_suffix(1);
    }
    return text;
}

bool is_blank_or_bom_utf8(std::string_view text) noexcept {
    std::size_t i = 0;
    while (i < text.size()) {
        const std::size_t ws = whitespace_prefix_len_utf8(text, i);
        if (ws > 0) {
            i += ws;
            continue;
        }
        if (split_utf8_bom(text.substr(i)).has_bom) {
            i += 3;
            continue;
        }
        return false;
    }
    return true;
}

}  // namespace

bool is_valid_utf8(std::string_view bytes) noexcept {
    const std::size_t n = bytes.size();
    std::size_t i = 0;
    while (i < n) {
        const auto b0 = static_cast<unsigned char>(bytes[i]);
        if (b0 <= 0x7F) {
            ++i;
            continue;
        }
        if (b0 >= 0xC2 && b0 <= 0xDF) {
            if (i + 1 >= n) {
                return false;
            }
            const auto b1 = static_cast<unsigned char>(bytes[i + 1]);
            if ((b1 & 0xC0) != 0x80) {
                return false;
            }
            i += 2;
            continue;
        }
        if (b0 >= 0xE0 && b0 <= 0xEF) {
            if (i + 2 >= n) {
                return false;
            }
            const auto b1 = static_cast<unsigned char>(bytes[i + 1]);
            const auto b2 = static_cast<unsigned char>(bytes[i + 2]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) {
                return false;
            }
            if (b0 == 0xE0 && b1 < 0xA0) {
                return false;  // Overlong 3-byte sequence
            }
            if (b0 == 0xED && b1 >= 0xA0) {
                return false;  // UTF-16 surrogate U+D800..U+DFFF
            }
            i += 3;
            continue;
        }
        if (b0 >= 0xF0 && b0 <= 0xF4) {
            if (i + 3 >= n) {
                return false;
            }
            const auto b1 = static_cast<unsigned char>(bytes[i + 1]);
            const auto b2 = static_cast<unsigned char>(bytes[i + 2]);
            const auto b3 = static_cast<unsigned char>(bytes[i + 3]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) {
                return false;
            }
            if (b0 == 0xF0 && b1 < 0x90) {
                return false;  // Overlong 4-byte sequence
            }
            if (b0 == 0xF4 && b1 > 0x8F) {
                return false;  // Beyond U+10FFFF
            }
            i += 4;
            continue;
        }
        return false;
    }
    return true;
}

BomSplitResult split_utf8_bom(std::string_view bytes) noexcept {
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == kBom0 &&
        static_cast<unsigned char>(bytes[1]) == kBom1 &&
        static_cast<unsigned char>(bytes[2]) == kBom2) {
        return BomSplitResult{true, bytes.substr(3)};
    }
    return BomSplitResult{false, bytes};
}

std::string join_utf8_bom(std::string_view bom_free_body, bool has_bom) {
    if (!has_bom) {
        return std::string(bom_free_body);
    }
    std::string out;
    out.reserve(3 + bom_free_body.size());
    out.push_back(static_cast<char>(kBom0));
    out.push_back(static_cast<char>(kBom1));
    out.push_back(static_cast<char>(kBom2));
    out.append(bom_free_body);
    return out;
}

LineEnding detect_line_ending(std::string_view bom_free_body) noexcept {
    bool saw_crlf = false;
    bool saw_lf = false;
    bool saw_bare_cr = false;

    const std::size_t n = bom_free_body.size();
    for (std::size_t i = 0; i < n; ++i) {
        const char c = bom_free_body[i];
        if (c == '\r') {
            if (i + 1 < n && bom_free_body[i + 1] == '\n') {
                saw_crlf = true;
                ++i;
            } else {
                saw_bare_cr = true;
            }
        } else if (c == '\n') {
            saw_lf = true;
        }
    }

    if (!saw_crlf && !saw_lf && !saw_bare_cr) {
        return LineEnding::Crlf;  // ADR-0004: empty/single-line defaults to Windows CRLF
    }
    if (saw_bare_cr || (saw_crlf && saw_lf)) {
        return LineEnding::Mixed;
    }
    return saw_crlf ? LineEnding::Crlf : LineEnding::Lf;
}

std::string normalize_to_cr(std::string_view bom_free_body) {
    std::string out;
    out.reserve(bom_free_body.size());
    const std::size_t n = bom_free_body.size();
    for (std::size_t i = 0; i < n; ++i) {
        const char c = bom_free_body[i];
        if (c == '\r') {
            out.push_back('\r');
            if (i + 1 < n && bom_free_body[i + 1] == '\n') {
                ++i;
            }
        } else if (c == '\n') {
            out.push_back('\r');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string restore_from_cr(std::string_view cr_text, LineEnding target) {
    const std::string_view eol = (target == LineEnding::Lf) ? "\n" : "\r\n";
    std::string out;
    out.reserve(cr_text.size() + 16);
    const std::size_t n = cr_text.size();
    for (std::size_t i = 0; i < n; ++i) {
        const char c = cr_text[i];
        if (c == '\r') {
            out.append(eol);
            if (i + 1 < n && cr_text[i + 1] == '\n') {
                ++i;
            }
        } else if (c == '\n') {
            out.append(eol);
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::size_t whitespace_prefix_len_utf8(std::string_view text, std::size_t pos) noexcept {
    if (pos >= text.size()) {
        return 0;
    }
    const auto b0 = static_cast<unsigned char>(text[pos]);
    if (b0 == ' ' || b0 == '\t' || b0 == '\r' || b0 == '\n' || b0 == '\f' || b0 == '\v') {
        return 1;
    }
    // UTF-8 NBSP (U+00A0 = C2 A0)
    if (b0 == 0xC2 && pos + 1 < text.size() && static_cast<unsigned char>(text[pos + 1]) == 0xA0) {
        return 2;
    }
    // UTF-8 Ideographic Space (U+3000 = E3 80 80)
    if (b0 == 0xE3 && pos + 2 < text.size() && static_cast<unsigned char>(text[pos + 1]) == 0x80 &&
        static_cast<unsigned char>(text[pos + 2]) == 0x80) {
        return 3;
    }
    return 0;
}

bool is_blank_utf8(std::string_view bom_free_body) noexcept {
    std::size_t i = 0;
    while (i < bom_free_body.size()) {
        const std::size_t ws = whitespace_prefix_len_utf8(bom_free_body, i);
        if (ws == 0) {
            return false;
        }
        i += ws;
    }
    return true;
}

std::optional<std::string_view> normalize_display_alias(std::string_view raw_alias) noexcept {
    if (!is_valid_utf8(raw_alias) || contains_ascii_control_char(raw_alias)) {
        return std::nullopt;
    }
    std::string_view trimmed = raw_alias;
    while (true) {
        const std::size_t before_size = trimmed.size();
        trimmed = trim_ascii_spaces(trimmed);
        const BomSplitResult split = split_utf8_bom(trimmed);
        if (split.has_bom) {
            trimmed = split.body;
        }
        if (trimmed.size() == before_size) {
            break;
        }
    }
    if (is_blank_or_bom_utf8(trimmed)) {
        return std::string_view{};
    }
    return trimmed;
}

NoteFormat detect_note_format(NoteKind kind, std::string_view title_or_path) noexcept {
    if (kind == NoteKind::Temporary) {
        return NoteFormat::Markdown;
    }
    if (title_or_path.size() >= 4) {
        const std::size_t pos = title_or_path.size() - 4;
        if (title_or_path[pos] == '.' && ascii_tolower(title_or_path[pos + 1]) == 't' &&
            ascii_tolower(title_or_path[pos + 2]) == 'x' &&
            ascii_tolower(title_or_path[pos + 3]) == 't') {
            return NoteFormat::PlainText;
        }
    }
    return NoteFormat::Markdown;
}

std::string canonicalize_windows_path_key_utf8(std::string_view path) {
    if (path.empty()) {
        return {};
    }

    std::string norm;
    norm.reserve(path.size());
    for (char c : path) {
        norm.push_back(c == '/' ? '\\' : ascii_tolower(c));
    }

    // Strip Win32 extended-length prefixes so lexical keys match standard drive/UNC paths:
    // "\\?\unc\server\share\..." -> "\\server\share\..."
    // "\\?\c:\..."               -> "c:\..."
    if (norm.size() >= 8 && norm.compare(0, 8, "\\\\?\\unc\\") == 0) {
        norm.erase(2, 6);
    } else if (norm.size() >= 6 && norm.compare(0, 4, "\\\\?\\") == 0 &&
               is_ascii_alpha(norm[4]) && norm[5] == ':') {
        norm.erase(0, 4);
    }

    std::string prefix;
    std::size_t idx = 0;
    bool has_root = false;

    // UNC path: \\server\share\...
    if (norm.size() >= 2 && norm[0] == '\\' && norm[1] == '\\') {
        idx = 2;
        while (idx < norm.size() && norm[idx] == '\\') {
            ++idx;
        }
        const std::size_t server_start = idx;
        while (idx < norm.size() && norm[idx] != '\\') {
            ++idx;
        }
        const std::string_view server(norm.data() + server_start, idx - server_start);
        if (server.empty()) {
            return {};
        }
        while (idx < norm.size() && norm[idx] == '\\') {
            ++idx;
        }
        const std::size_t share_start = idx;
        while (idx < norm.size() && norm[idx] != '\\') {
            ++idx;
        }
        const std::string_view share(norm.data() + share_start, idx - share_start);
        prefix = "\\\\";
        prefix.append(server);
        if (!share.empty()) {
            prefix.push_back('\\');
            prefix.append(share);
            prefix.push_back('\\');
            has_root = true;
        }
    } else if (norm.size() >= 2 && is_ascii_alpha(norm[0]) && norm[1] == ':') {
        prefix.push_back(norm[0]);
        prefix.push_back(':');
        idx = 2;
        if (idx < norm.size() && norm[idx] == '\\') {
            prefix.push_back('\\');
            has_root = true;
            ++idx;
        }
    } else if (norm[0] == '\\') {
        prefix.push_back('\\');
        has_root = true;
        idx = 1;
    }

    std::vector<std::string_view> segments;
    while (idx < norm.size()) {
        while (idx < norm.size() && norm[idx] == '\\') {
            ++idx;
        }
        if (idx >= norm.size()) {
            break;
        }
        const std::size_t start = idx;
        while (idx < norm.size() && norm[idx] != '\\') {
            ++idx;
        }
        const std::string_view seg(norm.data() + start, idx - start);
        if (seg == ".") {
            continue;
        }
        if (seg == "..") {
            if (!segments.empty() && segments.back() != "..") {
                segments.pop_back();
            } else if (!has_root) {
                segments.push_back(seg);
            }
            continue;
        }
        segments.push_back(seg);
    }

    std::string result = prefix;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (i > 0) {
            result.push_back('\\');
        }
        result.append(segments[i]);
    }
    return result;
}

std::string extract_filename_utf8(std::string_view path) {
    while (!path.empty() && (path.back() == '\\' || path.back() == '/')) {
        path.remove_suffix(1);
    }
    const std::size_t sep = path.find_last_of("\\/");
    if (sep == std::string_view::npos) {
        return std::string(path);
    }
    return std::string(path.substr(sep + 1));
}

std::uint64_t fnv1a_64(std::string_view data) noexcept {
    constexpr std::uint64_t kOffsetBasis = 14695981039346656037ULL;
    constexpr std::uint64_t kPrime = 1099511628211ULL;
    std::uint64_t hash = kOffsetBasis;
    for (char c : data) {
        hash ^= static_cast<unsigned char>(c);
        hash *= kPrime;
    }
    return hash;
}

bool patch_task_checkbox(std::string& bom_free_body, std::size_t mark_offset) noexcept {
    if (bom_free_body.size() < 3 || mark_offset == 0 || mark_offset >= bom_free_body.size() - 1) {
        return false;
    }
    if (bom_free_body[mark_offset - 1] != '[' || bom_free_body[mark_offset + 1] != ']') {
        return false;
    }
    char& mark = bom_free_body[mark_offset];
    if (mark == ' ') {
        mark = 'x';
        return true;
    }
    if (mark == 'x' || mark == 'X') {
        mark = ' ';
        return true;
    }
    return false;
}

bool is_safe_hyperlink_url(std::string_view href) noexcept {
    constexpr std::size_t kMaxHyperlinkLength = 32767u;
    if (href.empty() || href.size() > kMaxHyperlinkLength) {
        return false;
    }
    if (href.front() == ' ' || href.back() == ' ') {
        return false;
    }
    if (contains_ascii_control_char(href)) {
        return false;
    }
    if (!is_valid_utf8(href)) {
        return false;
    }

    std::size_t http_prefix_len = 0;
    if (starts_with_ascii_icase(href, "https://")) {
        http_prefix_len = 8u;
    } else if (starts_with_ascii_icase(href, "http://")) {
        http_prefix_len = 7u;
    }
    if (http_prefix_len != 0u) {
        const std::string_view rest = href.substr(http_prefix_len);
        if (rest.empty() || rest.front() == ' ' || rest.front() == '/' || rest.front() == '\\') {
            return false;
        }
        return rest.find(' ') == std::string_view::npos;
    }

    if (starts_with_ascii_icase(href, "mailto:")) {
        const std::string_view rest = href.substr(7u);
        return !rest.empty() && rest.front() != ' ';
    }

    return false;
}

}  // namespace pin_notes::core
