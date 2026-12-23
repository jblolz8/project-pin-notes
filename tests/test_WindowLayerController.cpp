#include "TestFramework.hpp"
#include "core/WindowLayerController.hpp"

#include <utility>
#include <vector>

using namespace pin_notes::core;

namespace {

struct MockPlatformState {
    bool owner_available = true;
    bool pin_succeeds = true;
    int resolve_calls = 0;
    int pin_calls = 0;
    int standard_calls = 0;
    std::vector<bool> pin_visible_args;
    std::vector<std::pair<LayerMode, bool>> standard_args;

    WindowLayerOps make_ops() {
        WindowLayerOps ops{};
        ops.resolve_desktop_owner = [this]() {
            ++resolve_calls;
            return owner_available;
        };
        ops.apply_desktop_pinned = [this](bool is_visible) {
            ++pin_calls;
            pin_visible_args.push_back(is_visible);
            return pin_succeeds;
        };
        ops.apply_standard_layer = [this](LayerMode target, bool is_visible) {
            ++standard_calls;
            standard_args.emplace_back(target, is_visible);
        };
        return ops;
    }
};

}  // namespace

TEST(WindowLayerController, InitialStateAndNextLayerModeSequence) {
    WindowLayerController hidden_ctrl{};
    CHECK_EQ(hidden_ctrl.requested_layer(), LayerMode::Normal);
    CHECK(!hidden_ctrl.desktop_attached());
    CHECK(!hidden_ctrl.visible());
    CHECK(!hidden_ctrl.should_clamp_to_bottom());

    WindowLayerController visible_ctrl{{}, true};
    CHECK(visible_ctrl.visible());
    CHECK_EQ(visible_ctrl.requested_layer(), LayerMode::Normal);
    CHECK(!visible_ctrl.should_clamp_to_bottom());

    CHECK_EQ(next_layer_mode(LayerMode::Normal), LayerMode::AlwaysOnTop);
    CHECK_EQ(next_layer_mode(LayerMode::AlwaysOnTop), LayerMode::DesktopPinned);
    CHECK_EQ(next_layer_mode(LayerMode::DesktopPinned), LayerMode::Normal);
}

TEST(WindowLayerController, StandardModes_ApplyOnceAndAreIdempotentOnRepeat) {
    MockPlatformState mock{};
    WindowLayerController ctrl{mock.make_ops(), true};

    CHECK(ctrl.apply_mode(LayerMode::Normal));
    CHECK_EQ(ctrl.requested_layer(), LayerMode::Normal);
    CHECK(!ctrl.desktop_attached());
    CHECK(!ctrl.should_clamp_to_bottom());
    CHECK_EQ(mock.standard_calls, 1);
    REQUIRE(mock.standard_args.size() == 1);
    CHECK_EQ(mock.standard_args[0].first, LayerMode::Normal);
    CHECK_EQ(mock.standard_args[0].second, true);

    // Repeat Normal -> strict no-op.
    CHECK(ctrl.apply_mode(LayerMode::Normal));
    CHECK_EQ(mock.standard_calls, 1);

    // Transition to AlwaysOnTop -> applies once, repeat is no-op.
    CHECK(ctrl.apply_mode(LayerMode::AlwaysOnTop));
    CHECK_EQ(ctrl.requested_layer(), LayerMode::AlwaysOnTop);
    CHECK(!ctrl.desktop_attached());
    CHECK(!ctrl.should_clamp_to_bottom());
    CHECK_EQ(mock.standard_calls, 2);
    CHECK_EQ(mock.standard_args[1].first, LayerMode::AlwaysOnTop);
    CHECK_EQ(mock.standard_args[1].second, true);

    CHECK(ctrl.apply_mode(LayerMode::AlwaysOnTop));
    CHECK_EQ(mock.standard_calls, 2);

    // Back to Normal -> applies once.
    CHECK(ctrl.apply_mode(LayerMode::Normal));
    CHECK_EQ(ctrl.requested_layer(), LayerMode::Normal);
    CHECK_EQ(mock.standard_calls, 3);
    CHECK_EQ(mock.standard_args[2].first, LayerMode::Normal);
}

