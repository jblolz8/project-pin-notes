#include "TestFramework.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "core/TextUtils.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

using namespace pin_notes::core;

namespace {

struct MemoryFs {
    std::map<std::string, std::string> files;

    SessionIO make_io() {
        SessionIO io;
        io.read_bytes = [this](std::string_view rel_path) -> std::optional<std::string> {
            const auto it = files.find(std::string(rel_path));
            if (it == files.end()) {
                return std::nullopt;
            }
            return it->second;
        };
        io.write_atomic = [this](std::string_view rel_path, std::string_view bytes) -> bool {
            files[std::string(rel_path)] = std::string(bytes);
            return true;
        };
        io.remove = [this](std::string_view rel_path) -> bool {
            return files.erase(std::string(rel_path)) > 0u;
        };
        return io;
    }
};

std::string replace_lf_with_crlf(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 64u);
    for (std::size_t i = 0u; i < input.size(); ++i) {
        if (input[i] == '\n' && (i == 0u || input[i - 1u] != '\r')) {
            out.append("\r\n");
        } else {
            out.push_back(input[i]);
        }
    }
    return out;
}

std::string shuffle_manifest_lines(std::string_view lf_manifest, std::mt19937_64& prng) {
    std::vector<std::string_view> lines;
    std::size_t pos = 0u;
    while (pos < lf_manifest.size()) {
        const std::size_t nl = lf_manifest.find('\n', pos);
        if (nl == std::string_view::npos) {
            lines.push_back(lf_manifest.substr(pos));
            break;
        }
        lines.push_back(lf_manifest.substr(pos, nl - pos));
        pos = nl + 1u;
    }
    if (lines.size() > 1u) {
        for (std::size_t i = lines.size() - 1u; i > 0u; --i) {
            std::uniform_int_distribution<std::size_t> dist(0u, i);
            std::swap(lines[i], lines[dist(prng)]);
        }
    }
    std::string out;
    out.reserve(lf_manifest.size());
    for (std::string_view line : lines) {
        out.append(line);
        out.push_back('\n');
    }
    return out;
}

std::string join_inlines(const RenderBlock& block) {
    std::string out;
    for (const auto& span : block.inlines) {
        out.append(span.text);
    }
    return out;
}

bool has_no_nul(std::string_view sv) noexcept {
    return sv.find('\0') == std::string_view::npos;
}

std::string generate_line_ending_doc(std::mt19937_64& prng, LineEnding mode) {
    std::uniform_int_distribution<std::size_t> break_count_dist(1u, 256u);
    std::uniform_int_distribution<int> mixed_break_dist(0, 3);
    const std::size_t break_count = break_count_dist(prng);

    std::string doc;
    doc.reserve(break_count * 6u + 4u);
    bool saw_crlf = false;
    bool saw_lf = false;
    bool saw_bare_cr = false;

    for (std::size_t b = 0u; b < break_count; ++b) {
        doc.push_back(static_cast<char>('a' + (b % 26u)));
        if (mode == LineEnding::Crlf) {
            doc.append("\r\n");
            saw_crlf = true;
        } else if (mode == LineEnding::Lf) {
            doc.push_back('\n');
            saw_lf = true;
        } else {
            const int choice = mixed_break_dist(prng);
            if (choice == 0) {
                doc.append("\r\n");
                saw_crlf = true;
            } else if (choice == 1) {
                doc.push_back('\n');
                saw_lf = true;
            } else if (choice == 2) {
                doc.push_back('\r');
                saw_bare_cr = true;
            } else {
                doc.append("\r\r\n");
                saw_bare_cr = true;
                saw_crlf = true;
            }
        }
    }
    if (mode == LineEnding::Mixed && !saw_bare_cr && !(saw_crlf && saw_lf)) {
        doc.append("\r\r\n");
    }
    doc.push_back('z');
    return doc;
}

struct PathPair {
    std::string standard_path;
    std::string extended_path;
};

