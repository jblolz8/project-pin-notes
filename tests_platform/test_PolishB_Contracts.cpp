#include "PlatformTestHelpers.hpp"
#include "TestFramework.hpp"

#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/PopOutWindow.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

pin_notes::ui::CoordinatorServices make_sandboxed_services(pin_notes::core::SessionIO io) {
    pin_notes::ui::CoordinatorServices svc{};
    svc.session_io = std::move(io);
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\Sandboxed\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    svc.open_hyperlink = [](std::string_view) { return true; };
    svc.now_ms = []() -> std::uint64_t { return 1000u; };
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    return svc;
}

void drain_wm_quit() noexcept {
    MSG msg{};
    while (::PeekMessageW(&msg, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE) != FALSE) {
    }
}

std::wstring join_path(const std::wstring& dir, std::wstring_view rel) {
    std::wstring out = dir;
    if (!out.empty() && out.back() != L'\\' && out.back() != L'/') {
        out.push_back(L'\\');
    }
    for (wchar_t ch : rel) {
        out.push_back((ch == L'/') ? L'\\' : ch);
    }
    return out;
}

std::wstring temp_note_disk_path(const std::wstring& appdata, pin_notes::core::NoteId id) {
    return appdata + L"\\temp\\" + std::to_wstring(id) + L".md";
}

struct RecordingSessionIO {
    pin_notes::core::SessionIO base{};
    std::vector<std::string> write_order;
    std::unordered_map<std::string, std::size_t> write_counts;
    std::function<bool(std::string_view rel_path)> should_fail_write;

    explicit RecordingSessionIO(std::wstring appdata_root)
        : base(pin_notes::platform::make_session_io(std::move(appdata_root))) {}

    void reset_counters() {
        write_order.clear();
        write_counts.clear();
    }

    std::size_t writes_for(std::string_view rel_path) const {
        const auto it = write_counts.find(std::string(rel_path));
        return (it != write_counts.end()) ? it->second : std::size_t{0};
    }

    pin_notes::core::SessionIO make_io() {
        pin_notes::core::SessionIO io{};
        io.read_bytes = [this](std::string_view rel_path) {
            return base.read_bytes(rel_path);
        };
        io.write_atomic = [this](std::string_view rel_path, std::string_view bytes) -> bool {
            const std::string key(rel_path);
            write_order.push_back(key);
            if (should_fail_write && should_fail_write(rel_path)) {
                return false;
            }
            const bool ok = base.write_atomic(rel_path, bytes);
            if (ok) {
                ++write_counts[key];
            }
            return ok;
        };
        io.remove = [this](std::string_view rel_path) {
            return base.remove(rel_path);
        };
        return io;
    }
};

struct ScopedMainWindowTeardown {
    pin_notes::ui::MainWindow& win;
    explicit ScopedMainWindowTeardown(pin_notes::ui::MainWindow& w) noexcept : win(w) {}
    ~ScopedMainWindowTeardown() noexcept {
        win.destroy();
        drain_wm_quit();
    }
    ScopedMainWindowTeardown(const ScopedMainWindowTeardown&) = delete;
    ScopedMainWindowTeardown& operator=(const ScopedMainWindowTeardown&) = delete;
};

}  // namespace