TEST(WindowLayerController, DesktopPinned_AttachesLocksBottomAndIsIdempotent) {
    MockPlatformState mock{};
    WindowLayerController ctrl{mock.make_ops(), true};

    CHECK(ctrl.apply_mode(LayerMode::DesktopPinned));
    CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
    CHECK(ctrl.desktop_attached());
    CHECK(ctrl.should_clamp_to_bottom());
    CHECK_EQ(mock.resolve_calls, 1);
    CHECK_EQ(mock.pin_calls, 1);
    REQUIRE(mock.pin_visible_args.size() == 1);
    CHECK_EQ(mock.pin_visible_args[0], true);

    // Repeat DesktopPinned while attached -> zero redundant OS calls.
    CHECK(ctrl.apply_mode(LayerMode::DesktopPinned));
    CHECK_EQ(mock.resolve_calls, 1);
    CHECK_EQ(mock.pin_calls, 1);
    CHECK(ctrl.desktop_attached());
    CHECK(ctrl.should_clamp_to_bottom());
}

TEST(WindowLayerController, ExitFromDesktopPinned_ClearsBottomLockBeforeStandardCallback) {
    bool observed_clamp_on_normal = true;
    bool observed_attached_on_normal = true;
    LayerMode observed_requested_on_normal = LayerMode::DesktopPinned;

    bool observed_clamp_on_topmost = true;
    bool observed_attached_on_topmost = true;
    LayerMode observed_requested_on_topmost = LayerMode::DesktopPinned;

    WindowLayerController* ctrl_ptr = nullptr;
    WindowLayerOps ops{};
    ops.resolve_desktop_owner = []() { return true; };
    ops.apply_desktop_pinned = [](bool) { return true; };
    ops.apply_standard_layer = [&](LayerMode target, bool) {
        REQUIRE(ctrl_ptr != nullptr);
        if (target == LayerMode::Normal) {
            observed_clamp_on_normal = ctrl_ptr->should_clamp_to_bottom();
            observed_attached_on_normal = ctrl_ptr->desktop_attached();
            observed_requested_on_normal = ctrl_ptr->requested_layer();
        } else if (target == LayerMode::AlwaysOnTop) {
            observed_clamp_on_topmost = ctrl_ptr->should_clamp_to_bottom();
            observed_attached_on_topmost = ctrl_ptr->desktop_attached();
            observed_requested_on_topmost = ctrl_ptr->requested_layer();
        }
    };

    WindowLayerController ctrl{ops, true};
    ctrl_ptr = &ctrl;

    // 1. DesktopPinned -> Normal: synchronous WM_WINDOWPOSCHANGING must see bottom_locked == false.
    REQUIRE(ctrl.apply_mode(LayerMode::DesktopPinned));
    REQUIRE(ctrl.should_clamp_to_bottom());
    CHECK(ctrl.apply_mode(LayerMode::Normal));
    CHECK(!observed_clamp_on_normal);
    CHECK(!observed_attached_on_normal);
    CHECK_EQ(observed_requested_on_normal, LayerMode::Normal);
    CHECK(!ctrl.should_clamp_to_bottom());
    CHECK(!ctrl.desktop_attached());

    // 2. DesktopPinned -> AlwaysOnTop: synchronous WM_WINDOWPOSCHANGING must see bottom_locked == false.
    REQUIRE(ctrl.apply_mode(LayerMode::DesktopPinned));
    REQUIRE(ctrl.should_clamp_to_bottom());
    CHECK(ctrl.apply_mode(LayerMode::AlwaysOnTop));
    CHECK(!observed_clamp_on_topmost);
    CHECK(!observed_attached_on_topmost);
    CHECK_EQ(observed_requested_on_topmost, LayerMode::AlwaysOnTop);
    CHECK(!ctrl.should_clamp_to_bottom());
    CHECK(!ctrl.desktop_attached());
}

