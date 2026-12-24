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

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <random>
#include <utility>
#include <vector>

namespace {

using pin_notes::core::LayerMode;
using pin_notes::platform::WindowLayerManager;

constexpr wchar_t kAuditClassName[] = L"PinNotesPolishAWlmStressAuditClass";
constexpr std::uint64_t kPathAChurnSeed = 0x5243315041544841ULL;
constexpr std::size_t kChurnStepCount = 500u;

struct ZOrderEvent {
    HWND insert_after = nullptr;
    UINT flags = 0u;
};

struct LayerPosAuditState {
    WindowLayerManager* mgr = nullptr;
    int frame_changed_count = 0;
    int swp_show_or_hide_count = 0;
    int style_changing_count = 0;
    int pos_changing_count = 0;
    int clamped_during_transition = 0;
    bool in_transition = false;
    bool record_zorder = false;
    std::vector<ZOrderEvent> zorder_log{};

    void reset() noexcept {
        frame_changed_count = 0;
        swp_show_or_hide_count = 0;
        style_changing_count = 0;
        pos_changing_count = 0;
        clamped_during_transition = 0;
        zorder_log.clear();
    }
};

LRESULT CALLBACK audit_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) noexcept {
    auto* st = reinterpret_cast<LayerPosAuditState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (st != nullptr) {
        if (msg == WM_WINDOWPOSCHANGING && lparam != 0) {
            auto* pos = reinterpret_cast<WINDOWPOS*>(lparam);
            const UINT in_flags = pos->flags;
            const HWND in_insert = pos->hwndInsertAfter;
            if ((in_flags & static_cast<UINT>(SWP_FRAMECHANGED)) != 0u) {
                ++st->frame_changed_count;
            }
            if ((in_flags & static_cast<UINT>(SWP_SHOWWINDOW | SWP_HIDEWINDOW)) != 0u) {
                ++st->swp_show_or_hide_count;
            }
            ++st->pos_changing_count;
            if (st->record_zorder && (in_flags & static_cast<UINT>(SWP_NOZORDER)) == 0u) {
                st->zorder_log.push_back(ZOrderEvent{in_insert, in_flags});
            }
            if (st->mgr != nullptr) {
                st->mgr->handle_window_pos_changing(pos);
            }
            if (st->in_transition &&
                (pos->flags != in_flags || pos->hwndInsertAfter != in_insert)) {
                ++st->clamped_during_transition;
            }
            return 0;
        }
        if (msg == WM_STYLECHANGING) {
            ++st->style_changing_count;
        }
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

ATOM ensure_audit_class() noexcept {
    static const ATOM atom = []() noexcept -> ATOM {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &audit_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = kAuditClassName;
        return ::RegisterClassExW(&wc);
    }();
    return atom;
}

class ScopedAuditWindow {
public:
    explicit ScopedAuditWindow(DWORD ex_style = 0) noexcept {
        if (ensure_audit_class() == 0) {
            return;
        }
        hwnd_ = ::CreateWindowExW(ex_style, kAuditClassName, L"", WS_POPUP, 80, 80, 320, 240,
                                  nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
    }

    ~ScopedAuditWindow() noexcept {
        if (hwnd_ != nullptr) {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            ::DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
    }

    ScopedAuditWindow(const ScopedAuditWindow&) = delete;
    ScopedAuditWindow& operator=(const ScopedAuditWindow&) = delete;
    ScopedAuditWindow(ScopedAuditWindow&&) = delete;
    ScopedAuditWindow& operator=(ScopedAuditWindow&&) = delete;

    HWND hwnd() const noexcept { return hwnd_; }

private:
    HWND hwnd_ = nullptr;
};

class ScopedAuditBinding {
public:
    ScopedAuditBinding(HWND hwnd, LayerPosAuditState* state) noexcept : hwnd_(hwnd) {
        if (hwnd_ != nullptr) {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        }
    }

    ~ScopedAuditBinding() noexcept {
        if (hwnd_ != nullptr) {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
        }
    }

    ScopedAuditBinding(const ScopedAuditBinding&) = delete;
    ScopedAuditBinding& operator=(const ScopedAuditBinding&) = delete;
    ScopedAuditBinding(ScopedAuditBinding&&) = delete;
    ScopedAuditBinding& operator=(ScopedAuditBinding&&) = delete;

private:
    HWND hwnd_ = nullptr;
};

std::uint8_t encode_layer_state(const WindowLayerManager& mgr) noexcept {
    return static_cast<std::uint8_t>(
        (static_cast<unsigned>(mgr.requested_layer()) & 0x03u) |
        (mgr.desktop_attached() ? 0x04u : 0x00u) |
        (mgr.should_clamp_to_bottom() ? 0x08u : 0x00u) |
        (mgr.visible() ? 0x10u : 0x00u));
}

struct ChurnPassResult {
    bool window_created = false;
    bool ever_visible = false;
    bool saw_attached = false;
    bool saw_detached = false;
    int frame_changed_count = 0;
    int swp_show_or_hide_count = 0;
    int clamped_during_transition = 0;
    std::vector<std::uint8_t> transcript{};
};

ChurnPassResult run_seeded_path_a_pass(HWND owner_a, HWND owner_b) {
    ChurnPassResult result{};
    ScopedAuditWindow win{WS_EX_APPWINDOW};
    if (win.hwnd() == nullptr) {
        return result;
    }
    result.window_created = true;
    result.transcript.reserve(kChurnStepCount);

    HWND active_owner = owner_a;
    LayerPosAuditState audit{};
    WindowLayerManager mgr{win.hwnd(), false, [&]() { return active_owner; }};
    audit.mgr = &mgr;
    ScopedAuditBinding binding{win.hwnd(), &audit};

    std::mt19937_64 rng{kPathAChurnSeed};
    for (std::size_t step = 0u; step < kChurnStepCount; ++step) {
        const std::uint64_t op = rng() % 6u;
        audit.in_transition = true;
        switch (op) {
            case 0u:
                (void)mgr.apply_mode(LayerMode::Normal);
                break;
            case 1u:
                (void)mgr.apply_mode(LayerMode::AlwaysOnTop);
                break;
            case 2u:
                (void)mgr.apply_mode(LayerMode::DesktopPinned);
                break;
            case 3u:
                (void)mgr.cycle_mode();
                break;
            case 4u: {
                const std::uint64_t owner_choice = rng() % 3u;
                if (owner_choice == 0u) {
                    active_owner = owner_a;
                } else if (owner_choice == 1u) {
                    active_owner = owner_b;
                } else {
                    active_owner = nullptr;
                }
                (void)mgr.on_explorer_restarted();
                break;
            }
            case 5u:
                mgr.set_visible((rng() & 1u) != 0u);
                break;
            default:
                break;
        }
        audit.in_transition = false;

        if (::IsWindowVisible(win.hwnd()) != FALSE) {
            result.ever_visible = true;
        }
        if (mgr.desktop_attached()) {
            result.saw_attached = true;
        } else {
            result.saw_detached = true;
        }
        result.transcript.push_back(encode_layer_state(mgr));
    }

    result.frame_changed_count = audit.frame_changed_count;
    result.swp_show_or_hide_count = audit.swp_show_or_hide_count;
    result.clamped_during_transition = audit.clamped_during_transition;
    return result;
}

}  // namespace

TEST(SlicePolishA_WindowLayerManager,
     DetachTopmostThenSameAndSwappedOwnerRestarts_ZeroStyleChurnAndDemotesBeforeBottom) {
    // Declare mock owners before target window for clean reverse RAII destruction.
    ScopedAuditWindow owner1{};
    ScopedAuditWindow owner2{};
    ScopedAuditWindow win{WS_EX_APPWINDOW};
    REQUIRE(owner1.hwnd() != nullptr);
    REQUIRE(owner2.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(owner1.hwnd() != owner2.hwnd());

    HWND active_owner = owner1.hwnd();
    LayerPosAuditState audit{};
    WindowLayerManager mgr{win.hwnd(), true, [&]() { return active_owner; }};
    audit.mgr = &mgr;
    ScopedAuditBinding binding{win.hwnd(), &audit};

    // Step 1: Attach DesktopPinned to owner1.
    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
    CHECK(mgr.desktop_attached());
    CHECK(mgr.should_clamp_to_bottom());
    CHECK_EQ(mgr.requested_layer(), LayerMode::DesktopPinned);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) ==
          owner1.hwnd());

    // Step 2: Simulate Explorer teardown (resolver returns nullptr).
    active_owner = nullptr;
    CHECK(!mgr.on_explorer_restarted());
    CHECK(!mgr.desktop_attached());
    CHECK(!mgr.should_clamp_to_bottom());
    CHECK_EQ(mgr.requested_layer(), LayerMode::DesktopPinned);

    // Step 3: While detached, externally promote HWND to topmost.
    ::SetWindowPos(win.hwnd(), HWND_TOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    REQUIRE((::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE) &
             static_cast<LONG_PTR>(WS_EX_TOPMOST)) != 0);

    // Step 4: Restart with same owner1 (owner_changed == false && ex_changed == false).
    audit.reset();
    audit.zorder_log.reserve(16u);
    audit.record_zorder = true;
    active_owner = owner1.hwnd();
    audit.in_transition = true;
    const bool same_owner_ok = mgr.on_explorer_restarted();
    audit.in_transition = false;
    audit.record_zorder = false;

    CHECK(same_owner_ok);
    CHECK(mgr.desktop_attached());
    CHECK(mgr.should_clamp_to_bottom());
    CHECK_EQ(audit.style_changing_count, 0);
    CHECK_EQ(audit.frame_changed_count, 0);
    CHECK_EQ(audit.swp_show_or_hide_count, 0);
    CHECK_EQ(audit.clamped_during_transition, 0);

    std::optional<std::size_t> demote_idx;
    std::optional<std::size_t> bottom_idx;
    for (std::size_t i = 0u; i < audit.zorder_log.size(); ++i) {
        const ZOrderEvent& ev = audit.zorder_log[i];
        const bool has_no_owner_zorder =
            (ev.flags & static_cast<UINT>(SWP_NOOWNERZORDER)) != 0u;
        if (!has_no_owner_zorder) {
            continue;
        }
        if (!demote_idx.has_value() && ev.insert_after != HWND_BOTTOM) {
            demote_idx = i;
        } else if (demote_idx.has_value() && !bottom_idx.has_value() &&
                   ev.insert_after == HWND_BOTTOM) {
            bottom_idx = i;
            break;
        }
    }
    CHECK(demote_idx.has_value());
    CHECK(bottom_idx.has_value());
    if (demote_idx.has_value() && bottom_idx.has_value()) {
        CHECK(*demote_idx < *bottom_idx);
    }

    const LONG_PTR step4_ex = ::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE);
    CHECK((step4_ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) == 0);
    CHECK((step4_ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) != 0);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) ==
          owner1.hwnd());
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    // Step 5: Restart with swapped owner2 (owner_changed == true && ex_changed == false).
    audit.reset();
    active_owner = owner2.hwnd();
    audit.in_transition = true;
    const bool swapped_owner_ok = mgr.on_explorer_restarted();
    audit.in_transition = false;

    CHECK(swapped_owner_ok);
    CHECK(mgr.desktop_attached());
    CHECK(mgr.should_clamp_to_bottom());
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) ==
          owner2.hwnd());
    CHECK_EQ(audit.style_changing_count, 0);
    CHECK_EQ(audit.frame_changed_count, 0);
    CHECK_EQ(audit.swp_show_or_hide_count, 0);
    CHECK_EQ(audit.clamped_during_transition, 0);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    // Step 6: Transition directly from DesktopPinned -> AlwaysOnTop.
    audit.reset();
    audit.in_transition = true;
    const bool to_topmost_ok = mgr.apply_mode(LayerMode::AlwaysOnTop);
    audit.in_transition = false;

    CHECK(to_topmost_ok);
    CHECK_EQ(mgr.requested_layer(), LayerMode::AlwaysOnTop);
    CHECK(!mgr.desktop_attached());
    CHECK(!mgr.should_clamp_to_bottom());
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) == nullptr);
    const LONG_PTR step6_ex = ::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE);
    CHECK((step6_ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
    CHECK((step6_ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) != 0);
    CHECK_EQ(audit.frame_changed_count, 0);
    CHECK_EQ(audit.swp_show_or_hide_count, 0);
    CHECK_EQ(audit.clamped_during_transition, 0);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}

TEST(SlicePolishA_WindowLayerManager,
     ExplorerRestartWithExternalExStyleDrift_RepairsToolwindowWithoutFrameChanged) {
    // Declare mock owner before target window for clean reverse RAII destruction.
    ScopedAuditWindow owner{};
    ScopedAuditWindow win{WS_EX_APPWINDOW};
    REQUIRE(owner.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);

    LayerPosAuditState audit{};
    WindowLayerManager mgr{win.hwnd(), true, [&]() { return owner.hwnd(); }};
    audit.mgr = &mgr;
    ScopedAuditBinding binding{win.hwnd(), &audit};

    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
    REQUIRE(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) ==
            owner.hwnd());

    // Externally drift GWL_EXSTYLE while preserving GWLP_HWNDPARENT == owner.
    const LONG_PTR old_ex = ::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE);
    const LONG_PTR drifted_ex =
        (old_ex & ~static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) | static_cast<LONG_PTR>(WS_EX_APPWINDOW);
    ::SetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE, drifted_ex);

    const LONG_PTR after_drift = ::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE);
    REQUIRE((after_drift & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
    REQUIRE((after_drift & static_cast<LONG_PTR>(WS_EX_APPWINDOW)) != 0);
    REQUIRE(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) ==
            owner.hwnd());

    audit.reset();
    audit.in_transition = true;
    const bool restarted = mgr.on_explorer_restarted();
    audit.in_transition = false;

    CHECK(restarted);
    CHECK(mgr.desktop_attached());
    CHECK(mgr.should_clamp_to_bottom());
    const LONG_PTR repaired_ex = ::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE);
    CHECK((repaired_ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) != 0);
    CHECK((repaired_ex & static_cast<LONG_PTR>(WS_EX_APPWINDOW)) == 0);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) ==
          owner.hwnd());
    CHECK_EQ(audit.frame_changed_count, 0);
    CHECK_EQ(audit.swp_show_or_hide_count, 0);
    CHECK_EQ(audit.clamped_during_transition, 0);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}

