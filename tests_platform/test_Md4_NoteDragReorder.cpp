#include "TestFramework.hpp"
#include "Md4DragTestHelpers.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/NoteListDrag.hpp"
#include "ui/PopOutWindow.hpp"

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
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pin_notes::core::NoteId;
using pin_notes::core::NoteKind;
using pin_notes::core::NoteRecord;
using pin_notes::core::SessionLoadResult;
using pin_notes::core::SessionLoadStatus;
using pin_notes::core::kInvalidNoteId;
using pin_notes::core::load_session;
using pin_notes::platform::make_session_io;
using pin_notes::platform::wide_to_utf8;
using pin_notes::test_platform::OffscreenDib;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::pack_client_lparam;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::MainWindow;
using pin_notes::ui::NoteReorderTarget;
using pin_notes::ui::PopOutWindow;
using pin_notes::test_platform::compute_note_reorder_target;
using pin_notes::ui::compute_uniform_note_reorder_target;
using pin_notes::ui::exceeds_drag_threshold;

CoordinatorServices make_headless_services(const std::wstring& appdata_dir) {
    CoordinatorServices svc{};
    svc.session_io = make_session_io(appdata_dir);
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    svc.get_exe_path = []() { return std::wstring(L"C:\\Test\\PinNotes.exe"); };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    return svc;
}

std::vector<NoteId> ids_of_kind(const AppCoordinator& coord, NoteKind kind) {
    std::vector<NoteId> out;
    for (const NoteRecord& rec : coord.store().notes()) {
        if (rec.kind == kind) {
            out.push_back(rec.id);
        }
    }
    return out;
}

}  // namespace

TEST(Md4_NoteDragReorder, PureDragThresholdAndTargetMathBoundaries) {
    // 1. Threshold enforces at least 4px even if SM_CXDRAG/SM_CYDRAG < 4.
    CHECK(!exceeds_drag_threshold(100, 100, 103, 103, 0, 0));
    CHECK(!exceeds_drag_threshold(100, 100, 97, 97, 2, 2));
    CHECK(exceeds_drag_threshold(100, 100, 104, 100, 1, 1));
    CHECK(exceeds_drag_threshold(100, 100, 100, 96, 1, 1));
    // Larger system drag threshold is respected.
    CHECK(!exceeds_drag_threshold(50, 50, 57, 50, 8, 8));
    CHECK(exceeds_drag_threshold(50, 50, 58, 50, 8, 8));

    // 2. Degenerate / single-row / invalid inputs always return is_no_op = true.
    CHECK(compute_note_reorder_target(120, {}, 22, 0).is_no_op);
    CHECK(compute_note_reorder_target(120, {100}, 22, 0).is_no_op);
    CHECK(compute_note_reorder_target(120, {100, 122}, 0, 0).is_no_op);
    CHECK(compute_note_reorder_target(120, {100, 122}, -5, 0).is_no_op);
    CHECK(compute_note_reorder_target(120, {100, 122}, 22, 5).is_no_op);

    // 3. Three rows at tops [100, 122, 144] with row_height = 22 (midpoints 111, 133, 155).
    const std::vector<int> tops = {100, 122, 144};

    // Dragging source_index = 0:
    {
        // Above section clamps to slot 0 (no-op).
        const NoteReorderTarget t_above = compute_note_reorder_target(10, tops, 22, 0);
        CHECK(t_above.is_no_op);
        CHECK_EQ(t_above.indicator_y_px, 100);

        // Directly below source row (slot 1) is also no-op.
        const NoteReorderTarget t_slot1 = compute_note_reorder_target(120, tops, 22, 0);
        CHECK(t_slot1.is_no_op);
        CHECK_EQ(t_slot1.indicator_y_px, 122);

        // Slot 2 (between row 1 and row 2) -> target_index_within_kind = 1.
        const NoteReorderTarget t_slot2 = compute_note_reorder_target(140, tops, 22, 0);
        CHECK(!t_slot2.is_no_op);
        CHECK_EQ(t_slot2.target_index_within_kind, std::size_t{1});
        CHECK_EQ(t_slot2.indicator_y_px, 144);

        // Below last row (clamped to slot 3) -> target_index_within_kind = 2, indicator at bottom.
        const NoteReorderTarget t_end = compute_note_reorder_target(500, tops, 22, 0);
        CHECK(!t_end.is_no_op);
        CHECK_EQ(t_end.target_index_within_kind, std::size_t{2});
        CHECK_EQ(t_end.indicator_y_px, 166);
    }

    // Dragging source_index = 2 (last row):
    {
        // Slot 0 (top) -> target = 0.
        const NoteReorderTarget t0 = compute_note_reorder_target(105, tops, 22, 2);
        CHECK(!t0.is_no_op);
        CHECK_EQ(t0.target_index_within_kind, std::size_t{0});
        CHECK_EQ(t0.indicator_y_px, 100);

        // Slot 1 (between row 0 and row 1) -> target = 1.
        const NoteReorderTarget t1 = compute_note_reorder_target(125, tops, 22, 2);
        CHECK(!t1.is_no_op);
        CHECK_EQ(t1.target_index_within_kind, std::size_t{1});
        CHECK_EQ(t1.indicator_y_px, 122);

        // Slot 2 and slot 3 are no-ops for source_index = 2.
        CHECK(compute_note_reorder_target(145, tops, 22, 2).is_no_op);
        CHECK(compute_note_reorder_target(999, tops, 22, 2).is_no_op);
    }
}

