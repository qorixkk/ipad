#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pb::capture {

struct MonitorInfo {
    std::string name;          // UTF-8 GDI name, e.g. "\\.\DISPLAY1"
    std::string friendly_name; // Adapter / monitor description
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int refresh_hz = 60;
    bool primary = false;
    bool is_virtual = false;
};

void enable_per_monitor_dpi();

std::vector<MonitorInfo> enumerate_monitors();

// Choose monitor for mirror ("mirror") or explicit "\\.\DISPLAYx" ("extend" with named monitor).
bool choose_monitor(const std::string& display_mode,
                    const std::string& requested_name,
                    MonitorInfo& out_mon,
                    std::string* err = nullptr);

int query_refresh_rate(const std::string& monitor_name);

struct ReadbackTiming {
    int64_t captured_epoch_ms = 0;
    double copy_ms = 0;
};

class IFrameCapturer {
public:
    virtual ~IFrameCapturer() = default;
    virtual std::string backend_name() const = 0;
    virtual int width() const = 0;
    virtual int height() const = 0;

    // Captures latest BGRA desktop frame (width * height * 4 bytes) including real Windows cursor.
    // Borrowed until the next grab() or capturer destruction; nullptr on failure.
    virtual const uint8_t* grab(std::string* err = nullptr) = 0;
    // Background DXGI copy for this grab, if any. Cursor composition stays synchronous.
    virtual ReadbackTiming readback_timing() const { return {}; }
};

// Creates DXGI Desktop Duplication capturer first, automatically falling back to GDI BitBlt.
std::unique_ptr<IFrameCapturer> create_capturer(const MonitorInfo& mon, std::string* err = nullptr,
                                              double cursor_scale = 1.0, bool prefetch = false);

// Enables synthetic moving test-pattern fallback exclusively for headless CI / --self-test desktops.
void set_selftest_synthetic_fallback(bool enabled);

} // namespace pb::capture
