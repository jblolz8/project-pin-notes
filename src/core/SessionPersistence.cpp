#include "core/SessionPersistence.hpp"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace pin_notes::core {

namespace {

template <typename IntT>
std::optional<IntT> parse_int_strict(std::string_view sv) noexcept {
    if (sv.empty()) {
        return std::nullopt;
    }
    IntT value{};
    const char* const begin = sv.data();
    const char* const end = sv.data() + sv.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end) {
        return std::nullopt;
    }
    return value;
}

std::optional<bool> parse_bool_strict(std::string_view sv) noexcept {
    if (sv == "true") {
        return true;
    }
    if (sv == "false") {
        return false;
    }
    return std::nullopt;
}

std::string_view lock_mode_to_string(NoteLockMode mode) noexcept {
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

std::optional<NoteLockMode> parse_lock_mode(std::string_view sv) noexcept {
    if (sv == "unlocked") {
        return NoteLockMode::Unlocked;
    }
    if (sv == "view_only") {
        return NoteLockMode::ViewOnly;
    }
    if (sv == "read_only") {
        return NoteLockMode::ReadOnly;
    }
    return std::nullopt;
}

std::string_view layer_mode_to_string(LayerMode mode) noexcept {
    switch (mode) {
        case LayerMode::Normal:
            return "normal";
        case LayerMode::AlwaysOnTop:
            return "always_on_top";
        case LayerMode::DesktopPinned:
            return "desktop_pinned";
    }
    return "normal";
}

std::optional<LayerMode> parse_layer_mode(std::string_view sv) noexcept {
    if (sv == "normal") {
        return LayerMode::Normal;
    }
    if (sv == "always_on_top") {
        return LayerMode::AlwaysOnTop;
    }
    if (sv == "desktop_pinned") {
        return LayerMode::DesktopPinned;
    }
    return std::nullopt;
}

std::string format_bounds(const WindowBounds& bounds) {
    return std::to_string(bounds.x) + "," + std::to_string(bounds.y) + "," +
           std::to_string(bounds.width) + "," + std::to_string(bounds.height);
}

std::optional<WindowBounds> parse_bounds(std::string_view sv) noexcept {
    const std::size_t c1 = sv.find(',');
    if (c1 == std::string_view::npos) {
        return std::nullopt;
    }
    const std::size_t c2 = sv.find(',', c1 + 1);
    if (c2 == std::string_view::npos) {
        return std::nullopt;
    }
    const std::size_t c3 = sv.find(',', c2 + 1);
    if (c3 == std::string_view::npos) {
        return std::nullopt;
    }
    if (sv.find(',', c3 + 1) != std::string_view::npos) {
        return std::nullopt;
    }

    const auto x = parse_int_strict<int>(sv.substr(0, c1));
    const auto y = parse_int_strict<int>(sv.substr(c1 + 1, c2 - c1 - 1));
    const auto w = parse_int_strict<int>(sv.substr(c2 + 1, c3 - c2 - 1));
    const auto h = parse_int_strict<int>(sv.substr(c3 + 1));
    if (!x.has_value() || !y.has_value() || !w.has_value() || !h.has_value()) {
        return std::nullopt;
    }
    if (*w <= 0 || *h <= 0) {
        return std::nullopt;
    }
    return WindowBounds{*x, *y, *w, *h};
}

std::string escape_manifest_value(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char c : value) {
        switch (c) {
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
                out.push_back(c);
                break;
        }
    }
    return out;
}

std::optional<std::string> unescape_manifest_value(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (i + 1 >= raw.size()) {
            return std::nullopt;  // Dangling trailing backslash
        }
        const char next = raw[++i];
        switch (next) {
            case '\\':
                out.push_back('\\');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case '=':
                out.push_back('=');
                break;
            default:
                return std::nullopt;  // Unknown escape sequence
        }
    }
    return out;
}

void append_id_order_line(std::string& out, std::string_view key, const std::vector<NoteId>& ids) {
    out.append(key);
    out.push_back('=');
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        out.append(std::to_string(ids[i]));
    }
    out.push_back('\n');
}

NoteId clamp_next_note_id(NoteId candidate, NoteId max_id) noexcept {
    constexpr NoteId kMaxNoteId = std::numeric_limits<NoteId>::max();
    NoteId min_next = 1;
    if (max_id == kMaxNoteId) {
        min_next = kMaxNoteId;
    } else if (max_id > 0) {
        min_next = max_id + 1;
    }
    return candidate < min_next ? min_next : candidate;
}

struct LineView {
    std::string_view text;
    std::size_t line_no = 0;
};

template <typename Callback>
void for_each_line(std::string_view content, Callback&& on_line) {
    std::size_t pos = 0;
    std::size_t line_no = 0;
    while (pos < content.size()) {
        ++line_no;
        const std::size_t nl = content.find('\n', pos);
        std::string_view line;
        if (nl == std::string_view::npos) {
            line = content.substr(pos);
            pos = content.size();
        } else {
            line = content.substr(pos, nl - pos);
            pos = nl + 1;
        }
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        on_line(LineView{line, line_no});
    }
}

