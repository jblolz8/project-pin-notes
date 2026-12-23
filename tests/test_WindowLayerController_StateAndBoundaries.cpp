#include "TestFramework.hpp"
#include "core/WindowLayerController.hpp"

#include <array>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace pin_notes::core;

TEST(WindowLayerController, ReentrantResolveDesktopOwner_SkipsStalePinAndPreservesNewMode) {
    // Sub-case A: apply_mode(DesktopPinned) while resolve_desktop_owner switches to AlwaysOnTop.
    {
        int resolve_calls = 0;
        int pin_calls = 0;
        int standard_calls = 0;
        std::vector<std::pair<LayerMode, bool>> standard_args;
        bool reenter_resolve = true;
        WindowLayerController* ctrl_ptr = nullptr;

        WindowLayerOps ops{};
        ops.resolve_desktop_owner = [&]() {
            ++resolve_calls;
            if (reenter_resolve) {
                reenter_resolve = false;
                CHECK(ctrl_ptr != nullptr);
                if (ctrl_ptr != nullptr) {
                    const bool inner_ok = ctrl_ptr->apply_mode(LayerMode::AlwaysOnTop);
                    CHECK_EQ(inner_ok, true);
                }
            }
            return true;
        };
        ops.apply_desktop_pinned = [&](bool) {
            ++pin_calls;
            return true;
        };
        ops.apply_standard_layer = [&](LayerMode cb_target, bool cb_visible) {
            ++standard_calls;
            standard_args.emplace_back(cb_target, cb_visible);
        };

        WindowLayerController ctrl{ops, true};
        ctrl_ptr = &ctrl;

        const bool ok = ctrl.apply_mode(LayerMode::DesktopPinned);
        CHECK(!reenter_resolve);
        CHECK_EQ(ok, false);
        CHECK_EQ(resolve_calls, 1);
        CHECK_EQ(pin_calls, 0);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::AlwaysOnTop);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());
        CHECK_EQ(standard_calls, 1);
        REQUIRE(standard_args.size() == std::size_t{1});
        CHECK_EQ(standard_args[0].first, LayerMode::AlwaysOnTop);
        CHECK_EQ(standard_args[0].second, true);

        // Repeat AlwaysOnTop -> strict idempotent no-op.
        CHECK_EQ(ctrl.apply_mode(LayerMode::AlwaysOnTop), true);
        CHECK_EQ(standard_calls, 1);
    }

    // Sub-case B: on_explorer_restarted() while resolve_desktop_owner switches to Normal.
    {
        int resolve_calls = 0;
        int pin_calls = 0;
        int standard_calls = 0;
        std::vector<std::pair<LayerMode, bool>> standard_args;
        bool reenter_resolve = false;
        WindowLayerController* ctrl_ptr = nullptr;

        WindowLayerOps ops{};
        ops.resolve_desktop_owner = [&]() {
            ++resolve_calls;
            if (reenter_resolve) {
                reenter_resolve = false;
                CHECK(ctrl_ptr != nullptr);
                if (ctrl_ptr != nullptr) {
                    const bool inner_ok = ctrl_ptr->apply_mode(LayerMode::Normal);
                    CHECK_EQ(inner_ok, true);
                }
            }
            return true;
        };
        ops.apply_desktop_pinned = [&](bool) {
            ++pin_calls;
            return true;
        };
        ops.apply_standard_layer = [&](LayerMode cb_target, bool cb_visible) {
            ++standard_calls;
            standard_args.emplace_back(cb_target, cb_visible);
        };

        WindowLayerController ctrl{ops, true};
        ctrl_ptr = &ctrl;

        REQUIRE(ctrl.apply_mode(LayerMode::DesktopPinned));
        CHECK_EQ(resolve_calls, 1);
        CHECK_EQ(pin_calls, 1);
        CHECK(ctrl.desktop_attached());
        CHECK(ctrl.should_clamp_to_bottom());

        reenter_resolve = true;
        const bool restarted = ctrl.on_explorer_restarted();
        CHECK(!reenter_resolve);
        CHECK_EQ(restarted, false);
        CHECK_EQ(resolve_calls, 2);
        CHECK_EQ(pin_calls, 1);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::Normal);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());
        CHECK_EQ(standard_calls, 1);
        REQUIRE(standard_args.size() == std::size_t{1});
        CHECK_EQ(standard_args[0].first, LayerMode::Normal);
        CHECK_EQ(standard_args[0].second, true);

        // Repeat Normal -> strict idempotent no-op.
        CHECK_EQ(ctrl.apply_mode(LayerMode::Normal), true);
        CHECK_EQ(standard_calls, 1);
    }
}

