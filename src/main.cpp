#include "platform/SingleInstance.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    pin_notes::platform::ScopedStaCom com_guard{};
    (void)com_guard.init();

    pin_notes::platform::SingleInstance single_instance{};
    if (!single_instance.acquire()) {
        (void)single_instance.notify_existing_instance(pin_notes::ui::MainWindow::kWindowClassName);
        return 0;
    }

    pin_notes::ui::AppCoordinator coordinator{};
    return coordinator.run(hInstance, nCmdShow, single_instance.wakeup_msg());
}
