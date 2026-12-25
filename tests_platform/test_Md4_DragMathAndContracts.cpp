#include "TestFramework.hpp"
#include "Md4DragTestHelpers.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/NoteListDrag.hpp"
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
#include <richedit.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using pin_notes::core::NoteEvent;
using pin_notes::core::NoteEventKind;
using pin_notes::core::NoteId;
using pin_notes::core::NoteKind;
using pin_notes::core::NoteRecord;
using pin_notes::core::NoteStore;
using pin_notes::core::SessionIO;
using pin_notes::core::SubscriptionId;
using pin_notes::core::kInvalidNoteId;
using pin_notes::core::kInvalidSubscriptionId;
using pin_notes::core::kSessionManifestRelPath;
using pin_notes::platform::make_session_io;
using pin_notes::test_platform::OffscreenDib;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::pack_client_lparam;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::MainWindow;
using pin_notes::ui::NotePaneCallbacks;
using pin_notes::ui::NotePaneView;
using pin_notes::ui::NoteReorderTarget;
using pin_notes::ui::PopOutWindow;
using pin_notes::test_platform::compute_note_reorder_target;
using pin_notes::ui::compute_uniform_note_reorder_target;
using pin_notes::ui::exceeds_drag_threshold;

constexpr std::uint32_t kSelectionBgRgb = 0x000A246Au;  // ThemePalette::selection_bg #0A246A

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

struct ScopedStoreUnsubscribe {
    NoteStore& store;
    SubscriptionId id = kInvalidSubscriptionId;

    ScopedStoreUnsubscribe(NoteStore& s, SubscriptionId sub_id) noexcept : store(s), id(sub_id) {}

    ~ScopedStoreUnsubscribe() noexcept {
        if (id != kInvalidSubscriptionId) {
            store.unsubscribe(id);
        }
    }

    ScopedStoreUnsubscribe(const ScopedStoreUnsubscribe&) = delete;
    ScopedStoreUnsubscribe& operator=(const ScopedStoreUnsubscribe&) = delete;
};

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

