#pragma once

#include <string_view>

namespace pin_notes::platform {

// Validates href via core::is_safe_hyperlink_url and launches it with ShellExecuteW(L"open").
// Returns false without invoking ShellExecuteW on rejected or non-convertible URLs.
bool open_hyperlink(std::string_view href) noexcept;

}  // namespace pin_notes::platform