TEST(WindowLayerController, ReentrantAttachAndStandardCallbacks_PreserveFinalModeAndIdempotency) {
    // Case A: apply_desktop_pinned re-entrancy via apply_mode and on_explorer_restarted.
    {
        int resolve_calls = 0;
        int pin_calls = 0;
        int standard_calls = 0;
        std::vector<std::pair<LayerMode, bool>> standard_args;
        bool reenter_pin = false;
        LayerMode reenter_pin_target = LayerMode::Normal;
        bool observed_attached = true;
        bool observed_clamp = true;
        LayerMode observed_requested = LayerMode::Normal;
        WindowLayerController* ctrl_ptr = nullptr;

        WindowLayerOps ops{};
        ops.resolve_desktop_owner = [&]() {
            ++resolve_calls;
            return true;
        };
        ops.apply_desktop_pinned = [&](bool) {
            ++pin_calls;
            CHECK(ctrl_ptr != nullptr);
            if (ctrl_ptr != nullptr) {
                observed_attached = ctrl_ptr->desktop_attached();
                observed_clamp = ctrl_ptr->should_clamp_to_bottom();
                observed_requested = ctrl_ptr->requested_layer();
                if (reenter_pin) {
                    reenter_pin = false;
                    const bool inner_ok = ctrl_ptr->apply_mode(reenter_pin_target);
                    CHECK_EQ(inner_ok, true);
                }
            }
            return true;
        };
        ops.apply_standard_layer = [&](LayerMode cb_target, bool cb_visible) {
            ++standard_calls;
            standard_args.emplace_back(cb_target, cb_visible);
        };

        WindowLayerController ctrl{ops, true};
        ctrl_ptr = &ctrl;

        // A1: re-enter Normal during apply_mode(DesktopPinned).
        reenter_pin = true;
        reenter_pin_target = LayerMode::Normal;
        const bool outer_apply_ok = ctrl.apply_mode(LayerMode::DesktopPinned);
        CHECK(!reenter_pin);
        CHECK(!observed_attached);
        CHECK(!observed_clamp);
        CHECK_EQ(observed_requested, LayerMode::DesktopPinned);
        CHECK_EQ(outer_apply_ok, false);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::Normal);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());
        CHECK_EQ(standard_calls, 1);
        REQUIRE(standard_args.size() == std::size_t{1});
        CHECK_EQ(standard_args[0].first, LayerMode::Normal);
        CHECK_EQ(standard_args[0].second, true);

        CHECK_EQ(ctrl.apply_mode(LayerMode::Normal), true);
        CHECK_EQ(standard_calls, 1);

        // A2: re-attach cleanly, then re-enter AlwaysOnTop during on_explorer_restarted().
        REQUIRE(ctrl.apply_mode(LayerMode::DesktopPinned));
        CHECK(ctrl.desktop_attached());
        CHECK(ctrl.should_clamp_to_bottom());
        const int resolve_before_restart = resolve_calls;
        const int pin_before_restart = pin_calls;

        observed_attached = true;
        observed_clamp = true;
        observed_requested = LayerMode::Normal;
        reenter_pin = true;
        reenter_pin_target = LayerMode::AlwaysOnTop;
        const bool outer_restart_ok = ctrl.on_explorer_restarted();
        CHECK(!reenter_pin);
        CHECK(!observed_attached);
        CHECK(!observed_clamp);
        CHECK_EQ(observed_requested, LayerMode::DesktopPinned);
        CHECK_EQ(outer_restart_ok, false);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::AlwaysOnTop);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());
        CHECK_EQ(resolve_calls, resolve_before_restart + 1);
        CHECK_EQ(pin_calls, pin_before_restart + 1);
        CHECK_EQ(standard_calls, 2);
        REQUIRE(standard_args.size() == std::size_t{2});
        CHECK_EQ(standard_args[1].first, LayerMode::AlwaysOnTop);
        CHECK_EQ(standard_args[1].second, true);

        CHECK_EQ(ctrl.apply_mode(LayerMode::AlwaysOnTop), true);
        CHECK_EQ(standard_calls, 2);
        CHECK_EQ(ctrl.on_explorer_restarted(), false);
        CHECK_EQ(resolve_calls, resolve_before_restart + 1);
        CHECK_EQ(pin_calls, pin_before_restart + 1);
    }

    // Case B1: apply_standard_layer re-enters DesktopPinned (succeeds).
    {
        int resolve_calls = 0;
        int pin_calls = 0;
        int standard_calls = 0;
        bool reenter_standard = false;
        bool reentrant_ran = false;
        WindowLayerController* ctrl_ptr = nullptr;

        WindowLayerOps ops{};
        ops.resolve_desktop_owner = [&]() {
            ++resolve_calls;
            return true;
        };
        ops.apply_desktop_pinned = [&](bool) {
            ++pin_calls;
            return true;
        };
        ops.apply_standard_layer = [&](LayerMode, bool) {
            ++standard_calls;
            if (reenter_standard) {
                reenter_standard = false;
                reentrant_ran = true;
                CHECK(ctrl_ptr != nullptr);
                if (ctrl_ptr != nullptr) {
                    CHECK(!ctrl_ptr->should_clamp_to_bottom());
                    CHECK(!ctrl_ptr->desktop_attached());
                    CHECK_EQ(ctrl_ptr->requested_layer(), LayerMode::AlwaysOnTop);
                    CHECK_EQ(ctrl_ptr->apply_mode(LayerMode::DesktopPinned), true);
                }
            }
        };

        WindowLayerController ctrl{ops, true};
        ctrl_ptr = &ctrl;

        REQUIRE(ctrl.apply_mode(LayerMode::DesktopPinned));
        CHECK(ctrl.desktop_attached());
        CHECK(ctrl.should_clamp_to_bottom());

        reenter_standard = true;
        CHECK_EQ(ctrl.apply_mode(LayerMode::AlwaysOnTop), true);
        CHECK(reentrant_ran);
        CHECK_EQ(standard_calls, 1);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(ctrl.desktop_attached());
        CHECK(ctrl.should_clamp_to_bottom());

        const int resolve_after = resolve_calls;
        const int pin_after = pin_calls;
        CHECK_EQ(ctrl.apply_mode(LayerMode::DesktopPinned), true);
        CHECK_EQ(resolve_calls, resolve_after);
        CHECK_EQ(pin_calls, pin_after);

        // Follow-up AlwaysOnTop MUST invoke apply_standard_layer (no stale applied_layer_).
        CHECK_EQ(ctrl.apply_mode(LayerMode::AlwaysOnTop), true);
        CHECK_EQ(standard_calls, 2);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::AlwaysOnTop);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());
    }

    // Case B2: apply_standard_layer re-enters DesktopPinned (owner unavailable -> fails).
    {
        bool owner_available = false;
        int resolve_calls = 0;
        int pin_calls = 0;
        int standard_calls = 0;
        bool reenter_standard = true;
        bool reentrant_ran = false;
        WindowLayerController* ctrl_ptr = nullptr;

        WindowLayerOps ops{};
        ops.resolve_desktop_owner = [&]() {
            ++resolve_calls;
            return owner_available;
        };
        ops.apply_desktop_pinned = [&](bool) {
            ++pin_calls;
            return true;
        };
        ops.apply_standard_layer = [&](LayerMode, bool) {
            ++standard_calls;
            if (reenter_standard) {
                reenter_standard = false;
                reentrant_ran = true;
                CHECK(ctrl_ptr != nullptr);
                if (ctrl_ptr != nullptr) {
                    CHECK_EQ(ctrl_ptr->apply_mode(LayerMode::DesktopPinned), false);
                }
            }
        };

        WindowLayerController ctrl{ops, true};
        ctrl_ptr = &ctrl;

        CHECK_EQ(ctrl.apply_mode(LayerMode::Normal), true);
        CHECK(reentrant_ran);
        CHECK_EQ(standard_calls, 1);
        CHECK_EQ(resolve_calls, 1);
        CHECK_EQ(pin_calls, 0);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());

        owner_available = true;
        CHECK_EQ(ctrl.on_explorer_restarted(), true);
        CHECK_EQ(resolve_calls, 2);
        CHECK_EQ(pin_calls, 1);
        CHECK(ctrl.desktop_attached());
        CHECK(ctrl.should_clamp_to_bottom());
    }

    // Case B3: apply_standard_layer re-enters standard mode Normal while applying AlwaysOnTop.
    {
        int standard_calls = 0;
        std::vector<std::pair<LayerMode, bool>> standard_args;
        bool reenter_standard = true;
        bool reentrant_ran = false;
        WindowLayerController* ctrl_ptr = nullptr;

        WindowLayerOps ops{};
        ops.resolve_desktop_owner = []() { return true; };
        ops.apply_desktop_pinned = [](bool) { return true; };
        ops.apply_standard_layer = [&](LayerMode cb_target, bool cb_visible) {
            ++standard_calls;
            standard_args.emplace_back(cb_target, cb_visible);
            if (reenter_standard) {
                reenter_standard = false;
                reentrant_ran = true;
                CHECK(ctrl_ptr != nullptr);
                if (ctrl_ptr != nullptr) {
                    CHECK_EQ(ctrl_ptr->apply_mode(LayerMode::Normal), true);
                }
            }
        };

        WindowLayerController ctrl{ops, true};
        ctrl_ptr = &ctrl;

        CHECK_EQ(ctrl.apply_mode(LayerMode::AlwaysOnTop), true);
        CHECK(reentrant_ran);
        CHECK_EQ(standard_calls, 2);
        REQUIRE(standard_args.size() == std::size_t{2});
        CHECK_EQ(standard_args[0].first, LayerMode::AlwaysOnTop);
        CHECK_EQ(standard_args[1].first, LayerMode::Normal);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::Normal);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());

        // Repeat Normal -> no-op.
        CHECK_EQ(ctrl.apply_mode(LayerMode::Normal), true);
        CHECK_EQ(standard_calls, 2);

        // Follow-up AlwaysOnTop MUST invoke apply_standard_layer (outer did not overwrite cache).
        CHECK_EQ(ctrl.apply_mode(LayerMode::AlwaysOnTop), true);
        CHECK_EQ(standard_calls, 3);
        REQUIRE(standard_args.size() == std::size_t{3});
        CHECK_EQ(standard_args[2].first, LayerMode::AlwaysOnTop);
    }
}