TEST(Md4_NoteDragReorder, DragMathMidpointsOddHeightsIntExtremesAnd1024RowSweep) {
    constexpr int kIntMin = (std::numeric_limits<int>::min)();
    constexpr int kIntMax = (std::numeric_limits<int>::max)();
    constexpr std::size_t kSizeMax = (std::numeric_limits<std::size_t>::max)();

    // 1. Table-driven exceeds_drag_threshold boundaries.
    struct ThresholdCase {
        int start_x;
        int start_y;
        int cur_x;
        int cur_y;
        int cx_drag;
        int cy_drag;
        bool expected;
    };
    const std::vector<ThresholdCase> threshold_cases = {
        // Negative / zero / small metrics still enforce >= 4px.
        {0, 0, 3, 3, kIntMin, -100, false},
        {10, 10, 6, 10, -5, -5, true},
        {10, 10, 7, 7, 0, 0, false},
        {0, 0, 3, 0, 3, 3, false},
        {0, 0, 4, 0, 3, 3, true},
        // Asymmetric thresholds.
        {0, 0, 9, 3, 10, 2, false},
        {0, 0, 9, 4, 10, 2, true},
        {0, 0, 10, 0, 10, 2, true},
        // 32-bit signed difference overflow guards.
        {kIntMin, 0, kIntMax, 0, kIntMax, kIntMax, true},
        {1, 0, kIntMax, 0, kIntMax, kIntMax, false},
        {kIntMax, kIntMin, kIntMax, kIntMin, 0, 0, false},
    };
    for (const ThresholdCase& tc : threshold_cases) {
        const bool actual = exceeds_drag_threshold(tc.start_x, tc.start_y, tc.cur_x, tc.cur_y,
                                                   tc.cx_drag, tc.cy_drag);
        CHECK_EQ(actual, tc.expected);
    }

    // 2. Table-driven production compute_uniform_note_reorder_target midpoints, odd heights,
    //    extremes & guards.
    struct UniformTargetCase {
        int pointer_y;
        int start_y;
        std::size_t row_count;
        int row_h;
        std::size_t src;
        std::size_t expected_target;
        int expected_indicator;
        bool expected_no_op;
    };
    const std::vector<UniformTargetCase> target_cases = {
        // Middle row src = 1 on tops = {100, 122, 144}, row_h = 22 (midpoints 111, 133, 155).
        {110, 100, 3u, 22, 1u, 0u, 100, false},
        {111, 100, 3u, 22, 1u, 1u, 122, true},
        {132, 100, 3u, 22, 1u, 1u, 122, true},
        {133, 100, 3u, 22, 1u, 1u, 144, true},
        {154, 100, 3u, 22, 1u, 1u, 144, true},
        {155, 100, 3u, 22, 1u, 2u, 166, false},
        // Minimum positive height row_h = 1 (half_h = 0), tops = {10, 11}, src = 0.
        {9, 10, 2u, 1, 0u, 0u, 10, true},
        {10, 10, 2u, 1, 0u, 0u, 11, true},
        {11, 10, 2u, 1, 0u, 1u, 12, false},
        // Odd height row_h = 23 (half_h = 11), tops = {100, 123}, src = 0.
        {133, 100, 2u, 23, 0u, 0u, 123, true},
        {134, 100, 2u, 23, 0u, 1u, 146, false},
        // Negative scrolled tops & INT_MIN / INT_MAX saturation.
        {-34, -44, 3u, 22, 2u, 0u, -44, false},
        {kIntMax, kIntMax - 33, 2u, 22, 0u, 1u, kIntMax, false},
        {kIntMax, kIntMax, 3u, kIntMax, 0u, 0u, kIntMax, true},
        {kIntMin, kIntMin, 2u, 22, 1u, 0u, kIntMin, false},
        // Invalid guards.
        {0, 100, 2u, 22, kSizeMax, 0u, 0, true},
        {0, 100, 2u, kIntMin, 1u, 1u, 0, true},
    };
    for (const UniformTargetCase& tc : target_cases) {
        const NoteReorderTarget actual = compute_uniform_note_reorder_target(
            tc.pointer_y, tc.start_y, tc.row_count, tc.row_h, tc.src);
        const std::size_t actual_target = actual.target_index_within_kind;
        const int actual_indicator = actual.indicator_y_px;
        const bool actual_no_op = actual.is_no_op;
        CHECK_EQ(actual_target, tc.expected_target);
        CHECK_EQ(actual_indicator, tc.expected_indicator);
        CHECK_EQ(actual_no_op, tc.expected_no_op);
    }

    // Non-uniform oracle boundary check.
    {
        const NoteReorderTarget non_uniform =
            compute_note_reorder_target(kIntMax, {kIntMax - 5, kIntMax - 2}, 22, 0u);
        CHECK_EQ(non_uniform.target_index_within_kind, std::size_t{0});
        CHECK_EQ(non_uniform.indicator_y_px, kIntMax - 5);
        CHECK(non_uniform.is_no_op);
    }

    // 3. 1,024-row scrolled sweep across every midpoint transition plus far clamps on production helper.
    constexpr std::size_t kRowCount = 1024u;
    constexpr int kStartY = -10000;
    constexpr int kRowHeight = 22;
    constexpr int kHalfHeight = kRowHeight / 2;
    const int last_bottom = kStartY + static_cast<int>(kRowCount) * kRowHeight;
    const std::array<std::size_t, 8> sources = {0u, 1u, 63u, 64u, 65u, 511u, 1022u, 1023u};

    auto verify_slot = [&](std::size_t src, int pointer_y, std::size_t expected_slot) {
        const NoteReorderTarget got =
            compute_uniform_note_reorder_target(pointer_y, kStartY, kRowCount, kRowHeight, src);
        const bool exp_no_op = (expected_slot == src || expected_slot == src + 1u);
        const std::size_t exp_target =
            exp_no_op ? src : ((expected_slot > src) ? (expected_slot - 1u) : expected_slot);
        const int exp_indicator =
            (expected_slot < kRowCount)
                ? (kStartY + static_cast<int>(expected_slot) * kRowHeight)
                : last_bottom;
        const bool got_no_op = got.is_no_op;
        const std::size_t got_target = got.target_index_within_kind;
        const int got_indicator = got.indicator_y_px;
        CHECK_EQ(got_no_op, exp_no_op);
        CHECK_EQ(got_target, exp_target);
        CHECK_EQ(got_indicator, exp_indicator);
    };

    for (const std::size_t src : sources) {
        verify_slot(src, -15000, 0u);
        for (std::size_t i = 0; i < kRowCount; ++i) {
            const int mid = kStartY + static_cast<int>(i) * kRowHeight + kHalfHeight;
            verify_slot(src, mid - 1, i);
            verify_slot(src, mid, i + 1u);
        }
        verify_slot(src, last_bottom + 5000, kRowCount);
    }
}

