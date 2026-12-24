#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

pin_notes::ui::CoordinatorServices make_sandboxed_services(pin_notes::core::SessionIO io) {
    pin_notes::ui::CoordinatorServices services{};
    services.session_io = std::move(io);
    services.is_startup_enabled = []() { return false; };
    services.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    services.get_exe_path = []() { return std::wstring(L"C:\\PinNotesTest\\PinNotes.exe"); };
    services.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    services.open_hyperlink = [](std::string_view) { return false; };
    services.now_ms = []() -> std::uint64_t { return 1000; };
    services.enable_tray = false;
    services.enable_file_watcher = false;
    return services;
}

void drain_wm_quit() noexcept {
    MSG msg{};
    while (::PeekMessageW(&msg, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE) != FALSE) {
    }
}

bool is_rect_empty(const RECT& r) noexcept {
    return r.right <= r.left || r.bottom <= r.top;
}

void send_wheel_at_client_pt(HWND target_hwnd, HWND coord_hwnd, int cx, int cy, short delta) {
    POINT pt{cx, cy};
    ::ClientToScreen(coord_hwnd, &pt);
    ::SendMessageW(target_hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(delta)),
                   MAKELPARAM(static_cast<short>(pt.x), static_cast<short>(pt.y)));
}

std::wstring temp_file_path(const std::wstring& appdata, pin_notes::core::NoteId id) {
    return appdata + L"\\temp\\" + std::to_wstring(id) + L".md";
}

bool file_exists_win32(const std::wstring& path) noexcept {
    return ::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

const pin_notes::core::NoteRecord* find_temp_note_in_snapshot(
    const pin_notes::core::SessionSnapshot& snap,
    pin_notes::core::NoteId id) noexcept {
    for (const pin_notes::core::NoteRecord& rec : snap.temp_notes) {
        if (rec.id == id) {
            return &rec;
        }
    }
    return nullptr;
}

struct ScopedMainWindow {
    pin_notes::ui::MainWindow& win;

    explicit ScopedMainWindow(pin_notes::ui::MainWindow& w) noexcept : win(w) {}
    ~ScopedMainWindow() noexcept {
        win.destroy();
        drain_wm_quit();
    }

    ScopedMainWindow(const ScopedMainWindow&) = delete;
    ScopedMainWindow& operator=(const ScopedMainWindow&) = delete;
};

struct ScopedSelectObject {
    HDC dc = nullptr;
    HGDIOBJ old_obj = nullptr;

    ScopedSelectObject(HDC target_dc, HGDIOBJ prev_obj) noexcept
        : dc(target_dc), old_obj(prev_obj) {}
    ~ScopedSelectObject() noexcept {
        if (dc != nullptr && old_obj != nullptr && old_obj != HGDI_ERROR) {
            ::SelectObject(dc, old_obj);
        }
    }

    ScopedSelectObject(const ScopedSelectObject&) = delete;
    ScopedSelectObject& operator=(const ScopedSelectObject&) = delete;
};

}  // namespace

