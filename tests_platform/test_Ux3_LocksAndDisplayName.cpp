#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/NotePaneView.hpp"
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
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pin_notes::core::NoteId;
using pin_notes::core::NoteKind;
using pin_notes::core::NoteLockMode;
using pin_notes::core::NoteRecord;
using pin_notes::core::OpenedNoteEntry;
using pin_notes::core::SessionLoadResult;
using pin_notes::core::SessionLoadStatus;
using pin_notes::core::SessionSnapshot;
using pin_notes::core::kInvalidNoteId;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::platform::make_session_io;
using pin_notes::platform::read_file_bytes_detailed;
using pin_notes::platform::wide_to_utf8;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::MainWindow;
using pin_notes::ui::MainWindowDialogHooks;
using pin_notes::ui::NotePaneTooltipHit;
using pin_notes::ui::NotePaneView;
using pin_notes::ui::OpenFileOutcome;
using pin_notes::ui::OpenFileStatus;
using pin_notes::ui::PopOutWindow;
using pin_notes::ui::SaveAsOutcome;
using pin_notes::ui::dip_to_px;

constexpr COLORREF kLockViewOnlyBlue = RGB(10, 36, 106);
constexpr COLORREF kLockReadOnlyRed = RGB(128, 0, 0);

std::uint32_t pack_rgb(COLORREF c) noexcept {
    return (static_cast<std::uint32_t>(GetRValue(c)) << 16) |
           (static_cast<std::uint32_t>(GetGValue(c)) << 8) |
           static_cast<std::uint32_t>(GetBValue(c));
}

struct DibCanvas {
    int w = 0;
    int h = 0;
    UniqueMemoryDc dc{};
    UniqueGdiObject<HBITMAP> bmp{};
    HGDIOBJ old_bmp = nullptr;
    std::uint32_t* pixels = nullptr;

    DibCanvas(int width, int height) noexcept : w(width), h(height) {
        dc.reset(::CreateCompatibleDC(nullptr));
        if (!dc || w <= 0 || h <= 0) {
            return;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        bmp.reset(::CreateDIBSection(dc.get(), &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
        if (!bmp || bits == nullptr) {
            return;
        }
        pixels = static_cast<std::uint32_t*>(bits);
        old_bmp = ::SelectObject(dc.get(), bmp.get());
    }

    ~DibCanvas() noexcept {
        if (dc && old_bmp != nullptr) {
            ::SelectObject(dc.get(), old_bmp);
        }
    }

    bool valid() const noexcept { return dc && bmp && pixels != nullptr && old_bmp != nullptr; }

    void clear(COLORREF c) noexcept {
        if (!valid()) {
            return;
        }
        ::GdiFlush();
        std::fill_n(pixels, static_cast<std::size_t>(w) * static_cast<std::size_t>(h), pack_rgb(c));
    }

    COLORREF at(int x, int y) const noexcept {
        const std::uint32_t v =
            pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                   static_cast<std::size_t>(x)] &
            0x00FFFFFFu;
        return RGB((v >> 16) & 0xFFu, (v >> 8) & 0xFFu, v & 0xFFu);
    }

    std::size_t count_color_in_rect(const RECT& rc, COLORREF target) const noexcept {
        if (!valid()) {
            return 0;
        }
        ::GdiFlush();
        const int x0 = std::clamp<int>(static_cast<int>(rc.left), 0, w);
        const int x1 = std::clamp<int>(static_cast<int>(rc.right), 0, w);
        const int y0 = std::clamp<int>(static_cast<int>(rc.top), 0, h);
        const int y1 = std::clamp<int>(static_cast<int>(rc.bottom), 0, h);
        std::size_t count = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                if (at(x, y) == target) {
                    ++count;
                }
            }
        }
        return count;
    }
};

CoordinatorServices make_headless_services(const std::wstring& appdata_dir,
                                           std::vector<std::string>* opened_links = nullptr) {
    CoordinatorServices svc{};
    svc.session_io = make_session_io(appdata_dir);
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\Test\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    if (opened_links != nullptr) {
        svc.open_hyperlink = [opened_links](std::string_view href) {
            opened_links->emplace_back(href);
            return true;
        };
    } else {
        svc.open_hyperlink = [](std::string_view) { return true; };
    }
    return svc;
}

std::wstring get_window_text_w(HWND hwnd) {
    const int len = ::GetWindowTextLengthW(hwnd);
    if (len <= 0) {
        return {};
    }
    std::wstring buf(static_cast<std::size_t>(len) + 1u, L'\0');
    const int got = ::GetWindowTextW(hwnd, buf.data(), len + 1);
    buf.resize(static_cast<std::size_t>(std::max(0, got)));
    return buf;
}

bool rect_is_empty(const RECT& rc) noexcept {
    return rc.right <= rc.left || rc.bottom <= rc.top;
}

}  // namespace