TEST(Md4_NoteDragReorder, NoOpDropSkipsSaveAndDropIndicatorPixelsRenderOnlyWhenMoved) {
    ScopedTempDir tmp(L"Md4DragMathNoOp");
    REQUIRE(tmp.valid());

    // Arrange: counting SessionIO wrapper around real sandboxed temp-dir IO.
    std::size_t manifest_writes = 0;
    std::size_t reorder_events = 0;
    const SessionIO raw_io = make_session_io(tmp.path());
    CoordinatorServices svc = make_headless_services(tmp.path());
    svc.session_io.read_bytes = raw_io.read_bytes;
    svc.session_io.remove = raw_io.remove;
    svc.session_io.write_atomic = [&](std::string_view rel_path, std::string_view bytes) -> bool {
        if (rel_path == kSessionManifestRelPath) {
            ++manifest_writes;
        }
        return raw_io.write_atomic(rel_path, bytes);
    };

    AppCoordinator coord(std::move(svc));
    REQUIRE(coord.init_graphics());
    ScopedStoreUnsubscribe sub_guard{
        coord.store(), coord.store().subscribe([&](const NoteEvent& ev) {
            if (ev.kind == NoteEventKind::NoteListReordered) {
                ++reorder_events;
            }
        })};

    const NoteId t1 = coord.create_temporary_note();
    const NoteId t2 = coord.create_temporary_note();
    const NoteId t3 = coord.create_temporary_note();
    REQUIRE(t1 != kInvalidNoteId && t2 != kInvalidNoteId && t3 != kInvalidNoteId);

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));

    reorder_events = 0;
    manifest_writes = 0;

    const auto r_t1 = mw.note_row_rect_px(t1);
    const auto r_t2 = mw.note_row_rect_px(t2);
    const auto r_t3 = mw.note_row_rect_px(t3);
    REQUIRE(r_t1.has_value() && r_t2.has_value() && r_t3.has_value());

    RECT cr{};
    REQUIRE(::GetClientRect(mw.hwnd(), &cr) != FALSE);
    const int client_w = static_cast<int>(cr.right - cr.left);
    const int client_h = static_cast<int>(cr.bottom - cr.top);
    const RECT list_rc = mw.left_list_rect_px();
    const int x0 = static_cast<int>(list_rc.left) + 2;
    const int x1 = static_cast<int>(list_rc.right) - 2;
    REQUIRE(x1 - x0 >= 4);

    const int cx = static_cast<int>((r_t1->left + r_t1->right) / 2);
    const int cy_t1 = static_cast<int>((r_t1->top + r_t1->bottom) / 2);
    const int y_noop = static_cast<int>(r_t2->top) + 2;
    const int y_move = static_cast<int>(r_t3->top);

    // Act 1: drag t1 past threshold into no-op slot 1 (unselected t2 top boundary).
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx, cy_t1));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx, y_noop));
    CHECK(mw.is_dragging_note());
    CHECK(mw.is_drag_target_no_op());

    {
        OffscreenDib dib(client_w, client_h);
        REQUIRE(dib.valid());
        mw.paint_to_dc(dib.dc.get());

        const int t2_top = static_cast<int>(r_t2->top);
        REQUIRE(t2_top >= 0 && t2_top + 1 < dib.h && x0 >= 0 && x1 <= dib.w);
        std::size_t noop_blue_pixels = 0;
        for (int y = t2_top; y <= t2_top + 1; ++y) {
            for (int x = x0; x < x1; ++x) {
                if (dib.rgb_at(x, y) == kSelectionBgRgb) {
                    ++noop_blue_pixels;
                }
            }
        }
        CHECK_EQ(noop_blue_pixels, std::size_t{0});
    }

    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, y_noop));
    CHECK(!mw.is_dragging_note());
    CHECK(::GetCapture() == nullptr);
    const std::size_t reorders_after_noop = reorder_events;
    const std::size_t writes_after_noop = manifest_writes;
    CHECK_EQ(reorders_after_noop, std::size_t{0});
    CHECK_EQ(writes_after_noop, std::size_t{0});
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));

    // Act 2: drag t1 to non-no-op slot 2 (between unselected white rows t2 and t3).
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx, cy_t1));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx, y_move));
    CHECK(mw.is_dragging_note());
    CHECK(!mw.is_drag_target_no_op());
    const int cy = mw.drag_indicator_y_px();
    CHECK_EQ(cy, y_move);

    {
        OffscreenDib dib(client_w, client_h);
        REQUIRE(dib.valid());
        mw.paint_to_dc(dib.dc.get());

        REQUIRE(cy - 2 >= 0 && cy + 2 <= dib.h && x0 >= 0 && x1 <= dib.w);
        REQUIRE(cy >= static_cast<int>(list_rc.top) + 2 &&
                cy <= static_cast<int>(list_rc.bottom) - 2);

        // 2px horizontal bar: y in {cy - 1, cy}, x in [x0, x1).
        std::size_t bar_mismatches = 0;
        for (int y = cy - 1; y <= cy; ++y) {
            for (int x = x0; x < x1; ++x) {
                if (dib.rgb_at(x, y) != kSelectionBgRgb) {
                    ++bar_mismatches;
                }
            }
        }
        CHECK_EQ(bar_mismatches, std::size_t{0});

        // 4px end ticks: y in [cy - 2, cy + 2), x in {x0, x0 + 1, x1 - 2, x1 - 1}.
        const std::array<int, 4> tick_xs = {x0, x0 + 1, x1 - 2, x1 - 1};
        std::size_t tick_mismatches = 0;
        for (int y = cy - 2; y < cy + 2; ++y) {
            for (const int x : tick_xs) {
                if (dib.rgb_at(x, y) != kSelectionBgRgb) {
                    ++tick_mismatches;
                }
            }
        }
        CHECK_EQ(tick_mismatches, std::size_t{0});
    }

    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, y_move));
    CHECK(!mw.is_dragging_note());
    CHECK(::GetCapture() == nullptr);
    const std::size_t reorders_after_move = reorder_events;
    const std::size_t writes_after_move = manifest_writes;
    CHECK_EQ(reorders_after_move, std::size_t{1});
    CHECK_EQ(writes_after_move, std::size_t{1});
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t2, t1, t3}));

    mw.destroy();
}