PathPair generate_windows_path_pair(std::mt19937_64& prng, std::size_t doc_idx) {
    std::uniform_int_distribution<std::size_t> seg_count_dist(1u, 96u);
    std::uniform_int_distribution<int> seg_kind_dist(0, 5);
    std::uniform_int_distribution<int> root_kind_dist(0, 5);
    std::uniform_int_distribution<int> slash_dist(0, 3);

    const std::size_t seg_count = seg_count_dist(prng);
    std::string body;
    body.reserve(seg_count * 10u);
    for (std::size_t s = 0u; s < seg_count; ++s) {
        const int slash_mode = slash_dist(prng);
        if (slash_mode == 0) {
            body.append("\\\\");
        } else if (slash_mode == 1) {
            body.append("//");
        } else if (slash_mode == 2) {
            body.push_back('\\');
        } else {
            body.push_back('/');
        }

        const int seg_kind = seg_kind_dist(prng);
        if (seg_kind == 0) {
            body.push_back('.');
        } else if (seg_kind == 1 || seg_kind == 2) {
            body.append("..");
        } else if (seg_kind == 3) {
            body.append("Dir");
            body.append(std::to_string(s));
        } else if (seg_kind == 4) {
            body.append("Caf\xC3\xA9");
            body.append(std::to_string(s % 7u));
        } else {
            body.append("Sub_");
            body.append(std::to_string((doc_idx + s) % 13u));
        }
    }

    const int root_kind = root_kind_dist(prng);
    if (root_kind == 0) {
        return PathPair{"C:\\" + body, "\\\\?\\C:\\" + body};
    }
    if (root_kind == 1) {
        return PathPair{"d:/" + body, "//?/D:/" + body};
    }
    if (root_kind == 2) {
        return PathPair{"\\\\Server\\Share\\" + body, "\\\\?\\UNC\\Server\\Share\\" + body};
    }
    if (root_kind == 3) {
        return PathPair{"//server/share/" + body, "\\\\?\\unc\\Server\\Share\\" + body};
    }
    if (root_kind == 4) {
        return PathPair{"E:\\" + body, "//?/e:\\" + body};
    }
    return PathPair{"\\\\Host01\\Vol02\\" + body, "//?/UNC/Host01/Vol02/" + body};
}

SessionSnapshot build_slice43_snapshot(std::mt19937_64& prng) {
    constexpr std::array<NoteLockMode, 3> kLockModes = {
        NoteLockMode::Unlocked,
        NoteLockMode::ViewOnly,
        NoteLockMode::ReadOnly,
    };
    constexpr std::array<LayerMode, 3> kLayerModes = {
        LayerMode::Normal,
        LayerMode::AlwaysOnTop,
        LayerMode::DesktopPinned,
    };
    constexpr std::array<int, 8> kPopoutWidths = {1, 139, 140, 141, 220, 379, 380, 999};

    SessionSnapshot snap;
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = 129u;
    snap.active_note_id = 1u;
    snap.viewer_font_size_dip = 16;
    snap.main_window.visible = false;
    snap.main_window.layer = LayerMode::DesktopPinned;
    snap.main_window.bounds = WindowBounds{-320, 48, 1280, 720};
    snap.main_window.chapters_collapsed = true;
    snap.main_window.left_panel_collapsed = true;
    snap.main_window.left_panel_width_dip = 139;
    snap.main_window.chapters_panel_width_dip = 381;

    snap.temp_notes.reserve(64u);
    for (std::size_t idx = 0u; idx < 64u; ++idx) {
        NoteRecord rec;
        rec.id = static_cast<NoteId>(idx + 1u);
        rec.kind = NoteKind::Temporary;
        rec.title = "Temp=" + std::to_string(idx) + "\\Tab\tLF\nCaf\xC3\xA9.md";
        rec.has_utf8_bom = ((idx % 2u) == 0u);
        rec.lock_mode = kLockModes[idx % kLockModes.size()];

        const std::size_t le_sel = idx % 3u;
        if (le_sel == 0u) {
            rec.body = "# Temp " + std::to_string(idx) + "\r\nLine A\r\n";
            rec.line_ending = LineEnding::Crlf;
        } else if (le_sel == 1u) {
            rec.body = "# Temp " + std::to_string(idx) + "\nLine B\n";
            rec.line_ending = LineEnding::Lf;
        } else {
            rec.body = "# Temp " + std::to_string(idx) + "\r\nLine C\nEnd";
            rec.line_ending = LineEnding::Mixed;
        }
        snap.temp_notes.push_back(std::move(rec));
    }

    snap.opened_notes.reserve(64u);
    for (std::size_t idx = 0u; idx < 64u; ++idx) {
        const NoteId id = static_cast<NoteId>(65u + idx);
        const char* ext = ((idx % 2u) == 0u) ? ".md" : ".txt";
        const std::string path =
            "C:\\Vault\\Dir_" + std::to_string(idx) + "\\Note_" + std::to_string(idx) + ext;
        const std::string alias =
            "Alias=" + std::to_string(idx) + "\\Caf\xC3\xA9 \xE2\x9C\x93";
        snap.opened_notes.push_back(
            OpenedNoteEntry{id, path, alias, kLockModes[idx % kLockModes.size()]});
    }
    for (std::size_t i = snap.opened_notes.size() - 1u; i > 0u; --i) {
        std::uniform_int_distribution<std::size_t> dist(0u, i);
        std::swap(snap.opened_notes[i], snap.opened_notes[dist(prng)]);
    }

    snap.popouts.reserve(64u);
    for (std::size_t idx = 0u; idx < 64u; ++idx) {
        const NoteId bound_id =
            ((idx % 2u) == 0u) ? snap.temp_notes[idx].id : snap.opened_notes[idx].id;
        const LayerMode layer = kLayerModes[idx % kLayerModes.size()];
        const WindowBounds bounds{static_cast<int>(idx) * 10 - 200, static_cast<int>(idx) * 5,
                                  480 + static_cast<int>(idx % 8u) * 20, 360};
        const bool collapsed = ((idx % 2u) == 1u);
        const int raw_width = kPopoutWidths[idx % kPopoutWidths.size()];
        snap.popouts.push_back(PopOutWindowState{bound_id, layer, bounds, collapsed, raw_width});
    }

    return snap;
}

}  // namespace

