#include "TestFramework.hpp"

#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/PopOutWindow.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

struct InMemorySessionIO {
    std::unordered_map<std::string, std::string> files;
    std::unordered_map<std::string, int> write_counts;
    std::vector<std::string> write_log;
    std::function<bool(std::string_view)> should_fail_write;

    int writes_for(std::string_view rel_path) const {
        const auto it = write_counts.find(std::string(rel_path));
        return (it != write_counts.end()) ? it->second : 0;
    }

    int total_writes() const noexcept {
        int sum = 0;
        for (const auto& [rel, count] : write_counts) {
            (void)rel;
            sum += count;
        }
        return sum;
    }

    pin_notes::core::SessionIO make_io() {
        pin_notes::core::SessionIO io{};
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
            if (should_fail_write && should_fail_write(rel_path)) {
                return false;
            }
            ++write_counts[key];
            files[key] = std::string(bytes);
            return true;
        };
        io.remove = [this](std::string_view rel_path) -> bool {
            return files.erase(std::string(rel_path)) > 0;
        };
        return io;
    }
};

pin_notes::ui::CoordinatorServices make_sandboxed_services(pin_notes::core::SessionIO io) {
    pin_notes::ui::CoordinatorServices services{};
    services.session_io = std::move(io);
    services.is_startup_enabled = []() { return false; };
    services.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    services.get_exe_path = []() { return std::wstring(L"C:\\PinNotesSandbox\\PinNotes.exe"); };
    services.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    services.open_hyperlink = [](std::string_view) { return true; };
    services.now_ms = []() -> std::uint64_t { return 1000u; };
    services.enable_tray = false;
    services.enable_file_watcher = false;
    return services;
}

pin_notes::core::SessionSnapshot make_hydrated_temp_snapshot(std::size_t count,
                                                             std::string_view body_prefix) {
    pin_notes::core::SessionSnapshot snap{};
    snap.format_version = pin_notes::core::kSessionFormatVersion;
    snap.next_note_id = static_cast<pin_notes::core::NoteId>(count + 1u);
    snap.active_note_id =
        (count > 0u) ? pin_notes::core::NoteId{1} : pin_notes::core::kInvalidNoteId;
    snap.temp_notes.reserve(count);
    for (std::size_t i = 1; i <= count; ++i) {
        const auto id = static_cast<pin_notes::core::NoteId>(i);
        pin_notes::core::NoteRecord rec{};
        rec.id = id;
        rec.kind = pin_notes::core::NoteKind::Temporary;
        rec.title = "Note " + std::to_string(id);
        rec.body = std::string(body_prefix) + std::to_string(id);
        snap.temp_notes.push_back(std::move(rec));
    }
    return snap;
}

void drain_wm_quit() noexcept {
    MSG msg{};
    while (::PeekMessageW(&msg, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE) != FALSE) {
    }
}

bool is_rect_empty(const RECT& r) noexcept {
    return r.right <= r.left || r.bottom <= r.top;
}

struct ScopedMainWindowGuard {
    pin_notes::ui::MainWindow& window;
    explicit ScopedMainWindowGuard(pin_notes::ui::MainWindow& w) noexcept : window(w) {}
    ~ScopedMainWindowGuard() noexcept {
        window.destroy();
        drain_wm_quit();
    }
    ScopedMainWindowGuard(const ScopedMainWindowGuard&) = delete;
    ScopedMainWindowGuard& operator=(const ScopedMainWindowGuard&) = delete;
};

struct FlushSeedResult {
    std::vector<std::string> pass1_log;
    std::vector<std::string> pass2_log;
    std::vector<std::string> pass3_log;
    std::unordered_map<std::string, std::string> final_files;
};

struct SoakResult {
    std::unordered_map<std::string, int> write_counts;
    std::unordered_map<std::string, std::string> temp_files;
    std::string final_manifest;
};

}  // namespace