TEST(Md4_NoteDragReorder, BoundNoteReorderShortCircuitsNotePaneAndPopOutZeroChurn) {
    ScopedTempDir tmp(L"Md4DragPopOutChurn");
    REQUIRE(tmp.valid());

    AppCoordinator coord(make_headless_services(tmp.path()));
    REQUIRE(coord.init_graphics());

    const NoteId t1 = coord.create_temporary_note();
    const NoteId t2 = coord.create_temporary_note();
    REQUIRE(t1 != kInvalidNoteId && t2 != kInvalidNoteId);

    std::string long_md;
    for (int i = 1; i <= 35; ++i) {
        long_md += "## Section " + std::to_string(i) + "\r\n\r\n";
        long_md += "Paragraph content for section " + std::to_string(i) +
                   " providing enough vertical height to overflow View Mode cleanly.\r\n\r\n";
    }
    REQUIRE(coord.edit_note_body(t2, std::move(long_md)) > 0u);

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));

    PopOutWindow* pop = coord.open_or_focus_popout(t2, nullptr, /*show_window=*/false);
    REQUIRE(pop != nullptr);

    // Paint PopOutWindow once so ViewLayout and Chapters layouts are built.
    {
        RECT pop_cr{};
        REQUIRE(::GetClientRect(pop->hwnd(), &pop_cr) != FALSE);
        OffscreenDib pop_dib(static_cast<int>(pop_cr.right - pop_cr.left),
                             static_cast<int>(pop_cr.bottom - pop_cr.top));
        REQUIRE(pop_dib.valid());
        pop->paint_to_dc(pop_dib.dc.get());
    }

    pop->note_pane().scroll_view_by(40.0f);
    pop->note_pane().scroll_chapters_by(20.0f);
    const float view_before = pop->note_pane().view_scroll_y_dip();
    const float chap_before = pop->note_pane().chapters_scroll_y_dip();
    CHECK(view_before > 0.0f);
    CHECK(chap_before > 0.0f);

    pop->info_tip().show_now(pop->hwnd(), 1, RECT{10, 10, 30, 30}, L"Tip", 1.0f);
    REQUIRE(pop->info_tip().is_shown());

    // Act: reorder the bound note t2 itself (ev.note_id == pop->note_id()).
    REQUIRE(coord.store().reorder_note(t2, 0u));

    // Assert: PopOutWindow InfoTip, scroll offsets, and binding are completely untouched.
    CHECK(pop->info_tip().is_shown());
    const float view_after = pop->note_pane().view_scroll_y_dip();
    const float chap_after = pop->note_pane().chapters_scroll_y_dip();
    const NoteId pop_note_after = pop->note_pane().note_id();
    CHECK_EQ(view_after, view_before);
    CHECK_EQ(chap_after, chap_before);
    CHECK_EQ(pop_note_after, t2);

    // Standalone hidden host HWND + standalone NotePaneView (declared after host so C++
    // reverse destruction destroys pane before host on any early exit).
    ScopedHiddenWindow host(L"Md4StandalonePane");
    REQUIRE(host.valid());

    NotePaneView pane;
    REQUIRE(pane.create(host.hwnd(), coord.dwrite_factory(), &coord.font_loader(), &coord.theme(),
                        1.0f));

    std::size_t layout_changed_count = 0;
    NotePaneCallbacks cbs{};
    cbs.on_layout_changed = [&]() { ++layout_changed_count; };
    pane.set_callbacks(std::move(cbs));

    pane.bind_note(coord.store(), t2);
    pane.set_edit_mode(coord.store(), true);
    REQUIRE(pane.is_edit_mode());

    HWND ed = pane.editor_host().hwnd();
    REQUIRE(ed != nullptr);
    ::SendMessageW(ed, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L" typed"));
    REQUIRE(pane.editor_host().can_undo());

    CHARRANGE cr_set{4, 4};
    ::SendMessageW(ed, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&cr_set));
    const auto text_before = pane.editor_host().try_read_cr_text_utf8();
    REQUIRE(text_before.has_value());

    layout_changed_count = 0;

    // Mutate store body without forwarding NoteContentChanged to standalone pane, then send
    // NoteListReordered for t2 directly.
    REQUIRE(coord.store().update_body(t2, "externally changed\r\n"));
    pane.on_note_store_event(coord.store(), NoteEvent{NoteEventKind::NoteListReordered, t2});

    const std::size_t final_layout_changes = layout_changed_count;
    CHECK_EQ(final_layout_changes, std::size_t{0});
    CHECK(pane.editor_host().can_undo());

    CHARRANGE cr_after{};
    ::SendMessageW(ed, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&cr_after));
    const long sel_min = cr_after.cpMin;
    const long sel_max = cr_after.cpMax;
    CHECK_EQ(sel_min, 4L);
    CHECK_EQ(sel_max, 4L);

    const auto text_after = pane.editor_host().try_read_cr_text_utf8();
    CHECK(text_after == text_before);

    pane.destroy();
    coord.close_all_popouts();
    mw.destroy();
}

