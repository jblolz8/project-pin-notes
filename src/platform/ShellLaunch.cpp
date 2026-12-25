#include "platform/ShellLaunch.hpp"

#include "core/TextUtils.hpp"
#include "platform/Utf8Win32.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include <cstdint>

namespace pin_notes::platform {

bool open_hyperlink(std::string_view href) noexcept {
    try {
        if (!core::is_safe_hyperlink_url(href)) {
            return false;
        }
        const auto wide = utf8_to_wide(href);
        if (!wide || wide->empty()) {
            return false;
        }
        const HINSTANCE result =
            ::ShellExecuteW(nullptr, L"open", wide->c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return reinterpret_cast<std::intptr_t>(result) > 32;
    } catch (...) {
        return false;
    }
}

}  // namespace pin_notes::platform
