#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/NotePaneView.hpp"
#include "ui/PopOutWindow.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <random>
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
using pin_notes::core::SessionLoadResult;
using pin_notes::core::SessionLoadStatus;
using pin_notes::core::SubscriptionId;
using pin_notes::core::kInvalidNoteId;
using pin_notes::core::kInvalidSubscriptionId;
using pin_notes::core::load_session;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::platform::make_session_io;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::MainWindow;
using pin_notes::ui::NotePaneCallbacks;
using pin_notes::ui::NotePaneView;
using pin_notes::ui::PopOutWindow;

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

LPARAM pack_point_lparam(int x, int y) noexcept {
    return MAKELPARAM(static_cast<WORD>(static_cast<short>(x)),
                      static_cast<WORD>(static_cast<short>(y)));
}

WPARAM pack_wheel_wparam(WORD keys, int delta) noexcept {
    return MAKEWPARAM(keys, static_cast<WORD>(static_cast<short>(delta)));
}

std::string two_digit(std::size_t n) {
    return (n < 10u) ? ("0" + std::to_string(n)) : std::to_string(n);
}

struct OffscreenDib {
    int w = 0;
    int h = 0;
    UniqueMemoryDc dc{};
    UniqueGdiObject<HBITMAP> bmp{};
    HGDIOBJ old_bmp = nullptr;
    std::uint32_t* pixels = nullptr;

    OffscreenDib(int width, int height) noexcept : w(width), h(height) {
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

    ~OffscreenDib() noexcept {
        if (dc && old_bmp != nullptr) {
            ::SelectObject(dc.get(), old_bmp);
        }
    }

    OffscreenDib(const OffscreenDib&) = delete;
    OffscreenDib& operator=(const OffscreenDib&) = delete;

    bool valid() const noexcept { return dc && bmp && pixels != nullptr && old_bmp != nullptr; }
};

class ScopedSubscription {
public:
    ScopedSubscription(NoteStore& store, SubscriptionId id) noexcept : store_(store), id_(id) {}
    ~ScopedSubscription() noexcept { reset(); }

    ScopedSubscription(const ScopedSubscription&) = delete;
    ScopedSubscription& operator=(const ScopedSubscription&) = delete;

