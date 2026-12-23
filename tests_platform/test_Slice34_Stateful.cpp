#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/NotePaneView.hpp"
#include "ui/Theme.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using pin_notes::core::LineEnding;
using pin_notes::core::NoteId;
using pin_notes::core::NoteRecord;
using pin_notes::core::NoteStore;
using pin_notes::core::OpenedNoteEntry;
using pin_notes::core::RectDip;
using pin_notes::core::SessionLoadResult;
using pin_notes::core::SessionLoadStatus;
using pin_notes::core::SessionSaveResult;
using pin_notes::core::SessionSnapshot;
using pin_notes::core::SyncFlags;
using pin_notes::core::canonicalize_windows_path_key_utf8;
using pin_notes::core::kSessionFormatVersion;
using pin_notes::platform::make_session_io;
using pin_notes::platform::read_file_bytes;
using pin_notes::platform::wide_to_utf8;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::create_d2d_factory;
using pin_notes::test_platform::create_dwrite_factory;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::FontLoader;
using pin_notes::ui::NotePaneCallbacks;
using pin_notes::ui::NotePaneView;
using pin_notes::ui::SaveNoteOutcome;
using pin_notes::ui::SaveNoteStatus;
using pin_notes::ui::create_dc_render_target;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::kDefaultWatcherCapWarningText;

std::string make_medium_markdown_note(std::size_t paragraph_count) {
    std::string body;
    body.reserve(paragraph_count * 52);
    for (std::size_t i = 0; i < paragraph_count; ++i) {
        body += "Line ";
        if (i + 1 < 10) {
            body.push_back('0');
        }
        body += std::to_string(i + 1);
        body += ": compact sizing paragraph text.\n\n";
    }
    return body;
}

std::string make_tall_markdown_note(std::size_t paragraph_count) {
    std::string body;
    body.reserve(paragraph_count * 190);
    for (std::size_t i = 0; i < paragraph_count; ++i) {
        body += "Paragraph ";
        body += std::to_string(i + 1);
        body += ": Tall scrolling soak content designed to wrap across multiple lines in a "
                "narrow viewport so the total document height exceeds twenty viewports reliably "
                "during deterministic testing.\n\n";
    }
    return body;
}

CoordinatorServices make_sandboxed_services(const std::wstring& appdata, std::uint64_t& clock_ms) {
    CoordinatorServices services{};
    services.session_io = make_session_io(appdata);
    services.is_startup_enabled = []() { return false; };
    services.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    services.get_exe_path = []() { return std::wstring{}; };
    services.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    services.now_ms = [&clock_ms]() -> std::uint64_t { return clock_ms; };
    services.enable_tray = false;
    services.enable_file_watcher = false;
    return services;
}

}  // namespace

