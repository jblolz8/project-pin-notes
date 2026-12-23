#include "TestFramework.hpp"
#include "platform/TrayController.hpp"
#include "platform/Win32Handles.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace {

using pin_notes::platform::TrayController;
using pin_notes::platform::UniqueHIcon;

std::uint64_t next_tray_stress_nonce() noexcept {
    static std::atomic<std::uint64_t> counter{1};
    return counter.fetch_add(1, std::memory_order_relaxed);
}

LRESULT CALLBACK tray_stress_hidden_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

class ScopedHiddenMessageWindow {
public:
    explicit ScopedHiddenMessageWindow(std::wstring_view tag)
        : class_name_(L"PinNotes_Test_TrayStress_" + std::wstring(tag) + L"_" +
                      std::to_wstring(::GetCurrentProcessId()) + L"_" +
                      std::to_wstring(next_tray_stress_nonce())) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &tray_stress_hidden_wnd_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = class_name_.c_str();
        if (::RegisterClassExW(&wc) != 0) {
            class_registered_ = true;
        } else if (::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return;
        }

        // Strictly hidden: never pass WS_VISIBLE or call ShowWindow.
        hwnd_ = ::CreateWindowExW(0, class_name_.c_str(), L"PinNotesTrayStressHidden",
                                  WS_POPUP, 0, 0, 64, 64, nullptr, nullptr,
                                  ::GetModuleHandleW(nullptr), nullptr);
    }

    ~ScopedHiddenMessageWindow() noexcept {
        if (hwnd_ != nullptr) {
            ::DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
        if (class_registered_) {
            ::UnregisterClassW(class_name_.c_str(), ::GetModuleHandleW(nullptr));
        }
    }

    ScopedHiddenMessageWindow(const ScopedHiddenMessageWindow&) = delete;
    ScopedHiddenMessageWindow& operator=(const ScopedHiddenMessageWindow&) = delete;

    HWND hwnd() const noexcept {
        return hwnd_;
    }

private:
    std::wstring class_name_;
    bool class_registered_ = false;
    HWND hwnd_ = nullptr;
};

}  // namespace

TEST(Slice23_TrayController, IconCloneOwnershipReInitDeadHwndAndPostShutdownGuard) {
    // Arrange
    ScopedHiddenMessageWindow win1(L"Owner1");
    REQUIRE(win1.hwnd() != nullptr);
    CHECK(::IsWindowVisible(win1.hwnd()) == FALSE);

    UniqueHIcon custom_icon(::CopyIcon(::LoadIconW(nullptr, IDI_INFORMATION)));
    REQUIRE(static_cast<bool>(custom_icon));

    constexpr UINT msg1 = WM_APP + 320;
    constexpr UINT msg2 = WM_APP + 321;
    constexpr UINT id1 = 4401;
    constexpr UINT id2 = 4402;

    TrayController tray{};

    // Act & Assert — Step 1: init with custom icon and oversized 200-char tooltip.
    const bool init1_ok =
        tray.init(win1.hwnd(), msg1, custom_icon.get(), std::wstring(200, L'T'), id1);
    REQUIRE(init1_ok);
    CHECK(tray.is_active());
    CHECK_EQ(tray.callback_message(), msg1);

    // Step 2: destroying caller icon must leave cloned owned_icon_ valid for TaskbarCreated.
    custom_icon.reset();
    CHECK(tray.on_taskbar_created());
    CHECK(tray.is_active());

    // Step 3: init(nullptr, ...) guard must not tear down the active registration.
    CHECK(!tray.init(nullptr, msg2, nullptr, L"Invalid", id2));
    CHECK(tray.is_active());
    CHECK_EQ(tray.callback_message(), msg1);

    // Steps 4 & 5: re-init onto win2, then destroy win2 while tray holds its HWND.
    {
        ScopedHiddenMessageWindow win2(L"Owner2");
        REQUIRE(win2.hwnd() != nullptr);
        CHECK(::IsWindowVisible(win2.hwnd()) == FALSE);

        REQUIRE(tray.init(win2.hwnd(), msg2, nullptr, L"Transferred", id2));
        CHECK(tray.is_active());
        CHECK_EQ(tray.callback_message(), msg2);
    }
    CHECK(!tray.on_taskbar_created());
    CHECK(!tray.is_active());

    // Step 6: double shutdown and post-shutdown TaskbarCreated guard.
    tray.shutdown();
    tray.shutdown();
    CHECK(!tray.on_taskbar_created());
    CHECK(!tray.is_active());
    CHECK(::IsWindowVisible(win1.hwnd()) == FALSE);
}