TEST(Stage4_CoreHardening,
     TextUtils_DegenerateUncStubs_CanonicalizeToEmptyAndDropInManifest) {
    // Arrange / Act / Assert
    CHECK_EQ(canonicalize_windows_path_key_utf8("\\\\?\\UNC\\"), std::string(""));
    CHECK_EQ(canonicalize_windows_path_key_utf8("\\\\"), std::string(""));
    CHECK_EQ(canonicalize_windows_path_key_utf8("//?/UNC/"), std::string(""));

    const std::string manifest =
        "format_version=1\n"
        "opened.1.path=\\\\\\\\?\\\\UNC\\\\\n"
        "opened.2.path=\\\\\\\\\n";

    const ManifestParseResult parsed = parse_manifest(manifest);
    CHECK_EQ(parsed.status, ManifestStatus::Ok);
    CHECK(parsed.snapshot.opened_notes.empty());
    CHECK(parsed.warnings.size() >= std::size_t{2});
}

TEST(Stage4_CoreHardening,
     SessionPersistence_DoubleCrAndBareCrInPathAndTitle_RejectedWithWarning) {
    // Row 1: trailing double-CR leaves a raw 0x0D in opened.1.path; must warn and reject id=1.
    {
        const std::string manifest =
            "format_version=1\n"
            "opened.1.path=C:\\\\Docs\\\\Note.md\r\r\n"
            "opened.2.path=C:\\\\Docs\\\\Note.md\n";
        const ManifestParseResult parsed = parse_manifest(manifest);
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK(!parsed.warnings.empty());
        REQUIRE(parsed.snapshot.opened_notes.size() == 1u);
        CHECK_EQ(parsed.snapshot.opened_notes[0].id, NoteId{2});
        CHECK_EQ(parsed.snapshot.opened_notes[0].display_path, std::string("C:\\Docs\\Note.md"));
    }

    // Row 2: interior bare CR in opened.1.path must warn and drop entry.
    {
        const std::string manifest =
            "format_version=1\n"
            "opened.1.path=C:\\\\Docs\\\\Mid\rPath.md\n";
        const ManifestParseResult parsed = parse_manifest(manifest);
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK(!parsed.warnings.empty());
        CHECK(parsed.snapshot.opened_notes.empty());
    }

    // Row 3: trailing double-CR in temp.1.title must warn and reject the malformed line
    // (dropping the incomplete entity unless a subsequent valid title line recovers it).
    {
        const std::string manifest =
            "format_version=1\n"
            "temp.1.title=Raw\r\r\n";
        const ManifestParseResult parsed = parse_manifest(manifest);
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK(!parsed.warnings.empty());
        CHECK(parsed.snapshot.temp_notes.empty());
    }
    {
        const std::string manifest =
            "format_version=1\n"
            "temp.1.title=Raw\r\r\n"
            "temp.1.title=Recovered.md\n";
        const ManifestParseResult parsed = parse_manifest(manifest);
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK(!parsed.warnings.empty());
        REQUIRE(parsed.snapshot.temp_notes.size() == 1u);
        CHECK_EQ(parsed.snapshot.temp_notes[0].title, std::string("Recovered.md"));
        CHECK(parsed.snapshot.temp_notes[0].title.find('\r') == std::string::npos);
    }
}

