#include "TestFramework.hpp"
#include "core/SessionPersistence.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

using namespace pin_notes::core;

namespace {

struct MemoryFs {
    std::map<std::string, std::string> files;
    std::vector<std::string> write_log;
    std::vector<std::string> remove_log;
    std::string fail_write_path;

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
            const std::string key(rel_path);
            write_log.push_back(key);
            if (!fail_write_path.empty() && key == fail_write_path) {
                return false;
            }
            files[key] = std::string(bytes);
            return true;
        };
        io.remove = [this](std::string_view rel_path) -> bool {
            const std::string key(rel_path);
            remove_log.push_back(key);
            return files.erase(key) > 0;
        };
        return io;
    }
};

std::string replace_lf_with_crlf(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 32);
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '\n' && (i == 0 || input[i - 1] != '\r')) {
            out.append("\r\n");
        } else {
            out.push_back(input[i]);
        }
    }
    return out;
}

LayerMode layer_for_index(std::size_t idx) noexcept {
    switch (idx % 3) {
        case 0:
            return LayerMode::Normal;
        case 1:
            return LayerMode::AlwaysOnTop;
        default:
            return LayerMode::DesktopPinned;
    }
}

SessionSnapshot build_soak_snapshot(std::uint64_t seed) {
    std::mt19937_64 rng(seed);

    SessionSnapshot snap;
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = 500;
    snap.main_window.visible = false;
    snap.main_window.layer = LayerMode::DesktopPinned;
    snap.main_window.bounds = WindowBounds{-1920, -64, 1111, 777};
    snap.main_window.chapters_collapsed = true;

    std::vector<NoteId> temp_ids = {
        41, 7, 108, 3, 250, 19, 88, 12, 301, 55, 6, 177, 99, 2, 145, 29,
    };
    std::shuffle(temp_ids.begin(), temp_ids.end(), rng);

    const std::vector<std::string> escape_fragments = {
        "\\",
        "\\\\",
        "\\n",
        "\\r",
        "\\t",
        "\\=",
        "\n",
        "\r",
        "\t",
        "===",
        "\xC3\xA9",
        "\xE6\x97\xA5",
        "\xF0\x9F\x93\x8C",
    };

    const std::vector<std::string> bodies = {
        "",
        "",
        "\xEF\xBB\xBF" "inner\n",
        "alpha\r\nbeta\r\n",
        "bom-crlf\r\n\xC3\xA9" "\r\n",
        "single line without terminator",
        "bom single line \xF0\x9F\x93\x8C",
        "unix\none\ntwo\n",
        "bom-lf\n\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E" "\n",
        "mixed\r\nunix\nend",
        "bare\rcr\ronly",
        "bom-bare\rcr\r\nline\n",
        "\r",
        "\n",
        "\r\n",
        "tail-eq===slash\\\r\nlast\r",
    };
    const bool bom_flags[16] = {
        false, true, true, false, true, false, true, false,
        true, false, false, true, false, false, true, true,
    };
    const LineEnding line_endings[16] = {
        LineEnding::Crlf,  LineEnding::Crlf,  LineEnding::Lf,    LineEnding::Crlf,
        LineEnding::Crlf,  LineEnding::Crlf,  LineEnding::Crlf,  LineEnding::Lf,
        LineEnding::Lf,    LineEnding::Mixed, LineEnding::Mixed, LineEnding::Mixed,
        LineEnding::Mixed, LineEnding::Lf,    LineEnding::Crlf,  LineEnding::Mixed,
    };

    std::uniform_int_distribution<std::size_t> frag_dist(0, escape_fragments.size() - 1);
    snap.temp_notes.reserve(16);
    for (std::size_t i = 0; i < 16; ++i) {
        std::string title;
        title.append(escape_fragments[i % escape_fragments.size()]);
        title.append(escape_fragments[frag_dist(rng)]);
        title.append(escape_fragments[frag_dist(rng)]);
        if (i % 3 == 0) {
            title.push_back('\\');
        } else if (i % 3 == 1) {
            title.append("===");
        } else {
            title.append("\\\\");
        }

        NoteRecord rec;
        rec.id = temp_ids[i];
        rec.kind = NoteKind::Temporary;
        rec.title = title;
        rec.body = bodies[i];
        rec.has_utf8_bom = bom_flags[i];
        rec.line_ending = line_endings[i];
        snap.temp_notes.push_back(rec);
    }

    snap.opened_notes = {
        OpenedNoteEntry{401, "C:\\Users\\Caf\xC3\xA9" "\\a=b\\note.md"},
        OpenedNoteEntry{412, "D:\\Work\\\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E" "\\eq===1.txt"},
        OpenedNoteEntry{423, "\\\\Server-01\\Share=A\\Folder\\\xF0\x9F\x93\x8C" "\\pin.md"},
        OpenedNoteEntry{434, "\\\\Srv\\Data\\Path=With=Eq\\doc.md"},
    };

    const std::vector<NoteId> popout_targets = {
        temp_ids[0], temp_ids[3], temp_ids[7], temp_ids[11], temp_ids[14],
        401,         423,         434,
    };
    snap.popouts.reserve(popout_targets.size());
    for (std::size_t i = 0; i < popout_targets.size(); ++i) {
        PopOutWindowState po;
        po.note_id = popout_targets[i];
        po.layer = layer_for_index(i);
        po.bounds = WindowBounds{
            -400 + static_cast<int>(i) * 90,
            50 + static_cast<int>(i) * 40,
            420 + static_cast<int>(i) * 15,
            320 + static_cast<int>(i) * 10,
        };
        po.chapters_collapsed = (i % 2 == 1);
        snap.popouts.push_back(po);
    }

    snap.active_note_id = snap.temp_notes[2].id;
    return snap;
}

