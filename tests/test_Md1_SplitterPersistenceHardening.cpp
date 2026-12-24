#include "TestFramework.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"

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
#include <utility>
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
            return files.erase(std::string(rel_path)) > 0;
        };
        return io;
    }
};

std::string build_single_popout_width_manifest(std::string_view token) {
    std::string manifest;
    manifest.reserve(256 + token.size() * 3);
    manifest.append(
        "format_version=1\n"
        "next_note_id=2\n"
        "active_note_id=1\n"
        "main.left_panel_width=");
    manifest.append(token);
    manifest.append("\nmain.chapters_panel_width=");
    manifest.append(token);
    manifest.append(
        "\n"
        "temp.order=1\n"
        "temp.1.title=A.md\n"
        "popout.order=1\n"
        "popout.1.chapters_panel_width=");
    manifest.append(token);
    manifest.push_back('\n');
    return manifest;
}

bool warnings_contain(const std::vector<std::string>& warnings, std::string_view needle) {
    for (const std::string& warning : warnings) {
        if (warning.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::vector<std::string> split_manifest_lines(std::string_view text) {
    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) {
            lines.emplace_back(text.substr(pos));
            break;
        }
        std::string_view line = text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        lines.emplace_back(line);
        pos = nl + 1;
    }
    return lines;
}

SessionSnapshot build_soak_snapshot(std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<int> width_dist(100, 460);

    const std::array<int, 12> boundary_widths = {
        std::numeric_limits<int>::min(),
        -1,
        0,
        1,
        139,
        140,
        141,
        220,
        379,
        380,
        381,
        std::numeric_limits<int>::max(),
    };

    SessionSnapshot snap{};
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = 513;
    snap.active_note_id = 1;
    snap.main_window.left_panel_width_dip = -999;
    snap.main_window.chapters_panel_width_dip = 999;

    snap.temp_notes.reserve(256);
    for (NoteId id = 1; id <= 256; ++id) {
        NoteRecord rec{};
        rec.id = id;
        rec.kind = NoteKind::Temporary;
        rec.title = "Temp_" + std::to_string(id) + ".md";
        snap.temp_notes.push_back(std::move(rec));
    }

    snap.opened_notes.reserve(256);
    for (NoteId id = 257; id <= 512; ++id) {
        OpenedNoteEntry entry{};
        entry.id = id;
        entry.display_path = "C:\\Notes\\Note_" + std::to_string(id) + ".md";
        snap.opened_notes.push_back(std::move(entry));
    }

    snap.popouts.reserve(512);
    for (NoteId id = 1; id <= 512; ++id) {
        const std::size_t slot = static_cast<std::size_t>(id - 1) % (boundary_widths.size() + 1);
        const int width =
            (slot < boundary_widths.size()) ? boundary_widths[slot] : width_dist(rng);
        snap.popouts.push_back(
            PopOutWindowState{id, LayerMode::Normal, WindowBounds{160, 160, 520, 480}, false, width});
    }

    return snap;
}

}  // namespace