[[maybe_unused]] static void repro_BUG004_NotePaneView_HeightResizeAndBannerToggle_UpdatesScrollbarWidthCache(
    pin_notes::test::TestContext& _ctx) {
    // Arrange
    ScopedHiddenWindow win(L"S34_SbCache");
    REQUIRE(win.valid());

    auto dwrite = create_dwrite_factory();
    REQUIRE(dwrite.get() != nullptr);

    FontLoader fonts;
    (void)fonts.load_default(dwrite.get());

    NotePaneView pane;
    REQUIRE(pane.create(win.hwnd(), dwrite.get(), &fonts, &default_win98_theme(), 1.0f));

    NoteStore store;
    const std::string body = make_medium_markdown_note(14);
    const auto opened = store.open_note("C:\\temp\\s34_sbcache.md", "c:\\temp\\s34_sbcache.md", body);
    REQUIRE(opened.ok);

    pane.bind_note(store, opened.note_id);
    REQUIRE(!pane.is_edit_mode());

    // Act & Assert 1: Tall viewport fits content with no scrollbar (496 DIP inner width).
    pane.update_layout(store, RectDip{0.0f, 0.0f, 500.0f, 700.0f}, RectDip{}, false, 1.0f);
    const float w_tall = pane.view_layout().viewport_width_dip;
    const float content_h = pane.view_layout().content_height_dip;
    CHECK(content_h > 200.0f && content_h < 600.0f);
    CHECK(content_h > 220.0f && content_h < 540.0f);
    CHECK(std::fabs(w_tall - 496.0f) < 1.0f);

    // Act & Assert 2: Height-only shrink introduces vertical scrollbar (-16 DIP gutter).
    pane.update_layout(store, RectDip{0.0f, 0.0f, 500.0f, 200.0f}, RectDip{}, false, 1.0f);
    CHECK(std::fabs(pane.view_layout().viewport_width_dip - (w_tall - 16.0f)) < 1.0f);

    // Act & Assert 3: Height-only expand removes vertical scrollbar (restores full width).
    pane.update_layout(store, RectDip{0.0f, 0.0f, 500.0f, 700.0f}, RectDip{}, false, 1.0f);
    CHECK(std::fabs(pane.view_layout().viewport_width_dip - w_tall) < 1.0f);

    // Act & Assert 4: Tight height fits without banner, overflows once 28-DIP warning banner shows.
    const float h_fit = content_h + 44.0f;  // 28 header + 4 border + 12 slack
    pane.update_layout(store, RectDip{0.0f, 0.0f, 500.0f, h_fit}, RectDip{}, false, 1.0f);
    CHECK(std::fabs(pane.view_layout().viewport_width_dip - w_tall) < 1.0f);

    pane.set_watcher_warning(std::wstring(kDefaultWatcherCapWarningText));
    pane.update_layout(store, RectDip{0.0f, 0.0f, 500.0f, h_fit}, RectDip{}, false, 1.0f);
    CHECK(std::fabs(pane.view_layout().viewport_width_dip - (w_tall - 16.0f)) < 1.0f);

    pane.destroy();
}

TEST(Slice34_Stateful, NotePaneView_HeightResizeAndBannerToggle_UpdatesScrollbarWidthCache) {
    repro_BUG004_NotePaneView_HeightResizeAndBannerToggle_UpdatesScrollbarWidthCache(_ctx);
}

[[maybe_unused]] static void repro_BUG003_NotePaneView_RebindDuringActiveButtonPress_CancelsStaleCapture(
    pin_notes::test::TestContext& _ctx) {
    // Arrange
    ScopedHiddenWindow win(L"S34_RebindCap");
    REQUIRE(win.valid());

    auto dwrite = create_dwrite_factory();
    REQUIRE(dwrite.get() != nullptr);

    auto d2d = create_d2d_factory();
    REQUIRE(d2d.get() != nullptr);

    auto dc_rt = create_dc_render_target(d2d.get());
    REQUIRE(dc_rt.get() != nullptr);

    FontLoader fonts;
    (void)fonts.load_default(dwrite.get());

    NotePaneView pane;
    REQUIRE(pane.create(win.hwnd(), dwrite.get(), &fonts, &default_win98_theme(), 1.0f));

    std::vector<NoteId> reloaded_ids;
    std::vector<NoteId> kept_ids;
    NotePaneCallbacks callbacks{};
    callbacks.on_reload_from_disk = [&reloaded_ids](NoteId id) { reloaded_ids.push_back(id); };
    callbacks.on_keep_local_edits = [&kept_ids](NoteId id) { kept_ids.push_back(id); };
    pane.set_callbacks(std::move(callbacks));

    NoteStore store;
    const auto opened_a = store.open_note("C:\\temp\\s34_rebind_a.md", "c:\\temp\\s34_rebind_a.md", "Note A");
    const auto opened_b = store.open_note("C:\\temp\\s34_rebind_b.md", "c:\\temp\\s34_rebind_b.md", "Note B");
    REQUIRE(opened_a.ok && opened_b.ok);

    const SyncFlags conflict_flags{true, false, true};
    REQUIRE(store.set_sync_flags(opened_a.note_id, conflict_flags));
    REQUIRE(store.set_sync_flags(opened_b.note_id, conflict_flags));

    pane.bind_note(store, opened_a.note_id);
    pane.update_layout(store, RectDip{0.0f, 0.0f, 640.0f, 400.0f}, RectDip{}, false, 1.0f);

    const RECT& reload_rc = pane.reload_button_rect_px();
    REQUIRE(reload_rc.right > reload_rc.left && reload_rc.bottom > reload_rc.top);
    const int rx = static_cast<int>((reload_rc.left + reload_rc.right) / 2);
    const int ry = static_cast<int>((reload_rc.top + reload_rc.bottom) / 2);

    // Act: Start pressing Reload on note A, rebind to note B before mouse-up, then release.
    CHECK(pane.handle_lbutton_down(store, rx, ry));
    pane.bind_note(store, opened_b.note_id);
    pane.update_layout(store, RectDip{0.0f, 0.0f, 640.0f, 400.0f}, RectDip{}, false, 1.0f);
    (void)pane.handle_lbutton_up(store, rx, ry);

    // Assert: Stale press on note A must not fire callbacks on note B.
    CHECK(reloaded_ids.empty());
    CHECK(kept_ids.empty());

    pane.destroy();
}

