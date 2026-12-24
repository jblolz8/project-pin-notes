#include "TestFramework.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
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
            return files.erase(std::string(rel_path)) > 0;
        };
        return io;
    }
};

}  // namespace

TEST(Md3_ViewerFontPersistence, ConstantsNormalizeStepAndAggregateCompatibility) {
    CHECK_EQ(kDefaultViewerFontSizeDip, 12);
    constexpr std::array<int, 6> kExpectedPresets = {12, 13, 14, 16, 18, 20};
    static_assert(kViewerFontSizePresetsDip.size() == 6u);
    for (std::size_t i = 0; i < kExpectedPresets.size(); ++i) {
        CHECK_EQ(kViewerFontSizePresetsDip[i], kExpectedPresets[i]);
    }

    // Clamp below floor and above ceiling without signed overflow.
    CHECK_EQ(normalize_viewer_font_size_dip(std::numeric_limits<int>::min()), 12);
    CHECK_EQ(normalize_viewer_font_size_dip(-100), 12);
    CHECK_EQ(normalize_viewer_font_size_dip(0), 12);
    CHECK_EQ(normalize_viewer_font_size_dip(11), 12);
    CHECK_EQ(normalize_viewer_font_size_dip(21), 20);
    CHECK_EQ(normalize_viewer_font_size_dip(500), 20);
    CHECK_EQ(normalize_viewer_font_size_dip(std::numeric_limits<int>::max()), 20);

    // Exact presets stay unchanged; midpoints tie-break consistently downward.
    CHECK_EQ(normalize_viewer_font_size_dip(12), 12);
    CHECK_EQ(normalize_viewer_font_size_dip(13), 13);
    CHECK_EQ(normalize_viewer_font_size_dip(14), 14);
    CHECK_EQ(normalize_viewer_font_size_dip(15), 14);
    CHECK_EQ(normalize_viewer_font_size_dip(16), 16);
    CHECK_EQ(normalize_viewer_font_size_dip(17), 16);
    CHECK_EQ(normalize_viewer_font_size_dip(18), 18);
    CHECK_EQ(normalize_viewer_font_size_dip(19), 18);
    CHECK_EQ(normalize_viewer_font_size_dip(20), 20);

    // Single-step ascending across all presets + upper clamp.
    CHECK_EQ(step_viewer_font_size_dip(12, +1), 13);
    CHECK_EQ(step_viewer_font_size_dip(13, +1), 14);
    CHECK_EQ(step_viewer_font_size_dip(14, +1), 16);
    CHECK_EQ(step_viewer_font_size_dip(16, +1), 18);
    CHECK_EQ(step_viewer_font_size_dip(18, +1), 20);
    CHECK_EQ(step_viewer_font_size_dip(20, +1), 20);

    // Single-step descending across all presets + lower clamp.
    CHECK_EQ(step_viewer_font_size_dip(20, -1), 18);
    CHECK_EQ(step_viewer_font_size_dip(18, -1), 16);
    CHECK_EQ(step_viewer_font_size_dip(16, -1), 14);
    CHECK_EQ(step_viewer_font_size_dip(14, -1), 13);
    CHECK_EQ(step_viewer_font_size_dip(13, -1), 12);
    CHECK_EQ(step_viewer_font_size_dip(12, -1), 12);

    // Zero, multi-step, extreme deltas, and unnormalized starting inputs.
    CHECK_EQ(step_viewer_font_size_dip(14, 0), 14);
    CHECK_EQ(step_viewer_font_size_dip(15, 0), 14);
    CHECK_EQ(step_viewer_font_size_dip(15, +1), 16);
    CHECK_EQ(step_viewer_font_size_dip(15, -1), 13);
    CHECK_EQ(step_viewer_font_size_dip(12, +3), 16);
    CHECK_EQ(step_viewer_font_size_dip(20, -3), 14);
    CHECK_EQ(step_viewer_font_size_dip(12, std::numeric_limits<int>::max()), 20);
    CHECK_EQ(step_viewer_font_size_dip(20, std::numeric_limits<int>::min()), 12);

    // Trailing defaulted field preserves existing 7-field SessionSnapshot aggregate initializers.
    const SessionSnapshot snap_7{1u, 2u, 1u, {}, {}, MainWindowState{}, {}};
    CHECK_EQ(snap_7.viewer_font_size_dip, 12);

    const SessionSnapshot snap_8{1u, 2u, 1u, {}, {}, MainWindowState{}, {}, 16};
    CHECK_EQ(snap_8.viewer_font_size_dip, 16);
}