TEST(PolishB_Stateful, InterleavedMultiTempSaves_PartialFailPromoteDeleteAndReload) {
    using pin_notes::core::CheckboxToggleResult;
    using pin_notes::core::NoteId;
    using pin_notes::core::NoteKind;
    using pin_notes::core::NoteRecord;
    using pin_notes::core::SessionIO;
    using pin_notes::core::SessionLoadResult;
    using pin_notes::core::SessionLoadStatus;
    using pin_notes::core::SessionSaveResult;
    using pin_notes::core::kInvalidNoteId;
    using pin_notes::core::temp_note_rel_path;
    using pin_notes::platform::make_session_io;
    using pin_notes::platform::read_file_bytes;
    using pin_notes::platform::wide_to_utf8;
    using pin_notes::test_platform::ScopedTempDir;
    using pin_notes::test_platform::write_file_bytes;
    using pin_notes::ui::AppCoordinator;
    using pin_notes::ui::OpenFileOutcome;
    using pin_notes::ui::OpenFileStatus;
    using pin_notes::ui::SaveAsOutcome;

    // Arrange
    ScopedTempDir tmp(L"PolishB_MultiTemp");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring docs = tmp.create_subdir(L"docs");
    REQUIRE(!appdata.empty());
    REQUIRE(!docs.empty());

    auto check_file = [&](const std::wstring& path, std::string_view expected) {
        const std::optional<std::string> actual = read_file_bytes(path);
        CHECK(actual.has_value());
        if (actual.has_value()) {
            CHECK_EQ(*actual, std::string(expected));
        }
    };

    std::string fail_rel_path;
    SessionIO base_io = make_session_io(appdata);
    REQUIRE(static_cast<bool>(base_io.read_bytes));
    REQUIRE(static_cast<bool>(base_io.write_atomic));
    REQUIRE(static_cast<bool>(base_io.remove));

    SessionIO wrapped_io{};
    wrapped_io.read_bytes = base_io.read_bytes;
    wrapped_io.write_atomic = [base_io, &fail_rel_path](std::string_view rel_path,
                                                        std::string_view bytes) -> bool {
        if (!fail_rel_path.empty() && rel_path == fail_rel_path) {
            return false;
        }
        return base_io.write_atomic(rel_path, bytes);
    };
    wrapped_io.remove = base_io.remove;

    AppCoordinator coord(make_sandboxed_services(std::move(wrapped_io)));

    // Step 1: Create 3 temp notes, open docs/existing.md, activate id_surv, edit all 3 temps.
    const NoteId id_del = coord.create_temporary_note();
    const NoteId id_promo = coord.create_temporary_note();
    const NoteId id_surv = coord.create_temporary_note();
    REQUIRE(id_del != kInvalidNoteId);
    REQUIRE(id_promo != kInvalidNoteId);
    REQUIRE(id_surv != kInvalidNoteId);

    const std::wstring existing_md_w = docs + L"\\existing.md";
    const std::optional<std::string> existing_md_u8_opt = wide_to_utf8(existing_md_w);
    REQUIRE(existing_md_u8_opt.has_value());
    const std::string existing_md_u8 = *existing_md_u8_opt;
    REQUIRE(write_file_bytes(existing_md_w, "Old opened"));

    const OpenFileOutcome open_res = coord.open_file_from_path(existing_md_u8);
    REQUIRE(open_res.status == OpenFileStatus::Ok);
    const NoteId id_open = open_res.note_id;

    coord.set_active_note_id(id_surv);
    CHECK(coord.edit_note_body(id_del, "Del draft") != 0u);
    CHECK(coord.edit_note_body(id_promo, "Promo draft") != 0u);
    const std::uint64_t rev_surv = coord.edit_note_body(id_surv, "- [ ] Surv draft\r\n");
    REQUIRE(rev_surv != 0u);

    CHECK(coord.has_pending_temp_saves());
    check_file(temp_file_path(appdata, id_del), "");
    check_file(temp_file_path(appdata, id_promo), "");
    check_file(temp_file_path(appdata, id_surv), "");

    // Step 2: Re-selecting the active note or an invalid NoteId must not flush pending saves.
    coord.set_active_note_id(id_surv);
    coord.set_active_note_id(NoteId{9999});
    CHECK(coord.has_pending_temp_saves());
    check_file(temp_file_path(appdata, id_del), "");
    check_file(temp_file_path(appdata, id_promo), "");
    check_file(temp_file_path(appdata, id_surv), "");

    // Step 3: Checkbox toggle persists only id_surv; id_del and id_promo remain pending.
    const CheckboxToggleResult toggle_res = coord.toggle_checkbox(id_surv, rev_surv, 3u);
    CHECK(toggle_res.patched);
    check_file(temp_file_path(appdata, id_surv), "- [x] Surv draft\r\n");
    CHECK(coord.has_pending_temp_saves());
    check_file(temp_file_path(appdata, id_del), "");
    check_file(temp_file_path(appdata, id_promo), "");

    // Step 4: Partial flush failure on id_surv keeps id_surv pending while persisting earlier notes.
    CHECK(coord.edit_note_body(id_surv, "Surv v2") != 0u);
    fail_rel_path = temp_note_rel_path(id_surv);
    REQUIRE(!fail_rel_path.empty());
    CHECK(!coord.flush_pending_temp_saves());
    check_file(temp_file_path(appdata, id_del), "Del draft");
    check_file(temp_file_path(appdata, id_promo), "Promo draft");
    check_file(temp_file_path(appdata, id_surv), "- [x] Surv draft\r\n");
    CHECK(coord.has_pending_temp_saves());

    // Step 5: Delete id_del and promote id_promo over id_open while id_surv save still fails.
    CHECK(coord.edit_note_body(id_del, "Del v2") != 0u);
    CHECK(coord.edit_note_body(id_promo, "Promo v2") != 0u);
    CHECK(coord.edit_note_body(id_surv, "Surv v3") != 0u);

    CHECK(coord.delete_temporary_note(id_del));
    const SaveAsOutcome save_as_res = coord.save_note_as(id_promo, existing_md_u8);
    CHECK(save_as_res.ok);
    CHECK(coord.has_pending_temp_saves());
    check_file(existing_md_w, "Promo v2");
    CHECK(coord.store().find(id_open) == nullptr);
    CHECK(coord.store().find(id_del) == nullptr);

    // Step 6: Clear injected failure, flush, and persist manifest without resurrecting old temps.
    fail_rel_path.clear();
    CHECK(coord.flush_pending_temp_saves());
    const SessionSaveResult save_res = coord.save_session_manifest();
    CHECK(save_res.ok);
    CHECK(!coord.has_pending_temp_saves());
    CHECK(!file_exists_win32(temp_file_path(appdata, id_del)));
    CHECK(!file_exists_win32(temp_file_path(appdata, id_promo)));
    check_file(temp_file_path(appdata, id_surv), "Surv v3");

    // Step 7: Reload into a fresh AppCoordinator and verify surviving notes and bodies.
    AppCoordinator reloaded(make_sandboxed_services(make_session_io(appdata)));
    const SessionLoadResult load_res = reloaded.load_and_hydrate_session();
    REQUIRE(load_res.status == SessionLoadStatus::Ok);
    CHECK_EQ(reloaded.store().notes().size(), std::size_t{2});

    const NoteRecord* promo_rec = reloaded.store().find(id_promo);
    REQUIRE(promo_rec != nullptr);
    CHECK_EQ(promo_rec->kind, NoteKind::Opened);
    CHECK_EQ(promo_rec->body, std::string("Promo v2"));

    const NoteRecord* surv_rec = reloaded.store().find(id_surv);
    REQUIRE(surv_rec != nullptr);
    CHECK_EQ(surv_rec->kind, NoteKind::Temporary);
    CHECK_EQ(surv_rec->body, std::string("Surv v3"));
}