std::string join_ids(const std::vector<NoteId>& ids) {
    std::string out;
    out.reserve(ids.size() * 6);
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        out.append(std::to_string(ids[i]));
    }
    return out;
}

std::string replace_manifest_line(std::string_view manifest,
                                  std::string_view prefix,
                                  std::string_view replacement_line) {
    std::string out;
    out.reserve(manifest.size() + replacement_line.size());
    std::size_t pos = 0;
    bool replaced = false;
    while (pos < manifest.size()) {
        const std::size_t nl = manifest.find('\n', pos);
        const std::string_view line = (nl == std::string_view::npos)
                                          ? manifest.substr(pos)
                                          : manifest.substr(pos, nl - pos);
        if (!replaced && line.starts_with(prefix)) {
            out.append(replacement_line);
            replaced = true;
        } else {
            out.append(line);
        }
        if (nl != std::string_view::npos) {
            out.push_back('\n');
            pos = nl + 1;
        } else {
            break;
        }
    }
    return out;
}

struct AliasEntry {
    NoteId id = kInvalidNoteId;
    std::size_t cluster = 0;
    std::string display_path;
};

std::string make_alias_path(std::size_t cluster_idx, std::size_t alias_idx) {
    const std::string sep1 = (alias_idx % 2 == 0) ? "\\" : "/";
    const std::string dup_sep =
        (alias_idx % 3 == 0) ? "\\\\" : ((alias_idx % 3 == 1) ? "//" : "/\\");

    std::string target_seg;
    switch (alias_idx % 4) {
        case 0:
            target_seg = "Target_" + std::to_string(cluster_idx);
            break;
        case 1:
            target_seg = "TARGET_" + std::to_string(cluster_idx);
            break;
        case 2:
            target_seg = "target_" + std::to_string(cluster_idx);
            break;
        default:
            target_seg = "TaRgEt_" + std::to_string(cluster_idx);
            break;
    }

    std::string path;
    path.reserve(512);
    if (cluster_idx < 8) {
        const std::string drive = (alias_idx % 2 == 0) ? "C:" : "c:";
        const std::string root =
            (alias_idx % 3 == 0) ? "Root" : ((alias_idx % 3 == 1) ? "ROOT" : "root");
        path.append(drive);
        path.append(sep1);
        path.append(root);
        path.append(dup_sep);
        path.append(target_seg);
        path.append(sep1);
    } else {
        const std::string unc_lead = (alias_idx % 2 == 0) ? "\\\\" : "//";
        const std::string srv = (alias_idx % 2 == 0) ? "Srv" : "SRV";
        const std::string share =
            (alias_idx % 3 == 0) ? "Share" : ((alias_idx % 3 == 1) ? "SHARE" : "share");
        path.append(unc_lead);
        path.append(srv);
        path.append(dup_sep);
        path.append(share);
        path.append(sep1);
        path.append(target_seg);
        path.append(sep1);
    }

    for (std::size_t j = 0; j < 64; ++j) {
        const std::string psep = ((alias_idx + j) % 2 == 0) ? "\\" : "/";
        path.append("seg_");
        path.append(std::to_string(j));
        path.append(psep);
        path.append("..");
        path.append(psep);
        path.append(".");
        path.append(psep);
    }

    path.append((alias_idx % 2 == 0) ? "note.md" : "NOTE.MD");
    return path;
}

}  // namespace