TEST(SliceUx3_LocksAndDisplayName, SessionHydrationAndSnapshotRoundTripPreservesLocksAndAliases) {
    ScopedTempDir root(L"Ux3_Hydration");
    REQUIRE(root.valid());
    const std::wstring appdata = root.create_subdir(L"appdata");
    const std::wstring docs = root.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring file_a_w = docs + L"\\ROADMAP.md";
    const std::wstring file_b_w = docs + L"\\notes.txt";
    REQUIRE(write_file_bytes(file_a_w, "# Roadmap\r\n- [ ] Ship UX-3\r\n"));
    REQUIRE(write_file_bytes(file_b_w, "Plain text content\r\n"));

    NoteId temp_id = kInvalidNoteId;
    NoteId open_a_id = kInvalidNoteId;
    NoteId open_b_id = kInvalidNoteId;

    {
        AppCoordinator coord(make_headless_services(appdata));
        temp_id = coord.create_temporary_note();
        REQUIRE(temp_id != kInvalidNoteId);
        CHECK(coord.edit_note_body(temp_id, "Temp body before lock") > 0u);
        CHECK(coord.has_pending_temp_saves());
        // Locking a Temporary Note must flush pending temp saves and persist session.ini.
        CHECK(coord.set_note_lock_mode(temp_id, NoteLockMode::ViewOnly));
        CHECK(!coord.has_pending_temp_saves());

        const OpenFileOutcome oa = coord.open_file_from_wide_path(file_a_w);
        REQUIRE(oa.status == OpenFileStatus::Ok);
        open_a_id = oa.note_id;
        CHECK(coord.set_note_display_alias(open_a_id, "Product Roadmap"));
        CHECK(coord.set_note_lock_mode(open_a_id, NoteLockMode::ReadOnly));

        const OpenFileOutcome ob = coord.open_file_from_wide_path(file_b_w);
        REQUIRE(ob.status == OpenFileStatus::Ok);
        open_b_id = ob.note_id;
        CHECK(coord.set_note_display_alias(open_b_id, "Scratch Log"));
        CHECK(coord.set_note_lock_mode(open_b_id, NoteLockMode::ViewOnly));

        const SessionSnapshot snap = coord.build_session_snapshot();
        REQUIRE(snap.opened_notes.size() == std::size_t{2});
        CHECK_EQ(snap.opened_notes[0].display_alias, std::string("Product Roadmap"));
        CHECK(snap.opened_notes[0].lock_mode == NoteLockMode::ReadOnly);
        CHECK_EQ(snap.opened_notes[1].display_alias, std::string("Scratch Log"));
        CHECK(snap.opened_notes[1].lock_mode == NoteLockMode::ViewOnly);
    }

    // Reload into a brand-new AppCoordinator and verify full round-trip hydration.
    {
        AppCoordinator coord2(make_headless_services(appdata));
        const SessionLoadResult loaded = coord2.load_and_hydrate_session();
        REQUIRE(loaded.status == SessionLoadStatus::Ok);

        const NoteRecord* temp_rec = coord2.store().find(temp_id);
        REQUIRE(temp_rec != nullptr);
        CHECK(temp_rec->kind == NoteKind::Temporary);
        CHECK_EQ(temp_rec->body, std::string("Temp body before lock"));
        CHECK(temp_rec->lock_mode == NoteLockMode::ViewOnly);

        const NoteRecord* rec_a = coord2.store().find(open_a_id);
        REQUIRE(rec_a != nullptr);
        CHECK(rec_a->kind == NoteKind::Opened);
        CHECK_EQ(rec_a->title, std::string("ROADMAP.md"));
        CHECK_EQ(rec_a->display_alias, std::string("Product Roadmap"));
        CHECK(rec_a->lock_mode == NoteLockMode::ReadOnly);

        const NoteRecord* rec_b = coord2.store().find(open_b_id);
        REQUIRE(rec_b != nullptr);
        CHECK_EQ(rec_b->title, std::string("notes.txt"));
        CHECK_EQ(rec_b->display_alias, std::string("Scratch Log"));
        CHECK(rec_b->lock_mode == NoteLockMode::ViewOnly);
    }
}

TEST(SliceUx3_LocksAndDisplayName, SaveAsAllowsExportFromReadOnlyButRefusesOverwritingReadOnlyTarget) {
    ScopedTempDir root(L"Ux3_SaveAsGuard");
    REQUIRE(root.valid());
    const std::wstring appdata = root.create_subdir(L"appdata");
    const std::wstring docs = root.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring locked_src_w = docs + L"\\locked_src.md";
    const std::wstring locked_dst_w = docs + L"\\locked_dst.md";
    const std::wstring exported_w = docs + L"\\exported_copy.md";
    REQUIRE(write_file_bytes(locked_src_w, "# Source Locked Content\r\n"));
    REQUIRE(write_file_bytes(locked_dst_w, "# Immutable Target\r\n"));

    AppCoordinator coord(make_headless_services(appdata));
    const NoteId temp_id = coord.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);
    CHECK(coord.edit_note_body(temp_id, "# Attacker Temp Content\r\n") > 0u);

    const OpenFileOutcome src_open = coord.open_file_from_wide_path(locked_src_w);
    REQUIRE(src_open.status == OpenFileStatus::Ok);
    CHECK(coord.set_note_lock_mode(src_open.note_id, NoteLockMode::ReadOnly));

    const OpenFileOutcome dst_open = coord.open_file_from_wide_path(locked_dst_w);
    REQUIRE(dst_open.status == OpenFileStatus::Ok);
    CHECK(coord.set_note_lock_mode(dst_open.note_id, NoteLockMode::ReadOnly));

    const auto locked_dst_u8 = wide_to_utf8(locked_dst_w);
    const auto exported_u8 = wide_to_utf8(exported_w);
    REQUIRE(locked_dst_u8.has_value() && exported_u8.has_value());

    // 1. Attempting to Save As onto a colliding ReadOnly Opened Note MUST fail BEFORE disk write.
    const SaveAsOutcome blocked = coord.save_note_as(temp_id, *locked_dst_u8);
    CHECK(!blocked.ok);
    CHECK(blocked.error.find("Read-Only") != std::string::npos);

    const auto disk_dst = read_file_bytes_detailed(locked_dst_w);
    CHECK_EQ(disk_dst.bytes, std::string("# Immutable Target\r\n"));
    CHECK(coord.store().find(dst_open.note_id) != nullptr);
    CHECK(coord.store().find(temp_id)->kind == NoteKind::Temporary);

    // 2. Exporting FROM a ReadOnly note to a brand-new path MUST succeed without mutating original.
    const SaveAsOutcome exported = coord.save_note_as(src_open.note_id, *exported_u8);
    CHECK(exported.ok);
    const auto disk_exported = read_file_bytes_detailed(exported_w);
    CHECK_EQ(disk_exported.bytes, std::string("# Source Locked Content\r\n"));
    const auto disk_orig = read_file_bytes_detailed(locked_src_w);
    CHECK_EQ(disk_orig.bytes, std::string("# Source Locked Content\r\n"));
}