TEST(Stage4_CoreHardening, TextUtils_LineEndingPathAliasAndCheckboxMicroSoak_FixedPoint) {
    // 1. Line ending fixed-point soak across 512 documents (Crlf/Lf/Mixed) + 2048-byte bare CR.
    std::mt19937_64 rng(1337ULL);
    for (std::size_t doc_idx = 0u; doc_idx < 512u; ++doc_idx) {
        const std::size_t mode_idx = doc_idx % 3u;
        const LineEnding initial_mode = (mode_idx == 0u)   ? LineEnding::Crlf
                                        : (mode_idx == 1u) ? LineEnding::Lf
                                                           : LineEnding::Mixed;
        const std::string original = generate_line_ending_doc(rng, initial_mode);
        CHECK_EQ(detect_line_ending(original), initial_mode);

        std::string current = original;
        LineEnding current_mode = initial_mode;
        std::string cycle1_doc;

        for (std::size_t cycle = 0u; cycle < 10u; ++cycle) {
            const std::string cr = normalize_to_cr(current);
            const std::string restored = restore_from_cr(cr, current_mode);
            const LineEnding next_mode = detect_line_ending(restored);
            if (initial_mode == LineEnding::Crlf || initial_mode == LineEnding::Lf) {
                CHECK_EQ(restored, original);
                CHECK_EQ(next_mode, initial_mode);
            } else {
                CHECK_EQ(next_mode, LineEnding::Crlf);
                CHECK(restored.find("\r\r\n") == std::string::npos);
                if (cycle == 0u) {
                    cycle1_doc = restored;
                } else {
                    CHECK_EQ(restored, cycle1_doc);
                }
            }
            current = restored;
            current_mode = next_mode;
        }
    }

    const std::string bare_cr_2048(2048u, '\r');
    const std::string expanded_crlf = restore_from_cr(bare_cr_2048, LineEnding::Crlf);
    CHECK_EQ(expanded_crlf.size(), std::size_t{4096});
    bool all_crlf_pairs = (expanded_crlf.size() == 4096u);
    for (std::size_t i = 0u; all_crlf_pairs && i < expanded_crlf.size(); i += 2u) {
        all_crlf_pairs = (expanded_crlf[i] == '\r' && expanded_crlf[i + 1u] == '\n');
    }
    CHECK(all_crlf_pairs);

    // 2. Windows path canonicalization idempotence, prefix parity, and twin determinism soak.
    std::vector<std::string> run_a;
    run_a.reserve(512u);
    for (std::size_t doc_idx = 0u; doc_idx < 512u; ++doc_idx) {
        const PathPair pair = generate_windows_path_pair(rng, doc_idx);
        const std::string canon_std = canonicalize_windows_path_key_utf8(pair.standard_path);
        const std::string canon_ext = canonicalize_windows_path_key_utf8(pair.extended_path);
        CHECK_EQ(canonicalize_windows_path_key_utf8(canon_std), canon_std);
        CHECK_EQ(canonicalize_windows_path_key_utf8(canon_ext), canon_ext);
        CHECK_EQ(canon_ext, canon_std);
        CHECK(canon_std.find("..") == std::string::npos);
        CHECK(canon_ext.find("..") == std::string::npos);
        run_a.push_back(canon_std);
    }

    std::mt19937_64 twin_rng(1337ULL);
    for (std::size_t doc_idx = 0u; doc_idx < 512u; ++doc_idx) {
        (void)generate_line_ending_doc(twin_rng,
                                       (doc_idx % 3u == 0u)   ? LineEnding::Crlf
                                       : (doc_idx % 3u == 1u) ? LineEnding::Lf
                                                              : LineEnding::Mixed);
    }
    std::vector<std::string> run_b;
    run_b.reserve(512u);
    for (std::size_t doc_idx = 0u; doc_idx < 512u; ++doc_idx) {
        const PathPair pair = generate_windows_path_pair(twin_rng, doc_idx);
        run_b.push_back(canonicalize_windows_path_key_utf8(pair.standard_path));
    }
    CHECK(run_a == run_b);

    // 3. Display alias normalization across 256 alternating " <BOM> " prefixes.
    std::string bom_prefix;
    bom_prefix.reserve(256u * 5u);
    for (std::size_t i = 0u; i < 256u; ++i) {
        bom_prefix.append(" \xEF\xBB\xBF ");
    }
    const std::string alias_with_payload = bom_prefix + "Note \xC3\xA9";
    const auto norm_payload = normalize_display_alias(alias_with_payload);
    REQUIRE(norm_payload.has_value());
    CHECK_EQ(*norm_payload, std::string_view("Note \xC3\xA9"));

    const auto norm_blank = normalize_display_alias(bom_prefix);
    REQUIRE(norm_blank.has_value());
    CHECK_EQ(*norm_blank, std::string_view(""));

    // 4. Surgical task checkbox flipping across CRLF, LF, bare CR, and EOF-adjacent offsets.
    std::string cb_doc;
    std::vector<std::size_t> cb_offsets;
    const std::array<std::string_view, 7> cb_lines = {
        "- [ ] alpha\r\n",
        "- [x] beta\n",
        "- [X] gamma\r",
        "* [ ] delta\r\n",
        "* [x] epsilon\n",
        "* [X] zeta\r",
        "- [ ]\n",
    };
    for (std::string_view line : cb_lines) {
        cb_offsets.push_back(cb_doc.size() + 3u);
        cb_doc.append(line);
    }
    CHECK_EQ(cb_offsets.back(), cb_doc.size() - 3u);

    for (std::size_t offset : cb_offsets) {
        const std::string before = cb_doc;
        const char expected_mark = (before[offset] == ' ') ? 'x' : ' ';
        CHECK(patch_task_checkbox(cb_doc, offset));
        CHECK_EQ(cb_doc.size(), before.size());
        std::size_t mutated_count = 0u;
        for (std::size_t i = 0u; i < cb_doc.size(); ++i) {
            if (cb_doc[i] != before[i]) {
                ++mutated_count;
                CHECK_EQ(i, offset);
            }
        }
        CHECK_EQ(mutated_count, std::size_t{1});
        CHECK_EQ(cb_doc[offset], expected_mark);
    }
}