std::vector<NoteId> parse_id_list(std::string_view value,
                                  std::string_view key_name,
                                  std::size_t line_no,
                                  std::vector<std::string>& warnings) {
    std::vector<NoteId> out;
    if (value.empty()) {
        return out;
    }

    std::unordered_set<NoteId> seen;
    std::size_t start = 0;
    while (true) {
        const std::size_t comma = value.find(',', start);
        const std::string_view token = (comma == std::string_view::npos)
                                           ? value.substr(start)
                                           : value.substr(start, comma - start);

        const auto parsed = parse_int_strict<NoteId>(token);
        if (!parsed.has_value() || *parsed == kInvalidNoteId) {
            warnings.push_back("Line " + std::to_string(line_no) + ": invalid note id \"" +
                               std::string(token) + "\" in " + std::string(key_name));
        } else if (!seen.insert(*parsed).second) {
            warnings.push_back("Line " + std::to_string(line_no) + ": duplicate note id " +
                               std::to_string(*parsed) + " in " + std::string(key_name));
        } else {
            out.push_back(*parsed);
        }

        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return out;
}

template <typename MapT>
std::vector<NoteId> resolve_ordered_ids(bool has_explicit_order,
                                        const std::vector<NoteId>& explicit_order,
                                        const std::vector<NoteId>& appearance_order,
                                        const MapT& entries,
                                        std::string_view section_name,
                                        std::vector<std::string>& warnings) {
    std::vector<NoteId> resolved;
    resolved.reserve(entries.size());
    std::unordered_set<NoteId> emitted;

    for (NoteId id : explicit_order) {
        if (entries.find(id) == entries.end()) {
            warnings.push_back(std::string(section_name) + ".order references missing id " +
                               std::to_string(id));
            continue;
        }
        if (emitted.insert(id).second) {
            resolved.push_back(id);
        }
    }

    for (NoteId id : appearance_order) {
        if (emitted.insert(id).second) {
            if (has_explicit_order) {
                warnings.push_back(std::string(section_name) + " id " + std::to_string(id) +
                                   " missing from " + std::string(section_name) +
                                   ".order; recovered in file order");
            }
            resolved.push_back(id);
        }
    }
    return resolved;
}

struct TempBuilder {
    bool seen_title = false;
    bool seen_lock_mode = false;
    std::string title;
    NoteLockMode lock_mode = NoteLockMode::Unlocked;
};

struct OpenedBuilder {
    bool seen_path = false;
    bool seen_alias = false;
    bool seen_lock_mode = false;
    std::string path;
    std::string alias;
    NoteLockMode lock_mode = NoteLockMode::Unlocked;
};

struct PopOutBuilder {
    PopOutWindowState state{};
    bool seen_layer = false;
    bool seen_bounds = false;
    bool seen_collapsed = false;
    bool seen_chapters_width = false;
};

std::string_view strip_leading_utf8_boms(std::string_view text) noexcept {
    while (true) {
        const BomSplitResult split = split_utf8_bom(text);
        if (!split.has_bom) {
            return split.body;
        }
        text = split.body;
    }
}

bool write_temp_note_unchecked(const SessionIO& io, const NoteRecord& note) {
    const std::string rel_path = temp_note_rel_path(note.id);
    if (!note.has_utf8_bom) {
        return io.write_atomic(rel_path, note.body);
    }
    const std::string payload = join_utf8_bom(note.body, true);
    return io.write_atomic(rel_path, payload);
}

}  // namespace

std::string temp_note_rel_path(NoteId id) {
    if (id == kInvalidNoteId) {
        return {};
    }
    return "temp/" + std::to_string(id) + ".md";
}

std::string serialize_manifest(const SessionSnapshot& snapshot) {
    std::string out;
    out.reserve(512 + snapshot.temp_notes.size() * 64 + snapshot.opened_notes.size() * 96 +
                snapshot.popouts.size() * 96);

    out.append("format_version=");
    out.append(std::to_string(snapshot.format_version));
    out.push_back('\n');

    out.append("next_note_id=");
    out.append(std::to_string(snapshot.next_note_id));
    out.push_back('\n');

    out.append("active_note_id=");
    out.append(std::to_string(snapshot.active_note_id));
    out.push_back('\n');

    out.append("main.visible=");
    out.append(snapshot.main_window.visible ? "true" : "false");
    out.push_back('\n');

    out.append("main.layer=");
    out.append(layer_mode_to_string(snapshot.main_window.layer));
    out.push_back('\n');

    out.append("main.bounds=");
    out.append(format_bounds(snapshot.main_window.bounds));
    out.push_back('\n');

    out.append("main.chapters_collapsed=");
    out.append(snapshot.main_window.chapters_collapsed ? "true" : "false");
    out.push_back('\n');

    out.append("main.left_panel_collapsed=");
    out.append(snapshot.main_window.left_panel_collapsed ? "true" : "false");
    out.push_back('\n');

    out.append("main.left_panel_width=");
    out.append(std::to_string(
        clamp_left_panel_width_dip(snapshot.main_window.left_panel_width_dip)));
    out.push_back('\n');

    out.append("main.chapters_panel_width=");
    out.append(std::to_string(
        clamp_chapters_panel_width_dip(snapshot.main_window.chapters_panel_width_dip)));
    out.push_back('\n');

    out.append("viewer.font_size_dip=");
    out.append(std::to_string(normalize_viewer_font_size_dip(snapshot.viewer_font_size_dip)));
    out.push_back('\n');

    std::vector<NoteId> temp_ids;
    temp_ids.reserve(snapshot.temp_notes.size());
    for (const auto& note : snapshot.temp_notes) {
        temp_ids.push_back(note.id);
    }
    append_id_order_line(out, "temp.order", temp_ids);
    for (const auto& note : snapshot.temp_notes) {
        const std::string id_str = std::to_string(note.id);
        out.append("temp.");
        out.append(id_str);
        out.append(".title=");
        out.append(escape_manifest_value(note.title));
        out.push_back('\n');
        if (note.lock_mode == NoteLockMode::ViewOnly || note.lock_mode == NoteLockMode::ReadOnly) {
            out.append("temp.");
            out.append(id_str);
            out.append(".lock_mode=");
            out.append(lock_mode_to_string(note.lock_mode));
            out.push_back('\n');
        }
    }

    std::vector<NoteId> opened_ids;
    opened_ids.reserve(snapshot.opened_notes.size());
    for (const auto& entry : snapshot.opened_notes) {
        opened_ids.push_back(entry.id);
    }
    append_id_order_line(out, "opened.order", opened_ids);
    for (const auto& entry : snapshot.opened_notes) {
        const std::string id_str = std::to_string(entry.id);
        out.append("opened.");
        out.append(id_str);
        out.append(".path=");
        out.append(escape_manifest_value(entry.display_path));
        out.push_back('\n');
        if (const auto normalized_alias = normalize_display_alias(entry.display_alias);
            normalized_alias.has_value() && !normalized_alias->empty()) {
            out.append("opened.");
            out.append(id_str);
            out.append(".alias=");
            out.append(escape_manifest_value(*normalized_alias));
            out.push_back('\n');
        }
        if (entry.lock_mode == NoteLockMode::ViewOnly ||
            entry.lock_mode == NoteLockMode::ReadOnly) {
            out.append("opened.");
            out.append(id_str);
            out.append(".lock_mode=");
            out.append(lock_mode_to_string(entry.lock_mode));
            out.push_back('\n');
        }
    }

    std::vector<NoteId> popout_ids;
    popout_ids.reserve(snapshot.popouts.size());
    for (const auto& popout : snapshot.popouts) {
        popout_ids.push_back(popout.note_id);
    }
    append_id_order_line(out, "popout.order", popout_ids);
    for (const auto& popout : snapshot.popouts) {
        const std::string prefix = "popout." + std::to_string(popout.note_id) + ".";
        out.append(prefix);
        out.append("layer=");
        out.append(layer_mode_to_string(popout.layer));
        out.push_back('\n');

        out.append(prefix);
        out.append("bounds=");
        out.append(format_bounds(popout.bounds));
        out.push_back('\n');

        out.append(prefix);
        out.append("chapters_collapsed=");
        out.append(popout.chapters_collapsed ? "true" : "false");
        out.push_back('\n');

        out.append(prefix);
        out.append("chapters_panel_width=");
        out.append(std::to_string(
            clamp_chapters_panel_width_dip(popout.chapters_panel_width_dip)));
        out.push_back('\n');
    }

    return out;
}

