#include "platform/StartupRegistry.hpp"
#include "platform/Win32Handles.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#include <limits>
#include <string>
#include <string_view>

namespace pin_notes::platform {

namespace {

bool is_valid_reg_token(std::wstring_view text) noexcept {
    return !text.empty() && text.find(L'\0') == std::wstring_view::npos;
}

}  // namespace

bool is_run_on_startup_enabled(std::wstring_view subkey, std::wstring_view value_name) {
    if (!is_valid_reg_token(subkey) || !is_valid_reg_token(value_name)) {
        return false;
    }

    const std::wstring subkey_str(subkey);
    const std::wstring name_str(value_name);

    UniqueRegKey key{};
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, subkey_str.c_str(), 0, KEY_QUERY_VALUE, key.put()) !=
        ERROR_SUCCESS) {
        return false;
    }

    DWORD type = 0;
    DWORD byte_len = 0;
    const LSTATUS probe =
        ::RegQueryValueExW(key.get(), name_str.c_str(), nullptr, &type, nullptr, &byte_len);
    if (probe != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || byte_len == 0) {
        return false;
    }

    std::wstring buf((byte_len / sizeof(wchar_t)) + 1, L'\0');
    DWORD actual_bytes = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
    if (::RegQueryValueExW(key.get(), name_str.c_str(), nullptr, &type,
                           reinterpret_cast<LPBYTE>(buf.data()), &actual_bytes) != ERROR_SUCCESS) {
        return false;
    }

    const std::size_t wchar_count = actual_bytes / sizeof(wchar_t);
    buf.resize(wchar_count);
    const std::size_t nul_pos = buf.find(L'\0');
    if (nul_pos != std::wstring::npos) {
        buf.resize(nul_pos);
    }
    return !buf.empty();
}

bool set_run_on_startup(bool enabled,
                        std::wstring_view exe_path,
                        std::wstring_view subkey,
                        std::wstring_view value_name) {
    if (!is_valid_reg_token(subkey) || !is_valid_reg_token(value_name)) {
        return false;
    }

    const std::wstring subkey_str(subkey);
    const std::wstring name_str(value_name);

    if (enabled) {
        if (!is_valid_reg_token(exe_path)) {
            return false;
        }

        std::wstring quoted;
        if (exe_path.size() >= 2 && exe_path.front() == L'"' && exe_path.back() == L'"') {
            const std::wstring_view inner = exe_path.substr(1, exe_path.size() - 2);
            if (inner.empty() || inner.find(L'"') != std::wstring_view::npos) {
                return false;
            }
            quoted.assign(exe_path);
        } else {
            if (exe_path.find(L'"') != std::wstring_view::npos) {
                return false;
            }
            quoted.reserve(exe_path.size() + 2);
            quoted.push_back(L'"');
            quoted.append(exe_path);
            quoted.push_back(L'"');
        }

        const std::size_t byte_size = (quoted.size() + 1) * sizeof(wchar_t);
        if (byte_size > static_cast<std::size_t>(std::numeric_limits<DWORD>::max())) {
            return false;
        }

        UniqueRegKey key{};
        if (::RegCreateKeyExW(HKEY_CURRENT_USER, subkey_str.c_str(), 0, nullptr, 0, KEY_SET_VALUE,
                              nullptr, key.put(), nullptr) != ERROR_SUCCESS) {
            return false;
        }

        return ::RegSetValueExW(key.get(), name_str.c_str(), 0, REG_SZ,
                                reinterpret_cast<const BYTE*>(quoted.c_str()),
                                static_cast<DWORD>(byte_size)) == ERROR_SUCCESS;
    }

    UniqueRegKey key{};
    const LSTATUS open_status =
        ::RegOpenKeyExW(HKEY_CURRENT_USER, subkey_str.c_str(), 0, KEY_SET_VALUE, key.put());
    if (open_status == ERROR_FILE_NOT_FOUND) {
        return true;
    }
    if (open_status != ERROR_SUCCESS) {
        return false;
    }

    const LSTATUS del_status = ::RegDeleteValueW(key.get(), name_str.c_str());
    return del_status == ERROR_SUCCESS || del_status == ERROR_FILE_NOT_FOUND;
}

std::wstring get_current_exe_path() {
    constexpr std::size_t kMaxPathCap = 65536;
    std::size_t cap = MAX_PATH;

    while (cap <= kMaxPathCap) {
        std::wstring buf(cap, L'\0');
        ::SetLastError(0);
        const DWORD len = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        const DWORD err = ::GetLastError();
        if (len < buf.size() && err != ERROR_INSUFFICIENT_BUFFER) {
            buf.resize(len);
            return buf;
        }
        if (cap == kMaxPathCap) {
            break;
        }
        cap = (cap > kMaxPathCap / 2) ? kMaxPathCap : (cap * 2);
    }

    return {};
}

}  // namespace pin_notes::platform
