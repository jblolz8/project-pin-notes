#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace pin_notes::platform {

// Converts strict UTF-8 to UTF-16 via MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS).
// Preserves embedded NUL characters and rejects invalid UTF-8 or inputs exceeding INT_MAX.
std::optional<std::wstring> utf8_to_wide(std::string_view utf8);

// Converts strict UTF-16 to UTF-8 via WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS).
// Preserves embedded NUL characters and rejects lone UTF-16 surrogates or inputs exceeding INT_MAX.
std::optional<std::string> wide_to_utf8(std::wstring_view wide);

}  // namespace pin_notes::platform