TEST(Stage4_CoreHardening,
     SessionPersistence_FullSlice43Schema_MultiCycleFixedPointDoubleBomAndNextIdSaturation) {
    // Part A: Double-BOM lossless round-trip preserves inner BOM verbatim in NoteRecord::body.
    {
        MemoryFs fs;
        fs.files[std::string(kSessionManifestRelPath)] =
            "format_version=1\ntemp.order=1\ntemp.1.title=DoubleBom.md\n";
        fs.files["temp/1.md"] = "\xEF\xBB\xBF\xEF\xBB\xBF# Body\r\n";

        SessionIO io = fs.make_io();
        const SessionLoadResult load1 = load_session(io);
        REQUIRE(load1.status == SessionLoadStatus::Ok);
        CHECK(load1.warnings.empty());
        REQUIRE(load1.snapshot.temp_notes.size() == 1u);
        CHECK(load1.snapshot.temp_notes[0].has_utf8_bom);
        CHECK_EQ(load1.snapshot.temp_notes[0].body, std::string("\xEF\xBB\xBF# Body\r\n"));

        const SessionSaveResult saved = save_session(io, load1.snapshot);
        REQUIRE(saved.ok);
        CHECK_EQ(fs.files["temp/1.md"], std::string("\xEF\xBB\xBF\xEF\xBB\xBF# Body\r\n"));

        const SessionLoadResult load2 = load_session(io);
        REQUIRE(load2.status == SessionLoadStatus::Ok);
        CHECK(load2.warnings.empty());
        REQUIRE(load2.snapshot.temp_notes.size() == 1u);
        CHECK(load2.snapshot.temp_notes[0].has_utf8_bom);
        CHECK_EQ(load2.snapshot.temp_notes[0].body, std::string("\xEF\xBB\xBF# Body\r\n"));
        CHECK_EQ(load2.snapshot.temp_notes[0].line_ending, load1.snapshot.temp_notes[0].line_ending);
    }

    // Part B: Full Slice 4.3 schema 16-cycle twin soak.
    constexpr std::array<int, 8> kPopoutWidths = {1, 139, 140, 141, 220, 379, 380, 999};
    auto execute_soak_run = [&]() -> std::string {
        std::mt19937_64 prng(43043ULL);
        const SessionSnapshot initial = build_slice43_snapshot(prng);

        MemoryFs fs;
        SessionIO io = fs.make_io();
        const SessionSaveResult initial_save = save_session(io, initial);
        CHECK(initial_save.ok);

        std::string baseline_manifest;
        for (std::size_t cycle = 0u; cycle < 16u; ++cycle) {
            std::string& manifest_ref = fs.files[std::string(kSessionManifestRelPath)];
            const std::size_t transform = cycle % 3u;
            if (transform == 1u) {
                manifest_ref = join_utf8_bom(replace_lf_with_crlf(manifest_ref), true);
            } else if (transform == 2u) {
                manifest_ref = shuffle_manifest_lines(manifest_ref, prng);
            }

            const SessionLoadResult loaded = load_session(io);
            CHECK_EQ(loaded.status, SessionLoadStatus::Ok);
            CHECK(loaded.warnings.empty());
            CHECK(!loaded.snapshot.main_window.visible);
            CHECK(loaded.snapshot.main_window.left_panel_collapsed);
            CHECK_EQ(loaded.snapshot.main_window.left_panel_width_dip, kMinLeftPanelWidthDip);
            CHECK_EQ(loaded.snapshot.main_window.chapters_panel_width_dip,
                     kMaxChaptersPanelWidthDip);
            CHECK_EQ(loaded.snapshot.temp_notes.size(), std::size_t{64});
            CHECK_EQ(loaded.snapshot.opened_notes.size(), std::size_t{64});
            CHECK_EQ(loaded.snapshot.popouts.size(), std::size_t{64});

            for (std::size_t i = 0u; i < loaded.snapshot.popouts.size(); ++i) {
                const int w = loaded.snapshot.popouts[i].chapters_panel_width_dip;
                const int expected_w = std::clamp(kPopoutWidths[i % kPopoutWidths.size()],
                                                  kMinChaptersPanelWidthDip,
                                                  kMaxChaptersPanelWidthDip);
                CHECK(w >= kMinChaptersPanelWidthDip && w <= kMaxChaptersPanelWidthDip);
                CHECK_EQ(w, expected_w);
            }

            const std::string reserialized = serialize_manifest(loaded.snapshot);
            if (cycle == 0u) {
                baseline_manifest = reserialized;
            } else {
                CHECK_EQ(reserialized, baseline_manifest);
            }

            const SessionSaveResult cycle_save = save_session(io, loaded.snapshot);
            CHECK(cycle_save.ok);
        }
        return baseline_manifest;
    };

    const std::string run_a = execute_soak_run();
    const std::string run_b = execute_soak_run();
    CHECK(!run_a.empty());
    CHECK_EQ(run_a, run_b);

    // viewer.font_size_dip sweep across preset boundaries and midpoints.
    struct FontSizeCase {
        int raw;
        int expected;
    };
    constexpr std::array<FontSizeCase, 6> kFontCases = {{
        {1, 12},
        {12, 12},
        {15, 14},
        {17, 16},
        {19, 18},
        {99, 20},
    }};
    for (const FontSizeCase& fc : kFontCases) {
        const std::string manifest =
            "format_version=1\nviewer.font_size_dip=" + std::to_string(fc.raw) + "\n";
        const ManifestParseResult parsed = parse_manifest(manifest);
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        CHECK(parsed.warnings.empty());
        CHECK_EQ(parsed.snapshot.viewer_font_size_dip, fc.expected);
        CHECK_EQ(parsed.snapshot.viewer_font_size_dip, normalize_viewer_font_size_dip(fc.raw));
    }

    // Part C: UINT64_MAX next_note_id saturates instead of wrapping to 0.
    {
        constexpr NoteId kMaxId = std::numeric_limits<NoteId>::max();
        const std::string manifest =
            "format_version=1\n"
            "next_note_id=1\n"
            "temp.18446744073709551615.title=Max.md\n";
        const ManifestParseResult parsed = parse_manifest(manifest);
        CHECK_EQ(parsed.status, ManifestStatus::Ok);
        REQUIRE(parsed.snapshot.temp_notes.size() == 1u);
        CHECK_EQ(parsed.snapshot.temp_notes[0].id, kMaxId);
        CHECK_EQ(parsed.snapshot.next_note_id, kMaxId);
        CHECK(parsed.snapshot.next_note_id != kInvalidNoteId);
    }
}