TEST(WindowLayerController, CallbackExceptionAndFailedPin_LeavesNoStaleLockOrAppliedCache) {
    bool pin_succeeds = true;
    bool throw_on_resolve = false;
    bool throw_on_standard = false;
    int resolve_calls = 0;
    int pin_calls = 0;
    int standard_calls = 0;

    WindowLayerOps ops{};
    ops.resolve_desktop_owner = [&]() {
        ++resolve_calls;
        if (throw_on_resolve) {
            throw std::runtime_error("resolve_desktop_owner failed");
        }
        return true;
    };
    ops.apply_desktop_pinned = [&](bool) {
        ++pin_calls;
        return pin_succeeds;
    };
    ops.apply_standard_layer = [&](LayerMode, bool) {
        ++standard_calls;
        if (throw_on_standard) {
            throw std::runtime_error("apply_standard_layer failed");
        }
    };

    WindowLayerController ctrl{ops, true};

    // Step 1-2: Apply Normal, then attach DesktopPinned.
    CHECK_EQ(ctrl.apply_mode(LayerMode::Normal), true);
    CHECK_EQ(standard_calls, 1);

    REQUIRE(ctrl.apply_mode(LayerMode::DesktopPinned));
    CHECK(ctrl.desktop_attached());
    CHECK(ctrl.should_clamp_to_bottom());
    CHECK_EQ(resolve_calls, 1);
    CHECK_EQ(pin_calls, 1);

    // Step 3: Throwing apply_standard_layer leaves lock cleared and applied cache empty.
    throw_on_standard = true;
    bool caught_standard = false;
    try {
        (void)ctrl.apply_mode(LayerMode::Normal);
    } catch (const std::runtime_error&) {
        caught_standard = true;
    }
    CHECK(caught_standard);
    CHECK_EQ(ctrl.requested_layer(), LayerMode::Normal);
    CHECK(!ctrl.desktop_attached());
    CHECK(!ctrl.should_clamp_to_bottom());
    CHECK_EQ(standard_calls, 2);

    // Step 4: Retrying Normal MUST call apply_standard_layer; immediate repeat is a no-op.
    throw_on_standard = false;
    CHECK_EQ(ctrl.apply_mode(LayerMode::Normal), true);
    CHECK_EQ(standard_calls, 3);
    CHECK_EQ(ctrl.apply_mode(LayerMode::Normal), true);
    CHECK_EQ(standard_calls, 3);

    // Step 5-6: Failed pin preserves DesktopPinned intent; backing out to Normal calls callback once.
    pin_succeeds = false;
    CHECK_EQ(ctrl.apply_mode(LayerMode::DesktopPinned), false);
    CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
    CHECK(!ctrl.desktop_attached());
    CHECK(!ctrl.should_clamp_to_bottom());
    CHECK_EQ(resolve_calls, 2);
    CHECK_EQ(pin_calls, 2);

    CHECK_EQ(ctrl.apply_mode(LayerMode::Normal), true);
    CHECK_EQ(standard_calls, 4);
    CHECK_EQ(ctrl.apply_mode(LayerMode::Normal), true);
    CHECK_EQ(standard_calls, 4);

    // Step 7-8: Throwing resolve_desktop_owner preserves DesktopPinned intent; restart recovers.
    pin_succeeds = true;
    throw_on_resolve = true;
    bool caught_resolve = false;
    try {
        (void)ctrl.apply_mode(LayerMode::DesktopPinned);
    } catch (const std::runtime_error&) {
        caught_resolve = true;
    }
    CHECK(caught_resolve);
    CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
    CHECK(!ctrl.desktop_attached());
    CHECK(!ctrl.should_clamp_to_bottom());
    CHECK_EQ(resolve_calls, 3);
    CHECK_EQ(pin_calls, 2);

    throw_on_resolve = false;
    CHECK_EQ(ctrl.on_explorer_restarted(), true);
    CHECK(ctrl.desktop_attached());
    CHECK(ctrl.should_clamp_to_bottom());
    CHECK_EQ(resolve_calls, 4);
    CHECK_EQ(pin_calls, 3);

    CHECK_EQ(ctrl.apply_mode(LayerMode::DesktopPinned), true);
    CHECK_EQ(resolve_calls, 4);
    CHECK_EQ(pin_calls, 3);
}

