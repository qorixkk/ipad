#pragma once

#include "capture.hpp"
#include "json.hpp"

#include <windows.h>
#include <chrono>
#include <string>
#include <utility>

namespace pb::input {

class InputInjector {
public:
    explicit InputInjector(const capture::MonitorInfo& mon);
    ~InputInjector();

    void set_monitor(const capture::MonitorInfo& mon) { mon_ = mon; }

    // Handles OpenDisplay inbound "touch", "scroll", and "pencil" (pv=3) control messages.
    void handle_message(const json::Value& msg);

    // Releases any held mouse button or active synthetic stylus contact on disconnect.
    void release_all();

private:
    enum class GestureState { Idle, Pending, Dragging };

    std::pair<int, int> norm_to_desktop(double nx, double ny) const;
    void send_mouse_move_abs(int x, int y);
    void send_mouse_flag(DWORD flags, DWORD data = 0);

    void handle_touch(const json::Value& msg);
    void handle_scroll(const json::Value& msg);
    void handle_pencil(const json::Value& msg);

    capture::MonitorInfo mon_;

    // Touch gesture state (8 px drag slop, 600 ms long-press right click)
    GestureState state_ = GestureState::Idle;
    std::pair<int, int> start_pt_{0, 0};
    std::chrono::steady_clock::time_point start_time_{};

    // Scroll accumulator (40 px per wheel notch)
    double scroll_ax_ = 0.0;
    double scroll_ay_ = 0.0;

    // Optional Windows 10/11 Synthetic Pen Injection (for OpenDisplay pv=3 Apple Pencil)
    HANDLE synth_pen_ = nullptr;
    bool pen_down_ = false;
    std::pair<int, int> last_pen_pt_{0, 0};
};

} // namespace pb::input
