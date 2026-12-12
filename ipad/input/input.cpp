#include "input.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pb::input {

namespace {

// Dynamic bindings for Windows 10 1809+ Synthetic Pointer Injection (PT_PEN)
// so we compile cleanly on any MinGW-w64 version without header version issues.
constexpr DWORD kPT_PEN = 3;
constexpr UINT32 kPOINTER_FEEDBACK_DEFAULT = 1;

constexpr UINT32 kPOINTER_FLAG_NONE       = 0x00000000;
constexpr UINT32 kPOINTER_FLAG_NEW        = 0x00000001;
constexpr UINT32 kPOINTER_FLAG_INRANGE    = 0x00000002;
constexpr UINT32 kPOINTER_FLAG_INCONTACT  = 0x00000004;
constexpr UINT32 kPOINTER_FLAG_FIRSTBUTTON = 0x00000010;
constexpr UINT32 kPOINTER_FLAG_PRIMARY    = 0x00002000;
constexpr UINT32 kPOINTER_FLAG_DOWN       = 0x00010000;
constexpr UINT32 kPOINTER_FLAG_UPDATE     = 0x00020000;
constexpr UINT32 kPOINTER_FLAG_UP         = 0x00040000;
constexpr UINT32 kPOINTER_FLAG_CANCELED   = 0x00008000;

constexpr UINT32 kPEN_MASK_PRESSURE = 0x00000001;
constexpr UINT32 kPEN_MASK_ROTATION = 0x00000002;
constexpr UINT32 kPEN_MASK_TILT_X   = 0x00000004;
constexpr UINT32 kPEN_MASK_TILT_Y   = 0x00000008;

struct DynPointerInfo {
    DWORD pointerType;
    UINT32 pointerId;
    UINT32 frameId;
    UINT32 pointerFlags;
    HANDLE sourceDevice;
    HWND hwndTarget;
    POINT ptPixelLocation;
    POINT ptHimetricLocation;
    POINT ptPixelLocationRaw;
    POINT ptHimetricLocationRaw;
    DWORD dwTime;
    UINT32 historyCount;
    INT32 InputData;
    DWORD dwKeyStates;
    UINT64 PerformanceCount;
    int ButtonChangeType;
};

struct DynPointerPenInfo {
    DynPointerInfo pointerInfo;
    UINT32 penFlags;
    UINT32 penMask;
    UINT32 pressure; // 0..1024
    UINT32 rotation; // 0..359
    INT32 tiltX;     // -90..90
    INT32 tiltY;     // -90..90
};

struct DynPointerTypeInfo {
    DWORD type;
    DynPointerPenInfo penInfo;
};

using CreateSynthFn = HANDLE(WINAPI*)(DWORD, ULONG, UINT32);
using InjectSynthFn = BOOL(WINAPI*)(HANDLE, const DynPointerTypeInfo*, UINT32);
using DestroySynthFn = void(WINAPI*)(HANDLE);

struct SynthApi {
    CreateSynthFn create = nullptr;
    InjectSynthFn inject = nullptr;
    DestroySynthFn destroy = nullptr;

    SynthApi() {
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        if (!u32) return;
        create  = reinterpret_cast<CreateSynthFn>(reinterpret_cast<void*>(GetProcAddress(u32, "CreateSyntheticPointerDevice")));
        inject  = reinterpret_cast<InjectSynthFn>(reinterpret_cast<void*>(GetProcAddress(u32, "InjectSyntheticPointerInput")));
        destroy = reinterpret_cast<DestroySynthFn>(reinterpret_cast<void*>(GetProcAddress(u32, "DestroySyntheticPointerDevice")));
    }

    bool available() const { return create && inject && destroy; }
};

const SynthApi& synth_api() {
    static const SynthApi api;
    return api;
}

bool is_finite_num(const json::Value& v) {
    return v.is_number() && std::isfinite(v.as_double());
}

} // namespace

