#pragma once

#include "json.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pb::protocol {

constexpr uint32_t MAX_INBOUND = (1u << 20);  // 1 MiB
constexpr uint32_t MAX_CONTROL = 32768u;
constexpr int SENDER_PV = 3;      // Supports pv 1..3 (including Apple Pencil pv=3)
constexpr int SENDER_MIN_PV = 1;

struct DecodeLimits {
    std::optional<int> max_w;
    std::optional<int> max_h;
    std::optional<int> max_fps;
    std::optional<double> max_pps;
};

struct VideoPlan {
    DecodeLimits limits;
    std::optional<int> display_max_fps;
    int fps = 0;
};

// Length-prefixed 4-byte big-endian frame.
std::vector<uint8_t> frame(const uint8_t* data, size_t len);
std::vector<uint8_t> frame(std::string_view payload);

bool is_control(const uint8_t* data, size_t len);

// Encode JSON control message as length-prefixed frame.
std::vector<uint8_t> encode_control(const json::Value& msg);

// Encode H.264 Annex B access unit with optional {"cap":ms,"snd":ms} telemetry prefix.
std::vector<uint8_t> encode_video(const std::vector<uint8_t>& access_unit,
                                  std::optional<int64_t> cap_ms = std::nullopt,
                                  std::optional<int64_t> snd_ms = std::nullopt);

std::vector<uint8_t> welcome();
std::vector<uint8_t> pong(const json::Value& t_token, int64_t now_ms);
std::vector<uint8_t> ping(int cap_fps);
std::vector<uint8_t> stream_config(int width, int height, int fps);
std::vector<uint8_t> cursor_hide();

// Reassemble inbound length-prefixed frames from TCP stream chunks.
class Deframer {
public:
    bool feed(const uint8_t* data, size_t len, std::vector<std::vector<uint8_t>>& out_frames, std::string* err = nullptr);
    void clear() { buf_.clear(); }

private:
    std::vector<uint8_t> buf_;
};

// Decode JSON control payload; returns Null if invalid or missing string "type".
json::Value decode_control(const uint8_t* data, size_t len);
json::Value decode_control(const std::vector<uint8_t>& payload);

std::optional<std::pair<int, int>> panel_pixels(const json::Value& hello);
DecodeLimits decode_limits(const json::Value& hello, int target_fps = 1);
// Force mode overrides only frame-rate limits. Keep the selected H.264
// profile's resolution and pixel-throughput limits for mirror_size().
VideoPlan negotiate_video(const json::Value& hello, int requested_fps, bool force_120 = false);

bool validate_hello(const json::Value& hello, const std::string& expected_id, std::string* err = nullptr);

std::pair<int, int> mirror_size(int width, int height,
                                const DecodeLimits& limits,
                                std::optional<std::pair<int, int>> bound,
                                int fps);

} // namespace pb::protocol