TEST(PolishB_Contracts, ManifestBackup_OrderBoundsPartialFailAndUnsavedReset) {
    pin_notes::test_platform::ScopedTempDir root(L"PolishB_BackupContracts");
    REQUIRE(root.valid());

    // Subcase A: Backup is written strictly before session.ini and every temp/ entry.
    {
        const std::wstring appdata = root.create_subdir(L"sub_a");
        REQUIRE(!appdata.empty());
        const std::wstring manifest_path = join_path(appdata, L"session.ini");
        const std::wstring bak_path = join_path(appdata, L"session.ini.bak");
        const std::string corrupt_bytes = "not-a-manifest\n";
        REQUIRE(pin_notes::test_platform::write_file_bytes(manifest_path, corrupt_bytes));

        RecordingSessionIO rec(appdata);
        pin_notes::ui::AppCoordinator coord(make_sandboxed_services(rec.make_io()));

        const auto load_res = coord.load_and_hydrate_session();
        CHECK_EQ(load_res.status, pin_notes::core::SessionLoadStatus::Corrupt);

        rec.reset_counters();
        const auto save_res = coord.save_session_manifest();
        CHECK(save_res.ok);

        REQUIRE(!rec.write_order.empty());
        CHECK_EQ(rec.write_order.front(),
                 std::string(pin_notes::ui::kSessionManifestBackupRelPath));

        bool seen_manifest = false;
        bool seen_temp = false;
        for (std::size_t i = 0; i < rec.write_order.size(); ++i) {
            const std::string_view entry = rec.write_order[i];
            if (entry == pin_notes::core::kSessionManifestRelPath) {
                seen_manifest = true;
                CHECK(0u < i);
            } else if (entry.starts_with("temp/")) {
                seen_temp = true;
                CHECK(0u < i);
            }
        }
        CHECK(seen_manifest);
        CHECK(seen_temp);
        CHECK_EQ(rec.writes_for(pin_notes::ui::kSessionManifestBackupRelPath), std::size_t{1});

        const auto bak_bytes = pin_notes::platform::read_file_bytes(bak_path);
        REQUIRE(bak_bytes.has_value());
        CHECK_EQ(*bak_bytes, corrupt_bytes);
    }

    // Subcase B: 0-byte manifest, kSessionFormatVersion + 1, and UINT32_MAX + 1 version overflow.
    {
        struct VersionBoundaryCase {
            const wchar_t* subdir;
            std::string payload;
            pin_notes::core::SessionLoadStatus expected_status;
        };

        const VersionBoundaryCase cases[] = {
            {L"sub_b_empty", "", pin_notes::core::SessionLoadStatus::Corrupt},
            {L"sub_b_ver_plus_one",
             "format_version=" + std::to_string(pin_notes::core::kSessionFormatVersion + 1u) +
                 "\n",
             pin_notes::core::SessionLoadStatus::UnsupportedVersion},
            {L"sub_b_ver_overflow", "format_version=4294967296\n",
             pin_notes::core::SessionLoadStatus::Corrupt},
        };

        for (const VersionBoundaryCase& c : cases) {
            const std::wstring appdata = root.create_subdir(c.subdir);
            REQUIRE(!appdata.empty());
            const std::wstring manifest_path = join_path(appdata, L"session.ini");
            const std::wstring bak_path = join_path(appdata, L"session.ini.bak");
            REQUIRE(pin_notes::test_platform::write_file_bytes(manifest_path, c.payload));

            RecordingSessionIO rec(appdata);
            pin_notes::ui::AppCoordinator coord(make_sandboxed_services(rec.make_io()));

            const auto load_res = coord.load_and_hydrate_session();
            CHECK_EQ(load_res.status, c.expected_status);

            const auto save1 = coord.save_session_manifest();
            CHECK(save1.ok);
            CHECK_EQ(rec.writes_for(pin_notes::ui::kSessionManifestBackupRelPath), std::size_t{1});

            const auto bak1 = pin_notes::platform::read_file_bytes(bak_path);
            REQUIRE(bak1.has_value());
            CHECK_EQ(bak1->size(), c.payload.size());
            CHECK_EQ(*bak1, c.payload);

            const auto save2 = coord.save_session_manifest();
            CHECK(save2.ok);
            CHECK_EQ(rec.writes_for(pin_notes::ui::kSessionManifestBackupRelPath), std::size_t{1});

            const auto bak2 = pin_notes::platform::read_file_bytes(bak_path);
            REQUIRE(bak2.has_value());
            CHECK_EQ(bak2->size(), c.payload.size());
            CHECK_EQ(*bak2, c.payload);
        }
    }

    // Subcase C: Backup succeeds on save #1 while session.ini fails; save #2 updates manifest only.
    {
        const std::wstring appdata = root.create_subdir(L"sub_c");
        REQUIRE(!appdata.empty());
        const std::wstring manifest_path = join_path(appdata, L"session.ini");
        const std::wstring bak_path = join_path(appdata, L"session.ini.bak");
        const std::string orig_manifest = "format_version=99\n";
        REQUIRE(pin_notes::test_platform::write_file_bytes(manifest_path, orig_manifest));

        RecordingSessionIO rec(appdata);
        rec.should_fail_write = [](std::string_view rel_path) {
            return rel_path == pin_notes::core::kSessionManifestRelPath;
        };
        pin_notes::ui::AppCoordinator coord(make_sandboxed_services(rec.make_io()));

        const auto load_res = coord.load_and_hydrate_session();
        CHECK_EQ(load_res.status, pin_notes::core::SessionLoadStatus::UnsupportedVersion);

        const auto save1 = coord.save_session_manifest();
        CHECK(!save1.ok);

        const auto manifest1 = pin_notes::platform::read_file_bytes(manifest_path);
        REQUIRE(manifest1.has_value());
        CHECK_EQ(*manifest1, orig_manifest);

        const auto bak1 = pin_notes::platform::read_file_bytes(bak_path);
        REQUIRE(bak1.has_value());
        CHECK_EQ(*bak1, orig_manifest);

        rec.should_fail_write = nullptr;
        const auto save2 = coord.save_session_manifest();
        CHECK(save2.ok);

        const auto manifest2 = pin_notes::platform::read_file_bytes(manifest_path);
        REQUIRE(manifest2.has_value());
        CHECK(*manifest2 != orig_manifest);
        CHECK(std::string_view(*manifest2).starts_with("format_version=1\n"));

        const auto bak2 = pin_notes::platform::read_file_bytes(bak_path);
        REQUIRE(bak2.has_value());
        CHECK_EQ(*bak2, orig_manifest);
        CHECK_EQ(rec.writes_for(pin_notes::ui::kSessionManifestBackupRelPath), std::size_t{1});
    }

    // Subcase D: Unsaved pending backup resets when a subsequent load returns Ok.
    {
        const std::wstring appdata = root.create_subdir(L"sub_d");
        REQUIRE(!appdata.empty());
        const std::wstring manifest_path = join_path(appdata, L"session.ini");
        const std::wstring bak_path = join_path(appdata, L"session.ini.bak");
        REQUIRE(pin_notes::test_platform::write_file_bytes(manifest_path, "corrupt-first\n"));

        RecordingSessionIO rec(appdata);
        pin_notes::ui::AppCoordinator coord(make_sandboxed_services(rec.make_io()));

        const auto load1 = coord.load_and_hydrate_session();
        CHECK_EQ(load1.status, pin_notes::core::SessionLoadStatus::Corrupt);

        const std::string valid_manifest =
            "format_version=1\nnext_note_id=2\nactive_note_id=0\n";
        REQUIRE(pin_notes::test_platform::write_file_bytes(manifest_path, valid_manifest));

        rec.reset_counters();
        const auto load2 = coord.load_and_hydrate_session();
        CHECK_EQ(load2.status, pin_notes::core::SessionLoadStatus::Ok);

        const auto save_res = coord.save_session_manifest();
        CHECK(save_res.ok);

        const auto bak_it = std::find(rec.write_order.begin(), rec.write_order.end(),
                                      std::string(pin_notes::ui::kSessionManifestBackupRelPath));
        CHECK(bak_it == rec.write_order.end());
        CHECK(!pin_notes::platform::read_file_bytes(bak_path).has_value());
    }

    // Subcase E: Unsaved pending backup resets when a subsequent load returns NotFound.
    {
        const std::wstring appdata = root.create_subdir(L"sub_e");
        REQUIRE(!appdata.empty());
        const std::wstring manifest_path = join_path(appdata, L"session.ini");
        const std::wstring bak_path = join_path(appdata, L"session.ini.bak");
        REQUIRE(pin_notes::test_platform::write_file_bytes(manifest_path, "format_version=99\n"));

        RecordingSessionIO rec(appdata);
        pin_notes::ui::AppCoordinator coord(make_sandboxed_services(rec.make_io()));

        const auto load1 = coord.load_and_hydrate_session();
        CHECK_EQ(load1.status, pin_notes::core::SessionLoadStatus::UnsupportedVersion);

        REQUIRE(::DeleteFileW(manifest_path.c_str()) != FALSE);

        rec.reset_counters();
        const auto load2 = coord.load_and_hydrate_session();
        CHECK_EQ(load2.status, pin_notes::core::SessionLoadStatus::NotFound);

        const auto bak_it = std::find(rec.write_order.begin(), rec.write_order.end(),
                                      std::string(pin_notes::ui::kSessionManifestBackupRelPath));
        CHECK(bak_it == rec.write_order.end());
        CHECK(!pin_notes::platform::read_file_bytes(bak_path).has_value());
    }
}

