#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <unknwn.h>

#include <cstddef>
#include <type_traits>
#include <utility>

namespace pin_notes::platform {

// Explicit validity predicate for kernel HANDLEs (both nullptr and INVALID_HANDLE_VALUE are invalid).
inline bool is_valid_handle(HANDLE handle) noexcept {
    return handle != nullptr && handle != INVALID_HANDLE_VALUE;
}

template <typename HandleT, typename Traits>
class UniqueWin32Resource {
public:
    UniqueWin32Resource() noexcept = default;

    explicit UniqueWin32Resource(HandleT handle) noexcept
        : handle_(Traits::is_valid(handle) ? handle : nullptr) {}

    ~UniqueWin32Resource() noexcept {
        reset();
    }

    UniqueWin32Resource(const UniqueWin32Resource&) = delete;
    UniqueWin32Resource& operator=(const UniqueWin32Resource&) = delete;

    UniqueWin32Resource(UniqueWin32Resource&& other) noexcept
        : handle_(other.release()) {}

    UniqueWin32Resource& operator=(UniqueWin32Resource&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    HandleT get() const noexcept {
        return Traits::is_valid(handle_) ? handle_ : nullptr;
    }

    explicit operator bool() const noexcept {
        return Traits::is_valid(handle_);
    }

    HandleT release() noexcept {
        HandleT old = handle_;
        handle_ = nullptr;
        return Traits::is_valid(old) ? old : nullptr;
    }

    void reset(HandleT new_handle = nullptr) noexcept {
        HandleT old = handle_;
        handle_ = Traits::is_valid(new_handle) ? new_handle : nullptr;
        if (Traits::is_valid(old) && old != handle_) {
            Traits::close(old);
        }
    }

    HandleT* put() noexcept {
        reset();
        return &handle_;
    }

    void swap(UniqueWin32Resource& other) noexcept {
        std::swap(handle_, other.handle_);
    }

private:
    HandleT handle_ = nullptr;
};

struct HandleTraits {
    static bool is_valid(HANDLE handle) noexcept {
        return is_valid_handle(handle);
    }

    static void close(HANDLE handle) noexcept {
        ::CloseHandle(handle);
    }
};

struct HIconTraits {
    static bool is_valid(HICON handle) noexcept {
        return handle != nullptr;
    }

    static void close(HICON handle) noexcept {
        ::DestroyIcon(handle);
    }
};

struct HMenuTraits {
    static bool is_valid(HMENU handle) noexcept {
        return handle != nullptr;
    }

    static void close(HMENU handle) noexcept {
        ::DestroyMenu(handle);
    }
};

struct RegKeyTraits {
    static bool is_valid(HKEY handle) noexcept {
        return handle != nullptr;
    }

    static void close(HKEY handle) noexcept {
        ::RegCloseKey(handle);
    }
};

struct GlobalMemTraits {
    static bool is_valid(HGLOBAL handle) noexcept {
        return handle != nullptr;
    }

    static void close(HGLOBAL handle) noexcept {
        ::GlobalFree(handle);
    }
};

template <typename T>
struct CoTaskMemTraits {
    static bool is_valid(T* ptr) noexcept {
        return ptr != nullptr;
    }

    static void close(T* ptr) noexcept {
        ::CoTaskMemFree(ptr);
    }
};

template <typename T>
inline constexpr bool is_delete_object_handle_v =
    std::is_same_v<T, HBRUSH> || std::is_same_v<T, HPEN> || std::is_same_v<T, HFONT> ||
    std::is_same_v<T, HBITMAP> || std::is_same_v<T, HRGN> || std::is_same_v<T, HPALETTE> ||
    std::is_same_v<T, HGDIOBJ>;

template <typename T>
struct GdiObjectTraits {
    static_assert(is_delete_object_handle_v<T>,
                  "UniqueGdiObject<T> requires a DeleteObject-compatible GDI handle "
                  "(HBRUSH, HPEN, HFONT, HBITMAP, HRGN, HPALETTE, or HGDIOBJ).");

    static bool is_valid(T handle) noexcept {
        return handle != nullptr;
    }

    static void close(T handle) noexcept {
        ::DeleteObject(handle);
    }
};

// Strictly for memory/created DCs from CreateCompatibleDC / CreateDC (NEVER GetDC / ReleaseDC).
struct MemoryDcTraits {
    static bool is_valid(HDC handle) noexcept {
        return handle != nullptr;
    }

    static void close(HDC handle) noexcept {
        ::DeleteDC(handle);
    }
};

struct HModuleTraits {
    static bool is_valid(HMODULE handle) noexcept {
        return handle != nullptr;
    }

