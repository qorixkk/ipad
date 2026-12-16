#include "protocol.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace pb::protocol {

namespace {

void write_be32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    dst[3] = static_cast<uint8_t>(v & 0xFF);
}

uint32_t read_be32(const uint8_t* src) {
    return (static_cast<uint32_t>(src[0]) << 24) |
           (static_cast<uint32_t>(src[1]) << 16) |
           (static_cast<uint32_t>(src[2]) << 8) |
           static_cast<uint32_t>(src[3]);
}

bool int_at_least(const json::Value& v, int lo) {
    return v.is_int() && v.as_int() >= lo;
}

std::optional<double> pos_num(const json::Value& v) {
    if (!v.is_number()) return std::nullopt;
    double d = v.as_double();
    if (!std::isfinite(d) || d <= 0.0) return std::nullopt;
    return d;
}

std::optional<int> frame_rate(const json::Value& v) {
    const auto n = pos_num(v);
    if (!n || *n < 1 || *n > std::numeric_limits<int>::max()) return std::nullopt;
    return static_cast<int>(*n);
}

std::optional<int> tighter_int(std::optional<int> a, std::optional<double> b) {
    if (!b.has_value()) return a;
    int bi = static_cast<int>(*b);
    if (!a.has_value()) return bi;
    return std::min(*a, bi);
}

} // namespace

std::vector<uint8_t> frame(const uint8_t* data, size_t len) {
    std::vector<uint8_t> out(4 + len);
    write_be32(out.data(), static_cast<uint32_t>(len));
    if (len > 0) {
        std::memcpy(out.data() + 4, data, len);
    }
    return out;
}

std::vector<uint8_t> frame(std::string_view payload) {
    return frame(reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
}

bool is_control(const uint8_t* data, size_t len) {
    if (len == 0 || len >= MAX_CONTROL) return false;
    if (data[0] != '{') return false;
    return std::memchr(data, 0, len) == nullptr;
}

std::vector<uint8_t> encode_control(const json::Value& msg) {
    std::string s = msg.dump(false);
    if (!is_control(reinterpret_cast<const uint8_t*>(s.data()), s.size())) {
        return {};
    }
    return frame(s);
}

std::vector<uint8_t> encode_video(const std::vector<uint8_t>& access_unit,
                                  std::optional<int64_t> cap_ms,
                                  std::optional<int64_t> snd_ms) {
    std::string prefix;
    if (cap_ms.has_value() && snd_ms.has_value()) {
        json::Value hdr = json::Value::object({
            {"cap", *cap_ms},
            {"snd", *snd_ms}
        });
        prefix = hdr.dump(false);
    }
    const size_t total = prefix.size() + access_unit.size();
    std::vector<uint8_t> out(4 + total);
    write_be32(out.data(), static_cast<uint32_t>(total));
    if (!prefix.empty()) {
        std::memcpy(out.data() + 4, prefix.data(), prefix.size());
    }
    if (!access_unit.empty()) {
        std::memcpy(out.data() + 4 + prefix.size(), access_unit.data(), access_unit.size());
    }
    return out;
}

std::vector<uint8_t> welcome() {
    return encode_control(json::Value::object({
        {"type", "welcome"},
        {"pv", SENDER_PV},
        {"min", SENDER_MIN_PV}
    }));
}

std::vector<uint8_t> pong(const json::Value& t_token, int64_t now_ms) {
    json::Value msg = json::Value::object({
        {"type", "pong"},
        {"mt", now_ms}
    });
    msg["t"] = t_token;
    return encode_control(msg);
}

std::vector<uint8_t> ping(int cap_fps) {
    return encode_control(json::Value::object({
        {"type", "ping"},
        {"capFps", cap_fps}
    }));
}

std::vector<uint8_t> stream_config(int width, int height, int fps) {
    return encode_control(json::Value::object({
        {"type", "streamConfig"},
        {"codec", "h264"},
        {"width", width},
        {"height", height},
        {"framesPerSecond", fps}
    }));
}

std::vector<uint8_t> cursor_hide() {
    return encode_control(json::Value::object({
        {"type", "cursor"},
        {"v", 0}
    }));
}

bool Deframer::feed(const uint8_t* data, size_t len,
                    std::vector<std::vector<uint8_t>>& out_frames,
                    std::string* err) {
    if (len > 0) {
        buf_.insert(buf_.end(), data, data + len);
    }
    size_t offset = 0;
    while (buf_.size() - offset >= 4) {
        uint32_t n = read_be32(buf_.data() + offset);
        if (n == 0 || n >= MAX_INBOUND) {
            if (err) *err = "bad inbound frame length: " + std::to_string(n);
            return false;
        }
        if (buf_.size() - offset < 4 + n) {
            break;
        }
        out_frames.emplace_back(buf_.begin() + offset + 4, buf_.begin() + offset + 4 + n);
        offset += 4 + n;
    }
    if (offset > 0) {
        if (offset == buf_.size()) buf_.clear();
        else buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(offset));
    }
    return true;
}

json::Value decode_control(const uint8_t* data, size_t len) {
    std::string_view sv(reinterpret_cast<const char*>(data), len);
    json::Value msg;
    if (!json::parse(sv, msg, nullptr)) return json::Value(nullptr);
    if (!msg.is_object() || !msg.get("type").is_string()) return json::Value(nullptr);
    return msg;
}