    void reset() noexcept {
        if (id_ != kInvalidSubscriptionId) {
            store_.unsubscribe(id_);
            id_ = kInvalidSubscriptionId;
        }
    }

private:
    NoteStore& store_;
    SubscriptionId id_ = kInvalidSubscriptionId;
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

bool click_code_copy_button(MainWindow& mw, AppCoordinator& coord, const bool& copy_called) {
    if (mw.note_pane().view_layout().code_copy_targets.empty()) {
        return false;
    }
    RECT cr{};
    if (::GetClientRect(mw.hwnd(), &cr) == FALSE) {
        return false;
    }
    const int x_start = static_cast<int>(mw.left_list_rect_px().right);
    const RECT chap_split = mw.chapters_splitter_hit_rect_px();
    const int x_end = (chap_split.left > x_start) ? static_cast<int>(chap_split.left)
                                                  : static_cast<int>(cr.right);
    const int y_end = static_cast<int>(cr.bottom);
    for (int y = 20; y < y_end; y += 4) {
        for (int x = x_start; x < x_end; x += 6) {
            if (mw.note_pane().wants_hand_cursor(coord.store(), x, y)) {
                if (mw.note_pane().handle_lbutton_down(coord.store(), x, y)) {
                    (void)mw.note_pane().handle_lbutton_up(coord.store(), x, y);
                    if (copy_called) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

}  // namespace

TEST(Md4_NoteDragReorder, AdversarialSearchPayloadsSingleRowGuardAndLostLButtonCancel) {
    ScopedTempDir tmp(L"Md4DragAdversarial");
    REQUIRE(tmp.valid());

    const std::wstring f1 = tmp.path() + L"\\single_open.md";
    REQUIRE(write_file_bytes(f1, "# Single Opened\r\n"));

    AppCoordinator coord(make_headless_services(tmp.path()));
    REQUIRE(coord.init_graphics());

    const NoteId t1 = coord.create_temporary_note();
    const NoteId t2 = coord.create_temporary_note();
    const NoteId t3 = coord.create_temporary_note();
    const NoteId o1 = coord.open_file_from_wide_path(f1).note_id;
    REQUIRE(t1 != kInvalidNoteId && t2 != kInvalidNoteId && t3 != kInvalidNoteId);
    REQUIRE(o1 != kInvalidNoteId);

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
    const std::vector<NoteId> expected_temp_order = {t1, t2, t3};

    // 1. Adversarial search bar payloads never crash or allow dragging while query is non-empty.
    const std::vector<std::wstring> payloads = {
        L"   ",
        std::wstring(1u, static_cast<wchar_t>(0xD800)),
        L"%s%n<script>",
    };
    for (const std::wstring& q : payloads) {
        ::SetWindowTextW(mw.search_edit_hwnd(), q.c_str());
        if (const auto r = mw.note_row_rect_px(t1); r.has_value()) {
            const int row_cx = static_cast<int>((r->left + r->right) / 2);
            const int row_cy = static_cast<int>((r->top + r->bottom) / 2);
            ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON,
                           pack_point_lparam(row_cx, row_cy));
            CHECK(!mw.is_note_drag_pending());
            ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON,
                           pack_point_lparam(row_cx, row_cy + 30));
            CHECK(!mw.is_note_drag_pending());
            CHECK(!mw.is_dragging_note());
            ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_point_lparam(row_cx, row_cy + 30));
            CHECK(!mw.is_note_drag_pending());
            CHECK(!mw.is_dragging_note());
        }
        CHECK(ids_of_kind(coord, NoteKind::Temporary) == expected_temp_order);
    }

    // 2. Typing whitespace mid-drag immediately cancels drag, releases capture, and prevents
    //    any ghost commit after clearing Search Bar.
    ::SetWindowTextW(mw.search_edit_hwnd(), L"");
    const auto r_t1 = mw.note_row_rect_px(t1);
    const auto r_t3 = mw.note_row_rect_px(t3);
    REQUIRE(r_t1.has_value() && r_t3.has_value());
    const int cx = static_cast<int>((r_t1->left + r_t1->right) / 2);
    const int cy_t1 = static_cast<int>((r_t1->top + r_t1->bottom) / 2);
    const int cy_t3 = static_cast<int>((r_t3->top + r_t3->bottom) / 2);

    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_point_lparam(cx, cy_t1));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_point_lparam(cx, cy_t3 + 6));
    CHECK(mw.is_dragging_note());

    ::SetWindowTextW(mw.search_edit_hwnd(), L"   ");
    CHECK(!mw.is_dragging_note());
    CHECK(!mw.is_note_drag_pending());
    CHECK(::GetCapture() != mw.hwnd());

    ::SetWindowTextW(mw.search_edit_hwnd(), L"");
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_point_lparam(cx, cy_t3));
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_point_lparam(cx, cy_t3));
    CHECK(!mw.is_dragging_note());
    CHECK(!mw.is_note_drag_pending());
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == expected_temp_order);

    // 3. Single-row section guard: lone Opened note cannot arm or start a drag.
    const auto r_o1 = mw.note_row_rect_px(o1);
    REQUIRE(r_o1.has_value());
    const int o1_cx = static_cast<int>((r_o1->left + r_o1->right) / 2);
    const int o1_cy = static_cast<int>((r_o1->top + r_o1->bottom) / 2);
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_point_lparam(o1_cx, o1_cy));
    CHECK(!mw.is_note_drag_pending());
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_point_lparam(o1_cx, o1_cy + 40));
    CHECK(!mw.is_note_drag_pending());
    CHECK(!mw.is_dragging_note());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_point_lparam(o1_cx, o1_cy + 40));
    CHECK(ids_of_kind(coord, NoteKind::Opened) == (std::vector<NoteId>{o1}));

    // 4. Clearing MK_LBUTTON mid-drag cancels cleanly without committing.
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_point_lparam(cx, cy_t1));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_point_lparam(cx, cy_t3 + 6));
    CHECK(mw.is_dragging_note());
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, 0, pack_point_lparam(cx, cy_t3 + 12));
    CHECK(!mw.is_dragging_note());
    CHECK(!mw.is_note_drag_pending());
    CHECK(::GetCapture() != mw.hwnd());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_point_lparam(cx, cy_t3 + 12));
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == expected_temp_order);

    mw.destroy();
}