TEST(WindowLayerController, TrayHideWhileDesktopPinned_ExplorerRestartUsesLiveVisibility) {
    bool owner_available = true;
    bool hide_during_resolve = false;
    int resolve_calls = 0;
    int pin_calls = 0;
    std::vector<bool> pin_visible_args;
    WindowLayerController* ctrl_ptr = nullptr;

    WindowLayerOps ops{};
    ops.resolve_desktop_owner = [&]() {
        ++resolve_calls;
        if (hide_during_resolve) {
            hide_during_resolve = false;
            CHECK(ctrl_ptr != nullptr);
            if (ctrl_ptr != nullptr) {
                ctrl_ptr->set_visible(false);
            }
        }
        return owner_available;
    };
    ops.apply_desktop_pinned = [&](bool cb_visible) {
        ++pin_calls;
        pin_visible_args.push_back(cb_visible);
        return true;
    };

    WindowLayerController ctrl{ops, true};
    ctrl_ptr = &ctrl;

    REQUIRE(ctrl.apply_mode(LayerMode::DesktopPinned));
    CHECK_EQ(resolve_calls, 1);
    CHECK_EQ(pin_calls, 1);
    REQUIRE(pin_visible_args.size() == std::size_t{1});
    CHECK_EQ(pin_visible_args[0], true);

    // Tray hide while attached: repeat DesktopPinned is a strict no-op.
    ctrl.set_visible(false);
    CHECK_EQ(ctrl.apply_mode(LayerMode::DesktopPinned), true);
    CHECK_EQ(resolve_calls, 1);
    CHECK_EQ(pin_calls, 1);
    CHECK(!ctrl.visible());
    CHECK(ctrl.desktop_attached());
    CHECK(ctrl.should_clamp_to_bottom());

    // Explorer restart while hidden passes false.
    CHECK_EQ(ctrl.on_explorer_restarted(), true);
    CHECK_EQ(resolve_calls, 2);
    CHECK_EQ(pin_calls, 2);
    REQUIRE(pin_visible_args.size() == std::size_t{2});
    CHECK_EQ(pin_visible_args[0], true);
    CHECK_EQ(pin_visible_args[1], false);

    // Visibility toggled to hidden inside resolve_desktop_owner -> live visibility (false) is passed.
    ctrl.set_visible(true);
    hide_during_resolve = true;
    CHECK_EQ(ctrl.on_explorer_restarted(), true);
    CHECK(!hide_during_resolve);
    CHECK_EQ(resolve_calls, 3);
    CHECK_EQ(pin_calls, 3);
    REQUIRE(pin_visible_args.size() == std::size_t{3});
    CHECK_EQ(pin_visible_args[2], false);
    CHECK(!ctrl.visible());
    CHECK(ctrl.desktop_attached());
    CHECK(ctrl.should_clamp_to_bottom());

    // Restart failure while hidden preserves DesktopPinned intent and hidden state.
    owner_available = false;
    CHECK_EQ(ctrl.on_explorer_restarted(), false);
    CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
    CHECK(!ctrl.desktop_attached());
    CHECK(!ctrl.should_clamp_to_bottom());
    CHECK(!ctrl.visible());
    CHECK_EQ(resolve_calls, 4);
    CHECK_EQ(pin_calls, 3);

    // Recovery passes hidden visibility (false).
    owner_available = true;
    CHECK_EQ(ctrl.apply_mode(LayerMode::DesktopPinned), true);
    CHECK_EQ(resolve_calls, 5);
    CHECK_EQ(pin_calls, 4);
    REQUIRE(pin_visible_args.size() == std::size_t{4});
    CHECK_EQ(pin_visible_args[0], true);
    CHECK_EQ(pin_visible_args[1], false);
    CHECK_EQ(pin_visible_args[2], false);
    CHECK_EQ(pin_visible_args[3], false);
    CHECK(ctrl.desktop_attached());
    CHECK(ctrl.should_clamp_to_bottom());
    CHECK(!ctrl.visible());
}