TEST(Md3_ViewerFontPersistence, RoundTripAllPresetsAndCanonicalIdempotency) {
    for (const int preset : kViewerFontSizePresetsDip) {
        MemoryFs fs;
        const SessionIO io = fs.make_io();

        NoteRecord n1{};
        n1.id = 1;
        n1.kind = NoteKind::Temporary;
        n1.title = "Temp 1.md";
        n1.body = "# Hello\r\n";

        SessionSnapshot snap{};
        snap.format_version = kSessionFormatVersion;
        snap.next_note_id = 2;
        snap.active_note_id = 1;
        snap.temp_notes = {n1};
        snap.viewer_font_size_dip = preset;

        const SessionSaveResult saved = save_session(io, snap);
        REQUIRE(saved.ok);

        const std::string& manifest = fs.files[std::string(kSessionManifestRelPath)];
        const std::string expected_line = "viewer.font_size_dip=" + std::to_string(preset) + "\n";
        CHECK(manifest.find(expected_line) != std::string::npos);

        const SessionLoadResult loaded = load_session(io);
        REQUIRE(loaded.status == SessionLoadStatus::Ok);
        CHECK(loaded.warnings.empty());
        CHECK_EQ(loaded.snapshot.viewer_font_size_dip, preset);
        CHECK_EQ(serialize_manifest(loaded.snapshot), manifest);
    }

    // Non-preset/out-of-range snapshot values normalize on serialize_manifest.
    SessionSnapshot raw_snap{};
    raw_snap.format_version = kSessionFormatVersion;
    raw_snap.next_note_id = 1;
    raw_snap.viewer_font_size_dip = 7;
    CHECK(serialize_manifest(raw_snap).find("viewer.font_size_dip=12\n") != std::string::npos);

    raw_snap.viewer_font_size_dip = 15;
    CHECK(serialize_manifest(raw_snap).find("viewer.font_size_dip=14\n") != std::string::npos);

    raw_snap.viewer_font_size_dip = 99;
    CHECK(serialize_manifest(raw_snap).find("viewer.font_size_dip=20\n") != std::string::npos);
}

TEST(Md3_ViewerFontPersistence, LegacyManifestMissingViewerFontSizeDefaultsTo12) {
    const std::string legacy_v1 =
        "format_version=1\n"
        "next_note_id=2\n"
        "active_note_id=1\n"
        "main.visible=true\n"
        "main.layer=normal\n"
        "main.bounds=100,100,960,640\n"
        "main.chapters_collapsed=false\n"
        "main.left_panel_collapsed=false\n"
        "main.left_panel_width=240\n"
        "main.chapters_panel_width=220\n"
        "temp.order=1\n"
        "temp.1.title=Legacy.md\n"
        "opened.order=\n"
        "popout.order=\n";

    const ManifestParseResult parsed = parse_manifest(legacy_v1);
    REQUIRE(parsed.status == ManifestStatus::Ok);
    CHECK(parsed.warnings.empty());
    CHECK_EQ(parsed.snapshot.viewer_font_size_dip, 12);
}