ManifestParseResult parse_manifest(std::string_view raw_utf8_bytes) {
    ManifestParseResult result;
    if (!is_valid_utf8(raw_utf8_bytes)) {
        result.status = ManifestStatus::InvalidUtf8;
        result.warnings.push_back("Manifest contains invalid UTF-8 bytes");
        return result;
    }

    const BomSplitResult bom_split = split_utf8_bom(raw_utf8_bytes);
    const std::string_view content = bom_split.body;

    // Pass 1: strictly validate format_version before parsing payload fields.
    std::optional<std::uint32_t> parsed_version;
    bool seen_version = false;
    bool duplicate_version = false;
    bool invalid_version = false;
    for_each_line(content, [&](const LineView& lv) {
        if (lv.text.empty()) {
            return;
        }
        const std::size_t eq = lv.text.find('=');
        if (eq == std::string_view::npos) {
            return;
        }
        if (lv.text.substr(0, eq) != "format_version") {
            return;
        }
        if (seen_version) {
            duplicate_version = true;
            return;
        }
        seen_version = true;
        const auto ver = parse_int_strict<std::uint32_t>(lv.text.substr(eq + 1));
        if (!ver.has_value() || *ver == 0) {
            invalid_version = true;
            return;
        }
        parsed_version = *ver;
    });

    if (duplicate_version) {
        result.status = ManifestStatus::InvalidManifest;
        result.warnings.push_back("Manifest contains duplicate format_version");
        return result;
    }
    if (invalid_version) {
        result.status = ManifestStatus::InvalidManifest;
        result.warnings.push_back("Manifest contains invalid format_version");
        return result;
    }
    if (!parsed_version.has_value()) {
        result.status = ManifestStatus::InvalidManifest;
        result.warnings.push_back("Manifest is missing required format_version");
        return result;
    }
    if (*parsed_version > kSessionFormatVersion) {
        result.status = ManifestStatus::UnsupportedVersion;
        result.warnings.push_back("Unsupported manifest format_version " +
                                  std::to_string(*parsed_version));
        return result;
    }

    result.snapshot.format_version = *parsed_version;

    // Pass 2: resilient key=value parsing with diagnostic warnings.
    bool seen_next_note_id = false;
    bool seen_active_note_id = false;
    bool seen_main_visible = false;
    bool seen_main_layer = false;
    bool seen_main_bounds = false;
    bool seen_main_collapsed = false;
    bool seen_main_left_panel_collapsed = false;
    bool seen_main_left_panel_width = false;
    bool seen_main_chapters_panel_width = false;
    bool seen_viewer_font_size = false;
    bool seen_temp_order = false;
    bool seen_opened_order = false;
    bool seen_popout_order = false;

    std::vector<NoteId> temp_order;
    std::vector<NoteId> opened_order;
    std::vector<NoteId> popout_order;

    std::unordered_map<NoteId, TempBuilder> temp_builders;
    std::vector<NoteId> temp_appearance;

    std::unordered_map<NoteId, OpenedBuilder> opened_builders;
    std::vector<NoteId> opened_appearance;

    std::unordered_map<NoteId, PopOutBuilder> popout_builders;
    std::vector<NoteId> popout_appearance;

    for_each_line(content, [&](const LineView& lv) {
        if (lv.text.empty()) {
            return;
        }
        const std::size_t eq = lv.text.find('=');
        if (eq == std::string_view::npos || eq == 0) {
            result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                      ": malformed line without key=value");
            return;
        }

        const std::string_view key = lv.text.substr(0, eq);
        const std::string_view val = lv.text.substr(eq + 1);

        if (key == "format_version") {
            return;
        }

        if (key == "next_note_id") {
            if (seen_next_note_id) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate next_note_id ignored");
                return;
            }
            seen_next_note_id = true;
            const auto parsed = parse_int_strict<NoteId>(val);
            if (!parsed.has_value() || *parsed == kInvalidNoteId) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid next_note_id \"" + std::string(val) + "\"");
                return;
            }
            result.snapshot.next_note_id = *parsed;
            return;
        }

        if (key == "active_note_id") {
            if (seen_active_note_id) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate active_note_id ignored");
                return;
            }
            seen_active_note_id = true;
            const auto parsed = parse_int_strict<NoteId>(val);
            if (!parsed.has_value()) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid active_note_id \"" + std::string(val) + "\"");
                return;
            }
            result.snapshot.active_note_id = *parsed;
            return;
        }

        if (key == "main.visible") {
            if (seen_main_visible) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate main.visible ignored");
                return;
            }
            seen_main_visible = true;
            const auto parsed = parse_bool_strict(val);
            if (!parsed.has_value()) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid main.visible \"" + std::string(val) + "\"");
                return;
            }
            result.snapshot.main_window.visible = *parsed;
            return;
        }

        if (key == "main.layer") {
            if (seen_main_layer) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate main.layer ignored");
                return;
            }
            seen_main_layer = true;
            const auto parsed = parse_layer_mode(val);
            if (!parsed.has_value()) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid main.layer \"" + std::string(val) + "\"");
                return;
            }
            result.snapshot.main_window.layer = *parsed;
            return;
        }

        if (key == "main.bounds") {
            if (seen_main_bounds) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate main.bounds ignored");
                return;
            }
            seen_main_bounds = true;
            const auto parsed = parse_bounds(val);
            if (!parsed.has_value()) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid main.bounds \"" + std::string(val) + "\"");
                return;
            }
            result.snapshot.main_window.bounds = *parsed;
            return;
        }

        if (key == "main.chapters_collapsed") {
            if (seen_main_collapsed) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate main.chapters_collapsed ignored");
                return;
            }
            seen_main_collapsed = true;
            const auto parsed = parse_bool_strict(val);
            if (!parsed.has_value()) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid main.chapters_collapsed \"" +
                                          std::string(val) + "\"");
                return;
            }
            result.snapshot.main_window.chapters_collapsed = *parsed;
            return;
        }

        if (key == "main.left_panel_collapsed") {
            if (seen_main_left_panel_collapsed) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate main.left_panel_collapsed ignored");
                return;
            }
            seen_main_left_panel_collapsed = true;
            const auto parsed = parse_bool_strict(val);
            if (!parsed.has_value()) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid main.left_panel_collapsed \"" +
                                          std::string(val) + "\"");
                return;
            }
            result.snapshot.main_window.left_panel_collapsed = *parsed;
            return;
        }

        if (key == "main.left_panel_width") {
            if (seen_main_left_panel_width) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate main.left_panel_width ignored");
                return;
            }
            seen_main_left_panel_width = true;
            const auto parsed = parse_int_strict<int>(val);
            if (!parsed.has_value() || *parsed <= 0) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid main.left_panel_width \"" +
                                          std::string(val) + "\"");
                return;
            }
            result.snapshot.main_window.left_panel_width_dip = clamp_left_panel_width_dip(*parsed);
            return;
        }

        if (key == "main.chapters_panel_width") {
            if (seen_main_chapters_panel_width) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate main.chapters_panel_width ignored");
                return;
            }
            seen_main_chapters_panel_width = true;
            const auto parsed = parse_int_strict<int>(val);
            if (!parsed.has_value() || *parsed <= 0) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid main.chapters_panel_width \"" +
                                          std::string(val) + "\"");
                return;
            }
            result.snapshot.main_window.chapters_panel_width_dip =
                clamp_chapters_panel_width_dip(*parsed);
            return;
        }

        if (key == "viewer.font_size_dip") {
            if (seen_viewer_font_size) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate viewer.font_size_dip ignored");
                return;
            }
            seen_viewer_font_size = true;
            const auto parsed = parse_int_strict<int>(val);
            if (!parsed.has_value() || *parsed <= 0) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid viewer.font_size_dip \"" +
                                          std::string(val) + "\"");
                return;
            }
            result.snapshot.viewer_font_size_dip = normalize_viewer_font_size_dip(*parsed);
            return;
        }

        if (key == "temp.order") {
            if (seen_temp_order) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate temp.order ignored");
                return;
            }
            seen_temp_order = true;
            temp_order = parse_id_list(val, key, lv.line_no, result.warnings);
            return;
        }

        if (key == "opened.order") {
            if (seen_opened_order) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate opened.order ignored");
                return;
            }
            seen_opened_order = true;
            opened_order = parse_id_list(val, key, lv.line_no, result.warnings);
            return;
        }

        if (key == "popout.order") {
            if (seen_popout_order) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate popout.order ignored");
                return;
            }
            seen_popout_order = true;
            popout_order = parse_id_list(val, key, lv.line_no, result.warnings);
            return;
        }

        if (key.starts_with("temp.")) {
            const std::string_view rest = key.substr(5);
            const std::size_t dot = rest.find('.');
            if (dot == std::string_view::npos) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": unknown temp key \"" + std::string(key) + "\"");
                return;
            }
            const std::string_view field = rest.substr(dot + 1);
            if (field != "title" && field != "lock_mode") {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": unknown temp key \"" + std::string(key) + "\"");
                return;
            }
            const auto id = parse_int_strict<NoteId>(rest.substr(0, dot));
            if (!id.has_value() || *id == kInvalidNoteId) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid temp note id in \"" + std::string(key) + "\"");
                return;
            }

            if (field == "title") {
                const auto existing = temp_builders.find(*id);
                if (existing != temp_builders.end() && existing->second.seen_title) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": duplicate temp note id " + std::to_string(*id));
                    return;
                }
                const auto unescaped = unescape_manifest_value(val);
                if (!unescaped.has_value()) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": malformed escape sequence in \"" +
                                              std::string(key) + "\"");
                    return;
                }
                auto [it, inserted] = temp_builders.try_emplace(*id);
                if (inserted) {
                    temp_appearance.push_back(*id);
                }
                it->second.seen_title = true;
                it->second.title = std::move(*unescaped);
                return;
            }

            auto [it, inserted] = temp_builders.try_emplace(*id);
            if (inserted) {
                temp_appearance.push_back(*id);
            }
            if (it->second.seen_lock_mode) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate temp lock_mode for note id " +
                                          std::to_string(*id));
                return;
            }
            it->second.seen_lock_mode = true;
            const auto parsed = parse_lock_mode(val);
            if (!parsed.has_value()) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid temp lock_mode \"" + std::string(val) + "\"");
                return;
            }
            it->second.lock_mode = *parsed;
            return;
        }

        if (key.starts_with("opened.")) {
            const std::string_view rest = key.substr(7);
            const std::size_t dot = rest.find('.');
            if (dot == std::string_view::npos) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": unknown opened key \"" + std::string(key) + "\"");
                return;
            }
            const std::string_view field = rest.substr(dot + 1);
            if (field != "path" && field != "alias" && field != "lock_mode") {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": unknown opened key \"" + std::string(key) + "\"");
                return;
            }
            const auto id = parse_int_strict<NoteId>(rest.substr(0, dot));
            if (!id.has_value() || *id == kInvalidNoteId) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid opened note id in \"" + std::string(key) +
                                          "\"");
                return;
            }

            if (field == "path") {
                const auto existing = opened_builders.find(*id);
                if (existing != opened_builders.end() && existing->second.seen_path) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": duplicate opened note id " + std::to_string(*id));
                    return;
                }
                const auto unescaped = unescape_manifest_value(val);
                if (!unescaped.has_value()) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": malformed escape sequence in \"" +
                                              std::string(key) + "\"");
                    return;
                }
                auto [it, inserted] = opened_builders.try_emplace(*id);
                if (inserted) {
                    opened_appearance.push_back(*id);
                }
                it->second.seen_path = true;
                it->second.path = std::move(*unescaped);
                return;
            }

            auto [it, inserted] = opened_builders.try_emplace(*id);
            if (inserted) {
                opened_appearance.push_back(*id);
            }
            if (field == "alias") {
                if (it->second.seen_alias) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": duplicate opened alias for note id " +
                                              std::to_string(*id));
                    return;
                }
                it->second.seen_alias = true;
                const auto unescaped = unescape_manifest_value(val);
                if (!unescaped.has_value()) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": malformed escape sequence in \"" +
                                              std::string(key) + "\"");
                    return;
                }
                const auto normalized = normalize_display_alias(*unescaped);
                if (!normalized.has_value()) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": invalid opened alias for note id " +
                                              std::to_string(*id));
                    return;
                }
                if (!normalized->empty()) {
                    it->second.alias = std::string(*normalized);
                }
                return;
            }

            if (it->second.seen_lock_mode) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": duplicate opened lock_mode for note id " +
                                          std::to_string(*id));
                return;
            }
            it->second.seen_lock_mode = true;
            const auto parsed = parse_lock_mode(val);
            if (!parsed.has_value()) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid opened lock_mode \"" + std::string(val) +
                                          "\"");
                return;
            }
            it->second.lock_mode = *parsed;
            return;
        }

        if (key.starts_with("popout.")) {
            const std::string_view rest = key.substr(7);
            const std::size_t dot = rest.find('.');
            if (dot == std::string_view::npos) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": unknown popout key \"" + std::string(key) + "\"");
                return;
            }
            const auto id = parse_int_strict<NoteId>(rest.substr(0, dot));
            if (!id.has_value() || *id == kInvalidNoteId) {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": invalid popout note id in \"" + std::string(key) +
                                          "\"");
                return;
            }
            const std::string_view field = rest.substr(dot + 1);
            if (field != "layer" && field != "bounds" && field != "chapters_collapsed" &&
                field != "chapters_panel_width") {
                result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                          ": unknown popout field \"" + std::string(key) + "\"");
                return;
            }

            auto [it, inserted] = popout_builders.try_emplace(*id);
            if (inserted) {
                it->second.state.note_id = *id;
                popout_appearance.push_back(*id);
            }
            PopOutBuilder& builder = it->second;

            if (field == "layer") {
                if (builder.seen_layer) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": duplicate popout layer for note id " +
                                              std::to_string(*id));
                    return;
                }
                builder.seen_layer = true;
                const auto parsed = parse_layer_mode(val);
                if (!parsed.has_value()) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": invalid popout layer \"" + std::string(val) +
                                              "\"");
                    return;
                }
                builder.state.layer = *parsed;
            } else if (field == "bounds") {
                if (builder.seen_bounds) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": duplicate popout bounds for note id " +
                                              std::to_string(*id));
                    return;
                }
                builder.seen_bounds = true;
                const auto parsed = parse_bounds(val);
                if (!parsed.has_value()) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": invalid popout bounds \"" + std::string(val) +
                                              "\"");
                    return;
                }
                builder.state.bounds = *parsed;
            } else if (field == "chapters_collapsed") {
                if (builder.seen_collapsed) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": duplicate popout chapters_collapsed for note id " +
                                              std::to_string(*id));
                    return;
                }
                builder.seen_collapsed = true;
                const auto parsed = parse_bool_strict(val);
                if (!parsed.has_value()) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": invalid popout chapters_collapsed \"" +
                                              std::string(val) + "\"");
                    return;
                }
                builder.state.chapters_collapsed = *parsed;
            } else if (field == "chapters_panel_width") {
                if (builder.seen_chapters_width) {
                    result.warnings.push_back(
                        "Line " + std::to_string(lv.line_no) +
                        ": duplicate popout chapters_panel_width for note id " +
                        std::to_string(*id));
                    return;
                }
                builder.seen_chapters_width = true;
                const auto parsed = parse_int_strict<int>(val);
                if (!parsed.has_value() || *parsed <= 0) {
                    result.warnings.push_back("Line " + std::to_string(lv.line_no) +
                                              ": invalid popout chapters_panel_width \"" +
                                              std::string(val) + "\"");
                    return;
                }
                builder.state.chapters_panel_width_dip = clamp_chapters_panel_width_dip(*parsed);
            }
            return;
        }

        result.warnings.push_back("Line " + std::to_string(lv.line_no) + ": unknown key \"" +
                                  std::string(key) + "\"");
    });

    // Drop incomplete temp/opened builders missing their required .title / .path.
    std::vector<NoteId> valid_temp_appearance;
    valid_temp_appearance.reserve(temp_appearance.size());
    for (NoteId id : temp_appearance) {
        const auto it = temp_builders.find(id);
        if (it == temp_builders.end()) {
            continue;
        }
        if (!it->second.seen_title) {
            result.warnings.push_back("Dropping incomplete temp note id " + std::to_string(id) +
                                      " missing required title");
            temp_builders.erase(it);
            continue;
        }
        valid_temp_appearance.push_back(id);
    }

    std::vector<NoteId> valid_opened_appearance;
    valid_opened_appearance.reserve(opened_appearance.size());
    for (NoteId id : opened_appearance) {
        const auto it = opened_builders.find(id);
        if (it == opened_builders.end()) {
            continue;
        }
        if (!it->second.seen_path) {
            result.warnings.push_back("Dropping incomplete opened note id " + std::to_string(id) +
                                      " missing required path");
            opened_builders.erase(it);
            continue;
        }
        valid_opened_appearance.push_back(id);
    }

    // Assemble ordered Temporary Notes, Opened Notes, and Pop-Outs with integrity checks.
    std::unordered_set<NoteId> valid_note_ids;
    NoteId max_note_id = 0;

    const std::vector<NoteId> ordered_temp_ids = resolve_ordered_ids(
        seen_temp_order, temp_order, valid_temp_appearance, temp_builders, "temp",
        result.warnings);
    result.snapshot.temp_notes.reserve(ordered_temp_ids.size());
    for (NoteId id : ordered_temp_ids) {
        TempBuilder& builder = temp_builders[id];
        NoteRecord rec;
        rec.id = id;
        rec.kind = NoteKind::Temporary;
        rec.title = std::move(builder.title);
        rec.lock_mode = builder.lock_mode;
        result.snapshot.temp_notes.push_back(std::move(rec));
        valid_note_ids.insert(id);
        if (id > max_note_id) {
            max_note_id = id;
        }
    }

    const std::vector<NoteId> ordered_opened_ids = resolve_ordered_ids(
        seen_opened_order, opened_order, valid_opened_appearance, opened_builders, "opened",
        result.warnings);
    std::unordered_set<std::string> seen_canonical_paths;
    result.snapshot.opened_notes.reserve(ordered_opened_ids.size());
    for (NoteId id : ordered_opened_ids) {
        if (valid_note_ids.find(id) != valid_note_ids.end()) {
            result.warnings.push_back("Opened note id " + std::to_string(id) +
                                      " collides with temporary note id; skipping");
            continue;
        }
        OpenedBuilder& builder = opened_builders[id];
        std::string& raw_path = builder.path;
        const std::string_view cleaned_path = strip_leading_utf8_boms(raw_path);
        if (is_blank_utf8(cleaned_path)) {
            result.warnings.push_back("Opened note id " + std::to_string(id) +
                                      " has blank path; dropping");
            continue;
        }
        const std::string canonical = canonicalize_windows_path_key_utf8(cleaned_path);
        if (canonical.empty()) {
            result.warnings.push_back("Opened note id " + std::to_string(id) +
                                      " resolves to empty canonical path; dropping");
            continue;
        }
        if (!seen_canonical_paths.insert(canonical).second) {
            result.warnings.push_back("Duplicate opened note path \"" + std::string(cleaned_path) +
                                      "\" (id " + std::to_string(id) +
                                      "); preserving first occurrence");
            continue;
        }
        std::string display_path = (cleaned_path.size() == raw_path.size())
                                       ? std::move(raw_path)
                                       : std::string(cleaned_path);
        result.snapshot.opened_notes.push_back(OpenedNoteEntry{
            id, std::move(display_path), std::move(builder.alias), builder.lock_mode});
        valid_note_ids.insert(id);
        if (id > max_note_id) {
            max_note_id = id;
        }
    }

    const std::vector<NoteId> ordered_popout_ids = resolve_ordered_ids(
        seen_popout_order, popout_order, popout_appearance, popout_builders, "popout",
        result.warnings);
    result.snapshot.popouts.reserve(ordered_popout_ids.size());
    for (NoteId id : ordered_popout_ids) {
        if (valid_note_ids.find(id) == valid_note_ids.end()) {
            result.warnings.push_back("Dropping orphaned pop-out window for unknown note id " +
                                      std::to_string(id));
            continue;
        }
        result.snapshot.popouts.push_back(popout_builders[id].state);
    }

    if (result.snapshot.active_note_id != kInvalidNoteId &&
        valid_note_ids.find(result.snapshot.active_note_id) == valid_note_ids.end()) {
        result.warnings.push_back("Clearing dangling active_note_id " +
                                  std::to_string(result.snapshot.active_note_id));
        result.snapshot.active_note_id = kInvalidNoteId;
    }

    result.snapshot.next_note_id = clamp_next_note_id(result.snapshot.next_note_id, max_note_id);
    result.status = ManifestStatus::Ok;
    return result;
}