TEST(WindowLayerController, UnknownEnumValuesAndPartialOps_SanitizeSafelyAndPreserveInvariants) {
    // Out-of-range LayerMode values sanitize to Normal and stay idempotent.
    {
        constexpr std::array<LayerMode, 5> kInvalidModes{
            static_cast<LayerMode>(-1),
            static_cast<LayerMode>(3),
            static_cast<LayerMode>(99),
            static_cast<LayerMode>(std::numeric_limits<int>::min()),
            static_cast<LayerMode>(std::numeric_limits<int>::max()),
        };

        for (const LayerMode bad : kInvalidModes) {
            CHECK_EQ(next_layer_mode(bad), LayerMode::Normal);

            int standard_calls = 0;
            LayerMode observed_target = LayerMode::DesktopPinned;
            bool observed_clamp = true;
            bool observed_attached = true;
            WindowLayerController* ctrl_ptr = nullptr;

            WindowLayerOps ops{};
            ops.resolve_desktop_owner = []() { return true; };
            ops.apply_desktop_pinned = [](bool) { return true; };
            ops.apply_standard_layer = [&](LayerMode cb_target, bool) {
                ++standard_calls;
                observed_target = cb_target;
                CHECK(ctrl_ptr != nullptr);
                if (ctrl_ptr != nullptr) {
                    observed_clamp = ctrl_ptr->should_clamp_to_bottom();
                    observed_attached = ctrl_ptr->desktop_attached();
                }
            };

            WindowLayerController ctrl{ops, true};
            ctrl_ptr = &ctrl;

            REQUIRE(ctrl.apply_mode(LayerMode::DesktopPinned));
            REQUIRE(ctrl.desktop_attached());
            REQUIRE(ctrl.should_clamp_to_bottom());

            CHECK_EQ(ctrl.apply_mode(bad), true);
            CHECK_EQ(standard_calls, 1);
            CHECK_EQ(observed_target, LayerMode::Normal);
            CHECK(!observed_clamp);
            CHECK(!observed_attached);
            CHECK_EQ(ctrl.requested_layer(), LayerMode::Normal);
            CHECK(!ctrl.desktop_attached());
            CHECK(!ctrl.should_clamp_to_bottom());

            // Immediate repeat with same invalid value is a strict idempotent no-op.
            CHECK_EQ(ctrl.apply_mode(bad), true);
            CHECK_EQ(standard_calls, 1);
        }
    }

    // Asymmetric missing callback: resolve_desktop_owner == nullptr, apply_desktop_pinned non-null.
    {
        int pin_calls = 0;
        WindowLayerOps missing_resolve{};
        missing_resolve.resolve_desktop_owner = nullptr;
        missing_resolve.apply_desktop_pinned = [&](bool) {
            ++pin_calls;
            return true;
        };

        WindowLayerController ctrl{missing_resolve, true};
        CHECK_EQ(ctrl.apply_mode(LayerMode::DesktopPinned), false);
        CHECK_EQ(pin_calls, 0);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());
    }

    // Empty WindowLayerOps{} succeeds on standard transitions and recovers from failed DesktopPinned.
    {
        WindowLayerController ctrl{WindowLayerOps{}, true};
        CHECK_EQ(ctrl.apply_mode(LayerMode::Normal), true);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::Normal);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());

        CHECK_EQ(ctrl.apply_mode(LayerMode::AlwaysOnTop), true);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::AlwaysOnTop);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());

        CHECK_EQ(ctrl.apply_mode(LayerMode::DesktopPinned), false);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());

        CHECK_EQ(ctrl.apply_mode(LayerMode::Normal), true);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::Normal);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());
    }

    // Restart where resolve_desktop_owner() succeeds and apply_desktop_pinned() fails.
    {
        bool pin_succeeds = true;
        int resolve_calls = 0;
        int pin_calls = 0;
        int standard_calls = 0;
        bool observed_attached = true;
        bool observed_clamp = true;
        WindowLayerController* ctrl_ptr = nullptr;

        WindowLayerOps ops{};
        ops.resolve_desktop_owner = [&]() {
            ++resolve_calls;
            return true;
        };
        ops.apply_desktop_pinned = [&](bool) {
            ++pin_calls;
            CHECK(ctrl_ptr != nullptr);
            if (ctrl_ptr != nullptr) {
                observed_attached = ctrl_ptr->desktop_attached();
                observed_clamp = ctrl_ptr->should_clamp_to_bottom();
            }
            return pin_succeeds;
        };
        ops.apply_standard_layer = [&](LayerMode, bool) {
            ++standard_calls;
        };

        WindowLayerController ctrl{ops, true};
        ctrl_ptr = &ctrl;

        REQUIRE(ctrl.apply_mode(LayerMode::DesktopPinned));
        CHECK(ctrl.desktop_attached());
        CHECK(ctrl.should_clamp_to_bottom());

        pin_succeeds = false;
        observed_attached = true;
        observed_clamp = true;
        CHECK_EQ(ctrl.on_explorer_restarted(), false);
        CHECK_EQ(resolve_calls, 2);
        CHECK_EQ(pin_calls, 2);
        CHECK(!observed_attached);
        CHECK(!observed_clamp);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());
        CHECK_EQ(standard_calls, 0);
    }
}

