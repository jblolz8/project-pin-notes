#include "TestFramework.hpp"

#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "platform/WindowLayerManager.hpp"
#include "ui/BorderlessChrome.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>

#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using namespace pin_notes::core;
using namespace pin_notes::platform;
using namespace pin_notes::ui;

LRESULT CALLBACK test_hidden_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

const wchar_t* ensure_test_window_class() {
    static const wchar_t* kClassName = L"PinNotesSlice22HiddenTestWindowClass";
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &test_hidden_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = kClassName;
        if (::RegisterClassExW(&wc) != 0 || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            registered = true;
        }
    }
    return kClassName;
}

class ScopedHiddenWindow {
public:
    ScopedHiddenWindow(int x, int y, int width, int height,
                       DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU,
                       DWORD ex_style = 0) {
        const wchar_t* cls = ensure_test_window_class();
        hwnd_ = ::CreateWindowExW(ex_style, cls, L"PinNotesHiddenTest", style,
                                  x, y, width, height, nullptr, nullptr,
                                  ::GetModuleHandleW(nullptr), nullptr);
    }

    ~ScopedHiddenWindow() {
        destroy();
    }

    ScopedHiddenWindow(const ScopedHiddenWindow&) = delete;
    ScopedHiddenWindow& operator=(const ScopedHiddenWindow&) = delete;

    HWND hwnd() const noexcept {
        return hwnd_;
    }

    void destroy() noexcept {
        if (hwnd_ != nullptr) {
            if (::IsWindow(hwnd_) != FALSE) {
                ::DestroyWindow(hwnd_);
            }
            hwnd_ = nullptr;
        }
    }

private:
    HWND hwnd_ = nullptr;
};

LPARAM pack_screen_point(int x, int y) noexcept {
    const auto lx = static_cast<WORD>(static_cast<short>(x));
    const auto ly = static_cast<WORD>(static_cast<short>(y));
    return MAKELPARAM(lx, ly);
}

enum class SeamEventKind { PosChanging, NcCalcSize, Size };

struct SeamEvent {
    SeamEventKind kind{};
    bool pos_mutated = false;
    UINT pos_out_flags = 0;
    LRESULT nc_ret = 0;
    RECT nc_out_rgrc0{};
    int size_w = 0;
    int size_h = 0;
};

struct CoupledSeamSpy {
    WindowLayerManager* mgr = nullptr;
    std::vector<SeamEvent> events;
};

LRESULT CALLBACK coupled_seam_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    auto* spy = reinterpret_cast<CoupledSeamSpy*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_WINDOWPOSCHANGING: {
            if (spy != nullptr && spy->mgr != nullptr && lparam != 0) {
                auto* pos = reinterpret_cast<WINDOWPOS*>(lparam);
                const HWND in_insert = pos->hwndInsertAfter;
                const UINT in_flags = pos->flags;
                spy->mgr->handle_window_pos_changing(pos);
                const bool mutated = (pos->hwndInsertAfter != in_insert) || (pos->flags != in_flags);
                SeamEvent ev{};
                ev.kind = SeamEventKind::PosChanging;
                ev.pos_mutated = mutated;
                ev.pos_out_flags = pos->flags;
                spy->events.push_back(ev);
                return 0;
            }
            break;
        }
        case WM_NCCALCSIZE: {
            const LRESULT ret = handle_nc_calc_size(hwnd, wparam, lparam);
            if (spy != nullptr && wparam == static_cast<WPARAM>(TRUE) && lparam != 0) {
                const auto* params = reinterpret_cast<const NCCALCSIZE_PARAMS*>(lparam);
                SeamEvent ev{};
                ev.kind = SeamEventKind::NcCalcSize;
                ev.nc_ret = ret;
                ev.nc_out_rgrc0 = params->rgrc[0];
                spy->events.push_back(ev);
            }
            return ret;
        }
        case WM_SIZE: {
            if (spy != nullptr) {
                SeamEvent ev{};
                ev.kind = SeamEventKind::Size;
                ev.size_w = static_cast<int>(LOWORD(lparam));
                ev.size_h = static_cast<int>(HIWORD(lparam));
                spy->events.push_back(ev);
            }
            break;
        }
        default:
            break;
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

const wchar_t* ensure_coupled_window_class() {
    static const wchar_t* kClassName = L"PinNotesSlice22CoupledSeamTestClass";
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &coupled_seam_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = kClassName;
        if (::RegisterClassExW(&wc) != 0 || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            registered = true;
        }
    }
    return kClassName;
}

class ScopedCoupledWindow {
public:
    ScopedCoupledWindow(int x, int y, int width, int height,
                        DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU,
                        DWORD ex_style = 0) {
        const wchar_t* cls = ensure_coupled_window_class();
        hwnd_ = ::CreateWindowExW(ex_style, cls, L"PinNotesCoupledSeamTest", style,
                                  x, y, width, height, nullptr, nullptr,
                                  ::GetModuleHandleW(nullptr), nullptr);
    }

    ~ScopedCoupledWindow() {
        destroy();
    }

    ScopedCoupledWindow(const ScopedCoupledWindow&) = delete;
    ScopedCoupledWindow& operator=(const ScopedCoupledWindow&) = delete;

    HWND hwnd() const noexcept {
        return hwnd_;
    }

    void attach_spy(CoupledSeamSpy* spy) noexcept {
        if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(spy));
        }
    }

    void destroy() noexcept {
        if (hwnd_ != nullptr) {
            if (::IsWindow(hwnd_) != FALSE) {
                ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
                ::DestroyWindow(hwnd_);
            }
            hwnd_ = nullptr;
        }
    }

private:
    HWND hwnd_ = nullptr;
};

}  // namespace

// ============================================================================
// 1. Win32Handles RAII Tests
// ============================================================================

