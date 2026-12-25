#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"
#include "NoteEditorTestHelpers.hpp"

#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/BorderlessChrome.hpp"
#include "ui/MainWindow.hpp"
#include "ui/PopOutWindow.hpp"
#include "ui/Theme.hpp"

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
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace pin_notes;

constexpr int kMinMainWidthDip = 480;
constexpr int kMinMainHeightDip = 320;
constexpr int kMinPopOutWidthDip = 300;
constexpr int kMinPopOutHeightDip = 220;

std::wstring join_path(const std::wstring& dir, std::wstring_view leaf) {
    if (dir.empty()) {
        return std::wstring(leaf);
    }
    if (dir.back() == L'\\' || dir.back() == L'/') {
        return dir + std::wstring(leaf);
    }
    return dir + L"\\" + std::wstring(leaf);
}

std::string wide_to_utf8_checked(std::wstring_view wide) {
    const auto conv = platform::wide_to_utf8(wide);
    return conv.has_value() ? *conv : std::string{};
}

std::string format_bounds_csv(const core::WindowBounds& b) {
    return std::to_string(b.x) + "," + std::to_string(b.y) + "," +
           std::to_string(b.width) + "," + std::to_string(b.height);
}

std::string escape_ini_value(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 16);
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

std::size_t replace_all(std::string& text, std::string_view needle, std::string_view replacement) {
    if (needle.empty()) {
        return 0;
    }
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos) {
        text.replace(pos, needle.size(), replacement);
        pos += replacement.size();
        ++count;
    }
    return count;
}

std::vector<core::NoteId> collect_ids_of_kind(const core::NoteStore& store, core::NoteKind kind) {
    std::vector<core::NoteId> ids;
    for (const core::NoteRecord& rec : store.notes()) {
        if (rec.kind == kind) {
            ids.push_back(rec.id);
        }
    }
    return ids;
}

const core::PopOutWindowState* find_popout_state(const core::SessionSnapshot& snap,
                                                 core::NoteId id) noexcept {
    for (const core::PopOutWindowState& st : snap.popouts) {
        if (st.note_id == id) {
            return &st;
        }
    }
    return nullptr;
}

bool snapshot_references_note(const core::SessionSnapshot& snap, core::NoteId id) noexcept {
    if (snap.active_note_id == id) {
        return true;
    }
    for (const core::NoteRecord& t : snap.temp_notes) {
        if (t.id == id) {
            return true;
        }
    }
    for (const core::OpenedNoteEntry& o : snap.opened_notes) {
        if (o.id == id) {
            return true;
        }
    }
    return find_popout_state(snap, id) != nullptr;
}

struct SessionIoProbe {
    core::SessionIO backing{};
    std::size_t total_writes = 0;
    std::size_t manifest_writes = 0;
    std::size_t backup_writes = 0;
    std::size_t temp_writes = 0;
    std::size_t total_removes = 0;
    bool fail_backup_write = false;

    explicit SessionIoProbe(const std::wstring& appdata_dir)
        : backing(platform::make_session_io(appdata_dir)) {}

    void reset_counts() noexcept {
        total_writes = 0;
        manifest_writes = 0;
        backup_writes = 0;
        temp_writes = 0;
        total_removes = 0;
    }

    core::SessionIO make_io(bool include_read = true) {
        core::SessionIO io{};
        if (include_read) {
            io.read_bytes = [this](std::string_view rel_path) {
                return backing.read_bytes(rel_path);
            };
        }
        io.write_atomic = [this](std::string_view rel_path, std::string_view bytes) {
            ++total_writes;
            if (rel_path == core::kSessionManifestRelPath) {
                ++manifest_writes;
            }
            if (rel_path.starts_with("temp/")) {
                ++temp_writes;
            }
            if (rel_path == ui::kSessionManifestBackupRelPath) {
                ++backup_writes;
                if (fail_backup_write) {
                    return false;
                }
            }
            return backing.write_atomic(rel_path, bytes);
        };
        io.remove = [this](std::string_view rel_path) {
            ++total_removes;
            return backing.remove(rel_path);
        };
        return io;
    }
};

ui::CoordinatorServices make_sandbox_services(core::SessionIO io,
                                              std::function<std::uint64_t()> clock = {}) {
    ui::CoordinatorServices services{};
    services.session_io = std::move(io);
    services.is_startup_enabled = []() { return false; };
    services.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    services.get_exe_path = []() { return std::wstring(L"C:\\Sandbox\\PinNotes.exe"); };
    services.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    services.open_hyperlink = [](std::string_view) { return false; };
    services.now_ms = std::move(clock);
    services.enable_tray = false;
    services.enable_file_watcher = false;
    return services;
}

struct WindowCleanupGuard {
    ui::AppCoordinator& coord;
    ui::MainWindow* main_win = nullptr;

    WindowCleanupGuard(ui::AppCoordinator& c, ui::MainWindow* w) noexcept
        : coord(c), main_win(w) {}

    ~WindowCleanupGuard() noexcept {
        coord.close_all_popouts();
        if (main_win != nullptr) {
            main_win->destroy();
        }
    }

    WindowCleanupGuard(const WindowCleanupGuard&) = delete;
    WindowCleanupGuard& operator=(const WindowCleanupGuard&) = delete;
};

struct TwinSandbox {
    test_platform::ScopedTempDir root;
    std::wstring appdata;
    std::wstring docs;
    std::wstring one_w;
    std::wstring two_w;
    std::wstring three_w;
    core::NoteId t1 = core::kInvalidNoteId;
    core::NoteId t2 = core::kInvalidNoteId;
    core::NoteId t3 = core::kInvalidNoteId;
    core::NoteId o1 = core::kInvalidNoteId;
    core::NoteId o2 = core::kInvalidNoteId;
    core::NoteId o3 = core::kInvalidNoteId;

    explicit TwinSandbox(std::wstring_view tag) : root(tag) {
        if (!root.valid()) {
            return;
        }
        appdata = root.create_subdir(L"appdata");
        docs = root.create_subdir(L"docs");
        one_w = join_path(docs, L"one.md");
        two_w = join_path(docs, L"two.md");
        three_w = join_path(docs, L"three.txt");
    }

    bool valid() const noexcept {
        return root.valid() && !appdata.empty() && !docs.empty();
    }

    std::string normalize_manifest(std::string raw, std::size_t* replacements_out = nullptr) const {
        const std::string escaped_root = escape_ini_value(wide_to_utf8_checked(root.path()));
        const std::size_t n = replace_all(raw, escaped_root, "<TWIN_ROOT>");
        if (replacements_out != nullptr) {
            *replacements_out = n;
        }
        return raw;
    }
};

bool seed_twin_sandbox(TwinSandbox& twin, HINSTANCE hinst) {
    if (!twin.valid()) {
        return false;
    }
    if (!test_platform::write_file_bytes(twin.one_w, "# One\r\n- [ ] Item\r\n") ||
        !test_platform::write_file_bytes(twin.two_w, "# Two\nBody\n") ||
        !test_platform::write_file_bytes(twin.three_w, "Plain log\r\nEntry\r\n")) {
        return false;
    }

    ui::AppCoordinator coord(make_sandbox_services(platform::make_session_io(twin.appdata)));
    if (!coord.init_graphics()) {
        return false;
    }
    twin.t1 = coord.create_temporary_note();
    twin.t2 = coord.create_temporary_note();
    twin.t3 = coord.create_temporary_note();
    coord.edit_note_body(twin.t1, "# T1\r\nDraft 1\r\n");
    coord.edit_note_body(twin.t2, "# T2\r\nDraft 2\r\n");
    coord.edit_note_body(twin.t3, "# T3\r\nDraft 3\r\n");
    if (!coord.flush_pending_temp_saves()) {
        return false;
    }

    const auto r1 = coord.open_file_from_path(wide_to_utf8_checked(twin.one_w));
    const auto r2 = coord.open_file_from_path(wide_to_utf8_checked(twin.two_w));
    const auto r3 = coord.open_file_from_path(wide_to_utf8_checked(twin.three_w));
    if (r1.status != ui::OpenFileStatus::Ok || r2.status != ui::OpenFileStatus::Ok ||
        r3.status != ui::OpenFileStatus::Ok) {
        return false;
    }
    twin.o1 = r1.note_id;
    twin.o2 = r2.note_id;
    twin.o3 = r3.note_id;

    if (!coord.store().reorder_note(twin.t3, 0) || !coord.store().reorder_note(twin.o3, 0)) {
        return false;
    }
    if (!coord.set_note_lock_mode(twin.t2, core::NoteLockMode::ViewOnly) ||
        !coord.set_note_lock_mode(twin.t3, core::NoteLockMode::ReadOnly) ||
        !coord.set_note_lock_mode(twin.o2, core::NoteLockMode::ViewOnly) ||
        !coord.set_note_lock_mode(twin.o3, core::NoteLockMode::ReadOnly)) {
        return false;
    }
    if (!coord.set_note_display_alias(twin.o1, "Spec \xE2\x80\x94 Alpha") ||
        !coord.set_note_display_alias(twin.o2, "Plan \xC3\xA9") ||
        !coord.set_note_display_alias(twin.o3, "Log \xE6\x97\xA5")) {
        return false;
    }
    if (!coord.set_viewer_font_size_dip(16)) {
        return false;
    }
    coord.set_active_note_id(twin.o1);

    core::MainWindowState main_state{};
    main_state.visible = false;
    main_state.layer = core::LayerMode::AlwaysOnTop;
    main_state.bounds = core::WindowBounds{100, 120, 980, 660};
    main_state.left_panel_collapsed = true;
    main_state.chapters_collapsed = false;
    main_state.left_panel_width_dip = 195;
    main_state.chapters_panel_width_dip = 305;
    coord.cache_main_window_state(main_state);

    ui::MainWindow main_win(coord);
    WindowCleanupGuard guard{coord, &main_win};
    if (!main_win.create(hinst, 0, false)) {
        return false;
    }

    const core::PopOutWindowState p_t1{twin.t1, core::LayerMode::Normal, {180, 150, 500, 420},
                                       false, 180};
    const core::PopOutWindowState p_o1{twin.o1, core::LayerMode::AlwaysOnTop, {220, 190, 540, 440},
                                       true, 250};
    const core::PopOutWindowState p_o2{twin.o2, core::LayerMode::DesktopPinned,
                                       {260, 230, 560, 460}, false, 310};
    const core::PopOutWindowState p_o3{twin.o3, core::LayerMode::Normal, {300, 270, 480, 380},
                                       false, 340};
    if (coord.open_or_focus_popout(twin.t1, &p_t1, false) == nullptr ||
        coord.open_or_focus_popout(twin.o1, &p_o1, false) == nullptr ||
        coord.open_or_focus_popout(twin.o2, &p_o2, false) == nullptr ||
        coord.open_or_focus_popout(twin.o3, &p_o3, false) == nullptr) {
        return false;
    }

    coord.prepare_for_quit();
    const bool saved = coord.save_session_manifest().ok;
    coord.close_all_popouts();
    main_win.destroy();
    return saved;
}

}  // namespace

