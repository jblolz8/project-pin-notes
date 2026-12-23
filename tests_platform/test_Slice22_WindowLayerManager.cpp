#include "TestFramework.hpp"
#include "core/NoteTypes.hpp"
#include "platform/WindowLayerManager.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace {

constexpr wchar_t kPosSpyClassName[] = L"PinNotesSlice22WlmSpyClass";
constexpr wchar_t kVisSpyClassName[] = L"PinNotesSlice22WlmVisSpyClass";

struct PosEvent {
    HWND in_insert = nullptr;
    UINT in_flags = 0;
    HWND out_insert = nullptr;
    UINT out_flags = 0;
    bool mutated = false;
    bool in_transition = false;
};

struct PosSpyState {
    pin_notes::platform::WindowLayerManager* mgr = nullptr;
    bool in_transition = false;
    int calls = 0;
    int clamped_during_transition = 0;
    bool last_mutated = false;
    bool last_vetoed = false;
    bool saw_bottom_with_noownerzorder = false;
    HWND last_insert_after = nullptr;
    UINT last_flags = 0;
    std::vector<PosEvent>* event_log = nullptr;
};

struct VisibilitySpyState {
    int show_true_count = 0;
    int swp_show_count = 0;
};

enum class SpyKind {
    Position,
    Visibility,
};