InputInjector::InputInjector(const capture::MonitorInfo& mon) : mon_(mon) {
    if (synth_api().available()) {
        synth_pen_ = synth_api().create(kPT_PEN, 1, kPOINTER_FEEDBACK_DEFAULT);
    }
}

InputInjector::~InputInjector() {
    release_all();
    if (synth_pen_ && synth_api().destroy) {
        synth_api().destroy(synth_pen_);
        synth_pen_ = nullptr;
    }
}

std::pair<int, int> InputInjector::norm_to_desktop(double nx, double ny) const {
    nx = std::clamp(nx, 0.0, 1.0);
    ny = std::clamp(ny, 0.0, 1.0);
    int x = mon_.x + static_cast<int>(std::llround(nx * std::max(0, mon_.w - 1)));
    int y = mon_.y + static_cast<int>(std::llround(ny * std::max(0, mon_.h - 1)));
    return {x, y};
}

void InputInjector::send_mouse_move_abs(int x, int y) {
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    LONG dx = static_cast<LONG>(std::llround((static_cast<double>(x - vx) * 65535.0) / std::max(1, vw - 1)));
    LONG dy = static_cast<LONG>(std::llround((static_cast<double>(y - vy) * 65535.0) / std::max(1, vh - 1)));

    INPUT inp{};
    inp.type = INPUT_MOUSE;
    inp.mi.dx = dx;
    inp.mi.dy = dy;
    inp.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &inp, sizeof(INPUT));
}

void InputInjector::send_mouse_flag(DWORD flags, DWORD data) {
    INPUT inp{};
    inp.type = INPUT_MOUSE;
    inp.mi.dwFlags = flags;
    inp.mi.mouseData = data;
    SendInput(1, &inp, sizeof(INPUT));
}

void InputInjector::handle_message(const json::Value& msg) {
    if (!msg.is_object()) return;
    const std::string& type = msg.get("type").as_string();
    if (type == "touch") {
        handle_touch(msg);
    } else if (type == "scroll") {
        handle_scroll(msg);
    } else if (type == "pencil") {
        handle_pencil(msg);
    }
}

void InputInjector::handle_touch(const json::Value& msg) {
    if (!is_finite_num(msg.get("x")) || !is_finite_num(msg.get("y"))) return;
    const std::string& phase = msg.get("phase").as_string();
    auto pt = norm_to_desktop(msg.get("x").as_double(), msg.get("y").as_double());
    auto now = std::chrono::steady_clock::now();

    constexpr double kSlopPx = 8.0;
    constexpr double kLongPressSec = 0.6;

    if (phase == "began") {
        if (state_ == GestureState::Dragging) {
            send_mouse_flag(MOUSEEVENTF_LEFTUP);
        }
        send_mouse_move_abs(pt.first, pt.second);
        state_ = GestureState::Pending;
        start_pt_ = pt;
        start_time_ = now;
    } else if (phase == "moved") {
        if (state_ == GestureState::Pending) {
            double dist = std::hypot(static_cast<double>(pt.first - start_pt_.first),
                                     static_cast<double>(pt.second - start_pt_.second));
            if (dist > kSlopPx) {
                send_mouse_move_abs(start_pt_.first, start_pt_.second);
                send_mouse_flag(MOUSEEVENTF_LEFTDOWN);
                send_mouse_move_abs(pt.first, pt.second);
                state_ = GestureState::Dragging;
            } else {
                send_mouse_move_abs(pt.first, pt.second);
            }
        } else {
            send_mouse_move_abs(pt.first, pt.second);
        }
    } else if (phase == "ended") {
        if (state_ == GestureState::Pending) {
            double held = std::chrono::duration<double>(now - start_time_).count();
            send_mouse_move_abs(start_pt_.first, start_pt_.second);
            if (held >= kLongPressSec) {
                send_mouse_flag(MOUSEEVENTF_RIGHTDOWN);
                send_mouse_flag(MOUSEEVENTF_RIGHTUP);
            } else {
                send_mouse_flag(MOUSEEVENTF_LEFTDOWN);
                send_mouse_flag(MOUSEEVENTF_LEFTUP);
            }
        } else if (state_ == GestureState::Dragging) {
            send_mouse_move_abs(pt.first, pt.second);
            send_mouse_flag(MOUSEEVENTF_LEFTUP);
        }
        state_ = GestureState::Idle;
    } else if (phase == "cancelled") {
        if (state_ == GestureState::Dragging) {
            send_mouse_flag(MOUSEEVENTF_LEFTUP);
        }
        // A pending touch cancelled by two-finger scroll must not click
        state_ = GestureState::Idle;
    }
}