TEST(Md4_NoteDragReorder, ExternalReorderMidDragCancelsStaleSourceIndexAndBlocksMisDrop) {
    ScopedTempDir tmp(L"Md4DragExternalReorder");
    REQUIRE(tmp.valid());

    AppCoordinator coord(make_headless_services(tmp.path()));
    REQUIRE(coord.init_graphics());

    const NoteId t1 = coord.create_temporary_note();
    const NoteId t2 = coord.create_temporary_note();
    const NoteId t3 = coord.create_temporary_note();
    REQUIRE(t1 != kInvalidNoteId && t2 != kInvalidNoteId && t3 != kInvalidNoteId);

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
    REQUIRE(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));

    // Active sub-case: drag t1 (source_index = 0) past threshold onto t2 center.
    const auto r_t1 = mw.note_row_rect_px(t1);
    const auto r_t2 = mw.note_row_rect_px(t2);
    REQUIRE(r_t1.has_value() && r_t2.has_value());
    const int cx = static_cast<int>((r_t1->left + r_t1->right) / 2);
    const int cy_t1 = static_cast<int>((r_t1->top + r_t1->bottom) / 2);
    const int cy_t2 = static_cast<int>((r_t2->top + r_t2->bottom) / 2);

    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx, cy_t1));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx, cy_t2));
    CHECK(mw.is_dragging_note());
    const NoteId dragged_id = mw.dragged_note_id();
    CHECK_EQ(dragged_id, t1);

    // External reorder moves t1 to index 2: order becomes [t2, t3, t1].
    REQUIRE(coord.store().reorder_note(t1, 2u));
    CHECK(!mw.is_dragging_note());
    CHECK(!mw.is_note_drag_pending());
    CHECK(::GetCapture() != mw.hwnd());

    // Subsequent move + drop on t1's new row top half must NOT mis-drop into [t2, t1, t3].
    const auto r_t1_now = mw.note_row_rect_px(t1);
    REQUIRE(r_t1_now.has_value());
    const int y_t1_now_top_half = static_cast<int>(r_t1_now->top) + 2;
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx, y_t1_now_top_half));
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, y_t1_now_top_half));
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t2, t3, t1}));

    // Pending sub-case: press on t2 (now index 0), reorder externally to [t1, t2, t3].
    const auto r_t2_now = mw.note_row_rect_px(t2);
    REQUIRE(r_t2_now.has_value());
    const int cy_t2_now = static_cast<int>((r_t2_now->top + r_t2_now->bottom) / 2);
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx, cy_t2_now));
    CHECK(mw.is_note_drag_pending());

    REQUIRE(coord.store().reorder_note(t1, 0u));
    CHECK(!mw.is_note_drag_pending());
    CHECK(!mw.is_dragging_note());

    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx, cy_t2_now + 20));
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, cy_t2_now + 20));
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));

    // Recovery check: fresh drag after cancellation moves t3 to index 0 -> [t3, t1, t2].
    const auto r_t3_now = mw.note_row_rect_px(t3);
    const auto r_t1_top = mw.note_row_rect_px(t1);
    REQUIRE(r_t3_now.has_value() && r_t1_top.has_value());
    const int cy_t3_now = static_cast<int>((r_t3_now->top + r_t3_now->bottom) / 2);
    const int y_t1_top = static_cast<int>(r_t1_top->top);
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_client_lparam(cx, cy_t3_now));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_client_lparam(cx, y_t1_top));
    CHECK(mw.is_dragging_note());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_client_lparam(cx, y_t1_top));
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t3, t1, t2}));

    mw.destroy();
}