    static void close(HMODULE handle) noexcept {
        ::FreeLibrary(handle);
    }
};

// Move-only RAII smart pointer for Win32/Direct2D/DirectWrite COM interfaces.
// Calls Release() on destruction/reset; put() resets any existing interface first so COM
// out-parameters never leak.
template <typename T>
class UniqueComPtr {
public:
    UniqueComPtr() noexcept = default;
    UniqueComPtr(std::nullptr_t) noexcept {}

    explicit UniqueComPtr(T* ptr) noexcept
        : ptr_(ptr) {}

    ~UniqueComPtr() noexcept {
        reset();
    }

    UniqueComPtr(const UniqueComPtr&) = delete;
    UniqueComPtr& operator=(const UniqueComPtr&) = delete;

    UniqueComPtr(UniqueComPtr&& other) noexcept
        : ptr_(other.release()) {}

    UniqueComPtr& operator=(UniqueComPtr&& other) noexcept {
        if (this != &other) {
            // Unconditionally release old even if ptr_ == other.ptr_: two distinct UniqueComPtr
            // owners hold separate COM refcounts (e.g. DWriteCreateFactory SHARED / QueryInterface).
            T* old = ptr_;
            ptr_ = other.release();
            if (old != nullptr) {
                old->Release();
            }
        }
        return *this;
    }

    T* get() const noexcept {
        return ptr_;
    }

    T* operator->() const noexcept {
        return ptr_;
    }

    T& operator*() const noexcept {
        return *ptr_;
    }

    explicit operator bool() const noexcept {
        return ptr_ != nullptr;
    }

    T* release() noexcept {
        T* old = ptr_;
        ptr_ = nullptr;
        return old;
    }

    // Adopts new_ptr and releases any previously held interface; same-pointer reset is a no-op.
    void reset(T* new_ptr = nullptr) noexcept {
        T* old = ptr_;
        ptr_ = new_ptr;
        if (old != nullptr && old != ptr_) {
            old->Release();
        }
    }

    T** put() noexcept {
        reset();
        return &ptr_;
    }

    void** put_void() noexcept {
        reset();
        return reinterpret_cast<void**>(&ptr_);
    }

    void swap(UniqueComPtr& other) noexcept {
        std::swap(ptr_, other.ptr_);
    }

private:
    T* ptr_ = nullptr;
};

using UniqueHandle = UniqueWin32Resource<HANDLE, HandleTraits>;
using UniqueHIcon = UniqueWin32Resource<HICON, HIconTraits>;
using UniqueHMenu = UniqueWin32Resource<HMENU, HMenuTraits>;
using UniqueHModule = UniqueWin32Resource<HMODULE, HModuleTraits>;
using UniqueRegKey = UniqueWin32Resource<HKEY, RegKeyTraits>;
using UniqueGlobalMem = UniqueWin32Resource<HGLOBAL, GlobalMemTraits>;
using UniqueMemoryDc = UniqueWin32Resource<HDC, MemoryDcTraits>;

template <typename T>
using UniqueCoTaskMem = UniqueWin32Resource<T*, CoTaskMemTraits<T>>;

template <typename T>
using UniqueGdiObject = UniqueWin32Resource<T, GdiObjectTraits<T>>;

// Move-only RAII guard ensuring STA COM initialization (COINIT_APARTMENTTHREADED |
// COINIT_DISABLE_OLE1DDE) on the owning thread. Returns false if the thread is already
// initialized in an incompatible apartment model (e.g. RPC_E_CHANGED_MODE / MTA).
// Must be destroyed or reset on the same thread that called init().
class ScopedStaCom {
public:
    ScopedStaCom() noexcept = default;
    ~ScopedStaCom() noexcept { reset(); }

    ScopedStaCom(const ScopedStaCom&) = delete;
    ScopedStaCom& operator=(const ScopedStaCom&) = delete;

    ScopedStaCom(ScopedStaCom&& other) noexcept : acquired_(other.acquired_) {
        other.acquired_ = false;
    }

    ScopedStaCom& operator=(ScopedStaCom&& other) noexcept {
        if (this != &other) {
            reset();
            acquired_ = other.acquired_;
            other.acquired_ = false;
        }
        return *this;
    }

    bool init() noexcept {
        if (acquired_) {
            return true;
        }
        const HRESULT hr =
            ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        if (hr == S_OK || hr == S_FALSE) {
            acquired_ = true;
            return true;
        }
        return false;
    }

    void reset() noexcept {
        if (acquired_) {
            ::CoUninitialize();
            acquired_ = false;
        }
    }

    explicit operator bool() const noexcept { return acquired_; }

private:
    bool acquired_ = false;
};

}  // namespace pin_notes::platform