TEST(Md4_NoteDragReorder, RenameDismissGuardAndPostReorderSearchNavigation) {
    ScopedTempDir tmp(L"Md4RenameNav");
    REQUIRE(tmp.valid());

    AppCoordinator coord(make_headless_services(tmp.path()));
    REQUIRE(coord.init_graphics());

    const NoteId t1 = coord.create_temporary_note();
    const NoteId t2 = coord.create_temporary_note();
    const NoteId t3 = coord.create_temporary_note();
    REQUIRE(coord.rename_temporary_note(t1, "Plan A.md"));
    REQUIRE(coord.rename_temporary_note(t2, "Plan B.md"));
    REQUIRE(coord.rename_temporary_note(t3, "Plan C.md"));

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));

    // 1. Clicking another row to commit an active inline rename must NOT arm a drag.
    mw.begin_inline_rename(t1);
    REQUIRE(mw.rename_edit_hwnd() != nullptr);
    ::SetWindowTextW(mw.rename_edit_hwnd(), L"Plan A2.md");

    const auto r_t2 = mw.note_row_rect_px(t2);
    const auto r_t3 = mw.note_row_rect_px(t3);
    REQUIRE(r_t2.has_value() && r_t3.has_value());
    const int cx = static_cast<int>((r_t2->left + r_t2->right) / 2);
    const int cy_t2 = static_cast<int>((r_t2->top + r_t2->bottom) / 2);
    const int cy_t3 = static_cast<int>((r_t3->top + r_t3->bottom) / 2);

    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_point_lparam(cx, cy_t2));
    CHECK(!mw.is_note_drag_pending());
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_point_lparam(cx, cy_t3 + 6));
    CHECK(!mw.is_note_drag_pending());
    CHECK(!mw.is_dragging_note());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_point_lparam(cx, cy_t3 + 6));

    const NoteRecord* t1_rec = coord.store().find(t1);
    REQUIRE(t1_rec != nullptr);
    const std::string t1_title_after = t1_rec->title;
    const std::string expected_t1_title = "Plan A2.md";
    CHECK_EQ(t1_title_after, expected_t1_title);
    CHECK(mw.rename_edit_hwnd() == nullptr);
    CHECK(!mw.is_note_drag_pending());
    CHECK(!mw.is_dragging_note());
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == (std::vector<NoteId>{t1, t2, t3}));

    // 2. Now drag t3 to index 0 -> {t3, t1, t2}.
    const auto r_t1 = mw.note_row_rect_px(t1);
    const auto r_t3_now = mw.note_row_rect_px(t3);
    REQUIRE(r_t1.has_value() && r_t3_now.has_value());
    const int cy_t3_now = static_cast<int>((r_t3_now->top + r_t3_now->bottom) / 2);
    const int drop_top_y = static_cast<int>(r_t1->top) + 1;
    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_point_lparam(cx, cy_t3_now));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_point_lparam(cx, drop_top_y));
    CHECK(mw.is_dragging_note());
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_point_lparam(cx, drop_top_y));

    const std::vector<NoteId> reordered = {t3, t1, t2};
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == reordered);

    // 3. Post-reorder keyboard navigation in Search Bar follows new visual order t3 -> t1 -> t2.
    mw.select_note(t3);
    ::SendMessageW(mw.search_edit_hwnd(), WM_KEYDOWN, VK_DOWN, 0);
    const NoteId active_after_down1 = coord.active_note_id();
    CHECK_EQ(active_after_down1, t1);
    ::SendMessageW(mw.search_edit_hwnd(), WM_KEYDOWN, VK_DOWN, 0);
    const NoteId active_after_down2 = coord.active_note_id();
    CHECK_EQ(active_after_down2, t2);

    // 4. Filtered Search Bar preserves reordered order and steps t3 -> t1.
    ::SetWindowTextW(mw.search_edit_hwnd(), L"Plan");
    CHECK(mw.filtered_temp_ids() == reordered);
    mw.select_note(t3);
    ::SendMessageW(mw.search_edit_hwnd(), WM_KEYDOWN, VK_DOWN, 0);
    const NoteId active_after_filtered_down = coord.active_note_id();
    CHECK_EQ(active_after_filtered_down, t1);

    ::SetWindowTextW(mw.search_edit_hwnd(), L"");
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == reordered);
    CHECK(mw.filtered_temp_ids() == reordered);

    mw.destroy();
}

