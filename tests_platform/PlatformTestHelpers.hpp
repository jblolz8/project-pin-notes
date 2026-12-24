#pragma once

#include "platform/Win32Handles.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace pin_notes::test_platform {

inline std::uint64_t next_test_nonce() noexcept {
    static std::atomic<std::uint64_t> counter{1};
    return counter.fetch_add(1, std::memory_order_relaxed);
}

inline std::wstring query_temp_dir_root() {
    const DWORD required = ::GetTempPathW(0, nullptr);
    if (required == 0) {
        return {};
    }
    std::wstring buf(static_cast<std::size_t>(required), L'\0');
    const DWORD written = ::GetTempPathW(required, buf.data());
    if (written == 0 || written >= required) {
        return {};
    }
    buf.resize(static_cast<std::size_t>(written));
    while (!buf.empty() && (buf.back() == L'\\' || buf.back() == L'/')) {
        buf.pop_back();
    }
    return buf;
}

inline void remove_tree_recursive_safe(const std::wstring& dir) noexcept {
    if (dir.empty()) {
        return;
    }
    const std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE find = ::FindFirstFileW(pattern.c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring_view name(fd.cFileName);
            if (name == L"." || name == L"..") {
                continue;
            }
            const std::wstring child = dir + L"\\" + std::wstring(name);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                    ::RemoveDirectoryW(child.c_str());
                } else {
                    remove_tree_recursive_safe(child);
                }
            } else {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0) {
                    ::SetFileAttributesW(child.c_str(),
                                         fd.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
                }
                ::DeleteFileW(child.c_str());
            }
        } while (::FindNextFileW(find, &fd) != FALSE);
        ::FindClose(find);
    }
    ::RemoveDirectoryW(dir.c_str());
}

// Reparse-point-safe RAII temporary directory using dynamic GetTempPathW sizing.
class ScopedTempDir {
public:
    explicit ScopedTempDir(std::wstring_view tag) {
        const std::wstring temp_root = query_temp_dir_root();
        if (temp_root.empty()) {
            return;
        }
        const DWORD pid = ::GetCurrentProcessId();
        for (int attempt = 0; attempt < 32; ++attempt) {
            const std::wstring candidate = temp_root + L"\\PinNotes_S31_" + std::wstring(tag) +
                                           L"_" + std::to_wstring(pid) + L"_" +
                                           std::to_wstring(next_test_nonce());
            if (::CreateDirectoryW(candidate.c_str(), nullptr) != FALSE) {
                path_ = candidate;
                return;
            }
            if (::GetLastError() != ERROR_ALREADY_EXISTS) {
                return;
            }
        }
    }

    ~ScopedTempDir() noexcept {
        if (!path_.empty()) {
            remove_tree_recursive_safe(path_);
        }
    }

    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;
    ScopedTempDir(ScopedTempDir&&) = delete;
    ScopedTempDir& operator=(ScopedTempDir&&) = delete;

    bool valid() const noexcept { return !path_.empty(); }
    bool ok() const noexcept { return !path_.empty(); }
    const std::wstring& path() const noexcept { return path_; }

    std::wstring create_subdir(std::wstring_view name) const {
        if (path_.empty() || name.empty()) {
            return {};
        }
        const std::wstring full = path_ + L"\\" + std::wstring(name);
        if (::CreateDirectoryW(full.c_str(), nullptr) == FALSE) {
            return {};
        }
        return full;
    }

private:
    std::wstring path_;
};

// Strictly hidden WS_POPUP message-only-like window (never passes WS_VISIBLE or ShowWindow).
class ScopedHiddenWindow {
public:
    explicit ScopedHiddenWindow(std::wstring_view tag) {
        HINSTANCE hinst = ::GetModuleHandleW(nullptr);
        class_name_ = L"PinNotes_S31_HiddenWin_" + std::wstring(tag) + L"_" +
                      std::to_wstring(::GetCurrentProcessId()) + L"_" +
                      std::to_wstring(next_test_nonce());

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = ::DefWindowProcW;
        wc.hInstance = hinst;
        wc.lpszClassName = class_name_.c_str();

        atom_ = ::RegisterClassExW(&wc);
        if (atom_ == 0) {
            return;
        }
        hwnd_ = ::CreateWindowExW(0, class_name_.c_str(), class_name_.c_str(), WS_POPUP, 0, 0, 0,
                                  0, nullptr, nullptr, hinst, nullptr);
    }

