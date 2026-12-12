#pragma once

#include <windows.h>
#include <algorithm>

namespace pb::win {

class HighResTimer {
public:
    HighResTimer() {
        // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION = 0x00000002 (Win10 1803+)
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002, TIMER_ALL_ACCESS);
        if (!timer_) {
            timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        }
    }
    HighResTimer(const HighResTimer&) = delete;
    HighResTimer& operator=(const HighResTimer&) = delete;
    ~HighResTimer() {
        if (timer_) CloseHandle(timer_);
    }
    void sleep_seconds(double sec) {
        if (sec <= 0.0) return;
        if (!timer_) {
            Sleep(static_cast<DWORD>(std::max(1.0, sec * 1000.0)));
            return;
        }
        LARGE_INTEGER due{};
        // Negative 100-nanosecond intervals = relative wait
        due.QuadPart = -static_cast<LONGLONG>(sec * 10000000.0);
        if (due.QuadPart >= 0) due.QuadPart = -1;
        if (SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer_, static_cast<DWORD>(sec * 1000.0 + 15.0));
        } else {
            Sleep(1);
        }
    }

private:
    HANDLE timer_ = nullptr;
};

} // namespace pb::win