TEST(PolishB_Boundaries, ManifestBackup_WriteFailureMustNotClobberOriginal) {
    pin_notes::test_platform::ScopedTempDir root(L"PolishB_BackupWriteFail");
    REQUIRE(root.valid());

    // Subcase 1: Locked session.ini.bak with writable session.ini must abort save before clobbering.
    {
        const std::wstring appdata = root.create_subdir(L"sub_locked_bak");
        REQUIRE(!appdata.empty());
        const std::wstring manifest_path = join_path(appdata, L"session.ini");
        const std::wstring bak_path = join_path(appdata, L"session.ini.bak");
        const std::string orig_future = "format_version=99\nnext_note_id=42\n";
        REQUIRE(pin_notes::test_platform::write_file_bytes(manifest_path, orig_future));

        RecordingSessionIO rec(appdata);
        bool fail_backup_writes = true;
        rec.should_fail_write = [&fail_backup_writes](std::string_view rel_path) {
            return fail_backup_writes && rel_path == pin_notes::ui::kSessionManifestBackupRelPath;
        };
        pin_notes::ui::AppCoordinator coord(make_sandboxed_services(rec.make_io()));

        const auto load_res = coord.load_and_hydrate_session();
        CHECK_EQ(load_res.status, pin_notes::core::SessionLoadStatus::UnsupportedVersion);

        const auto res1 = coord.save_session_manifest();
        CHECK(!res1.ok);
        CHECK_EQ(res1.code, pin_notes::core::SessionSaveError::IoFailed);

        const auto manifest1 = pin_notes::platform::read_file_bytes(manifest_path);
        REQUIRE(manifest1.has_value());
        CHECK_EQ(*manifest1, orig_future);
        CHECK(!pin_notes::platform::read_file_bytes(bak_path).has_value());

        fail_backup_writes = false;
        const auto res2 = coord.save_session_manifest();
        CHECK(res2.ok);

        const auto bak2 = pin_notes::platform::read_file_bytes(bak_path);
        REQUIRE(bak2.has_value());
        CHECK_EQ(*bak2, orig_future);

        const auto manifest2 = pin_notes::platform::read_file_bytes(manifest_path);
        REQUIRE(manifest2.has_value());
        CHECK(*manifest2 != orig_future);

        const auto res3 = coord.save_session_manifest();
        CHECK(res3.ok);

        const auto bak3 = pin_notes::platform::read_file_bytes(bak_path);
        REQUIRE(bak3.has_value());
        CHECK_EQ(*bak3, orig_future);
    }

    // Subcase 2: Disk full (both .bak and session.ini fail on save #1) preserves corrupt bytes.
    {
        const std::wstring appdata = root.create_subdir(L"sub_disk_full");
        REQUIRE(!appdata.empty());
        const std::wstring manifest_path = join_path(appdata, L"session.ini");
        const std::wstring bak_path = join_path(appdata, L"session.ini.bak");
        const std::string orig_corrupt("\xFF\xFE\x00corrupt", 10);
        REQUIRE(pin_notes::test_platform::write_file_bytes(manifest_path, orig_corrupt));

        RecordingSessionIO rec(appdata);
        bool fail_all_writes = true;
        rec.should_fail_write = [&fail_all_writes](std::string_view) { return fail_all_writes; };
        pin_notes::ui::AppCoordinator coord(make_sandboxed_services(rec.make_io()));

        const auto load_res = coord.load_and_hydrate_session();
        CHECK_EQ(load_res.status, pin_notes::core::SessionLoadStatus::Corrupt);

        const auto res1 = coord.save_session_manifest();
        CHECK(!res1.ok);

        const auto manifest1 = pin_notes::platform::read_file_bytes(manifest_path);
        REQUIRE(manifest1.has_value());
        CHECK_EQ(manifest1->size(), orig_corrupt.size());
        CHECK_EQ(*manifest1, orig_corrupt);

        fail_all_writes = false;
        const auto res2 = coord.save_session_manifest();
        CHECK(res2.ok);

        const auto bak2 = pin_notes::platform::read_file_bytes(bak_path);
        REQUIRE(bak2.has_value());
        CHECK_EQ(bak2->size(), orig_corrupt.size());
        CHECK_EQ(*bak2, orig_corrupt);
    }
}