TEST(SliceUx3_LocksAndDisplayName, ActionSetNoteLockModeDirtyPromptBranchesAndTransitions) {
    ScopedTempDir root(L"Ux3_DirtyPrompt");
    REQUIRE(root.valid());
    const std::wstring appdata = root.create_subdir(L"appdata");
    const std::wstring docs = root.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring file_w = docs + L"\\dirty_lock.md";
    REQUIRE(write_file_bytes(file_w, "Initial disk text\r\n"));

    AppCoordinator coord(make_headless_services(appdata));
    REQUIRE(coord.init_graphics());
    const NoteId temp_id = coord.create_temporary_note();
    REQUIRE(temp_id != kInvalidNoteId);
    const OpenFileOutcome opened = coord.open_file_from_wide_path(file_w);
    REQUIRE(opened.status == OpenFileStatus::Ok);
    const NoteId open_id = opened.note_id;

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));

    // Simple toggle transitions on Temporary Note: Unlocked -> ViewOnly -> ReadOnly -> Unlocked.
    CHECK(mw.action_set_note_lock_mode(temp_id, NoteLockMode::ViewOnly));
    CHECK(coord.store().find(temp_id)->lock_mode == NoteLockMode::ViewOnly);
    CHECK(mw.action_set_note_lock_mode(temp_id, NoteLockMode::ReadOnly));
    CHECK(coord.store().find(temp_id)->lock_mode == NoteLockMode::ReadOnly);
    CHECK(mw.action_set_note_lock_mode(temp_id, NoteLockMode::Unlocked));
    CHECK(coord.store().find(temp_id)->lock_mode == NoteLockMode::Unlocked);

    // Dirty Opened Note — Branch 1: Cancel aborts locking and preserves Dirty + Unlocked.
    CHECK(coord.edit_note_body(open_id, "Unsaved edit 1\r\n") > 0u);
    REQUIRE(coord.store().find(open_id)->sync.dirty);
    int prompt_calls = 0;
    MainWindowDialogHooks hooks{};
    hooks.prompt_save_discard_cancel = [&](HWND, std::wstring_view, std::wstring_view) {
        ++prompt_calls;
        return IDCANCEL;
    };
    mw.set_dialog_hooks(hooks);

    CHECK(!mw.action_set_note_lock_mode(open_id, NoteLockMode::ViewOnly));
    CHECK_EQ(prompt_calls, 1);
    CHECK(coord.store().find(open_id)->lock_mode == NoteLockMode::Unlocked);
    CHECK(coord.store().find(open_id)->sync.dirty);
    CHECK_EQ(coord.store().find(open_id)->body, std::string("Unsaved edit 1\r\n"));

    // Dirty Opened Note — Branch 2: Discard (IDNO) reloads from disk and locks.
    hooks.prompt_save_discard_cancel = [&](HWND, std::wstring_view, std::wstring_view) {
        ++prompt_calls;
        return IDNO;
    };
    mw.set_dialog_hooks(hooks);

    CHECK(mw.action_set_note_lock_mode(open_id, NoteLockMode::ViewOnly));
    CHECK_EQ(prompt_calls, 2);
    CHECK(coord.store().find(open_id)->lock_mode == NoteLockMode::ViewOnly);
    CHECK(!coord.store().find(open_id)->sync.dirty);
    CHECK_EQ(coord.store().find(open_id)->body, std::string("Initial disk text\r\n"));

    // Unlock, edit again, then Branch 3: Save (IDYES) saves to disk and locks to ReadOnly.
    CHECK(mw.action_set_note_lock_mode(open_id, NoteLockMode::Unlocked));
    CHECK(coord.edit_note_body(open_id, "Saved before lock\r\n") > 0u);
    REQUIRE(coord.store().find(open_id)->sync.dirty);

    hooks.prompt_save_discard_cancel = [&](HWND, std::wstring_view, std::wstring_view) {
        ++prompt_calls;
        return IDYES;
    };
    mw.set_dialog_hooks(hooks);

    CHECK(mw.action_set_note_lock_mode(open_id, NoteLockMode::ReadOnly));
    CHECK_EQ(prompt_calls, 3);
    CHECK(coord.store().find(open_id)->lock_mode == NoteLockMode::ReadOnly);
    CHECK(!coord.store().find(open_id)->sync.dirty);
    const auto disk_after_save = read_file_bytes_detailed(file_w);
    CHECK_EQ(disk_after_save.bytes, std::string("Saved before lock\r\n"));

    // Dirty Opened Note — Discard when file is missing on disk aborts locking cleanly.
    CHECK(mw.action_set_note_lock_mode(open_id, NoteLockMode::Unlocked));
    CHECK(coord.edit_note_body(open_id, "Edit after delete\r\n") > 0u);
    REQUIRE(::DeleteFileW(file_w.c_str()) != FALSE);
    hooks.prompt_save_discard_cancel = [&](HWND, std::wstring_view, std::wstring_view) {
        ++prompt_calls;
        return IDNO;
    };
    mw.set_dialog_hooks(hooks);

    CHECK(!mw.action_set_note_lock_mode(open_id, NoteLockMode::ReadOnly));
    CHECK(coord.store().find(open_id)->lock_mode == NoteLockMode::Unlocked);
    CHECK(coord.store().find(open_id)->sync.dirty);
}