LRESULT CALLBACK pos_spy_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) noexcept {
    if (msg == WM_WINDOWPOSCHANGING && lparam != 0) {
        auto* state = reinterpret_cast<PosSpyState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (state != nullptr && state->mgr != nullptr) {
            auto* pos = reinterpret_cast<WINDOWPOS*>(lparam);
            const HWND in_insert = pos->hwndInsertAfter;
            const UINT in_flags = pos->flags;

            state->mgr->handle_window_pos_changing(pos);

            ++state->calls;
            state->last_insert_after = pos->hwndInsertAfter;
            state->last_flags = pos->flags;
            const bool mutated = (pos->hwndInsertAfter != in_insert) || (pos->flags != in_flags);
            state->last_mutated = mutated;
            constexpr UINT kVetoMask = static_cast<UINT>(SWP_NOZORDER | SWP_NOOWNERZORDER);
            state->last_vetoed = mutated && ((pos->flags & kVetoMask) == kVetoMask);
            if (pos->hwndInsertAfter == HWND_BOTTOM &&
                (pos->flags & static_cast<UINT>(SWP_NOZORDER)) == 0 &&
                (pos->flags & static_cast<UINT>(SWP_NOOWNERZORDER)) != 0) {
                state->saw_bottom_with_noownerzorder = true;
            }
            if (state->in_transition && mutated) {
                ++state->clamped_during_transition;
            }
            if (state->event_log != nullptr) {
                try {
                    state->event_log->push_back(PosEvent{
                        in_insert,
                        in_flags,
                        pos->hwndInsertAfter,
                        pos->flags,
                        mutated,
                        state->in_transition,
                    });
                } catch (...) {
                }
            }
            return 0;
        }
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK visibility_spy_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) noexcept {
    auto* state = reinterpret_cast<VisibilitySpyState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (state != nullptr) {
        if (msg == WM_SHOWWINDOW && wparam == static_cast<WPARAM>(TRUE)) {
            ++state->show_true_count;
        } else if ((msg == WM_WINDOWPOSCHANGING || msg == WM_WINDOWPOSCHANGED) && lparam != 0) {
            const auto* pos = reinterpret_cast<const WINDOWPOS*>(lparam);
            if ((pos->flags & static_cast<UINT>(SWP_SHOWWINDOW)) != 0) {
                ++state->swp_show_count;
            }
        }
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

ATOM ensure_spy_class(SpyKind kind) noexcept {
    if (kind == SpyKind::Position) {
        static const ATOM pos_atom = []() noexcept -> ATOM {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(WNDCLASSEXW);
            wc.lpfnWndProc = &pos_spy_wnd_proc;
            wc.hInstance = ::GetModuleHandleW(nullptr);
            wc.lpszClassName = kPosSpyClassName;
            return ::RegisterClassExW(&wc);
        }();
        return pos_atom;
    }

    static const ATOM vis_atom = []() noexcept -> ATOM {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(WNDCLASSEXW);
        wc.lpfnWndProc = &visibility_spy_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = kVisSpyClassName;
        return ::RegisterClassExW(&wc);
    }();
    return vis_atom;
}

class ScopedHiddenWindow {
public:
    ScopedHiddenWindow(int x, int y, int width, int height, DWORD ex_style = 0,
                       SpyKind spy_kind = SpyKind::Position) noexcept {
        if (ensure_spy_class(spy_kind) == 0) {
            return;
        }
        const wchar_t* class_name =
            (spy_kind == SpyKind::Position) ? kPosSpyClassName : kVisSpyClassName;
        // Strictly hidden: never pass WS_VISIBLE or call ShowWindow(..., SW_SHOW*).
        hwnd_ = ::CreateWindowExW(ex_style, class_name, L"", WS_POPUP, x, y, width, height,
                                  nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
    }

    ~ScopedHiddenWindow() noexcept {
        destroy();
    }

    ScopedHiddenWindow(const ScopedHiddenWindow&) = delete;
    ScopedHiddenWindow& operator=(const ScopedHiddenWindow&) = delete;
    ScopedHiddenWindow(ScopedHiddenWindow&&) = delete;
    ScopedHiddenWindow& operator=(ScopedHiddenWindow&&) = delete;

    void destroy() noexcept {
        if (hwnd_ != nullptr) {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            ::DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
    }

    HWND hwnd() const noexcept {
        return hwnd_;
    }

private:
    HWND hwnd_ = nullptr;
};

struct ScopedPosSpyBinding {
    HWND hwnd = nullptr;
    PosSpyState* state = nullptr;

    ScopedPosSpyBinding(HWND target_hwnd, PosSpyState* spy_state,
                        pin_notes::platform::WindowLayerManager* mgr) noexcept
        : hwnd(target_hwnd), state(spy_state) {
        if (state != nullptr) {
            state->mgr = mgr;
        }
        if (hwnd != nullptr) {
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        }
    }

    ~ScopedPosSpyBinding() noexcept {
        if (hwnd != nullptr && ::IsWindow(hwnd) != FALSE) {
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        }
        if (state != nullptr) {
            state->mgr = nullptr;
        }
    }

    ScopedPosSpyBinding(const ScopedPosSpyBinding&) = delete;
    ScopedPosSpyBinding& operator=(const ScopedPosSpyBinding&) = delete;
};

template <typename StateT>
struct ScopedUserData {
    HWND hwnd = nullptr;

    ScopedUserData(HWND target_hwnd, StateT* state) noexcept : hwnd(target_hwnd) {
        if (hwnd != nullptr) {
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        }
    }

    ~ScopedUserData() noexcept {
        if (hwnd != nullptr && ::IsWindow(hwnd) != FALSE) {
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        }
    }

    ScopedUserData(const ScopedUserData&) = delete;
    ScopedUserData& operator=(const ScopedUserData&) = delete;
};

LONG_PTR get_ex_style(HWND hwnd) noexcept {
    return ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
}

HWND get_owner(HWND hwnd) noexcept {
    return reinterpret_cast<HWND>(::GetWindowLongPtrW(hwnd, GWLP_HWNDPARENT));
}

bool is_strictly_below(HWND lower, HWND upper) noexcept {
    if (lower == nullptr || upper == nullptr || lower == upper) {
        return false;
    }
    HWND cur = ::GetWindow(upper, GW_HWNDNEXT);
    for (int steps = 0; cur != nullptr && steps < 4096; ++steps) {
        if (cur == lower) {
            return true;
        }
        cur = ::GetWindow(cur, GW_HWNDNEXT);
    }
    return false;
}

struct ChurnResult {
    std::vector<std::uint32_t> transcript;
    int wm_pos_calls = 0;
    int clamped_during_transition = 0;
};

ChurnResult run_seeded_churn(pin_notes::test::TestContext& _ctx) {
    using pin_notes::core::LayerMode;
    using pin_notes::platform::WindowLayerManager;

    ChurnResult result;

    // Declare owners before win so reverse destruction destroys the owned window first.
    ScopedHiddenWindow owner_a{0, 0, 32, 32};
    ScopedHiddenWindow owner_b{40, 0, 32, 32};
    PosSpyState spy{};
    ScopedHiddenWindow win{100, 100, 400, 300, WS_EX_APPWINDOW};
    if (owner_a.hwnd() == nullptr || owner_b.hwnd() == nullptr || win.hwnd() == nullptr) {
        CHECK(owner_a.hwnd() != nullptr);
        CHECK(owner_b.hwnd() != nullptr);
        CHECK(win.hwnd() != nullptr);
        return result;
    }

    const HWND owners[3] = {owner_a.hwnd(), nullptr, owner_b.hwnd()};
    std::size_t owner_idx = 0;
    HWND active_owner = owners[owner_idx];
    HWND last_attached_owner = nullptr;

    WindowLayerManager mgr{win.hwnd(), false, [&]() { return active_owner; }};
    ScopedPosSpyBinding binding{win.hwnd(), &spy, &mgr};

    std::mt19937_64 rng(0x574C4D5F3031ULL);
    std::uniform_int_distribution<int> op_dist(0, 6);

    result.transcript.reserve(200);
    for (int step = 0; step < 200; ++step) {
        const int op = op_dist(rng);
        const bool was_attached = mgr.desktop_attached();
        const HWND candidate_owner = active_owner;
        bool op_result = false;

        switch (op) {
            case 0:
                spy.in_transition = true;
                op_result = mgr.apply_mode(LayerMode::Normal);
                spy.in_transition = false;
                if (!mgr.desktop_attached()) {
                    last_attached_owner = nullptr;
                }
                break;
            case 1:
                spy.in_transition = true;
                op_result = mgr.apply_mode(LayerMode::AlwaysOnTop);
                spy.in_transition = false;
                if (!mgr.desktop_attached()) {
                    last_attached_owner = nullptr;
                }
                break;
            case 2:
                spy.in_transition = true;
                op_result = mgr.apply_mode(LayerMode::DesktopPinned);
                spy.in_transition = false;
                if (op_result && !was_attached) {
                    last_attached_owner = candidate_owner;
                } else if (!mgr.desktop_attached()) {
                    last_attached_owner = nullptr;
                }
                break;
            case 3: {
                spy.in_transition = true;
                const LayerMode next = mgr.cycle_mode();
                spy.in_transition = false;
                op_result = (next == LayerMode::DesktopPinned) ? mgr.desktop_attached() : true;
                if (mgr.desktop_attached() && !was_attached) {
                    last_attached_owner = candidate_owner;
                } else if (!mgr.desktop_attached()) {
                    last_attached_owner = nullptr;
                }
                break;
            }
            case 4:
                spy.in_transition = true;
                op_result = mgr.on_explorer_restarted();
                spy.in_transition = false;
                if (op_result) {
                    last_attached_owner = candidate_owner;
                } else if (!mgr.desktop_attached()) {
                    last_attached_owner = nullptr;
                }
                break;
            case 5:
                mgr.set_visible(!mgr.visible());
                op_result = mgr.visible();
                break;
            case 6:
            default:
                owner_idx = (owner_idx + 1) % 3;
                active_owner = owners[owner_idx];
                op_result = (active_owner != nullptr);
                break;
        }

        CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
        CHECK(::GetAncestor(win.hwnd(), GA_PARENT) == ::GetDesktopWindow());

        // Pure move/resize probe (SWP_NOZORDER already set) must never be mutated in any mode.
        WINDOWPOS move_probe{};
        move_probe.hwnd = win.hwnd();
        move_probe.hwndInsertAfter = HWND_TOP;
        move_probe.flags = SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE;
        ::SendMessageW(win.hwnd(), WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&move_probe));
        CHECK(move_probe.hwndInsertAfter == HWND_TOP);
        CHECK_EQ(move_probe.flags, static_cast<UINT>(SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE));

        // External raise probe (SWP_NOZORDER cleared) must be vetoed iff desktop-attached.
        WINDOWPOS raise_probe{};
        raise_probe.hwnd = win.hwnd();
        raise_probe.hwndInsertAfter = HWND_TOP;
        raise_probe.flags = SWP_NOMOVE | SWP_NOSIZE;
        ::SendMessageW(win.hwnd(), WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&raise_probe));
        constexpr UINT kVetoFlags = static_cast<UINT>(SWP_NOZORDER | SWP_NOOWNERZORDER);
        const bool probe_vetoed =
            ((raise_probe.flags & kVetoFlags) == kVetoFlags) &&
            (raise_probe.hwndInsertAfter == HWND_TOP);

        const LONG_PTR ex = get_ex_style(win.hwnd());
        const HWND actual_owner = get_owner(win.hwnd());

        if (mgr.desktop_attached()) {
            CHECK((ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) != 0);
            CHECK((ex & static_cast<LONG_PTR>(WS_EX_APPWINDOW)) == 0);
            CHECK((ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) == 0);
            CHECK(actual_owner == last_attached_owner);
            CHECK(probe_vetoed);
        }

        if (mgr.requested_layer() != LayerMode::DesktopPinned) {
            CHECK((ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
            CHECK(actual_owner == nullptr);
            CHECK(((ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) != 0) ==
                  (mgr.requested_layer() == LayerMode::AlwaysOnTop));
            CHECK(raise_probe.hwndInsertAfter == HWND_TOP);
            CHECK((raise_probe.flags & static_cast<UINT>(SWP_NOZORDER)) == 0);
        }

        const std::uint32_t entry =
            static_cast<std::uint32_t>(mgr.requested_layer()) |
            (mgr.desktop_attached() ? (1u << 2) : 0u) |
            (mgr.should_clamp_to_bottom() ? (1u << 3) : 0u) |
            (mgr.visible() ? (1u << 4) : 0u) |
            (op_result ? (1u << 5) : 0u) |
            (probe_vetoed ? (1u << 6) : 0u);
        result.transcript.push_back(entry);
    }

    result.wm_pos_calls = spy.calls;
    result.clamped_during_transition = spy.clamped_during_transition;
    return result;
}

}  // namespace

TEST(WindowLayerManager, RebindHwnd_ResetsStaleAttachmentAndOwnerCache) {
    using pin_notes::core::LayerMode;
    using pin_notes::platform::WindowLayerManager;

    // Arrange: declare owner before windows that may become owned by it.
    ScopedHiddenWindow owner{0, 0, 32, 32};
    ScopedHiddenWindow win1{100, 100, 400, 300};
    ScopedHiddenWindow win2{140, 140, 400, 300};
    REQUIRE(owner.hwnd() != nullptr);
    REQUIRE(win1.hwnd() != nullptr);
    REQUIRE(win2.hwnd() != nullptr);

    WindowLayerManager mgr{win1.hwnd(), false, [&]() { return owner.hwnd(); }};

    // Act & Assert Step 1: attach win1 to DesktopPinned.
    CHECK(mgr.apply_mode(LayerMode::DesktopPinned));
    CHECK(mgr.desktop_attached());
    CHECK(mgr.should_clamp_to_bottom());
    CHECK((get_ex_style(win1.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) != 0);
    CHECK(get_owner(win1.hwnd()) == owner.hwnd());

    // Act & Assert Step 2: rebinding to win2 must clear win1's attachment state.
    mgr.set_hwnd(win2.hwnd());
    CHECK(mgr.hwnd() == win2.hwnd());
    CHECK(!mgr.desktop_attached());
    CHECK(!mgr.should_clamp_to_bottom());

    // Act & Assert Step 3: DesktopPinned applies cleanly to win2 without short-circuiting.
    CHECK(mgr.apply_mode(LayerMode::DesktopPinned));
    CHECK(mgr.desktop_attached());
    CHECK((get_ex_style(win2.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) != 0);
    CHECK(get_owner(win2.hwnd()) == owner.hwnd());
    CHECK(::IsWindowVisible(win2.hwnd()) == FALSE);

    // Act & Assert Step 4: unbinding to nullptr disables attachment and bottom clamping.
    mgr.set_hwnd(nullptr);
    CHECK(mgr.hwnd() == nullptr);
    CHECK(!mgr.desktop_attached());
    CHECK(!mgr.should_clamp_to_bottom());

    WINDOWPOS wp{};
    wp.hwndInsertAfter = HWND_TOP;
    wp.flags = SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE;
    mgr.handle_window_pos_changing(&wp);
    CHECK(wp.hwndInsertAfter == HWND_TOP);
    CHECK((wp.flags & static_cast<UINT>(SWP_NOZORDER)) != 0);

    // Act & Assert Step 5: AlwaysOnTop on win1 must not short-circuit AlwaysOnTop on win2.
    mgr.set_hwnd(win1.hwnd());
    CHECK(mgr.apply_mode(LayerMode::AlwaysOnTop));
    mgr.set_hwnd(win2.hwnd());
    CHECK(mgr.apply_mode(LayerMode::AlwaysOnTop));

    const LONG_PTR win2_ex = get_ex_style(win2.hwnd());
    CHECK((win2_ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) != 0);
    CHECK((win2_ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
    CHECK(get_owner(win2.hwnd()) == nullptr);
    CHECK(::IsWindowVisible(win1.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(win2.hwnd()) == FALSE);
}

TEST(WindowLayerManager, LiveWndProcPosChangingGuardAppWindowStripAndExplorerOwnerSwap) {
    using pin_notes::core::LayerMode;
    using pin_notes::platform::WindowLayerManager;

    // Arrange: declare mock owners and spy state before the owned/spied window.
    ScopedHiddenWindow owner1{0, 0, 32, 32};
    ScopedHiddenWindow owner2{40, 0, 32, 32};
    PosSpyState spy{};
    HWND current_owner = owner1.hwnd();
    ScopedHiddenWindow win{100, 100, 400, 300, WS_EX_APPWINDOW | WS_EX_TOPMOST};
    REQUIRE(owner1.hwnd() != nullptr);
    REQUIRE(owner2.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);

    WindowLayerManager mgr{win.hwnd(), false, [&]() { return current_owner; }};
    ScopedPosSpyBinding binding{win.hwnd(), &spy, &mgr};

    // Act & Assert Step 1: DesktopPinned strips WS_EX_APPWINDOW/WS_EX_TOPMOST without self-clamping.
    spy.calls = 0;
    spy.clamped_during_transition = 0;
    spy.in_transition = true;
    const bool pinned_ok = mgr.apply_mode(LayerMode::DesktopPinned);
    spy.in_transition = false;

    CHECK(pinned_ok);
    CHECK(spy.calls > 0);
    CHECK_EQ(spy.clamped_during_transition, 0);
    const LONG_PTR pinned_ex = get_ex_style(win.hwnd());
    CHECK((pinned_ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) != 0);
    CHECK((pinned_ex & static_cast<LONG_PTR>(WS_EX_APPWINDOW)) == 0);
    CHECK((pinned_ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) == 0);
    CHECK(get_owner(win.hwnd()) == owner1.hwnd());
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    // Act & Assert Step 2: live external raise is vetoed via SWP_NOZORDER|SWP_NOOWNERZORDER,
    // while pure moves (SWP_NOZORDER already set) pass through untouched with zero Z-order thrash.
    spy.calls = 0;
    spy.last_mutated = false;
    spy.last_vetoed = false;
    ::SetWindowPos(win.hwnd(), HWND_TOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(spy.calls > 0);
    CHECK(spy.last_vetoed);
    CHECK((spy.last_flags & static_cast<UINT>(SWP_NOZORDER)) != 0);
    CHECK((spy.last_flags & static_cast<UINT>(SWP_NOOWNERZORDER)) != 0);
    CHECK((get_ex_style(win.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOPMOST)) == 0);

    spy.calls = 0;
    spy.last_mutated = false;
    spy.last_vetoed = false;
    ::SetWindowPos(win.hwnd(), nullptr, 131, 130, 0, 0,
                   SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(spy.calls > 0);
    CHECK(!spy.last_mutated);
    CHECK((spy.last_flags & static_cast<UINT>(SWP_NOZORDER)) != 0);

    // Act & Assert Step 3: Explorer restart swaps owner1 -> owner2 and restores raise-veto guard.
    current_owner = owner2.hwnd();
    spy.calls = 0;
    spy.clamped_during_transition = 0;
    spy.in_transition = true;
    const bool restarted_ok = mgr.on_explorer_restarted();
    spy.in_transition = false;

    CHECK(restarted_ok);
    CHECK_EQ(spy.clamped_during_transition, 0);
    CHECK(get_owner(win.hwnd()) == owner2.hwnd());

    spy.calls = 0;
    spy.last_mutated = false;
    spy.last_vetoed = false;
    ::SetWindowPos(win.hwnd(), HWND_TOP, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(spy.calls > 0);
    CHECK(spy.last_vetoed);
    CHECK((spy.last_flags & static_cast<UINT>(SWP_NOZORDER)) != 0);
    CHECK((spy.last_flags & static_cast<UINT>(SWP_NOOWNERZORDER)) != 0);

    // Act & Assert Step 4: exiting DesktopPinned to AlwaysOnTop and Normal avoids clamping and clears owner.
    spy.calls = 0;
    spy.clamped_during_transition = 0;
    spy.in_transition = true;
    const bool topmost_ok = mgr.apply_mode(LayerMode::AlwaysOnTop);
    spy.in_transition = false;

    CHECK(topmost_ok);
    CHECK_EQ(spy.clamped_during_transition, 0);
    const LONG_PTR topmost_ex = get_ex_style(win.hwnd());
    CHECK((topmost_ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) != 0);
    CHECK((topmost_ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
    CHECK(get_owner(win.hwnd()) == nullptr);

    spy.in_transition = true;
    const bool repinned_ok = mgr.apply_mode(LayerMode::DesktopPinned);
    spy.in_transition = false;
    CHECK(repinned_ok);

    spy.calls = 0;
    spy.clamped_during_transition = 0;
    spy.in_transition = true;
    const bool normal_ok = mgr.apply_mode(LayerMode::Normal);
    spy.in_transition = false;

    CHECK(normal_ok);
    CHECK_EQ(spy.clamped_during_transition, 0);
    const LONG_PTR normal_ex = get_ex_style(win.hwnd());
    CHECK((normal_ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) == 0);
    CHECK((normal_ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
    CHECK(get_owner(win.hwnd()) == nullptr);

    spy.calls = 0;
    spy.last_mutated = false;
    spy.last_vetoed = false;
    ::SetWindowPos(win.hwnd(), HWND_TOP, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(spy.calls > 0);
    CHECK(!spy.last_mutated);
    CHECK(!spy.last_vetoed);
    CHECK((spy.last_flags & static_cast<UINT>(SWP_NOZORDER)) == 0);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}

TEST(WindowLayerManager, InvalidOwnersNoOpInStandardModesAndClearsStaleOwnerAfterFailedRestart) {
    using pin_notes::core::LayerMode;
    using pin_notes::platform::WindowLayerManager;

    // Arrange: declare mock_owner before win; dead_owner is unattached and destroyed immediately.
    ScopedHiddenWindow mock_owner{0, 0, 32, 32};
    ScopedHiddenWindow win{100, 100, 400, 300};
    ScopedHiddenWindow dead_owner{0, 0, 32, 32};
    REQUIRE(mock_owner.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(dead_owner.hwnd() != nullptr);

    const HWND dead_hwnd = dead_owner.hwnd();
    dead_owner.destroy();
    REQUIRE(::IsWindow(dead_hwnd) == FALSE);

    int resolve_calls = 0;
    HWND next_owner = nullptr;
    WindowLayerManager mgr{win.hwnd(), false, [&]() {
        ++resolve_calls;
        return next_owner;
    }};

    // Part A: Explorer restart is a no-op in Normal and AlwaysOnTop modes.
    CHECK(!mgr.on_explorer_restarted());
    CHECK(mgr.apply_mode(LayerMode::AlwaysOnTop));
    CHECK(!mgr.on_explorer_restarted());
    CHECK_EQ(resolve_calls, 0);
    const LONG_PTR topmost_ex = get_ex_style(win.hwnd());
    CHECK((topmost_ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) != 0);
    CHECK((topmost_ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
    CHECK(get_owner(win.hwnd()) == nullptr);

    // Part B: self-owner and destroyed-owner are rejected without mutating owner or toolwindow style.
    next_owner = win.hwnd();
    CHECK(!mgr.apply_mode(LayerMode::DesktopPinned));
    CHECK(mgr.requested_layer() == LayerMode::DesktopPinned);
    CHECK(!mgr.desktop_attached());
    CHECK(!mgr.should_clamp_to_bottom());
    CHECK(get_owner(win.hwnd()) == nullptr);
    CHECK((get_ex_style(win.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);

    next_owner = dead_hwnd;
    CHECK(!mgr.on_explorer_restarted());
    CHECK(mgr.requested_layer() == LayerMode::DesktopPinned);
    CHECK(!mgr.desktop_attached());
    CHECK(!mgr.should_clamp_to_bottom());
    CHECK(get_owner(win.hwnd()) == nullptr);
    CHECK((get_ex_style(win.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);

    // Part C: attach -> failed restart -> exit to Normal scrubs stale Win32 owner and toolwindow.
    next_owner = mock_owner.hwnd();
    CHECK(mgr.on_explorer_restarted());
    CHECK(mgr.desktop_attached());
    CHECK(get_owner(win.hwnd()) == mock_owner.hwnd());
    CHECK((get_ex_style(win.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) != 0);

    next_owner = nullptr;
    CHECK(!mgr.on_explorer_restarted());
    CHECK(mgr.requested_layer() == LayerMode::DesktopPinned);
    CHECK(!mgr.desktop_attached());
    CHECK(!mgr.should_clamp_to_bottom());

    CHECK(mgr.apply_mode(LayerMode::Normal));
    CHECK(!mgr.desktop_attached());
    CHECK((get_ex_style(win.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
    CHECK(get_owner(win.hwnd()) == nullptr);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}

TEST(WindowLayerManager, LogicalVisibleTrueOnHiddenHwnd_NeverResurrectsAcrossModeCycles) {
    using pin_notes::core::LayerMode;
    using pin_notes::platform::WindowLayerManager;

    // Arrange: logical initial_visible=true while actual HWND stays strictly hidden.
    ScopedHiddenWindow owner{0, 0, 32, 32};
    VisibilitySpyState spy{};
    ScopedHiddenWindow win{100, 100, 400, 300, 0, SpyKind::Visibility};
    REQUIRE(owner.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);

    ScopedUserData<VisibilitySpyState> spy_binding{win.hwnd(), &spy};
    WindowLayerManager mgr{win.hwnd(), true, [&]() { return owner.hwnd(); }};

    auto assert_step = [&](LayerMode expected_mode, bool expected_visible) {
        CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
        CHECK_EQ(spy.show_true_count, 0);
        CHECK_EQ(spy.swp_show_count, 0);
        CHECK_EQ(mgr.visible(), expected_visible);

        const LONG_PTR ex = get_ex_style(win.hwnd());
        const HWND actual_owner = get_owner(win.hwnd());
        if (expected_mode == LayerMode::AlwaysOnTop) {
            CHECK((ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) != 0);
            CHECK((ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
            CHECK(actual_owner == nullptr);
        } else if (expected_mode == LayerMode::DesktopPinned) {
            CHECK((ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) != 0);
            CHECK((ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) == 0);
            CHECK(actual_owner == owner.hwnd());
        } else {
            CHECK((ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) == 0);
            CHECK((ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
            CHECK(actual_owner == nullptr);
        }
    };

    assert_step(LayerMode::Normal, true);

    CHECK(mgr.apply_mode(LayerMode::AlwaysOnTop));
    assert_step(LayerMode::AlwaysOnTop, true);

    CHECK(mgr.apply_mode(LayerMode::DesktopPinned));
    assert_step(LayerMode::DesktopPinned, true);

    CHECK(mgr.on_explorer_restarted());
    assert_step(LayerMode::DesktopPinned, true);

    CHECK(mgr.apply_mode(LayerMode::AlwaysOnTop));
    assert_step(LayerMode::AlwaysOnTop, true);

    CHECK(mgr.apply_mode(LayerMode::DesktopPinned));
    assert_step(LayerMode::DesktopPinned, true);

    CHECK(mgr.apply_mode(LayerMode::Normal));
    assert_step(LayerMode::Normal, true);

    mgr.set_visible(false);
    assert_step(LayerMode::Normal, false);

    CHECK(mgr.apply_mode(LayerMode::DesktopPinned));
    assert_step(LayerMode::DesktopPinned, false);

    mgr.set_visible(true);
    assert_step(LayerMode::DesktopPinned, true);

    CHECK(mgr.on_explorer_restarted());
    assert_step(LayerMode::DesktopPinned, true);

    CHECK(mgr.apply_mode(LayerMode::Normal));
    assert_step(LayerMode::Normal, true);
}

TEST(WindowLayerManager, SeededChurnWithLiveWmWindowPosChanging_DeterministicAndZeroUserObjectLeak) {
    // Warm up class registration and one hidden window lifecycle before snapshotting USER objects.
    {
        ScopedHiddenWindow warmup{0, 0, 32, 32};
        REQUIRE(warmup.hwnd() != nullptr);
    }
    const DWORD base_user = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);

    const ChurnResult run_a = run_seeded_churn(_ctx);
    const ChurnResult run_b = run_seeded_churn(_ctx);

    CHECK(run_a.wm_pos_calls > 0);
    CHECK(run_b.wm_pos_calls > 0);
    CHECK_EQ(run_a.clamped_during_transition, 0);
    CHECK_EQ(run_b.clamped_during_transition, 0);
    CHECK_EQ(run_a.transcript.size(), static_cast<std::size_t>(200));
    CHECK_EQ(run_b.transcript.size(), static_cast<std::size_t>(200));
    CHECK(run_a.transcript == run_b.transcript);

    const DWORD after_user = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);
    CHECK_EQ(after_user, base_user);
}

TEST(WindowLayerManager, SetHwndSelfRebindVsRebindAndReentrantResolverCancellation) {
    using pin_notes::core::LayerMode;
    using pin_notes::platform::WindowLayerManager;

    ScopedHiddenWindow owner{0, 0, 32, 32};
    ScopedHiddenWindow win1{100, 100, 400, 300};
    ScopedHiddenWindow win2{160, 160, 400, 300};
    REQUIRE(owner.hwnd() != nullptr);
    REQUIRE(win1.hwnd() != nullptr);
    REQUIRE(win2.hwnd() != nullptr);

    // Part A: self-rebind is a strict no-op; rebinding to another HWND resets requested_layer()
    // to Normal while preserving visible() and leaving win1's Win32 state untouched.
    {
        WindowLayerManager mgr{win1.hwnd(), true, [&]() { return owner.hwnd(); }};
        CHECK(mgr.apply_mode(LayerMode::DesktopPinned));
        CHECK_EQ(mgr.requested_layer(), LayerMode::DesktopPinned);
        CHECK(mgr.desktop_attached());
        CHECK(mgr.visible());

        // Self-rebind preserves DesktopPinned attachment and requested_layer().
        mgr.set_hwnd(win1.hwnd());
        CHECK(mgr.hwnd() == win1.hwnd());
        CHECK_EQ(mgr.requested_layer(), LayerMode::DesktopPinned);
        CHECK(mgr.desktop_attached());
        CHECK(mgr.should_clamp_to_bottom());
        CHECK(mgr.visible());

        // Rebind to win2 resets requested_layer() to Normal, clears attachment, keeps visible(),
        // and does not alter win1's existing style/owner.
        mgr.set_hwnd(win2.hwnd());
        CHECK(mgr.hwnd() == win2.hwnd());
        CHECK_EQ(mgr.requested_layer(), LayerMode::Normal);
        CHECK(!mgr.desktop_attached());
        CHECK(!mgr.should_clamp_to_bottom());
        CHECK(mgr.visible());
        CHECK((get_ex_style(win1.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) != 0);
        CHECK(get_owner(win1.hwnd()) == owner.hwnd());
        CHECK(::IsWindowVisible(win1.hwnd()) == FALSE);
        CHECK(::IsWindowVisible(win2.hwnd()) == FALSE);
    }

    // Part B: re-entrant apply_mode(Normal) inside owner_resolver cancels DesktopPinned cleanly.
    {
        WindowLayerManager* mgr_ptr = nullptr;
        bool trigger_reentrant_cancel = true;
        WindowLayerManager mgr{
            win2.hwnd(),
            false,
            [&]() -> HWND {
                if (trigger_reentrant_cancel && mgr_ptr != nullptr) {
                    trigger_reentrant_cancel = false;
                    mgr_ptr->apply_mode(LayerMode::Normal);
                }
                return owner.hwnd();
            },
        };
        mgr_ptr = &mgr;

        CHECK(!mgr.apply_mode(LayerMode::DesktopPinned));
        CHECK_EQ(mgr.requested_layer(), LayerMode::Normal);
        CHECK(!mgr.desktop_attached());
        CHECK(!mgr.should_clamp_to_bottom());
        CHECK((get_ex_style(win2.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
        CHECK(get_owner(win2.hwnd()) == nullptr);
        CHECK(::IsWindowVisible(win2.hwnd()) == FALSE);
    }
}

TEST(WindowLayerManager, DesktopPinned_PreservesSwpNoZOrderAndVetoesRaisesWithNoOwnerZOrder) {
    using pin_notes::core::LayerMode;
    using pin_notes::platform::WindowLayerManager;

    ScopedHiddenWindow owner{0, 0, 32, 32};
    PosSpyState spy{};
    ScopedHiddenWindow win{120, 120, 420, 320};
    REQUIRE(owner.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);

    WindowLayerManager mgr{win.hwnd(), false, [&]() { return owner.hwnd(); }};
    ScopedPosSpyBinding binding{win.hwnd(), &spy, &mgr};

    // One-shot apply_desktop_pinned must pass SWP_NOOWNERZORDER on its HWND_BOTTOM SetWindowPos.
    spy.saw_bottom_with_noownerzorder = false;
    spy.in_transition = true;
    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
    spy.in_transition = false;
    CHECK(spy.saw_bottom_with_noownerzorder);
    CHECK(mgr.should_clamp_to_bottom());

    // 0. Null WINDOWPOS* while live and desktop-attached must be a safe no-op.
    mgr.handle_window_pos_changing(nullptr);
    CHECK(mgr.desktop_attached());
    CHECK(mgr.should_clamp_to_bottom());

    // 1. Pure move/resize/DPI shift (SWP_NOZORDER set): zero mutation regardless of hwndInsertAfter.
    for (HWND candidate : {static_cast<HWND>(nullptr), HWND_TOP, HWND_TOPMOST, HWND_BOTTOM}) {
        WINDOWPOS move_pos{};
        move_pos.hwnd = win.hwnd();
        move_pos.hwndInsertAfter = candidate;
        move_pos.flags = SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE;
        mgr.handle_window_pos_changing(&move_pos);
        CHECK(move_pos.hwndInsertAfter == candidate);
        CHECK_EQ(move_pos.flags, static_cast<UINT>(SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE));
    }

    // 2. Click raise (HWND_TOP, SWP_NOZORDER clear): vetoed via SWP_NOZORDER | SWP_NOOWNERZORDER
    //    without forcing HWND_BOTTOM.
    WINDOWPOS top_raise{};
    top_raise.hwnd = win.hwnd();
    top_raise.hwndInsertAfter = HWND_TOP;
    top_raise.flags = SWP_NOMOVE | SWP_NOSIZE;
    mgr.handle_window_pos_changing(&top_raise);
    CHECK(top_raise.hwndInsertAfter == HWND_TOP);
    CHECK_EQ(top_raise.flags,
             static_cast<UINT>(SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER));

    // 3. Topmost promotion attempt (HWND_TOPMOST, SWP_NOZORDER clear): vetoed cleanly.
    WINDOWPOS topmost_raise{};
    topmost_raise.hwnd = win.hwnd();
    topmost_raise.hwndInsertAfter = HWND_TOPMOST;
    topmost_raise.flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    mgr.handle_window_pos_changing(&topmost_raise);
    CHECK(topmost_raise.hwndInsertAfter == HWND_TOPMOST);
    CHECK((topmost_raise.flags & static_cast<UINT>(SWP_NOZORDER)) != 0);
    CHECK((topmost_raise.flags & static_cast<UINT>(SWP_NOOWNERZORDER)) != 0);

    // 4. Explicit sink to HWND_BOTTOM (SWP_NOZORDER clear): allowed through untouched.
    WINDOWPOS explicit_bottom{};
    explicit_bottom.hwnd = win.hwnd();
    explicit_bottom.hwndInsertAfter = HWND_BOTTOM;
    explicit_bottom.flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    mgr.handle_window_pos_changing(&explicit_bottom);
    CHECK(explicit_bottom.hwndInsertAfter == HWND_BOTTOM);
    CHECK_EQ(explicit_bottom.flags, static_cast<UINT>(SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE));
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}

TEST(WindowLayerManager, HandleWindowPosChanging_NonBottomTargetsSingleFlagsAndIdempotency) {
    using pin_notes::core::LayerMode;
    using pin_notes::platform::WindowLayerManager;

    // Arrange: declare owner and siblings before the owned window for safe reverse destruction.
    ScopedHiddenWindow owner{0, 0, 32, 32};
    ScopedHiddenWindow top_sibling{40, 0, 64, 64};
    ScopedHiddenWindow middle_spacer{110, 0, 64, 64};
    PosSpyState spy{};
    ScopedHiddenWindow win{120, 120, 420, 320};
    REQUIRE(owner.hwnd() != nullptr);
    REQUIRE(top_sibling.hwnd() != nullptr);
    REQUIRE(middle_spacer.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);
    CHECK(::IsWindowVisible(owner.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(top_sibling.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(middle_spacer.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    WindowLayerManager mgr{win.hwnd(), false, [&]() { return owner.hwnd(); }};
    ScopedPosSpyBinding binding{win.hwnd(), &spy, &mgr};
    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
    REQUIRE(mgr.should_clamp_to_bottom());

    ::SetWindowPos(middle_spacer.hwnd(), top_sibling.hwnd(), 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    REQUIRE(is_strictly_below(middle_spacer.hwnd(), top_sibling.hwnd()));

    // Act & Assert: table-driven direct WINDOWPOS verification + second-pass idempotency.
    struct PosCase {
        HWND insert_after;
        UINT flags;
        bool expect_vetoed;
    };
    constexpr UINT kVetoMask = static_cast<UINT>(SWP_NOZORDER | SWP_NOOWNERZORDER);
    const std::array<PosCase, 9> cases{{
        {HWND_NOTOPMOST, 0u, true},
        {HWND_NOTOPMOST,
         static_cast<UINT>(SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOACTIVATE |
                           SWP_NOREDRAW),
         true},
        {top_sibling.hwnd(), static_cast<UINT>(SWP_NOMOVE | SWP_NOSIZE), true},
        {win.hwnd(), 0u, true},
        {HWND_TOP, static_cast<UINT>(SWP_NOOWNERZORDER), true},
        {HWND_TOPMOST, static_cast<UINT>(SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER), true},
        {HWND_TOP, static_cast<UINT>(SWP_NOZORDER), false},
        {top_sibling.hwnd(), static_cast<UINT>(SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE),
         false},
        {HWND_BOTTOM, 0u, false},
    }};

    for (const PosCase& tc : cases) {
        WINDOWPOS wp{};
        wp.hwnd = win.hwnd();
        wp.hwndInsertAfter = tc.insert_after;
        wp.x = 123;
        wp.y = 456;
        wp.cx = 789;
        wp.cy = 321;
        wp.flags = tc.flags;

        const UINT expected_flags = tc.expect_vetoed ? (tc.flags | kVetoMask) : tc.flags;
        mgr.handle_window_pos_changing(&wp);
        CHECK(wp.hwnd == win.hwnd());
        CHECK(wp.hwndInsertAfter == tc.insert_after);
        CHECK_EQ(wp.flags, expected_flags);
        CHECK_EQ(wp.x, 123);
        CHECK_EQ(wp.y, 456);
        CHECK_EQ(wp.cx, 789);
        CHECK_EQ(wp.cy, 321);

        const WINDOWPOS after_first = wp;
        mgr.handle_window_pos_changing(&wp);
        CHECK(wp.hwnd == after_first.hwnd);
        CHECK(wp.hwndInsertAfter == after_first.hwndInsertAfter);
        CHECK_EQ(wp.flags, after_first.flags);
        CHECK_EQ(wp.x, after_first.x);
        CHECK_EQ(wp.y, after_first.y);
        CHECK_EQ(wp.cx, after_first.cx);
        CHECK_EQ(wp.cy, after_first.cy);
    }

    // Live Win32 sibling raise probe must be vetoed without disturbing sibling order.
    spy.calls = 0;
    spy.last_mutated = false;
    spy.last_vetoed = false;
    spy.last_flags = 0;
    spy.last_insert_after = nullptr;
    ::SetWindowPos(win.hwnd(), top_sibling.hwnd(), 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(spy.calls > 0);
    CHECK(spy.last_vetoed);
    CHECK_EQ(spy.last_flags & kVetoMask, kVetoMask);
    CHECK(is_strictly_below(middle_spacer.hwnd(), top_sibling.hwnd()));
    CHECK(::IsWindowVisible(owner.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(top_sibling.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(middle_spacer.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}

TEST(WindowLayerManager,
     AlwaysOnTopToDesktopPinned_EveryZOrderCallUsesNoOwnerZOrderAndVetoPreservesGeometry) {
    using pin_notes::core::LayerMode;
    using pin_notes::platform::WindowLayerManager;

    // Arrange: declare siblings and owner before the owned window and spy state.
    ScopedHiddenWindow sibling_below{0, 0, 32, 32};
    ScopedHiddenWindow sibling_above{40, 0, 32, 32};
    ScopedHiddenWindow owner{80, 0, 32, 32};
    std::vector<PosEvent> log;
    log.reserve(64);
    PosSpyState spy{};
    spy.event_log = &log;
    ScopedHiddenWindow win{120, 120, 420, 320, WS_EX_APPWINDOW};
    REQUIRE(sibling_below.hwnd() != nullptr);
    REQUIRE(sibling_above.hwnd() != nullptr);
    REQUIRE(owner.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);
    CHECK(::IsWindowVisible(sibling_below.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(sibling_above.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(owner.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    ::SetWindowPos(owner.hwnd(), sibling_above.hwnd(), 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    ::SetWindowPos(sibling_below.hwnd(), owner.hwnd(), 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    REQUIRE(is_strictly_below(owner.hwnd(), sibling_above.hwnd()) &&
            is_strictly_below(sibling_below.hwnd(), owner.hwnd()));

    WindowLayerManager mgr{win.hwnd(), false, [&]() { return owner.hwnd(); }};
    ScopedPosSpyBinding binding{win.hwnd(), &spy, &mgr};

    // Step 1: enter AlwaysOnTop first so transitioning to DesktopPinned must drop WS_EX_TOPMOST.
    REQUIRE(mgr.apply_mode(LayerMode::AlwaysOnTop));
    CHECK((get_ex_style(win.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOPMOST)) != 0);

    // Step 2: transition AlwaysOnTop -> DesktopPinned and audit every Z-order SetWindowPos call.
    constexpr UINT kNoMoveSizeNoAct = static_cast<UINT>(SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    constexpr UINT kVetoMask = static_cast<UINT>(SWP_NOZORDER | SWP_NOOWNERZORDER);

    log.clear();
    spy.clamped_during_transition = 0;
    spy.in_transition = true;
    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
    spy.in_transition = false;

    int demote_idx = -1;
    int bottom_idx = -1;
    int z_event_count = 0;
    HWND last_z_insert = nullptr;
    for (std::size_t i = 0; i < log.size(); ++i) {
        const PosEvent& e = log[i];
        if ((e.in_flags & static_cast<UINT>(SWP_NOZORDER)) == 0) {
            ++z_event_count;
            last_z_insert = e.in_insert;
            CHECK((e.in_flags & static_cast<UINT>(SWP_NOOWNERZORDER)) != 0);
            CHECK_EQ(e.in_flags & kNoMoveSizeNoAct, kNoMoveSizeNoAct);
            CHECK(!e.mutated);
            // Win32 translates pseudo-handle HWND_NOTOPMOST before dispatching
            // WM_WINDOWPOSCHANGING, so the demotion step arrives as a non-HWND_BOTTOM
            // Z-order event without SWP_FRAMECHANGED strictly before HWND_BOTTOM.
            if (e.in_insert != HWND_BOTTOM &&
                (e.in_flags & static_cast<UINT>(SWP_FRAMECHANGED)) == 0 && demote_idx < 0) {
                demote_idx = static_cast<int>(i);
            }
            if (e.in_insert == HWND_BOTTOM && bottom_idx < 0) {
                bottom_idx = static_cast<int>(i);
            }
        }
    }
    CHECK(z_event_count >= 2);
    CHECK(demote_idx >= 0);
    CHECK(bottom_idx > demote_idx);
    CHECK(last_z_insert == HWND_BOTTOM);
    CHECK_EQ(spy.clamped_during_transition, 0);

    const LONG_PTR pinned_ex = get_ex_style(win.hwnd());
    CHECK((pinned_ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) != 0);
    CHECK((pinned_ex & static_cast<LONG_PTR>(WS_EX_APPWINDOW)) == 0);
    CHECK((pinned_ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) == 0);
    CHECK(get_owner(win.hwnd()) == owner.hwnd());
    CHECK(is_strictly_below(owner.hwnd(), sibling_above.hwnd()));
    CHECK(is_strictly_below(sibling_below.hwnd(), owner.hwnd()));

    // Step 3: pure move passes through untouched and moves the window rect.
    log.clear();
    spy.calls = 0;
    spy.last_mutated = false;
    spy.last_flags = 0;
    ::SetWindowPos(win.hwnd(), nullptr, 145, 135, 0, 0,
                   SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(spy.calls > 0);
    CHECK(!spy.last_mutated);
    CHECK((spy.last_flags & static_cast<UINT>(SWP_NOZORDER)) != 0);
    RECT moved_rect{};
    REQUIRE(::GetWindowRect(win.hwnd(), &moved_rect) != FALSE);
    CHECK_EQ(moved_rect.left, static_cast<LONG>(145));
    CHECK_EQ(moved_rect.top, static_cast<LONG>(135));

    // Step 4: combined move+resize+raise attempts are vetoed while preserving geometry.
    auto assert_live_veto = [&](HWND target_insert, int x, int y, int w, int h, UINT flags) {
        log.clear();
        spy.calls = 0;
        spy.last_mutated = false;
        spy.last_vetoed = false;
        spy.last_flags = 0;
        spy.last_insert_after = nullptr;
        ::SetWindowPos(win.hwnd(), target_insert, x, y, w, h, flags);
        CHECK(spy.calls > 0);
        CHECK(spy.last_vetoed);
        CHECK_EQ(spy.last_flags & kVetoMask, kVetoMask);
        // handle_window_pos_changing must preserve whatever hwndInsertAfter Win32 passed in
        // without rewriting it to HWND_BOTTOM.
        REQUIRE(!log.empty());
        const PosEvent& last_ev = log.back();
        CHECK(last_ev.out_insert == last_ev.in_insert);
        CHECK(last_ev.out_insert != HWND_BOTTOM);
    };
    assert_live_veto(HWND_TOP, 170, 150, 460, 340, SWP_NOACTIVATE);
    assert_live_veto(sibling_above.hwnd(), 175, 155, 460, 340, SWP_NOACTIVATE);
    assert_live_veto(HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    RECT final_rect{};
    REQUIRE(::GetWindowRect(win.hwnd(), &final_rect) != FALSE);
    CHECK_EQ(final_rect.left, static_cast<LONG>(175));
    CHECK_EQ(final_rect.top, static_cast<LONG>(155));
    CHECK_EQ(final_rect.right, static_cast<LONG>(635));
    CHECK_EQ(final_rect.bottom, static_cast<LONG>(495));
    CHECK((get_ex_style(win.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOPMOST)) == 0);
    CHECK(is_strictly_below(win.hwnd(), sibling_above.hwnd()));

    // Step 5: returning to Normal lifts the Z-order veto.
    REQUIRE(mgr.apply_mode(LayerMode::Normal));
    log.clear();
    spy.calls = 0;
    spy.last_mutated = false;
    spy.last_flags = 0;
    ::SetWindowPos(win.hwnd(), HWND_TOP, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(spy.calls > 0);
    CHECK(!spy.last_mutated);
    CHECK((spy.last_flags & static_cast<UINT>(SWP_NOZORDER)) == 0);
    CHECK(::IsWindowVisible(sibling_below.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(sibling_above.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(owner.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}

TEST(WindowLayerManager, FailedRestartRecovery_ApplyModeReattachesStripsTopmostAndRepeatIsNoOp) {
    using pin_notes::core::LayerMode;
    using pin_notes::platform::WindowLayerManager;

    // Arrange: declare mock owners and spy state before the owned window.
    ScopedHiddenWindow owner1{0, 0, 32, 32};
    ScopedHiddenWindow owner2{40, 0, 32, 32};
    std::vector<PosEvent> log;
    log.reserve(64);
    PosSpyState spy{};
    spy.event_log = &log;
    ScopedHiddenWindow win{120, 120, 420, 320};
    REQUIRE(owner1.hwnd() != nullptr);
    REQUIRE(owner2.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);
    CHECK(::IsWindowVisible(owner1.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(owner2.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    HWND next_owner = owner1.hwnd();
    int resolve_calls = 0;
    WindowLayerManager mgr{win.hwnd(), false, [&]() -> HWND {
        ++resolve_calls;
        return next_owner;
    }};
    ScopedPosSpyBinding binding{win.hwnd(), &spy, &mgr};

    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
    REQUIRE(mgr.desktop_attached());

    // Step 1: failed Explorer restart leaves requested_layer DesktopPinned but detaches.
    next_owner = nullptr;
    CHECK(!mgr.on_explorer_restarted());
    CHECK_EQ(mgr.requested_layer(), LayerMode::DesktopPinned);
    CHECK(!mgr.desktop_attached());
    CHECK(!mgr.should_clamp_to_bottom());

    // Step 2: while half-detached, external HWND_TOPMOST promotion is allowed through.
    log.clear();
    spy.calls = 0;
    spy.last_mutated = false;
    spy.last_flags = 0;
    ::SetWindowPos(win.hwnd(), HWND_TOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(spy.calls > 0);
    CHECK(!spy.last_mutated);
    CHECK((spy.last_flags & static_cast<UINT>(SWP_NOZORDER)) == 0);
    CHECK((get_ex_style(win.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOPMOST)) != 0);

    // Step 3: apply_mode(DesktopPinned) must re-attach, swap owner, and strip WS_EX_TOPMOST.
    next_owner = owner2.hwnd();
    log.clear();
    spy.clamped_during_transition = 0;
    spy.in_transition = true;
    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
    spy.in_transition = false;

    int demote_idx = -1;
    int bottom_idx = -1;
    int z_event_count = 0;
    for (std::size_t i = 0; i < log.size(); ++i) {
        const PosEvent& e = log[i];
        if ((e.in_flags & static_cast<UINT>(SWP_NOZORDER)) == 0) {
            ++z_event_count;
            CHECK((e.in_flags & static_cast<UINT>(SWP_NOOWNERZORDER)) != 0);
            CHECK(!e.mutated);
            if (e.in_insert != HWND_BOTTOM &&
                (e.in_flags & static_cast<UINT>(SWP_FRAMECHANGED)) == 0 && demote_idx < 0) {
                demote_idx = static_cast<int>(i);
            }
            if (e.in_insert == HWND_BOTTOM && bottom_idx < 0) {
                bottom_idx = static_cast<int>(i);
            }
        }
    }
    CHECK(z_event_count >= 2);
    CHECK_EQ(spy.clamped_during_transition, 0);
    CHECK(demote_idx >= 0);
    CHECK(bottom_idx > demote_idx);

    const LONG_PTR recovered_ex = get_ex_style(win.hwnd());
    CHECK((recovered_ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) == 0);
    CHECK((recovered_ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) != 0);
    CHECK(get_owner(win.hwnd()) == owner2.hwnd());
    CHECK(mgr.should_clamp_to_bottom());

    // Step 4: repeating apply_mode(DesktopPinned) while attached is a strict no-op.
    const int calls_before = resolve_calls;
    log.clear();
    CHECK(mgr.apply_mode(LayerMode::DesktopPinned));
    CHECK_EQ(resolve_calls, calls_before);
    CHECK(log.empty());

    // Step 5: raise veto and pure-move passthrough are active; Normal clears owner and toolwindow.
    constexpr UINT kVetoMask = static_cast<UINT>(SWP_NOZORDER | SWP_NOOWNERZORDER);
    log.clear();
    spy.calls = 0;
    spy.last_mutated = false;
    spy.last_vetoed = false;
    spy.last_flags = 0;
    ::SetWindowPos(win.hwnd(), HWND_TOP, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(spy.calls > 0);
    CHECK(spy.last_vetoed);
    CHECK_EQ(spy.last_flags & kVetoMask, kVetoMask);

    log.clear();
    spy.calls = 0;
    spy.last_mutated = false;
    spy.last_flags = 0;
    ::SetWindowPos(win.hwnd(), nullptr, 152, 148, 0, 0,
                   SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(spy.calls > 0);
    CHECK(!spy.last_mutated);
    CHECK((spy.last_flags & static_cast<UINT>(SWP_NOZORDER)) != 0);

    REQUIRE(mgr.apply_mode(LayerMode::Normal));
    CHECK(get_owner(win.hwnd()) == nullptr);
    CHECK((get_ex_style(win.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
    CHECK(::IsWindowVisible(owner1.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(owner2.hwnd()) == FALSE);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}

TEST(WindowLayerManager, DesktopPinned_OwnerZOrderUnperturbedAcrossRaiseAndMoveStorm) {
    using pin_notes::core::LayerMode;
    using pin_notes::platform::WindowLayerManager;

    // Warm up class registration before snapshotting USER object count.
    {
        ScopedHiddenWindow warmup{0, 0, 32, 32};
        REQUIRE(warmup.hwnd() != nullptr);
    }
    const DWORD baseline_user_objs = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);

    {
        // Declare sentinel_above and owner before the owned window for safe reverse destruction.
        ScopedHiddenWindow sentinel_above{0, 0, 32, 32};
        ScopedHiddenWindow owner{40, 0, 32, 32};
        PosSpyState spy{};
        ScopedHiddenWindow win{120, 120, 420, 320};
        REQUIRE(sentinel_above.hwnd() != nullptr);
        REQUIRE(owner.hwnd() != nullptr);
        REQUIRE(win.hwnd() != nullptr);
        CHECK(::IsWindowVisible(sentinel_above.hwnd()) == FALSE);
        CHECK(::IsWindowVisible(owner.hwnd()) == FALSE);
        CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

        WindowLayerManager mgr{win.hwnd(), false, [&]() { return owner.hwnd(); }};
        ScopedPosSpyBinding binding{win.hwnd(), &spy, &mgr};

        ::SetWindowPos(owner.hwnd(), sentinel_above.hwnd(), 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        REQUIRE(is_strictly_below(owner.hwnd(), sentinel_above.hwnd()));

        REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
        CHECK(is_strictly_below(owner.hwnd(), sentinel_above.hwnd()));

        std::mt19937_64 rng(0x5243314153544F52ULL);
        int prev_x = 120;
        int prev_y = 120;

        for (int i = 0; i < 500; ++i) {
            if (i > 0 && i % 50 == 0) {
                spy.saw_bottom_with_noownerzorder = false;
                spy.clamped_during_transition = 0;
                spy.in_transition = true;
                REQUIRE(mgr.on_explorer_restarted());
                spy.in_transition = false;
                CHECK_EQ(spy.clamped_during_transition, 0);
                CHECK(spy.saw_bottom_with_noownerzorder);
                CHECK(is_strictly_below(owner.hwnd(), sentinel_above.hwnd()));
                continue;
            }

            const std::uint64_t roll = rng() % 100u;
            spy.calls = 0;
            spy.last_mutated = false;
            spy.last_vetoed = false;
            spy.last_flags = 0;

            if (roll < 60u) {
                int x = 100 + static_cast<int>(rng() % 300u);
                int y = 100 + static_cast<int>(rng() % 200u);
                if (x == prev_x && y == prev_y) {
                    x = (x == 100) ? 101 : 100;
                }
                prev_x = x;
                prev_y = y;
                ::SetWindowPos(win.hwnd(), nullptr, x, y, 0, 0,
                               SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
                CHECK(spy.calls > 0);
                CHECK(!spy.last_mutated);
                CHECK((spy.last_flags & static_cast<UINT>(SWP_NOZORDER)) != 0);
            } else if (roll < 75u) {
                // Keep SWP_NOZORDER clear so handle_window_pos_changing must veto HWND_TOP;
                // include SWP_NOOWNERZORDER because Win32's ZOrderByOwner runs from caller flags
                // before WM_WINDOWPOSCHANGING on same-thread mock owners.
                ::SetWindowPos(win.hwnd(), HWND_TOP, 0, 0, 0, 0,
                               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                CHECK(spy.calls > 0);
                CHECK(spy.last_vetoed);
                CHECK(is_strictly_below(owner.hwnd(), sentinel_above.hwnd()));
                CHECK(is_strictly_below(win.hwnd(), sentinel_above.hwnd()));
            } else if (roll < 90u) {
                ::SetWindowPos(win.hwnd(), HWND_TOPMOST, 0, 0, 0, 0,
                               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                CHECK(spy.calls > 0);
                CHECK(spy.last_vetoed);
                CHECK((get_ex_style(win.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOPMOST)) == 0);
                CHECK((get_ex_style(owner.hwnd()) & static_cast<LONG_PTR>(WS_EX_TOPMOST)) == 0);
                CHECK(is_strictly_below(owner.hwnd(), sentinel_above.hwnd()));
                CHECK(is_strictly_below(win.hwnd(), sentinel_above.hwnd()));
            } else {
                ::SetWindowPos(win.hwnd(), HWND_BOTTOM, 0, 0, 0, 0,
                               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                CHECK(spy.calls > 0);
                CHECK(!spy.last_mutated);
                CHECK(is_strictly_below(owner.hwnd(), sentinel_above.hwnd()));
                CHECK(is_strictly_below(win.hwnd(), sentinel_above.hwnd()));
            }
        }

        CHECK(::IsWindowVisible(sentinel_above.hwnd()) == FALSE);
        CHECK(::IsWindowVisible(owner.hwnd()) == FALSE);
        CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
    }

    const DWORD after_user_objs = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);
    CHECK_EQ(after_user_objs, baseline_user_objs);
}