SessionSaveResult save_temp_note(const SessionIO& io, const NoteRecord& note) {
    if (!io.write_atomic) {
        return SessionSaveResult{false, SessionSaveError::MissingCallback,
                                 "SessionIO::write_atomic callback is missing"};
    }
    if (note.kind != NoteKind::Temporary) {
        return SessionSaveResult{false, SessionSaveError::InvalidArgument,
                                 "save_temp_note requires NoteKind::Temporary"};
    }
    if (note.id == kInvalidNoteId) {
        return SessionSaveResult{false, SessionSaveError::InvalidArgument,
                                 "Temporary note has invalid NoteId 0"};
    }
    if (!is_valid_utf8(note.body)) {
        return SessionSaveResult{false, SessionSaveError::InvalidUtf8,
                                 "Invalid UTF-8 body in temporary note " +
                                     std::to_string(note.id)};
    }
    if (!write_temp_note_unchecked(io, note)) {
        return SessionSaveResult{false, SessionSaveError::IoFailed,
                                 "Failed to write temporary note file " +
                                     temp_note_rel_path(note.id)};
    }
    return SessionSaveResult{true, SessionSaveError::None, {}};
}

SessionSaveResult delete_temp_note_file(const SessionIO& io, NoteId id) {
    if (!io.remove) {
        return SessionSaveResult{false, SessionSaveError::MissingCallback,
                                 "SessionIO::remove callback is missing"};
    }
    if (id == kInvalidNoteId) {
        return SessionSaveResult{false, SessionSaveError::InvalidArgument,
                                 "Cannot delete temporary note file for invalid NoteId 0"};
    }
    const std::string rel_path = temp_note_rel_path(id);
    if (!io.remove(rel_path)) {
        return SessionSaveResult{false, SessionSaveError::IoFailed,
                                 "Failed to remove temporary note file " + rel_path};
    }
    return SessionSaveResult{true, SessionSaveError::None, {}};
}