TEST(SliceUx3_LocksAndDisplayName, LiveMainWindowAndPopOutLockSyncCheckboxesTooltipsAndPaint) {
    ScopedTempDir root(L"Ux3_LiveSync");
    REQUIRE(root.valid());
    const std::wstring appdata = root.create_subdir(L"appdata");
    const std::wstring docs = root.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring md_w = docs + L"\\tasks.md";
    const std::wstring empty_w = docs + L"\\empty_locked.md";
    REQUIRE(write_file_bytes(
        md_w, "# Tasks\r\n\r\n- [ ] Check me\r\n\r\nVisit [Example](https://example.com)\r\n"));
    REQUIRE(write_file_bytes(empty_w, ""));

    std::vector<std::string> opened_links;
    AppCoordinator coord(make_headless_services(appdata, &opened_links));
    REQUIRE(coord.init_graphics());

    const OpenFileOutcome open_md = coord.open_file_from_wide_path(md_w);
    REQUIRE(open_md.status == OpenFileStatus::Ok);
    const NoteId md_id = open_md.note_id;

    const OpenFileOutcome open_empty = coord.open_file_from_wide_path(empty_w);
    REQUIRE(open_empty.status == OpenFileStatus::Ok);
    const NoteId empty_id = open_empty.note_id;
    CHECK(coord.set_note_lock_mode(empty_id, NoteLockMode::ViewOnly));

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    mw.select_note(md_id);

    PopOutWindow* pop = coord.open_or_focus_popout(md_id, nullptr, false);
    REQUIRE(pop != nullptr);

    // Put BOTH MainWindow and PopOutWindow into Edit Mode while Unlocked.
    mw.note_pane().set_edit_mode(coord.store(), true);
    pop->note_pane().set_edit_mode(coord.store(), true);
    REQUIRE(mw.note_pane().is_edit_mode());
    REQUIRE(pop->note_pane().is_edit_mode());
    CHECK(!rect_is_empty(mw.note_pane().mode_button_rect_px()));
    CHECK(rect_is_empty(mw.note_pane().lock_badge_rect_px()));

    // Lock to ViewOnly -> BOTH windows immediately snap out of Edit Mode & hide View/Edit button.
    CHECK(mw.action_set_note_lock_mode(md_id, NoteLockMode::ViewOnly));
    CHECK(!mw.note_pane().is_edit_mode());
    CHECK(!pop->note_pane().is_edit_mode());
    CHECK((::GetWindowLongPtrW(mw.note_pane().editor_host().hwnd(), GWL_STYLE) & WS_VISIBLE) == 0);
    CHECK((::GetWindowLongPtrW(pop->note_pane().editor_host().hwnd(), GWL_STYLE) & WS_VISIBLE) == 0);
    CHECK(rect_is_empty(mw.note_pane().mode_button_rect_px()));
    CHECK(rect_is_empty(pop->note_pane().mode_button_rect_px()));
    CHECK(!rect_is_empty(mw.note_pane().lock_badge_rect_px()));
    CHECK(!rect_is_empty(pop->note_pane().lock_badge_rect_px()));

    // Ctrl+E is blocked in BOTH windows.
    CHECK(mw.handle_shortcut('E', true, false));
    CHECK(pop->handle_shortcut('E', true, false));
    CHECK(!mw.note_pane().is_edit_mode());
    CHECK(!pop->note_pane().is_edit_mode());

    // Hover tooltip on lock badge reports ViewOnly tooltip.
    {
        const RECT badge = mw.note_pane().lock_badge_rect_px();
        const int bx = (badge.left + badge.right) / 2;
        const int by = (badge.top + badge.bottom) / 2;
        const auto tip = mw.note_pane().hit_test_tooltip(coord.store(), bx, by);
        REQUIRE(tip.has_value());
        CHECK(tip->text ==
              std::wstring(L"Locked to View Mode (editing disabled; checkboxes active)"));
    }

    // Offscreen DIB paint smoke in ViewOnly verifies #0A246A padlock badge pixels in header.
    {
        RECT cr{};
        REQUIRE(::GetClientRect(mw.hwnd(), &cr) != FALSE);
        DibCanvas canvas(static_cast<int>(cr.right - cr.left), static_cast<int>(cr.bottom - cr.top));
        REQUIRE(canvas.valid());
        canvas.clear(RGB(255, 0, 255));
        mw.paint_to_dc(canvas.dc.get());
        CHECK(canvas.count_color_in_rect(mw.note_pane().lock_badge_rect_px(), kLockViewOnlyBlue) >=
              8u);
    }

    // ViewOnly: checkbox click MUST work, hand cursor MUST be true, and disk MUST auto-write!
    {
        const auto& layout = mw.note_pane().view_layout();
        REQUIRE(!layout.checkbox_targets.empty());
        const auto& cb = layout.checkbox_targets.front().rect;
        // Find content origin via paint/layout — query view area via checkbox hit inside client.
        // We can compute exact client coordinates using the pane's known layout by scanning or
        // directly testing via NotePaneView layout coordinates.
        RECT cr{};
        REQUIRE(::GetClientRect(mw.hwnd(), &cr) != FALSE);
        const int cw = static_cast<int>(cr.right - cr.left);
        const int ch = static_cast<int>(cr.bottom - cr.top);
        const int mid_left = static_cast<int>(mw.left_list_rect_px().right) + 8;
        const int mid_right = static_cast<int>(mw.note_pane().chapters_button_rect_px().right);
        REQUIRE(mid_right > mid_left);
        int cb_x = -1;
        int cb_y = -1;
        for (int y = 40; y < ch && cb_x < 0; y += 2) {
            for (int x = mid_left; x < mid_right; x += 2) {
                if (mw.note_pane().wants_hand_cursor(coord.store(), x, y)) {
                    cb_x = x;
                    cb_y = y;
                    break;
                }
            }
        }
        REQUIRE(cb_x >= 0 && cb_y >= 0);
        CHECK(mw.note_pane().wants_hand_cursor(coord.store(), cb_x, cb_y));
        CHECK(mw.note_pane().handle_lbutton_down(coord.store(), cb_x, cb_y));
        CHECK(coord.store().find(md_id)->body.find("- [x] Check me") != std::string::npos);
        const auto disk_after_cb = read_file_bytes_detailed(md_w);
        CHECK(disk_after_cb.bytes.find("- [x] Check me") != std::string::npos);

        // Now lock to ReadOnly: checkbox click & hand cursor MUST be blocked (zero disk writes!),
        // while hyperlinks remain hand-cursored and clickable!
        CHECK(mw.action_set_note_lock_mode(md_id, NoteLockMode::ReadOnly));
        CHECK(!mw.note_pane().wants_hand_cursor(coord.store(), cb_x, cb_y));
        const std::uint64_t rev_before = coord.store().find(md_id)->content_revision;
        (void)mw.note_pane().handle_lbutton_down(coord.store(), cb_x, cb_y);
        CHECK_EQ(coord.store().find(md_id)->content_revision, rev_before);
        CHECK(coord.store().find(md_id)->body.find("- [x] Check me") != std::string::npos);

        // Verify ReadOnly tooltip and #800000 padlock badge pixels.
        const RECT badge = mw.note_pane().lock_badge_rect_px();
        const auto tip = mw.note_pane().hit_test_tooltip(
            coord.store(), (badge.left + badge.right) / 2, (badge.top + badge.bottom) / 2);
        REQUIRE(tip.has_value());
        CHECK(tip->text ==
              std::wstring(L"Locked to Read-Only (editing & checkboxes disabled)"));

        DibCanvas canvas(cw, ch);
        REQUIRE(canvas.valid());
        canvas.clear(RGB(255, 0, 255));
        mw.paint_to_dc(canvas.dc.get());
        CHECK(canvas.count_color_in_rect(badge, kLockReadOnlyRed) >= 8u);

        // Hyperlink must still show hand cursor and open on click in ReadOnly mode!
        int link_x = -1;
        int link_y = -1;
        for (int y = cb_y + 10; y < ch && link_x < 0; y += 2) {
            for (int x = mid_left; x < mid_right; x += 2) {
                if (mw.note_pane().wants_hand_cursor(coord.store(), x, y)) {
                    link_x = x;
                    link_y = y;
                    break;
                }
            }
        }
        REQUIRE(link_x >= 0 && link_y >= 0);
        CHECK(mw.note_pane().handle_lbutton_down(coord.store(), link_x, link_y));
        REQUIRE(opened_links.size() == std::size_t{1});
        CHECK_EQ(opened_links[0], std::string("https://example.com"));
        (void)cb;
    }

    // Selecting an EMPTY locked note MUST open in View Mode (never auto-Edit).
    mw.select_note(empty_id);
    CHECK(!mw.note_pane().is_edit_mode());

    // Unlocking restores mode button and allows Ctrl+E again.
    mw.select_note(md_id);
    CHECK(mw.action_set_note_lock_mode(md_id, NoteLockMode::Unlocked));
    CHECK(!rect_is_empty(mw.note_pane().mode_button_rect_px()));
    CHECK(rect_is_empty(mw.note_pane().lock_badge_rect_px()));
    CHECK(mw.handle_shortcut('E', true, false));
    CHECK(mw.note_pane().is_edit_mode());
}