TEST(SlicePolishA_WindowLayerManager,
     SeededPathAChurnAndRepeatedUnchangedRestarts_DeterministicZeroLeak) {
    // Declare mock owners before any target window for clean reverse RAII destruction.
    ScopedAuditWindow owner_a{};
    ScopedAuditWindow owner_b{};
    REQUIRE(owner_a.hwnd() != nullptr);
    REQUIRE(owner_b.hwnd() != nullptr);
    REQUIRE(owner_a.hwnd() != owner_b.hwnd());

    // Phase A: 200 consecutive unchanged-owner Explorer restarts produce zero style/frame churn.
    {
        ScopedAuditWindow win{WS_EX_APPWINDOW};
        REQUIRE(win.hwnd() != nullptr);

        LayerPosAuditState audit{};
        WindowLayerManager mgr{win.hwnd(), true, [&]() { return owner_a.hwnd(); }};
        audit.mgr = &mgr;
        ScopedAuditBinding binding{win.hwnd(), &audit};

        REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
        audit.reset();
        int ok_count = 0;
        audit.in_transition = true;
        for (int i = 0; i < 200; ++i) {
            if (mgr.on_explorer_restarted()) {
                ++ok_count;
            }
        }
        audit.in_transition = false;

        CHECK_EQ(ok_count, 200);
        CHECK(mgr.desktop_attached());
        CHECK(mgr.should_clamp_to_bottom());
        CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) ==
              owner_a.hwnd());
        CHECK_EQ(audit.style_changing_count, 0);
        CHECK_EQ(audit.frame_changed_count, 0);
        CHECK_EQ(audit.swp_show_or_hide_count, 0);
        CHECK_EQ(audit.clamped_during_transition, 0);
        CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
    }

    // Phase B: Warmup, baseline USER/GDI sample, then two independent seeded 500-step passes.
    const ChurnPassResult warmup = run_seeded_path_a_pass(owner_a.hwnd(), owner_b.hwnd());
    REQUIRE(warmup.window_created);

    const HANDLE proc = ::GetCurrentProcess();
    const DWORD baseline_user = ::GetGuiResources(proc, GR_USEROBJECTS);
    const DWORD baseline_gdi = ::GetGuiResources(proc, GR_GDIOBJECTS);
    REQUIRE(baseline_user > 0u);

    const ChurnPassResult pass1 = run_seeded_path_a_pass(owner_a.hwnd(), owner_b.hwnd());
    REQUIRE(pass1.window_created);
    const ChurnPassResult pass2 = run_seeded_path_a_pass(owner_a.hwnd(), owner_b.hwnd());
    REQUIRE(pass2.window_created);

    const DWORD after_user = ::GetGuiResources(proc, GR_USEROBJECTS);
    const DWORD after_gdi = ::GetGuiResources(proc, GR_GDIOBJECTS);

    CHECK_EQ(pass1.transcript.size(), kChurnStepCount);
    CHECK_EQ(pass2.transcript.size(), kChurnStepCount);
    CHECK(pass1.transcript == pass2.transcript);
    CHECK(pass1.saw_attached);
    CHECK(pass1.saw_detached);

    CHECK_EQ(pass1.frame_changed_count, 0);
    CHECK_EQ(pass1.swp_show_or_hide_count, 0);
    CHECK_EQ(pass1.clamped_during_transition, 0);
    CHECK(!pass1.ever_visible);

    CHECK_EQ(pass2.frame_changed_count, 0);
    CHECK_EQ(pass2.swp_show_or_hide_count, 0);
    CHECK_EQ(pass2.clamped_during_transition, 0);
    CHECK(!pass2.ever_visible);

    CHECK(after_user <= baseline_user);
    CHECK(after_gdi <= baseline_gdi);
}