TEST(PolishB_InlineRenameScroll, OffPanelIsolationBlankAdversarialAndWheelExtremes) {
    using pin_notes::core::NoteId;
    using pin_notes::core::NoteRecord;
    using pin_notes::core::SessionLoadResult;
    using pin_notes::core::SessionLoadStatus;
    using pin_notes::core::kInvalidNoteId;
    using pin_notes::core::load_session;
    using pin_notes::platform::UniqueGdiObject;
    using pin_notes::platform::UniqueMemoryDc;
    using pin_notes::platform::make_session_io;
    using pin_notes::test_platform::ScopedTempDir;
    using pin_notes::ui::AppCoordinator;
    using pin_notes::ui::MainWindow;

    // Arrange
    ScopedTempDir tmp(L"PolishB_InlineRenameExtremes");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord(make_sandboxed_services(make_session_io(appdata)));
    REQUIRE(coord.init_graphics());

    NoteId first_id = kInvalidNoteId;
    for (int i = 0; i < 25; ++i) {
        const NoteId id = coord.create_temporary_note();
        REQUIRE(id != kInvalidNoteId);
        if (i == 0) {
            first_id = id;
        }
    }

    MainWindow main_win(coord);
    ScopedMainWindow win_guard(main_win);
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false, SW_HIDE));
    ::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, 960, 420,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    const RECT list_rc = main_win.left_list_rect_px();
    REQUIRE(!is_rect_empty(list_rc));
    const int list_cx = static_cast<int>((list_rc.left + list_rc.right) / 2);
    const int list_cy = static_cast<int>((list_rc.top + list_rc.bottom) / 2);
    const int outside_cx = static_cast<int>(list_rc.right) + 60;

    // Off-panel wheel isolation: scrolling outside left list must leave inline rename active.
    main_win.begin_inline_rename(first_id);
    REQUIRE(main_win.rename_edit_hwnd() != nullptr);
    ::SetWindowTextW(main_win.rename_edit_hwnd(), L"Persisted Scroll.md");
    send_wheel_at_client_pt(main_win.hwnd(), main_win.hwnd(), outside_cx, list_cy,
                            static_cast<short>(-WHEEL_DELTA));
    CHECK(main_win.rename_edit_hwnd() != nullptr);
    CHECK_EQ(main_win.renaming_note_id(), first_id);
    const NoteRecord* rec = coord.store().find(first_id);
    REQUIRE(rec != nullptr);
    CHECK(rec->title != "Persisted Scroll.md");

    // Commit + scroll + manifest persistence when wheel occurs inside left list.
    CHECK(!is_rect_empty(main_win.new_temp_button_rect_px()));
    send_wheel_at_client_pt(main_win.hwnd(), main_win.hwnd(), list_cx, list_cy,
                            static_cast<short>(-WHEEL_DELTA));
    CHECK(main_win.rename_edit_hwnd() == nullptr);
    CHECK_EQ(main_win.renaming_note_id(), kInvalidNoteId);
    rec = coord.store().find(first_id);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->title, std::string("Persisted Scroll.md"));
    CHECK(is_rect_empty(main_win.new_temp_button_rect_px()));

    const SessionLoadResult disk_session = load_session(make_session_io(appdata));
    CHECK_EQ(disk_session.status, SessionLoadStatus::Ok);
    const NoteRecord* persisted = find_temp_note_in_snapshot(disk_session.snapshot, first_id);
    REQUIRE(persisted != nullptr);
    CHECK_EQ(persisted->title, std::string("Persisted Scroll.md"));

    // Scroll back to top.
    send_wheel_at_client_pt(main_win.hwnd(), main_win.hwnd(), list_cx, list_cy,
                            static_cast<short>(WHEEL_DELTA));
    CHECK(!is_rect_empty(main_win.new_temp_button_rect_px()));

    // Blank / whitespace-only titles are rejected while still tearing down inline rename.
    const std::array<const wchar_t*, 2> blank_titles = {L"", L"   \t  "};
    for (const wchar_t* blank_title : blank_titles) {
        main_win.begin_inline_rename(first_id);
        REQUIRE(main_win.rename_edit_hwnd() != nullptr);
        ::SetWindowTextW(main_win.rename_edit_hwnd(), blank_title);
        send_wheel_at_client_pt(main_win.hwnd(), main_win.hwnd(), list_cx, list_cy,
                                static_cast<short>(-WHEEL_DELTA));
        CHECK(main_win.rename_edit_hwnd() == nullptr);
        CHECK_EQ(main_win.renaming_note_id(), kInvalidNoteId);
        rec = coord.store().find(first_id);
        REQUIRE(rec != nullptr);
        CHECK_EQ(rec->title, std::string("Persisted Scroll.md"));
    }

    // Adversarial format/HTML/template title + offscreen 32bpp DIB paint.
    main_win.begin_inline_rename(first_id);
    REQUIRE(main_win.rename_edit_hwnd() != nullptr);
    ::SetWindowTextW(main_win.rename_edit_hwnd(), L"100% %s %n <script>{{x}}</script>.md");
    send_wheel_at_client_pt(main_win.hwnd(), main_win.hwnd(), list_cx, list_cy,
                            static_cast<short>(-WHEEL_DELTA));
    CHECK(main_win.rename_edit_hwnd() == nullptr);
    rec = coord.store().find(first_id);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->title, std::string("100% %s %n <script>{{x}}</script>.md"));

    UniqueMemoryDc mem_dc(::CreateCompatibleDC(nullptr));
    REQUIRE(mem_dc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = 960;
    bmi.bmiHeader.biHeight = -420;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    UniqueGdiObject<HBITMAP> dib(
        ::CreateDIBSection(mem_dc.get(), &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
    REQUIRE(dib);
    REQUIRE(bits != nullptr);
    HGDIOBJ prev_bmp = ::SelectObject(mem_dc.get(), dib.get());
    REQUIRE(prev_bmp != nullptr && prev_bmp != HGDI_ERROR);
    {
        ScopedSelectObject restore_bmp(mem_dc.get(), prev_bmp);
        main_win.paint_to_dc(mem_dc.get());
    }

    // Wheel delta extremes: scroll back to top (+32767), then test 0, -60, +WHEEL_DELTA, -32768.
    send_wheel_at_client_pt(main_win.hwnd(), main_win.hwnd(), list_cx, list_cy,
                            std::numeric_limits<short>::max());
    CHECK(!is_rect_empty(main_win.new_temp_button_rect_px()));

    constexpr std::array<short, 4> kExtremes = {
        short{0},
        short{-60},
        static_cast<short>(WHEEL_DELTA),
        std::numeric_limits<short>::min(),
    };
    for (short delta : kExtremes) {
        main_win.begin_inline_rename(first_id);
        REQUIRE(main_win.rename_edit_hwnd() != nullptr);
        ::SetWindowTextW(main_win.rename_edit_hwnd(), L"DeltaTitle.md");
        send_wheel_at_client_pt(main_win.hwnd(), main_win.hwnd(), list_cx, list_cy, delta);
        CHECK(main_win.rename_edit_hwnd() == nullptr);
        CHECK_EQ(main_win.renaming_note_id(), kInvalidNoteId);
        if (delta == static_cast<short>(WHEEL_DELTA)) {
            CHECK(!is_rect_empty(main_win.new_temp_button_rect_px()));
        }
        if (delta == std::numeric_limits<short>::min()) {
            CHECK(is_rect_empty(main_win.new_temp_button_rect_px()));
        }
    }

    main_win.destroy();
    drain_wm_quit();
}

TEST(PolishB_InlineRenameScroll, SearchFilterShrinkageAndPendingSaveCommitRoundTrip) {
    using pin_notes::core::NoteId;
    using pin_notes::core::NoteRecord;
    using pin_notes::core::SessionLoadResult;
    using pin_notes::core::SessionLoadStatus;
    using pin_notes::core::kInvalidNoteId;
    using pin_notes::platform::make_session_io;
    using pin_notes::platform::read_file_bytes;
    using pin_notes::test_platform::ScopedTempDir;
    using pin_notes::ui::AppCoordinator;
    using pin_notes::ui::MainWindow;

    // Arrange
    ScopedTempDir tmp(L"PolishB_FilterAndFlush");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    REQUIRE(!appdata.empty());

    AppCoordinator coord(make_sandboxed_services(make_session_io(appdata)));
    REQUIRE(coord.init_graphics());

    NoteId id0 = kInvalidNoteId;
    for (int i = 0; i < 25; ++i) {
        const NoteId id = coord.create_temporary_note();
        REQUIRE(id != kInvalidNoteId);
        std::string title = "Alpha ";
        if (i < 10) {
            title.push_back('0');
        }
        title += std::to_string(i);
        REQUIRE(coord.rename_temporary_note(id, title));
        if (i == 0) {
            id0 = id;
        }
    }

    MainWindow main_win(coord);
    ScopedMainWindow win_guard(main_win);
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false, SW_HIDE));
    ::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, 960, 420,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    const RECT list_rc = main_win.left_list_rect_px();
    REQUIRE(!is_rect_empty(list_rc));
    const int list_cx = static_cast<int>((list_rc.left + list_rc.right) / 2);
    const int list_cy = static_cast<int>((list_rc.top + list_rc.bottom) / 2);
    CHECK(!is_rect_empty(main_win.new_temp_button_rect_px()));

    // Step 1: Rejected blank rename does not flush pending body save, but still scrolls the list.
    CHECK(coord.edit_note_body(id0, "Unsaved body") != 0u);
    CHECK(coord.has_pending_temp_saves());

    main_win.begin_inline_rename(id0);
    REQUIRE(main_win.rename_edit_hwnd() != nullptr);
    ::SetWindowTextW(main_win.rename_edit_hwnd(), L"   ");
    send_wheel_at_client_pt(main_win.hwnd(), main_win.hwnd(), list_cx, list_cy,
                            static_cast<short>(-WHEEL_DELTA));
    CHECK(main_win.rename_edit_hwnd() == nullptr);
    CHECK_EQ(main_win.renaming_note_id(), kInvalidNoteId);
    const NoteRecord* rec0 = coord.store().find(id0);
    REQUIRE(rec0 != nullptr);
    CHECK_EQ(rec0->title, std::string("Alpha 00"));
    CHECK(coord.has_pending_temp_saves());
    CHECK(is_rect_empty(main_win.new_temp_button_rect_px()));

    // Step 2: Scroll back to top.
    send_wheel_at_client_pt(main_win.hwnd(), main_win.hwnd(), list_cx, list_cy,
                            static_cast<short>(WHEEL_DELTA));
    CHECK(!is_rect_empty(main_win.new_temp_button_rect_px()));

    // Step 3: With search filter "Alpha" active, wheel directly on rename_edit_hwnd() commits
    // rename out of filter, flushes pending body, and forwards scroll to the left list.
    REQUIRE(main_win.search_edit_hwnd() != nullptr);
    ::SetWindowTextW(main_win.search_edit_hwnd(), L"Alpha");
    CHECK_EQ(main_win.filtered_note_ids().size(), std::size_t{25});

    main_win.begin_inline_rename(id0);
    REQUIRE(main_win.rename_edit_hwnd() != nullptr);
    ::SetWindowTextW(main_win.rename_edit_hwnd(), L"ZzzFilteredOut.md");
    send_wheel_at_client_pt(main_win.rename_edit_hwnd(), main_win.hwnd(), list_cx, list_cy,
                            static_cast<short>(-WHEEL_DELTA));

    CHECK(main_win.rename_edit_hwnd() == nullptr);
    CHECK_EQ(main_win.renaming_note_id(), kInvalidNoteId);
    rec0 = coord.store().find(id0);
    REQUIRE(rec0 != nullptr);
    CHECK_EQ(rec0->title, std::string("ZzzFilteredOut.md"));
    const auto& filtered = main_win.filtered_note_ids();
    CHECK(std::find(filtered.begin(), filtered.end(), id0) == filtered.end());
    CHECK(is_rect_empty(main_win.new_temp_button_rect_px()));
    CHECK(!coord.has_pending_temp_saves());

    const std::optional<std::string> disk_body = read_file_bytes(temp_file_path(appdata, id0));
    CHECK(disk_body.has_value());
    if (disk_body.has_value()) {
        CHECK_EQ(*disk_body, std::string("Unsaved body"));
    }

    // Step 4: Reload into a fresh AppCoordinator and verify title and body round-tripped.
    AppCoordinator reloaded(make_sandboxed_services(make_session_io(appdata)));
    const SessionLoadResult load_res = reloaded.load_and_hydrate_session();
    REQUIRE(load_res.status == SessionLoadStatus::Ok);
    const NoteRecord* reloaded_rec0 = reloaded.store().find(id0);
    REQUIRE(reloaded_rec0 != nullptr);
    CHECK_EQ(reloaded_rec0->title, std::string("ZzzFilteredOut.md"));
    CHECK_EQ(reloaded_rec0->body, std::string("Unsaved body"));

    main_win.destroy();
    drain_wm_quit();
}