TEST(Md3_ViewerFontPersistence, NormalizationInvalidValuesAndDuplicateKeyWarnings) {
    // 1. Positive out-of-range / non-preset integer values normalize silently (zero warnings).
    for (const auto& [raw_str, expected_dip] : std::array<std::pair<std::string_view, int>, 4>{{
             {"8", 12},
             {"15", 14},
             {"19", 18},
             {"99", 20},
         }}) {
        const std::string manifest =
            "format_version=1\n"
            "next_note_id=2\n"
            "active_note_id=1\n"
            "viewer.font_size_dip=" +
            std::string(raw_str) +
            "\n"
            "temp.order=1\n"
            "temp.1.title=A.md\n";
        const ManifestParseResult parsed = parse_manifest(manifest);
        REQUIRE(parsed.status == ManifestStatus::Ok);
        CHECK(parsed.warnings.empty());
        CHECK_EQ(parsed.snapshot.viewer_font_size_dip, expected_dip);
    }

    // 2. Non-positive, non-numeric, and overflow values warn and keep default 12.
    for (const std::string_view bad : {"0", "-16", "abc", "16px", "999999999999999", ""}) {
        const std::string manifest =
            "format_version=1\n"
            "next_note_id=2\n"
            "active_note_id=1\n"
            "viewer.font_size_dip=" +
            std::string(bad) +
            "\n"
            "temp.order=1\n"
            "temp.1.title=A.md\n";
        const ManifestParseResult parsed = parse_manifest(manifest);
        REQUIRE(parsed.status == ManifestStatus::Ok);
        CHECK_EQ(parsed.warnings.size(), std::size_t{1});
        CHECK_EQ(parsed.snapshot.viewer_font_size_dip, 12);
    }

    // 3. Duplicate viewer.font_size_dip keeps first value and emits diagnostic warning.
    {
        const std::string manifest =
            "format_version=1\n"
            "next_note_id=2\n"
            "active_note_id=1\n"
            "viewer.font_size_dip=18\n"
            "viewer.font_size_dip=14\n"
            "temp.order=1\n"
            "temp.1.title=A.md\n";
        const ManifestParseResult parsed = parse_manifest(manifest);
        REQUIRE(parsed.status == ManifestStatus::Ok);
        CHECK_EQ(parsed.warnings.size(), std::size_t{1});
        CHECK_EQ(parsed.snapshot.viewer_font_size_dip, 18);
    }
}

TEST(Md3_ViewerFontPersistence, ExhaustiveDomainSweepStepInvariantsAndDeterministicSoak) {
    auto is_preset = [](int value) noexcept -> bool {
        for (const int preset : kViewerFontSizePresetsDip) {
            if (value == preset) {
                return true;
            }
        }
        return false;
    };

    // 1. Exhaustive sweep across [-512, 512] and deltas [-16, 16].
    int prev_norm = 0;
    for (int raw = -512; raw <= 512; ++raw) {
        const int norm = normalize_viewer_font_size_dip(raw);
        CHECK(is_preset(norm));
        CHECK_EQ(normalize_viewer_font_size_dip(norm), norm);
        if (raw > -512) {
            CHECK(norm >= prev_norm);
        }
        prev_norm = norm;

        int prev_stepped = 0;
        for (int delta = -16; delta <= 16; ++delta) {
            const int stepped = step_viewer_font_size_dip(raw, delta);
            const int stepped_from_norm = step_viewer_font_size_dip(norm, delta);
            CHECK_EQ(stepped, stepped_from_norm);
            CHECK(stepped >= 12 && stepped <= 20);
            if (delta > -16) {
                CHECK(stepped >= prev_stepped);
            }
            prev_stepped = stepped;
        }
    }

    // Exact downward midpoint tie-breaks.
    CHECK_EQ(normalize_viewer_font_size_dip(15), 14);
    CHECK_EQ(normalize_viewer_font_size_dip(17), 16);
    CHECK_EQ(normalize_viewer_font_size_dip(19), 18);

    // Interior presets invert cleanly under (+1, -1) and (-1, +1).
    constexpr std::array<int, 4> kInteriorPresets = {13, 14, 16, 18};
    for (const int interior_preset : kInteriorPresets) {
        const int up_then_down =
            step_viewer_font_size_dip(step_viewer_font_size_dip(interior_preset, +1), -1);
        const int down_then_up =
            step_viewer_font_size_dip(step_viewer_font_size_dip(interior_preset, -1), +1);
        CHECK_EQ(up_then_down, interior_preset);
        CHECK_EQ(down_then_up, interior_preset);
    }

    // 2. Two independent 1,000-step seeded walks must agree on hash and final manifest.
    auto xorshift32 = [](std::uint32_t& rng_state) noexcept -> std::uint32_t {
        rng_state ^= rng_state << 13;
        rng_state ^= rng_state >> 17;
        rng_state ^= rng_state << 5;
        return rng_state;
    };
    auto fnv1a_mix_int = [](std::uint64_t hash, int val) noexcept -> std::uint64_t {
        const std::uint32_t bits = static_cast<std::uint32_t>(val);
        for (std::uint32_t shift = 0; shift < 32u; shift += 8u) {
            hash ^= static_cast<std::uint64_t>((bits >> shift) & 0xFFu);
            hash *= 1099511628211ULL;
        }
        return hash;
    };

    struct SoakOutcome {
        std::uint64_t hash = 0;
        std::string final_manifest;
    };

    auto run_soak = [&](std::uint32_t seed, SoakOutcome& outcome) {
        std::uint32_t rng = seed;
        int current = kDefaultViewerFontSizeDip;
        std::uint64_t trajectory_hash = 14695981039346656037ULL;
        for (int step = 0; step < 1000; ++step) {
            const int delta = static_cast<int>(xorshift32(rng) % 9u) - 4;
            current = step_viewer_font_size_dip(current, delta);
            trajectory_hash = fnv1a_mix_int(trajectory_hash, current);

            SessionSnapshot snap{};
            snap.format_version = kSessionFormatVersion;
            snap.next_note_id = 1;
            snap.viewer_font_size_dip = current;

            const std::string manifest = serialize_manifest(snap);
            const ManifestParseResult parsed = parse_manifest(manifest);
            REQUIRE(parsed.status == ManifestStatus::Ok);
            CHECK(parsed.warnings.empty());
            CHECK_EQ(parsed.snapshot.viewer_font_size_dip, current);

            if (step == 999) {
                outcome.final_manifest = manifest;
            }
        }
        outcome.hash = trajectory_hash;
    };

    constexpr std::uint32_t kSoakSeed = 0xD357E11Au;
    SoakOutcome run_a;
    SoakOutcome run_b;
    run_soak(kSoakSeed, run_a);
    run_soak(kSoakSeed, run_b);

    REQUIRE(!run_a.final_manifest.empty());
    REQUIRE(!run_b.final_manifest.empty());
    CHECK_EQ(run_a.hash, run_b.hash);
    CHECK_EQ(run_a.final_manifest, run_b.final_manifest);
}