TEST(SlicePolishA_WindowLayerManager,
     PathATaskbarTabOrderingUnchangedRestartAndToolwindowRollback) {
    enum class EventKind {
        DeleteTab,
        AddTab,
        SwpBottom,
        SwpStandard,
    };

    struct OrderedEvent {
        EventKind kind{};
        HWND hwnd = nullptr;
        LONG_PTR ex_style = 0;
        HWND owner = nullptr;
    };

    ScopedAuditWindow owner1{};
    ScopedAuditWindow owner2{};
    ScopedAuditWindow win{WS_EX_APPWINDOW};
    REQUIRE(owner1.hwnd() != nullptr);
    REQUIRE(owner2.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);

    std::vector<OrderedEvent> events;
    HWND active_owner = owner1.hwnd();
    bool simulated_visible = true;
    std::function<void()> on_delete_tab_hook{};

    LayerPosAuditState audit{};
    WindowLayerManager mgr{
        win.hwnd(),
        true,
        [&]() { return active_owner; },
        [&](HWND h, bool add_tab) {
            events.push_back(OrderedEvent{
                add_tab ? EventKind::AddTab : EventKind::DeleteTab,
                h,
                ::GetWindowLongPtrW(h, GWL_EXSTYLE),
                reinterpret_cast<HWND>(::GetWindowLongPtrW(h, GWLP_HWNDPARENT)),
            });
            if (!add_tab && on_delete_tab_hook) {
                auto hook = std::move(on_delete_tab_hook);
                on_delete_tab_hook = nullptr;
                hook();
            }
        },
        [&](HWND) { return simulated_visible; },
    };
    audit.mgr = &mgr;
    ScopedAuditBinding binding{win.hwnd(), &audit};

    auto record_zorder_to_events = [&]() {
        for (const ZOrderEvent& ev : audit.zorder_log) {
            if ((ev.flags & static_cast<UINT>(SWP_NOZORDER)) != 0u) {
                continue;
            }
            if (ev.insert_after == HWND_BOTTOM) {
                events.push_back(OrderedEvent{EventKind::SwpBottom, win.hwnd(), 0, nullptr});
            } else if (ev.insert_after == HWND_TOPMOST || ev.insert_after == HWND_NOTOPMOST) {
                events.push_back(OrderedEvent{EventKind::SwpStandard, win.hwnd(), 0, nullptr});
            }
        }
    };

    // (a) Normal -> DesktopPinned invokes DeleteTab strictly before SetWindowPos(HWND_BOTTOM).
    events.clear();
    audit.reset();
    audit.record_zorder = true;
    audit.in_transition = true;
    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
    audit.in_transition = false;
    audit.record_zorder = false;
    record_zorder_to_events();

    CHECK_EQ(audit.frame_changed_count, 0);
    CHECK_EQ(audit.swp_show_or_hide_count, 0);
    REQUIRE(events.size() >= 2u);
    CHECK_EQ(events[0].kind, EventKind::DeleteTab);
    CHECK(events[0].hwnd == win.hwnd());
    // DeleteTab runs BEFORE GWLP_HWNDPARENT/WS_EX_TOOLWINDOW mutation and BEFORE HWND_BOTTOM.
    CHECK((events[0].ex_style & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);
    CHECK_EQ(events[1].kind, EventKind::SwpBottom);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    // (b) on_explorer_restarted() with unchanged owner & ex-style still re-invokes DeleteTab
    //     while emitting zero WM_STYLECHANGING / SWP_FRAMECHANGED.
    events.clear();
    audit.reset();
    audit.record_zorder = true;
    audit.in_transition = true;
    REQUIRE(mgr.on_explorer_restarted());
    audit.in_transition = false;
    audit.record_zorder = false;
    record_zorder_to_events();

    CHECK_EQ(audit.style_changing_count, 0);
    CHECK_EQ(audit.frame_changed_count, 0);
    REQUIRE(events.size() >= 2u);
    CHECK_EQ(events[0].kind, EventKind::DeleteTab);
    CHECK_EQ(events[1].kind, EventKind::SwpBottom);

    // (c) DesktopPinned -> Normal invokes AddTab ONLY AFTER clearing owner & WS_EX_TOOLWINDOW.
    events.clear();
    audit.reset();
    REQUIRE(mgr.apply_mode(LayerMode::Normal));
    REQUIRE(events.size() == std::size_t{1});
    CHECK_EQ(events[0].kind, EventKind::AddTab);
    CHECK(events[0].owner == nullptr);
    CHECK((events[0].ex_style & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);

    // Redundant Normal -> Normal emits zero taskbar updates.
    events.clear();
    REQUIRE(mgr.apply_mode(LayerMode::Normal));
    CHECK(events.empty());

    // (d) DesktopPinned -> AlwaysOnTop invokes AddTab after clearing owner & WS_EX_TOOLWINDOW.
    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
    events.clear();
    REQUIRE(mgr.apply_mode(LayerMode::AlwaysOnTop));
    REQUIRE(events.size() == std::size_t{1});
    CHECK_EQ(events[0].kind, EventKind::AddTab);
    CHECK(events[0].owner == nullptr);
    CHECK((events[0].ex_style & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0);

    // (e) Failed GWLP_HWNDPARENT rollback:
    //     Case 1: Normal HWND (no WS_EX_TOOLWINDOW) -> DeleteTab followed by rollback AddTab.
    REQUIRE(mgr.apply_mode(LayerMode::Normal));
    {
        ScopedAuditWindow ephemeral_owner{};
        REQUIRE(ephemeral_owner.hwnd() != nullptr);
        HWND raw_ephemeral = ephemeral_owner.hwnd();
        active_owner = raw_ephemeral;
        events.clear();
        on_delete_tab_hook = [&]() { ::DestroyWindow(raw_ephemeral); };
        const bool ok = mgr.apply_mode(LayerMode::DesktopPinned);
        CHECK(!ok);
        CHECK(!mgr.desktop_attached());
        REQUIRE(events.size() == std::size_t{2});
        CHECK_EQ(events[0].kind, EventKind::DeleteTab);
        CHECK_EQ(events[1].kind, EventKind::AddTab);
    }

    //     Case 2: Already-WS_EX_TOOLWINDOW HWND (e.g. Explorer restart with dying replacement owner)
    //             -> DeleteTab ONLY, NEVER a bogus rollback AddTab.
    active_owner = owner1.hwnd();
    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
    REQUIRE((::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE) &
             static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) != 0);
    {
        ScopedAuditWindow ephemeral_owner2{};
        REQUIRE(ephemeral_owner2.hwnd() != nullptr);
        HWND raw_ephemeral2 = ephemeral_owner2.hwnd();
        active_owner = raw_ephemeral2;
        events.clear();
        on_delete_tab_hook = [&]() { ::DestroyWindow(raw_ephemeral2); };
        const bool ok = mgr.on_explorer_restarted();
        CHECK(!ok);
        REQUIRE(events.size() == std::size_t{1});
        CHECK_EQ(events[0].kind, EventKind::DeleteTab);
    }

    // (f) Hidden predicate suppresses all taskbar callbacks.
    simulated_visible = false;
    active_owner = owner2.hwnd();
    events.clear();
    REQUIRE(mgr.apply_mode(LayerMode::Normal));
    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));
    REQUIRE(mgr.on_explorer_restarted());
    REQUIRE(mgr.apply_mode(LayerMode::AlwaysOnTop));
    CHECK(events.empty());
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}