TEST(Stage4_SessionRestore, FullLifecycleExactRoundTripMaximizedBoundsAndDiskRefresh) {
    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    test_platform::ScopedTempDir sandbox(L"S4_FullRoundTrip");
    REQUIRE(sandbox.valid());
    const std::wstring appdata = sandbox.create_subdir(L"appdata");
    const std::wstring docs = sandbox.create_subdir(L"docs");
    const std::wstring appdata_snap = sandbox.create_subdir(L"appdata_snap");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());
    REQUIRE(!appdata_snap.empty());

    const std::wstring alpha_w = join_path(docs, L"alpha.md");
    const std::wstring beta_w = join_path(docs, L"beta.txt");
    const std::wstring gamma_w = join_path(docs, L"gamma.md");
    const std::wstring gone_w = join_path(docs, L"gone.md");
    REQUIRE(test_platform::write_file_bytes(alpha_w, "# Alpha\r\nLine two\r\n"));
    REQUIRE(test_platform::write_file_bytes(beta_w, "plain beta\nline two\n"));
    REQUIRE(test_platform::write_file_bytes(gamma_w, "# Gamma \xC3\xA9\nDetails\n"));
    REQUIRE(test_platform::write_file_bytes(gone_w, "# Gone\r\nTemporary target\r\n"));

    core::NoteId t1 = core::kInvalidNoteId;
    core::NoteId t2 = core::kInvalidNoteId;
    core::NoteId t3 = core::kInvalidNoteId;
    core::NoteId o_alpha = core::kInvalidNoteId;
    core::NoteId o_beta = core::kInvalidNoteId;
    core::NoteId o_gamma = core::kInvalidNoteId;
    core::NoteId o_gone = core::kInvalidNoteId;
    core::WindowBounds pre_max_bounds{};
    core::WindowBounds pre_pop_alpha_bounds{};
    core::WindowBounds pre_pop_beta_bounds{};

    // Session 1: populate notes, reorder, locks, aliases, font, maximized hidden main, 4 pop-outs.
    {
        ui::AppCoordinator coord1(make_sandbox_services(platform::make_session_io(appdata)));
        REQUIRE(coord1.init_graphics());

        t1 = coord1.create_temporary_note();
        t2 = coord1.create_temporary_note();
        t3 = coord1.create_temporary_note();
        REQUIRE(t1 != core::kInvalidNoteId);
        REQUIRE(t2 != core::kInvalidNoteId);
        REQUIRE(t3 != core::kInvalidNoteId);

        const auto r_alpha = coord1.open_file_from_path(wide_to_utf8_checked(alpha_w));
        const auto r_beta = coord1.open_file_from_path(wide_to_utf8_checked(beta_w));
        const auto r_gamma = coord1.open_file_from_path(wide_to_utf8_checked(gamma_w));
        const auto r_gone = coord1.open_file_from_path(wide_to_utf8_checked(gone_w));
        REQUIRE(r_alpha.status == ui::OpenFileStatus::Ok);
        REQUIRE(r_beta.status == ui::OpenFileStatus::Ok);
        REQUIRE(r_gamma.status == ui::OpenFileStatus::Ok);
        REQUIRE(r_gone.status == ui::OpenFileStatus::Ok);
        o_alpha = r_alpha.note_id;
        o_beta = r_beta.note_id;
        o_gamma = r_gamma.note_id;
        o_gone = r_gone.note_id;

        CHECK(coord1.store().reorder_note(t3, 0));
        CHECK(coord1.store().reorder_note(o_gone, 0));
        CHECK(collect_ids_of_kind(coord1.store(), core::NoteKind::Temporary) ==
              (std::vector<core::NoteId>{t3, t1, t2}));
        CHECK(collect_ids_of_kind(coord1.store(), core::NoteKind::Opened) ==
              (std::vector<core::NoteId>{o_gone, o_alpha, o_beta, o_gamma}));

        CHECK(coord1.set_note_lock_mode(t1, core::NoteLockMode::ViewOnly));
        CHECK(coord1.set_note_lock_mode(t2, core::NoteLockMode::ReadOnly));
        CHECK(coord1.set_note_lock_mode(o_alpha, core::NoteLockMode::ViewOnly));
        CHECK(coord1.set_note_lock_mode(o_beta, core::NoteLockMode::ReadOnly));

        CHECK(coord1.set_note_display_alias(o_alpha, "Runbook"));
        CHECK(coord1.set_note_display_alias(o_gamma, "Scratch"));
        CHECK(coord1.set_viewer_font_size_dip(18));
        coord1.set_active_note_id(o_alpha);

        core::MainWindowState custom_main{};
        custom_main.visible = false;
        custom_main.layer = core::LayerMode::DesktopPinned;
        custom_main.bounds = core::WindowBounds{120, 140, 1020, 680};
        custom_main.left_panel_collapsed = true;
        custom_main.chapters_collapsed = true;
        custom_main.left_panel_width_dip = 268;
        custom_main.chapters_panel_width_dip = 290;
        coord1.cache_main_window_state(custom_main);

        ui::MainWindow main1(coord1);
        WindowCleanupGuard guard{coord1, &main1};
        REQUIRE(main1.create(hinst, 0, false));
        CHECK(::IsWindowVisible(main1.hwnd()) == FALSE);

        const core::MainWindowState captured = main1.capture_window_state();
        CHECK_EQ(captured.visible, false);
        CHECK_EQ(captured.layer, core::LayerMode::DesktopPinned);
        CHECK_EQ(captured.left_panel_collapsed, true);
        CHECK_EQ(captured.chapters_collapsed, true);
        CHECK_EQ(captured.left_panel_width_dip, 268);
        CHECK_EQ(captured.chapters_panel_width_dip, 290);

        pre_max_bounds = ui::capture_normal_window_bounds(main1.hwnd());
        const LONG_PTR style = ::GetWindowLongPtrW(main1.hwnd(), GWL_STYLE);
        ::SetWindowLongPtrW(main1.hwnd(), GWL_STYLE, style | WS_MAXIMIZE);
        ::SetWindowPos(main1.hwnd(), nullptr, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        CHECK(::IsWindowVisible(main1.hwnd()) == FALSE);
        CHECK(ui::capture_normal_window_bounds(main1.hwnd()) == pre_max_bounds);

        const core::PopOutWindowState st_alpha{o_alpha, core::LayerMode::AlwaysOnTop,
                                               {200, 180, 560, 460}, true, 310};
        const core::PopOutWindowState st_beta{o_beta, core::LayerMode::Normal,
                                              {260, 220, 500, 420}, false, 190};
        const core::PopOutWindowState st_t3{t3, core::LayerMode::DesktopPinned,
                                            {320, 260, 460, 360}, false, 210};
        const core::PopOutWindowState st_gamma{o_gamma, core::LayerMode::AlwaysOnTop,
                                               {360, 300, 480, 380}, true, 240};
        ui::PopOutWindow* p_alpha = coord1.open_or_focus_popout(o_alpha, &st_alpha, false);
        ui::PopOutWindow* p_beta = coord1.open_or_focus_popout(o_beta, &st_beta, false);
        REQUIRE(p_alpha != nullptr);
        REQUIRE(p_beta != nullptr);
        REQUIRE(coord1.open_or_focus_popout(t3, &st_t3, false) != nullptr);
        REQUIRE(coord1.open_or_focus_popout(o_gamma, &st_gamma, false) != nullptr);
        pre_pop_alpha_bounds = p_alpha->capture_window_state().bounds;
        pre_pop_beta_bounds = p_beta->capture_window_state().bounds;

        coord1.prepare_for_quit();
        CHECK(coord1.save_session_manifest().ok);
        coord1.close_all_popouts();
        main1.destroy();
    }

    const std::wstring manifest_path = join_path(appdata, L"session.ini");
    const auto ini_1_opt = platform::read_file_bytes(manifest_path);
    REQUIRE(ini_1_opt.has_value());
    const std::string& ini_1 = *ini_1_opt;
    CHECK(ini_1.find("format_version=1\n") != std::string::npos);
    CHECK(ini_1.find("main.visible=false\n") != std::string::npos);
    CHECK(ini_1.find("main.left_panel_collapsed=true\n") != std::string::npos);
    CHECK(ini_1.find("main.chapters_collapsed=true\n") != std::string::npos);
    CHECK(ini_1.find("main.left_panel_width=268\n") != std::string::npos);
    CHECK(ini_1.find("main.chapters_panel_width=290\n") != std::string::npos);
    CHECK(ini_1.find("viewer.font_size_dip=18\n") != std::string::npos);
    CHECK(ini_1.find("opened." + std::to_string(o_alpha) + ".alias=Runbook\n") !=
          std::string::npos);
    CHECK(ini_1.find("main.bounds=" + format_bounds_csv(pre_max_bounds) + "\n") !=
          std::string::npos);

    // Offline mutations between Session 1 and Session 2.
    REQUIRE(test_platform::write_file_bytes(alpha_w, "\xEF\xBB\xBF# Fresh Disk\n- [ ] Task\n"));
    REQUIRE(::DeleteFileW(gone_w.c_str()) != FALSE);
    const std::wstring t3_temp_path =
        join_path(appdata, L"temp\\" + std::to_wstring(t3) + L".md");
    REQUIRE(::DeleteFileW(t3_temp_path.c_str()) != FALSE);
    REQUIRE(test_platform::write_file_bytes(gamma_w, std::string("\xFF\xFE", 2)));

    // Session 2: cold-boot restore and verify every surviving invariant.
    std::string ini_2;
    {
        ui::AppCoordinator coord2(make_sandbox_services(platform::make_session_io(appdata)));
        REQUIRE(coord2.init_graphics());
        const core::SessionLoadResult load2 = coord2.load_and_hydrate_session();
        REQUIRE(load2.status == core::SessionLoadStatus::Ok);

        ui::MainWindow main2(coord2);
        WindowCleanupGuard guard{coord2, &main2};
        REQUIRE(main2.create(hinst, 0, false));
        CHECK_EQ(coord2.restore_pending_popouts(hinst, false), std::size_t{2});

        CHECK(collect_ids_of_kind(coord2.store(), core::NoteKind::Temporary) ==
              (std::vector<core::NoteId>{t1, t2}));
        CHECK(collect_ids_of_kind(coord2.store(), core::NoteKind::Opened) ==
              (std::vector<core::NoteId>{o_gone, o_alpha, o_beta}));
        CHECK_EQ(coord2.active_note_id(), o_alpha);

        const core::NoteRecord* r_t1 = coord2.store().find(t1);
        const core::NoteRecord* r_t2 = coord2.store().find(t2);
        const core::NoteRecord* r_a = coord2.store().find(o_alpha);
        const core::NoteRecord* r_b = coord2.store().find(o_beta);
        const core::NoteRecord* r_g = coord2.store().find(o_gone);
        REQUIRE(r_t1 != nullptr);
        REQUIRE(r_t2 != nullptr);
        REQUIRE(r_a != nullptr);
        REQUIRE(r_b != nullptr);
        REQUIRE(r_g != nullptr);
        CHECK_EQ(r_t1->lock_mode, core::NoteLockMode::ViewOnly);
        CHECK_EQ(r_t2->lock_mode, core::NoteLockMode::ReadOnly);
        CHECK_EQ(r_a->lock_mode, core::NoteLockMode::ViewOnly);
        CHECK_EQ(r_b->lock_mode, core::NoteLockMode::ReadOnly);
        CHECK_EQ(r_g->lock_mode, core::NoteLockMode::Unlocked);

        CHECK_EQ(r_a->display_alias, std::string("Runbook"));
        CHECK_EQ(r_a->body, std::string("# Fresh Disk\n- [ ] Task\n"));
        CHECK_EQ(r_a->has_utf8_bom, true);
        CHECK_EQ(r_a->line_ending, core::LineEnding::Lf);
        CHECK(r_a->sync.is_clean());

        CHECK_EQ(r_g->sync.missing, true);
        CHECK(r_g->body.empty());

        CHECK_EQ(main2.layer_mode(), core::LayerMode::DesktopPinned);
        CHECK_EQ(main2.is_left_panel_collapsed(), true);
        CHECK_EQ(main2.note_pane().chapters_collapsed(), true);
        CHECK_EQ(main2.left_panel_width_dip(), 268);
        CHECK_EQ(main2.chapters_panel_width_dip(), 290);
        CHECK_EQ(coord2.viewer_font_size_dip(), 18);
        CHECK(coord2.loaded_main_window_state().bounds == pre_max_bounds);

        CHECK_EQ(coord2.popout_count(), std::size_t{2});
        CHECK(coord2.find_popout(t3) == nullptr);
        CHECK(coord2.find_popout(o_gamma) == nullptr);
        ui::PopOutWindow* pop_a2 = coord2.find_popout(o_alpha);
        ui::PopOutWindow* pop_b2 = coord2.find_popout(o_beta);
        REQUIRE(pop_a2 != nullptr);
        REQUIRE(pop_b2 != nullptr);
        CHECK_EQ(pop_a2->layer_mode(), core::LayerMode::AlwaysOnTop);
        CHECK_EQ(pop_a2->note_pane().chapters_collapsed(), true);
        CHECK_EQ(pop_a2->chapters_panel_width_dip(), 310);
        CHECK(pop_a2->capture_window_state().bounds == pre_pop_alpha_bounds);
        CHECK_EQ(pop_b2->layer_mode(), core::LayerMode::Normal);
        CHECK_EQ(pop_b2->note_pane().chapters_collapsed(), false);
        CHECK_EQ(pop_b2->chapters_panel_width_dip(), 190);
        CHECK(pop_b2->capture_window_state().bounds == pre_pop_beta_bounds);

        coord2.prepare_for_quit();
        CHECK(coord2.save_session_manifest().ok);
        coord2.close_all_popouts();
        main2.destroy();
    }
    const auto ini_2_opt = platform::read_file_bytes(manifest_path);
    REQUIRE(ini_2_opt.has_value());
    ini_2 = *ini_2_opt;

    // Session 3: byte-for-byte manifest parity across cold relaunch.
    {
        ui::AppCoordinator coord3(make_sandbox_services(platform::make_session_io(appdata)));
        REQUIRE(coord3.init_graphics());
        REQUIRE(coord3.load_and_hydrate_session().status == core::SessionLoadStatus::Ok);
        ui::MainWindow main3(coord3);
        WindowCleanupGuard guard{coord3, &main3};
        REQUIRE(main3.create(hinst, 0, false));
        CHECK_EQ(coord3.restore_pending_popouts(hinst, false), std::size_t{2});
        coord3.prepare_for_quit();
        CHECK(coord3.save_session_manifest().ok);
        coord3.close_all_popouts();
        main3.destroy();
    }
    const auto ini_3_opt = platform::read_file_bytes(manifest_path);
    REQUIRE(ini_3_opt.has_value());
    CHECK_EQ(*ini_3_opt, ini_2);

    // Font-snapping manifest reload sub-check (15 -> 14, 17 -> 16, 99 -> 20).
    constexpr std::array<std::pair<int, int>, 3> kFontCases{{
        {15, 14},
        {17, 16},
        {99, 20},
    }};
    const std::wstring snap_ini_path = join_path(appdata_snap, L"session.ini");
    for (const auto& [raw_dip, expected_dip] : kFontCases) {
        const std::string raw_ini =
            "format_version=1\nviewer.font_size_dip=" + std::to_string(raw_dip) + "\n";
        REQUIRE(test_platform::write_file_bytes(snap_ini_path, raw_ini));
        ui::AppCoordinator snap_coord(
            make_sandbox_services(platform::make_session_io(appdata_snap)));
        REQUIRE(snap_coord.init_graphics());
        REQUIRE(snap_coord.load_and_hydrate_session().status == core::SessionLoadStatus::Ok);
        CHECK_EQ(snap_coord.viewer_font_size_dip(), expected_dip);
        CHECK_EQ(snap_coord.font_loader().base_body_font_dip(), static_cast<float>(expected_dip));
    }
}