TEST(Md4_NoteDragReorder, MainWindowLiveDragThresholdCommitClampAndSessionPersistence) {
    ScopedTempDir tmp(L"Md4DragCommit");
    REQUIRE(tmp.valid());

    const std::wstring f1 = tmp.path() + L"\\open1.md";
    const std::wstring f2 = tmp.path() + L"\\open2.md";
    const std::wstring f3 = tmp.path() + L"\\open3.md";
    REQUIRE(write_file_bytes(f1, "# Open 1\r\n"));
    REQUIRE(write_file_bytes(f2, "# Open 2\r\n"));
    REQUIRE(write_file_bytes(f3, "# Open 3\r\n"));

    AppCoordinator coord(make_headless_services(tmp.path()));
    REQUIRE(coord.init_graphics());

    const NoteId t1 = coord.create_temporary_note();
    const NoteId t2 = coord.create_temporary_note();
    const NoteId t3 = coord.create_temporary_note();
    const NoteId o1 = coord.open_file_from_wide_path(f1).note_id;
    const NoteId o2 = coord.open_file_from_wide_path(f2).note_id;
    const NoteId o3 = coord.open_file_from_wide_path(f3).note_id;
    REQUIRE(t1 != kInvalidNoteId && t2 != kInvalidNoteId && t3 != kInvalidNoteId);
    REQUIRE(o1 != kInvalidNoteId && o2 != kInvalidNoteId && o3 != kInvalidNoteId);

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));

    const auto r_t1 = mw.note_row_rect_px(t1);
    const auto r_t3 = mw.note_row_rect_px(t3);
    const auto r_o1 = mw.note_row_rect_px(o1);
    const auto r_o3 = mw.note_row_rect_px(o3);
    REQUIRE(r_t1.has_value() && r_t3.has_value() && r_o1.has_value() && r_o3.has_value());

    const int cx = (r_t1->left + r_t1->right) / 2;
    const int cy_t1 = (r_t1->top + r_t1->bottom) / 2;

    // 1. Sub-threshold move does NOT start active drag; release is a no-op.
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx, cy_t1));
    CHECK(mw.is_note_drag_pending());
    CHECK(!mw.is_dragging_note());
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx, cy_t1 + 2));
    CHECK(!mw.is_dragging_note());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, cy_t1 + 2));
    CHECK(!mw.is_note_drag_pending());
    CHECK(!mw.is_dragging_note());
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));

    // 2. Drag t1 far down into Opened Notes -> clamps strictly to end of Temporary Notes section.
    const int cy_o3 = (r_o3->top + r_o3->bottom) / 2;
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx, cy_t1));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx, cy_o3));
    CHECK(mw.is_dragging_note());
    CHECK(!mw.is_drag_target_no_op());
    CHECK_EQ(mw.drag_target_index(), std::size_t{2});
    CHECK_EQ(mw.drag_indicator_y_px(), static_cast<int>(r_t3->bottom));

    // Paint offscreen DIB while drag indicator is active (verifies zero-crash render pass).
    {
        RECT cr{};
        REQUIRE(::GetClientRect(mw.hwnd(), &cr) != FALSE);
        OffscreenDib dib(static_cast<int>(cr.right - cr.left),
                         static_cast<int>(cr.bottom - cr.top));
        REQUIRE(dib.valid());
        mw.paint_to_dc(dib.dc.get());
    }

    // Release commits reorder and persists session.ini.
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, cy_o3));
    CHECK(!mw.is_dragging_note());
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t2, t3, t1}));
    CHECK(ids_of_kind(coord, NoteKind::Opened) == (std::vector<NoteId>{o1, o2, o3}));

    // 3. Drag o3 above o1 (into Temporary Notes area) -> clamps to top of Opened Notes.
    const auto r_o3_now = mw.note_row_rect_px(o3);
    REQUIRE(r_o3_now.has_value());
    const int cy_o3_now = (r_o3_now->top + r_o3_now->bottom) / 2;
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx, cy_o3_now));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx, cy_t1));
    CHECK(mw.is_dragging_note());
    CHECK(!mw.is_drag_target_no_op());
    CHECK_EQ(mw.drag_target_index(), std::size_t{0});
    CHECK_EQ(mw.drag_indicator_y_px(), static_cast<int>(r_o1->top));
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, cy_t1));

    CHECK(ids_of_kind(coord, NoteKind::Opened) == (std::vector<NoteId>{o3, o1, o2}));

    // Verify persisted session.ini matches the new order.
    const SessionLoadResult reloaded = load_session(make_session_io(tmp.path()));
    REQUIRE(reloaded.status == SessionLoadStatus::Ok);
    REQUIRE(reloaded.snapshot.temp_notes.size() == 3u);
    REQUIRE(reloaded.snapshot.opened_notes.size() == 3u);
    CHECK_EQ(reloaded.snapshot.temp_notes[0].id, t2);
    CHECK_EQ(reloaded.snapshot.temp_notes[1].id, t3);
    CHECK_EQ(reloaded.snapshot.temp_notes[2].id, t1);
    CHECK_EQ(reloaded.snapshot.opened_notes[0].id, o3);
    CHECK_EQ(reloaded.snapshot.opened_notes[1].id, o1);
    CHECK_EQ(reloaded.snapshot.opened_notes[2].id, o2);

    mw.destroy();
}