SessionSaveResult save_session(const SessionIO& io, const SessionSnapshot& snapshot) {
    if (!io.write_atomic) {
        return SessionSaveResult{false, SessionSaveError::MissingCallback,
                                 "SessionIO::write_atomic callback is missing"};
    }
    if (snapshot.format_version != kSessionFormatVersion) {
        return SessionSaveResult{false, SessionSaveError::UnsupportedVersion,
                                 "Unsupported session format_version"};
    }

    std::unordered_set<NoteId> seen_ids;
    seen_ids.reserve(snapshot.temp_notes.size() + snapshot.opened_notes.size());

    for (const auto& note : snapshot.temp_notes) {
        if (note.kind != NoteKind::Temporary) {
            return SessionSaveResult{false, SessionSaveError::InvalidArgument,
                                     "Non-temporary note found in snapshot.temp_notes"};
        }
        if (note.id == kInvalidNoteId) {
            return SessionSaveResult{false, SessionSaveError::InvalidArgument,
                                     "Temporary note has invalid NoteId 0"};
        }
        if (!seen_ids.insert(note.id).second) {
            return SessionSaveResult{false, SessionSaveError::InvalidArgument,
                                     "Duplicate temporary NoteId " + std::to_string(note.id)};
        }
        if (!is_valid_utf8(note.title)) {
            return SessionSaveResult{false, SessionSaveError::InvalidUtf8,
                                     "Invalid UTF-8 title in temporary note " +
                                         std::to_string(note.id)};
        }
        if (!is_valid_utf8(note.body)) {
            return SessionSaveResult{false, SessionSaveError::InvalidUtf8,
                                     "Invalid UTF-8 body in temporary note " +
                                         std::to_string(note.id)};
        }
        if (!is_valid_lock_mode(note.lock_mode)) {
            return SessionSaveResult{false, SessionSaveError::InvalidArgument,
                                     "Invalid lock_mode in temporary note " +
                                         std::to_string(note.id)};
        }
    }

    for (const auto& entry : snapshot.opened_notes) {
        if (entry.id == kInvalidNoteId) {
            return SessionSaveResult{false, SessionSaveError::InvalidArgument,
                                     "Opened note has invalid NoteId 0"};
        }
        if (!seen_ids.insert(entry.id).second) {
            return SessionSaveResult{false, SessionSaveError::InvalidArgument,
                                     "Duplicate NoteId " + std::to_string(entry.id)};
        }
        if (!is_valid_utf8(entry.display_path)) {
            return SessionSaveResult{false, SessionSaveError::InvalidUtf8,
                                     "Invalid UTF-8 path in opened note " +
                                         std::to_string(entry.id)};
        }
        if (!normalize_display_alias(entry.display_alias).has_value()) {
            if (!is_valid_utf8(entry.display_alias)) {
                return SessionSaveResult{false, SessionSaveError::InvalidUtf8,
                                         "Invalid UTF-8 display_alias in opened note " +
                                             std::to_string(entry.id)};
            }
            return SessionSaveResult{false, SessionSaveError::InvalidArgument,
                                     "Control character in display_alias in opened note " +
                                         std::to_string(entry.id)};
        }
        if (!is_valid_lock_mode(entry.lock_mode)) {
            return SessionSaveResult{false, SessionSaveError::InvalidArgument,
                                     "Invalid lock_mode in opened note " +
                                         std::to_string(entry.id)};
        }
    }

    // Write every temp note atomically BEFORE writing session.ini.
    for (const auto& note : snapshot.temp_notes) {
        if (!write_temp_note_unchecked(io, note)) {
            return SessionSaveResult{false, SessionSaveError::IoFailed,
                                     "Failed to write temporary note file " +
                                         temp_note_rel_path(note.id)};
        }
    }

    const std::string manifest = serialize_manifest(snapshot);
    if (!io.write_atomic(kSessionManifestRelPath, manifest)) {
        return SessionSaveResult{false, SessionSaveError::IoFailed,
                                 "Failed to write session manifest"};
    }

    return SessionSaveResult{true, SessionSaveError::None, {}};
}