TEST(SessionPersistence, MultiCycleSaveLoadFixedPoint_ZeroEscapeOrByteDrift) {
    const SessionSnapshot initial = build_soak_snapshot(1337);
    SessionSnapshot current = initial;
    std::string canonical_manifest;

    for (int cycle = 1; cycle <= 25; ++cycle) {
        MemoryFs fs;
        SessionIO io = fs.make_io();
        const SessionSaveResult saved = save_session(io, current);
        REQUIRE(saved.ok);
        CHECK(saved.error.empty());

        if (cycle == 1) {
            const auto manifest_it = fs.files.find(std::string(kSessionManifestRelPath));
            REQUIRE(manifest_it != fs.files.end());
            canonical_manifest = manifest_it->second;
        }

        if (cycle % 2 == 0) {
            std::string& manifest_ref = fs.files[std::string(kSessionManifestRelPath)];
            manifest_ref = join_utf8_bom(replace_lf_with_crlf(manifest_ref), true);
        }

        const SessionLoadResult loaded = load_session(io);
        REQUIRE(loaded.status == SessionLoadStatus::Ok);
        CHECK(loaded.warnings.empty());

        CHECK_EQ(serialize_manifest(loaded.snapshot), canonical_manifest);
        CHECK_EQ(loaded.snapshot.format_version, initial.format_version);
        CHECK_EQ(loaded.snapshot.next_note_id, initial.next_note_id);
        CHECK_EQ(loaded.snapshot.active_note_id, initial.active_note_id);
        CHECK(loaded.snapshot.main_window == initial.main_window);

        REQUIRE(loaded.snapshot.temp_notes.size() == initial.temp_notes.size());
        for (std::size_t i = 0; i < initial.temp_notes.size(); ++i) {
            const NoteRecord& expected_note = initial.temp_notes[i];
            const NoteRecord& actual_note = loaded.snapshot.temp_notes[i];
            CHECK_EQ(actual_note.id, expected_note.id);
            CHECK_EQ(actual_note.kind, NoteKind::Temporary);
            CHECK_EQ(actual_note.title, expected_note.title);
            CHECK_EQ(actual_note.body, expected_note.body);
            CHECK_EQ(actual_note.has_utf8_bom, expected_note.has_utf8_bom);
            CHECK_EQ(actual_note.line_ending, expected_note.line_ending);

            const auto file_it = fs.files.find(temp_note_rel_path(expected_note.id));
            REQUIRE(file_it != fs.files.end());
            CHECK_EQ(file_it->second,
                     join_utf8_bom(expected_note.body, expected_note.has_utf8_bom));
        }

        REQUIRE(loaded.snapshot.opened_notes.size() == initial.opened_notes.size());
        for (std::size_t i = 0; i < initial.opened_notes.size(); ++i) {
            CHECK_EQ(loaded.snapshot.opened_notes[i].id, initial.opened_notes[i].id);
            CHECK_EQ(loaded.snapshot.opened_notes[i].display_path,
                     initial.opened_notes[i].display_path);
        }

        REQUIRE(loaded.snapshot.popouts.size() == initial.popouts.size());
        for (std::size_t i = 0; i < initial.popouts.size(); ++i) {
            CHECK(loaded.snapshot.popouts[i] == initial.popouts[i]);
        }

        current = loaded.snapshot;
    }

    MemoryFs fs_a;
    REQUIRE(save_session(fs_a.make_io(), build_soak_snapshot(1337)).ok);
    MemoryFs fs_b;
    REQUIRE(save_session(fs_b.make_io(), build_soak_snapshot(1337)).ok);
    CHECK(fs_a.files == fs_b.files);
}

