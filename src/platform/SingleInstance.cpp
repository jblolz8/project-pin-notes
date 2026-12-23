#include "platform/SingleInstance.hpp"

namespace pin_notes::platform {

namespace {

bool has_embedded_nul(std::wstring_view text) noexcept {
    return text.find(L'\0') != std::wstring_view::npos;
}

}  // namespace

SingleInstance::SingleInstance(std::wstring_view mutex_name, std::wstring_view wakeup_msg_name)
    : mutex_name_(mutex_name) {
    if (!wakeup_msg_name.empty() && !has_embedded_nul(wakeup_msg_name)) {
        const std::wstring msg_name(wakeup_msg_name);
        wakeup_msg_ = ::RegisterWindowMessageW(msg_name.c_str());
    }
}

bool SingleInstance::acquire() {
    if (mutex_) {
        return true;
    }
    if (mutex_name_.empty() || has_embedded_nul(mutex_name_)) {
        return false;
    }

    ::SetLastError(0);
    UniqueHandle handle(::CreateMutexW(nullptr, FALSE, mutex_name_.c_str()));
    const DWORD err = ::GetLastError();
    if (!handle || err == ERROR_ALREADY_EXISTS) {
        return false;
    }

    mutex_ = std::move(handle);
    return true;
}

void SingleInstance::release() noexcept {
    mutex_.reset();
}

bool SingleInstance::is_primary() const noexcept {
    return static_cast<bool>(mutex_);
}

UINT SingleInstance::wakeup_msg() const noexcept {
    return wakeup_msg_;
}

bool SingleInstance::notify_existing_instance(std::wstring_view window_class_name) const {
    if (window_class_name.empty() || has_embedded_nul(window_class_name) || wakeup_msg_ == 0) {
        return false;
    }

    const std::wstring class_name(window_class_name);
    HWND existing_hwnd = ::FindWindowW(class_name.c_str(), nullptr);
    if (existing_hwnd == nullptr) {
        return false;
    }

    DWORD existing_pid = 0;
    ::GetWindowThreadProcessId(existing_hwnd, &existing_pid);
    if (existing_pid != 0) {
        ::AllowSetForegroundWindow(existing_pid);
    }

    return ::PostMessageW(existing_hwnd, wakeup_msg_, 0, 0) != FALSE;
}

}  // namespace pin_notes::platform
