#pragma once

#include <string>
#include <string_view>

namespace pin_notes::platform {

inline constexpr std::wstring_view kDefaultStartupRunSubkey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
inline constexpr std::wstring_view kDefaultStartupValueName = L"PinNotes";

// Returns true iff HKCU\<subkey>\<value_name> exists as a non-empty string value.
bool is_run_on_startup_enabled(
    std::wstring_view subkey = kDefaultStartupRunSubkey,
    std::wstring_view value_name = kDefaultStartupValueName);

// Enables or disables the HKCU\<subkey>\<value_name> startup entry.
// When enabled, quotes exe_path ("C:\...\PinNotes.exe") and rejects empty exe_path.
// When disabled, deletes the value and treats ERROR_FILE_NOT_FOUND as clean success.
bool set_run_on_startup(
    bool enabled,
    std::wstring_view exe_path,
    std::wstring_view subkey = kDefaultStartupRunSubkey,
    std::wstring_view value_name = kDefaultStartupValueName);

// Returns the full path of the current executable, handling paths longer than MAX_PATH.
std::wstring get_current_exe_path();

}  // namespace pin_notes::platform