TEST(SessionPersistence, ShuffledHighVolumeManifest_OrderIndependentAcrossRehashes) {
    constexpr std::size_t kTempCount = 512;
    constexpr std::size_t kOpenedCount = 512;
    constexpr std::size_t kPopOutCount = 512;
    constexpr std::size_t kSkipCount = 128;
    constexpr std::size_t kOmitCount = 100;
    constexpr NoteId kMinSpanId = 1ULL;
    constexpr NoteId kMaxSpanId = 1'000'000'000'000ULL;

    std::mt19937_64 rng(4242);
    std::uniform_int_distribution<NoteId> id_dist(2ULL, kMaxSpanId - 1ULL);

    std::unordered_set<NoteId> used_ids;
    used_ids.reserve(kTempCount + kOpenedCount);
    used_ids.insert(kMinSpanId);
    used_ids.insert(kMaxSpanId);

    std::vector<NoteId> temp_ids;
    temp_ids.reserve(kTempCount);
    temp_ids.push_back(kMinSpanId);
    temp_ids.push_back(kMaxSpanId);
    while (temp_ids.size() < kTempCount) {
        const NoteId candidate = id_dist(rng);
        if (used_ids.insert(candidate).second) {
            temp_ids.push_back(candidate);
        }
    }
    std::shuffle(temp_ids.begin(), temp_ids.end(), rng);
    if (temp_ids[0] == kMaxSpanId) {
        const NoteId swap_id = temp_ids[0];
        temp_ids[0] = temp_ids[1];
        temp_ids[1] = swap_id;
    }

    std::size_t max_temp_idx = 0;
    for (std::size_t i = 0; i < kTempCount; ++i) {
        if (temp_ids[i] == kMaxSpanId) {
            max_temp_idx = i;
            break;
        }
    }

    std::vector<NoteId> opened_ids;
    opened_ids.reserve(kOpenedCount);
    while (opened_ids.size() < kOpenedCount) {
        const NoteId candidate = id_dist(rng);
        if (used_ids.insert(candidate).second) {
            opened_ids.push_back(candidate);
        }
    }

    SessionSnapshot snap;
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = kMaxSpanId + 100ULL;
    snap.active_note_id = temp_ids[0];
    snap.main_window = MainWindowState{true, LayerMode::AlwaysOnTop, WindowBounds{40, 80, 1200, 800}, true};

    snap.temp_notes.reserve(kTempCount);
    for (std::size_t i = 0; i < kTempCount; ++i) {
        NoteRecord rec;
        rec.id = temp_ids[i];
        rec.kind = NoteKind::Temporary;
        rec.title = "Note_" + std::to_string(i) + "_=\xC3\xA9" ".md";
        snap.temp_notes.push_back(rec);
    }

    snap.opened_notes.reserve(kOpenedCount);
    for (std::size_t i = 0; i < kOpenedCount; ++i) {
        const std::string path =
            "C:\\Vault\\Unicode_\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E" "\\Folder_" +
            std::to_string(i) + "\\caf\xC3\xA9" "_" + std::to_string(i) + ".md";
        snap.opened_notes.push_back(OpenedNoteEntry{opened_ids[i], path});
    }

    std::vector<std::size_t> temp_order_idx(kTempCount);
    std::vector<std::size_t> opened_order_idx(kOpenedCount);
    for (std::size_t i = 0; i < kTempCount; ++i) {
        temp_order_idx[i] = i;
        opened_order_idx[i] = i;
    }
    std::shuffle(temp_order_idx.begin(), temp_order_idx.end(), rng);
    std::shuffle(opened_order_idx.begin(), opened_order_idx.end(), rng);

    std::vector<NoteId> popout_ids;
    popout_ids.reserve(kPopOutCount);
    for (std::size_t i = 0; i < 256; ++i) {
        popout_ids.push_back(snap.temp_notes[temp_order_idx[i]].id);
        popout_ids.push_back(snap.opened_notes[opened_order_idx[i]].id);
    }
    std::shuffle(popout_ids.begin(), popout_ids.end(), rng);

    snap.popouts.reserve(kPopOutCount);
    for (std::size_t i = 0; i < kPopOutCount; ++i) {
        PopOutWindowState po;
        po.note_id = popout_ids[i];
        po.layer = layer_for_index(i);
        po.bounds = WindowBounds{
            static_cast<int>(i) - 200,
            static_cast<int>(i % 50) * 12,
            400 + static_cast<int>(i % 100),
            300 + static_cast<int>(i % 80),
        };
        po.chapters_collapsed = (i % 2 == 0);
        snap.popouts.push_back(po);
    }

    // Phase A: Line-Permutation & Hash-Rehash Determinism.
    const std::string canonical = serialize_manifest(snap);
    std::vector<std::string> lines;
    std::size_t scan = 0;
    while (scan < canonical.size()) {
        const std::size_t nl = canonical.find('\n', scan);
        const std::size_t end = (nl == std::string::npos) ? canonical.size() : nl;
        if (end > scan) {
            lines.push_back(canonical.substr(scan, end - scan));
        }
        if (nl == std::string::npos) {
            break;
        }
        scan = nl + 1;
    }
    std::shuffle(lines.begin(), lines.end(), rng);

    std::string shuffled;
    shuffled.reserve(canonical.size());
    for (const std::string& line : lines) {
        shuffled.append(line);
        shuffled.push_back('\n');
    }

    const ManifestParseResult parsed = parse_manifest(shuffled);
    CHECK_EQ(parsed.status, ManifestStatus::Ok);
    CHECK(parsed.warnings.empty());
    CHECK_EQ(serialize_manifest(parsed.snapshot), canonical);

    // Phase B: Scale Partial-Skip Recovery.
    std::vector<std::size_t> candidate_pool;
    candidate_pool.reserve(kTempCount - 2);
    for (std::size_t i = 0; i < kTempCount; ++i) {
        if (i != 0 && i != max_temp_idx) {
            candidate_pool.push_back(i);
        }
    }
    std::shuffle(candidate_pool.begin(), candidate_pool.end(), rng);

    std::unordered_set<NoteId> omitted_ids;
    std::unordered_set<NoteId> corrupt_ids;
    std::unordered_set<NoteId> skipped_ids;
    omitted_ids.insert(temp_ids[0]);
    skipped_ids.insert(temp_ids[0]);
    corrupt_ids.insert(temp_ids[max_temp_idx]);
    skipped_ids.insert(temp_ids[max_temp_idx]);

    for (std::size_t i = 0; i < kOmitCount - 1; ++i) {
        const NoteId id = temp_ids[candidate_pool[i]];
        omitted_ids.insert(id);
        skipped_ids.insert(id);
    }
    for (std::size_t i = kOmitCount - 1; i < kSkipCount - 2; ++i) {
        const NoteId id = temp_ids[candidate_pool[i]];
        corrupt_ids.insert(id);
        skipped_ids.insert(id);
    }
    REQUIRE(skipped_ids.size() == kSkipCount);
    REQUIRE(omitted_ids.size() == kOmitCount);
    REQUIRE(corrupt_ids.size() == kSkipCount - kOmitCount);

    MemoryFs fs;
    fs.files[std::string(kSessionManifestRelPath)] = canonical;
    for (const NoteRecord& note : snap.temp_notes) {
        if (omitted_ids.count(note.id) > 0) {
            continue;
        }
        if (corrupt_ids.count(note.id) > 0) {
            fs.files[temp_note_rel_path(note.id)] = "bad\xFF" "data";
            continue;
        }
        fs.files[temp_note_rel_path(note.id)] = "body-" + std::to_string(note.id) + "\n";
    }

    std::vector<NoteId> expected_temp_ids;
    expected_temp_ids.reserve(kTempCount - kSkipCount);
    for (const NoteRecord& note : snap.temp_notes) {
        if (skipped_ids.count(note.id) == 0) {
            expected_temp_ids.push_back(note.id);
        }
    }

    std::vector<PopOutWindowState> expected_popouts;
    std::size_t pruned_popout_count = 0;
    for (const PopOutWindowState& po : snap.popouts) {
        if (skipped_ids.count(po.note_id) > 0) {
            ++pruned_popout_count;
        } else {
            expected_popouts.push_back(po);
        }
    }

    const SessionLoadResult loaded = load_session(fs.make_io());
    CHECK_EQ(loaded.status, SessionLoadStatus::Ok);

    REQUIRE(loaded.snapshot.temp_notes.size() == std::size_t{384});
    for (std::size_t i = 0; i < expected_temp_ids.size(); ++i) {
        CHECK_EQ(loaded.snapshot.temp_notes[i].id, expected_temp_ids[i]);
    }

    REQUIRE(loaded.snapshot.opened_notes.size() == std::size_t{512});
    for (std::size_t i = 0; i < kOpenedCount; ++i) {
        CHECK_EQ(loaded.snapshot.opened_notes[i].id, snap.opened_notes[i].id);
        CHECK_EQ(loaded.snapshot.opened_notes[i].display_path, snap.opened_notes[i].display_path);
    }

    REQUIRE(loaded.snapshot.popouts.size() == std::size_t{512} - pruned_popout_count);
    for (std::size_t i = 0; i < expected_popouts.size(); ++i) {
        CHECK(loaded.snapshot.popouts[i] == expected_popouts[i]);
    }

    CHECK_EQ(loaded.snapshot.active_note_id, kInvalidNoteId);
    CHECK(loaded.snapshot.next_note_id > kMaxSpanId);
    CHECK_EQ(loaded.warnings.size(), kSkipCount + pruned_popout_count + std::size_t{1});
}