TEST(PolishB_Scale, PendingTempSaves128_OrderIndependentFlushAndSelectiveRetry) {
    constexpr std::size_t kNoteCount = 128u;
    constexpr std::size_t kExpectedFailedCount = 42u;

    auto run_seed = [&](std::uint32_t seed, FlushSeedResult& out) {
        InMemorySessionIO io;
        pin_notes::ui::AppCoordinator coord(make_sandboxed_services(io.make_io()));
        coord.hydrate_session_notes(make_hydrated_temp_snapshot(kNoteCount, "init-"), nullptr,
                                    false);

        std::mt19937 rng(seed);
        std::vector<pin_notes::core::NoteId> order;
        order.reserve(kNoteCount);
        for (std::size_t i = 1; i <= kNoteCount; ++i) {
            order.push_back(static_cast<pin_notes::core::NoteId>(i));
        }

        for (int round = 0; round < 4; ++round) {
            std::shuffle(order.begin(), order.end(), rng);
            for (pin_notes::core::NoteId id : order) {
                const std::string body =
                    (round < 3) ? ("note-" + std::to_string(id) + "-r" + std::to_string(round))
                                : ("note-" + std::to_string(id) + "-final");
                CHECK(coord.edit_note_body(id, body) > 0u);
            }
        }
        CHECK(coord.has_pending_temp_saves());

        std::unordered_set<std::string> fail_paths;
        fail_paths.reserve(kExpectedFailedCount);
        for (pin_notes::core::NoteId id = 3; id <= kNoteCount; id += 3) {
            fail_paths.insert(pin_notes::core::temp_note_rel_path(id));
        }
        REQUIRE(fail_paths.size() == kExpectedFailedCount);

        io.write_log.clear();
        io.should_fail_write = [fail_paths = std::move(fail_paths)](std::string_view rel_path) {
            return fail_paths.find(std::string(rel_path)) != fail_paths.end();
        };

        CHECK(!coord.flush_pending_temp_saves());
        CHECK(coord.has_pending_temp_saves());
        out.pass1_log = io.write_log;
        REQUIRE(out.pass1_log.size() == kNoteCount);
        for (std::size_t i = 0; i < kNoteCount; ++i) {
            const auto expected_id = static_cast<pin_notes::core::NoteId>(i + 1u);
            CHECK_EQ(out.pass1_log[i], pin_notes::core::temp_note_rel_path(expected_id));
        }

        io.should_fail_write = nullptr;
        io.write_log.clear();

        CHECK(coord.flush_pending_temp_saves());
        CHECK(!coord.has_pending_temp_saves());
        out.pass2_log = io.write_log;
        REQUIRE(out.pass2_log.size() == kExpectedFailedCount);
        for (std::size_t idx = 0; idx < kExpectedFailedCount; ++idx) {
            const auto expected_id = static_cast<pin_notes::core::NoteId>((idx + 1u) * 3u);
            CHECK_EQ(out.pass2_log[idx], pin_notes::core::temp_note_rel_path(expected_id));
        }

        io.write_log.clear();
        CHECK(coord.flush_pending_temp_saves());
        out.pass3_log = io.write_log;
        CHECK(out.pass3_log.empty());

        CHECK_EQ(io.files.size(), kNoteCount);
        for (std::size_t i = 1; i <= kNoteCount; ++i) {
            const auto id = static_cast<pin_notes::core::NoteId>(i);
            const std::string rel = pin_notes::core::temp_note_rel_path(id);
            const std::string expected_body = "note-" + std::to_string(id) + "-final";
            const auto file_it = io.files.find(rel);
            REQUIRE(file_it != io.files.end());
            CHECK_EQ(file_it->second, expected_body);
            const pin_notes::core::NoteRecord* rec = coord.store().find(id);
            REQUIRE(rec != nullptr);
            CHECK_EQ(rec->body, expected_body);
        }
        out.final_files = io.files;
    };

    FlushSeedResult res_a{};
    FlushSeedResult res_b{};
    run_seed(1337u, res_a);
    run_seed(9001u, res_b);

    CHECK(res_a.pass1_log == res_b.pass1_log);
    CHECK(res_a.pass2_log == res_b.pass2_log);
    CHECK(res_a.pass3_log == res_b.pass3_log);
    CHECK(res_a.final_files == res_b.final_files);
}

