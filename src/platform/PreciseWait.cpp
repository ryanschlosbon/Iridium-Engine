#include "platform/PreciseWait.h"

#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Iridium::Platform {

    namespace {
        // The OS wait stops this far before the deadline; the rest is a yield
        // loop. High-resolution timers land within ~0.5 ms; plain sleeps can
        // overshoot by a scheduler quantum, so they keep a larger margin.
#if defined(_WIN32)
        constexpr std::chrono::microseconds SpinMargin{ 1000 };
#else
        constexpr std::chrono::microseconds SpinMargin{ 1500 };
#endif
    }

    PreciseWait::PreciseWait() {
#if defined(_WIN32)
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
        timer_ = CreateWaitableTimerExW(nullptr, nullptr,
            CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
#endif
    }

    PreciseWait::~PreciseWait() {
#if defined(_WIN32)
        if (timer_) CloseHandle(static_cast<HANDLE>(timer_));
#endif
    }

    void PreciseWait::until(std::chrono::steady_clock::time_point deadline) {
        using Clock = std::chrono::steady_clock;
        const Clock::time_point coarse = deadline - SpinMargin;
        if (Clock::now() < coarse) {
#if defined(_WIN32)
            if (timer_) {
                // Relative due time in 100 ns units (negative = relative).
                const auto remaining = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    coarse - Clock::now());
                LARGE_INTEGER due{};
                due.QuadPart = -static_cast<LONGLONG>(remaining.count() / 100);
                if (due.QuadPart < 0 &&
                    SetWaitableTimer(static_cast<HANDLE>(timer_), &due, 0, nullptr, nullptr, FALSE))
                    WaitForSingleObject(static_cast<HANDLE>(timer_), INFINITE);
            }
            else {
                std::this_thread::sleep_until(coarse);
            }
#else
            std::this_thread::sleep_until(coarse);
#endif
        }
        while (Clock::now() < deadline)
            std::this_thread::yield();
    }

} // namespace Iridium::Platform
