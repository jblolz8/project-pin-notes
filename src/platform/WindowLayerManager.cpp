#include "platform/WindowLayerManager.hpp"

#include "platform/Win32Handles.hpp"

#include <shobjidl.h>

#include <cwchar>
#include <utility>

namespace pin_notes::platform {

namespace {

class ScopedBoolGuard {
public:
    explicit ScopedBoolGuard(bool& flag) noexcept
        : flag_(flag), previous_(flag) {
        flag_ = true;
    }

    ~ScopedBoolGuard() noexcept {
        flag_ = previous_;
    }

    ScopedBoolGuard(const ScopedBoolGuard&) = delete;
    ScopedBoolGuard& operator=(const ScopedBoolGuard&) = delete;

private:
    bool& flag_;
    bool previous_;
};

BOOL CALLBACK enum_worker_w_proc(HWND hwnd, LPARAM lparam) noexcept {
    wchar_t class_name[32]{};
    const int len = ::GetClassNameW(hwnd, class_name, static_cast<int>(std::size(class_name)));
    if (len <= 0 || std::wcscmp(class_name, L"WorkerW") != 0) {
        return TRUE;
    }
    if (::FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
        *reinterpret_cast<HWND*>(lparam) = hwnd;
        return FALSE;
    }
    return TRUE;
}

void update_taskbar_tab(HWND hwnd, bool add_tab) noexcept {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return;
    }
    ScopedStaCom com_guard{};
    if (!com_guard.init()) {
        return;
    }
    UniqueComPtr<ITaskbarList> taskbar{};
    const HRESULT hr = ::CoCreateInstance(
        CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_ITaskbarList, taskbar.put_void());
    if (FAILED(hr) || !taskbar) {
        return;
    }
    if (FAILED(taskbar->HrInit())) {
        return;
    }
    if (add_tab) {
        (void)taskbar->AddTab(hwnd);
    } else {
        (void)taskbar->DeleteTab(hwnd);
    }
}

}  // namespace

HWND find_desktop_shell_owner() noexcept {
    HWND progman = ::FindWindowW(L"Progman", nullptr);
    if (progman != nullptr &&
        ::FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
        return progman;
    }

    HWND worker_owner = nullptr;
    ::EnumWindows(&enum_worker_w_proc, reinterpret_cast<LPARAM>(&worker_owner));
    return worker_owner;
}

WindowLayerManager::WindowLayerManager(HWND hwnd,
                                       bool initial_visible,
                                       DesktopOwnerResolver owner_resolver,
                                       TaskbarTabUpdater taskbar_updater,
                                       WindowVisiblePredicate is_window_visible)
    : hwnd_(hwnd),
      owner_resolver_(std::move(owner_resolver)),
      taskbar_updater_(std::move(taskbar_updater)),
      is_window_visible_(std::move(is_window_visible)),
      controller_(make_controller_ops(), initial_visible) {}

core::WindowLayerOps WindowLayerManager::make_controller_ops() {
    return core::WindowLayerOps{
        [this]() { return resolve_desktop_owner(); },
        [this](bool is_visible) { return apply_desktop_pinned(is_visible); },
        [this](core::LayerMode target, bool is_visible) {
            apply_standard_layer(target, is_visible);
        },
    };
}

void WindowLayerManager::set_hwnd(HWND hwnd) {
    if (hwnd == hwnd_) {
        return;
    }
    hwnd_ = hwnd;
    desktop_owner_ = nullptr;
    controller_ = core::WindowLayerController{make_controller_ops(), controller_.visible()};
}

HWND WindowLayerManager::hwnd() const noexcept {
    return hwnd_;
}

bool WindowLayerManager::apply_mode(core::LayerMode target) {
    return controller_.apply_mode(target);
}

core::LayerMode WindowLayerManager::cycle_mode() {
    return controller_.cycle_mode();
}

void WindowLayerManager::set_visible(bool visible) noexcept {
    controller_.set_visible(visible);
}

bool WindowLayerManager::on_explorer_restarted() {
    return controller_.on_explorer_restarted();
}

void WindowLayerManager::handle_window_pos_changing(WINDOWPOS* pos) const noexcept {
    if (pos == nullptr || hwnd_ == nullptr || !controller_.should_clamp_to_bottom() ||
        in_style_refresh_) {
        return;
    }
    // Pure moves, resizes, and DPI shifts carry SWP_NOZORDER; leave them untouched to avoid
    // 100+ Hz Z-order thrashing during Desktop-Pinned drags.
    if ((pos->flags & static_cast<UINT>(SWP_NOZORDER)) != 0) {
        return;
    }
    // Veto external/click raises (e.g., HWND_TOP / HWND_TOPMOST) without forcing HWND_BOTTOM so
    // sibling bottom-layer desktop apps are not repeatedly fought.
    if (pos->hwndInsertAfter != HWND_BOTTOM) {
        pos->flags |= static_cast<UINT>(SWP_NOZORDER | SWP_NOOWNERZORDER);
    }
}