TEST(Win32Handles, MoveOnlyTraitsForAllWrappers) {
    static_assert(!std::is_copy_constructible_v<UniqueHandle>);
    static_assert(!std::is_copy_assignable_v<UniqueHandle>);
    static_assert(std::is_move_constructible_v<UniqueHandle>);
    static_assert(std::is_move_assignable_v<UniqueHandle>);

    static_assert(!std::is_copy_constructible_v<UniqueHIcon>);
    static_assert(!std::is_copy_assignable_v<UniqueHIcon>);
    static_assert(std::is_move_constructible_v<UniqueHIcon>);
    static_assert(std::is_move_assignable_v<UniqueHIcon>);

    static_assert(!std::is_copy_constructible_v<UniqueHMenu>);
    static_assert(!std::is_copy_assignable_v<UniqueHMenu>);
    static_assert(std::is_move_constructible_v<UniqueHMenu>);
    static_assert(std::is_move_assignable_v<UniqueHMenu>);

    static_assert(!std::is_copy_constructible_v<UniqueRegKey>);
    static_assert(!std::is_copy_assignable_v<UniqueRegKey>);
    static_assert(std::is_move_constructible_v<UniqueRegKey>);
    static_assert(std::is_move_assignable_v<UniqueRegKey>);

    static_assert(!std::is_copy_constructible_v<UniqueCoTaskMem<wchar_t>>);
    static_assert(!std::is_copy_assignable_v<UniqueCoTaskMem<wchar_t>>);
    static_assert(std::is_move_constructible_v<UniqueCoTaskMem<wchar_t>>);
    static_assert(std::is_move_assignable_v<UniqueCoTaskMem<wchar_t>>);

    static_assert(!std::is_copy_constructible_v<UniqueGdiObject<HBRUSH>>);
    static_assert(!std::is_copy_assignable_v<UniqueGdiObject<HBRUSH>>);
    static_assert(std::is_move_constructible_v<UniqueGdiObject<HBRUSH>>);
    static_assert(std::is_move_assignable_v<UniqueGdiObject<HBRUSH>>);

    CHECK(true);
}

TEST(Win32Handles, UniqueHandle_NullAndInvalidHandleValueAndLifecycle) {
    CHECK(!is_valid_handle(nullptr));
    CHECK(!is_valid_handle(INVALID_HANDLE_VALUE));

    UniqueHandle empty{};
    CHECK(!static_cast<bool>(empty));
    CHECK(empty.get() == nullptr);
    CHECK(empty.release() == nullptr);

    // INVALID_HANDLE_VALUE must be treated as invalid and never passed to CloseHandle.
    UniqueHandle invalid{INVALID_HANDLE_VALUE};
    CHECK(!static_cast<bool>(invalid));
    CHECK(invalid.get() == nullptr);
    invalid.reset(INVALID_HANDLE_VALUE);
    CHECK(!static_cast<bool>(invalid));

    // Real kernel handle lifecycle.
    HANDLE raw_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    REQUIRE(is_valid_handle(raw_event));
    UniqueHandle ev{raw_event};
    CHECK(static_cast<bool>(ev));
    CHECK(ev.get() == raw_event);

    // Self-move and self-reset must keep the handle valid and open.
    UniqueHandle& ev_alias = ev;
    ev = std::move(ev_alias);
    CHECK(static_cast<bool>(ev));
    CHECK(ev.get() == raw_event);
    ev.reset(raw_event);
    CHECK(static_cast<bool>(ev));
    CHECK(ev.get() == raw_event);
    CHECK(::SetEvent(ev.get()) != FALSE);

    // Move construct & move assign.
    UniqueHandle moved{std::move(ev)};
    CHECK(!static_cast<bool>(ev));
    CHECK(ev.get() == nullptr);
    CHECK(static_cast<bool>(moved));
    CHECK(moved.get() == raw_event);

    // put() populates out-param cleanly and destroys prior handle.
    UniqueHandle dup{};
    const BOOL ok = ::DuplicateHandle(::GetCurrentProcess(), moved.get(),
                                      ::GetCurrentProcess(), dup.put(),
                                      0, FALSE, DUPLICATE_SAME_ACCESS);
    REQUIRE(ok != FALSE);
    CHECK(static_cast<bool>(dup));
    CHECK(dup.get() != nullptr);
    CHECK(dup.get() != moved.get());

    // release() transfers ownership back to caller.
    HANDLE released = dup.release();
    CHECK(!static_cast<bool>(dup));
    CHECK(is_valid_handle(released));
    UniqueHandle reowned{released};
    CHECK(reowned.get() == released);
    reowned.reset();
    CHECK(!static_cast<bool>(reowned));
}