json::Value decode_control(const std::vector<uint8_t>& payload) {
    return decode_control(payload.data(), payload.size());
}

std::optional<std::pair<int, int>> panel_pixels(const json::Value& hello) {
    const auto& panel = hello.get("panel");
    if (panel.is_object()) {
        const auto& pw = panel.get("pixelsWide");
        const auto& ph = panel.get("pixelsHigh");
        const auto& scale = panel.get("scale");
        const auto& pt_w = panel.get("pointsWide");
        const auto& pt_h = panel.get("pointsHigh");
        bool points_ok = (pt_w.is_null() && pt_h.is_null()) ||
                         (int_at_least(pt_w, 2) && int_at_least(pt_h, 2));
        bool scale_ok = scale.is_number() && scale.as_double() > 0.0 && std::isfinite(scale.as_double());
        if (int_at_least(pw, 2) && int_at_least(ph, 2) && scale_ok && points_ok) {
            return std::make_pair(static_cast<int>(pw.as_int()), static_cast<int>(ph.as_int()));
        }
    }
    const auto& pw = hello.get("pixelsWide");
    const auto& ph = hello.get("pixelsHigh");
    if (int_at_least(pw, 2) && int_at_least(ph, 2)) {
        return std::make_pair(static_cast<int>(pw.as_int()), static_cast<int>(ph.as_int()));
    }
    return std::nullopt;
}

DecodeLimits decode_limits(const json::Value& hello, int target_fps) {
    DecodeLimits lim;
    if (auto w = pos_num(hello.get("maxEncodeWide"))) lim.max_w = static_cast<int>(*w);
    if (auto h = pos_num(hello.get("maxEncodeHigh"))) lim.max_h = static_cast<int>(*h);

    const auto& caps = hello.get("videoCaps");
    if (caps.is_array()) {
        const json::Value* best = nullptr;
        std::pair<int, double> best_score{};
        for (const auto& entry : caps.as_array()) {
            if (!entry.is_object() || entry.get("codec").as_string() != "h264") continue;
            double ew = pos_num(entry.get("maxWidth")).value_or(1e9);
            double eh = pos_num(entry.get("maxHeight")).value_or(1e9);
            // Prefer larger frames when profiles offer the same effective rate.
            const auto rate = frame_rate(entry.get("maxFrameRate")).value_or(target_fps);
            const auto score = std::pair{std::min(target_fps, rate), ew * eh};
            if (!best || score > best_score) {
                best = &entry;
                best_score = score;
            }
        }
        if (best) {
            lim.max_w = tighter_int(lim.max_w, pos_num(best->get("maxWidth")));
            lim.max_h = tighter_int(lim.max_h, pos_num(best->get("maxHeight")));
            lim.max_fps = frame_rate(best->get("maxFrameRate"));
            lim.max_pps = pos_num(best->get("maxPixelsPerSecond"));
        }
    }
    return lim;
}

VideoPlan negotiate_video(const json::Value& hello, int requested_fps) {
    VideoPlan plan;
    plan.display_max_fps = frame_rate(hello.get("displayMaxFrameRate"));
    plan.fps = std::clamp(requested_fps, 1, MAX_SENDER_FPS);
    if (plan.display_max_fps) plan.fps = std::min(plan.fps, *plan.display_max_fps);
    plan.limits = decode_limits(hello, plan.fps);
    if (plan.limits.max_fps) plan.fps = std::min(plan.fps, *plan.limits.max_fps);
    return plan;
}

bool validate_hello(const json::Value& hello, const std::string& expected_id, std::string* err) {
    if (!hello.is_object() || hello.get("type").as_string() != "hello" || !panel_pixels(hello).has_value()) {
        if (err) *err = "目标设备没有返回有效的 OpenDisplay hello 握手。";
        return false;
    }
    int64_t pv = hello.contains("pv") ? (hello.get("pv").is_int() ? hello.get("pv").as_int() : -1) : 1;
    if (pv < 1 || pv > 4) {
        if (err) *err = "接收端协议版本暂不兼容 (pv=" + std::to_string(pv) + ")。";
        return false;
    }
    if (!expected_id.empty()) {
        std::string got_id = hello.get("id").as_string();
        if (!got_id.empty() && got_id != expected_id) {
            if (err) *err = "接收端身份发生变化，请重新搜索或重连。";
            return false;
        }
    }
    return true;
}

std::pair<int, int> mirror_size(int width, int height,
                                const DecodeLimits& limits,
                                std::optional<std::pair<int, int>> bound,
                                int fps) {
    double max_w = limits.max_w.value_or(width);
    double max_h = limits.max_h.value_or(height);
    double scale = std::min({1.0, max_w / width, max_h / height});
    if (bound.has_value() && bound->first > 0 && bound->second > 0) {
        scale = std::min({scale,
                          static_cast<double>(bound->first) / width,
                          static_cast<double>(bound->second) / height});
    }
    if (limits.max_pps.has_value() && *limits.max_pps > 0.0 && fps > 0) {
        scale = std::min(scale, std::sqrt(*limits.max_pps / (static_cast<double>(fps) * width * height)));
    }
    // Round width to even (or multiple of 2) as required by H.264 4:2:0
    int w = (static_cast<int>(width * scale) / 2) * 2;
    int h = (static_cast<int>(height * scale) / 2) * 2;
    w = std::max(2, w);
    h = std::max(2, h);
    return {w, h};
}

} // namespace pb::protocol