TEST(Stage4_SessionRestore, FiveGenerationTwinDeterminismAndExtremeManifestBounds) {
    HINSTANCE hinst = ::GetModuleHandleW(nullptr);

    // Part A: extreme manifest bounds, invalid sizes, midpoint font snapping, and orphan pruning.
    {
        test_platform::ScopedTempDir sandbox(L"S4_ExtremeBounds");
        REQUIRE(sandbox.valid());
        const std::wstring appdata = sandbox.create_subdir(L"appdata");
        const std::wstring docs = sandbox.create_subdir(L"docs");
        REQUIRE(!appdata.empty());
        REQUIRE(!docs.empty());

        const core::SessionIO raw_io = platform::make_session_io(appdata);
        REQUIRE(raw_io.write_atomic("temp/1.md", "# Keep\r\n"));
        const std::string missing_u8 = wide_to_utf8_checked(join_path(docs, L"missing.md"));
        const std::string ini =
            "format_version=1\n"
            "next_note_id=10\n"
            "active_note_id=1\n"
            "main.bounds=-32000,-32000,1,1\n"
            "main.left_panel_width=0\n"
            "main.chapters_panel_width=999\n"
            "viewer.font_size_dip=15\n"
            "temp.order=1,2\n"
            "temp.1.title=Keep\n"
            "temp.2.title=Gone\n"
            "opened.order=3\n"
            "opened.3.path=" + escape_ini_value(missing_u8) + "\n"
            "popout.order=1,2\n"
            "popout.1.bounds=10,20,0,-5\n"
            "popout.1.chapters_panel_width=139\n"
            "popout.2.bounds=100,100,120,90\n";
        REQUIRE(raw_io.write_atomic(core::kSessionManifestRelPath, ini));

        ui::AppCoordinator coord(make_sandbox_services(platform::make_session_io(appdata)));
        REQUIRE(coord.init_graphics());
        std::vector<std::string> warnings;
        const core::SessionLoadResult load_res = coord.load_and_hydrate_session(&warnings);
        REQUIRE(load_res.status == core::SessionLoadStatus::Ok);
        CHECK(!warnings.empty());

        REQUIRE(coord.pending_popout_states().size() == std::size_t{1});
        CHECK(coord.pending_popout_states()[0].bounds == (core::WindowBounds{160, 160, 520, 480}));

        ui::MainWindow main_win(coord);
        WindowCleanupGuard guard{coord, &main_win};
        REQUIRE(main_win.create(hinst, 0, false));
        CHECK_EQ(coord.restore_pending_popouts(hinst, false), std::size_t{1});

        CHECK_EQ(main_win.left_panel_width_dip(), core::kDefaultLeftPanelWidthDip);
        CHECK_EQ(main_win.chapters_panel_width_dip(), core::kMaxChaptersPanelWidthDip);
        CHECK_EQ(coord.viewer_font_size_dip(), 14);
        CHECK_EQ(coord.font_loader().base_body_font_dip(), 14.0f);

        const core::WindowBounds main_bounds = ui::capture_normal_window_bounds(main_win.hwnd());
        CHECK(main_bounds.width >= kMinMainWidthDip);
        CHECK(main_bounds.height >= kMinMainHeightDip);

        CHECK_EQ(coord.popout_count(), std::size_t{1});
        CHECK(coord.find_popout(2) == nullptr);
        ui::PopOutWindow* pop1 = coord.find_popout(1);
        REQUIRE(pop1 != nullptr);
        CHECK_EQ(pop1->chapters_panel_width_dip(), core::kMinChaptersPanelWidthDip);
        const core::WindowBounds pop_bounds = ui::capture_normal_window_bounds(pop1->hwnd());
        CHECK(pop_bounds.width >= kMinPopOutWidthDip);
        CHECK(pop_bounds.height >= kMinPopOutHeightDip);

        const core::NoteRecord* opened3 = coord.store().find(3);
        REQUIRE(opened3 != nullptr);
        CHECK_EQ(opened3->sync.missing, true);

        coord.close_all_popouts();
        main_win.destroy();
    }

    // Part B: 5-generation twin determinism across identical sandboxes.
    TwinSandbox twin_a(L"S4_TwinA");
    TwinSandbox twin_b(L"S4_TwinB");
    REQUIRE(seed_twin_sandbox(twin_a, hinst));
    REQUIRE(seed_twin_sandbox(twin_b, hinst));

    auto run_gen = [&](TwinSandbox& twin, int gen) -> std::string {
        ui::AppCoordinator coord(make_sandbox_services(platform::make_session_io(twin.appdata)));
        if (!coord.init_graphics()) {
            return {};
        }
        const core::SessionLoadResult load = coord.load_and_hydrate_session();
        CHECK_EQ(load.status, core::SessionLoadStatus::Ok);
        ui::MainWindow main_win(coord);
        WindowCleanupGuard guard{coord, &main_win};
        if (!main_win.create(hinst, 0, false)) {
            return {};
        }
        CHECK_EQ(coord.restore_pending_popouts(hinst, false), std::size_t{4});

        if (gen == 3) {
            const core::NoteRecord* o1 = coord.store().find(twin.o1);
            if (o1 != nullptr) {
                CHECK_EQ(o1->body, std::string("# Gen3 Edit\nUpdated line\n"));
                CHECK_EQ(o1->line_ending, core::LineEnding::Lf);
                CHECK(o1->sync.is_clean());
            } else {
                CHECK(o1 != nullptr);
            }
        } else if (gen == 4) {
            const core::NoteRecord* o2 = coord.store().find(twin.o2);
            if (o2 != nullptr) {
                CHECK_EQ(o2->sync.missing, true);
                CHECK_EQ(o2->display_alias, std::string("Plan \xC3\xA9"));
                CHECK_EQ(o2->lock_mode, core::NoteLockMode::ViewOnly);
            } else {
                CHECK(o2 != nullptr);
            }
            CHECK(collect_ids_of_kind(coord.store(), core::NoteKind::Opened) ==
                  (std::vector<core::NoteId>{twin.o3, twin.o1, twin.o2}));
        }

        coord.prepare_for_quit();
        CHECK(coord.save_session_manifest().ok);
        coord.close_all_popouts();
        main_win.destroy();
        const auto bytes = platform::read_file_bytes(join_path(twin.appdata, L"session.ini"));
        return bytes.has_value() ? *bytes : std::string{};
    };

    std::string twin_a_prev_raw;
    for (int gen = 1; gen <= 5; ++gen) {
        if (gen == 3) {
            REQUIRE(test_platform::write_file_bytes(twin_a.one_w, "# Gen3 Edit\nUpdated line\n"));
            REQUIRE(test_platform::write_file_bytes(twin_b.one_w, "# Gen3 Edit\nUpdated line\n"));
        } else if (gen == 4) {
            REQUIRE(::DeleteFileW(twin_a.two_w.c_str()) != FALSE);
            REQUIRE(::DeleteFileW(twin_b.two_w.c_str()) != FALSE);
        }

        const std::string raw_a = run_gen(twin_a, gen);
        const std::string raw_b = run_gen(twin_b, gen);
        REQUIRE(!raw_a.empty());
        REQUIRE(!raw_b.empty());

        std::size_t rep_a = 0;
        std::size_t rep_b = 0;
        const std::string norm_a = twin_a.normalize_manifest(raw_a, &rep_a);
        const std::string norm_b = twin_b.normalize_manifest(raw_b, &rep_b);
        CHECK(rep_a > 0u);
        CHECK_EQ(rep_a, rep_b);
        CHECK_EQ(norm_a, norm_b);

        if (gen == 2 || gen == 5) {
            CHECK_EQ(raw_a, twin_a_prev_raw);
        }
        twin_a_prev_raw = raw_a;
    }
}