TEST(WindowLayerController, FailedDesktopResolutionOrPin_PreservesIntentAndAllowsRetry) {
    // Case A: resolve_desktop_owner returns false.
    {
        MockPlatformState mock{};
        mock.owner_available = false;
        WindowLayerController ctrl{mock.make_ops(), true};

        CHECK(!ctrl.apply_mode(LayerMode::DesktopPinned));
        CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());
        CHECK_EQ(mock.resolve_calls, 1);
        CHECK_EQ(mock.pin_calls, 0);

        // Retry once owner becomes available.
        mock.owner_available = true;
        CHECK(ctrl.apply_mode(LayerMode::DesktopPinned));
        CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(ctrl.desktop_attached());
        CHECK(ctrl.should_clamp_to_bottom());
        CHECK_EQ(mock.resolve_calls, 2);
        CHECK_EQ(mock.pin_calls, 1);
    }

    // Case B: apply_desktop_pinned returns false.
    {
        MockPlatformState mock{};
        mock.pin_succeeds = false;
        WindowLayerController ctrl{mock.make_ops(), true};

        CHECK(!ctrl.apply_mode(LayerMode::DesktopPinned));
        CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(!ctrl.desktop_attached());
        CHECK(!ctrl.should_clamp_to_bottom());
        CHECK_EQ(mock.resolve_calls, 1);
        CHECK_EQ(mock.pin_calls, 1);
    }

    // Case C: Missing callbacks do not throw and preserve intent.
    {
        WindowLayerController empty_ops_ctrl{WindowLayerOps{}, true};
        CHECK(!empty_ops_ctrl.apply_mode(LayerMode::DesktopPinned));
        CHECK_EQ(empty_ops_ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(!empty_ops_ctrl.desktop_attached());
        CHECK(!empty_ops_ctrl.should_clamp_to_bottom());

        WindowLayerOps missing_pin{};
        missing_pin.resolve_desktop_owner = []() { return true; };
        WindowLayerController partial_ctrl{missing_pin, true};
        CHECK(!partial_ctrl.apply_mode(LayerMode::DesktopPinned));
        CHECK_EQ(partial_ctrl.requested_layer(), LayerMode::DesktopPinned);
        CHECK(!partial_ctrl.desktop_attached());
        CHECK(!partial_ctrl.should_clamp_to_bottom());
    }
}

TEST(WindowLayerController, ExplorerRestart_ReattachesOnlyWhenDesktopPinned) {
    MockPlatformState mock{};
    WindowLayerController* ctrl_ptr = nullptr;
    bool attached_during_resolve = true;
    bool clamp_during_resolve = true;

    WindowLayerOps ops{};
    ops.resolve_desktop_owner = [&]() {
        ++mock.resolve_calls;
        if (ctrl_ptr != nullptr) {
            attached_during_resolve = ctrl_ptr->desktop_attached();
            clamp_during_resolve = ctrl_ptr->should_clamp_to_bottom();
        }
        return mock.owner_available;
    };
    ops.apply_desktop_pinned = [&](bool is_visible) {
        ++mock.pin_calls;
        mock.pin_visible_args.push_back(is_visible);
        return mock.pin_succeeds;
    };
    ops.apply_standard_layer = [&](LayerMode target, bool is_visible) {
        ++mock.standard_calls;
        mock.standard_args.emplace_back(target, is_visible);
    };

    WindowLayerController ctrl{ops, true};
    ctrl_ptr = &ctrl;

    // Normal -> no-op.
    CHECK(!ctrl.on_explorer_restarted());
    CHECK_EQ(mock.resolve_calls, 0);
    CHECK_EQ(mock.pin_calls, 0);

    // AlwaysOnTop -> no-op.
    REQUIRE(ctrl.apply_mode(LayerMode::AlwaysOnTop));
    CHECK(!ctrl.on_explorer_restarted());
    CHECK_EQ(mock.resolve_calls, 0);
    CHECK_EQ(mock.pin_calls, 0);

    // DesktopPinned (attached) -> resets flags before re-resolving and re-attaches.
    REQUIRE(ctrl.apply_mode(LayerMode::DesktopPinned));
    CHECK_EQ(mock.resolve_calls, 1);
    CHECK_EQ(mock.pin_calls, 1);

    CHECK(ctrl.on_explorer_restarted());
    CHECK(!attached_during_resolve);
    CHECK(!clamp_during_resolve);
    CHECK(ctrl.desktop_attached());
    CHECK(ctrl.should_clamp_to_bottom());
    CHECK_EQ(mock.resolve_calls, 2);
    CHECK_EQ(mock.pin_calls, 2);

    // Restart fails when Explorer hasn't rebuilt desktop owner yet -> intent preserved, detached.
    mock.owner_available = false;
    CHECK(!ctrl.on_explorer_restarted());
    CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
    CHECK(!ctrl.desktop_attached());
    CHECK(!ctrl.should_clamp_to_bottom());
    CHECK_EQ(mock.resolve_calls, 3);
    CHECK_EQ(mock.pin_calls, 2);

    // Subsequent restart recovers once owner is available again.
    mock.owner_available = true;
    CHECK(ctrl.on_explorer_restarted());
    CHECK(ctrl.desktop_attached());
    CHECK(ctrl.should_clamp_to_bottom());
    CHECK_EQ(mock.resolve_calls, 4);
    CHECK_EQ(mock.pin_calls, 3);
}