TEST(SliceUx3_LocksAndDisplayName, DisplayNameActionsSearchCaptionsSaveAsAndAdversarialPaint) {
    ScopedTempDir root(L"Ux3_DisplayName");
    REQUIRE(root.valid());
    const std::wstring appdata = root.create_subdir(L"appdata");
    const std::wstring docs = root.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring file_w = docs + L"\\ROADMAP.md";
    const std::wstring export_w = docs + L"\\export_check.md";
    REQUIRE(write_file_bytes(file_w, "# Roadmap\r\nMilestone body\r\n"));

    AppCoordinator coord(make_headless_services(appdata));
    REQUIRE(coord.init_graphics());
    const OpenFileOutcome opened = coord.open_file_from_wide_path(file_w);
    REQUIRE(opened.status == OpenFileStatus::Ok);
    const NoteId open_id = opened.note_id;

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    mw.select_note(open_id);

    PopOutWindow* pop = coord.open_or_focus_popout(open_id, nullptr, false);
    REQUIRE(pop != nullptr);
    CHECK(get_window_text_w(pop->hwnd()) == std::wstring(L"ROADMAP.md"));

    // 1. Set Display Name via prompt_rename hook -> live captions update, disk untouched.
    std::wstring seen_initial;
    std::wstring suggested_save_name;
    MainWindowDialogHooks hooks{};
    hooks.prompt_rename = [&](HWND, std::wstring_view current) -> std::optional<std::wstring> {
        seen_initial.assign(current);
        return std::wstring(L"Launch Plan");
    };
    hooks.prompt_confirm_yes_no = [](HWND, std::wstring_view, std::wstring_view) { return true; };
    hooks.pick_save_file = [&](HWND, std::wstring_view suggested) -> std::optional<std::wstring> {
        suggested_save_name.assign(suggested);
        return std::nullopt;  // Cancel after capturing suggested filename.
    };
    mw.set_dialog_hooks(hooks);

    mw.action_set_display_name(open_id);
    CHECK(seen_initial.empty());
    CHECK_EQ(coord.store().find(open_id)->display_alias, std::string("Launch Plan"));
    CHECK_EQ(coord.store().find(open_id)->title, std::string("ROADMAP.md"));
    CHECK(get_window_text_w(pop->hwnd()) == std::wstring(L"Launch Plan (ROADMAP.md)"));
    CHECK(get_window_text_w(mw.hwnd()) == std::wstring(L"Pin Notes \u2014 Launch Plan (ROADMAP.md)"));

    // Save As suggested filename MUST still use real filename (ROADMAP.md), NEVER the alias!
    CHECK(mw.handle_shortcut('S', true, true));
    CHECK(suggested_save_name == std::wstring(L"ROADMAP.md"));

    // Search bar finds Opened Note by its Display Name alias!
    ::SetWindowTextW(mw.search_edit_hwnd(), L"Launch Plan");
    REQUIRE(mw.filtered_note_ids().size() == std::size_t{1});
    CHECK_EQ(mw.filtered_note_ids()[0], open_id);
    ::SetWindowTextW(mw.search_edit_hwnd(), L"");

    // 2. Adversarial string alias + ReadOnly lock offscreen DIB paint smoke on BOTH windows.
    hooks.prompt_rename = [&](HWND, std::wstring_view current) -> std::optional<std::wstring> {
        seen_initial.assign(current);
        return std::wstring(L"100% %s %n (Spec)");
    };
    mw.set_dialog_hooks(hooks);
    mw.action_set_display_name(open_id);
    CHECK(seen_initial == std::wstring(L"Launch Plan"));
    CHECK(mw.action_set_note_lock_mode(open_id, NoteLockMode::ReadOnly));

    {
        RECT mw_cr{};
        REQUIRE(::GetClientRect(mw.hwnd(), &mw_cr) != FALSE);
        DibCanvas mw_canvas(static_cast<int>(mw_cr.right - mw_cr.left),
                            static_cast<int>(mw_cr.bottom - mw_cr.top));
        REQUIRE(mw_canvas.valid());
        mw_canvas.clear(RGB(255, 0, 255));
        mw.paint_to_dc(mw_canvas.dc.get());

        RECT pop_cr{};
        REQUIRE(::GetClientRect(pop->hwnd(), &pop_cr) != FALSE);
        DibCanvas pop_canvas(static_cast<int>(pop_cr.right - pop_cr.left),
                             static_cast<int>(pop_cr.bottom - pop_cr.top));
        REQUIRE(pop_canvas.valid());
        pop_canvas.clear(RGB(255, 0, 255));
        pop->paint_to_dc(pop_canvas.dc.get());
        CHECK(pop_canvas.count_color_in_rect(pop->note_pane().lock_badge_rect_px(),
                                             kLockReadOnlyRed) >= 8u);
    }

    // 3. Clearing alias with empty string restores bare filename everywhere.
    hooks.prompt_rename = [](HWND, std::wstring_view) -> std::optional<std::wstring> {
        return std::wstring(L"");
    };
    mw.set_dialog_hooks(hooks);
    mw.action_set_display_name(open_id);
    CHECK(coord.store().find(open_id)->display_alias.empty());
    CHECK(get_window_text_w(pop->hwnd()) == std::wstring(L"ROADMAP.md"));
    CHECK(get_window_text_w(mw.hwnd()) == std::wstring(L"Pin Notes \u2014 ROADMAP.md"));

    // 4. Inline edit box path (no prompt_rename hook): pre-fills alias, commits on VK_RETURN,
    // and clears on empty string.
    mw.set_dialog_hooks(MainWindowDialogHooks{});
    mw.action_set_display_name(open_id);
    REQUIRE(mw.rename_edit_hwnd() != nullptr);
    CHECK_EQ(mw.renaming_note_id(), open_id);
    ::SetWindowTextW(mw.rename_edit_hwnd(), L"Inline Alias");
    ::SendMessageW(mw.rename_edit_hwnd(), WM_KEYDOWN, VK_RETURN, 0);
    CHECK(mw.rename_edit_hwnd() == nullptr);
    CHECK_EQ(coord.store().find(open_id)->display_alias, std::string("Inline Alias"));

    // Re-open inline edit -> pre-filled with "Inline Alias", clear to "" and commit.
    mw.action_set_display_name(open_id);
    REQUIRE(mw.rename_edit_hwnd() != nullptr);
    CHECK(get_window_text_w(mw.rename_edit_hwnd()) == std::wstring(L"Inline Alias"));
    ::SetWindowTextW(mw.rename_edit_hwnd(), L"");
    ::SendMessageW(mw.rename_edit_hwnd(), WM_KEYDOWN, VK_RETURN, 0);
    CHECK(mw.rename_edit_hwnd() == nullptr);
    CHECK(coord.store().find(open_id)->display_alias.empty());

    // Original file on disk must remain 100% untouched throughout all alias operations.
    const auto disk_final = read_file_bytes_detailed(file_w);
    CHECK_EQ(disk_final.bytes, std::string("# Roadmap\r\nMilestone body\r\n"));
    (void)export_w;
}