TEST(Win32Handles, IconMenuRegKeyCoTaskMemAndGdiWrappers) {
    // UniqueHIcon
    HICON sys_icon = ::LoadIconW(nullptr, IDI_APPLICATION);
    REQUIRE(sys_icon != nullptr);
    UniqueHIcon icon{::CopyIcon(sys_icon)};
    CHECK(static_cast<bool>(icon));
    UniqueHIcon icon2{std::move(icon)};
    CHECK(!static_cast<bool>(icon));
    CHECK(static_cast<bool>(icon2));
    UniqueHIcon& icon2_ref = icon2;
    icon2 = std::move(icon2_ref);
    CHECK(static_cast<bool>(icon2));

    // UniqueHMenu
    UniqueHMenu menu{::CreatePopupMenu()};
    REQUIRE(static_cast<bool>(menu));
    CHECK(::IsMenu(menu.get()) != FALSE);
    UniqueHMenu menu2{};
    menu2 = std::move(menu);
    CHECK(!static_cast<bool>(menu));
    CHECK(::IsMenu(menu2.get()) != FALSE);
    menu2.reset();
    CHECK(!static_cast<bool>(menu2));

    // UniqueRegKey (strictly read-only open of standard Windows subkey; never touches Run)
    UniqueRegKey key{};
    const LSTATUS reg_status = ::RegOpenKeyExW(
        HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion", 0, KEY_READ, key.put());
    CHECK_EQ(reg_status, ERROR_SUCCESS);
    CHECK(static_cast<bool>(key));
    UniqueRegKey key2{std::move(key)};
    CHECK(!static_cast<bool>(key));
    CHECK(static_cast<bool>(key2));

    // UniqueCoTaskMem<wchar_t>
    UniqueCoTaskMem<wchar_t> roaming_path{};
    const HRESULT hr = ::SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, roaming_path.put());
    CHECK(SUCCEEDED(hr));
    CHECK(static_cast<bool>(roaming_path));
    CHECK(roaming_path.get() != nullptr);
    CHECK(roaming_path.get()[0] != L'\0');
    UniqueCoTaskMem<wchar_t> roaming_moved{std::move(roaming_path)};
    CHECK(!static_cast<bool>(roaming_path));
    CHECK(static_cast<bool>(roaming_moved));

    // UniqueGdiObject<HBRUSH / HPEN / HFONT>
    UniqueGdiObject<HBRUSH> brush{::CreateSolidBrush(RGB(192, 192, 192))};
    REQUIRE(static_cast<bool>(brush));
    CHECK_EQ(::GetObjectType(brush.get()), static_cast<DWORD>(OBJ_BRUSH));
    UniqueGdiObject<HBRUSH> brush2{std::move(brush)};
    CHECK(!static_cast<bool>(brush));
    CHECK_EQ(::GetObjectType(brush2.get()), static_cast<DWORD>(OBJ_BRUSH));

    UniqueGdiObject<HPEN> pen{::CreatePen(PS_SOLID, 1, RGB(0, 0, 128))};
    REQUIRE(static_cast<bool>(pen));
    CHECK_EQ(::GetObjectType(pen.get()), static_cast<DWORD>(OBJ_PEN));

    UniqueGdiObject<HFONT> font{::CreateFontW(
        -16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI")};
    REQUIRE(static_cast<bool>(font));
    CHECK_EQ(::GetObjectType(font.get()), static_cast<DWORD>(OBJ_FONT));
}

// ============================================================================
// 2. Utf8Win32 Conversion Tests
// ============================================================================

TEST(Utf8Win32, EmptyAsciiUnicodeAndEmbeddedNulRoundTrip) {
    // Empty strings.
    const auto empty_w = utf8_to_wide("");
    REQUIRE(empty_w.has_value());
    CHECK(empty_w->empty());

    const auto empty_u8 = wide_to_utf8(L"");
    REQUIRE(empty_u8.has_value());
    CHECK(empty_u8->empty());

    // ASCII + multi-byte BMP + 4-byte emoji (surrogate pairs in UTF-16).
    const std::string sample = "Pin Notes: caf\xC3\xA9 \xE7\xAD\x86\xE8\xA8\x98 \xF0\x9F\x93\x8C\xF0\x9F\x93\x9D";
    const auto wide = utf8_to_wide(sample);
    REQUIRE(wide.has_value());
    CHECK(!wide->empty());
    const auto roundtrip = wide_to_utf8(*wide);
    REQUIRE(roundtrip.has_value());
    CHECK_EQ(*roundtrip, sample);

    // Embedded NUL characters preserved cleanly.
    const std::string embedded_u8("ab\0cd\0ef", 8);
    const auto embedded_w = utf8_to_wide(embedded_u8);
    REQUIRE(embedded_w.has_value());
    CHECK_EQ(embedded_w->size(), static_cast<std::size_t>(8));
    CHECK_EQ(static_cast<unsigned int>((*embedded_w)[2]), 0U);
    CHECK_EQ(static_cast<unsigned int>((*embedded_w)[5]), 0U);

    const auto embedded_back = wide_to_utf8(*embedded_w);
    REQUIRE(embedded_back.has_value());
    CHECK_EQ(embedded_back->size(), static_cast<std::size_t>(8));
    CHECK_EQ(*embedded_back, embedded_u8);
}

TEST(Utf8Win32, RejectsInvalidUtf8AndLoneUtf16Surrogates) {
    // Invalid UTF-8 sequences.
    const std::array<std::string_view, 7> bad_utf8 = {
        std::string_view("\xFF", 1),
        std::string_view("\xC0\xAF", 2),         // overlong '/'
        std::string_view("\xED\xA0\x80", 3),     // UTF-8 encoded high surrogate U+D800
        std::string_view("\xED\xBF\xBF", 3),     // UTF-8 encoded low surrogate U+DFFF
        std::string_view("\xE2\x82", 2),         // truncated 3-byte sequence
        std::string_view("\xF0\x9F\x93", 3),     // truncated 4-byte sequence
        std::string_view("\x80", 1),             // stray continuation byte
    };
    for (std::string_view bad : bad_utf8) {
        CHECK(!utf8_to_wide(bad).has_value());
    }

    // Invalid UTF-16 lone/reversed surrogates.
    const std::wstring lone_high{static_cast<wchar_t>(0xD800)};
    const std::wstring lone_low{static_cast<wchar_t>(0xDC00)};
    const std::wstring reversed_pair{static_cast<wchar_t>(0xDC00), static_cast<wchar_t>(0xD800)};
    const std::wstring high_then_ascii{static_cast<wchar_t>(0xD83D), L'A'};
    const std::wstring ascii_then_low{L'A', static_cast<wchar_t>(0xDCCC)};

    CHECK(!wide_to_utf8(lone_high).has_value());
    CHECK(!wide_to_utf8(lone_low).has_value());
    CHECK(!wide_to_utf8(reversed_pair).has_value());
    CHECK(!wide_to_utf8(high_then_ascii).has_value());
    CHECK(!wide_to_utf8(ascii_then_low).has_value());
}

// ============================================================================
// 3. WindowLayerManager Win32 Integration Tests
// ============================================================================

TEST(WindowLayerManager, NullAndDestroyedHwndAreSafeNoOps) {
    WindowLayerManager null_mgr{nullptr, false};
    CHECK_EQ(null_mgr.requested_layer(), LayerMode::Normal);
    CHECK(!null_mgr.desktop_attached());
    CHECK(!null_mgr.should_clamp_to_bottom());
    CHECK(!null_mgr.visible());

    CHECK(!null_mgr.apply_mode(LayerMode::DesktopPinned));
    CHECK(!null_mgr.desktop_attached());
    CHECK(!null_mgr.should_clamp_to_bottom());
    CHECK(!null_mgr.on_explorer_restarted());
    CHECK(null_mgr.apply_mode(LayerMode::Normal));
    CHECK(null_mgr.apply_mode(LayerMode::AlwaysOnTop));

    WINDOWPOS wp{};
    wp.hwndInsertAfter = HWND_TOP;
    wp.flags = SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE;
    null_mgr.handle_window_pos_changing(nullptr);
    null_mgr.handle_window_pos_changing(&wp);
    CHECK(wp.hwndInsertAfter == HWND_TOP);
    CHECK((wp.flags & SWP_NOZORDER) != 0);

    // Destroyed HWND safety.
    ScopedHiddenWindow temp_win{100, 100, 400, 300};
    REQUIRE(temp_win.hwnd() != nullptr);
    WindowLayerManager destroyed_mgr{temp_win.hwnd(), false};
    temp_win.destroy();
    CHECK(!destroyed_mgr.apply_mode(LayerMode::DesktopPinned));
    CHECK(!destroyed_mgr.desktop_attached());
    CHECK(!destroyed_mgr.should_clamp_to_bottom());
    destroyed_mgr.apply_mode(LayerMode::Normal);
    destroyed_mgr.apply_mode(LayerMode::AlwaysOnTop);
}

TEST(WindowLayerManager, HiddenWindowLayerTransitionsAndBottomClamp) {
    // Use real Windows desktop shell owner when Explorer is running; if unavailable in a
    // headless CI session, fall back to an auxiliary hidden owner window so transition
    // invariants are still verified cleanly. Declare owner before win so reverse destruction
    // destroys the owned window first and win sits at the top of this thread's Z-order.
    HWND real_shell = find_desktop_shell_owner();
    ScopedHiddenWindow fallback_owner{0, 0, 64, 64};
    ScopedHiddenWindow win{120, 120, 500, 360};
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);
    if (real_shell != nullptr) {
        CHECK(::IsWindow(real_shell) != FALSE);
        CHECK(::FindWindowExW(real_shell, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr);
    }
    HWND expected_owner = (real_shell != nullptr) ? real_shell : fallback_owner.hwnd();
    REQUIRE(expected_owner != nullptr);

    WindowLayerManager mgr{
        win.hwnd(),
        false,
        (real_shell != nullptr) ? WindowLayerManager::DesktopOwnerResolver{}
                                : WindowLayerManager::DesktopOwnerResolver{[expected_owner]() { return expected_owner; }},
    };

    // 1. Normal -> AlwaysOnTop.
    CHECK(mgr.apply_mode(LayerMode::AlwaysOnTop));
    CHECK_EQ(mgr.requested_layer(), LayerMode::AlwaysOnTop);
    CHECK(!mgr.desktop_attached());
    CHECK(!mgr.should_clamp_to_bottom());
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
    LONG_PTR ex_top = ::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE);
    CHECK((ex_top & WS_EX_TOPMOST) != 0);
    CHECK((ex_top & WS_EX_TOOLWINDOW) == 0);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) == nullptr);

    // 2. AlwaysOnTop -> DesktopPinned (must clear WS_EX_TOPMOST, set WS_EX_TOOLWINDOW,
    //    set GWLP_HWNDPARENT without SetParent, keep hidden, and clamp WM_WINDOWPOSCHANGING).
    CHECK(mgr.apply_mode(LayerMode::DesktopPinned));
    CHECK_EQ(mgr.requested_layer(), LayerMode::DesktopPinned);
    CHECK(mgr.desktop_attached());
    CHECK(mgr.should_clamp_to_bottom());
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    LONG_PTR ex_desk = ::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE);
    CHECK((ex_desk & WS_EX_TOOLWINDOW) != 0);
    CHECK((ex_desk & WS_EX_APPWINDOW) == 0);
    CHECK((ex_desk & WS_EX_TOPMOST) == 0);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) == expected_owner);
    // Verify SetParent was NEVER used (top-level window's GA_PARENT stays GetDesktopWindow).
    CHECK(::GetAncestor(win.hwnd(), GA_PARENT) == ::GetDesktopWindow());

    // WM_WINDOWPOSCHANGING must preserve SWP_NOZORDER on pure moves and veto raises with
    // SWP_NOZORDER | SWP_NOOWNERZORDER without forcing HWND_BOTTOM.
    WINDOWPOS wp_move{};
    wp_move.hwnd = win.hwnd();
    wp_move.hwndInsertAfter = HWND_TOP;
    wp_move.flags = SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE;
    mgr.handle_window_pos_changing(&wp_move);
    CHECK(wp_move.hwndInsertAfter == HWND_TOP);
    CHECK_EQ(wp_move.flags, static_cast<UINT>(SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE));

    WINDOWPOS wp_raise{};
    wp_raise.hwnd = win.hwnd();
    wp_raise.hwndInsertAfter = HWND_TOP;
    wp_raise.flags = SWP_NOMOVE | SWP_NOSIZE;
    mgr.handle_window_pos_changing(&wp_raise);
    CHECK(wp_raise.hwndInsertAfter == HWND_TOP);
    CHECK((wp_raise.flags & static_cast<UINT>(SWP_NOZORDER)) != 0);
    CHECK((wp_raise.flags & static_cast<UINT>(SWP_NOOWNERZORDER)) != 0);

    // 3. DesktopPinned -> Normal (clears WS_EX_TOOLWINDOW, clears GWLP_HWNDPARENT, stops vetoing).
    CHECK(mgr.apply_mode(LayerMode::Normal));
    CHECK_EQ(mgr.requested_layer(), LayerMode::Normal);
    CHECK(!mgr.desktop_attached());
    CHECK(!mgr.should_clamp_to_bottom());
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    LONG_PTR ex_norm = ::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE);
    CHECK((ex_norm & WS_EX_TOOLWINDOW) == 0);
    CHECK((ex_norm & WS_EX_TOPMOST) == 0);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) == nullptr);

    WINDOWPOS wp_after{};
    wp_after.hwnd = win.hwnd();
    wp_after.hwndInsertAfter = HWND_TOP;
    wp_after.flags = SWP_NOMOVE | SWP_NOSIZE;
    mgr.handle_window_pos_changing(&wp_after);
    CHECK(wp_after.hwndInsertAfter == HWND_TOP);
    CHECK((wp_after.flags & static_cast<UINT>(SWP_NOZORDER)) == 0);

    // 4. cycle_mode walks Normal -> AlwaysOnTop -> DesktopPinned -> Normal cleanly while staying hidden.
    CHECK_EQ(mgr.cycle_mode(), LayerMode::AlwaysOnTop);
    CHECK((::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    CHECK_EQ(mgr.cycle_mode(), LayerMode::DesktopPinned);
    CHECK(mgr.desktop_attached());
    CHECK((::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    CHECK(mgr.on_explorer_restarted());
    CHECK(mgr.desktop_attached());
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    CHECK_EQ(mgr.cycle_mode(), LayerMode::Normal);
    CHECK(!mgr.desktop_attached());
    CHECK((::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE) & WS_EX_TOOLWINDOW) == 0);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}

TEST(WindowLayerManager, FailedDesktopOwnerPreservesIntentAndRecoversOnExplorerRestart) {
    // Declare mock_owner before win so reverse destruction destroys the owned window first.
    ScopedHiddenWindow mock_owner{0, 0, 64, 64};
    ScopedHiddenWindow win{150, 150, 400, 300};
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(mock_owner.hwnd() != nullptr);

    bool owner_ready = false;
    WindowLayerManager mgr{
        win.hwnd(),
        false,
        [&]() -> HWND { return owner_ready ? mock_owner.hwnd() : nullptr; },
    };

    CHECK(!mgr.apply_mode(LayerMode::DesktopPinned));
    CHECK_EQ(mgr.requested_layer(), LayerMode::DesktopPinned);
    CHECK(!mgr.desktop_attached());
    CHECK(!mgr.should_clamp_to_bottom());
    CHECK((::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE) & WS_EX_TOOLWINDOW) == 0);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) == nullptr);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    owner_ready = true;
    CHECK(mgr.on_explorer_restarted());
    CHECK(mgr.desktop_attached());
    CHECK(mgr.should_clamp_to_bottom());
    CHECK((::GetWindowLongPtrW(win.hwnd(), GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) == mock_owner.hwnd());
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}

