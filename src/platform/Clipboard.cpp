#include "platform/Clipboard.hpp"

#include "core/TextUtils.hpp"
#include "platform/Utf8Win32.hpp"

#include <cstring>
#include <limits>
#include <utility>

namespace pin_notes::platform {

namespace {

struct ScopedClipboard {
    const ClipboardOps* ops = nullptr;
    bool open = false;

    ScopedClipboard(const ClipboardOps& cb_ops, HWND owner) noexcept
        : ops(&cb_ops),
          open(cb_ops.open_clipboard ? (cb_ops.open_clipboard(owner) != FALSE) : false) {}

    ~ScopedClipboard() noexcept {
        if (open && ops != nullptr && ops->close_clipboard) {
            (void)ops->close_clipboard();
        }
    }

    ScopedClipboard(const ScopedClipboard&) = delete;
    ScopedClipboard& operator=(const ScopedClipboard&) = delete;
};

struct ScopedGlobalMem {
    const ClipboardOps* ops = nullptr;
    HGLOBAL mem = nullptr;

    ScopedGlobalMem(const ClipboardOps& cb_ops, HGLOBAL h) noexcept : ops(&cb_ops), mem(h) {}

    ~ScopedGlobalMem() noexcept {
        if (mem != nullptr && ops != nullptr && ops->global_free) {
            (void)ops->global_free(mem);
        }
    }

    HGLOBAL release() noexcept {
        HGLOBAL h = mem;
        mem = nullptr;
        return h;
    }

    ScopedGlobalMem(const ScopedGlobalMem&) = delete;
    ScopedGlobalMem& operator=(const ScopedGlobalMem&) = delete;
};

struct ScopedGlobalLock {
    const ClipboardOps* ops = nullptr;
    HGLOBAL mem = nullptr;
    void* ptr = nullptr;

    ScopedGlobalLock(const ClipboardOps& cb_ops, HGLOBAL h) noexcept
        : ops(&cb_ops),
          mem(h),
          ptr((h != nullptr && cb_ops.global_lock) ? cb_ops.global_lock(h) : nullptr) {}

    ~ScopedGlobalLock() noexcept {
        if (mem != nullptr && ptr != nullptr && ops != nullptr && ops->global_unlock) {
            (void)ops->global_unlock(mem);
        }
    }

    ScopedGlobalLock(const ScopedGlobalLock&) = delete;
    ScopedGlobalLock& operator=(const ScopedGlobalLock&) = delete;
};

}  // namespace

std::optional<std::wstring> prepare_clipboard_utf16_text(std::string_view utf8_text) {
    if (utf8_text.empty()) {
        return std::wstring{};
    }
    const std::string crlf = core::restore_from_cr(utf8_text, core::LineEnding::Crlf);
    return utf8_to_wide(crlf);
}

bool copy_utf8_to_clipboard(HWND owner,
                            std::string_view utf8_text,
                            const ClipboardOps& ops) noexcept {
    try {
        if (!ops.global_alloc || !ops.global_lock || !ops.global_unlock || !ops.global_free ||
            !ops.open_clipboard || !ops.empty_clipboard || !ops.set_clipboard_data ||
            !ops.close_clipboard) {
            return false;
        }

        const auto wide_opt = prepare_clipboard_utf16_text(utf8_text);
        if (!wide_opt.has_value()) {
            return false;
        }
        const std::wstring& wide = *wide_opt;

        const std::size_t wchar_count = wide.size() + 1u;
        if (wchar_count > (std::numeric_limits<SIZE_T>::max() / sizeof(wchar_t))) {
            return false;
        }
        const SIZE_T byte_count = static_cast<SIZE_T>(wchar_count) * sizeof(wchar_t);

        ScopedGlobalMem mem(ops, ops.global_alloc(GMEM_MOVEABLE, byte_count));
        if (mem.mem == nullptr) {
            return false;
        }
        {
            ScopedGlobalLock lock(ops, mem.mem);
            if (lock.ptr == nullptr) {
                return false;
            }
            if (!wide.empty()) {
                std::memcpy(lock.ptr, wide.data(), wide.size() * sizeof(wchar_t));
            }
            static_cast<wchar_t*>(lock.ptr)[wide.size()] = L'\0';
        }

        ScopedClipboard clip(ops, owner);
        if (!clip.open) {
            return false;
        }
        if (ops.empty_clipboard() == FALSE) {
            return false;
        }
        if (ops.set_clipboard_data(CF_UNICODETEXT, mem.mem) == nullptr) {
            return false;
        }
        (void)mem.release();  // OS owns HGLOBAL once SetClipboardData succeeds.
        return true;
    } catch (...) {
        return false;
    }
}

bool copy_utf8_to_clipboard(HWND owner, std::string_view utf8_text) noexcept {
    try {
        static const ClipboardOps kWin32Ops{
            [](UINT flags, SIZE_T bytes) -> HGLOBAL { return ::GlobalAlloc(flags, bytes); },
            [](HGLOBAL mem) -> void* { return ::GlobalLock(mem); },
            [](HGLOBAL mem) -> BOOL { return ::GlobalUnlock(mem); },
            [](HGLOBAL mem) -> HGLOBAL { return ::GlobalFree(mem); },
            [](HWND hwnd) -> BOOL { return ::OpenClipboard(hwnd); },
            []() -> BOOL { return ::EmptyClipboard(); },
            [](UINT format, HANDLE mem) -> HANDLE { return ::SetClipboardData(format, mem); },
            []() -> BOOL { return ::CloseClipboard(); },
        };
        return copy_utf8_to_clipboard(owner, utf8_text, kWin32Ops);
    } catch (...) {
        return false;
    }
}

}  // namespace pin_notes::platform
