#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace pin_notes::platform {

// Injectable Win32 clipboard operations so automated tests verify RAII ownership transfer
// without touching the real OS clipboard.
struct ClipboardOps {
    std::function<HGLOBAL(UINT flags, SIZE_T bytes)> global_alloc;
    std::function<void*(HGLOBAL mem)> global_lock;
    std::function<BOOL(HGLOBAL mem)> global_unlock;
    std::function<HGLOBAL(HGLOBAL mem)> global_free;
    std::function<BOOL(HWND owner)> open_clipboard;
    std::function<BOOL()> empty_clipboard;
    std::function<HANDLE(UINT format, HANDLE mem)> set_clipboard_data;
    std::function<BOOL()> close_clipboard;
};

// Converts UTF-8 text into CRLF-normalized UTF-16 ready for CF_UNICODETEXT.
// Returns std::nullopt on invalid UTF-8.
std::optional<std::wstring> prepare_clipboard_utf16_text(std::string_view utf8_text);

// Copies UTF-8 text to the Windows clipboard as CF_UNICODETEXT using injectable ops.
bool copy_utf8_to_clipboard(HWND owner,
                            std::string_view utf8_text,
                            const ClipboardOps& ops) noexcept;

// Copies UTF-8 text to the real Windows clipboard as CF_UNICODETEXT.
bool copy_utf8_to_clipboard(HWND owner, std::string_view utf8_text) noexcept;

}  // namespace pin_notes::platform