TEST(Md1_SplitterPersistenceHardening, NumericExtremesMalformedTokensAndInvalidFirstDuplicates) {
    // 1. Valid extreme (INT_MAX) and leading-zero decimal tokens parse with zero warnings.
    {
        const ManifestParseResult max_parsed =
            parse_manifest(build_single_popout_width_manifest("2147483647"));
        REQUIRE(max_parsed.status == ManifestStatus::Ok);
        CHECK(max_parsed.warnings.empty());
        CHECK_EQ(max_parsed.snapshot.main_window.left_panel_width_dip, kMaxLeftPanelWidthDip);
        CHECK_EQ(max_parsed.snapshot.main_window.chapters_panel_width_dip,
                 kMaxChaptersPanelWidthDip);
        REQUIRE(max_parsed.snapshot.popouts.size() == std::size_t{1});
        CHECK_EQ(max_parsed.snapshot.popouts[0].chapters_panel_width_dip,
                 kMaxChaptersPanelWidthDip);

        const ManifestParseResult leading_zero_parsed =
            parse_manifest(build_single_popout_width_manifest("0140"));
        REQUIRE(leading_zero_parsed.status == ManifestStatus::Ok);
        CHECK(leading_zero_parsed.warnings.empty());
        CHECK_EQ(leading_zero_parsed.snapshot.main_window.left_panel_width_dip, 140);
        CHECK_EQ(leading_zero_parsed.snapshot.main_window.chapters_panel_width_dip, 140);
        REQUIRE(leading_zero_parsed.snapshot.popouts.size() == std::size_t{1});
        CHECK_EQ(leading_zero_parsed.snapshot.popouts[0].chapters_panel_width_dip, 140);
    }

    // 2. Strict malformed/overflow syntax tokens reject all three keys and preserve defaults.
    {
        const std::array<std::string, 9> malformed_tokens = {
            std::string(""),
            std::string("2147483648"),
            std::string("-2147483648"),
            std::string("18446744073709551616"),
            std::string("+240"),
            std::string(" 240"),
            std::string("240 "),
            std::string("240.5"),
            std::string("240\0extra", 9),
        };

        for (const std::string& token : malformed_tokens) {
            const ManifestParseResult parsed =
                parse_manifest(build_single_popout_width_manifest(token));
            REQUIRE(parsed.status == ManifestStatus::Ok);
            CHECK_EQ(parsed.warnings.size(), std::size_t{3});
            CHECK_EQ(parsed.snapshot.main_window.left_panel_width_dip, kDefaultLeftPanelWidthDip);
            CHECK_EQ(parsed.snapshot.main_window.chapters_panel_width_dip,
                     kDefaultChaptersPanelWidthDip);
            REQUIRE(parsed.snapshot.popouts.size() == std::size_t{1});
            CHECK_EQ(parsed.snapshot.popouts[0].chapters_panel_width_dip,
                     kDefaultChaptersPanelWidthDip);
        }
    }

    // 3. Invalid-first duplicate keys latch seen_* on the first occurrence and keep defaults.
    {
        const std::string manifest =
            "format_version=1\n"
            "next_note_id=2\n"
            "active_note_id=1\n"
            "main.left_panel_width=0\n"
            "main.left_panel_width=300\n"
            "main.chapters_panel_width=-5\n"
            "main.chapters_panel_width=280\n"
            "temp.order=1\n"
            "temp.1.title=A.md\n"
            "popout.order=1\n"
            "popout.1.chapters_panel_width=abc\n"
            "popout.1.chapters_panel_width=310\n";

        const ManifestParseResult parsed = parse_manifest(manifest);
        REQUIRE(parsed.status == ManifestStatus::Ok);
        CHECK_EQ(parsed.warnings.size(), std::size_t{6});
        CHECK_EQ(parsed.snapshot.main_window.left_panel_width_dip, kDefaultLeftPanelWidthDip);
        CHECK_EQ(parsed.snapshot.main_window.chapters_panel_width_dip,
                 kDefaultChaptersPanelWidthDip);
        REQUIRE(parsed.snapshot.popouts.size() == std::size_t{1});
        CHECK_EQ(parsed.snapshot.popouts[0].chapters_panel_width_dip,
                 kDefaultChaptersPanelWidthDip);
    }

    // 4. Extreme save_session -> load_session clamping round-trip.
    {
        MemoryFs fs;
        const SessionIO io = fs.make_io();

        NoteRecord note{};
        note.id = 1;
        note.kind = NoteKind::Temporary;
        note.title = "A.md";
        note.body = "# A\r\n";

        SessionSnapshot snap{};
        snap.format_version = kSessionFormatVersion;
        snap.next_note_id = 2;
        snap.active_note_id = 1;
        snap.main_window.left_panel_width_dip = std::numeric_limits<int>::min();
        snap.main_window.chapters_panel_width_dip = std::numeric_limits<int>::max();
        snap.temp_notes = {note};
        snap.popouts = {
            PopOutWindowState{1, LayerMode::Normal, WindowBounds{160, 160, 520, 480}, false, 0},
        };

        const SessionSaveResult saved = save_session(io, snap);
        REQUIRE(saved.ok);

        const SessionLoadResult loaded = load_session(io);
        REQUIRE(loaded.status == SessionLoadStatus::Ok);
        CHECK(loaded.warnings.empty());
        CHECK_EQ(loaded.snapshot.main_window.left_panel_width_dip, 140);
        CHECK_EQ(loaded.snapshot.main_window.chapters_panel_width_dip, 380);
        REQUIRE(loaded.snapshot.popouts.size() == std::size_t{1});
        CHECK_EQ(loaded.snapshot.popouts[0].chapters_panel_width_dip, 140);
        CHECK_EQ(serialize_manifest(loaded.snapshot),
                 fs.files[std::string(kSessionManifestRelPath)]);
    }
}

