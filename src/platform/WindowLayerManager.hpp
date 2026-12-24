#pragma once

#include "core/NoteTypes.hpp"
#include "core/WindowLayerController.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <functional>

namespace pin_notes::platform {

// Locates the Windows desktop shell window owning SHELLDLL_DefView
// (Progman on Windows 11 24H2+, or the top-level WorkerW hosting SHELLDLL_DefView).
// Never calls SetParent.
HWND find_desktop_shell_owner() noexcept;

// Win32 adapter driving core::WindowLayerController for a single top-level HWND.
// Non-copyable and non-movable because controller callbacks bind to this instance.
class WindowLayerManager {
public:
    using DesktopOwnerResolver = std::function<HWND()>;
    using TaskbarTabUpdater = std::function<void(HWND, bool)>;
    using WindowVisiblePredicate = std::function<bool(HWND)>;

    explicit WindowLayerManager(HWND hwnd = nullptr,
                                bool initial_visible = false,
                                DesktopOwnerResolver owner_resolver = nullptr,
                                TaskbarTabUpdater taskbar_updater = nullptr,
                                WindowVisiblePredicate is_window_visible = nullptr);

    WindowLayerManager(const WindowLayerManager&) = delete;
    WindowLayerManager& operator=(const WindowLayerManager&) = delete;
    WindowLayerManager(WindowLayerManager&&) = delete;
    WindowLayerManager& operator=(WindowLayerManager&&) = delete;

    // Binds this manager to a top-level HWND. No-op if hwnd == hwnd().
    // Changing to a different HWND (or nullptr) resets requested_layer() to Normal and clears
    // desktop attachment/owner cache while preserving visible() and leaving the prior HWND untouched.
    void set_hwnd(HWND hwnd);
    HWND hwnd() const noexcept;

    // Applies the requested LayerMode to hwnd() via core::WindowLayerController.
    bool apply_mode(core::LayerMode target);
    // Cycles LayerMode (Normal -> AlwaysOnTop -> DesktopPinned -> Normal) and applies it.
    core::LayerMode cycle_mode();
    // Records logical window visibility so style/owner transitions never resurrect a hidden window;
    // does NOT call ::ShowWindow directly.
    void set_visible(bool visible) noexcept;
    // Re-resolves the desktop shell owner and re-attaches iff requested_layer() == DesktopPinned.
    bool on_explorer_restarted();

    // While desktop-attached outside style refreshes, preserves SWP_NOZORDER moves untouched
    // and vetoes non-HWND_BOTTOM raises via SWP_NOZORDER | SWP_NOOWNERZORDER.
    void handle_window_pos_changing(WINDOWPOS* pos) const noexcept;

    core::LayerMode requested_layer() const noexcept;
    bool desktop_attached() const noexcept;
    bool should_clamp_to_bottom() const noexcept;
    bool visible() const noexcept;

private:
    core::WindowLayerOps make_controller_ops();
    bool resolve_desktop_owner();
    bool apply_desktop_pinned(bool is_visible);
    void apply_standard_layer(core::LayerMode target, bool is_visible);
    bool query_window_visible(HWND hwnd) const;
    void invoke_taskbar_tab_update(HWND hwnd, bool add_tab);

    HWND hwnd_ = nullptr;
    HWND desktop_owner_ = nullptr;
    DesktopOwnerResolver owner_resolver_{};
    TaskbarTabUpdater taskbar_updater_{};
    WindowVisiblePredicate is_window_visible_{};
    bool in_style_refresh_ = false;
    core::WindowLayerController controller_;
};

}  // namespace pin_notes::platform
