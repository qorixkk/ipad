#pragma once

#include "config.hpp"
#include "transport.hpp"
#include "virtual_display.hpp"

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace pb::session {

struct RuntimeStatus {
    std::string state = "off";           // "off", "dialing", "streaming", "reconnecting", "problem"
    std::string active_link;             // "", "usb", "wifi"
    std::string endpoint_label;          // e.g. "USB 有线 (DeviceID 2)" or "Wi-Fi (192.168.1.25:9000)"
    std::string device_name;             // e.g. "iPad Pro"
    std::string receiver_id;
    int panel_w = 0;
    int panel_h = 0;
    std::string capture_monitor;
    std::string capture_backend;
    std::string wallpaper_status;
    int capture_w = 0;
    int capture_h = 0;
    int capture_refresh_hz = 0;
    int stream_w = 0;
    int stream_h = 0;
    int requested_fps = 0;
    int target_fps = 0;
    bool force_120 = false;
    std::optional<int> display_max_fps;
    std::optional<int> h264_max_fps;
    int bitrate_kbps = 0;
    std::string encoder_name;
    transport::SenderTimings timings{};
    int reconnect_count = 0;
    std::string message;                 // Human-readable status / last error
};

class StreamController {
public:
    using StatusCallback = std::function<void(const RuntimeStatus&)>;

    StreamController();
    ~StreamController();

    void set_callback(StatusCallback cb);

    bool start(const config::AppSettings& settings, std::string* err = nullptr);
    void stop();

    bool is_running() const { return running_.load(); }
    RuntimeStatus status() const;

    // Expose single connected socket session runner for loopback smoke self-test
    enum class SessionEnd { Stopped, ReopenForAspect, LostStream, Closed };
    static SessionEnd run_connected_session(transport::ConnectedSession& conn,
                                      const config::AppSettings& settings,
                                      std::atomic<bool>& stop_flag,
                                      vdd::VirtualDisplaySession* vdd_session,
                                      config::LayoutHistory& layout_history,
                                      const std::function<void(const RuntimeStatus&)>& publish_fn,
                                      std::string* err = nullptr);

private:
    void worker_main(config::AppSettings settings);
    void publish(RuntimeStatus st);

    mutable std::mutex mu_;
    RuntimeStatus status_;
    StatusCallback callback_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};
    std::thread worker_;
};

} // namespace pb::session