TEST(PolishB_Contracts, TempAutoSave_QueueIsolationInvalidInputsAndEmbeddedNul) {
    pin_notes::test_platform::ScopedTempDir root(L"PolishB_TempAutoSave");
    REQUIRE(root.valid());

    const std::wstring appdata = root.create_subdir(L"appdata");
    const std::wstring docs_dir = root.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs_dir.empty());

    const std::wstring doc_path_w = docs_dir + L"\\opened.md";
    REQUIRE(pin_notes::test_platform::write_file_bytes(doc_path_w, "Opened initial\r\n"));
    const auto doc_path_u8 = pin_notes::platform::wide_to_utf8(doc_path_w);
    REQUIRE(doc_path_u8.has_value());

    RecordingSessionIO rec(appdata);
    pin_notes::ui::AppCoordinator coord(make_sandboxed_services(rec.make_io()));

    // Empty flush performs zero writes.
    rec.reset_counters();
    CHECK(!coord.has_pending_temp_saves());
    CHECK(coord.flush_pending_temp_saves());
    CHECK_EQ(rec.write_order.size(), std::size_t{0});
    CHECK(!coord.has_pending_temp_saves());

    // Invalid and non-temporary edit_note_body calls never enqueue pending temp saves.
    const auto open_res = coord.open_file_from_path(*doc_path_u8);
    REQUIRE(open_res.status == pin_notes::ui::OpenFileStatus::Ok);
    const pin_notes::core::NoteId opened_id = open_res.note_id;

    CHECK_EQ(coord.edit_note_body(pin_notes::core::kInvalidNoteId, "x"), std::uint64_t{0});
    CHECK_EQ(coord.edit_note_body(pin_notes::core::NoteId{9999}, "x"), std::uint64_t{0});
    CHECK(coord.edit_note_body(opened_id, "dirty opened") > 0u);
    const pin_notes::core::NoteRecord* opened_rec = coord.store().find(opened_id);
    REQUIRE(opened_rec != nullptr);
    CHECK(opened_rec->sync.dirty);
    CHECK(!coord.has_pending_temp_saves());

    const pin_notes::core::NoteId id_a = coord.create_temporary_note();
    REQUIRE(id_a != pin_notes::core::kInvalidNoteId);
    CHECK_EQ(coord.edit_note_body(id_a, std::string("\xFF\xFE", 2)), std::uint64_t{0});
    CHECK(!coord.has_pending_temp_saves());

    // Per-note checkbox isolation and already-pending checkbox write failure.
    const pin_notes::core::NoteId id_b = coord.create_temporary_note();
    REQUIRE(id_b != pin_notes::core::kInvalidNoteId);

    const std::string rel_a = pin_notes::core::temp_note_rel_path(id_a);
    const std::string rel_b = pin_notes::core::temp_note_rel_path(id_b);
    const std::size_t writes_after_a = rec.writes_for(rel_a);
    const std::size_t writes_after_b = rec.writes_for(rel_b);

    const std::uint64_t rev_a = coord.edit_note_body(id_a, "- [ ] A\r\n");
    REQUIRE(rev_a > 0u);
    REQUIRE(coord.edit_note_body(id_b, "Pending B") > 0u);
    CHECK(coord.has_pending_temp_saves());

    rec.should_fail_write = [](std::string_view rel_path) {
        return rel_path.starts_with("temp/");
    };
    const auto toggle1 = coord.toggle_checkbox(id_a, rev_a, 3u);
    CHECK(toggle1.patched);
    CHECK(coord.has_pending_temp_saves());

    const auto disk_a_unchanged =
        pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id_a));
    REQUIRE(disk_a_unchanged.has_value());
    CHECK_EQ(*disk_a_unchanged, std::string{});

    rec.should_fail_write = nullptr;
    const auto toggle2 = coord.toggle_checkbox(id_a, rev_a + 1u, 3u);
    CHECK(toggle2.patched);
    CHECK_EQ(rec.writes_for(rel_a), writes_after_a + 1u);

    const auto disk_a_toggled_back =
        pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id_a));
    REQUIRE(disk_a_toggled_back.has_value());
    CHECK_EQ(*disk_a_toggled_back, std::string("- [ ] A\r\n"));

    CHECK(coord.has_pending_temp_saves());
    CHECK_EQ(rec.writes_for(rel_b), writes_after_b);
    const auto disk_b_still_empty =
        pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id_b));
    REQUIRE(disk_b_still_empty.has_value());
    CHECK_EQ(*disk_b_still_empty, std::string{});

    CHECK(coord.flush_pending_temp_saves());
    CHECK(!coord.has_pending_temp_saves());
    CHECK_EQ(rec.writes_for(rel_a), writes_after_a + 1u);
    CHECK_EQ(rec.writes_for(rel_b), writes_after_b + 1u);
    const auto disk_b_flushed =
        pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id_b));
    REQUIRE(disk_b_flushed.has_value());
    CHECK_EQ(*disk_b_flushed, std::string("Pending B"));

    // Partial multi-note flush failure retains only the failed note in the queue.
    const std::size_t writes_a_before_partial = rec.writes_for(rel_a);
    const std::size_t writes_b_before_partial = rec.writes_for(rel_b);
    REQUIRE(coord.edit_note_body(id_a, "Body A2") > 0u);
    REQUIRE(coord.edit_note_body(id_b, "Body B2") > 0u);

    rec.should_fail_write = [&rel_a](std::string_view rel_path) { return rel_path == rel_a; };
    CHECK(!coord.flush_pending_temp_saves());
    CHECK_EQ(rec.writes_for(rel_b), writes_b_before_partial + 1u);
    const auto disk_b2 = pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id_b));
    REQUIRE(disk_b2.has_value());
    CHECK_EQ(*disk_b2, std::string("Body B2"));

    CHECK_EQ(rec.writes_for(rel_a), writes_a_before_partial);
    const auto disk_a_old =
        pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id_a));
    REQUIRE(disk_a_old.has_value());
    CHECK_EQ(*disk_a_old, std::string("- [ ] A\r\n"));
    CHECK(coord.has_pending_temp_saves());

    rec.should_fail_write = nullptr;
    CHECK(coord.flush_pending_temp_saves());
    CHECK_EQ(rec.writes_for(rel_a), writes_a_before_partial + 1u);
    const auto disk_a2 = pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id_a));
    REQUIRE(disk_a2.has_value());
    CHECK_EQ(*disk_a2, std::string("Body A2"));
    CHECK_EQ(rec.writes_for(rel_b), writes_b_before_partial + 1u);
    CHECK(!coord.has_pending_temp_saves());

    // Embedded-NUL valid UTF-8 body round-trips verbatim.
    const std::string nul_body("A\0B", 3);
    CHECK(coord.edit_note_body(id_a, nul_body) > 0u);
    CHECK(coord.has_pending_temp_saves());
    CHECK(coord.flush_pending_temp_saves());
    CHECK(!coord.has_pending_temp_saves());

    const auto disk_nul = pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id_a));
    REQUIRE(disk_nul.has_value());
    CHECK_EQ(disk_nul->size(), std::size_t{3});
    CHECK_EQ(*disk_nul, nul_body);
}