core::LayerMode WindowLayerManager::requested_layer() const noexcept {
    return controller_.requested_layer();
}

bool WindowLayerManager::desktop_attached() const noexcept {
    return controller_.desktop_attached();
}

bool WindowLayerManager::should_clamp_to_bottom() const noexcept {
    return controller_.should_clamp_to_bottom();
}

bool WindowLayerManager::visible() const noexcept {
    return controller_.visible();
}

bool WindowLayerManager::resolve_desktop_owner() {
    desktop_owner_ = nullptr;
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE) {
        return false;
    }

    HWND resolved = owner_resolver_ ? owner_resolver_() : find_desktop_shell_owner();
    if (resolved == nullptr || ::IsWindow(resolved) == FALSE || resolved == hwnd_) {
        return false;
    }
    desktop_owner_ = resolved;
    return true;
}

bool WindowLayerManager::query_window_visible(HWND hwnd) const {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return false;
    }
    return is_window_visible_ ? is_window_visible_(hwnd) : (::IsWindowVisible(hwnd) != FALSE);
}

void WindowLayerManager::invoke_taskbar_tab_update(HWND hwnd, bool add_tab) {
    if (taskbar_updater_) {
        taskbar_updater_(hwnd, add_tab);
    } else {
        update_taskbar_tab(hwnd, add_tab);
    }
}

bool WindowLayerManager::apply_desktop_pinned(bool is_visible) {
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE) {
        return false;
    }
    if (desktop_owner_ == nullptr || ::IsWindow(desktop_owner_) == FALSE || desktop_owner_ == hwnd_) {
        return false;
    }

    ScopedBoolGuard refresh_guard{in_style_refresh_};

    const LONG_PTR old_ex = ::GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    const HWND old_owner = reinterpret_cast<HWND>(::GetWindowLongPtrW(hwnd_, GWLP_HWNDPARENT));
    const LONG_PTR new_ex =
        (old_ex | static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) & ~static_cast<LONG_PTR>(WS_EX_APPWINDOW);

    const bool owner_changed = (old_owner != desktop_owner_);
    const bool ex_changed = (new_ex != old_ex);
    const bool style_or_owner_changed = owner_changed || ex_changed;
    const bool was_visible = query_window_visible(hwnd_);
    const bool should_update_taskbar = is_visible && was_visible;

    // RC-1 Path A: update taskbar button live via ITaskbarList::DeleteTab BEFORE SetWindowPos
    // (and re-invoke after Explorer restarts even when owner/ex-style didn't change) without
    // SW_HIDE or SWP_FRAMECHANGED.
    if (should_update_taskbar) {
        invoke_taskbar_tab_update(hwnd_, /*add_tab=*/false);
    }

    if (style_or_owner_changed) {
        if (owner_changed) {
            ::SetLastError(0);
            const LONG_PTR prev_owner = ::SetWindowLongPtrW(
                hwnd_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(desktop_owner_));
            if (prev_owner == 0 && ::GetLastError() != 0) {
                if (should_update_taskbar &&
                    (old_ex & static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) == 0) {
                    invoke_taskbar_tab_update(hwnd_, /*add_tab=*/true);
                }
                return false;
            }
        }

        if (ex_changed) {
            ::SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, new_ex);
        }
    }

    if ((old_ex & static_cast<LONG_PTR>(WS_EX_TOPMOST)) != 0) {
        ::SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }

    ::SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);

    return true;
}

void WindowLayerManager::apply_standard_layer(core::LayerMode target, bool is_visible) {
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE) {
        return;
    }

    ScopedBoolGuard refresh_guard{in_style_refresh_};

    const LONG_PTR old_ex = ::GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    const HWND old_owner = reinterpret_cast<HWND>(::GetWindowLongPtrW(hwnd_, GWLP_HWNDPARENT));
    const LONG_PTR new_ex = old_ex & ~static_cast<LONG_PTR>(WS_EX_TOOLWINDOW);

    const bool style_or_owner_changed = (new_ex != old_ex) || (old_owner != nullptr);
    const bool was_visible = query_window_visible(hwnd_);

    if (old_owner != nullptr) {
        ::SetWindowLongPtrW(hwnd_, GWLP_HWNDPARENT, 0);
    }
    if (new_ex != old_ex) {
        ::SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, new_ex);
    }
    desktop_owner_ = nullptr;

    HWND insert_after =
        (target == core::LayerMode::AlwaysOnTop) ? HWND_TOPMOST : HWND_NOTOPMOST;
    ::SetWindowPos(hwnd_, insert_after, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    if (is_visible && was_visible && style_or_owner_changed) {
        invoke_taskbar_tab_update(hwnd_, /*add_tab=*/true);
    }
}

}  // namespace pin_notes::platform