// ============================================================================
// 4. BorderlessChrome Win32 Integration Tests
// ============================================================================

TEST(BorderlessChrome, ExhaustiveChromeHitZoneToWin32Mapping) {
    CHECK_EQ(chrome_hit_zone_to_win32(ChromeHitZone::None), static_cast<LRESULT>(HTNOWHERE));
    CHECK_EQ(chrome_hit_zone_to_win32(ChromeHitZone::Client), static_cast<LRESULT>(HTCLIENT));
    CHECK_EQ(chrome_hit_zone_to_win32(ChromeHitZone::Caption), static_cast<LRESULT>(HTCAPTION));
    CHECK_EQ(chrome_hit_zone_to_win32(ChromeHitZone::Left), static_cast<LRESULT>(HTLEFT));
    CHECK_EQ(chrome_hit_zone_to_win32(ChromeHitZone::Right), static_cast<LRESULT>(HTRIGHT));
    CHECK_EQ(chrome_hit_zone_to_win32(ChromeHitZone::Top), static_cast<LRESULT>(HTTOP));
    CHECK_EQ(chrome_hit_zone_to_win32(ChromeHitZone::Bottom), static_cast<LRESULT>(HTBOTTOM));
    CHECK_EQ(chrome_hit_zone_to_win32(ChromeHitZone::TopLeft), static_cast<LRESULT>(HTTOPLEFT));
    CHECK_EQ(chrome_hit_zone_to_win32(ChromeHitZone::TopRight), static_cast<LRESULT>(HTTOPRIGHT));
    CHECK_EQ(chrome_hit_zone_to_win32(ChromeHitZone::BottomLeft), static_cast<LRESULT>(HTBOTTOMLEFT));
    CHECK_EQ(chrome_hit_zone_to_win32(ChromeHitZone::BottomRight), static_cast<LRESULT>(HTBOTTOMRIGHT));
    CHECK_EQ(chrome_hit_zone_to_win32(static_cast<ChromeHitZone>(999)), static_cast<LRESULT>(HTNOWHERE));
}