TEST(SliceUx3_LocksAndDisplayName, ReadOnlySaveNoteAndCtrlSRefuseDiskWritesIncludingMissing) {
    ScopedTempDir root(L"Ux3_ReadOnlySave");
    REQUIRE(root.valid());
    const std::wstring appdata = root.create_subdir(L"appdata");
    const std::wstring docs = root.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring ro_w = docs + L"\\ro.md";
    const std::wstring dirty_w = docs + L"\\dirty_unlock.md";
    REQUIRE(write_file_bytes(ro_w, "# Original RO\r\n"));
    REQUIRE(write_file_bytes(dirty_w, "# Initial Dirty\r\n"));

    std::vector<std::wstring> error_popups;
    CoordinatorServices svc = make_headless_services(appdata);
    svc.show_message_box = [&](HWND, std::wstring_view, std::wstring_view msg, UINT) {
        error_popups.emplace_back(msg);
    };
    AppCoordinator coord(std::move(svc));
    REQUIRE(coord.init_graphics());

    const OpenFileOutcome ro_open = coord.open_file_from_wide_path(ro_w);
    const OpenFileOutcome dirty_open = coord.open_file_from_wide_path(dirty_w);
    REQUIRE(ro_open.status == OpenFileStatus::Ok);
    REQUIRE(dirty_open.status == OpenFileStatus::Ok);
    const NoteId ro_id = ro_open.note_id;
    const NoteId dirty_id = dirty_open.note_id;

    REQUIRE(coord.set_note_lock_mode(ro_id, NoteLockMode::ReadOnly));

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    mw.select_note(ro_id);

    PopOutWindow* pop = coord.open_or_focus_popout(ro_id, nullptr, false);
    REQUIRE(pop != nullptr);

    // 1. Externally modify ro.md on disk, then attempt direct save_note & Ctrl+S in both windows.
    REQUIRE(write_file_bytes(ro_w, "# External Disk Edit\r\n"));
    const pin_notes::ui::SaveNoteOutcome out1 = coord.save_note(ro_id);
    CHECK(out1.status == pin_notes::ui::SaveNoteStatus::ReadOnly);
    CHECK(mw.handle_shortcut('S', true, false));
    CHECK(pop->handle_shortcut('S', true, false));
    CHECK(error_popups.empty());

    const auto disk_ext = read_file_bytes_detailed(ro_w);
    CHECK_EQ(disk_ext.bytes, std::string("# External Disk Edit\r\n"));

    // 2. Delete ro.md (Missing) and confirm save_note & Ctrl+S NEVER recreate it on disk.
    REQUIRE(::DeleteFileW(ro_w.c_str()) != FALSE);
    REQUIRE(coord.store().mark_missing(ro_id));
    const pin_notes::ui::SaveNoteOutcome out2 = coord.save_note(ro_id);
    CHECK(out2.status == pin_notes::ui::SaveNoteStatus::ReadOnly);
    CHECK(mw.handle_shortcut('S', true, false));
    CHECK(pop->handle_shortcut('S', true, false));
    CHECK(error_popups.empty());
    CHECK_EQ(::GetFileAttributesW(ro_w.c_str()), static_cast<DWORD>(INVALID_FILE_ATTRIBUTES));

    // 3. Contrast: Dirty Unlocked note still saves to disk before locking via IDYES.
    CHECK(coord.edit_note_body(dirty_id, "# Saved Before ReadOnly\r\n") > 0u);
    MainWindowDialogHooks hooks{};
    hooks.prompt_save_discard_cancel = [](HWND, std::wstring_view, std::wstring_view) {
        return IDYES;
    };
    mw.set_dialog_hooks(hooks);
    CHECK(mw.action_set_note_lock_mode(dirty_id, NoteLockMode::ReadOnly));
    CHECK(coord.store().find(dirty_id)->lock_mode == NoteLockMode::ReadOnly);
    const auto disk_dirty = read_file_bytes_detailed(dirty_w);
    CHECK_EQ(disk_dirty.bytes, std::string("# Saved Before ReadOnly\r\n"));
}

