#include "TestFramework.hpp"
#include "core/WindowLayerController.hpp"

#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

using namespace pin_notes::core;

namespace {

enum class StandardReentry {
    None,
    AlwaysOnTop,
    DesktopPinned,
};

constexpr std::size_t kSoakSteps = 2000;
constexpr std::uint64_t kSoakSeed = 0x574C435F3031ULL;

std::vector<std::uint64_t> run_seeded_soak(pin_notes::test::TestContext& _ctx) {
    std::mt19937_64 rng(kSoakSeed);
    std::vector<std::uint64_t> transcript;
    transcript.reserve(kSoakSteps);

    bool owner_available = true;
    bool pin_succeeds = true;
    std::uint64_t resolve_calls = 0;
    std::uint64_t pin_calls = 0;
    std::uint64_t standard_calls = 0;

    int reentry_depth = 0;
    StandardReentry pending_standard_reentry = StandardReentry::None;
    bool pending_pin_reentry = false;
    bool reentry_fired_this_step = false;
    bool has_applied_standard = false;

    std::uint64_t standard_reentry_fires = 0;
    std::uint64_t pin_reentry_fires = 0;
    std::uint64_t non_reentrant_pin_failures = 0;
    std::uint64_t idempotency_checks = 0;

    WindowLayerController* ctrl_ptr = nullptr;
    WindowLayerOps ops{};
    // Intentionally do not re-entrantly call apply_mode inside resolve_desktop_owner;
    // that live-bug path is isolated in its own repro test.
    ops.resolve_desktop_owner = [&]() {
        ++resolve_calls;
        return owner_available;
    };
    ops.apply_desktop_pinned = [&](bool is_visible) {
        ++pin_calls;
        CHECK(reentry_depth <= 1);
        CHECK(ctrl_ptr != nullptr);
        if (ctrl_ptr != nullptr) {
            CHECK(!ctrl_ptr->desktop_attached());
            CHECK(!ctrl_ptr->should_clamp_to_bottom());
            CHECK_EQ(is_visible, ctrl_ptr->visible());

            if (reentry_depth == 0 && pending_pin_reentry) {
                pending_pin_reentry = false;
                reentry_fired_this_step = true;
                ++pin_reentry_fires;
                ++reentry_depth;
                (void)ctrl_ptr->apply_mode(LayerMode::Normal);
                --reentry_depth;
                return true;
            }
        }
        return pin_succeeds;
    };
    ops.apply_standard_layer = [&](LayerMode target, bool is_visible) {
        ++standard_calls;
        has_applied_standard = true;
        CHECK(reentry_depth <= 1);
        CHECK(ctrl_ptr != nullptr);
        if (ctrl_ptr != nullptr) {
            CHECK(!ctrl_ptr->should_clamp_to_bottom());
            CHECK(!ctrl_ptr->desktop_attached());
            CHECK_EQ(is_visible, ctrl_ptr->visible());
            CHECK_EQ(ctrl_ptr->requested_layer(), target);

            if (reentry_depth == 0 && pending_standard_reentry != StandardReentry::None) {
                const LayerMode reenter_target =
                    (pending_standard_reentry == StandardReentry::AlwaysOnTop)
                        ? LayerMode::AlwaysOnTop
                        : LayerMode::DesktopPinned;
                pending_standard_reentry = StandardReentry::None;
                reentry_fired_this_step = true;
                ++standard_reentry_fires;
                ++reentry_depth;
                (void)ctrl_ptr->apply_mode(reenter_target);
                --reentry_depth;
            }
        }
    };

    WindowLayerController ctrl{ops, false};
    ctrl_ptr = &ctrl;

    for (std::size_t step = 0; step < kSoakSteps; ++step) {
        const std::uint64_t fault_roll = rng() % 10ULL;
        if (fault_roll == 0ULL) {
            owner_available = !owner_available;
        } else if (fault_roll == 1ULL) {
            pin_succeeds = !pin_succeeds;
        }

        pending_standard_reentry = StandardReentry::None;
        pending_pin_reentry = false;
        reentry_fired_this_step = false;

        const std::uint64_t reentry_roll = rng() % 12ULL;
        if (reentry_roll == 0ULL) {
            pending_standard_reentry = StandardReentry::AlwaysOnTop;
        } else if (reentry_roll == 1ULL) {
            pending_standard_reentry = StandardReentry::DesktopPinned;
        } else if (reentry_roll == 2ULL) {
            pending_pin_reentry = true;
        }
        const bool reentry_armed_this_step =
            (pending_standard_reentry != StandardReentry::None) || pending_pin_reentry;

        const std::uint64_t op_roll = rng() % 8ULL;
        bool op_result = false;
        bool was_direct_desktop_pin_apply = false;

        switch (op_roll) {
            case 0ULL:
                op_result = ctrl.apply_mode(LayerMode::Normal);
                break;
            case 1ULL:
                op_result = ctrl.apply_mode(LayerMode::AlwaysOnTop);
                break;
            case 2ULL:
                was_direct_desktop_pin_apply = true;
                op_result = ctrl.apply_mode(LayerMode::DesktopPinned);
                break;
            case 3ULL: {
                const LayerMode current_layer = ctrl.requested_layer();
                was_direct_desktop_pin_apply = (current_layer == LayerMode::DesktopPinned);
                op_result = ctrl.apply_mode(current_layer);
                break;
            }
            case 4ULL:
                op_result = ctrl.apply_mode(static_cast<LayerMode>(99));
                if (!reentry_fired_this_step) {
                    CHECK_EQ(ctrl.requested_layer(), LayerMode::Normal);
                }
                break;
            case 5ULL: {
                const LayerMode cycled = ctrl.cycle_mode();
                CHECK_EQ(cycled, ctrl.requested_layer());
                op_result = (cycled == ctrl.requested_layer());
                break;
            }
            case 6ULL:
                op_result = ctrl.on_explorer_restarted();
                break;
            case 7ULL:
            default:
                ctrl.set_visible(!ctrl.visible());
                op_result = ctrl.visible();
                break;
        }

        // Disarm unused hooks so nothing leaks into idempotency checks or subsequent steps.
        pending_standard_reentry = StandardReentry::None;
        pending_pin_reentry = false;

        CHECK_EQ(reentry_depth, 0);
        CHECK_EQ(ctrl.should_clamp_to_bottom(),
                 (ctrl.requested_layer() == LayerMode::DesktopPinned && ctrl.desktop_attached()));

        if (was_direct_desktop_pin_apply && !op_result && !reentry_fired_this_step) {
            ++non_reentrant_pin_failures;
            CHECK_EQ(ctrl.requested_layer(), LayerMode::DesktopPinned);
            CHECK(!ctrl.desktop_attached());
            CHECK(!ctrl.should_clamp_to_bottom());
        }

        const bool is_settled =
            (ctrl.requested_layer() == LayerMode::DesktopPinned && ctrl.desktop_attached()) ||
            (has_applied_standard && ctrl.requested_layer() != LayerMode::DesktopPinned &&
             !ctrl.desktop_attached() && !ctrl.should_clamp_to_bottom());

        bool idempotency_ran_this_step = false;
        if ((step % 16 == 0) && !reentry_armed_this_step && !reentry_fired_this_step &&
            is_settled) {
            idempotency_ran_this_step = true;
            ++idempotency_checks;
            const std::uint64_t prev_resolve = resolve_calls;
            const std::uint64_t prev_pin = pin_calls;
            const std::uint64_t prev_standard = standard_calls;
            const bool idempotent_ok = ctrl.apply_mode(ctrl.requested_layer());
            CHECK(idempotent_ok);
            CHECK_EQ(resolve_calls, prev_resolve);
            CHECK_EQ(pin_calls, prev_pin);
            CHECK_EQ(standard_calls, prev_standard);
        }

        const std::uint64_t snapshot =
            (static_cast<std::uint64_t>(ctrl.requested_layer()) & 0x3ULL) |
            ((ctrl.desktop_attached() ? 1ULL : 0ULL) << 2) |
            ((ctrl.should_clamp_to_bottom() ? 1ULL : 0ULL) << 3) |
            ((ctrl.visible() ? 1ULL : 0ULL) << 4) |
            ((op_result ? 1ULL : 0ULL) << 5) |
            ((reentry_fired_this_step ? 1ULL : 0ULL) << 6) |
            ((idempotency_ran_this_step ? 1ULL : 0ULL) << 7) |
            ((op_roll & 0xFULL) << 8) |
            ((owner_available ? 1ULL : 0ULL) << 12) |
            ((pin_succeeds ? 1ULL : 0ULL) << 13) |
            ((has_applied_standard ? 1ULL : 0ULL) << 14) |
            ((resolve_calls & 0xFFFFULL) << 16) |
            ((pin_calls & 0xFFFFULL) << 32) |
            ((standard_calls & 0xFFFFULL) << 48);
        transcript.push_back(snapshot);
    }

    CHECK(standard_reentry_fires > 0ULL);
    CHECK(pin_reentry_fires > 0ULL);
    CHECK(non_reentrant_pin_failures > 0ULL);
    CHECK(idempotency_checks > 0ULL);
    return transcript;
}

}  // namespace

TEST(WindowLayerController, SeededReentrancyChurnAndDeterminism_BitIdenticalOver2000Ops) {
    // Arrange & Act: run two independent 2,000-step seeded soak executions.
    const std::vector<std::uint64_t> transcript_a = run_seeded_soak(_ctx);
    const std::vector<std::uint64_t> transcript_b = run_seeded_soak(_ctx);

    // Assert: identical length and bit-identical packed transcripts across all 2,000 steps.
    REQUIRE(transcript_a.size() == kSoakSteps);
    REQUIRE(transcript_b.size() == kSoakSteps);
    CHECK(transcript_a == transcript_b);
}