TEST(WindowLayerController, VisibilityDiscipline_PassesExactVisibilityWithoutResurrectingHidden) {
    MockPlatformState mock{};
    WindowLayerController ctrl{mock.make_ops(), false};

    CHECK(!ctrl.visible());
    CHECK(ctrl.apply_mode(LayerMode::AlwaysOnTop));
    CHECK(ctrl.apply_mode(LayerMode::DesktopPinned));
    CHECK(ctrl.on_explorer_restarted());
    CHECK(ctrl.apply_mode(LayerMode::Normal));

    REQUIRE(mock.standard_args.size() == 2);
    CHECK_EQ(mock.standard_args[0].second, false);
    CHECK_EQ(mock.standard_args[1].second, false);
    REQUIRE(mock.pin_visible_args.size() == 2);
    CHECK_EQ(mock.pin_visible_args[0], false);
    CHECK_EQ(mock.pin_visible_args[1], false);

    ctrl.set_visible(true);
    CHECK(ctrl.visible());
    CHECK(ctrl.apply_mode(LayerMode::DesktopPinned));
    CHECK(ctrl.on_explorer_restarted());
    CHECK(ctrl.apply_mode(LayerMode::AlwaysOnTop));

    REQUIRE(mock.pin_visible_args.size() == 4);
    CHECK_EQ(mock.pin_visible_args[2], true);
    CHECK_EQ(mock.pin_visible_args[3], true);
    REQUIRE(mock.standard_args.size() == 3);
    CHECK_EQ(mock.standard_args[2].second, true);

    ctrl.set_visible(false);
    CHECK(!ctrl.visible());
    CHECK(ctrl.apply_mode(LayerMode::Normal));
    REQUIRE(mock.standard_args.size() == 4);
    CHECK_EQ(mock.standard_args[3].second, false);
}

TEST(WindowLayerController, CycleMode_TransitionsThroughAllModesIncludingAfterFailedPin) {
    MockPlatformState mock{};
    WindowLayerController ctrl{mock.make_ops(), true};

    CHECK_EQ(ctrl.cycle_mode(), LayerMode::AlwaysOnTop);
    CHECK_EQ(ctrl.requested_layer(), LayerMode::AlwaysOnTop);

    // Even if DesktopPinned attachment fails, cycle_mode moves intent to DesktopPinned
    // and next cycle_mode moves cleanly back to Normal.
    mock.owner_available = false;
    CHECK_EQ(ctrl.cycle_mode(), LayerMode::DesktopPinned);
    CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
    CHECK(!ctrl.desktop_attached());
    CHECK(!ctrl.should_clamp_to_bottom());

    CHECK_EQ(ctrl.cycle_mode(), LayerMode::Normal);
    CHECK_EQ(ctrl.requested_layer(), LayerMode::Normal);
    CHECK(!ctrl.desktop_attached());
    CHECK(!ctrl.should_clamp_to_bottom());
    CHECK_EQ(mock.standard_args.back().first, LayerMode::Normal);
}
