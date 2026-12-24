#include "TestFramework.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"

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

TEST(Md1_SplitterPersistence, ConstantsClampingAndAggregateCompatibility) {
    CHECK_EQ(kDefaultLeftPanelWidthDip, 240);
    CHECK_EQ(kMinLeftPanelWidthDip, 140);
    CHECK_EQ(kMaxLeftPanelWidthDip, 420);
    CHECK_EQ(kDefaultChaptersPanelWidthDip, 220);
    CHECK_EQ(kMinChaptersPanelWidthDip, 140);
    CHECK_EQ(kMaxChaptersPanelWidthDip, 380);

    CHECK_EQ(clamp_left_panel_width_dip(std::numeric_limits<int>::min()), 140);
    CHECK_EQ(clamp_left_panel_width_dip(-50), 140);
    CHECK_EQ(clamp_left_panel_width_dip(0), 140);
    CHECK_EQ(clamp_left_panel_width_dip(139), 140);
    CHECK_EQ(clamp_left_panel_width_dip(140), 140);
    CHECK_EQ(clamp_left_panel_width_dip(240), 240);
    CHECK_EQ(clamp_left_panel_width_dip(420), 420);
    CHECK_EQ(clamp_left_panel_width_dip(421), 420);
    CHECK_EQ(clamp_left_panel_width_dip(std::numeric_limits<int>::max()), 420);

    CHECK_EQ(clamp_chapters_panel_width_dip(std::numeric_limits<int>::min()), 140);
    CHECK_EQ(clamp_chapters_panel_width_dip(-10), 140);
    CHECK_EQ(clamp_chapters_panel_width_dip(139), 140);
    CHECK_EQ(clamp_chapters_panel_width_dip(140), 140);
    CHECK_EQ(clamp_chapters_panel_width_dip(220), 220);
    CHECK_EQ(clamp_chapters_panel_width_dip(380), 380);
    CHECK_EQ(clamp_chapters_panel_width_dip(381), 380);
    CHECK_EQ(clamp_chapters_panel_width_dip(std::numeric_limits<int>::max()), 380);

    // Trailing defaulted fields keep all existing aggregate initializers compiling untouched.
    const MainWindowState main_4{false, LayerMode::AlwaysOnTop, WindowBounds{10, 20, 800, 600},
                                 true};
    CHECK_EQ(main_4.left_panel_collapsed, false);
    CHECK_EQ(main_4.left_panel_width_dip, 240);
    CHECK_EQ(main_4.chapters_panel_width_dip, 220);

    const MainWindowState main_5{false, LayerMode::AlwaysOnTop, WindowBounds{10, 20, 800, 600},
                                 true, true};
    CHECK_EQ(main_5.left_panel_collapsed, true);
    CHECK_EQ(main_5.left_panel_width_dip, 240);
    CHECK_EQ(main_5.chapters_panel_width_dip, 220);

    const MainWindowState main_full{false, LayerMode::AlwaysOnTop, WindowBounds{10, 20, 800, 600},
                                    true, true, 310, 275};
    CHECK_EQ(main_full.left_panel_width_dip, 310);
    CHECK_EQ(main_full.chapters_panel_width_dip, 275);
    CHECK(!(main_5 == main_full));

    const PopOutWindowState pop_4{1, LayerMode::DesktopPinned, WindowBounds{50, 60, 500, 400},
                                  false};
    CHECK_EQ(pop_4.chapters_panel_width_dip, 220);

    const PopOutWindowState pop_full{1, LayerMode::DesktopPinned, WindowBounds{50, 60, 500, 400},
                                     false, 290};
    CHECK_EQ(pop_full.chapters_panel_width_dip, 290);
    CHECK(!(pop_4 == pop_full));
}