TEST(Md1_SplitterPersistenceHardening,
     OrphanMalformedIdAndMissingTempPopOutsPruneCleanlyWithoutResurrection) {
    // Arrange: only temp/1.md exists; temp/2.md is intentionally absent.
    MemoryFs fs;
    const SessionIO io = fs.make_io();
    const std::string manifest_key(kSessionManifestRelPath);
    fs.files["temp/1.md"] = "# One\r\n";
    fs.files[manifest_key] =
        "format_version=1\n"
        "next_note_id=5\n"
        "active_note_id=1\n"
        "main.chapters_panel_width=255\n"
        "temp.order=1,2\n"
        "temp.1.title=Alive.md\n"
        "temp.2.title=Missing.md\n"
        "popout.order=1,2,99\n"
        "popout.1.chapters_panel_width=295\n"
        "popout.2.chapters_panel_width=335\n"
        "popout.99.chapters_panel_width=310\n"
        "popout.88.chapters_panel_width=290\n"
        "popout.0.chapters_panel_width=300\n"
        "popout.18446744073709551616.chapters_panel_width=300\n";

    // Act 1: initial load prunes orphan, malformed-id, and missing-temp pop-outs.
    const SessionLoadResult loaded = load_session(io);

    // Assert 1: diagnostics emitted and only note 1 + its defaulted pop-out survive.
    REQUIRE(loaded.status == SessionLoadStatus::Ok);
    CHECK(warnings_contain(loaded.warnings, "99"));
    CHECK(warnings_contain(loaded.warnings, "88"));
    CHECK(warnings_contain(loaded.warnings, "temp/2.md"));
    CHECK(warnings_contain(loaded.warnings, "popout.0."));
    CHECK(warnings_contain(loaded.warnings, "18446744073709551616"));

    REQUIRE(loaded.snapshot.temp_notes.size() == std::size_t{1});
    CHECK_EQ(loaded.snapshot.temp_notes[0].id, NoteId{1});
    CHECK_EQ(loaded.snapshot.main_window.left_panel_width_dip, kDefaultLeftPanelWidthDip);
    CHECK_EQ(loaded.snapshot.main_window.chapters_panel_width_dip, 255);

    const WindowBounds default_popout_bounds{160, 160, 520, 480};
    REQUIRE(loaded.snapshot.popouts.size() == std::size_t{1});
    CHECK_EQ(loaded.snapshot.popouts[0].note_id, NoteId{1});
    CHECK(loaded.snapshot.popouts[0].layer == LayerMode::Normal);
    CHECK(loaded.snapshot.popouts[0].bounds == default_popout_bounds);
    CHECK_EQ(loaded.snapshot.popouts[0].chapters_collapsed, false);
    CHECK_EQ(loaded.snapshot.popouts[0].chapters_panel_width_dip, 295);

    // Act 2 & Assert 2: re-saving strips all pruned/orphan/invalid keys.
    const SessionSaveResult saved = save_session(io, loaded.snapshot);
    REQUIRE(saved.ok);
    const std::string saved_manifest = fs.files[manifest_key];
    CHECK(saved_manifest.find("popout.2.") == std::string::npos);
    CHECK(saved_manifest.find("popout.88.") == std::string::npos);
    CHECK(saved_manifest.find("popout.99.") == std::string::npos);
    CHECK(saved_manifest.find("popout.0.") == std::string::npos);
    CHECK(saved_manifest.find("popout.18446744073709551616.") == std::string::npos);
    CHECK(saved_manifest.find("popout.1.chapters_panel_width=295\n") != std::string::npos);
    CHECK(saved_manifest.find("main.chapters_panel_width=255\n") != std::string::npos);

    // Act 3 & Assert 3: second reload is warning-free and canonically idempotent.
    const SessionLoadResult reloaded = load_session(io);
    REQUIRE(reloaded.status == SessionLoadStatus::Ok);
    CHECK(reloaded.warnings.empty());
    CHECK_EQ(serialize_manifest(reloaded.snapshot), saved_manifest);

    // Act 4 & Assert 4: recycled id 2 without a pop-out does not resurrect pruned width 335.
    SessionSnapshot with_recycled = reloaded.snapshot;
    NoteRecord recycled{};
    recycled.id = 2;
    recycled.kind = NoteKind::Temporary;
    recycled.title = "Fresh.md";
    recycled.body = "# Fresh\r\n";
    with_recycled.temp_notes.push_back(std::move(recycled));

    const SessionSaveResult saved_recycled = save_session(io, with_recycled);
    REQUIRE(saved_recycled.ok);
    const SessionLoadResult loaded_recycled = load_session(io);
    REQUIRE(loaded_recycled.status == SessionLoadStatus::Ok);
    CHECK(loaded_recycled.warnings.empty());
    REQUIRE(loaded_recycled.snapshot.temp_notes.size() == std::size_t{2});
    REQUIRE(loaded_recycled.snapshot.popouts.size() == std::size_t{1});
    CHECK_EQ(loaded_recycled.snapshot.popouts[0].note_id, NoteId{1});
    CHECK_EQ(loaded_recycled.snapshot.popouts[0].chapters_panel_width_dip, 295);
}