TEST(BorderlessChrome, NcHitTestPositiveAndNegativeMultiMonitorCoordsAndExclusions) {
    // 1. Standard positive coordinates with interactive caption buttons.
    {
        ScopedHiddenWindow win{200, 150, 600, 400};
        REQUIRE(win.hwnd() != nullptr);
        RECT wr{};
        REQUIRE(::GetWindowRect(win.hwnd(), &wr) != FALSE);

        const ChromeHitConfig cfg{6, 32, 1.0f, false};
        const std::array<RectPx, 2> buttons = {
            RectPx{560, 4, 30, 24},
            RectPx{526, 4, 30, 24},
        };

        // Top-left corner -> HTTOPLEFT
        CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(wr.left + 2, wr.top + 2), cfg, buttons),
                 static_cast<LRESULT>(HTTOPLEFT));
        // Top edge -> HTTOP
        CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(wr.left + 100, wr.top + 2), cfg, buttons),
                 static_cast<LRESULT>(HTTOP));
        // Right edge -> HTRIGHT
        CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(wr.right - 2, wr.top + 100), cfg, buttons),
                 static_cast<LRESULT>(HTRIGHT));
        // Bottom-right corner -> HTBOTTOMRIGHT
        CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(wr.right - 2, wr.bottom - 2), cfg, buttons),
                 static_cast<LRESULT>(HTBOTTOMRIGHT));
        // Caption drag area -> HTCAPTION
        CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(wr.left + 100, wr.top + 16), cfg, buttons),
                 static_cast<LRESULT>(HTCAPTION));
        // Interactive button inside caption -> HTCLIENT
        CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(wr.left + 570, wr.top + 14), cfg, buttons),
                 static_cast<LRESULT>(HTCLIENT));
        // Body client area -> HTCLIENT
        CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(wr.left + 100, wr.top + 100), cfg, buttons),
                 static_cast<LRESULT>(HTCLIENT));
        // Outside window bounds -> HTNOWHERE
        CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(wr.left - 10, wr.top - 10), cfg, buttons),
                 static_cast<LRESULT>(HTNOWHERE));

        // Maximized disables resize zones.
        const ChromeHitConfig max_cfg{6, 32, 1.0f, true};
        CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(wr.left, wr.top), max_cfg, buttons),
                 static_cast<LRESULT>(HTCAPTION));
        CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(wr.left, wr.bottom - 1), max_cfg, buttons),
                 static_cast<LRESULT>(HTCLIENT));
    }

    // 2. Multi-monitor negative screen coordinates (e.g. left/upper secondary display).
    {
        ScopedHiddenWindow neg_win{-500, -300, 400, 300};
        REQUIRE(neg_win.hwnd() != nullptr);
        ::SetWindowPos(neg_win.hwnd(), nullptr, -500, -300, 400, 300,
                       SWP_NOZORDER | SWP_NOACTIVATE);
        RECT wr{};
        REQUIRE(::GetWindowRect(neg_win.hwnd(), &wr) != FALSE);
        REQUIRE(wr.left == -500);
        REQUIRE(wr.top == -300);

        const ChromeHitConfig cfg{6, 32, 1.0f, false};
        const std::array<RectPx, 1> close_btn = {RectPx{364, 4, 28, 24}};

        CHECK_EQ(handle_nc_hit_test(neg_win.hwnd(), pack_screen_point(-500, -300), cfg, close_btn),
                 static_cast<LRESULT>(HTTOPLEFT));
        CHECK_EQ(handle_nc_hit_test(neg_win.hwnd(), pack_screen_point(-400, -284), cfg, close_btn),
                 static_cast<LRESULT>(HTCAPTION));
        CHECK_EQ(handle_nc_hit_test(neg_win.hwnd(), pack_screen_point(-500 + 370, -300 + 14), cfg, close_btn),
                 static_cast<LRESULT>(HTCLIENT));
        CHECK_EQ(handle_nc_hit_test(neg_win.hwnd(), pack_screen_point(-400, -200), cfg, close_btn),
                 static_cast<LRESULT>(HTCLIENT));
    }

    // 3. Null HWND safety.
    CHECK_EQ(handle_nc_hit_test(nullptr, pack_screen_point(10, 10), ChromeHitConfig{}),
             static_cast<LRESULT>(HTNOWHERE));
}