TEST(SessionPersistence, SaveSessionFaultSweep_AtomicAcrossAllWriteBoundaries) {
    constexpr std::size_t kTempCount = 64;
    constexpr std::size_t kOpenedCount = 16;

    std::mt19937_64 rng(2025);
    std::vector<NoteId> temp_ids(kTempCount);
    for (std::size_t i = 0; i < kTempCount; ++i) {
        temp_ids[i] = static_cast<NoteId>(i + 1);
    }
    std::shuffle(temp_ids.begin(), temp_ids.end(), rng);

    SessionSnapshot snap;
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = 200;
    snap.active_note_id = temp_ids[0];

    snap.temp_notes.reserve(kTempCount);
    for (std::size_t i = 0; i < kTempCount; ++i) {
        NoteRecord rec;
        rec.id = temp_ids[i];
        rec.kind = NoteKind::Temporary;
        rec.title = "Temp_" + std::to_string(rec.id) + ".md";
        rec.body = "payload-" + std::to_string(rec.id) + ((i % 2 == 0) ? "\r\n" : "\n");
        rec.has_utf8_bom = (i % 3 == 0);
        rec.line_ending = (i % 2 == 0) ? LineEnding::Crlf : LineEnding::Lf;
        snap.temp_notes.push_back(rec);
    }

    snap.opened_notes.reserve(kOpenedCount);
    for (std::size_t i = 0; i < kOpenedCount; ++i) {
        snap.opened_notes.push_back(
            OpenedNoteEntry{static_cast<NoteId>(101 + i), "C:\\Sweep\\Doc_" + std::to_string(i) + ".md"});
    }

    const std::string prior_manifest = "format_version=1\nnext_note_id=1\n";
    MemoryFs baseline;
    baseline.files[std::string(kSessionManifestRelPath)] = prior_manifest;
    for (std::size_t i = 0; i < kTempCount; ++i) {
        const NoteId id = static_cast<NoteId>(i + 1);
        baseline.files[temp_note_rel_path(id)] = "baseline-" + std::to_string(id);
    }

    // Phase A: Exhaustive 65-point Fault Sweep (64 temp writes + manifest write).
    for (std::size_t fail_idx = 0; fail_idx <= kTempCount; ++fail_idx) {
        MemoryFs fs = baseline;
        fs.fail_write_path = (fail_idx < kTempCount)
                                 ? temp_note_rel_path(snap.temp_notes[fail_idx].id)
                                 : std::string(kSessionManifestRelPath);

        const SessionSaveResult res = save_session(fs.make_io(), snap);
        CHECK(!res.ok);
        CHECK(!res.error.empty());
        CHECK_EQ(fs.files[std::string(kSessionManifestRelPath)], prior_manifest);
        REQUIRE(fs.write_log.size() == fail_idx + 1);

        const std::size_t temp_writes = std::min(fail_idx + 1, kTempCount);
        for (std::size_t k = 0; k < temp_writes; ++k) {
            CHECK_EQ(fs.write_log[k], temp_note_rel_path(snap.temp_notes[k].id));
        }

        if (fail_idx < kTempCount) {
            for (std::size_t k = fail_idx + 1; k < kTempCount; ++k) {
                const NoteId untouched_id = snap.temp_notes[k].id;
                CHECK_EQ(fs.files[temp_note_rel_path(untouched_id)],
                         "baseline-" + std::to_string(untouched_id));
            }
        } else {
            CHECK_EQ(fs.write_log.back(), std::string(kSessionManifestRelPath));
        }
    }

    // Phase B: Tail Validation Gate (zero writes when final entry fails validation).
    {
        SessionSnapshot bad_tail_temp = snap;
        bad_tail_temp.temp_notes[kTempCount - 1].body = "bad\xFE" "tail";
        MemoryFs fs_temp;
        const SessionSaveResult res = save_session(fs_temp.make_io(), bad_tail_temp);
        CHECK(!res.ok);
        CHECK(!res.error.empty());
        CHECK(fs_temp.write_log.empty());
    }
    {
        SessionSnapshot bad_tail_opened = snap;
        bad_tail_opened.opened_notes[kOpenedCount - 1].display_path = "C:\\bad\xFF" "tail.md";
        MemoryFs fs_opened;
        const SessionSaveResult res = save_session(fs_opened.make_io(), bad_tail_opened);
        CHECK(!res.ok);
        CHECK(!res.error.empty());
        CHECK(fs_opened.write_log.empty());
    }
}