TEST(Md4_NoteDragReorder, Scrolled72x72DragWithMidDragWheelClampsAndPersists) {
    ScopedTempDir tmp(L"Md4Scroll72x72");
    REQUIRE(tmp.valid());

    AppCoordinator coord(make_headless_services(tmp.path()));
    REQUIRE(coord.init_graphics());

    constexpr std::size_t kTempCount = 72u;
    constexpr std::size_t kOpenedCount = 72u;
    std::vector<NoteRecord> records;
    records.reserve(kTempCount + kOpenedCount);
    std::vector<NoteId> expected_opened_order;
    expected_opened_order.reserve(kOpenedCount);

    for (std::size_t i = 1u; i <= kTempCount; ++i) {
        NoteRecord rec{};
        rec.id = static_cast<NoteId>(i);
        rec.kind = NoteKind::Temporary;
        rec.title = "Temp " + two_digit(i) + ".md";
        rec.body = (i == 1u)
                       ? std::string("# Code\r\n\r\n```cpp\r\nint v = 42;\r\n```\r\n")
                       : ("# Temp " + std::to_string(i) + "\r\nbody " + std::to_string(i) + "\r\n");
        records.push_back(std::move(rec));
    }
    for (std::size_t i = 1u; i <= kOpenedCount; ++i) {
        NoteRecord rec{};
        const NoteId id = static_cast<NoteId>(kTempCount + i);
        const std::string fname = "open_" + two_digit(i) + ".md";
        rec.id = id;
        rec.kind = NoteKind::Opened;
        rec.title = fname;
        rec.display_path = "C:\\Docs\\" + fname;
        rec.body = "# Open " + std::to_string(i) + "\r\n";
        expected_opened_order.push_back(id);
        records.push_back(std::move(rec));
    }

    coord.store().restore_session(145u, std::move(records));
    coord.set_active_note_id(NoteId{1u});

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));
    const NoteId initial_pane_note = mw.note_pane().note_id();
    const NoteId t1_id = 1u;
    REQUIRE(initial_pane_note == t1_id);

    bool copy_called = false;
    NotePaneCallbacks cbs{};
    cbs.on_copy_code = [&](std::string_view text) -> bool {
        copy_called = (text.find("int v = 42;") != std::string_view::npos);
        return true;
    };
    cbs.on_edit_body = [&](NoteId id, std::string body) {
        return coord.edit_note_body(id, std::move(body));
    };
    mw.note_pane().set_callbacks(std::move(cbs));

    RECT cr{};
    REQUIRE(::GetClientRect(mw.hwnd(), &cr) != FALSE);
    OffscreenDib dib(static_cast<int>(cr.right - cr.left),
                     static_cast<int>(cr.bottom - cr.top));
    REQUIRE(dib.valid());
    mw.paint_to_dc(dib.dc.get());

    REQUIRE(click_code_copy_button(mw, coord, copy_called));
    const auto copied_opt_before = mw.note_pane().copied_code_block_index();
    REQUIRE(copied_opt_before.has_value());
    const std::size_t copied_idx_before = *copied_opt_before;

    REQUIRE(coord.edit_note_body(NoteId{3u}, "edited temp 3\r\n") > 0u);
    CHECK(mw.is_temp_auto_save_timer_armed());

    // Phase A: Temporary drag + 20 downward wheel notches + mid-drag paint + drop.
    const auto r_t1 = mw.note_row_rect_px(NoteId{1u});
    REQUIRE(r_t1.has_value());
    const RECT list_rc = mw.left_list_rect_px();
    const int cx = static_cast<int>((r_t1->left + r_t1->right) / 2);
    const int cy_t1 = static_cast<int>((r_t1->top + r_t1->bottom) / 2);
    const int drag_start_y =
        std::min<int>(cy_t1 + 30, static_cast<int>(list_rc.bottom) - 10);

    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_point_lparam(cx, cy_t1));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_point_lparam(cx, drag_start_y));
    REQUIRE(mw.is_dragging_note());

    const POINT pt_client{cx, static_cast<int>(list_rc.top) + 60};
    POINT pt_screen = pt_client;
    REQUIRE(::ClientToScreen(mw.hwnd(), &pt_screen) != FALSE);
    const LPARAM wheel_lparam =
        pack_point_lparam(static_cast<int>(pt_screen.x), static_cast<int>(pt_screen.y));
    const WPARAM wheel_down_wparam = pack_wheel_wparam(MK_LBUTTON, -WHEEL_DELTA);
    for (int i = 0; i < 20; ++i) {
        ::SendMessageW(mw.hwnd(), WM_MOUSEWHEEL, wheel_down_wparam, wheel_lparam);
    }

    CHECK(mw.is_dragging_note());
    CHECK(mw.drag_target_index() <= 71u);
    CHECK(!mw.is_drag_target_no_op());
    mw.paint_to_dc(dib.dc.get());

    const std::size_t expected_temp_idx = mw.drag_target_index();
    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0,
                   pack_point_lparam(static_cast<int>(pt_client.x),
                                     static_cast<int>(pt_client.y)));
    CHECK(!mw.is_dragging_note());

    const std::vector<NoteId> temp_ids_after_a = ids_of_kind(coord, NoteKind::Temporary);
    REQUIRE(temp_ids_after_a.size() == kTempCount);
    const NoteId moved_temp_id = temp_ids_after_a[expected_temp_idx];
    CHECK_EQ(moved_temp_id, t1_id);
    CHECK(ids_of_kind(coord, NoteKind::Opened) == expected_opened_order);

    const auto copied_opt_after_a = mw.note_pane().copied_code_block_index();
    REQUIRE(copied_opt_after_a.has_value());
    const std::size_t copied_idx_after_a = *copied_opt_after_a;
    CHECK_EQ(copied_idx_after_a, copied_idx_before);
    CHECK(!mw.is_temp_auto_save_timer_armed());

    ::SendMessageW(mw.hwnd(), WM_TIMER, NotePaneView::kCodeCopyFeedbackTimerId, 0);
    CHECK(!mw.note_pane().copied_code_block_index().has_value());

    // Phase B: Locate a visible Opened note with index_within_kind >= 5, scroll up mid-drag,
    // then drag to negative client Y (-120) and verify strict clamp to index 0.
    auto find_visible_opened = [&]() -> std::pair<NoteId, RECT> {
        for (std::size_t idx = 5u; idx < expected_opened_order.size(); ++idx) {
            const NoteId oid = expected_opened_order[idx];
            if (const auto r = mw.note_row_rect_px(oid);
                r.has_value() && (r->bottom - r->top) >= 10) {
                return {oid, *r};
            }
        }
        return {kInvalidNoteId, RECT{}};
    };

    auto [chosen_opened_id, chosen_opened_rect] = find_visible_opened();
    for (int step = 0; step < 48 && chosen_opened_id == kInvalidNoteId; ++step) {
        ::SendMessageW(mw.hwnd(), WM_MOUSEWHEEL, pack_wheel_wparam(0, -WHEEL_DELTA), wheel_lparam);
        auto found = find_visible_opened();
        chosen_opened_id = found.first;
        chosen_opened_rect = found.second;
    }
    REQUIRE(chosen_opened_id != kInvalidNoteId);

    const int cy_open =
        static_cast<int>((chosen_opened_rect.top + chosen_opened_rect.bottom) / 2);
    const int min_drag = std::max(16, ::GetSystemMetrics(SM_CYDRAG) + 8);
    const int drag_open_y =
        (cy_open - min_drag > static_cast<int>(list_rc.top) + 2)
            ? (cy_open - min_drag)
            : std::min<int>(cy_open + min_drag, static_cast<int>(list_rc.bottom) - 2);

    ::SendMessageW(mw.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, pack_point_lparam(cx, cy_open));
    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_point_lparam(cx, drag_open_y));
    REQUIRE(mw.is_dragging_note());

    const WPARAM wheel_up_wparam = pack_wheel_wparam(MK_LBUTTON, WHEEL_DELTA);
    for (int i = 0; i < 5; ++i) {
        ::SendMessageW(mw.hwnd(), WM_MOUSEWHEEL, wheel_up_wparam, wheel_lparam);
    }

    ::SendMessageW(mw.hwnd(), WM_MOUSEMOVE, MK_LBUTTON, pack_point_lparam(cx, -120));
    CHECK(mw.is_dragging_note());
    CHECK(!mw.is_drag_target_no_op());
    const std::size_t opened_target_idx = mw.drag_target_index();
    const std::size_t expected_zero = 0u;
    CHECK_EQ(opened_target_idx, expected_zero);

    ::SendMessageW(mw.hwnd(), WM_LBUTTONUP, 0, pack_point_lparam(cx, -120));
    CHECK(!mw.is_dragging_note());

    const std::vector<NoteId> opened_after_b = ids_of_kind(coord, NoteKind::Opened);
    REQUIRE(opened_after_b.size() == kOpenedCount);
    const NoteId opened_front = opened_after_b[0];
    CHECK_EQ(opened_front, chosen_opened_id);
    CHECK(ids_of_kind(coord, NoteKind::Temporary) == temp_ids_after_a);

    const SessionLoadResult reloaded = load_session(make_session_io(tmp.path()));
    REQUIRE(reloaded.status == SessionLoadStatus::Ok);
    REQUIRE(reloaded.snapshot.temp_notes.size() == kTempCount);
    REQUIRE(reloaded.snapshot.opened_notes.size() == kOpenedCount);

    bool found_edited_t3 = false;
    for (std::size_t i = 0u; i < kTempCount; ++i) {
        const NoteId saved_id = reloaded.snapshot.temp_notes[i].id;
        const NoteId live_id = temp_ids_after_a[i];
        CHECK_EQ(saved_id, live_id);
        if (saved_id == NoteId{3u}) {
            found_edited_t3 =
                (reloaded.snapshot.temp_notes[i].body.find("edited temp 3") != std::string::npos);
        }
    }
    CHECK(found_edited_t3);
    for (std::size_t i = 0u; i < kOpenedCount; ++i) {
        const NoteId saved_id = reloaded.snapshot.opened_notes[i].id;
        const NoteId live_id = opened_after_b[i];
        CHECK_EQ(saved_id, live_id);
    }

    mw.destroy();
}

