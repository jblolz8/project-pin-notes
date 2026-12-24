#include "platform/TrayController.hpp"

#include <shellapi.h>

#include <algorithm>
#include <iterator>

namespace pin_notes::platform {

TrayController::~TrayController() noexcept {
    shutdown();
}

bool TrayController::init(HWND hwnd,
                          UINT callback_msg,
                          HICON icon,
                          std::wstring_view tooltip,
                          UINT icon_id) {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE || callback_msg == 0) {
        return false;
    }

    if (added_ || hwnd_ != nullptr) {
        shutdown();
    }

    hwnd_ = hwnd;
    callback_msg_ = callback_msg;
    icon_id_ = icon_id;
    tooltip_.assign(tooltip);

    HICON src_icon = (icon != nullptr) ? icon : ::LoadIconW(nullptr, IDI_APPLICATION);
    owned_icon_.reset(src_icon != nullptr ? ::CopyIcon(src_icon) : nullptr);
    fallback_icon_ = src_icon;

    return add_icon();
}

void TrayController::shutdown() noexcept {
    if (added_ && hwnd_ != nullptr) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(NOTIFYICONDATAW);
        nid.hWnd = hwnd_;
        nid.uID = icon_id_;
        ::Shell_NotifyIconW(NIM_DELETE, &nid);
    }
    added_ = false;
    hwnd_ = nullptr;
    callback_msg_ = kDefaultTrayCallbackMessage;
    owned_icon_.reset();
    fallback_icon_ = nullptr;
    tooltip_.clear();
}

bool TrayController::on_taskbar_created() {
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE) {
        added_ = false;
        return false;
    }
    return add_icon();
}

bool TrayController::add_icon() {
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE) {
        added_ = false;
        return false;
    }

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd_;
    nid.uID = icon_id_;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = callback_msg_;
    nid.hIcon = owned_icon_ ? owned_icon_.get() : fallback_icon_;

    constexpr std::size_t kMaxTipChars = std::size(nid.szTip) - 1;
    const std::size_t copy_len = std::min(tooltip_.size(), kMaxTipChars);
    for (std::size_t i = 0; i < copy_len; ++i) {
        nid.szTip[i] = tooltip_[i];
    }
    nid.szTip[copy_len] = L'\0';

    bool ok = (::Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
    if (!ok) {
        // If the icon is still registered (e.g., redundant TaskbarCreated broadcast), update in place.
        ok = (::Shell_NotifyIconW(NIM_MODIFY, &nid) != FALSE);
    }
    added_ = ok;
    return ok;
}

TrayMenuAction TrayController::show_context_menu(HWND hwnd,
                                                 bool run_on_startup_checked,
                                                 core::LayerMode current_layer) const {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return TrayMenuAction::None;
    }

    UniqueHMenu menu = build_context_menu(run_on_startup_checked, current_layer);
    if (!menu) {
        return TrayMenuAction::None;
    }

    POINT pt{};
    if (::GetCursorPos(&pt) == FALSE) {
        pt = POINT{0, 0};
    }

    // Standard Win32 tray popup menu dismissal idiom (MSDN TrackPopupMenuEx).
    ::SetForegroundWindow(hwnd);
    const UINT cmd = static_cast<UINT>(::TrackPopupMenuEx(
        menu.get(), TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, hwnd, nullptr));
    ::PostMessageW(hwnd, WM_NULL, 0, 0);

    return action_from_command_id(cmd);
}

bool TrayController::is_active() const noexcept {
    return added_;
}

UINT TrayController::callback_message() const noexcept {
    return callback_msg_;
}

TrayCallbackResult TrayController::classify_tray_callback(LPARAM lparam) noexcept {
    const UINT event_msg = static_cast<UINT>(LOWORD(lparam));
    switch (event_msg) {
        case WM_LBUTTONDBLCLK:
        case WM_LBUTTONUP:
            return TrayCallbackResult::OpenRequested;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
            return TrayCallbackResult::ContextMenuRequested;
        default:
            return TrayCallbackResult::Ignored;
    }
}

UniqueHMenu TrayController::build_context_menu(bool run_on_startup_checked,
                                               core::LayerMode current_layer) {
    UniqueHMenu menu(::CreatePopupMenu());
    UniqueHMenu layer_sub(::CreatePopupMenu());
    if (!menu || !layer_sub) {
        return {};
    }

    if (::AppendMenuW(layer_sub.get(), MF_STRING, kMenuCmdLayerNormal, L"Normal") == FALSE ||
        ::AppendMenuW(layer_sub.get(), MF_STRING, kMenuCmdLayerTop, L"Always on Top") == FALSE ||
        ::AppendMenuW(layer_sub.get(), MF_STRING, kMenuCmdLayerDesktop, L"Desktop-Pinned") ==
            FALSE) {
        return {};
    }

    UINT active_cmd = kMenuCmdLayerNormal;
    switch (current_layer) {
        case core::LayerMode::Normal:
            active_cmd = kMenuCmdLayerNormal;
            break;
        case core::LayerMode::AlwaysOnTop:
            active_cmd = kMenuCmdLayerTop;
            break;
        case core::LayerMode::DesktopPinned:
            active_cmd = kMenuCmdLayerDesktop;
            break;
    }
    if (::CheckMenuRadioItem(layer_sub.get(), kMenuCmdLayerNormal, kMenuCmdLayerDesktop, active_cmd,
                             MF_BYCOMMAND) == FALSE) {
        return {};
    }

    const UINT startup_flags =
        MF_STRING | (run_on_startup_checked ? static_cast<UINT>(MF_CHECKED)
                                            : static_cast<UINT>(MF_UNCHECKED));
    if (::AppendMenuW(menu.get(), MF_STRING, kMenuCmdOpen, L"Open") == FALSE) {
        return {};
    }
    if (::AppendMenuW(menu.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(layer_sub.get()),
                      L"Window Mode") == FALSE) {
        return {};
    }
    // Ownership transfers to `menu` only after AppendMenuW succeeds (zero HMENU leak on failure).
    (void)layer_sub.release();

    if (::AppendMenuW(menu.get(), startup_flags, kMenuCmdToggleRunOnStartup, L"Run on Startup") ==
            FALSE ||
        ::AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr) == FALSE ||
        ::AppendMenuW(menu.get(), MF_STRING, kMenuCmdQuit, L"Quit") == FALSE) {
        return {};
    }
    return menu;
}

TrayMenuAction TrayController::action_from_command_id(UINT cmd_id) noexcept {
    switch (cmd_id) {
        case kMenuCmdOpen:
            return TrayMenuAction::Open;
        case kMenuCmdLayerNormal:
            return TrayMenuAction::SetLayerNormal;
        case kMenuCmdLayerTop:
            return TrayMenuAction::SetLayerAlwaysOnTop;
        case kMenuCmdLayerDesktop:
            return TrayMenuAction::SetLayerDesktopPinned;
        case kMenuCmdToggleRunOnStartup:
            return TrayMenuAction::ToggleRunOnStartup;
        case kMenuCmdQuit:
            return TrayMenuAction::Quit;
        default:
            return TrayMenuAction::None;
    }
}

}  // namespace pin_notes::platform