TEST(PolishB_Scale, EditFlushManifestMicroSoak_CoalescesAndMatchesSeededTwin) {
    constexpr std::size_t kNoteCount = 16u;
    constexpr int kTotalSteps = 1000;
    constexpr int kEpochStride = 50;

    auto run_soak = [&](SoakResult& out) {
        InMemorySessionIO io;
        pin_notes::ui::AppCoordinator coord(make_sandboxed_services(io.make_io()));
        REQUIRE(coord.init_graphics());
        coord.hydrate_session_notes(make_hydrated_temp_snapshot(kNoteCount, "seed-"), nullptr,
                                    false);

        pin_notes::ui::MainWindow main_win(coord);
        ScopedMainWindowGuard main_guard{main_win};
        REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
        main_win.select_note(pin_notes::core::NoteId{1});

        pin_notes::ui::PopOutWindow* pop =
            coord.open_or_focus_popout(pin_notes::core::NoteId{1}, nullptr, false);
        REQUIRE(pop != nullptr);
        REQUIRE(pop->hwnd() != nullptr);

        io.write_counts.clear();
        io.write_log.clear();

        std::unordered_set<pin_notes::core::NoteId> expected_dirty;
        std::array<int, kNoteCount + 1u> expected_writes{};
        auto flush_oracle = [&]() {
            for (pin_notes::core::NoteId dirty_id : expected_dirty) {
                ++expected_writes[static_cast<std::size_t>(dirty_id)];
            }
            expected_dirty.clear();
        };

        std::mt19937 rng(2026u);
        for (int step = 0; step < kTotalSteps; ++step) {
            const auto id = static_cast<pin_notes::core::NoteId>(1u + (rng() % kNoteCount));
            const std::string body = "s" + std::to_string(step) + "-n" + std::to_string(id);
            CHECK(coord.edit_note_body(id, body) > 0u);
            expected_dirty.insert(id);

            if ((step + 1) % kEpochStride == 0) {
                const int epoch = (step + 1) / kEpochStride - 1;
                switch (epoch % 5) {
                    case 0: {
                        ::SendMessageW(main_win.hwnd(), WM_TIMER,
                                       pin_notes::ui::MainWindow::kTempAutoSaveTimerId, 0);
                        flush_oracle();
                        CHECK(!coord.has_pending_temp_saves());
                        const int total_before = io.total_writes();
                        ::SendMessageW(main_win.hwnd(), WM_TIMER,
                                       pin_notes::ui::MainWindow::kTempAutoSaveTimerId, 0);
                        CHECK_EQ(io.total_writes(), total_before);
                        break;
                    }
                    case 1: {
                        const auto next_id = static_cast<pin_notes::core::NoteId>(
                            (coord.active_note_id() % kNoteCount) + 1u);
                        CHECK(next_id != coord.active_note_id());
                        main_win.select_note(next_id);
                        flush_oracle();
                        CHECK(!coord.has_pending_temp_saves());
                        break;
                    }
                    case 2:
                        ::SendMessageW(main_win.hwnd(), WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 0), 0);
                        flush_oracle();
                        CHECK(!coord.has_pending_temp_saves());
                        break;
                    case 3:
                        ::SendMessageW(pop->hwnd(), WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 0), 0);
                        flush_oracle();
                        CHECK(!coord.has_pending_temp_saves());
                        break;
                    case 4: {
                        io.should_fail_write = [](std::string_view p) {
                            return p == pin_notes::core::kSessionManifestRelPath;
                        };
                        const pin_notes::core::SessionSaveResult res =
                            coord.save_session_manifest();
                        io.should_fail_write = nullptr;
                        CHECK(!res.ok);
                        for (std::size_t i = 1; i <= kNoteCount; ++i) {
                            ++expected_writes[i];
                        }
                        CHECK_EQ(coord.has_pending_temp_saves(), !expected_dirty.empty());
                        break;
                    }
                }
            }
        }

        coord.prepare_for_quit();
        flush_oracle();
        CHECK(!coord.has_pending_temp_saves());

        int total_temp_writes = 0;
        for (std::size_t i = 1; i <= kNoteCount; ++i) {
            const auto id = static_cast<pin_notes::core::NoteId>(i);
            const std::string rel = pin_notes::core::temp_note_rel_path(id);
            const int actual_writes = io.writes_for(rel);
            CHECK_EQ(actual_writes, expected_writes[i]);
            total_temp_writes += actual_writes;

            const auto file_it = io.files.find(rel);
            REQUIRE(file_it != io.files.end());
            const pin_notes::core::NoteRecord* rec = coord.store().find(id);
            REQUIRE(rec != nullptr);
            CHECK_EQ(file_it->second, rec->body);
            out.temp_files.emplace(rel, file_it->second);
        }
        CHECK(total_temp_writes < kTotalSteps);

        out.write_counts = io.write_counts;
        out.final_manifest = pin_notes::core::serialize_manifest(coord.build_session_snapshot());
        main_win.destroy();
        drain_wm_quit();
    };

    SoakResult twin_a{};
    SoakResult twin_b{};
    run_soak(twin_a);
    run_soak(twin_b);

    CHECK(twin_a.write_counts == twin_b.write_counts);
    CHECK(twin_a.temp_files == twin_b.temp_files);
    CHECK(twin_a.final_manifest == twin_b.final_manifest);
}