TEST(WindowLayerController, AbaReentrancy_EpochGuardsPreventStalePinAndPreserveLatestOutcome) {
    // Sub-case A: ABA inside apply_desktop_pinned (DesktopPinned -> Normal -> failed DesktopPinned),
    // outer callback unwinds returning true -> outer must NOT overwrite newer failed outcome.
    {
        bool owner_available = true;
        bool trigger_aba = true;
        int resolve_calls = 0;
        int pin_calls = 0;
        int standard_calls = 0;
        WindowLayerController* ctrl_ptr = nullptr;

        WindowLayerOps ops{};
        ops.resolve_desktop_owner = [&]() {
            ++resolve_calls;
            return owner_available;
        };
        ops.apply_desktop_pinned = [&](bool) {
            ++pin_calls;
            if (trigger_aba) {
                trigger_aba = false;
                CHECK(ctrl_ptr != nullptr);
                if (ctrl_ptr != nullptr) {
                    CHECK_EQ(ctrl_ptr->apply_mode(LayerMode::Normal), true);
                    owner_available = false;
                    CHECK_EQ(ctrl_ptr->apply_mode(LayerMode::DesktopPinned), false);
                }
            }
            return true;
        };
        ops.apply_standard_layer = [&](LayerMode, bool) {
            ++standard_calls;
        };

        WindowLayerController ctrl{ops, true};
        ctrl_ptr = &ctrl;

        CHECK_EQ(ctrl.apply_mode(LayerMode::DesktopPinned), false);
        CHECK(!trigger_aba);
        CHECK_EQ(resolve_calls, 2);
        CHECK_EQ(pin_calls, 1);
        CHECK_EQ(standard_calls, 1);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());
    }

    // Sub-case B: ABA inside resolve_desktop_owner (DesktopPinned -> Normal -> failed DesktopPinned),
    // outer resolve returns stale true -> must NOT invoke apply_desktop_pinned for stale outer frame.
    {
        bool owner_available = true;
        bool trigger_aba = true;
        int resolve_calls = 0;
        int pin_calls = 0;
        int standard_calls = 0;
        WindowLayerController* ctrl_ptr = nullptr;

        WindowLayerOps ops{};
        ops.resolve_desktop_owner = [&]() {
            ++resolve_calls;
            if (trigger_aba) {
                trigger_aba = false;
                CHECK(ctrl_ptr != nullptr);
                if (ctrl_ptr != nullptr) {
                    CHECK_EQ(ctrl_ptr->apply_mode(LayerMode::Normal), true);
                    owner_available = false;
                    CHECK_EQ(ctrl_ptr->apply_mode(LayerMode::DesktopPinned), false);
                }
                return true;  // stale owner resolution from outer frame
            }
            return owner_available;
        };
        ops.apply_desktop_pinned = [&](bool) {
            ++pin_calls;
            return true;
        };
        ops.apply_standard_layer = [&](LayerMode, bool) {
            ++standard_calls;
        };

        WindowLayerController ctrl{ops, true};
        ctrl_ptr = &ctrl;

        CHECK_EQ(ctrl.apply_mode(LayerMode::DesktopPinned), false);
        CHECK(!trigger_aba);
        CHECK_EQ(resolve_calls, 2);
        CHECK_EQ(pin_calls, 0);
        CHECK_EQ(standard_calls, 1);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());
    }

    // Sub-case C: Inverse inside apply_desktop_pinned — inner DesktopPinned succeeds while outer
    // returns false -> final state must remain attached and bottom-clamped.
    {
        bool trigger_inner_attach = true;
        int resolve_calls = 0;
        int pin_calls = 0;
        WindowLayerController* ctrl_ptr = nullptr;

        WindowLayerOps ops{};
        ops.resolve_desktop_owner = [&]() {
            ++resolve_calls;
            return true;
        };
        ops.apply_desktop_pinned = [&](bool) {
            ++pin_calls;
            if (trigger_inner_attach) {
                trigger_inner_attach = false;
                CHECK(ctrl_ptr != nullptr);
                if (ctrl_ptr != nullptr) {
                    CHECK_EQ(ctrl_ptr->apply_mode(LayerMode::DesktopPinned), true);
                }
                return false;  // outer frame fails after inner already attached
            }
            return true;
        };

        WindowLayerController ctrl{ops, true};
        ctrl_ptr = &ctrl;

        CHECK_EQ(ctrl.apply_mode(LayerMode::DesktopPinned), false);
        CHECK(!trigger_inner_attach);
        CHECK_EQ(resolve_calls, 2);
        CHECK_EQ(pin_calls, 2);
        CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(ctrl.desktop_attached());
        CHECK(ctrl.should_clamp_to_bottom());
    }
}