TEST(BorderlessChrome, NcCalcSizeDpiChangedNormalBoundsAndDpiScale) {
    ScopedHiddenWindow win{160, 140, 520, 380};
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);

    // WM_NCCALCSIZE: wparam == TRUE on live non-maximized window leaves rgrc[0] intact and returns WVR_REDRAW.
    NCCALCSIZE_PARAMS params{};
    params.rgrc[0] = RECT{160, 140, 680, 520};
    CHECK_EQ(handle_nc_calc_size(win.hwnd(), TRUE, reinterpret_cast<LPARAM>(&params)),
             static_cast<LRESULT>(WVR_REDRAW));
    CHECK_EQ(params.rgrc[0].left, 160L);
    CHECK_EQ(params.rgrc[0].top, 140L);
    CHECK_EQ(params.rgrc[0].right, 680L);
    CHECK_EQ(params.rgrc[0].bottom, 520L);
    CHECK_EQ(handle_nc_calc_size(win.hwnd(), FALSE, 0), static_cast<LRESULT>(0));
    CHECK_EQ(handle_nc_calc_size(win.hwnd(), TRUE, 0), static_cast<LRESULT>(0));
    CHECK_EQ(handle_nc_calc_size(nullptr, TRUE, reinterpret_cast<LPARAM>(&params)),
             static_cast<LRESULT>(0));

    // handle_dpi_changed applies suggested RECT without making window visible.
    RECT suggested{210, 180, 210 + 640, 180 + 420};
    handle_dpi_changed(win.hwnd(), reinterpret_cast<LPARAM>(&suggested));
    RECT actual{};
    REQUIRE(::GetWindowRect(win.hwnd(), &actual) != FALSE);
    CHECK_EQ(actual.left, suggested.left);
    CHECK_EQ(actual.top, suggested.top);
    CHECK_EQ(actual.right, suggested.right);
    CHECK_EQ(actual.bottom, suggested.bottom);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    // Null/zero safety.
    handle_dpi_changed(nullptr, reinterpret_cast<LPARAM>(&suggested));
    handle_dpi_changed(win.hwnd(), 0);

    // capture_normal_window_bounds uses GetWindowPlacement::rcNormalPosition.
    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    REQUIRE(::GetWindowPlacement(win.hwnd(), &wp) != FALSE);
    const WindowBounds bounds = capture_normal_window_bounds(win.hwnd());
    CHECK_EQ(bounds.x, static_cast<int>(wp.rcNormalPosition.left));
    CHECK_EQ(bounds.y, static_cast<int>(wp.rcNormalPosition.top));
    CHECK_EQ(bounds.width, static_cast<int>(wp.rcNormalPosition.right - wp.rcNormalPosition.left));
    CHECK_EQ(bounds.height, static_cast<int>(wp.rcNormalPosition.bottom - wp.rcNormalPosition.top));
    CHECK(capture_normal_window_bounds(nullptr) == WindowBounds{});

    // get_window_dpi_scale matches GetDpiForWindow / 96.0f and falls back to 1.0f on null HWND.
    const float scale = get_window_dpi_scale(win.hwnd());
    CHECK(std::isfinite(scale));
    CHECK(scale >= 0.5f && scale <= 8.0f);
    CHECK_EQ(get_window_dpi_scale(nullptr), 1.0f);
}