    ~ScopedHiddenWindow() noexcept {
        if (hwnd_ != nullptr) {
            ::DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
        if (atom_ != 0) {
            ::UnregisterClassW(class_name_.c_str(), ::GetModuleHandleW(nullptr));
            atom_ = 0;
        }
    }

    ScopedHiddenWindow(const ScopedHiddenWindow&) = delete;
    ScopedHiddenWindow& operator=(const ScopedHiddenWindow&) = delete;
    ScopedHiddenWindow(ScopedHiddenWindow&&) = delete;
    ScopedHiddenWindow& operator=(ScopedHiddenWindow&&) = delete;

    bool valid() const noexcept { return hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE; }
    HWND hwnd() const noexcept { return hwnd_; }

private:
    std::wstring class_name_;
    ATOM atom_ = 0;
    HWND hwnd_ = nullptr;
};

inline platform::UniqueComPtr<ID2D1Factory> create_d2d_factory() noexcept {
    platform::UniqueComPtr<ID2D1Factory> factory{};
    const HRESULT hr = ::D2D1CreateFactory(
        D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, factory.put_void());
    if (FAILED(hr) || !factory) {
        return {};
    }
    return factory;
}

inline platform::UniqueComPtr<IDWriteFactory> create_dwrite_factory() noexcept {
    platform::UniqueComPtr<IUnknown> raw{};
    const HRESULT hr = ::DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), raw.put());
    if (FAILED(hr) || !raw) {
        return {};
    }
    return platform::UniqueComPtr<IDWriteFactory>(static_cast<IDWriteFactory*>(raw.release()));
}

inline bool write_file_bytes(const std::wstring& path, std::string_view data) noexcept {
    platform::UniqueHandle handle(::CreateFileW(
        path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!handle) {
        return false;
    }
    std::size_t total_written = 0;
    while (total_written < data.size()) {
        const std::size_t remaining = data.size() - total_written;
        const DWORD chunk =
            static_cast<DWORD>(std::min<std::size_t>(remaining, static_cast<std::size_t>(65536)));
        DWORD written = 0;
        if (::WriteFile(handle.get(), data.data() + total_written, chunk, &written, nullptr) ==
                FALSE ||
            written == 0) {
            return false;
        }
        total_written += written;
    }
    return true;
}

inline LPARAM pack_client_lparam(int x, int y) noexcept {
    return MAKELPARAM(static_cast<WORD>(static_cast<short>(x)),
                      static_cast<WORD>(static_cast<short>(y)));
}

// Non-copyable top-down 32-bpp BI_RGB offscreen DIB for deterministic headless paint tests.
struct OffscreenDib {
    int w = 0;
    int h = 0;
    platform::UniqueMemoryDc dc{};
    platform::UniqueGdiObject<HBITMAP> bmp{};
    HGDIOBJ old_bmp = nullptr;
    std::uint32_t* pixels = nullptr;

    OffscreenDib(int width, int height) noexcept : w(width), h(height) {
        dc.reset(::CreateCompatibleDC(nullptr));
        if (!dc || w <= 0 || h <= 0) {
            return;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        bmp.reset(::CreateDIBSection(dc.get(), &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
        if (!bmp || bits == nullptr) {
            return;
        }
        pixels = static_cast<std::uint32_t*>(bits);
        old_bmp = ::SelectObject(dc.get(), bmp.get());
    }

    ~OffscreenDib() noexcept {
        if (dc && old_bmp != nullptr) {
            ::SelectObject(dc.get(), old_bmp);
        }
    }

    OffscreenDib(const OffscreenDib&) = delete;
    OffscreenDib& operator=(const OffscreenDib&) = delete;
    OffscreenDib(OffscreenDib&&) = delete;
    OffscreenDib& operator=(OffscreenDib&&) = delete;

    bool valid() const noexcept { return dc && bmp && pixels != nullptr && old_bmp != nullptr; }

    std::uint32_t rgb_at(int x, int y) const noexcept {
        const std::size_t idx =
            static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
            static_cast<std::size_t>(x);
        return pixels[idx] & 0x00FFFFFFu;
    }
};

}  // namespace pin_notes::test_platform