TEST(Stage4_SessionRestore, CorruptAndUnsupportedManifest_PreservesFilesAndOneShotBackup) {
    struct CorruptCase {
        const wchar_t* tag;
        std::string manifest_bytes;
        core::SessionLoadStatus expected_status;
    };
    const std::array<CorruptCase, 3> cases{{
        {L"S4_EmptyIni", std::string{}, core::SessionLoadStatus::Corrupt},
        {L"S4_BinaryIni", std::string("\xFF\xFE\x00\x01", 4), core::SessionLoadStatus::Corrupt},
        {L"S4_FutureIni", std::string("format_version=99\nfuture.key=opaque\n"),
         core::SessionLoadStatus::UnsupportedVersion},
    }};
    constexpr std::string_view kPreExistingTemp = "PRE_EXISTING_TEMP\r\n";

    for (const CorruptCase& tc : cases) {
        test_platform::ScopedTempDir sandbox(tc.tag);
        REQUIRE(sandbox.valid());
        const std::wstring appdata = sandbox.create_subdir(L"appdata");
        REQUIRE(!appdata.empty());

        const std::wstring ini_path = join_path(appdata, L"session.ini");
        const std::wstring bak_path = join_path(appdata, L"session.ini.bak");
        const std::wstring temp1_path = join_path(appdata, L"temp\\1.md");
        const core::SessionIO seed_io = platform::make_session_io(appdata);
        REQUIRE(seed_io.write_atomic("temp/1.md", kPreExistingTemp));
        REQUIRE(test_platform::write_file_bytes(ini_path, tc.manifest_bytes));

        SessionIoProbe probe(appdata);
        ui::AppCoordinator coord(make_sandbox_services(probe.make_io(true)));
        const core::SessionLoadResult load_res = coord.load_and_hydrate_session();
        CHECK_EQ(load_res.status, tc.expected_status);
        CHECK_EQ(probe.total_writes, std::size_t{0});
        CHECK_EQ(probe.total_removes, std::size_t{0});

        const auto ini_after_boot = platform::read_file_bytes(ini_path);
        const auto temp_after_boot = platform::read_file_bytes(temp1_path);
        REQUIRE(ini_after_boot.has_value());
        REQUIRE(temp_after_boot.has_value());
        CHECK_EQ(*ini_after_boot, tc.manifest_bytes);
        CHECK_EQ(*temp_after_boot, std::string(kPreExistingTemp));
        CHECK(!platform::read_file_bytes(bak_path).has_value());
        CHECK(!coord.store().notes().empty());
        CHECK(coord.active_note_id() != core::kInvalidNoteId);

        // Fault-inject backup write failure: manifest must stay untouched and backup absent.
        probe.fail_backup_write = true;
        const core::SessionSaveResult fail_save = coord.save_session_manifest();
        CHECK_EQ(fail_save.ok, false);
        CHECK_EQ(fail_save.code, core::SessionSaveError::IoFailed);
        const auto ini_after_fail = platform::read_file_bytes(ini_path);
        REQUIRE(ini_after_fail.has_value());
        CHECK_EQ(*ini_after_fail, tc.manifest_bytes);
        CHECK(!platform::read_file_bytes(bak_path).has_value());

        // Clear fault: first successful save creates exact one-shot backup & valid v1 manifest.
        probe.fail_backup_write = false;
        const core::SessionSaveResult ok_save = coord.save_session_manifest();
        CHECK_EQ(ok_save.ok, true);
        const auto bak_bytes = platform::read_file_bytes(bak_path);
        const auto new_ini = platform::read_file_bytes(ini_path);
        REQUIRE(bak_bytes.has_value());
        REQUIRE(new_ini.has_value());
        CHECK_EQ(*bak_bytes, tc.manifest_bytes);
        const core::ManifestParseResult parsed = core::parse_manifest(*new_ini);
        CHECK_EQ(parsed.status, core::ManifestStatus::Ok);
        CHECK_EQ(parsed.snapshot.format_version, core::kSessionFormatVersion);

        // Subsequent saves must never overwrite session.ini.bak.
        REQUIRE(coord.create_temporary_note() != core::kInvalidNoteId);
        CHECK(coord.save_session_manifest().ok);
        CHECK(coord.save_session_manifest().ok);
        const auto bak_after_more = platform::read_file_bytes(bak_path);
        REQUIRE(bak_after_more.has_value());
        CHECK_EQ(*bak_after_more, tc.manifest_bytes);
    }

    // Subcase 4: Partial SessionIO (null read_bytes + sandboxed write/remove) must stay
    // sandboxed inside AppCoordinator and return IoError without falling back to real %APPDATA%.
    {
        test_platform::ScopedTempDir sandbox(L"S4_IoErrorIni");
        REQUIRE(sandbox.valid());
        const std::wstring appdata = sandbox.create_subdir(L"appdata");
        REQUIRE(!appdata.empty());

        const std::wstring ini_path = join_path(appdata, L"session.ini");
        const std::wstring bak_path = join_path(appdata, L"session.ini.bak");
        const std::wstring temp1_path = join_path(appdata, L"temp\\1.md");
        const core::SessionIO seed_io = platform::make_session_io(appdata);
        REQUIRE(seed_io.write_atomic("temp/1.md", kPreExistingTemp));
        REQUIRE(test_platform::write_file_bytes(ini_path, "format_version=1\n"));

        SessionIoProbe probe(appdata);
        ui::AppCoordinator coord(make_sandbox_services(probe.make_io(false)));
        const core::SessionLoadResult load_res = coord.load_and_hydrate_session();
        CHECK_EQ(load_res.status, core::SessionLoadStatus::IoError);
        CHECK_EQ(probe.total_writes, std::size_t{0});
        CHECK_EQ(probe.total_removes, std::size_t{0});
        const core::SessionSaveResult save_res = coord.save_session_manifest();
        CHECK_EQ(save_res.ok, false);
        CHECK_EQ(save_res.code, core::SessionSaveError::MissingCallback);
        CHECK_EQ(probe.total_writes, std::size_t{0});
        CHECK_EQ(probe.total_removes, std::size_t{0});
        CHECK_EQ(platform::read_file_bytes(ini_path).value_or(""),
                 std::string("format_version=1\n"));
        CHECK_EQ(platform::read_file_bytes(temp1_path).value_or(""),
                 std::string(kPreExistingTemp));
        CHECK(!platform::read_file_bytes(bak_path).has_value());
    }
}