TEST(PolishB_Scale, ManifestBackup_LargeBinaryPayloadAnd500SaveSoak) {
    constexpr std::size_t kPayloadSize = 131072u;
    const std::string manifest_key(pin_notes::core::kSessionManifestRelPath);
    const std::string backup_key(pin_notes::ui::kSessionManifestBackupRelPath);

    std::string payload;
    payload.reserve(kPayloadSize);
    payload.append("\xFF\xFE\x00", 3u);
    std::mt19937 rng(777u);
    for (std::size_t i = 3u; i < kPayloadSize; ++i) {
        payload.push_back(static_cast<char>(rng() & 0xFFu));
    }
    REQUIRE(payload.size() == kPayloadSize);

    InMemorySessionIO io;
    pin_notes::ui::AppCoordinator coord(make_sandboxed_services(io.make_io()));

    // Phase A: 128 KiB corrupt binary manifest backed up once across 500 saves.
    io.files[manifest_key] = payload;
    const pin_notes::core::SessionLoadResult phase_a_load = coord.load_and_hydrate_session();
    CHECK_EQ(phase_a_load.status, pin_notes::core::SessionLoadStatus::Corrupt);
    CHECK_EQ(io.writes_for(backup_key), 0);
    {
        const auto cur_it = io.files.find(manifest_key);
        REQUIRE(cur_it != io.files.end());
        CHECK(cur_it->second == payload);
    }

    for (int i = 0; i < 500; ++i) {
        REQUIRE(coord.save_session_manifest().ok);
    }
    CHECK_EQ(io.writes_for(backup_key), 1);
    CHECK_EQ(io.writes_for(manifest_key), 500);
    {
        const auto bak_it = io.files.find(backup_key);
        REQUIRE(bak_it != io.files.end());
        CHECK_EQ(bak_it->second.size(), kPayloadSize);
        CHECK(bak_it->second == payload);
    }

    // Phase B: 5 cycles verifying Corrupt->NotFound cancellation, UnsupportedVersion backup, and Ok no-op.
    for (int cycle = 0; cycle < 5; ++cycle) {
        const int backup_writes_before = io.writes_for(backup_key);

        io.files[manifest_key] = payload;
        CHECK_EQ(coord.load_and_hydrate_session().status,
                 pin_notes::core::SessionLoadStatus::Corrupt);
        io.files.erase(manifest_key);
        CHECK_EQ(coord.load_and_hydrate_session().status,
                 pin_notes::core::SessionLoadStatus::NotFound);
        CHECK_EQ(io.writes_for(backup_key), backup_writes_before);

        const std::string future_payload = "format_version=" + std::to_string(99 + cycle) + "\n";
        io.files[manifest_key] = future_payload;
        CHECK_EQ(coord.load_and_hydrate_session().status,
                 pin_notes::core::SessionLoadStatus::UnsupportedVersion);
        for (int i = 0; i < 5; ++i) {
            REQUIRE(coord.save_session_manifest().ok);
        }
        CHECK_EQ(io.writes_for(backup_key), backup_writes_before + 1);
        {
            const auto bak_it = io.files.find(backup_key);
            REQUIRE(bak_it != io.files.end());
            CHECK(bak_it->second == future_payload);
        }

        CHECK_EQ(coord.load_and_hydrate_session().status, pin_notes::core::SessionLoadStatus::Ok);
        for (int i = 0; i < 5; ++i) {
            REQUIRE(coord.save_session_manifest().ok);
        }
        CHECK_EQ(io.writes_for(backup_key), backup_writes_before + 1);
    }

    CHECK_EQ(io.writes_for(backup_key), 6);
    const auto final_bak_it = io.files.find(backup_key);
    REQUIRE(final_bak_it != io.files.end());
    CHECK_EQ(final_bak_it->second, std::string("format_version=103\n"));
}