void InputInjector::handle_scroll(const json::Value& msg) {
    double dx = msg.get("dx").as_double(0.0);
    double dy = msg.get("dy").as_double(0.0);
    if (!std::isfinite(dx) || !std::isfinite(dy)) return;
    if (std::abs(dx) > 10000.0 || std::abs(dy) > 10000.0) return;

    constexpr double kStep = 40.0;
    scroll_ax_ += dx;
    scroll_ay_ += dy;

    while (scroll_ay_ >= kStep) {
        scroll_ay_ -= kStep;
        send_mouse_flag(MOUSEEVENTF_WHEEL, static_cast<DWORD>(WHEEL_DELTA));
    }
    while (scroll_ay_ <= -kStep) {
        scroll_ay_ += kStep;
        send_mouse_flag(MOUSEEVENTF_WHEEL, static_cast<DWORD>(-WHEEL_DELTA));
    }
    while (scroll_ax_ >= kStep) {
        scroll_ax_ -= kStep;
        send_mouse_flag(MOUSEEVENTF_HWHEEL, static_cast<DWORD>(-WHEEL_DELTA));
    }
    while (scroll_ax_ <= -kStep) {
        scroll_ax_ += kStep;
        send_mouse_flag(MOUSEEVENTF_HWHEEL, static_cast<DWORD>(WHEEL_DELTA));
    }
}

