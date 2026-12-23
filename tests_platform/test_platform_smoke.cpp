#include "TestFramework.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

TEST(PlatformSmoke, Win32ApiAvailableInPlatformTestTarget) {
    const DWORD pid = ::GetCurrentProcessId();
    CHECK(pid != 0);
}