TEST(PolishB_Scale, InlineRenameScrollClamp_64CyclesAcross128Notes_ZeroHandleLeak) {
    constexpr std::size_t kNoteCount = 128u;
    constexpr int kWarmupCycles = 4;
    constexpr int kSoakCycles = 64;

    InMemorySessionIO io;
    pin_notes::ui::AppCoordinator coord(make_sandboxed_services(io.make_io()));
    REQUIRE(coord.init_graphics());

    pin_notes::core::SessionSnapshot snap = make_hydrated_temp_snapshot(kNoteCount, "body-");
    snap.main_window.bounds = pin_notes::core::WindowBounds{100, 100, 960, 420};
    coord.hydrate_session_notes(snap, nullptr, false);

    pin_notes::ui::MainWindow main_win(coord);
    ScopedMainWindowGuard main_guard{main_win};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));

    const RECT list_rc = main_win.left_list_rect_px();
    REQUIRE(!is_rect_empty(list_rc));
    POINT pt{(list_rc.left + list_rc.right) / 2, (list_rc.top + list_rc.bottom) / 2};
    REQUIRE(::ClientToScreen(main_win.hwnd(), &pt) != FALSE);
    const LPARAM lparam = MAKELPARAM(static_cast<WORD>(static_cast<short>(pt.x)),
                                     static_cast<WORD>(static_cast<short>(pt.y)));

    for (int w = 0; w < kWarmupCycles; ++w) {
        const auto id = static_cast<pin_notes::core::NoteId>(1 + w);
        main_win.begin_inline_rename(id);
        HWND edit = main_win.rename_edit_hwnd();
        REQUIRE(edit != nullptr);
        HWND target = (w < 2) ? main_win.hwnd() : edit;
        const short wdelta = (w % 2 == 0) ? short{-120} : short{120};
        ::SendMessageW(target, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(wdelta)), lparam);
        REQUIRE(main_win.rename_edit_hwnd() == nullptr);
        REQUIRE(main_win.renaming_note_id() == pin_notes::core::kInvalidNoteId);
    }

    const DWORD user_wave1 = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);
    const DWORD gdi_wave1 = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);

    std::mt19937 rng(5150u);
    constexpr std::array<short, 9> kDeltas{-32768, -12000, -120, -60, 0, 60, 120, 12000, 32767};
    for (int step = 0; step < kSoakCycles; ++step) {
        const auto id = static_cast<pin_notes::core::NoteId>(1u + (rng() % kNoteCount));
        main_win.begin_inline_rename(id);
        HWND edit = main_win.rename_edit_hwnd();
        REQUIRE(edit != nullptr);

        const std::wstring new_title_w = L"Renamed_" + std::to_wstring(step) + L".md";
        const std::string new_title_u8 = "Renamed_" + std::to_string(step) + ".md";
        CHECK(::SetWindowTextW(edit, new_title_w.c_str()) != FALSE);

        const short delta = kDeltas[rng() % kDeltas.size()];
        HWND target = (step % 2 == 0) ? main_win.hwnd() : edit;
        ::SendMessageW(target, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(delta)), lparam);

        CHECK(main_win.rename_edit_hwnd() == nullptr);
        CHECK_EQ(main_win.renaming_note_id(), pin_notes::core::kInvalidNoteId);
        const pin_notes::core::NoteRecord* rec = coord.store().find(id);
        REQUIRE(rec != nullptr);
        CHECK_EQ(rec->title, new_title_u8);
    }

    ::SendMessageW(main_win.hwnd(), WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(short{-32768})),
                   lparam);
    CHECK(is_rect_empty(main_win.new_temp_button_rect_px()));
    ::SendMessageW(main_win.hwnd(), WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(short{32767})),
                   lparam);
    CHECK(!is_rect_empty(main_win.new_temp_button_rect_px()));

    CHECK(::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS) <= user_wave1);
    CHECK(::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS) <= gdi_wave1);

    main_win.destroy();
    drain_wm_quit();
}
