#pragma once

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

inline constexpr std::wstring_view kDefaultSingleInstanceMutexName =
    L"Local\\PinNotes_SingleInstance_v1";
inline constexpr std::wstring_view kDefaultSingleInstanceWakeupMsgName =
    L"PinNotes_ActivateMainWindow_v1";

// Enforces a single per-user PinNotes.exe instance via a named Win32 mutex and
// wakes an existing instance via a registered window message.
class SingleInstance {
public:
    explicit SingleInstance(
        std::wstring_view mutex_name = kDefaultSingleInstanceMutexName,
        std::wstring_view wakeup_msg_name = kDefaultSingleInstanceWakeupMsgName);

    ~SingleInstance() noexcept = default;

    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;
    SingleInstance(SingleInstance&&) noexcept = default;
    SingleInstance& operator=(SingleInstance&&) noexcept = default;

    // Attempts to create/own the primary named mutex.
    // Returns true iff this instance created the primary mutex (ERROR_ALREADY_EXISTS was not set).
    bool acquire();

    // Releases primary mutex ownership if held.
    void release() noexcept;

    bool is_primary() const noexcept;
    UINT wakeup_msg() const noexcept;

    // Finds the running instance's Main Window by class name, grants it foreground permission,
    // and posts wakeup_msg() asynchronously.
    bool notify_existing_instance(std::wstring_view window_class_name) const;

private:
    std::wstring mutex_name_;
    UINT wakeup_msg_ = 0;
    UniqueHandle mutex_{};
};

}  // namespace pin_notes::platform