TEST(Slice34_Stateful, NotePaneView_RebindDuringActiveButtonPress_CancelsStaleCapture) {
    repro_BUG003_NotePaneView_RebindDuringActiveButtonPress_CancelsStaleCapture(_ctx);
}

TEST(Slice34_Stateful, AppCoordinator_MissingEditReappearSaveAndTtlReload_RoundTripsSession) {
    // Arrange
    ScopedTempDir temp(L"S34_Coord");
    REQUIRE(temp.valid());

    const std::wstring appdata = temp.create_subdir(L"appdata");
    const std::wstring docs = temp.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());

    std::uint64_t clock_ms = 1000;
    const std::wstring missing_path_w = docs + L"\\rescue.md";
    const std::optional<std::string> missing_u8_opt = wide_to_utf8(missing_path_w);
    REQUIRE(missing_u8_opt.has_value());
    const std::string& missing_u8 = *missing_u8_opt;
    const std::string canonical_key = canonicalize_windows_path_key_utf8(missing_u8);
    const std::array<std::string, 1> dirty_keys = {canonical_key};

    AppCoordinator coord(make_sandboxed_services(appdata, clock_ms));

    SessionSnapshot initial_snap{};
    initial_snap.format_version = kSessionFormatVersion;
    initial_snap.next_note_id = 15;
    initial_snap.active_note_id = 9;
    initial_snap.opened_notes.push_back(OpenedNoteEntry{9, missing_u8});

    // Act & Assert 1: Hydrate missing opened note.
    coord.hydrate_session_notes(initial_snap);
    const NoteRecord* rec = coord.store().find(9);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->id, NoteId{9});
    CHECK(rec->sync == (SyncFlags{false, true, false}));

    // Act & Assert 2: Local edit while missing marks dirty + missing.
    REQUIRE(coord.edit_note_body(9, "Local rescue\r\nLine 2\r\n") > 0);
    rec = coord.store().find(9);
    REQUIRE(rec != nullptr);
    CHECK(rec->sync == (SyncFlags{true, true, false}));

    // Act & Assert 3: External reappear transitions to conflict without clobbering local body.
    REQUIRE(write_file_bytes(missing_path_w, "\xEF\xBB\xBF" "External reappear\n"));
    (void)coord.process_dirty_keys(dirty_keys, 1200);
    rec = coord.store().find(9);
    REQUIRE(rec != nullptr);
    CHECK(rec->sync == (SyncFlags{true, false, true}));
    CHECK_EQ(rec->body, std::string("Local rescue\r\nLine 2\r\n"));

    // Act & Assert 4: Save writes BOM-free local bytes cleanly and records self-write TTL.
    clock_ms = 1200;
    const SaveNoteOutcome save_outcome = coord.save_note(9);
    CHECK_EQ(save_outcome.status, SaveNoteStatus::Saved);
    rec = coord.store().find(9);
    REQUIRE(rec != nullptr);
    CHECK(rec->sync.is_clean());
    const std::optional<std::string> disk_after_save = read_file_bytes(missing_path_w);
    REQUIRE(disk_after_save.has_value());
    CHECK_EQ(*disk_after_save, std::string("Local rescue\r\nLine 2\r\n"));
    const std::uint64_t rev_saved = rec->content_revision;

    // Act & Assert 5: Watcher event inside 2000ms self-write TTL is suppressed.
    (void)coord.process_dirty_keys(dirty_keys, 1500);
    rec = coord.store().find(9);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->content_revision, rev_saved);
    CHECK_EQ(rec->body, std::string("Local rescue\r\nLine 2\r\n"));

    // Act & Assert 6: External overwrite after TTL auto-reloads body, BOM, and LF ending.
    clock_ms = 4000;
    REQUIRE(write_file_bytes(missing_path_w, "\xEF\xBB\xBF" "After TTL\n"));
    (void)coord.process_dirty_keys(dirty_keys, 4000);
    rec = coord.store().find(9);
    REQUIRE(rec != nullptr);
    CHECK(rec->content_revision > rev_saved);
    CHECK_EQ(rec->body, std::string("After TTL\n"));
    CHECK(rec->has_utf8_bom);
    CHECK_EQ(rec->line_ending, LineEnding::Lf);
    CHECK(rec->sync.is_clean());

    // Act & Assert 7: Session manifest save/reload round-trip produces byte-identical session.ini.
    const std::wstring manifest_path_w = appdata + L"\\session.ini";
    const SessionSaveResult save_m1 = coord.save_session_manifest();
    REQUIRE(save_m1.ok);
    const std::optional<std::string> ini_1 = read_file_bytes(manifest_path_w);
    REQUIRE(ini_1.has_value());

    AppCoordinator reloaded(make_sandboxed_services(appdata, clock_ms));
    const SessionLoadResult load_res = reloaded.load_and_hydrate_session();
    CHECK_EQ(load_res.status, SessionLoadStatus::Ok);

    const NoteRecord* rrec = reloaded.store().find(9);
    REQUIRE(rrec != nullptr);
    CHECK_EQ(rrec->id, NoteId{9});
    CHECK_EQ(reloaded.active_note_id(), NoteId{9});
    CHECK_EQ(reloaded.store().next_note_id(), NoteId{15});
    CHECK_EQ(rrec->body, std::string("After TTL\n"));
    CHECK(rrec->has_utf8_bom);
    CHECK_EQ(rrec->line_ending, LineEnding::Lf);

    const SessionSaveResult save_m2 = reloaded.save_session_manifest();
    REQUIRE(save_m2.ok);
    const std::optional<std::string> ini_2 = read_file_bytes(manifest_path_w);
    REQUIRE(ini_2.has_value());
    CHECK_EQ(*ini_2, *ini_1);
}