TEST(Slice23_TrayController, TooltipCap127BoundaryAndReinitCycles_NoUserObjectLeak) {
    // Arrange
    ScopedHiddenMessageWindow win(L"TipLeak");
    REQUIRE(win.hwnd() != nullptr);
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);

    constexpr UINT icon_id = 4500;
    constexpr UINT cb_msg = WM_APP + 322;

    // Warmup cycle stabilizes lazy Win32/Explorer USER object allocations.
    {
        TrayController warm{};
        REQUIRE(warm.init(win.hwnd(), cb_msg, nullptr, L"Warmup", icon_id));
        CHECK(warm.on_taskbar_created());
        warm.shutdown();
        CHECK(!warm.is_active());
    }

    const DWORD baseline_user_objs = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);
    constexpr std::array<std::size_t, 4> kLengths = {{126, 127, 128, 256}};

    // Act — Pass 1: 4 back-to-back implicit re-inits without explicit shutdown().
    {
        TrayController tray{};
        for (const std::size_t len : kLengths) {
            REQUIRE(tray.init(win.hwnd(), cb_msg, nullptr, std::wstring(len, L'A'), icon_id));
            CHECK(tray.is_active());
        }
        tray.shutdown();
        CHECK(!tray.is_active());
    }

    // Pass 2: 4 init -> on_taskbar_created -> shutdown cycles.
    for (const std::size_t len : kLengths) {
        TrayController tray{};
        REQUIRE(tray.init(win.hwnd(), cb_msg, nullptr, std::wstring(len, L'B'), icon_id));
        CHECK(tray.is_active());
        CHECK(tray.on_taskbar_created());
        CHECK(tray.is_active());
        tray.shutdown();
        CHECK(!tray.is_active());
    }

    // Assert
    const DWORD after_user_objs = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);
    if (baseline_user_objs > 0) {
        CHECK(after_user_objs <= baseline_user_objs);
    }
    CHECK(::IsWindowVisible(win.hwnd()) == FALSE);
}

TEST(Slice23_TrayController, ZeroCallbackMessageRejectedAndShutdownResetsCallbackMessage) {
    using pin_notes::platform::kDefaultTrayCallbackMessage;

    ScopedHiddenMessageWindow win(L"ZeroMsg");
    REQUIRE(win.hwnd() != nullptr);

    const UINT icon_id = 6200 + static_cast<UINT>(next_tray_stress_nonce() & 0xFFu);
    const UINT custom_msg = WM_APP + 333;

    TrayController tray{};
    CHECK(!tray.init(win.hwnd(), 0, nullptr, L"Bad Zero Msg", icon_id));
    CHECK(!tray.is_active());
    CHECK_EQ(tray.callback_message(), kDefaultTrayCallbackMessage);

    REQUIRE(tray.init(win.hwnd(), custom_msg, nullptr, L"Custom Msg", icon_id));
    CHECK(tray.is_active());
    CHECK_EQ(tray.callback_message(), custom_msg);

    // Rejecting callback_msg == 0 leaves active tray state intact (early guard before shutdown).
    CHECK(!tray.init(win.hwnd(), 0, nullptr, L"Still Bad", icon_id));
    CHECK(tray.is_active());
    CHECK_EQ(tray.callback_message(), custom_msg);

    tray.shutdown();
    CHECK(!tray.is_active());
    CHECK_EQ(tray.callback_message(), kDefaultTrayCallbackMessage);
}