TEST(Md4_NoteDragReorder, ActiveSearchFilterBlocksDragAndCancellationPathsAbortCleanly) {
    ScopedTempDir tmp(L"Md4DragCancel");
    REQUIRE(tmp.valid());

    AppCoordinator coord(make_headless_services(tmp.path()));
    REQUIRE(coord.init_graphics());

    const NoteId t1 = coord.create_temporary_note();
    const NoteId t2 = coord.create_temporary_note();
    const NoteId t3 = coord.create_temporary_note();
    REQUIRE(coord.rename_temporary_note(t1, "Alpha.md"));
    REQUIRE(coord.rename_temporary_note(t2, "AlphaTwo.md"));
    REQUIRE(coord.rename_temporary_note(t3, "Beta.md"));

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));

    const auto r_t1 = mw.note_row_rect_px(t1);
    const auto r_t3 = mw.note_row_rect_px(t3);
    REQUIRE(r_t1.has_value() && r_t3.has_value());
    const int cx = (r_t1->left + r_t1->right) / 2;
    const int cy_t1 = (r_t1->top + r_t1->bottom) / 2;
    const int cy_t3 = (r_t3->top + r_t3->bottom) / 2;

    // 1. Active search filter completely disables drag-reorder.
    ::SetWindowTextW(mw.search_edit_hwnd(), L"Alpha");
    const auto r_filtered_t1 = mw.note_row_rect_px(t1);
    const auto r_filtered_t2 = mw.note_row_rect_px(t2);
    REQUIRE(r_filtered_t1.has_value() && r_filtered_t2.has_value());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
                   pack_client_lparam(cx, (r_filtered_t1->top + r_filtered_t1->bottom) / 2));
    CHECK(!mw.is_note_drag_pending());
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                   pack_client_lparam(cx, r_filtered_t2->bottom));
    CHECK(!mw.is_dragging_note());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, r_filtered_t2->bottom));
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));

    // Clear search filter so drag is enabled again.
    ::SetWindowTextW(mw.search_edit_hwnd(), L"");

    auto begin_active_drag = [&]() {
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx, cy_t1));
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx, cy_t3 + 6));
        CHECK(mw.is_dragging_note());
    };

    // 2. Esc via WM_KEYDOWN cancels drag cleanly.
    begin_active_drag();
    ::SendMessageW(mw.hwnd(), WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(!mw.is_dragging_note());
    CHECK(!mw.is_note_drag_pending());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, cy_t3 + 6));
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));

    // 3. Esc via translate_shortcut_message cancels drag cleanly.
    begin_active_drag();
    MSG esc_msg{};
    esc_msg.hwnd = mw.hwnd();
    esc_msg.message = WM_KEYDOWN;
    esc_msg.wParam = VK_ESCAPE;
    CHECK(mw.translate_shortcut_message(esc_msg));
    CHECK(!mw.is_dragging_note());

    // 4. Right-click (WM_RBUTTONDOWN) cancels drag cleanly.
    begin_active_drag();
    ::SendMessageW(mw.hwnd(), WM_RBUTTONDOWN, MK_RBUTTON, pack_client_lparam(cx, cy_t3));
    CHECK(!mw.is_dragging_note());

    // 5. WM_CAPTURECHANGED cancels drag cleanly.
    begin_active_drag();
    ::SendMessageW(mw.hwnd(), WM_CAPTURECHANGED, 0, 0);
    CHECK(!mw.is_dragging_note());

    // 6. WM_ACTIVATE(WA_INACTIVE) cancels drag cleanly.
    begin_active_drag();
    ::SendMessageW(mw.hwnd(), WM_ACTIVATE, WA_INACTIVE, 0);
    CHECK(!mw.is_dragging_note());

    // 7. WM_LBUTTONDBLCLK cancels pending/active drag cleanly.
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx, cy_t1));
    CHECK(mw.is_note_drag_pending());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDBLCLK, MK_LBUTTON, pack_client_lparam(cx, cy_t1));
    CHECK(!mw.is_note_drag_pending());
    CHECK(!mw.is_dragging_note());

    // 8. Left Panel collapse cancels active drag cleanly.
    begin_active_drag();
    mw.set_left_panel_collapsed(true);
    CHECK(!mw.is_dragging_note());
    mw.set_left_panel_collapsed(false);

    // 9. Inline rename start cancels active drag cleanly.
    begin_active_drag();
    mw.begin_inline_rename(t1);
    CHECK(!mw.is_dragging_note());
    CHECK(mw.rename_edit_hwnd() != nullptr);

    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));
    mw.destroy();
}