TEST(Stage4_SessionRestore,
     CorruptBoot_PendingTempFlushBeforeManifestSave_DoesNotClobberTempFile) {
    test_platform::ScopedTempDir sandbox(L"S4_CorruptFlush");
    REQUIRE(sandbox.valid());
    const std::wstring appdata = sandbox.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    const std::wstring ini_path = join_path(appdata, L"session.ini");
    const std::wstring temp1_path = join_path(appdata, L"temp\\1.md");
    const core::SessionIO seed_io = platform::make_session_io(appdata);
    REQUIRE(seed_io.write_atomic("temp/1.md", "FUTURE_TEMP_DATA"));
    REQUIRE(test_platform::write_file_bytes(ini_path, "format_version=99\nfuture.key=opaque\n"));

    ui::AppCoordinator coord(make_sandbox_services(platform::make_session_io(appdata)));
    const core::SessionLoadResult load_res = coord.load_and_hydrate_session();
    CHECK_EQ(load_res.status, core::SessionLoadStatus::UnsupportedVersion);
    CHECK_EQ(platform::read_file_bytes(temp1_path).value_or(""), std::string("FUTURE_TEMP_DATA"));

    REQUIRE(coord.edit_note_body(1, "new draft") > 0u);
    (void)coord.flush_pending_temp_saves();

    const auto temp_after_flush = platform::read_file_bytes(temp1_path);
    REQUIRE(temp_after_flush.has_value());
    CHECK_EQ(*temp_after_flush, std::string("FUTURE_TEMP_DATA"));
}

TEST(Stage4_SessionRestore, SessionSaveTriggers_LiveDragCancelledEndSessionAndTxtToggle_ZeroWrites) {
    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    test_platform::ScopedTempDir sandbox(L"S4_ZeroWrites");
    REQUIRE(sandbox.valid());
    const std::wstring appdata = sandbox.create_subdir(L"appdata");
    const std::wstring docs = sandbox.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());

    const std::wstring txt_w = join_path(docs, L"plain.txt");
    REQUIRE(test_platform::write_file_bytes(txt_w, "plain text\r\n"));

    SessionIoProbe probe(appdata);
    ui::AppCoordinator coord(make_sandbox_services(probe.make_io(true)));
    REQUIRE(coord.init_graphics());

    const core::NoteId t1 = coord.create_temporary_note();
    REQUIRE(t1 != core::kInvalidNoteId);
    const auto open_res = coord.open_file_from_path(wide_to_utf8_checked(txt_w));
    REQUIRE(open_res.status == ui::OpenFileStatus::Ok);
    const core::NoteId o_txt = open_res.note_id;

    ui::MainWindow main_win(coord);
    WindowCleanupGuard guard{coord, &main_win};
    REQUIRE(main_win.create(hinst, 0, false));
    ui::PopOutWindow* pop_txt = coord.open_or_focus_popout(o_txt, nullptr, false);
    REQUIRE(pop_txt != nullptr);

    main_win.select_note(t1);
    REQUIRE(coord.edit_note_body(t1, "pending edit") > 0u);
    REQUIRE(coord.has_pending_temp_saves());

    probe.reset_counts();
    ::SendMessageW(main_win.hwnd(), WM_MOVE, 0, test_platform::pack_client_lparam(150, 160));
    ::SendMessageW(main_win.hwnd(), WM_SIZE, SIZE_RESTORED,
                   test_platform::pack_client_lparam(800, 600));
    ::SendMessageW(pop_txt->hwnd(), WM_MOVE, 0, test_platform::pack_client_lparam(220, 190));
    ::SendMessageW(pop_txt->hwnd(), WM_SIZE, SIZE_RESTORED,
                   test_platform::pack_client_lparam(520, 440));
    CHECK_EQ(probe.manifest_writes, std::size_t{0});

    ::SendMessageW(main_win.hwnd(), WM_ENDSESSION, FALSE, 0);
    ::SendMessageW(pop_txt->hwnd(), WM_ENDSESSION, FALSE, 0);
    CHECK_EQ(probe.manifest_writes, std::size_t{0});
    CHECK_EQ(coord.has_pending_temp_saves(), true);

    main_win.select_note(o_txt);
    probe.reset_counts();
    CHECK(main_win.handle_shortcut(VK_OEM_5, true, false));
    CHECK(pop_txt->handle_shortcut(VK_OEM_5, true, false));
    CHECK_EQ(probe.manifest_writes, std::size_t{0});

    coord.close_all_popouts();
    main_win.destroy();
}

TEST(Stage4_SessionRestore,
     SessionSaveTriggers_ExitSizeMoveEndSessionChaptersAndLayer_PersistManifest) {
    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    test_platform::ScopedTempDir sandbox(L"S4_CommitWrites");
    REQUIRE(sandbox.valid());
    const std::wstring appdata = sandbox.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    SessionIoProbe probe(appdata);
    const core::SessionIO reload_io = platform::make_session_io(appdata);
    ui::AppCoordinator coord(make_sandbox_services(probe.make_io(true)));
    REQUIRE(coord.init_graphics());

    const core::NoteId t1 = coord.create_temporary_note();
    REQUIRE(t1 != core::kInvalidNoteId);
    REQUIRE(coord.edit_note_body(t1, "# Heading\r\nBody\r\n") > 0u);
    REQUIRE(coord.flush_pending_temp_saves());
    const std::wstring temp1_path =
        join_path(appdata, L"temp\\" + std::to_wstring(t1) + L".md");

    ui::MainWindow main_win(coord);
    WindowCleanupGuard guard{coord, &main_win};
    REQUIRE(main_win.create(hinst, 0, false));
    ui::PopOutWindow* pop = coord.open_or_focus_popout(t1, nullptr, false);
    REQUIRE(pop != nullptr);

    // 1. MainWindow WM_EXITSIZEMOVE persists updated main.bounds.
    probe.reset_counts();
    ::SetWindowPos(main_win.hwnd(), nullptr, 150, 170, 900, 620, SWP_NOZORDER | SWP_NOACTIVATE);
    ::SendMessageW(main_win.hwnd(), WM_EXITSIZEMOVE, 0, 0);
    const core::WindowBounds expected_main_bounds = ui::capture_normal_window_bounds(main_win.hwnd());
    CHECK(probe.manifest_writes >= std::size_t{1});
    {
        const core::SessionLoadResult reloaded = core::load_session(reload_io);
        REQUIRE(reloaded.status == core::SessionLoadStatus::Ok);
        CHECK(reloaded.snapshot.main_window.bounds == expected_main_bounds);
    }

    // 2. PopOutWindow WM_EXITSIZEMOVE persists updated popout bounds.
    probe.reset_counts();
    ::SetWindowPos(pop->hwnd(), nullptr, 240, 210, 560, 440, SWP_NOZORDER | SWP_NOACTIVATE);
    ::SendMessageW(pop->hwnd(), WM_EXITSIZEMOVE, 0, 0);
    const core::WindowBounds expected_pop_bounds = ui::capture_normal_window_bounds(pop->hwnd());
    CHECK(probe.manifest_writes >= std::size_t{1});
    {
        const core::SessionLoadResult reloaded = core::load_session(reload_io);
        REQUIRE(reloaded.status == core::SessionLoadStatus::Ok);
        const core::PopOutWindowState* p_st = find_popout_state(reloaded.snapshot, t1);
        REQUIRE(p_st != nullptr);
        CHECK(p_st->bounds == expected_pop_bounds);
    }

    // 3. Ctrl+\ Chapters collapse persists on both MainWindow and PopOutWindow.
    probe.reset_counts();
    CHECK(main_win.handle_shortcut(VK_OEM_5, true, false));
    CHECK(probe.manifest_writes >= std::size_t{1});
    {
        const core::SessionLoadResult reloaded = core::load_session(reload_io);
        REQUIRE(reloaded.status == core::SessionLoadStatus::Ok);
        CHECK_EQ(reloaded.snapshot.main_window.chapters_collapsed, true);
    }

    probe.reset_counts();
    CHECK(pop->handle_shortcut(VK_OEM_5, true, false));
    CHECK(probe.manifest_writes >= std::size_t{1});
    {
        const core::SessionLoadResult reloaded = core::load_session(reload_io);
        REQUIRE(reloaded.status == core::SessionLoadStatus::Ok);
        const core::PopOutWindowState* p_st = find_popout_state(reloaded.snapshot, t1);
        REQUIRE(p_st != nullptr);
        CHECK_EQ(p_st->chapters_collapsed, true);
    }

    // 4. Ctrl+Shift+L Layer Mode cycle persists AlwaysOnTop on both windows.
    probe.reset_counts();
    CHECK(main_win.handle_shortcut('L', true, true));
    CHECK(probe.manifest_writes >= std::size_t{1});
    {
        const core::SessionLoadResult reloaded = core::load_session(reload_io);
        REQUIRE(reloaded.status == core::SessionLoadStatus::Ok);
        CHECK_EQ(reloaded.snapshot.main_window.layer, core::LayerMode::AlwaysOnTop);
    }

    probe.reset_counts();
    CHECK(pop->handle_shortcut('L', true, true));
    CHECK(probe.manifest_writes >= std::size_t{1});
    {
        const core::SessionLoadResult reloaded = core::load_session(reload_io);
        REQUIRE(reloaded.status == core::SessionLoadStatus::Ok);
        const core::PopOutWindowState* p_st = find_popout_state(reloaded.snapshot, t1);
        REQUIRE(p_st != nullptr);
        CHECK_EQ(p_st->layer, core::LayerMode::AlwaysOnTop);
    }

    // 5. WM_ENDSESSION(TRUE) flushes pending temp save and persists manifest on both windows.
    REQUIRE(coord.edit_note_body(t1, "# Heading\r\nFlush Main\r\n") > 0u);
    REQUIRE(coord.has_pending_temp_saves());
    probe.reset_counts();
    ::SendMessageW(main_win.hwnd(), WM_ENDSESSION, TRUE, 0);
    CHECK_EQ(coord.has_pending_temp_saves(), false);
    CHECK_EQ(platform::read_file_bytes(temp1_path).value_or(""),
             std::string("# Heading\r\nFlush Main\r\n"));
    CHECK(probe.manifest_writes >= std::size_t{1});

    REQUIRE(coord.edit_note_body(t1, "# Heading\r\nFlush Pop\r\n") > 0u);
    REQUIRE(coord.has_pending_temp_saves());
    probe.reset_counts();
    ::SendMessageW(pop->hwnd(), WM_ENDSESSION, TRUE, 0);
    CHECK_EQ(coord.has_pending_temp_saves(), false);
    CHECK_EQ(platform::read_file_bytes(temp1_path).value_or(""),
             std::string("# Heading\r\nFlush Pop\r\n"));
    CHECK(probe.manifest_writes >= std::size_t{1});

    coord.close_all_popouts();
    main_win.destroy();
}

