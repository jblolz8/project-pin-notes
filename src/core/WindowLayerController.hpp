#pragma once

#include "core/NoteTypes.hpp"

#include <cstdint>
#include <functional>
#include <optional>

namespace pin_notes::core {

// Flat semantic platform callbacks invoked by WindowLayerController.
// Keeps core strictly decoupled from Win32 HWNDs, SWP_* flags, and virtual interfaces.
struct WindowLayerOps {
    std::function<bool()> resolve_desktop_owner;
    std::function<bool(bool is_visible)> apply_desktop_pinned;
    std::function<void(LayerMode target, bool is_visible)> apply_standard_layer;
};

// Cycles LayerMode per PRODUCT_SPEC.md §5.3 (Ctrl+Shift+L):
// Normal -> AlwaysOnTop -> DesktopPinned -> Normal.
constexpr LayerMode next_layer_mode(LayerMode mode) noexcept {
    switch (mode) {
        case LayerMode::Normal:
            return LayerMode::AlwaysOnTop;
        case LayerMode::AlwaysOnTop:
            return LayerMode::DesktopPinned;
        case LayerMode::DesktopPinned:
            return LayerMode::Normal;
    }
    return LayerMode::Normal;
}

// Pure headless state machine managing per-window LayerMode transitions,
// Desktop-Pinned bottom-lock re-entrancy safety, Explorer restart recovery,
// and Tray-Resident visibility discipline.
class WindowLayerController {
public:
    // Defaults to LayerMode::Normal and hidden (initial_visible = false) so callers
    // must explicitly opt into visibility before platform transitions can show a window.
    explicit WindowLayerController(WindowLayerOps ops = {}, bool initial_visible = false);

    // Applies the requested LayerMode through WindowLayerOps.
    // Returns true if the target mode is effectively applied (false when DesktopPinned
    // fails owner resolution or desktop attachment while preserving requested_layer()).
    bool apply_mode(LayerMode target);

    // Advances to next_layer_mode(requested_layer()) and applies it.
    // Returns the updated requested_layer().
    LayerMode cycle_mode();

    // Re-resolves desktop owner and re-attaches iff requested_layer() == DesktopPinned.
    // Returns true iff desktop attachment succeeded.
    bool on_explorer_restarted();

    // Tracks explicit window visibility so transitions never resurrect a hidden window.
    void set_visible(bool visible) noexcept;

    bool visible() const noexcept;
    LayerMode requested_layer() const noexcept;
    bool desktop_attached() const noexcept;
    bool should_clamp_to_bottom() const noexcept;

private:
    bool attach_desktop_pinned();

    WindowLayerOps ops_{};
    LayerMode requested_layer_ = LayerMode::Normal;
    std::optional<LayerMode> applied_layer_{};
    std::uint64_t transition_epoch_ = 0;
    bool visible_ = false;
};

}  // namespace pin_notes::core