TEST(Md4_NoteDragReorder, EditModeAndCodeCopyFeedbackSurviveReorderInMainAndPopOut) {
    ScopedTempDir tmp(L"Md4ZeroChurn");
    REQUIRE(tmp.valid());

    AppCoordinator coord(make_headless_services(tmp.path()));
    REQUIRE(coord.init_graphics());

    const NoteId t1 = coord.create_temporary_note();
    const NoteId t2 = coord.create_temporary_note();
    REQUIRE(coord.edit_note_body(t1, "# Code\r\n\r\n```cpp\r\nint x = 1;\r\n```\r\n") > 0u);
    REQUIRE(coord.edit_note_body(t2, "# Editable\r\n\r\nHello world\r\n") > 0u);

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
    mw.select_note(t1);
    REQUIRE(!mw.note_pane().is_edit_mode());

    // Open PopOutWindow on t2 in Edit Mode.
    PopOutWindow* pop = coord.open_or_focus_popout(t2, nullptr, /*show_window=*/false);
    REQUIRE(pop != nullptr);
    pop->note_pane().set_edit_mode(coord.store(), true);
    REQUIRE(pop->note_pane().is_edit_mode());
    const std::uint64_t pop_rev_before = coord.store().find(t2)->content_revision;

    // Trigger fenced code Copy feedback on MainWindow's NotePaneView via injectable callback
    // (never touching the real OS clipboard).
    bool copy_called = false;
    pin_notes::ui::NotePaneCallbacks cbs{};
    cbs.on_copy_code = [&](std::string_view text) -> bool {
        copy_called = (text.find("int x = 1;") != std::string_view::npos);
        return true;
    };
    cbs.on_edit_body = [&](NoteId id, std::string body) {
        return coord.edit_note_body(id, std::move(body));
    };
    mw.note_pane().set_callbacks(std::move(cbs));

    // Paint once so ViewLayout builds code block button rects.
    {
        RECT cr{};
        REQUIRE(::GetClientRect(mw.hwnd(), &cr) != FALSE);
        OffscreenDib dib(static_cast<int>(cr.right - cr.left),
                         static_cast<int>(cr.bottom - cr.top));
        REQUIRE(dib.valid());
        mw.paint_to_dc(dib.dc.get());
    }

    // Locate the code-block copy button in ViewLayout and click it.
    REQUIRE(!mw.note_pane().view_layout().code_copy_targets.empty());
    bool clicked_copy = false;
    {
        RECT cr{};
        ::GetClientRect(mw.hwnd(), &cr);
        const int x_start = static_cast<int>(mw.left_list_rect_px().right);
        for (int y = 20; y < cr.bottom && !clicked_copy; y += 4) {
            for (int x = x_start; x < cr.right && !clicked_copy; x += 6) {
                if (mw.note_pane().wants_hand_cursor(coord.store(), x, y)) {
                    if (mw.note_pane().handle_lbutton_down(coord.store(), x, y)) {
                        (void)mw.note_pane().handle_lbutton_up(coord.store(), x, y);
                        if (copy_called) {
                            clicked_copy = true;
                        }
                    }
                }
            }
        }
    }
    REQUIRE(clicked_copy);
    REQUIRE(mw.note_pane().copied_code_block_index().has_value());
    const std::size_t copied_idx_before = *mw.note_pane().copied_code_block_index();

    // Now reorder t1 -> index 1 directly in store (simulating drag commit):
    // Both MainWindow's code-copy feedback AND PopOutWindow's Edit Mode must survive untouched!
    REQUIRE(coord.store().reorder_note(t1, 1));
    const auto copied_after = mw.note_pane().copied_code_block_index();
    REQUIRE(copied_after.has_value());
    const std::size_t copied_idx_after = *copied_after;
    CHECK_EQ(copied_idx_after, copied_idx_before);
    CHECK(pop->note_pane().is_edit_mode());
    CHECK_EQ(coord.store().find(t2)->content_revision, pop_rev_before);

    // Now put MainWindow into Edit Mode on t1 and drag t1 back to index 0: Edit Mode survives!
    mw.note_pane().set_edit_mode(coord.store(), true);
    REQUIRE(mw.note_pane().is_edit_mode());
    const auto r_t1 = mw.note_row_rect_px(t1);
    const auto r_t2 = mw.note_row_rect_px(t2);
    REQUIRE(r_t1.has_value() && r_t2.has_value());
    const int cx = (r_t1->left + r_t1->right) / 2;
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
                   pack_client_lparam(cx, (r_t1->top + r_t1->bottom) / 2));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx, r_t2->top + 1));
    CHECK(mw.is_dragging_note());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, r_t2->top + 1));
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2}));
    CHECK(mw.note_pane().is_edit_mode());
    CHECK(mw.note_pane().editor_host().is_visible());

    coord.close_all_popouts();
    mw.destroy();
}

