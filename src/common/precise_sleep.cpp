// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <thread>
#include "common/precise_sleep.h"

#ifdef _WIN32
#include <windows.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#endif

namespace Common {

#ifdef _WIN32
namespace {
struct WaitableTimer {
    // Fails before Windows 10 1803, sleep_for is used then
    HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                           TIMER_ALL_ACCESS);

    ~WaitableTimer() {
        if (handle) {
            CloseHandle(handle);
        }
    }
};
} // namespace
#endif

void PreciseSleepUntil(std::chrono::steady_clock::time_point time) {
    using namespace std::chrono;

    constexpr auto spin_time = microseconds{700};
    const auto sleep_time =
        duration_cast<nanoseconds>(time - spin_time - steady_clock::now()).count();
    if (sleep_time > 0) {
#ifdef _WIN32
        thread_local WaitableTimer timer;
        LARGE_INTEGER due_time{};
        due_time.QuadPart = -(sleep_time / 100); // Relative time in units of 100 ns
        if (timer.handle && due_time.QuadPart != 0 &&
            SetWaitableTimer(timer.handle, &due_time, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer.handle, INFINITE);
        } else {
            std::this_thread::sleep_for(nanoseconds{sleep_time});
        }
#else
        std::this_thread::sleep_for(nanoseconds{sleep_time});
#endif
    }
    while (steady_clock::now() < time) {
        std::this_thread::yield();
    }
}

} // namespace Common