TEST(PolishB_Boundaries, TempAutoSave_CleanCheckboxWriteFailureMustQueueRetry) {
    pin_notes::test_platform::ScopedTempDir root(L"PolishB_CleanCheckboxRetry");
    REQUIRE(root.valid());

    const std::wstring appdata = root.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    RecordingSessionIO rec(appdata);
    bool fail_temp_writes = false;
    rec.should_fail_write = [&fail_temp_writes](std::string_view rel_path) {
        return fail_temp_writes && rel_path.starts_with("temp/");
    };
    pin_notes::ui::AppCoordinator coord(make_sandboxed_services(rec.make_io()));

    const pin_notes::core::NoteId id = coord.create_temporary_note();
    REQUIRE(id != pin_notes::core::kInvalidNoteId);

    const std::string initial_body = "- [ ] Step A\r\n- [ ] Step B\r\n";
    const std::string expected_toggled = "- [x] Step A\r\n- [ ] Step B\r\n";

    const std::uint64_t rev = coord.edit_note_body(id, initial_body);
    REQUIRE(rev > 0u);
    CHECK(coord.flush_pending_temp_saves());
    CHECK(!coord.has_pending_temp_saves());

    const auto disk_initial =
        pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id));
    REQUIRE(disk_initial.has_value());
    CHECK_EQ(*disk_initial, initial_body);

    fail_temp_writes = true;
    const auto toggle = coord.toggle_checkbox(id, rev, 3u);
    CHECK(toggle.patched);

    const pin_notes::core::NoteRecord* mem_rec = coord.store().find(id);
    REQUIRE(mem_rec != nullptr);
    CHECK_EQ(mem_rec->body, expected_toggled);
    CHECK(coord.has_pending_temp_saves());

    fail_temp_writes = false;
    CHECK(coord.flush_pending_temp_saves());
    CHECK(!coord.has_pending_temp_saves());

    const auto disk_toggled =
        pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id));
    REQUIRE(disk_toggled.has_value());
    CHECK_EQ(*disk_toggled, expected_toggled);

    pin_notes::ui::AppCoordinator reloaded(
        make_sandboxed_services(pin_notes::platform::make_session_io(appdata)));
    const auto load_res = reloaded.load_and_hydrate_session();
    CHECK_EQ(load_res.status, pin_notes::core::SessionLoadStatus::Ok);

    const pin_notes::core::NoteRecord* reloaded_rec = reloaded.store().find(id);
    REQUIRE(reloaded_rec != nullptr);
    CHECK_EQ(reloaded_rec->body, expected_toggled);
}