TEST(Md1_SplitterPersistence, RoundTripMainAndPopOutWidthsCanonicalIdempotency) {
    MemoryFs fs;
    const SessionIO io = fs.make_io();

    NoteRecord n1{};
    n1.id = 1;
    n1.kind = NoteKind::Temporary;
    n1.title = "Temp 1.md";
    n1.body = "# One\r\n";

    NoteRecord n2{};
    n2.id = 2;
    n2.kind = NoteKind::Temporary;
    n2.title = "Temp 2.md";
    n2.body = "# Two\r\n";

    SessionSnapshot snap{};
    snap.format_version = kSessionFormatVersion;
    snap.next_note_id = 3;
    snap.active_note_id = 1;
    snap.main_window.left_panel_width_dip = 310;
    snap.main_window.chapters_panel_width_dip = 275;
    snap.temp_notes = {n1, n2};
    snap.popouts = {
        PopOutWindowState{1, LayerMode::Normal, WindowBounds{100, 100, 600, 450}, false, 185},
        PopOutWindowState{2, LayerMode::AlwaysOnTop, WindowBounds{200, 150, 700, 500}, true, 350},
    };

    const SessionSaveResult saved = save_session(io, snap);
    REQUIRE(saved.ok);

    const std::string& manifest = fs.files[std::string(kSessionManifestRelPath)];
    CHECK(manifest.find("main.left_panel_width=310\n") != std::string::npos);
    CHECK(manifest.find("main.chapters_panel_width=275\n") != std::string::npos);
    CHECK(manifest.find("popout.1.chapters_panel_width=185\n") != std::string::npos);
    CHECK(manifest.find("popout.2.chapters_panel_width=350\n") != std::string::npos);

    const SessionLoadResult loaded = load_session(io);
    REQUIRE(loaded.status == SessionLoadStatus::Ok);
    CHECK(loaded.warnings.empty());
    CHECK_EQ(loaded.snapshot.main_window.left_panel_width_dip, 310);
    CHECK_EQ(loaded.snapshot.main_window.chapters_panel_width_dip, 275);
    REQUIRE(loaded.snapshot.popouts.size() == std::size_t{2});
    CHECK_EQ(loaded.snapshot.popouts[0].chapters_panel_width_dip, 185);
    CHECK_EQ(loaded.snapshot.popouts[1].chapters_panel_width_dip, 350);
    CHECK(loaded.snapshot.main_window == snap.main_window);
    CHECK(loaded.snapshot.popouts[0] == snap.popouts[0]);
    CHECK(loaded.snapshot.popouts[1] == snap.popouts[1]);

    // Canonical idempotency.
    CHECK_EQ(serialize_manifest(loaded.snapshot), manifest);

    // Out-of-range snapshot values clamp on serialize_manifest.
    SessionSnapshot extreme = snap;
    extreme.main_window.left_panel_width_dip = 50;
    extreme.main_window.chapters_panel_width_dip = 999;
    extreme.popouts[0].chapters_panel_width_dip = -40;
    extreme.popouts[1].chapters_panel_width_dip = 800;
    const std::string clamped_manifest = serialize_manifest(extreme);
    CHECK(clamped_manifest.find("main.left_panel_width=140\n") != std::string::npos);
    CHECK(clamped_manifest.find("main.chapters_panel_width=380\n") != std::string::npos);
    CHECK(clamped_manifest.find("popout.1.chapters_panel_width=140\n") != std::string::npos);
    CHECK(clamped_manifest.find("popout.2.chapters_panel_width=380\n") != std::string::npos);
}

TEST(Md1_SplitterPersistence, BackwardCompatibilityMissingWidthKeysDefaultCleanly) {
    const std::string legacy_v1 =
        "format_version=1\n"
        "next_note_id=3\n"
        "active_note_id=1\n"
        "main.visible=true\n"
        "main.layer=normal\n"
        "main.bounds=100,100,960,640\n"
        "main.chapters_collapsed=false\n"
        "main.left_panel_collapsed=false\n"
        "temp.order=1\n"
        "temp.1.title=Legacy.md\n"
        "opened.order=\n"
        "popout.order=1\n"
        "popout.1.layer=normal\n"
        "popout.1.bounds=160,160,520,480\n"
        "popout.1.chapters_collapsed=false\n";

    const ManifestParseResult parsed = parse_manifest(legacy_v1);
    REQUIRE(parsed.status == ManifestStatus::Ok);
    CHECK(parsed.warnings.empty());
    CHECK_EQ(parsed.snapshot.main_window.left_panel_width_dip, 240);
    CHECK_EQ(parsed.snapshot.main_window.chapters_panel_width_dip, 220);
    REQUIRE(parsed.snapshot.popouts.size() == std::size_t{1});
    CHECK_EQ(parsed.snapshot.popouts[0].chapters_panel_width_dip, 220);
}