TEST(Stage4_CoreHardening, MarkdownParser_NumericEntityScalarBoundsAndNullCharTransitions) {
    auto check_doc_invariants = [&](const ParsedDocument& doc) {
        CHECK(doc.ok);
        for (const RenderBlock& block : doc.blocks) {
            for (const InlineSpan& span : block.inlines) {
                CHECK(is_valid_utf8(span.text));
                CHECK(has_no_nul(span.text));
                CHECK(is_valid_utf8(span.href));
                CHECK(has_no_nul(span.href));
            }
        }
        for (const ChapterHeading& heading : doc.headings) {
            CHECK(is_valid_utf8(heading.plain_text));
            CHECK(has_no_nul(heading.plain_text));
        }
    };

    // Numeric entity scalar bounds and CommonMark digit-length limits.
    struct EntityCase {
        const char* markdown;
        const char* expected_text;
    };
    constexpr std::array<EntityCase, 10> kEntityCases = {{
        {"&#xD7FF;", "\xED\x9F\xBF"},
        {"&#xDFFF;", "\xEF\xBF\xBD"},
        {"&#xE000;", "\xEE\x80\x80"},
        {"&#x10FFFF;", "\xF4\x8F\xBF\xBF"},
        {"&#x110000;", "\xEF\xBF\xBD"},
        {"&#1114111;", "\xF4\x8F\xBF\xBF"},
        {"&#1114112;", "\xEF\xBF\xBD"},
        {"&#x0000041;", "&#x0000041;"},
        {"&#00000065;", "&#00000065;"},
        {"&#x; &#;", "&#x; &#;"},
    }};

    for (const EntityCase& tc : kEntityCases) {
        const ParsedDocument doc = parse_markdown(tc.markdown, NoteFormat::Markdown);
        check_doc_invariants(doc);
        REQUIRE(doc.blocks.size() == 1u);
        CHECK_EQ(doc.blocks[0].kind, BlockKind::Paragraph);
        CHECK_EQ(join_inlines(doc.blocks[0]), std::string(tc.expected_text));
    }

    // Paragraph double-NUL transition.
    {
        const std::string input("a\0\0b", 4u);
        const ParsedDocument doc = parse_markdown(input, NoteFormat::Markdown);
        check_doc_invariants(doc);
        REQUIRE(doc.blocks.size() == 1u);
        CHECK_EQ(join_inlines(doc.blocks[0]), std::string("a\xEF\xBF\xBD\xEF\xBF\xBD" "b"));
    }

    // Paragraph NUL immediately followed by named HTML entity.
    {
        const std::string input("a\0&amp;b", 8u);
        const ParsedDocument doc = parse_markdown(input, NoteFormat::Markdown);
        check_doc_invariants(doc);
        REQUIRE(doc.blocks.size() == 1u);
        CHECK_EQ(join_inlines(doc.blocks[0]), std::string("a\xEF\xBF\xBD" "&b"));
    }

    // Heading NUL transition.
    {
        const std::string input("# h\0i\n", 6u);
        const ParsedDocument doc = parse_markdown(input, NoteFormat::Markdown);
        check_doc_invariants(doc);
        REQUIRE(doc.headings.size() == 1u);
        CHECK_EQ(doc.headings[0].plain_text, std::string("h\xEF\xBF\xBD" "i"));
    }

    // Link attribute numeric entity overflow + NUL transition.
    {
        const std::string input("[u](<https://ex.test/&#x110000;a\0b>)", 36u);
        const ParsedDocument doc = parse_markdown(input, NoteFormat::Markdown);
        check_doc_invariants(doc);
        REQUIRE(doc.blocks.size() == 1u);
        bool saw_link = false;
        for (const InlineSpan& span : doc.blocks[0].inlines) {
            if (has_style(span.style, InlineStyle::Link)) {
                saw_link = true;
                CHECK_EQ(span.href, std::string("https://ex.test/\xEF\xBF\xBD" "a\xEF\xBF\xBD" "b"));
            }
        }
        CHECK(saw_link);
    }
}