TEST(SliceUx3_LocksAndDisplayName, SaveAsActionTargetingReadOnlyPeerSkipsOverwriteConfirmation) {
    ScopedTempDir root(L"Ux3_SaveAsSkipPrompt");
    REQUIRE(root.valid());
    const std::wstring appdata = root.create_subdir(L"appdata");
    const std::wstring docs = root.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring ro_target_w = docs + L"\\protected.md";
    REQUIRE(write_file_bytes(ro_target_w, "# Protected Original\r\n"));

    std::vector<std::wstring> error_messages;
    CoordinatorServices svc = make_headless_services(appdata);
    svc.show_message_box = [&](HWND, std::wstring_view, std::wstring_view msg, UINT) {
        error_messages.emplace_back(msg);
    };
    AppCoordinator coord(std::move(svc));
    REQUIRE(coord.init_graphics());

    const NoteId src_temp_id = coord.create_temporary_note();
    REQUIRE(src_temp_id != kInvalidNoteId);
    CHECK(coord.edit_note_body(src_temp_id, "# Overwrite Attempt\r\n") > 0u);

    const OpenFileOutcome ro_open = coord.open_file_from_wide_path(ro_target_w);
    REQUIRE(ro_open.status == OpenFileStatus::Ok);
    REQUIRE(coord.set_note_lock_mode(ro_open.note_id, NoteLockMode::ReadOnly));

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    mw.select_note(src_temp_id);

    std::vector<std::wstring> prompts;
    MainWindowDialogHooks hooks{};
    hooks.prompt_confirm_yes_no = [&](HWND, std::wstring_view, std::wstring_view msg) {
        prompts.emplace_back(msg);
        return true;
    };
    hooks.pick_save_file = [&](HWND, std::wstring_view) -> std::optional<std::wstring> {
        return ro_target_w;
    };
    mw.set_dialog_hooks(hooks);

    // Trigger Save As (Ctrl+Shift+S): only the initial Save As confirmation should appear;
    // the colliding "Overwrite and merge onto it?" prompt MUST be skipped for a ReadOnly target.
    CHECK(mw.handle_shortcut('S', true, true));
    REQUIRE(prompts.size() == std::size_t{1});
    for (const std::wstring& p : prompts) {
        CHECK(p.find(L"Overwrite and merge onto it?") == std::wstring::npos);
    }
    REQUIRE(error_messages.size() == std::size_t{1});
    CHECK(error_messages[0].find(L"Read-Only") != std::wstring::npos);

    const auto disk_protected = read_file_bytes_detailed(ro_target_w);
    CHECK_EQ(disk_protected.bytes, std::string("# Protected Original\r\n"));
}