TEST(Md1_SplitterPersistence, OutOfRangeClampingAndInvalidOrDuplicateKeyWarnings) {
    // 1. Out-of-range valid positive integers clamp silently (zero warnings).
    {
        const std::string manifest =
            "format_version=1\n"
            "next_note_id=3\n"
            "active_note_id=1\n"
            "main.left_panel_width=80\n"
            "main.chapters_panel_width=999\n"
            "temp.order=1,2\n"
            "temp.1.title=A.md\n"
            "temp.2.title=B.md\n"
            "popout.order=1,2\n"
            "popout.1.chapters_panel_width=1\n"
            "popout.2.chapters_panel_width=5000\n";

        const ManifestParseResult parsed = parse_manifest(manifest);
        REQUIRE(parsed.status == ManifestStatus::Ok);
        CHECK(parsed.warnings.empty());
        CHECK_EQ(parsed.snapshot.main_window.left_panel_width_dip, 140);
        CHECK_EQ(parsed.snapshot.main_window.chapters_panel_width_dip, 380);
        REQUIRE(parsed.snapshot.popouts.size() == std::size_t{2});
        CHECK_EQ(parsed.snapshot.popouts[0].chapters_panel_width_dip, 140);
        CHECK_EQ(parsed.snapshot.popouts[1].chapters_panel_width_dip, 380);
    }

    // 2. Non-positive, non-numeric, and overflow values log diagnostic warnings and keep defaults.
    {
        const std::string manifest =
            "format_version=1\n"
            "next_note_id=4\n"
            "active_note_id=1\n"
            "main.left_panel_width=0\n"
            "main.chapters_panel_width=-200\n"
            "temp.order=1,2,3\n"
            "temp.1.title=A.md\n"
            "temp.2.title=B.md\n"
            "temp.3.title=C.md\n"
            "popout.order=1,2,3\n"
            "popout.1.chapters_panel_width=abc\n"
            "popout.2.chapters_panel_width=250px\n"
            "popout.3.chapters_panel_width=999999999999999\n";

        const ManifestParseResult parsed = parse_manifest(manifest);
        REQUIRE(parsed.status == ManifestStatus::Ok);
        CHECK_EQ(parsed.warnings.size(), std::size_t{5});
        CHECK_EQ(parsed.snapshot.main_window.left_panel_width_dip, 240);
        CHECK_EQ(parsed.snapshot.main_window.chapters_panel_width_dip, 220);
        REQUIRE(parsed.snapshot.popouts.size() == std::size_t{3});
        CHECK_EQ(parsed.snapshot.popouts[0].chapters_panel_width_dip, 220);
        CHECK_EQ(parsed.snapshot.popouts[1].chapters_panel_width_dip, 220);
        CHECK_EQ(parsed.snapshot.popouts[2].chapters_panel_width_dip, 220);
    }

    // 3. Duplicate keys keep first value and emit diagnostic warnings.
    {
        const std::string manifest =
            "format_version=1\n"
            "next_note_id=2\n"
            "active_note_id=1\n"
            "main.left_panel_width=300\n"
            "main.left_panel_width=180\n"
            "main.chapters_panel_width=260\n"
            "main.chapters_panel_width=190\n"
            "temp.order=1\n"
            "temp.1.title=A.md\n"
            "popout.order=1\n"
            "popout.1.chapters_panel_width=195\n"
            "popout.1.chapters_panel_width=330\n";

        const ManifestParseResult parsed = parse_manifest(manifest);
        REQUIRE(parsed.status == ManifestStatus::Ok);
        CHECK_EQ(parsed.warnings.size(), std::size_t{3});
        CHECK_EQ(parsed.snapshot.main_window.left_panel_width_dip, 300);
        CHECK_EQ(parsed.snapshot.main_window.chapters_panel_width_dip, 260);
        REQUIRE(parsed.snapshot.popouts.size() == std::size_t{1});
        CHECK_EQ(parsed.snapshot.popouts[0].chapters_panel_width_dip, 195);
    }
}