TEST(Stage4_SessionRestore, MultiWindowSync_LockViewOnlySaveAsRebindAndCollisionCascade) {
    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    test_platform::ScopedTempDir sandbox(L"S4_MultiWindow");
    REQUIRE(sandbox.valid());
    const std::wstring appdata = sandbox.create_subdir(L"appdata");
    const std::wstring docs = sandbox.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());

    const std::wstring target_md_w = join_path(docs, L"target.md");
    const std::wstring locked_ro_w = join_path(docs, L"locked_ro.txt");
    const std::wstring promoted_txt_w = join_path(docs, L"promoted.txt");
    const std::string target_md_u8 = wide_to_utf8_checked(target_md_w);
    const std::string locked_ro_u8 = wide_to_utf8_checked(locked_ro_w);
    const std::string promoted_txt_u8 = wide_to_utf8_checked(promoted_txt_w);
    REQUIRE(test_platform::write_file_bytes(target_md_w, "# Target\r\n"));
    REQUIRE(test_platform::write_file_bytes(locked_ro_w, "Protected\r\n"));

    std::uint64_t clock_ms = 1000;
    ui::AppCoordinator coord(make_sandbox_services(
        platform::make_session_io(appdata), [&clock_ms]() { return clock_ms; }));
    REQUIRE(coord.init_graphics());

    const core::NoteId t1 = coord.create_temporary_note();
    REQUIRE(t1 != core::kInvalidNoteId);
    REQUIRE(coord.edit_note_body(t1, "# Title\r\n- [ ] Task\r\n") > 0u);
    REQUIRE(coord.flush_pending_temp_saves());
    const std::wstring temp_t1_path =
        join_path(appdata, L"temp\\" + std::to_wstring(t1) + L".md");

    const auto open_t = coord.open_file_from_path(target_md_u8);
    const auto open_ro = coord.open_file_from_path(locked_ro_u8);
    REQUIRE(open_t.status == ui::OpenFileStatus::Ok);
    REQUIRE(open_ro.status == ui::OpenFileStatus::Ok);
    const core::NoteId o2 = open_t.note_id;
    const core::NoteId o_ro = open_ro.note_id;
    REQUIRE(coord.set_note_lock_mode(o_ro, core::NoteLockMode::ReadOnly));

    ui::MainWindow main_win(coord);
    WindowCleanupGuard guard{coord, &main_win};
    REQUIRE(main_win.create(hinst, 0, false));
    main_win.select_note(t1);
    main_win.note_pane().set_edit_mode(coord.store(), true);
    REQUIRE(main_win.note_pane().is_edit_mode());

    ui::PopOutWindow* pop_t1 = coord.open_or_focus_popout(t1, nullptr, false);
    ui::PopOutWindow* pop_o2 = coord.open_or_focus_popout(o2, nullptr, false);
    ui::PopOutWindow* pop_ro = coord.open_or_focus_popout(o_ro, nullptr, false);
    REQUIRE(pop_t1 != nullptr);
    REQUIRE(pop_o2 != nullptr);
    REQUIRE(pop_ro != nullptr);

    // Step 1: locking T1 to ViewOnly flushes pending edit and forces both windows out of Edit Mode.
    REQUIRE(coord.edit_note_body(t1, "# Title\r\n- [ ] Edited\r\n") > 0u);
    REQUIRE(coord.has_pending_temp_saves());
    CHECK(coord.set_note_lock_mode(t1, core::NoteLockMode::ViewOnly));
    CHECK_EQ(coord.has_pending_temp_saves(), false);
    CHECK(platform::read_file_bytes(temp_t1_path).value_or("").find("- [ ] Edited\r\n") !=
          std::string::npos);
    CHECK_EQ(main_win.note_pane().is_edit_mode(), false);
    CHECK(pop_t1->handle_shortcut('E', true, false));
    CHECK_EQ(pop_t1->note_pane().is_edit_mode(), false);

    // Step 2: View-Mode checkbox toggle updates store, disk, and MainWindow revision.
    test_platform::OffscreenDib dib_pop(520, 480);
    REQUIRE(dib_pop.valid());
    pop_t1->paint_to_dc(dib_pop.dc.get());
    const auto& pop_targets = pop_t1->note_pane().view_layout().checkbox_targets;
    REQUIRE(!pop_targets.empty());
    const core::NoteRecord* rec_before_toggle = coord.store().find(t1);
    REQUIRE(rec_before_toggle != nullptr);
    const core::CheckboxToggleResult toggle_res = coord.toggle_checkbox(
        t1, rec_before_toggle->content_revision, pop_targets[0].mark_offset);
    CHECK_EQ(toggle_res.patched, true);
    const core::NoteRecord* rec_after_toggle = coord.store().find(t1);
    REQUIRE(rec_after_toggle != nullptr);
    CHECK(rec_after_toggle->body.find("- [x] Edited\r\n") != std::string::npos);
    CHECK_EQ(platform::read_file_bytes(temp_t1_path).value_or(""),
             std::string("# Title\r\n- [x] Edited\r\n"));

    test_platform::OffscreenDib dib_main(960, 640);
    REQUIRE(dib_main.valid());
    main_win.paint_to_dc(dib_main.dc.get());
    const auto& main_targets = main_win.note_pane().view_layout().checkbox_targets;
    REQUIRE(!main_targets.empty());
    CHECK_EQ(main_targets[0].checked, true);

    // Step 3: Save As colliding with ReadOnly peer is rejected before touching disk or windows.
    const ui::SaveAsOutcome ro_collide = coord.save_note_as(t1, locked_ro_u8);
    CHECK_EQ(ro_collide.ok, false);
    CHECK_EQ(platform::read_file_bytes(locked_ro_w).value_or(""), std::string("Protected\r\n"));
    CHECK(coord.store().find(t1) != nullptr);
    CHECK(coord.store().find(o_ro) != nullptr);
    CHECK_EQ(coord.popout_count(), std::size_t{3});

    // Step 4: unlock, dirty pending temp edit, promote T1 to promoted.txt (.md -> .txt).
    CHECK(coord.set_note_lock_mode(t1, core::NoteLockMode::Unlocked));
    REQUIRE(coord.edit_note_body(t1, "# Title\r\n- [x] PrePromote\r\n") > 0u);
    REQUIRE(coord.has_pending_temp_saves());
    const ui::SaveAsOutcome promoted = coord.save_note_as(t1, promoted_txt_u8);
    REQUIRE(promoted.ok);
    CHECK_EQ(promoted.commit.format_changed, true);
    CHECK_EQ(promoted.commit.obsolete_temp_file_id, t1);
    CHECK(!platform::read_file_bytes(temp_t1_path).has_value());
    CHECK_EQ(coord.has_pending_temp_saves(), false);
    const core::NoteRecord* rec_promoted = coord.store().find(t1);
    REQUIRE(rec_promoted != nullptr);
    CHECK(rec_promoted->display_alias.empty());
    CHECK_EQ(main_win.note_pane().shows_chapters_panel(coord.store()), false);
    CHECK_EQ(pop_t1->shows_chapters_panel(), false);
    const std::string old_promoted_key = rec_promoted->canonical_key;

    // Step 5: set alias, select O2, rebind T1 onto target.md (evicting O2, .txt -> .md).
    CHECK(coord.set_note_display_alias(t1, "Promoted Spec"));
    main_win.select_note(o2);
    const ui::SaveAsOutcome rebound = coord.save_note_as(t1, target_md_u8);
    REQUIRE(rebound.ok);
    coord.reap_retired_popouts();
    CHECK(coord.store().find(o2) == nullptr);
    CHECK(coord.find_popout(o2) == nullptr);
    CHECK_EQ(coord.active_note_id(), t1);
    const core::NoteRecord* rec_rebound = coord.store().find(t1);
    REQUIRE(rec_rebound != nullptr);
    CHECK_EQ(rec_rebound->display_alias, std::string("Promoted Spec"));
    CHECK_EQ(main_win.note_pane().shows_chapters_panel(coord.store()), true);
    CHECK_EQ(pop_t1->shows_chapters_panel(), true);

    REQUIRE(::DeleteFileW(promoted_txt_w.c_str()) != FALSE);
    const std::vector<std::string> old_keys{old_promoted_key};
    (void)coord.process_dirty_keys(old_keys, clock_ms);
    CHECK_EQ(coord.store().find(t1)->sync.missing, false);

    // Step 6: past 2000ms self-write TTL, external BOM+LF rewrite auto-reloads cleanly.
    const std::string t1_key = coord.store().find(t1)->canonical_key;
    clock_ms = 5000;
    REQUIRE(test_platform::write_file_bytes(target_md_w, "\xEF\xBB\xBF# External\n- [x] Done\n"));
    const std::vector<std::string> t1_keys{t1_key};
    (void)coord.process_dirty_keys(t1_keys, clock_ms);
    const core::NoteRecord* rec_reloaded = coord.store().find(t1);
    REQUIRE(rec_reloaded != nullptr);
    CHECK_EQ(rec_reloaded->body, std::string("# External\n- [x] Done\n"));
    CHECK_EQ(rec_reloaded->has_utf8_bom, true);
    CHECK_EQ(rec_reloaded->line_ending, core::LineEnding::Lf);
    CHECK(rec_reloaded->sync.is_clean());
    CHECK_EQ(rec_reloaded->display_alias, std::string("Promoted Spec"));

    // Step 7: close T1, reap retired pop-outs, verify session.ini has zero T1/O2 entries.
    CHECK(coord.close_opened_note(t1));
    coord.reap_retired_popouts();
    CHECK(coord.find_popout(t1) == nullptr);
    CHECK(coord.store().find(t1) == nullptr);
    const core::SessionLoadResult final_sess =
        core::load_session(platform::make_session_io(appdata));
    REQUIRE(final_sess.status == core::SessionLoadStatus::Ok);
    CHECK_EQ(snapshot_references_note(final_sess.snapshot, t1), false);
    CHECK_EQ(snapshot_references_note(final_sess.snapshot, o2), false);

    coord.close_all_popouts();
    main_win.destroy();
}