TEST(Md4_NoteDragReorder, UniformTargetMathParityAndExtremeBounds) {
    // Degenerate / single-row / invalid inputs match vector overload identically.
    {
        const NoteReorderTarget empty_u = compute_uniform_note_reorder_target(120, 100, 0, 22, 0);
        const NoteReorderTarget empty_v = compute_note_reorder_target(120, {}, 22, 0);
        CHECK_EQ(empty_u.is_no_op, empty_v.is_no_op);
        CHECK_EQ(empty_u.target_index_within_kind, empty_v.target_index_within_kind);
        CHECK_EQ(empty_u.indicator_y_px, empty_v.indicator_y_px);

        const NoteReorderTarget one_u = compute_uniform_note_reorder_target(120, 100, 1, 22, 0);
        CHECK(one_u.is_no_op);
        CHECK(compute_uniform_note_reorder_target(120, 100, 3, 0, 0).is_no_op);
        CHECK(compute_uniform_note_reorder_target(120, 100, 3, -7, 0).is_no_op);
        CHECK(compute_uniform_note_reorder_target(120, 100, 3, 22, 3).is_no_op);
    }

    // Exact parity sweep across even, odd, and 1px row heights plus negative scrolled start_y.
    const int start_ys[] = {-200, 0, 100};
    const int row_heights[] = {1, 22, 23};
    for (const int start_y : start_ys) {
        for (const int row_h : row_heights) {
            constexpr std::size_t kCount = 5u;
            std::vector<int> tops;
            tops.reserve(kCount);
            for (std::size_t i = 0; i < kCount; ++i) {
                tops.push_back(start_y + static_cast<int>(i) * row_h);
            }
            for (std::size_t src = 0; src < kCount; ++src) {
                for (int dy = -25; dy <= static_cast<int>(kCount) * row_h + 25; ++dy) {
                    const int py = start_y + dy;
                    const NoteReorderTarget u =
                        compute_uniform_note_reorder_target(py, start_y, kCount, row_h, src);
                    const NoteReorderTarget v = compute_note_reorder_target(py, tops, row_h, src);
                    CHECK_EQ(u.is_no_op, v.is_no_op);
                    CHECK_EQ(u.target_index_within_kind, v.target_index_within_kind);
                    CHECK_EQ(u.indicator_y_px, v.indicator_y_px);
                }
            }
        }
    }

    // Extreme INT_MIN / INT_MAX pointer & start coordinates never UB-overflow.
    constexpr int kIntMin = (std::numeric_limits<int>::min)();
    constexpr int kIntMax = (std::numeric_limits<int>::max)();
    {
        // Row tops: [INT_MAX - 55, INT_MAX - 33, INT_MAX - 11], mid_2 = INT_MAX,
        // so py = INT_MAX hits slot = 3 and saturates end_y = INT_MAX + 11 to INT_MAX.
        const NoteReorderTarget sat =
            compute_uniform_note_reorder_target(kIntMax, kIntMax - 55, 3u, 22, 0u);
        CHECK(!sat.is_no_op);
        CHECK_EQ(sat.target_index_within_kind, std::size_t{2});
        CHECK_EQ(sat.indicator_y_px, kIntMax);

        // Non-wrapping 64-bit midpoint: mid_0 = (INT_MAX - 10) + 11 = INT_MAX + 1 > INT_MAX,
        // so py = INT_MAX stays in slot = 0 (target = 0 for src = 2, no-op for src = 0).
        const NoteReorderTarget nowrap_move =
            compute_uniform_note_reorder_target(kIntMax, kIntMax - 10, 3u, 22, 2u);
        CHECK(!nowrap_move.is_no_op);
        CHECK_EQ(nowrap_move.target_index_within_kind, std::size_t{0});
        CHECK_EQ(nowrap_move.indicator_y_px, kIntMax - 10);

        const NoteReorderTarget nowrap_noop =
            compute_uniform_note_reorder_target(kIntMax, kIntMax - 10, 3u, 22, 0u);
        CHECK(nowrap_noop.is_no_op);
        CHECK_EQ(nowrap_noop.indicator_y_px, kIntMax - 10);

        const NoteReorderTarget min_clamp =
            compute_uniform_note_reorder_target(kIntMin, kIntMin + 10, 3u, 22, 2u);
        CHECK(!min_clamp.is_no_op);
        CHECK_EQ(min_clamp.target_index_within_kind, std::size_t{0});
        CHECK_EQ(min_clamp.indicator_y_px, kIntMin + 10);
    }
}