TEST(PolishB_Contracts, TempAutoSave_NonFlushGuardsMinimizedDeactivateAndHydrateReset) {
    pin_notes::test_platform::ScopedTempDir root(L"PolishB_TempAutoSaveGuards");
    REQUIRE(root.valid());

    const std::wstring appdata = root.create_subdir(L"appdata");
    const std::wstring docs_dir = root.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs_dir.empty());

    const std::wstring doc_path_w = docs_dir + L"\\opened.md";
    REQUIRE(pin_notes::test_platform::write_file_bytes(doc_path_w, "Opened doc\r\n"));
    const auto doc_path_u8 = pin_notes::platform::wide_to_utf8(doc_path_w);
    REQUIRE(doc_path_u8.has_value());

    RecordingSessionIO rec(appdata);
    pin_notes::ui::AppCoordinator coord(make_sandboxed_services(rec.make_io()));
    REQUIRE(coord.init_graphics());

    pin_notes::ui::MainWindow main_win(coord);
    ScopedMainWindowTeardown teardown{main_win};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0u, false, SW_HIDE));

    const pin_notes::core::NoteId id1 = coord.create_temporary_note();
    const pin_notes::core::NoteId id2 = coord.create_temporary_note();
    REQUIRE(id1 != pin_notes::core::kInvalidNoteId);
    REQUIRE(id2 != pin_notes::core::kInvalidNoteId);

    const auto open_res = coord.open_file_from_path(*doc_path_u8);
    REQUIRE(open_res.status == pin_notes::ui::OpenFileStatus::Ok);
    const pin_notes::core::NoteId opened_id = open_res.note_id;

    pin_notes::ui::PopOutWindow* popout = coord.open_or_focus_popout(id2, nullptr, false);
    REQUIRE(popout != nullptr);
    REQUIRE(popout->hwnd() != nullptr);
    CHECK(::IsWindowVisible(main_win.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(popout->hwnd()) == FALSE);

    main_win.select_note(id1);
    REQUIRE(coord.edit_note_body(id1, "Pending guard body") > 0u);
    REQUIRE(coord.has_pending_temp_saves());

    const std::string rel1 = pin_notes::core::temp_note_rel_path(id1);
    const std::size_t writes_before = rec.writes_for(rel1);

    // Non-flush guards: activation (non-inactive), unrelated timers, no-op/invalid selects, failed ops.
    ::SendMessageW(main_win.hwnd(), WM_ACTIVATE, MAKEWPARAM(WA_ACTIVE, 0), 0);
    ::SendMessageW(main_win.hwnd(), WM_ACTIVATE, MAKEWPARAM(WA_CLICKACTIVE, 0), 0);
    ::SendMessageW(main_win.hwnd(), WM_ACTIVATE, MAKEWPARAM(WA_ACTIVE, 1), 0);
    CHECK(coord.has_pending_temp_saves());
    CHECK_EQ(rec.writes_for(rel1), writes_before);

    ::SendMessageW(popout->hwnd(), WM_ACTIVATE, MAKEWPARAM(WA_ACTIVE, 0), 0);
    ::SendMessageW(popout->hwnd(), WM_ACTIVATE, MAKEWPARAM(WA_CLICKACTIVE, 0), 0);
    CHECK(coord.has_pending_temp_saves());
    CHECK_EQ(rec.writes_for(rel1), writes_before);

    ::SendMessageW(main_win.hwnd(), WM_TIMER, 0, 0);
    ::SendMessageW(main_win.hwnd(), WM_TIMER, 1, 0);
    ::SendMessageW(main_win.hwnd(), WM_TIMER, 2, 0);
    ::SendMessageW(main_win.hwnd(), WM_TIMER, 99, 0);
    CHECK(coord.has_pending_temp_saves());
    CHECK_EQ(rec.writes_for(rel1), writes_before);

    main_win.select_note(id1);
    main_win.select_note(pin_notes::core::NoteId{9999});
    coord.set_active_note_id(id1);
    coord.set_active_note_id(pin_notes::core::NoteId{9999});
    CHECK(coord.has_pending_temp_saves());
    CHECK_EQ(rec.writes_for(rel1), writes_before);

    CHECK(!coord.delete_temporary_note(opened_id));
    CHECK(!coord.delete_temporary_note(pin_notes::core::kInvalidNoteId));
    const auto missing_dir_u8 = pin_notes::platform::wide_to_utf8(root.path() + L"\\missing\\x.md");
    REQUIRE(missing_dir_u8.has_value());
    CHECK(!coord.save_note_as(id1, *missing_dir_u8).ok);
    CHECK(coord.has_pending_temp_saves());
    CHECK_EQ(rec.writes_for(rel1), writes_before);

    // Positive boundary flushes: minimized deactivate on MainWindow and PopOutWindow, select invalid.
    ::SendMessageW(main_win.hwnd(), WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 1), 0);
    CHECK(!coord.has_pending_temp_saves());
    CHECK_EQ(rec.writes_for(rel1), writes_before + 1u);
    {
        const auto disk1 = pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id1));
        REQUIRE(disk1.has_value());
        CHECK_EQ(*disk1, std::string("Pending guard body"));
    }

    REQUIRE(coord.edit_note_body(id1, "PopOut min deactivate") > 0u);
    CHECK(coord.has_pending_temp_saves());
    ::SendMessageW(popout->hwnd(), WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 1), 0);
    CHECK(!coord.has_pending_temp_saves());
    CHECK_EQ(rec.writes_for(rel1), writes_before + 2u);
    {
        const auto disk2 = pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id1));
        REQUIRE(disk2.has_value());
        CHECK_EQ(*disk2, std::string("PopOut min deactivate"));
    }

    REQUIRE(coord.edit_note_body(id1, "Select invalid flush") > 0u);
    CHECK(coord.has_pending_temp_saves());
    main_win.select_note(pin_notes::core::kInvalidNoteId);
    CHECK(!coord.has_pending_temp_saves());
    CHECK_EQ(coord.active_note_id(), pin_notes::core::kInvalidNoteId);
    CHECK_EQ(rec.writes_for(rel1), writes_before + 3u);
    {
        const auto disk3 = pin_notes::platform::read_file_bytes(temp_note_disk_path(appdata, id1));
        REQUIRE(disk3.has_value());
        CHECK_EQ(*disk3, std::string("Select invalid flush"));
    }

    // hydrate_session_notes clears stale pending saves without overwriting hydrated disk content.
    REQUIRE(coord.edit_note_body(id1, "Stale pre-hydrate draft") > 0u);
    REQUIRE(coord.has_pending_temp_saves());
    const std::wstring disk_id1_path = temp_note_disk_path(appdata, id1);
    REQUIRE(pin_notes::test_platform::write_file_bytes(disk_id1_path, "Fresh hydrated body"));

    pin_notes::core::SessionSnapshot snap{};
    snap.format_version = pin_notes::core::kSessionFormatVersion;
    snap.next_note_id = id2 + 1u;
    snap.active_note_id = id1;
    pin_notes::core::NoteRecord temp_rec{};
    temp_rec.id = id1;
    temp_rec.kind = pin_notes::core::NoteKind::Temporary;
    temp_rec.title = "Note 1";
    temp_rec.body = "Fresh hydrated body";
    snap.temp_notes.push_back(std::move(temp_rec));

    const std::size_t writes_before_hydrate = rec.writes_for(rel1);
    coord.hydrate_session_notes(snap, nullptr, false);
    CHECK(!coord.has_pending_temp_saves());
    CHECK(coord.flush_pending_temp_saves());
    CHECK_EQ(rec.writes_for(rel1), writes_before_hydrate);

    const pin_notes::core::NoteRecord* hydrated = coord.store().find(id1);
    REQUIRE(hydrated != nullptr);
    CHECK_EQ(hydrated->body, std::string("Fresh hydrated body"));

    const auto disk_hydrated = pin_notes::platform::read_file_bytes(disk_id1_path);
    REQUIRE(disk_hydrated.has_value());
    CHECK_EQ(*disk_hydrated, std::string("Fresh hydrated body"));

    main_win.destroy();
    drain_wm_quit();
}