TEST(SessionPersistence, LargeOpenedPathAliasCluster_CanonicalDedupAndOrderPreserved) {
    constexpr std::size_t kClusterCount = 16;
    constexpr std::size_t kAliasesPerCluster = 16;
    constexpr std::size_t kTotalOpened = kClusterCount * kAliasesPerCluster;

    std::mt19937_64 rng(9001);

    std::vector<NoteId> id_pool(kTotalOpened);
    for (std::size_t i = 0; i < kTotalOpened; ++i) {
        id_pool[i] = static_cast<NoteId>(100 + i * 7);
    }
    std::shuffle(id_pool.begin(), id_pool.end(), rng);

    std::vector<AliasEntry> aliases;
    std::map<NoteId, AliasEntry> alias_by_id;
    aliases.reserve(kTotalOpened);
    std::size_t pool_idx = 0;
    for (std::size_t c = 0; c < kClusterCount; ++c) {
        for (std::size_t a = 0; a < kAliasesPerCluster; ++a) {
            AliasEntry entry{id_pool[pool_idx++], c, make_alias_path(c, a)};
            aliases.push_back(entry);
            alias_by_id[entry.id] = entry;
        }
    }

    std::vector<NoteId> order_a = id_pool;
    std::shuffle(order_a.begin(), order_a.end(), rng);
    std::vector<NoteId> order_b = order_a;
    std::reverse(order_b.begin(), order_b.end());

    std::vector<AliasEntry> winners_a;
    std::unordered_set<std::size_t> seen_clusters_a;
    std::unordered_set<NoteId> winner_ids_a;
    for (NoteId id : order_a) {
        const AliasEntry& entry = alias_by_id[id];
        if (seen_clusters_a.insert(entry.cluster).second) {
            winners_a.push_back(entry);
            winner_ids_a.insert(id);
        }
    }
    REQUIRE(winners_a.size() == kClusterCount);

    std::vector<AliasEntry> winners_b;
    std::unordered_set<std::size_t> seen_clusters_b;
    std::unordered_set<NoteId> winner_ids_b;
    for (NoteId id : order_b) {
        const AliasEntry& entry = alias_by_id[id];
        if (seen_clusters_b.insert(entry.cluster).second) {
            winners_b.push_back(entry);
            winner_ids_b.insert(id);
        }
    }
    REQUIRE(winners_b.size() == kClusterCount);

    // Pop-outs attached to all 16 order_a winners and all 16 order_a losers (winners_b).
    std::vector<NoteId> popout_target_ids;
    popout_target_ids.reserve(kClusterCount * 2);
    for (const AliasEntry& entry : winners_a) {
        popout_target_ids.push_back(entry.id);
    }
    for (const AliasEntry& entry : winners_b) {
        popout_target_ids.push_back(entry.id);
    }
    std::shuffle(popout_target_ids.begin(), popout_target_ids.end(), rng);

    SessionSnapshot base_snap;
    base_snap.format_version = kSessionFormatVersion;
    base_snap.next_note_id = 1;
    base_snap.active_note_id = winners_b[0].id;  // Loser in order_a, winner in order_b.
    base_snap.opened_notes.reserve(kTotalOpened);
    for (const AliasEntry& entry : aliases) {
        base_snap.opened_notes.push_back(OpenedNoteEntry{entry.id, entry.display_path});
    }
    base_snap.popouts.reserve(popout_target_ids.size());
    for (std::size_t i = 0; i < popout_target_ids.size(); ++i) {
        PopOutWindowState po;
        po.note_id = popout_target_ids[i];
        po.layer = layer_for_index(i);
        po.bounds = WindowBounds{
            100 + static_cast<int>(i) * 10,
            120 + static_cast<int>(i) * 8,
            480 + static_cast<int>(i) * 4,
            360 + static_cast<int>(i) * 4,
        };
        po.chapters_collapsed = (i % 2 == 1);
        base_snap.popouts.push_back(po);
    }

    const std::string base_manifest = serialize_manifest(base_snap);
    const std::string manifest_a =
        replace_manifest_line(base_manifest, "opened.order=", "opened.order=" + join_ids(order_a));
    const std::string manifest_b =
        replace_manifest_line(base_manifest, "opened.order=", "opened.order=" + join_ids(order_b));

    std::vector<PopOutWindowState> expected_popouts_a;
    std::vector<PopOutWindowState> expected_popouts_b;
    for (const PopOutWindowState& po : base_snap.popouts) {
        if (winner_ids_a.count(po.note_id) > 0) {
            expected_popouts_a.push_back(po);
        }
        if (winner_ids_b.count(po.note_id) > 0) {
            expected_popouts_b.push_back(po);
        }
    }

    NoteId max_surviving_a_id = 0;
    for (const AliasEntry& entry : winners_a) {
        if (entry.id > max_surviving_a_id) {
            max_surviving_a_id = entry.id;
        }
    }
    NoteId max_surviving_b_id = 0;
    for (const AliasEntry& entry : winners_b) {
        if (entry.id > max_surviving_b_id) {
            max_surviving_b_id = entry.id;
        }
    }

    // Parse A: order_a wins, active_note_id (order_a loser) cleared.
    const ManifestParseResult parsed_a = parse_manifest(manifest_a);
    CHECK_EQ(parsed_a.status, ManifestStatus::Ok);
    REQUIRE(parsed_a.snapshot.opened_notes.size() == kClusterCount);
    for (std::size_t i = 0; i < kClusterCount; ++i) {
        CHECK_EQ(parsed_a.snapshot.opened_notes[i].id, winners_a[i].id);
        CHECK_EQ(parsed_a.snapshot.opened_notes[i].display_path, winners_a[i].display_path);
    }
    REQUIRE(parsed_a.snapshot.popouts.size() == kClusterCount);
    for (std::size_t i = 0; i < kClusterCount; ++i) {
        CHECK(parsed_a.snapshot.popouts[i] == expected_popouts_a[i]);
    }
    CHECK_EQ(parsed_a.snapshot.active_note_id, kInvalidNoteId);
    CHECK_EQ(parsed_a.snapshot.next_note_id, max_surviving_a_id + 1);
    CHECK_EQ(parsed_a.warnings.size(), std::size_t{240} + std::size_t{16} + std::size_t{1});

    const ManifestParseResult parsed_a_repeat = parse_manifest(manifest_a);
    CHECK_EQ(parsed_a_repeat.status, ManifestStatus::Ok);
    CHECK_EQ(serialize_manifest(parsed_a_repeat.snapshot), serialize_manifest(parsed_a.snapshot));

    // Parse B: reversed order_b wins (former order_a losers), active_note_id preserved.
    const ManifestParseResult parsed_b = parse_manifest(manifest_b);
    CHECK_EQ(parsed_b.status, ManifestStatus::Ok);
    REQUIRE(parsed_b.snapshot.opened_notes.size() == kClusterCount);
    for (std::size_t i = 0; i < kClusterCount; ++i) {
        CHECK_EQ(parsed_b.snapshot.opened_notes[i].id, winners_b[i].id);
        CHECK_EQ(parsed_b.snapshot.opened_notes[i].display_path, winners_b[i].display_path);
    }
    REQUIRE(parsed_b.snapshot.popouts.size() == kClusterCount);
    for (std::size_t i = 0; i < kClusterCount; ++i) {
        CHECK(parsed_b.snapshot.popouts[i] == expected_popouts_b[i]);
    }
    CHECK_EQ(parsed_b.snapshot.active_note_id, winners_b[0].id);
    CHECK_EQ(parsed_b.snapshot.next_note_id, max_surviving_b_id + 1);
    CHECK_EQ(parsed_b.warnings.size(), std::size_t{240} + std::size_t{16});
}
