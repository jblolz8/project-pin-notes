#pragma once

#include "core/NoteTypes.hpp"
#include "platform/Win32Handles.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#include <string_view>

namespace pin_notes::platform {

inline constexpr UINT kDefaultTrayCallbackMessage = WM_APP + 101;
inline constexpr UINT kDefaultTrayIconId = 1;

enum class TrayMenuAction {
    None,
    Open,
    SetLayerNormal,
    SetLayerAlwaysOnTop,
    SetLayerDesktopPinned,
    ToggleRunOnStartup,
    Quit,
};

enum class TrayCallbackResult {
    Ignored,
    OpenRequested,
    ContextMenuRequested,
};

// Manages the Windows System Tray notification icon (Shell_NotifyIconW) and its context menu.
// Automatically removes the tray icon (NIM_DELETE) on destruction.
class TrayController {
public:
    static constexpr UINT kMenuCmdOpen = 1001;
    static constexpr UINT kMenuCmdToggleRunOnStartup = 1002;
    static constexpr UINT kMenuCmdQuit = 1003;
    static constexpr UINT kMenuCmdLayerNormal = 1004;
    static constexpr UINT kMenuCmdLayerTop = 1005;
    static constexpr UINT kMenuCmdLayerDesktop = 1006;

    TrayController() noexcept = default;
    ~TrayController() noexcept;

    TrayController(const TrayController&) = delete;
    TrayController& operator=(const TrayController&) = delete;
    TrayController(TrayController&&) = delete;
    TrayController& operator=(TrayController&&) = delete;

    // Registers the tray icon for a valid window. Safe on null/invalid HWND (returns false).
    bool init(HWND hwnd,
              UINT callback_msg = kDefaultTrayCallbackMessage,
              HICON icon = nullptr,
              std::wstring_view tooltip = L"Pin Notes",
              UINT icon_id = kDefaultTrayIconId);

    // Removes the tray icon (NIM_DELETE) if active and resets state.
    void shutdown() noexcept;

    // Re-adds the tray icon after Windows Explorer restarts (TaskbarCreated).
    bool on_taskbar_created();

    // Displays the Tray context menu (Open, Window Mode submenu, Run on Startup, Quit) using the
    // Win32 dismissal idiom. Safe on null/invalid HWND (returns TrayMenuAction::None).
    TrayMenuAction show_context_menu(
        HWND hwnd,
        bool run_on_startup_checked,
        core::LayerMode current_layer = core::LayerMode::Normal) const;

    bool is_active() const noexcept;
    UINT callback_message() const noexcept;

    // Classifies the LPARAM mouse/context notification delivered to the tray callback message.
    static TrayCallbackResult classify_tray_callback(LPARAM lparam) noexcept;

    // Builds the popup context menu (Open, Window Mode submenu, Run on Startup, separator, Quit).
    static UniqueHMenu build_context_menu(
        bool run_on_startup_checked,
        core::LayerMode current_layer = core::LayerMode::Normal);

    // Maps a TrackPopupMenuEx command ID back to TrayMenuAction.
    static TrayMenuAction action_from_command_id(UINT cmd_id) noexcept;

private:
    bool add_icon();

    HWND hwnd_ = nullptr;
    UINT callback_msg_ = kDefaultTrayCallbackMessage;
    UINT icon_id_ = kDefaultTrayIconId;
    std::wstring tooltip_;
    UniqueHIcon owned_icon_{};
    HICON fallback_icon_ = nullptr;
    bool added_ = false;
};

}  // namespace pin_notes::platform