TEST(SliceUx3_LocksAndDisplayName,
     MainWindowCaptionCacheStaysSyncedAcrossAliasesSwitchesAndKeystrokes) {
    ScopedTempDir root(L"Ux3_CaptionCache");
    REQUIRE(root.valid());
    const std::wstring appdata = root.create_subdir(L"appdata");
    const std::wstring docs = root.create_subdir(L"docs");
    REQUIRE(!appdata.empty() && !docs.empty());

    const std::wstring a_w = docs + L"\\alpha.md";
    const std::wstring b_w = docs + L"\\beta.txt";
    REQUIRE(write_file_bytes(a_w, "# Alpha\r\n"));
    REQUIRE(write_file_bytes(b_w, "Beta body\r\n"));

    AppCoordinator coord(make_headless_services(appdata));
    REQUIRE(coord.init_graphics());
    const OpenFileOutcome oa = coord.open_file_from_wide_path(a_w);
    const OpenFileOutcome ob = coord.open_file_from_wide_path(b_w);
    REQUIRE(oa.status == OpenFileStatus::Ok);
    REQUIRE(ob.status == OpenFileStatus::Ok);

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    mw.select_note(oa.note_id);
    CHECK(get_window_text_w(mw.hwnd()) == std::wstring(L"Pin Notes \u2014 alpha.md"));

    // Alias update refreshes cached_caption_ live.
    REQUIRE(coord.set_note_display_alias(oa.note_id, "Alpha Spec"));
    CHECK(get_window_text_w(mw.hwnd()) ==
          std::wstring(L"Pin Notes \u2014 Alpha Spec (alpha.md)"));

    // Body edits (NoteContentChanged) keep cached_caption_ intact.
    CHECK(coord.edit_note_body(oa.note_id, "# Alpha\r\nTyped keystroke\r\n") > 0u);
    CHECK(get_window_text_w(mw.hwnd()) ==
          std::wstring(L"Pin Notes \u2014 Alpha Spec (alpha.md)"));

    // Selection switch updates cached_caption_ to the new active note.
    mw.select_note(ob.note_id);
    CHECK(get_window_text_w(mw.hwnd()) == std::wstring(L"Pin Notes \u2014 beta.txt"));

    // Offscreen DIB title-bar paint succeeds cleanly with cached_caption_.
    RECT cr{};
    REQUIRE(::GetClientRect(mw.hwnd(), &cr) != FALSE);
    DibCanvas canvas(static_cast<int>(cr.right - cr.left), static_cast<int>(cr.bottom - cr.top));
    REQUIRE(canvas.valid());
    canvas.clear(RGB(255, 0, 255));
    mw.paint_to_dc(canvas.dc.get());
}
