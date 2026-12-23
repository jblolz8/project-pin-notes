#include "core/WindowLayerController.hpp"

#include <utility>

namespace pin_notes::core {

WindowLayerController::WindowLayerController(WindowLayerOps ops, bool initial_visible)
    : ops_(std::move(ops)), visible_(initial_visible) {}

bool WindowLayerController::apply_mode(LayerMode target) {
    switch (target) {
        case LayerMode::Normal:
        case LayerMode::AlwaysOnTop:
        case LayerMode::DesktopPinned:
            break;
        default:
            target = LayerMode::Normal;
            break;
    }

    if (target == LayerMode::DesktopPinned) {
        if (requested_layer_ == LayerMode::DesktopPinned && desktop_attached()) {
            return true;
        }
        requested_layer_ = LayerMode::DesktopPinned;
        return attach_desktop_pinned();
    }

    if (requested_layer_ == target && applied_layer_ == target) {
        return true;
    }

    // Clear applied_layer_ (atomically clearing desktop attachment and bottom-lock)
    // BEFORE calling into the platform layer so any synchronous re-entrant
    // WM_WINDOWPOSCHANGING sees should_clamp_to_bottom() == false.
    const std::uint64_t epoch = ++transition_epoch_;
    requested_layer_ = target;
    applied_layer_.reset();

    if (ops_.apply_standard_layer) {
        ops_.apply_standard_layer(target, visible_);
    }

    if (epoch == transition_epoch_) {
        applied_layer_ = target;
    }
    return true;
}

LayerMode WindowLayerController::cycle_mode() {
    const LayerMode next = next_layer_mode(requested_layer_);
    apply_mode(next);
    return requested_layer_;
}

bool WindowLayerController::on_explorer_restarted() {
    if (requested_layer_ != LayerMode::DesktopPinned) {
        return false;
    }
    return attach_desktop_pinned();
}

void WindowLayerController::set_visible(bool visible) noexcept {
    visible_ = visible;
}

bool WindowLayerController::visible() const noexcept {
    return visible_;
}

LayerMode WindowLayerController::requested_layer() const noexcept {
    return requested_layer_;
}

bool WindowLayerController::desktop_attached() const noexcept {
    return applied_layer_ == LayerMode::DesktopPinned;
}

bool WindowLayerController::should_clamp_to_bottom() const noexcept {
    return requested_layer_ == LayerMode::DesktopPinned &&
           applied_layer_ == LayerMode::DesktopPinned;
}

bool WindowLayerController::attach_desktop_pinned() {
    const std::uint64_t epoch = ++transition_epoch_;
    applied_layer_.reset();

    if (!ops_.resolve_desktop_owner || !ops_.apply_desktop_pinned) {
        return false;
    }
    if (!ops_.resolve_desktop_owner()) {
        return false;
    }
    if (epoch != transition_epoch_) {
        return false;
    }
    if (!ops_.apply_desktop_pinned(visible_)) {
        return false;
    }
    if (epoch != transition_epoch_) {
        return false;
    }
    applied_layer_ = LayerMode::DesktopPinned;
    return true;
}

}  // namespace pin_notes::core
