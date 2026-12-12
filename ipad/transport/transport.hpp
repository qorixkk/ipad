#pragma once

#include "json.hpp"

#include <winsock2.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace pb::transport {

enum class Mode {
    Auto, // Dual-channel: prefer USB (usbmuxd), automatically fall back to Wi-Fi (IP / mDNS)
    Usb,  // USB only via usbmuxd 127.0.0.1:27015 -> port 9000
    Wifi  // Wi-Fi only via manual IP/.local or mDNS _opensidecar._tcp.local.
};

std::string mode_to_string(Mode m);
Mode mode_from_string(const std::string& s);

struct WinsockGuard {
    WinsockGuard();
    ~WinsockGuard();
    bool ok = false;
};

struct ConnectedSession {
    SOCKET sock = INVALID_SOCKET;
    Mode active_mode = Mode::Usb; // Either Usb or Wifi
    std::string endpoint_label;   // e.g., "USB (DeviceID 3)" or "Wi-Fi (192.168.1.25:9000)"
    std::string wifi_endpoint;    // Remembered resolved Wi-Fi host:port for fast reconnect
    std::string receiver_id;
    json::Value hello;
};

bool parse_endpoint(const std::string& text, std::string& out_host, uint16_t& out_port, std::string* err = nullptr);
std::string format_endpoint(const std::string& host, uint16_t port = 9000);
void configure_video_socket(SOCKET s);

bool send_all(SOCKET s, const uint8_t* data, size_t len);
bool recv_exact(SOCKET s, uint8_t* buf, size_t len);
// Poll for readability without repeatedly timing out a blocking Winsock recv.
int recv_interruptible(SOCKET s, uint8_t* buf, int capacity, const std::atomic<bool>* stop,
                       std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max());

SOCKET connect_tcp(const std::string& host, uint16_t port, int timeout_ms = 2500, std::string* err = nullptr);

// Dial OpenDisplay receiver using Auto (USB -> Wi-Fi), Usb, or Wifi, and validate initial `hello`.
bool dial_receiver(Mode requested_mode,
                   const std::string& configured_wifi_addr,
                   const std::string& last_known_wifi_addr,
                   const std::string& expected_receiver_id,
                   ConnectedSession& out_conn,
                   std::string* err = nullptr,
                   uint16_t usb_target_port = 9000,
                   const std::string& mux_host = "127.0.0.1",
                   uint16_t mux_port = 27015,
                   const std::atomic<bool>* stop = nullptr);

// Briefly keep the desktop attached while the known receiver becomes ready.
// No discovery or fallback to another device inside this recovery window.
bool redial_wifi(const std::string& endpoint, const std::string& receiver_id,
                 ConnectedSession& out, std::string* err, const std::atomic<bool>& stop);

struct SenderTimings {
    double actual_fps = 0.0;
    double capture_avg_ms = 0.0;
    double encode_avg_ms = 0.0;
    double send_avg_ms = 0.0;
    double queue_avg_ms = 0.0;
    double frame_interval_max_ms = 0.0;
};

// Bounded asynchronous TCP writer:
// - Preserves strict ordering between control frames and H.264 reference frames
// - Limits queued video frames to 1 so slow Wi-Fi backpressures capture instead of buffering stale frames
class StreamSender {
public:
    StreamSender(SOCKET sock, std::atomic<bool>& stop_flag);
    ~StreamSender();

    bool send_control(std::vector<uint8_t> framed_control);

    // Only the capture thread submits video. Once a slot is available, the
    // writer can only free more space until that thread submits its next frame.
    bool wait_for_video_slot(std::chrono::milliseconds timeout);

    // Blocks if 1 video frame is already queued waiting for TCP send, keeping latency minimal.
    // `encoded_aus`: list of (annexb_au, is_idr) for the captured frame.
    bool submit_video(std::vector<std::pair<std::vector<uint8_t>, bool>>&& encoded_aus,
                      int64_t captured_epoch_ms,
                      double capture_ms,
                      double encode_ms,
                      bool* out_first_sent = nullptr);

    bool ok() const { return !failed_.load(); }
    std::string error() const;

    void reset_stats();
    SenderTimings stats() const;
    bool first_video_sent() const { return first_video_sent_.load(); }
    std::chrono::steady_clock::time_point first_video_sent_at() const;

    void close();

private:
    struct Item {
        bool is_video = false;
        std::vector<std::vector<uint8_t>> raw_aus;
        std::vector<uint8_t> control_bytes;
        int64_t captured_epoch_ms = 0;
        double capture_ms = 0.0;
        double encode_ms = 0.0;
        std::chrono::steady_clock::time_point queued_at;
    };

    struct Sample {
        std::chrono::steady_clock::time_point sent_at;
        double capture_ms = 0.0;
        double encode_ms = 0.0;
        double send_ms = 0.0;
        double queue_ms = 0.0;
    };

    void run_loop();

    SOCKET sock_ = INVALID_SOCKET;
    std::atomic<bool>& stop_flag_;
    std::atomic<bool> closed_{false};
    std::atomic<bool> failed_{false};
    std::atomic<bool> first_video_sent_{false};

    mutable std::mutex mu_;
    std::condition_variable cv_not_empty_;
    std::condition_variable cv_video_slot_;
    std::deque<Item> queue_;
    int queued_video_frames_ = 0;
    std::string err_msg_;

    mutable std::mutex stats_mu_;
    std::deque<Sample> samples_;
    std::chrono::steady_clock::time_point first_sent_tp_{};

    std::thread worker_;
};

} // namespace pb::transport