// ============================================================================
// 5. Cross-Layer WindowLayerManager + BorderlessChrome Seam Tests
// ============================================================================

TEST(BorderlessChrome, HandleDpiChanged_ExactIntMaxPlusOneOverflowBoundariesAreNoOps) {
    // Arrange: declare owner before win so reverse destruction destroys the owned window first.
    ScopedHiddenWindow owner{0, 0, 64, 64};
    ScopedCoupledWindow win{120, 100, 400, 300};
    REQUIRE(owner.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);

    WindowLayerManager mgr{win.hwnd(), false, [&]() { return owner.hwnd(); }};
    CoupledSeamSpy spy{};
    spy.mgr = &mgr;
    win.attach_spy(&spy);
    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));

    RECT initial{};
    REQUIRE(::GetWindowRect(win.hwnd(), &initial) != FALSE);
    CHECK_EQ(initial.left, 120L);
    CHECK_EQ(initial.top, 100L);
    CHECK_EQ(initial.right, 520L);
    CHECK_EQ(initial.bottom, 400L);

    const std::array<RECT, 3> invalid_rects = {
        RECT{-1L, 0L, std::numeric_limits<LONG>::max(), 200L},  // width == INT_MAX + 1
        RECT{0L, -1L, 200L, std::numeric_limits<LONG>::max()},  // height == INT_MAX + 1
        RECT{500L, 400L, 200L, 100L},                           // inverted rect
    };

    // Act / Assert
    spy.events.clear();
    for (const RECT& bad : invalid_rects) {
        handle_dpi_changed(win.hwnd(), reinterpret_cast<LPARAM>(&bad));
        CHECK(spy.events.empty());

        RECT actual{};
        REQUIRE(::GetWindowRect(win.hwnd(), &actual) != FALSE);
        CHECK_EQ(actual.left, 120L);
        CHECK_EQ(actual.top, 100L);
        CHECK_EQ(actual.right, 520L);
        CHECK_EQ(actual.bottom, 400L);
        CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
        spy.events.clear();
    }
}