TEST(WindowLayerController, ThrowingApplyDesktopPinned_PreservesIntentAndRecoversOnRestart) {
    bool throw_on_pin = true;
    int resolve_calls = 0;
    int pin_calls = 0;

    WindowLayerOps ops{};
    ops.resolve_desktop_owner = [&]() {
        ++resolve_calls;
        return true;
    };
    ops.apply_desktop_pinned = [&](bool) {
        ++pin_calls;
        if (throw_on_pin) {
            throw std::runtime_error("apply_desktop_pinned failed");
        }
        return true;
    };

    WindowLayerController ctrl{ops, true};

    // Throwing during apply_mode(DesktopPinned) leaves detached state with preserved intent.
    bool caught_apply = false;
    try {
        (void)ctrl.apply_mode(LayerMode::DesktopPinned);
    } catch (const std::runtime_error&) {
        caught_apply = true;
    }
    CHECK(caught_apply);
    CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
    CHECK(!ctrl.desktop_attached());
    CHECK(!ctrl.should_clamp_to_bottom());
    CHECK_EQ(resolve_calls, 1);
    CHECK_EQ(pin_calls, 1);

    // Throwing during on_explorer_restarted() also leaves detached state with preserved intent.
    bool caught_restart = false;
    try {
        (void)ctrl.on_explorer_restarted();
    } catch (const std::runtime_error&) {
        caught_restart = true;
    }
    CHECK(caught_restart);
    CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
    CHECK(!ctrl.desktop_attached());
    CHECK(!ctrl.should_clamp_to_bottom());
    CHECK_EQ(resolve_calls, 2);
    CHECK_EQ(pin_calls, 2);

    // Subsequent on_explorer_restarted() recovers cleanly once platform callback succeeds.
    throw_on_pin = false;
    CHECK_EQ(ctrl.on_explorer_restarted(), true);
    CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
    CHECK(ctrl.desktop_attached());
    CHECK(ctrl.should_clamp_to_bottom());
    CHECK_EQ(resolve_calls, 3);
    CHECK_EQ(pin_calls, 3);
}