TEST(Slice34_Stateful, NotePaneView_DegenerateRectsNonFiniteInputsAndWheelSoak) {
    // Arrange
    ScopedHiddenWindow win(L"S34_Degenerate");
    REQUIRE(win.valid());

    auto dwrite = create_dwrite_factory();
    REQUIRE(dwrite.get() != nullptr);

    FontLoader fonts;
    (void)fonts.load_default(dwrite.get());

    NotePaneView pane;
    REQUIRE(pane.create(win.hwnd(), dwrite.get(), &fonts, &default_win98_theme(), 1.0f));

    NoteStore store;
    const std::string tall_body = make_tall_markdown_note(80);
    const auto opened = store.open_note("C:\\temp\\s34_tall.md", "c:\\temp\\s34_tall.md", tall_body);
    REQUIRE(opened.ok);

    pane.bind_note(store, opened.note_id);
    REQUIRE(!pane.is_edit_mode());

    // Act & Assert 1: Sweep degenerate rects x non-positive/non-finite DPI scales.
    const std::array<RectDip, 6> degenerate_rects = {{
        RectDip{0.0f, 0.0f, 0.0f, 0.0f},
        RectDip{0.0f, 0.0f, 40.0f, 20.0f},
        RectDip{0.0f, 0.0f, 120.0f, 60.0f},
        RectDip{10.0f, 10.0f, -50.0f, -30.0f},
        RectDip{0.0f, 0.0f, 36.0f, 72.0f},
        RectDip{0.0f, 0.0f, 37.0f, 73.0f},
    }};
    const std::array<float, 5> bad_dpis = {{
        0.0f,
        -0.0f,
        -2.0f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
    }};

    for (const RectDip& rect : degenerate_rects) {
        for (float dpi : bad_dpis) {
            pane.update_layout(store, rect, RectDip{}, false, dpi);
            const float scroll_y = pane.view_scroll_y_dip();
            CHECK(std::isfinite(scroll_y) && scroll_y >= 0.0f);
        }
    }

    // Act & Assert 2: Non-finite scroll deltas leave both scroll offsets finite and >= 0.
    const std::array<float, 3> non_finite_deltas = {{
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    }};
    for (float delta : non_finite_deltas) {
        pane.scroll_view_by(delta);
        pane.scroll_chapters_by(delta);
        CHECK(std::isfinite(pane.view_scroll_y_dip()) && pane.view_scroll_y_dip() >= 0.0f);
        CHECK(std::isfinite(pane.chapters_scroll_y_dip()) && pane.chapters_scroll_y_dip() >= 0.0f);
    }

    // Act & Assert 3: Out-of-bounds pointer hit queries return false safely.
    CHECK(!pane.wants_hand_cursor(store, -1, -1));
    CHECK(!pane.wants_hand_cursor(store, 10000, 10000));
    CHECK(!pane.handle_lbutton_down(store, -1, -1));
    CHECK(!pane.handle_lbutton_down(store, 10000, 10000));

    // Act & Assert 4: Deterministic wheel + overshoot + NaN + thumb-drag soak on 400x200 content area.
    const RectDip valid_rect{0.0f, 0.0f, 404.0f, 232.0f};
    pane.update_layout(store, valid_rect, RectDip{}, false, 1.0f);
    REQUIRE(pane.view_layout().content_height_dip > 20.0f * 200.0f);

    auto run_soak = [&]() -> std::vector<float> {
        std::vector<float> trace;
        trace.reserve(1040);

        pane.scroll_view_by(-1.0e6f);
        CHECK(pane.view_scroll_y_dip() == 0.0f);

        for (int i = 0; i < 500; ++i) {
            (void)pane.handle_mouse_wheel(store, 100, 100, -15);
            const float sy = pane.view_scroll_y_dip();
            CHECK(std::isfinite(sy) && sy >= 0.0f);
            trace.push_back(sy);
        }
        for (int i = 0; i < 500; ++i) {
            (void)pane.handle_mouse_wheel(store, 100, 100, 15);
            const float sy = pane.view_scroll_y_dip();
            CHECK(std::isfinite(sy) && sy >= 0.0f);
            trace.push_back(sy);
        }

        (void)pane.handle_mouse_wheel(store, 100, 100, -12000);
        const float after_down_overshoot = pane.view_scroll_y_dip();
        CHECK(std::isfinite(after_down_overshoot) && after_down_overshoot > 0.0f);
        trace.push_back(after_down_overshoot);

        (void)pane.handle_mouse_wheel(store, 100, 100, 12000);
        const float after_up_overshoot = pane.view_scroll_y_dip();
        CHECK(after_up_overshoot == 0.0f);
        trace.push_back(after_up_overshoot);

        pane.scroll_view_by(std::numeric_limits<float>::quiet_NaN());
        const float after_nan = pane.view_scroll_y_dip();
        CHECK(std::isfinite(after_nan) && after_nan >= 0.0f);
        trace.push_back(after_nan);

        CHECK(pane.handle_lbutton_down(store, 394, 48));
        for (int step = 1; step <= 32; ++step) {
            const int drag_y = 48 + step * 5;
            (void)pane.handle_mouse_move(store, 394, drag_y);
            const float sy = pane.view_scroll_y_dip();
            CHECK(std::isfinite(sy) && sy >= 0.0f);
            trace.push_back(sy);
        }
        (void)pane.handle_lbutton_up(store, 394, 48 + 32 * 5);
        trace.push_back(pane.view_scroll_y_dip());

        return trace;
    };

    const std::vector<float> run1 = run_soak();
    pane.update_layout(store, valid_rect, RectDip{}, false, 1.0f);
    const std::vector<float> run2 = run_soak();

    REQUIRE(run1.size() == run2.size());
    CHECK(std::memcmp(run1.data(), run2.data(), run1.size() * sizeof(float)) == 0);

    pane.destroy();
}