TEST(Md1_SplitterPersistenceHardening, ShuffledHighVolumeWidthsAndClampFixedPointSoak) {
    // Arrange: 256 temp + 256 opened notes + 512 pop-outs with boundary and uniform widths.
    const SessionSnapshot snap = build_soak_snapshot(1337);
    const std::string canonical_1 = serialize_manifest(snap);

    // Phase A: 20 shuffled round-trips with alternating CRLF/LF and BOM on even cycles.
    const std::vector<std::string> base_lines = split_manifest_lines(canonical_1);
    std::mt19937_64 shuffle_rng(1337);
    for (int cycle = 0; cycle < 20; ++cycle) {
        std::vector<std::string> shuffled = base_lines;
        std::shuffle(shuffled.begin(), shuffled.end(), shuffle_rng);

        const std::string_view eol =
            (cycle % 2 == 0) ? std::string_view{"\r\n"} : std::string_view{"\n"};
        std::string payload;
        payload.reserve(canonical_1.size() + shuffled.size() + 3);
        if (cycle % 2 == 0) {
            payload.append("\xEF\xBB\xBF", 3);
        }
        for (const std::string& line : shuffled) {
            payload.append(line);
            payload.append(eol);
        }

        const ManifestParseResult parsed_cycle = parse_manifest(payload);
        REQUIRE(parsed_cycle.status == ManifestStatus::Ok);
        CHECK(parsed_cycle.warnings.empty());
        CHECK_EQ(parsed_cycle.snapshot.main_window.left_panel_width_dip, kMinLeftPanelWidthDip);
        CHECK_EQ(parsed_cycle.snapshot.main_window.chapters_panel_width_dip,
                 kMaxChaptersPanelWidthDip);
        REQUIRE(parsed_cycle.snapshot.popouts.size() == std::size_t{512});
        for (const PopOutWindowState& popout : parsed_cycle.snapshot.popouts) {
            CHECK(popout.chapters_panel_width_dip >= kMinChaptersPanelWidthDip);
            CHECK(popout.chapters_panel_width_dip <= kMaxChaptersPanelWidthDip);
        }
        CHECK_EQ(serialize_manifest(parsed_cycle.snapshot), canonical_1);
    }

    const SessionSnapshot snap2 = build_soak_snapshot(1337);
    CHECK_EQ(serialize_manifest(snap2), canonical_1);

    // Phase B: append 64 orphan pop-out width lines and 64 duplicate width lines.
    std::string polluted = canonical_1;
    for (NoteId offset = 0; offset < 64; ++offset) {
        polluted.append("popout.");
        polluted.append(std::to_string(NoteId{1000} + offset));
        polluted.append(".chapters_panel_width=260\n");
    }
    for (NoteId offset = 0; offset < 64; ++offset) {
        polluted.append("popout.");
        polluted.append(std::to_string(NoteId{1} + offset));
        polluted.append(".chapters_panel_width=377\n");
    }

    const ManifestParseResult parsed_polluted = parse_manifest(polluted);
    REQUIRE(parsed_polluted.status == ManifestStatus::Ok);
    REQUIRE(parsed_polluted.snapshot.popouts.size() == std::size_t{512});
    CHECK_EQ(serialize_manifest(parsed_polluted.snapshot), canonical_1);

    // 64 duplicate width warnings + 64 unlisted-in-popout.order warnings + 64 dropped-orphan warnings.
    std::size_t dup_warnings = 0;
    std::size_t order_warnings = 0;
    std::size_t orphan_warnings = 0;
    for (const std::string& w : parsed_polluted.warnings) {
        if (w.find("duplicate popout chapters_panel_width") != std::string::npos) {
            ++dup_warnings;
        } else if (w.find("missing from popout.order") != std::string::npos) {
            ++order_warnings;
        } else if (w.find("Dropping orphaned pop-out window") != std::string::npos) {
            ++orphan_warnings;
        }
    }
    CHECK_EQ(dup_warnings, std::size_t{64});
    CHECK_EQ(order_warnings, std::size_t{64});
    CHECK_EQ(orphan_warnings, std::size_t{64});
    CHECK_EQ(parsed_polluted.warnings.size(), std::size_t{192});
}