void InputInjector::handle_pencil(const json::Value& msg) {
    if (!is_finite_num(msg.get("x")) || !is_finite_num(msg.get("y"))) return;
    double raw_x = msg.get("x").as_double();
    double raw_y = msg.get("y").as_double();
    // Support both normalized 0..1 coordinates and canvas pixel coordinates
    if (raw_x > 1.001 || raw_y > 1.001) {
        raw_x /= std::max(1, mon_.w);
        raw_y /= std::max(1, mon_.h);
    }
    auto pt = norm_to_desktop(raw_x, raw_y);
    const std::string& phase = msg.get("phase").as_string();

    if (!synth_pen_ || !synth_api().inject) {
        // Fallback to immediate precision mouse stroke
        if (phase == "began") {
            send_mouse_move_abs(pt.first, pt.second);
            send_mouse_flag(MOUSEEVENTF_LEFTDOWN);
            pen_down_ = true;
        } else if (phase == "moved" || phase == "stationary") {
            send_mouse_move_abs(pt.first, pt.second);
        } else if (phase == "ended" || phase == "cancelled") {
            send_mouse_move_abs(pt.first, pt.second);
            if (pen_down_) send_mouse_flag(MOUSEEVENTF_LEFTUP);
            pen_down_ = false;
        }
        return;
    }

    double pressure_norm = std::clamp(msg.get("pressure").as_double(0.5), 0.0, 1.0);
    double altitude = msg.get("altitude").as_double(1.5707963); // pi/2 = perpendicular
    double azimuth = msg.get("azimuth").as_double(0.0);
    double rotation_rad = msg.get("rotation").as_double(0.0);

    // Convert spherical (altitude, azimuth) to Windows Ink tiltX/tiltY (-90..90 deg)
    double zenith_deg = std::clamp((1.57079632679 - altitude) * (180.0 / 3.14159265359), 0.0, 89.0);
    INT32 tilt_x = static_cast<INT32>(std::llround(zenith_deg * std::cos(azimuth)));
    INT32 tilt_y = static_cast<INT32>(std::llround(zenith_deg * std::sin(azimuth)));
    UINT32 rot_deg = static_cast<UINT32>(std::fmod(std::max(0.0, rotation_rad * 180.0 / 3.14159265359), 360.0));

    DynPointerTypeInfo pti{};
    pti.type = kPT_PEN;
    pti.penInfo.pointerInfo.pointerType = kPT_PEN;
    pti.penInfo.pointerInfo.pointerId = 0;
    pti.penInfo.pointerInfo.ptPixelLocation.x = pt.first;
    pti.penInfo.pointerInfo.ptPixelLocation.y = pt.second;
    pti.penInfo.penMask = kPEN_MASK_PRESSURE | kPEN_MASK_TILT_X | kPEN_MASK_TILT_Y | kPEN_MASK_ROTATION;
    pti.penInfo.pressure = static_cast<UINT32>(std::llround(pressure_norm * 1024.0));
    pti.penInfo.rotation = rot_deg;
    pti.penInfo.tiltX = std::clamp(tilt_x, -90, 90);
    pti.penInfo.tiltY = std::clamp(tilt_y, -90, 90);

    if (phase == "hover") {
        pti.penInfo.pointerInfo.pointerFlags = kPOINTER_FLAG_INRANGE | kPOINTER_FLAG_UPDATE;
        pti.penInfo.pressure = 0;
    } else if (phase == "began") {
        pti.penInfo.pointerInfo.pointerFlags =
            kPOINTER_FLAG_INRANGE | kPOINTER_FLAG_INCONTACT | kPOINTER_FLAG_DOWN | kPOINTER_FLAG_PRIMARY | kPOINTER_FLAG_FIRSTBUTTON;
        pen_down_ = true;
    } else if (phase == "moved" || phase == "stationary") {
        if (pen_down_) {
            pti.penInfo.pointerInfo.pointerFlags =
                kPOINTER_FLAG_INRANGE | kPOINTER_FLAG_INCONTACT | kPOINTER_FLAG_UPDATE | kPOINTER_FLAG_PRIMARY | kPOINTER_FLAG_FIRSTBUTTON;
        } else {
            pti.penInfo.pointerInfo.pointerFlags = kPOINTER_FLAG_INRANGE | kPOINTER_FLAG_UPDATE;
        }
    } else if (phase == "ended") {
        pti.penInfo.pointerInfo.pointerFlags = kPOINTER_FLAG_INRANGE | kPOINTER_FLAG_UP;
        pti.penInfo.pressure = 0;
        pen_down_ = false;
    } else if (phase == "cancelled") {
        pti.penInfo.pointerInfo.pointerFlags = kPOINTER_FLAG_UP | kPOINTER_FLAG_CANCELED;
        pti.penInfo.pressure = 0;
        pen_down_ = false;
    } else {
        return;
    }

    last_pen_pt_ = pt;
    synth_api().inject(synth_pen_, &pti, 1);
}

void InputInjector::release_all() {
    if (state_ == GestureState::Dragging) {
        send_mouse_flag(MOUSEEVENTF_LEFTUP);
    }
    state_ = GestureState::Idle;

    if (pen_down_) {
        if (synth_pen_ && synth_api().inject) {
            DynPointerTypeInfo pti{};
            pti.type = kPT_PEN;
            pti.penInfo.pointerInfo.pointerType = kPT_PEN;
            pti.penInfo.pointerInfo.ptPixelLocation.x = last_pen_pt_.first;
            pti.penInfo.pointerInfo.ptPixelLocation.y = last_pen_pt_.second;
            pti.penInfo.pointerInfo.pointerFlags = kPOINTER_FLAG_UP | kPOINTER_FLAG_CANCELED;
            synth_api().inject(synth_pen_, &pti, 1);
        } else {
            send_mouse_flag(MOUSEEVENTF_LEFTUP);
        }
        pen_down_ = false;
    }
}

} // namespace pb::input