TEST(Stage4_SessionRestore, CorruptBoot_DeleteAndSaveAs_DoNotUnlinkTempFileWhenBackupFails) {
    constexpr std::string_view kFutureIni = "format_version=99\nfuture.key=opaque\n";
    constexpr std::string_view kFutureTemp = "FUTURE_TEMP_DATA\r\n";

    // Subcase A: delete_temporary_note(1) with failing session.ini.bak must not unlink temp/1.md.
    {
        test_platform::ScopedTempDir sandbox(L"S4_CorruptDel");
        REQUIRE(sandbox.valid());
        const std::wstring appdata = sandbox.create_subdir(L"appdata");
        REQUIRE(!appdata.empty());

        const std::wstring ini_path = join_path(appdata, L"session.ini");
        const std::wstring bak_path = join_path(appdata, L"session.ini.bak");
        const std::wstring temp1_path = join_path(appdata, L"temp\\1.md");
        const core::SessionIO seed_io = platform::make_session_io(appdata);
        REQUIRE(seed_io.write_atomic("temp/1.md", kFutureTemp));
        REQUIRE(test_platform::write_file_bytes(ini_path, kFutureIni));

        SessionIoProbe probe(appdata);
        ui::AppCoordinator coord(make_sandbox_services(probe.make_io(true)));
        const core::SessionLoadResult load_res = coord.load_and_hydrate_session();
        CHECK_EQ(load_res.status, core::SessionLoadStatus::UnsupportedVersion);

        probe.fail_backup_write = true;
        probe.reset_counts();
        CHECK(coord.delete_temporary_note(1));
        CHECK_EQ(probe.total_removes, std::size_t{0});
        CHECK_EQ(platform::read_file_bytes(temp1_path).value_or(""), std::string(kFutureTemp));
        CHECK_EQ(platform::read_file_bytes(ini_path).value_or(""), std::string(kFutureIni));
        CHECK(!platform::read_file_bytes(bak_path).has_value());

        // Clearing fault allows subsequent save to back up session.ini once cleanly.
        probe.fail_backup_write = false;
        CHECK(coord.save_session_manifest().ok);
        CHECK_EQ(platform::read_file_bytes(bak_path).value_or(""), std::string(kFutureIni));
    }

    // Subcase B: save_note_as(1, dest) with failing session.ini.bak must not unlink temp/1.md.
    {
        test_platform::ScopedTempDir sandbox(L"S4_CorruptSaveAs");
        REQUIRE(sandbox.valid());
        const std::wstring appdata = sandbox.create_subdir(L"appdata");
        const std::wstring docs = sandbox.create_subdir(L"docs");
        REQUIRE(!appdata.empty());
        REQUIRE(!docs.empty());

        const std::wstring ini_path = join_path(appdata, L"session.ini");
        const std::wstring bak_path = join_path(appdata, L"session.ini.bak");
        const std::wstring temp1_path = join_path(appdata, L"temp\\1.md");
        const std::wstring dest_w = join_path(docs, L"exported.md");
        const core::SessionIO seed_io = platform::make_session_io(appdata);
        REQUIRE(seed_io.write_atomic("temp/1.md", kFutureTemp));
        REQUIRE(test_platform::write_file_bytes(ini_path, kFutureIni));

        SessionIoProbe probe(appdata);
        ui::AppCoordinator coord(make_sandbox_services(probe.make_io(true)));
        const core::SessionLoadResult load_res = coord.load_and_hydrate_session();
        CHECK_EQ(load_res.status, core::SessionLoadStatus::UnsupportedVersion);

        probe.fail_backup_write = true;
        probe.reset_counts();
        const ui::SaveAsOutcome out = coord.save_note_as(1, wide_to_utf8_checked(dest_w));
        REQUIRE(out.ok);
        CHECK_EQ(probe.total_removes, std::size_t{0});
        CHECK_EQ(platform::read_file_bytes(temp1_path).value_or(""), std::string(kFutureTemp));
        CHECK_EQ(platform::read_file_bytes(ini_path).value_or(""), std::string(kFutureIni));
        CHECK(!platform::read_file_bytes(bak_path).has_value());

        probe.fail_backup_write = false;
        CHECK(coord.save_session_manifest().ok);
        CHECK_EQ(platform::read_file_bytes(bak_path).value_or(""), std::string(kFutureIni));
    }
}