TEST(Md3_ViewerFontPersistence,
     LegacyUpgradeCanonicalRoundTripBoundaryIntegersAndDuplicateStorm) {
    // 1. Legacy format_version=1 upgrade round-trip (missing viewer.font_size_dip).
    {
        MemoryFs fs;
        const std::string legacy_v1 =
            "format_version=1\n"
            "next_note_id=2\n"
            "active_note_id=1\n"
            "main.visible=true\n"
            "main.layer=normal\n"
            "main.bounds=100,100,960,640\n"
            "main.chapters_collapsed=false\n"
            "main.left_panel_collapsed=false\n"
            "main.left_panel_width=240\n"
            "main.chapters_panel_width=220\n"
            "temp.order=1\n"
            "temp.1.title=Legacy.md\n"
            "opened.order=\n"
            "popout.order=\n";
        fs.files[std::string(kSessionManifestRelPath)] = legacy_v1;
        fs.files["temp/1.md"] = "# Legacy\r\n";

        const SessionIO io = fs.make_io();

        const SessionLoadResult loaded1 = load_session(io);
        REQUIRE(loaded1.status == SessionLoadStatus::Ok);
        CHECK(loaded1.warnings.empty());
        CHECK_EQ(loaded1.snapshot.viewer_font_size_dip, 12);

        const SessionSaveResult saved1 = save_session(io, loaded1.snapshot);
        REQUIRE(saved1.ok);
        const std::string manifest1 = fs.files.at(std::string(kSessionManifestRelPath));
        CHECK(manifest1.find("viewer.font_size_dip=12\n") != std::string::npos);

        const SessionLoadResult loaded2 = load_session(io);
        REQUIRE(loaded2.status == SessionLoadStatus::Ok);
        CHECK(loaded2.warnings.empty());
        CHECK_EQ(loaded2.snapshot.viewer_font_size_dip, 12);

        const SessionSaveResult saved2 = save_session(io, loaded2.snapshot);
        REQUIRE(saved2.ok);
        const std::string manifest2 = fs.files.at(std::string(kSessionManifestRelPath));
        CHECK_EQ(manifest2, manifest1);
    }

    // 2. Boundary integer strings under format_version=1.
    {
        static_assert(std::numeric_limits<int>::max() == 2147483647);

        struct BoundaryCase {
            std::string_view raw;
            int expected_dip;
        };
        constexpr std::array<BoundaryCase, 6> kBoundaryCases = {{
            {"1", 12},
            {"15", 14},
            {"17", 16},
            {"19", 18},
            {"21", 20},
            {"2147483647", 20},
        }};
        for (const BoundaryCase& tc : kBoundaryCases) {
            const std::string boundary_manifest =
                "format_version=1\n"
                "next_note_id=2\n"
                "active_note_id=1\n"
                "viewer.font_size_dip=" +
                std::string(tc.raw) +
                "\n"
                "temp.order=1\n"
                "temp.1.title=A.md\n";
            const ManifestParseResult parsed_boundary = parse_manifest(boundary_manifest);
            REQUIRE(parsed_boundary.status == ManifestStatus::Ok);
            CHECK(parsed_boundary.warnings.empty());
            CHECK_EQ(parsed_boundary.snapshot.viewer_font_size_dip, tc.expected_dip);
        }

        const std::string overflow_manifest =
            "format_version=1\n"
            "next_note_id=2\n"
            "active_note_id=1\n"
            "viewer.font_size_dip=2147483648\n"
            "temp.order=1\n"
            "temp.1.title=A.md\n";
        const ManifestParseResult parsed_overflow = parse_manifest(overflow_manifest);
        REQUIRE(parsed_overflow.status == ManifestStatus::Ok);
        CHECK_EQ(parsed_overflow.warnings.size(), std::size_t{1});
        CHECK_EQ(parsed_overflow.snapshot.viewer_font_size_dip, 12);
    }

    // 3. 500-line duplicate viewer.font_size_dip key storm.
    {
        auto xorshift32 = [](std::uint32_t& rng_state) noexcept -> std::uint32_t {
            rng_state ^= rng_state << 13;
            rng_state ^= rng_state >> 17;
            rng_state ^= rng_state << 5;
            return rng_state;
        };
        constexpr std::array<int, 12> kStormValues = {1, 8, 12, 13, 14, 15, 16, 17, 18, 19, 20, 99};

        std::uint32_t rng = 0xD357E11Au;
        std::string storm;
        storm.reserve(16384);
        storm.append(
            "format_version=1\n"
            "next_note_id=2\n"
            "active_note_id=1\n"
            "viewer.font_size_dip=16\n");
        for (int i = 0; i < 499; ++i) {
            const int storm_val = kStormValues[xorshift32(rng) % kStormValues.size()];
            storm.append("viewer.font_size_dip=");
            storm.append(std::to_string(storm_val));
            storm.push_back('\n');
        }
        storm.append(
            "temp.order=1\n"
            "temp.1.title=Storm.md\n");

        const ManifestParseResult parsed_storm_1 = parse_manifest(storm);
        REQUIRE(parsed_storm_1.status == ManifestStatus::Ok);
        CHECK_EQ(parsed_storm_1.snapshot.viewer_font_size_dip, 16);
        CHECK_EQ(parsed_storm_1.warnings.size(), std::size_t{499});

        const ManifestParseResult parsed_storm_2 = parse_manifest(storm);
        REQUIRE(parsed_storm_2.status == ManifestStatus::Ok);
        CHECK_EQ(parsed_storm_2.snapshot.viewer_font_size_dip, 16);
        CHECK_EQ(parsed_storm_2.warnings.size(), std::size_t{499});

        const std::string reserialized = serialize_manifest(parsed_storm_1.snapshot);
        auto count_substring = [](std::string_view haystack,
                                  std::string_view needle) noexcept -> std::size_t {
            std::size_t count = 0;
            std::size_t pos = 0;
            while ((pos = haystack.find(needle, pos)) != std::string_view::npos) {
                ++count;
                pos += needle.size();
            }
            return count;
        };
        CHECK_EQ(count_substring(reserialized, "viewer.font_size_dip=16\n"), std::size_t{1});
        CHECK_EQ(count_substring(reserialized, "viewer.font_size_dip="), std::size_t{1});
        CHECK_EQ(serialize_manifest(parsed_storm_2.snapshot), reserialized);
    }
}