TEST(BorderlessChrome, DesktopPinnedDpiShiftMaximizeRestartRestore_OrdersEventsWithZeroThrash) {
    // Arrange: declare owners before win so reverse destruction destroys the owned window first.
    ScopedHiddenWindow owner1{0, 0, 64, 64};
    ScopedHiddenWindow owner2{0, 0, 64, 64};
    ScopedCoupledWindow win{160, 140, 480, 320};
    REQUIRE(owner1.hwnd() != nullptr);
    REQUIRE(owner2.hwnd() != nullptr);
    REQUIRE(win.hwnd() != nullptr);
    REQUIRE(::IsWindowVisible(win.hwnd()) == FALSE);

    HWND next_owner = owner1.hwnd();
    WindowLayerManager mgr{win.hwnd(), false, [&]() { return next_owner; }};
    CoupledSeamSpy spy{};
    spy.mgr = &mgr;
    win.attach_spy(&spy);
    REQUIRE(mgr.apply_mode(LayerMode::DesktopPinned));

    auto verify_dpi_shift_events = [&](int expected_w, int expected_h) {
        std::size_t first_pos_idx = spy.events.size();
        std::size_t first_nc_idx = spy.events.size();
        std::size_t first_size_idx = spy.events.size();
        int pos_count = 0;
        int nc_count = 0;
        bool saw_expected_size = false;

        for (std::size_t i = 0; i < spy.events.size(); ++i) {
            const SeamEvent& ev = spy.events[i];
            if (ev.kind == SeamEventKind::PosChanging) {
                if (first_pos_idx == spy.events.size()) {
                    first_pos_idx = i;
                }
                ++pos_count;
                CHECK(!ev.pos_mutated);
                CHECK((ev.pos_out_flags & static_cast<UINT>(SWP_NOZORDER)) != 0);
            } else if (ev.kind == SeamEventKind::NcCalcSize) {
                if (first_nc_idx == spy.events.size()) {
                    first_nc_idx = i;
                }
                ++nc_count;
                CHECK_EQ(ev.nc_ret, static_cast<LRESULT>(WVR_REDRAW));
            } else if (ev.kind == SeamEventKind::Size) {
                if (first_size_idx == spy.events.size()) {
                    first_size_idx = i;
                }
                if (ev.size_w == expected_w && ev.size_h == expected_h) {
                    saw_expected_size = true;
                }
            }
        }

        CHECK(pos_count >= 1);
        CHECK(nc_count >= 1);
        CHECK(saw_expected_size);
        CHECK(first_pos_idx < spy.events.size());
        CHECK(first_nc_idx < spy.events.size());
        CHECK(first_size_idx < spy.events.size());
        CHECK(first_pos_idx < first_nc_idx);
        CHECK(first_nc_idx < first_size_idx);
    };

    // Step 1: Negative-monitor DPI shift (720 x 480).
    spy.events.clear();
    RECT neg_suggested{-720L, -240L, 0L, 240L};
    handle_dpi_changed(win.hwnd(), reinterpret_cast<LPARAM>(&neg_suggested));
    verify_dpi_shift_events(720, 480);

    RECT neg_wr{};
    RECT neg_cr{};
    REQUIRE(::GetWindowRect(win.hwnd(), &neg_wr) != FALSE);
    REQUIRE(::GetClientRect(win.hwnd(), &neg_cr) != FALSE);
    CHECK_EQ(neg_wr.left, -720L);
    CHECK_EQ(neg_wr.top, -240L);
    CHECK_EQ(neg_wr.right, 0L);
    CHECK_EQ(neg_wr.bottom, 240L);
    CHECK_EQ(neg_cr.left, 0L);
    CHECK_EQ(neg_cr.top, 0L);
    CHECK_EQ(neg_cr.right, 720L);
    CHECK_EQ(neg_cr.bottom, 480L);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) == owner1.hwnd());
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    // Step 2: External HWND_TOP raise veto while DesktopPinned.
    spy.events.clear();
    ::SetWindowPos(win.hwnd(), HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    bool saw_veto = false;
    for (const SeamEvent& ev : spy.events) {
        if (ev.kind == SeamEventKind::PosChanging && ev.pos_mutated &&
            (ev.pos_out_flags & static_cast<UINT>(SWP_NOZORDER | SWP_NOOWNERZORDER)) ==
                static_cast<UINT>(SWP_NOZORDER | SWP_NOOWNERZORDER)) {
            saw_veto = true;
        }
    }
    CHECK(saw_veto);

    // Step 3: Sign-crossing return DPI shift back to canonical {160, 140, 640, 460}.
    spy.events.clear();
    RECT return_suggested{160L, 140L, 640L, 460L};
    handle_dpi_changed(win.hwnd(), reinterpret_cast<LPARAM>(&return_suggested));
    verify_dpi_shift_events(480, 320);

    RECT ret_wr{};
    REQUIRE(::GetWindowRect(win.hwnd(), &ret_wr) != FALSE);
    CHECK_EQ(ret_wr.left, 160L);
    CHECK_EQ(ret_wr.top, 140L);
    CHECK_EQ(ret_wr.right, 640L);
    CHECK_EQ(ret_wr.bottom, 460L);
    const WindowBounds norm_canonical = capture_normal_window_bounds(win.hwnd());

    // Step 4: Maximize + on_explorer_restarted() while maximized + Restore.
    HMONITOR mon = ::MonitorFromWindow(win.hwnd(), MONITOR_DEFAULTTONEAREST);
    REQUIRE(mon != nullptr);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    REQUIRE(::GetMonitorInfoW(mon, &mi) != FALSE);

    const LONG_PTR normal_style = ::GetWindowLongPtrW(win.hwnd(), GWL_STYLE);
    spy.events.clear();
    ::SetWindowLongPtrW(win.hwnd(), GWL_STYLE, normal_style | static_cast<LONG_PTR>(WS_MAXIMIZE));
    ::SetWindowPos(win.hwnd(), nullptr,
                   mi.rcMonitor.left - 8,
                   mi.rcMonitor.top - 8,
                   (mi.rcMonitor.right - mi.rcMonitor.left) + 16,
                   (mi.rcMonitor.bottom - mi.rcMonitor.top) + 16,
                   SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    REQUIRE(::IsZoomed(win.hwnd()) != FALSE);

    bool saw_work_area_calc = false;
    for (const SeamEvent& ev : spy.events) {
        if (ev.kind == SeamEventKind::NcCalcSize &&
            ev.nc_ret == static_cast<LRESULT>(WVR_REDRAW) &&
            ev.nc_out_rgrc0.left == mi.rcWork.left &&
            ev.nc_out_rgrc0.top == mi.rcWork.top &&
            ev.nc_out_rgrc0.right == mi.rcWork.right &&
            ev.nc_out_rgrc0.bottom == mi.rcWork.bottom) {
            saw_work_area_calc = true;
        }
    }
    CHECK(saw_work_area_calc);

    next_owner = owner2.hwnd();
    spy.events.clear();
    REQUIRE(mgr.on_explorer_restarted());

    CHECK(::IsZoomed(win.hwnd()) != FALSE);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
    CHECK(reinterpret_cast<HWND>(::GetWindowLongPtrW(win.hwnd(), GWLP_HWNDPARENT)) == owner2.hwnd());

    for (const SeamEvent& ev : spy.events) {
        if (ev.kind == SeamEventKind::PosChanging) {
            CHECK(!ev.pos_mutated);
        }
    }
    RECT max_cr{};
    REQUIRE(::GetClientRect(win.hwnd(), &max_cr) != FALSE);
    CHECK_EQ(max_cr.right - max_cr.left, mi.rcWork.right - mi.rcWork.left);
    CHECK_EQ(max_cr.bottom - max_cr.top, mi.rcWork.bottom - mi.rcWork.top);
    CHECK(capture_normal_window_bounds(win.hwnd()) == norm_canonical);

    const LONG_PTR max_style = ::GetWindowLongPtrW(win.hwnd(), GWL_STYLE);
    ::SetWindowLongPtrW(win.hwnd(), GWL_STYLE, max_style & ~static_cast<LONG_PTR>(WS_MAXIMIZE));
    ::SetWindowPos(win.hwnd(), nullptr, 160, 140, 480, 320,
                   SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);

    RECT restored_cr{};
    REQUIRE(::GetClientRect(win.hwnd(), &restored_cr) != FALSE);
    CHECK(::IsZoomed(win.hwnd()) == FALSE);
    CHECK_EQ(restored_cr.left, 0L);
    CHECK_EQ(restored_cr.top, 0L);
    CHECK_EQ(restored_cr.right, 480L);
    CHECK_EQ(restored_cr.bottom, 320L);
    CHECK_EQ(handle_nc_hit_test(win.hwnd(), pack_screen_point(160, 140),
                                ChromeHitConfig{6, 32, 1.0f, false}),
             static_cast<LRESULT>(HTTOPLEFT));
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}