TEST(Stage4_SessionRestore,
     ActiveNoteSelectionAlreadyOpenAndInlineRenameCancel_PersistAndAvoidTempAmplification) {
    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    test_platform::ScopedTempDir sandbox(L"S4_ActiveAndRename");
    REQUIRE(sandbox.valid());
    const std::wstring appdata = sandbox.create_subdir(L"appdata");
    const std::wstring docs = sandbox.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());

    const std::wstring doc_a_w = join_path(docs, L"alpha.md");
    const std::wstring doc_b_w = join_path(docs, L"beta.md");
    const std::string doc_a_u8 = wide_to_utf8_checked(doc_a_w);
    const std::string doc_b_u8 = wide_to_utf8_checked(doc_b_w);
    REQUIRE(test_platform::write_file_bytes(doc_a_w, "# Alpha\r\n"));
    REQUIRE(test_platform::write_file_bytes(doc_b_w, "# Beta\r\n"));

    SessionIoProbe probe(appdata);
    const core::SessionIO reload_io = platform::make_session_io(appdata);
    ui::AppCoordinator coord(make_sandbox_services(probe.make_io(true)));
    REQUIRE(coord.init_graphics());

    const core::NoteId t1 = coord.create_temporary_note();
    const core::NoteId t2 = coord.create_temporary_note();
    REQUIRE(t1 != core::kInvalidNoteId);
    REQUIRE(t2 != core::kInvalidNoteId);
    const auto open_a = coord.open_file_from_path(doc_a_u8);
    const auto open_b = coord.open_file_from_path(doc_b_u8);
    REQUIRE(open_a.status == ui::OpenFileStatus::Ok);
    REQUIRE(open_b.status == ui::OpenFileStatus::Ok);
    const core::NoteId oa = open_a.note_id;
    const core::NoteId ob = open_b.note_id;

    ui::MainWindow main_win(coord);
    WindowCleanupGuard guard{coord, &main_win};
    REQUIRE(main_win.create(hinst, 0, false));

    // 1. MainWindow::select_note persists active_note_id immediately without rewriting clean temp/*.md.
    probe.reset_counts();
    main_win.select_note(t1);
    CHECK_EQ(probe.manifest_writes, std::size_t{1});
    CHECK_EQ(probe.temp_writes, std::size_t{0});
    {
        const core::SessionLoadResult reloaded = core::load_session(reload_io);
        REQUIRE(reloaded.status == core::SessionLoadStatus::Ok);
        CHECK_EQ(reloaded.snapshot.active_note_id, t1);
    }

    // Re-selecting the same active note is a zero-write no-op.
    probe.reset_counts();
    main_win.select_note(t1);
    CHECK_EQ(probe.manifest_writes, std::size_t{0});
    CHECK_EQ(probe.temp_writes, std::size_t{0});

    // 2. Zero-delta WM_EXITSIZEMOVE produces zero manifest writes on both MainWindow and PopOutWindow.
    ui::PopOutWindow* pop = coord.open_or_focus_popout(t1, nullptr, false);
    REQUIRE(pop != nullptr);
    probe.reset_counts();
    ::SendMessageW(main_win.hwnd(), WM_EXITSIZEMOVE, 0, 0);
    ::SendMessageW(pop->hwnd(), WM_EXITSIZEMOVE, 0, 0);
    CHECK_EQ(probe.manifest_writes, std::size_t{0});
    CHECK_EQ(probe.temp_writes, std::size_t{0});

    // 3. Re-opening an AlreadyOpen file persists active_note_id without rewriting clean temp/*.md.
    probe.reset_counts();
    const auto reopen_a = coord.open_file_from_path(doc_a_u8);
    CHECK_EQ(reopen_a.status, ui::OpenFileStatus::AlreadyOpen);
    CHECK_EQ(reopen_a.note_id, oa);
    CHECK_EQ(probe.manifest_writes, std::size_t{1});
    CHECK_EQ(probe.temp_writes, std::size_t{0});
    {
        const core::SessionLoadResult reloaded = core::load_session(reload_io);
        REQUIRE(reloaded.status == core::SessionLoadStatus::Ok);
        CHECK_EQ(reloaded.snapshot.active_note_id, oa);
    }

    // 4. Inline rename control is cleanly canceled on NoteClosed and NoteDeleted events.
    main_win.select_note(oa);
    main_win.action_set_display_name(oa);
    REQUIRE(main_win.rename_edit_hwnd() != nullptr);
    CHECK_EQ(main_win.renaming_note_id(), oa);
    CHECK(coord.close_opened_note(oa));
    CHECK(main_win.rename_edit_hwnd() == nullptr);
    CHECK_EQ(main_win.renaming_note_id(), core::kInvalidNoteId);

    main_win.select_note(t2);
    main_win.begin_inline_rename(t2);
    REQUIRE(main_win.rename_edit_hwnd() != nullptr);
    CHECK_EQ(main_win.renaming_note_id(), t2);
    CHECK(coord.delete_temporary_note(t2));
    CHECK(main_win.rename_edit_hwnd() == nullptr);
    CHECK_EQ(main_win.renaming_note_id(), core::kInvalidNoteId);

    // Ensure closing/deleting also kept ob intact.
    CHECK(coord.store().find(ob) != nullptr);

    coord.close_all_popouts();
    main_win.destroy();
}

TEST(Stage4_SessionRestore, MouseClickLayerChaptersAndRestoreOrFocus_PersistManifestHeadless) {
    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    test_platform::ScopedTempDir sandbox(L"S4_MouseAndRestore");
    REQUIRE(sandbox.valid());
    const std::wstring appdata = sandbox.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    SessionIoProbe probe(appdata);
    const core::SessionIO reload_io = platform::make_session_io(appdata);
    ui::AppCoordinator coord(make_sandbox_services(probe.make_io(true)));
    REQUIRE(coord.init_graphics());

    const core::NoteId t1 = coord.create_temporary_note();
    REQUIRE(t1 != core::kInvalidNoteId);
    REQUIRE(coord.edit_note_body(t1, "# Heading\r\nBody\r\n") > 0u);
    REQUIRE(coord.flush_pending_temp_saves());

    ui::MainWindow main_win(coord);
    WindowCleanupGuard guard{coord, &main_win};
    std::vector<int> recorded_show_cmds;
    ui::MainWindowDialogHooks hooks{};
    hooks.on_show_window = [&](HWND, int cmd_show) { recorded_show_cmds.push_back(cmd_show); };
    main_win.set_dialog_hooks(std::move(hooks));
    REQUIRE(main_win.create(hinst, 0, false));
    REQUIRE(::IsWindowVisible(main_win.hwnd()) == FALSE);

    ui::PopOutWindow* pop = coord.open_or_focus_popout(t1, nullptr, false);
    REQUIRE(pop != nullptr);
    REQUIRE(::IsWindowVisible(pop->hwnd()) == FALSE);

    auto click_rect_px = [](HWND hwnd, int left, int top, int right, int bottom) {
        const int cx = (left + right) / 2;
        const int cy = (top + bottom) / 2;
        const LPARAM lp = test_platform::pack_client_lparam(cx, cy);
        ::SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lp);
        ::SendMessageW(hwnd, WM_LBUTTONUP, 0, lp);
    };

    // 1. Mouse click on MainWindow LayerTop caption button (index 1) persists AlwaysOnTop.
    const core::RectPx mw_layer_top = main_win.title_button_rect_px(1);
    REQUIRE(mw_layer_top.width > 0 && mw_layer_top.height > 0);
    probe.reset_counts();
    click_rect_px(main_win.hwnd(), mw_layer_top.x, mw_layer_top.y,
                  mw_layer_top.x + mw_layer_top.width, mw_layer_top.y + mw_layer_top.height);
    CHECK_EQ(main_win.layer_mode(), core::LayerMode::AlwaysOnTop);
    CHECK_EQ(probe.manifest_writes, std::size_t{1});
    CHECK_EQ(probe.temp_writes, std::size_t{0});
    {
        const core::SessionLoadResult reloaded = core::load_session(reload_io);
        REQUIRE(reloaded.status == core::SessionLoadStatus::Ok);
        CHECK_EQ(reloaded.snapshot.main_window.layer, core::LayerMode::AlwaysOnTop);
        CHECK_EQ(reloaded.snapshot.main_window.visible, false);
    }

    // 2. Mouse click on MainWindow Chapters toggle button persists chapters_collapsed=true.
    const RECT mw_chap = main_win.note_pane().chapters_button_rect_px();
    REQUIRE(mw_chap.right > mw_chap.left && mw_chap.bottom > mw_chap.top);
    probe.reset_counts();
    click_rect_px(main_win.hwnd(), mw_chap.left, mw_chap.top, mw_chap.right, mw_chap.bottom);
    CHECK_EQ(main_win.note_pane().chapters_collapsed(), true);
    CHECK_EQ(probe.manifest_writes, std::size_t{1});
    CHECK_EQ(probe.temp_writes, std::size_t{0});
    {
        const core::SessionLoadResult reloaded = core::load_session(reload_io);
        REQUIRE(reloaded.status == core::SessionLoadStatus::Ok);
        CHECK_EQ(reloaded.snapshot.main_window.chapters_collapsed, true);
    }

    // 3. Mouse click on PopOutWindow LayerTop caption button (index 1) & Chapters toggle button.
    const core::RectPx pop_layer_top = pop->title_button_rect_px(1);
    REQUIRE(pop_layer_top.width > 0 && pop_layer_top.height > 0);
    probe.reset_counts();
    click_rect_px(pop->hwnd(), pop_layer_top.x, pop_layer_top.y,
                  pop_layer_top.x + pop_layer_top.width, pop_layer_top.y + pop_layer_top.height);
    CHECK_EQ(pop->layer_mode(), core::LayerMode::AlwaysOnTop);
    CHECK_EQ(probe.manifest_writes, std::size_t{1});
    CHECK_EQ(probe.temp_writes, std::size_t{0});

    const RECT pop_chap = pop->note_pane().chapters_button_rect_px();
    REQUIRE(pop_chap.right > pop_chap.left && pop_chap.bottom > pop_chap.top);
    probe.reset_counts();
    click_rect_px(pop->hwnd(), pop_chap.left, pop_chap.top, pop_chap.right, pop_chap.bottom);
    CHECK_EQ(pop->note_pane().chapters_collapsed(), true);
    CHECK_EQ(probe.manifest_writes, std::size_t{1});
    CHECK_EQ(probe.temp_writes, std::size_t{0});
    {
        const core::SessionLoadResult reloaded = core::load_session(reload_io);
        REQUIRE(reloaded.status == core::SessionLoadStatus::Ok);
        const core::PopOutWindowState* p_st = find_popout_state(reloaded.snapshot, t1);
        REQUIRE(p_st != nullptr);
        CHECK_EQ(p_st->layer, core::LayerMode::AlwaysOnTop);
        CHECK_EQ(p_st->chapters_collapsed, true);
    }

    // 4. restore_or_focus() flips persisted main.visible from false to true without losing
    // bounds or Layer Mode, while keeping the test HWND strictly hidden via on_show_window hook.
    const core::WindowBounds bounds_before = ui::capture_normal_window_bounds(main_win.hwnd());
    probe.reset_counts();
    main_win.restore_or_focus();
    CHECK(::IsWindowVisible(main_win.hwnd()) == FALSE);
    REQUIRE(!recorded_show_cmds.empty());
    CHECK_EQ(recorded_show_cmds.back(), SW_SHOW);
    CHECK_EQ(probe.manifest_writes, std::size_t{1});
    CHECK_EQ(probe.temp_writes, std::size_t{0});
    {
        const core::SessionLoadResult reloaded = core::load_session(reload_io);
        REQUIRE(reloaded.status == core::SessionLoadStatus::Ok);
        CHECK_EQ(reloaded.snapshot.main_window.visible, true);
        CHECK_EQ(reloaded.snapshot.main_window.layer, core::LayerMode::AlwaysOnTop);
        CHECK(reloaded.snapshot.main_window.bounds == bounds_before);
    }

    coord.close_all_popouts();
    main_win.destroy();
}