SessionLoadResult load_session(const SessionIO& io) {
    SessionLoadResult result;
    if (!io.read_bytes) {
        result.status = SessionLoadStatus::IoError;
        result.warnings.push_back("SessionIO::read_bytes callback is missing");
        return result;
    }

    const auto manifest_bytes = io.read_bytes(kSessionManifestRelPath);
    if (!manifest_bytes.has_value()) {
        result.status = SessionLoadStatus::NotFound;
        return result;
    }

    ManifestParseResult parsed = parse_manifest(*manifest_bytes);
    result.warnings = std::move(parsed.warnings);

    if (parsed.status == ManifestStatus::UnsupportedVersion) {
        result.status = SessionLoadStatus::UnsupportedVersion;
        return result;
    }
    if (parsed.status != ManifestStatus::Ok) {
        result.status = SessionLoadStatus::Corrupt;
        return result;
    }

    std::vector<NoteRecord> loaded_temps;
    loaded_temps.reserve(parsed.snapshot.temp_notes.size());
    std::unordered_set<NoteId> skipped_temp_ids;

    for (auto& temp : parsed.snapshot.temp_notes) {
        const std::string rel_path = temp_note_rel_path(temp.id);
        auto file_bytes = io.read_bytes(rel_path);
        if (!file_bytes.has_value()) {
            result.warnings.push_back("Missing temporary note file \"" + rel_path +
                                      "\"; skipping note id " + std::to_string(temp.id));
            skipped_temp_ids.insert(temp.id);
            continue;
        }
        if (!is_valid_utf8(*file_bytes)) {
            result.warnings.push_back("Invalid UTF-8 in temporary note file \"" + rel_path +
                                      "\"; skipping note id " + std::to_string(temp.id));
            skipped_temp_ids.insert(temp.id);
            continue;
        }

        const BomSplitResult split = split_utf8_bom(*file_bytes);
        temp.has_utf8_bom = split.has_bom;
        if (split.has_bom) {
            file_bytes->erase(0, 3);
        }
        temp.body = std::move(*file_bytes);
        temp.line_ending = detect_line_ending(temp.body);
        temp.sync = SyncFlags{};
        temp.content_revision = 0;
        loaded_temps.push_back(std::move(temp));
    }

    parsed.snapshot.temp_notes = std::move(loaded_temps);

    if (!skipped_temp_ids.empty()) {
        std::vector<PopOutWindowState> surviving_popouts;
        surviving_popouts.reserve(parsed.snapshot.popouts.size());
        for (const auto& popout : parsed.snapshot.popouts) {
            if (skipped_temp_ids.find(popout.note_id) != skipped_temp_ids.end()) {
                result.warnings.push_back("Pruning pop-out window for skipped temporary note id " +
                                          std::to_string(popout.note_id));
                continue;
            }
            surviving_popouts.push_back(popout);
        }
        parsed.snapshot.popouts = std::move(surviving_popouts);

        if (skipped_temp_ids.find(parsed.snapshot.active_note_id) != skipped_temp_ids.end()) {
            result.warnings.push_back("Clearing active_note_id " +
                                      std::to_string(parsed.snapshot.active_note_id) +
                                      " for skipped temporary note");
            parsed.snapshot.active_note_id = kInvalidNoteId;
        }
    }

    NoteId max_loaded_id = 0;
    for (const auto& note : parsed.snapshot.temp_notes) {
        if (note.id > max_loaded_id) {
            max_loaded_id = note.id;
        }
    }
    for (const auto& entry : parsed.snapshot.opened_notes) {
        if (entry.id > max_loaded_id) {
            max_loaded_id = entry.id;
        }
    }
    parsed.snapshot.next_note_id = clamp_next_note_id(parsed.snapshot.next_note_id, max_loaded_id);

    result.snapshot = std::move(parsed.snapshot);
    result.status = SessionLoadStatus::Ok;
    return result;
}

}  // namespace pin_notes::core