TEST(Md4_NoteDragReorder, RightClickCancelOffClientRecoveryRenameDismissAndStructuralCancel) {
    ScopedTempDir tmp(L"Md4ScottFixes");
    REQUIRE(tmp.valid());

    const std::wstring f1 = tmp.path() + L"\\doc1.md";
    const std::wstring f2 = tmp.path() + L"\\doc2.md";
    REQUIRE(write_file_bytes(f1, "# Doc 1\r\n"));
    REQUIRE(write_file_bytes(f2, "# Doc 2\r\n"));

    AppCoordinator coord(make_headless_services(tmp.path()));
    REQUIRE(coord.init_graphics());

    const NoteId t1 = coord.create_temporary_note();
    const NoteId t2 = coord.create_temporary_note();
    const NoteId t3 = coord.create_temporary_note();
    const NoteId o1 = coord.open_file_from_wide_path(f1).note_id;
    const NoteId o2 = coord.open_file_from_wide_path(f2).note_id;
    REQUIRE(t1 != kInvalidNoteId && t2 != kInvalidNoteId && t3 != kInvalidNoteId);
    REQUIRE(o1 != kInvalidNoteId && o2 != kInvalidNoteId);

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));

    const auto r_t1 = mw.note_row_rect_px(t1);
    const auto r_t3 = mw.note_row_rect_px(t3);
    REQUIRE(r_t1.has_value() && r_t3.has_value());
    const int cx = static_cast<int>((r_t1->left + r_t1->right) / 2);
    const int cy_t1 = static_cast<int>((r_t1->top + r_t1->bottom) / 2);
    const int cy_t3 = static_cast<int>((r_t3->top + r_t3->bottom) / 2);

    auto start_drag_t1 = [&]() {
        const auto cur_r1 = mw.note_row_rect_px(t1);
        const auto cur_r3 = mw.note_row_rect_px(t3);
        REQUIRE(cur_r1.has_value() && cur_r3.has_value());
        ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
                       pack_client_lparam(cx, static_cast<int>((cur_r1->top + cur_r1->bottom) / 2)));
        ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                       pack_client_lparam(cx, static_cast<int>(cur_r3->bottom)));
        CHECK(mw.is_dragging_note());
    };

    // 1. [P0] Right-click drag cancel suppresses paired WM_RBUTTONUP, and recovers cleanly if
    //    released off-client (no WM_RBUTTONUP arrives before the next fresh WM_RBUTTONDOWN).
    start_drag_t1();
    ::SendMessageW(mw.hwnd(), WM_RBUTTONDOWN, MK_RBUTTON, pack_client_lparam(cx, cy_t3));
    CHECK(!mw.is_dragging_note());
    CHECK(mw.is_suppressing_next_rbutton_up());
    ::SendMessageW(mw.hwnd(), WM_RBUTTONUP, 0, pack_client_lparam(cx, cy_t3));
    CHECK(!mw.is_suppressing_next_rbutton_up());

    // Off-client release: WM_RBUTTONDOWN cancels drag, then NO WM_RBUTTONUP arrives;
    // fresh WM_RBUTTONDOWN while not dragging MUST clear the stale suppression latch.
    start_drag_t1();
    ::SendMessageW(mw.hwnd(), WM_RBUTTONDOWN, MK_RBUTTON, pack_client_lparam(cx, cy_t3));
    CHECK(mw.is_suppressing_next_rbutton_up());
    ::SendMessageW(mw.hwnd(), WM_RBUTTONDOWN, MK_RBUTTON, pack_client_lparam(cx, cy_t1));
    CHECK(!mw.is_suppressing_next_rbutton_up());

    // WM_NCRBUTTONUP also clears the latch when released over non-client chrome.
    start_drag_t1();
    ::SendMessageW(mw.hwnd(), WM_RBUTTONDOWN, MK_RBUTTON, pack_client_lparam(cx, cy_t3));
    CHECK(mw.is_suppressing_next_rbutton_up());
    ::SendMessageW(mw.hwnd(), WM_NCRBUTTONUP, HTCAPTION, pack_client_lparam(10, 10));
    CHECK(!mw.is_suppressing_next_rbutton_up());

    // 2. [P1] External NoteListReordered while inline rename is open cleanly dismisses rename_edit_
    //    without mutating the note's title.
    const std::string title_before = coord.store().find(t1)->title;
    mw.begin_inline_rename(t1);
    REQUIRE(mw.rename_edit_hwnd() != nullptr);
    CHECK_EQ(mw.renaming_note_id(), t1);
    ::SetWindowTextW(mw.rename_edit_hwnd(), L"UnsavedRename.md");
    REQUIRE(coord.store().reorder_note(t1, 2u));
    CHECK(mw.rename_edit_hwnd() == nullptr);
    CHECK_EQ(mw.renaming_note_id(), kInvalidNoteId);
    CHECK_EQ(coord.store().find(t1)->title, title_before);
    // Restore [t1, t2, t3] for the structural cancellation checks below.
    REQUIRE(coord.store().reorder_note(t1, 0u));

    // 3. Structural/metadata store events & WM_DPICHANGED cancel active drag & release capture.
    // 3a. NoteAdded cancels active drag.
    start_drag_t1();
    const NoteId t4 = coord.create_temporary_note();
    REQUIRE(t4 != kInvalidNoteId);
    CHECK(!mw.is_dragging_note());
    CHECK(::GetCapture() != mw.hwnd());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, cy_t3));
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3, t4}));

    // 3b. NoteDeleted cancels active drag.
    start_drag_t1();
    REQUIRE(coord.delete_temporary_note(t4));
    CHECK(!mw.is_dragging_note());
    CHECK(::GetCapture() != mw.hwnd());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, cy_t3));
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));

    // 3c. NoteMetadataChanged cancels active drag.
    start_drag_t1();
    REQUIRE(coord.rename_temporary_note(t2, "RenamedBeta.md"));
    CHECK(!mw.is_dragging_note());
    CHECK(::GetCapture() != mw.hwnd());

    // 3d. NoteClosed cancels active drag.
    start_drag_t1();
    REQUIRE(coord.close_opened_note(o2));
    CHECK(!mw.is_dragging_note());
    CHECK(::GetCapture() != mw.hwnd());

    // 3e. WM_DPICHANGED cancels active drag cleanly.
    start_drag_t1();
    RECT suggested{100, 100, 960, 640};
    ::SendMessageW(mw.hwnd(), WM_DPICHANGED, MAKEWPARAM(96, 96),
                   reinterpret_cast<LPARAM>(&suggested));
    CHECK(!mw.is_dragging_note());
    CHECK(::GetCapture() != mw.hwnd());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, cy_t3));
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));

    mw.destroy();
}