TEST(Md4_NoteDragReorder, ZeroChurn500EventBurstPreservesScrollEditModeAndGuiHandles) {
    ScopedTempDir tmp(L"Md4Burst500");
    REQUIRE(tmp.valid());

    AppCoordinator coord(make_headless_services(tmp.path()));
    REQUIRE(coord.init_graphics());

    std::string long_body = "# Code Section\r\n\r\n```cpp\r\nint k = 7;\r\n```\r\n\r\n";
    for (int h = 1; h <= 30; ++h) {
        long_body += "## Heading " + std::to_string(h) +
                     "\r\n\r\nParagraph text for section " + std::to_string(h) +
                     " providing scrollable content for the view and chapters panes.\r\n\r\n";
    }

    std::vector<NoteRecord> records;
    std::vector<NoteId> all_ids;
    records.reserve(64u);
    all_ids.reserve(64u);

    std::size_t temp_idx = 0u;
    std::size_t open_idx = 0u;
    NoteId t1 = kInvalidNoteId;
    NoteId t2 = kInvalidNoteId;
    for (std::size_t i = 1u; i <= 64u; ++i) {
        NoteRecord rec{};
        rec.id = static_cast<NoteId>(i);
        all_ids.push_back(rec.id);
        if ((i % 2u) == 1u) {
            ++temp_idx;
            rec.kind = NoteKind::Temporary;
            rec.title = "Temp " + two_digit(temp_idx) + ".md";
            if (temp_idx == 1u) {
                t1 = rec.id;
                rec.body = long_body;
            } else if (temp_idx == 2u) {
                t2 = rec.id;
                rec.body = "# Pop\r\nhello\r\n";
            } else {
                rec.body = "# Temp " + std::to_string(temp_idx) + "\r\nbody\r\n";
            }
        } else {
            ++open_idx;
            const std::string fname = "inter_" + two_digit(open_idx) + ".md";
            rec.kind = NoteKind::Opened;
            rec.title = fname;
            rec.display_path = "C:\\Docs\\" + fname;
            rec.body = "# Inter " + std::to_string(open_idx) + "\r\n";
        }
        records.push_back(std::move(rec));
    }
    REQUIRE(t1 != kInvalidNoteId && t2 != kInvalidNoteId);
    REQUIRE(temp_idx == 32u && open_idx == 32u);

    coord.store().restore_session(65u, std::move(records));
    coord.set_active_note_id(t1);

    MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, /*show_window=*/false));

    PopOutWindow* pop = coord.open_or_focus_popout(t2, nullptr, /*show_window=*/false);
    REQUIRE(pop != nullptr);
    pop->note_pane().set_edit_mode(coord.store(), true);
    REQUIRE(pop->note_pane().is_edit_mode());
    REQUIRE(pop->note_pane().editor_host().is_visible());

    bool copy_called = false;
    NotePaneCallbacks cbs{};
    cbs.on_copy_code = [&](std::string_view text) -> bool {
        copy_called = (text.find("int k = 7;") != std::string_view::npos);
        return true;
    };
    cbs.on_edit_body = [&](NoteId id, std::string body) {
        return coord.edit_note_body(id, std::move(body));
    };
    mw.note_pane().set_callbacks(std::move(cbs));

    RECT mw_cr{};
    RECT pop_cr{};
    REQUIRE(::GetClientRect(mw.hwnd(), &mw_cr) != FALSE);
    REQUIRE(::GetClientRect(pop->hwnd(), &pop_cr) != FALSE);
    OffscreenDib mw_dib(static_cast<int>(mw_cr.right - mw_cr.left),
                        static_cast<int>(mw_cr.bottom - mw_cr.top));
    OffscreenDib pop_dib(static_cast<int>(pop_cr.right - pop_cr.left),
                         static_cast<int>(pop_cr.bottom - pop_cr.top));
    REQUIRE(mw_dib.valid() && pop_dib.valid());

    mw.paint_to_dc(mw_dib.dc.get());
    pop->paint_to_dc(pop_dib.dc.get());

    REQUIRE(click_code_copy_button(mw, coord, copy_called));
    mw.note_pane().scroll_view_by(96.0f);
    CHECK(mw.note_pane().view_scroll_y_dip() > 0.0f);
    mw.paint_to_dc(mw_dib.dc.get());

    const float view_scroll_before = mw.note_pane().view_scroll_y_dip();
    const float chap_scroll_before = mw.note_pane().chapters_scroll_y_dip();
    const auto copied_opt_before = mw.note_pane().copied_code_block_index();
    REQUIRE(copied_opt_before.has_value());
    const std::size_t copied_idx_before = *copied_opt_before;
    const NoteRecord* t1_rec_before = coord.store().find(t1);
    const NoteRecord* t2_rec_before = coord.store().find(t2);
    REQUIRE(t1_rec_before != nullptr && t2_rec_before != nullptr);
    const std::uint64_t t1_rev_before = t1_rec_before->content_revision;
    const std::uint64_t t2_rev_before = t2_rec_before->content_revision;
    const DWORD gdi_before = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    const DWORD user_before = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);

    std::size_t non_reorder_events = 0u;
    std::size_t reorder_events = 0u;
    ScopedSubscription sub(coord.store(), coord.store().subscribe([&](const NoteEvent& ev) {
        if (ev.kind == NoteEventKind::NoteListReordered) {
            ++reorder_events;
        } else {
            ++non_reorder_events;
        }
    }));

    std::mt19937 rng(0x4D443400u);
    std::uniform_int_distribution<std::size_t> id_dist(0u, all_ids.size() - 1u);
    std::uniform_int_distribution<std::size_t> target_dist(0u, 31u);

    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 500; ++i) {
        (void)coord.store().reorder_note(all_ids[id_dist(rng)], target_dist(rng));
    }
    mw.paint_to_dc(mw_dib.dc.get());
    const auto end = std::chrono::steady_clock::now();

    const DWORD gdi_after = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    const DWORD user_after = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();

    sub.reset();

    const std::size_t zero = 0u;
    CHECK_EQ(non_reorder_events, zero);
    CHECK(reorder_events > 0u);

    const float view_scroll_after = mw.note_pane().view_scroll_y_dip();
    const float chap_scroll_after = mw.note_pane().chapters_scroll_y_dip();
    CHECK_EQ(view_scroll_after, view_scroll_before);
    CHECK_EQ(chap_scroll_after, chap_scroll_before);

    const auto copied_opt_after = mw.note_pane().copied_code_block_index();
    REQUIRE(copied_opt_after.has_value());
    const std::size_t copied_idx_after = *copied_opt_after;
    CHECK_EQ(copied_idx_after, copied_idx_before);

    const NoteId pane_note_after = mw.note_pane().note_id();
    CHECK_EQ(pane_note_after, t1);
    CHECK(pop->note_pane().is_edit_mode());
    CHECK(pop->note_pane().editor_host().is_visible());

    const NoteRecord* t1_rec_after = coord.store().find(t1);
    const NoteRecord* t2_rec_after = coord.store().find(t2);
    REQUIRE(t1_rec_after != nullptr && t2_rec_after != nullptr);
    const std::uint64_t t1_rev_after = t1_rec_after->content_revision;
    const std::uint64_t t2_rev_after = t2_rec_after->content_revision;
    CHECK_EQ(t1_rev_after, t1_rev_before);
    CHECK_EQ(t2_rev_after, t2_rev_before);

    CHECK(gdi_after <= gdi_before);
    CHECK(user_after <= user_before);
    CHECK(elapsed_ms < 1000LL);

    coord.close_all_popouts();
    mw.destroy();
}
