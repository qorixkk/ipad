#include "dashboard.hpp"
#include "nv12.hpp"
#include "protocol.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <random>

namespace {
void check(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

// Reference the pre-optimization per-pixel equations, including the order
// of nearest-neighbour scaling and rounding of the 2x2 chroma averages.
void check_frame(pb::encoder::Nv12Converter& converter, int sw, int sh, int w, int h) {
    std::mt19937 rng(sw * 7919 + sh);
    std::vector<uint8_t> input(sw * sh * 4 + 1);
    for (auto& b : input) b = static_cast<uint8_t>(rng());
    auto* src = input.data() + 1; // exercise unaligned loads
    if (sw >= 8) {
        for (int y = 0; y < std::min(sh, 2); ++y) {
            for (int x = 0; x < 8; ++x) {
                for (int c = 0; c < 3; ++c) src[(y * sw + x) * 4 + c] = (x & (1 << c)) ? 255 : 0;
            }
        }
    }
    std::vector<uint8_t> data(w * h * 3 / 2 + 2, 0xcc);
    auto* out = data.data() + 1;
    converter.prepare(sw, w);
    converter.convert(src, sw, sh, out, w, h);
    check(data.front() == 0xcc && data.back() == 0xcc, "NV12 output overrun");
    for (int y = 0; y < h; y += 2) {
        for (int x = 0; x < w; x += 2) {
            int b = 0, g = 0, r = 0;
            for (int j = y; j < y + 2; ++j) {
                for (int i = x; i < x + 2; ++i) {
                    auto p = src + ((j * sh / h) * sw + i * sw / w) * 4;
                    int lum = ((47 * p[2] + 157 * p[1] + 16 * p[0] + 128) >> 8) + 16;
                    check(out[j * w + i] == lum, "luma mismatch");
                    b += p[0]; g += p[1]; r += p[2];
                }
            }
            b = (b + 2) / 4; g = (g + 2) / 4; r = (r + 2) / 4;
            int u = ((-26 * r - 87 * g + 112 * b + 128) >> 8) + 128;
            int v = ((112 * r - 102 * g - 10 * b + 128) >> 8) + 128;
            int offset = w * h + (y / 2) * w + x;
            check(out[offset] == u && out[offset + 1] == v, "chroma mismatch");
        }
    }
}

void check_negotiation() {
    using pb::protocol::negotiate_video;
    using pb::json::Value;
    Value hello = Value::object();
    auto plan = negotiate_video(hello, 90);
    check(plan.fps == 90 && !plan.display_max_fps && !plan.limits.max_fps,
          "legacy receiver must keep requested FPS with unknown caps");
    hello["displayMaxFrameRate"] = 120;
    check(negotiate_video(hello, 60).fps == 60, "do not exceed the user's limit");
    hello["videoCaps"] = Value::array({Value::object({{"codec", "h264"}, {"maxFrameRate", 60},
                                                   {"maxPixelsPerSecond", 2360 * 1640 * 60}})});
    plan = negotiate_video(hello, 90);
    check(plan.fps == 60 && plan.display_max_fps == 120 && plan.limits.max_fps == 60, "respect H.264 decode limit");
    auto size = pb::protocol::mirror_size(2360, 1640, plan.limits, std::nullopt, plan.fps);
    check(size == std::pair{2360, 1640}, "use negotiated FPS for pixel limit");
    hello["displayMaxFrameRate"] = 30.0;
    check(negotiate_video(hello, 90).fps == 30, "screen limit is tighter");
    hello["displayMaxFrameRate"] = 0;
    check(negotiate_video(hello, 90).fps == 60, "ignore invalid screen limit");

    hello["displayMaxFrameRate"] = 60;
    check(negotiate_video(hello, 120).fps == 60, "normal 120 FPS respects caps");
    check(negotiate_video(hello, 90, true).fps == 60, "override only applies to 120 FPS");
    plan = negotiate_video(hello, 120, true);
    check(plan.fps == 120 && plan.display_max_fps == 60 && plan.limits.max_fps == 60,
          "force 120 bypasses both rate caps, but retains them for diagnostics");
    size = pb::protocol::mirror_size(2360, 1640, plan.limits, std::nullopt, plan.fps);
    check(size.first < 2360 && size.first * size.second * plan.fps <= 2360 * 1640 * 60,
          "force 120 must still honor the receiver pixel budget");

    hello["videoCaps"] = Value::array({
        Value::object({{"codec", "h264"}, {"maxWidth", 3840}, {"maxHeight", 2160}, {"maxFrameRate", 60}}),
        Value::object({{"codec", "h264"}, {"maxWidth", 1920}, {"maxHeight", 1080}, {"maxFrameRate", 120}})});
    plan = negotiate_video(hello, 120);
    check(plan.fps == 60 && plan.limits.max_w == 3840, "prefer larger profile at equal effective rate");
    hello["displayMaxFrameRate"] = 120;
    plan = negotiate_video(hello, 120);
    check(plan.fps == 120 && plan.limits.max_w == 1920 && plan.limits.max_h == 1080,
          "keep a supported 120 FPS profile and its own size limits together");
}

void check_forced_setting() {
    using pb::config::VideoOptions;
    using pb::json::Value;
    auto opts = VideoOptions::from_json(Value::object({{"fps", 120}}));
    check(!opts.force_120, "old 120 FPS settings must never enable the override");
    opts.force_120 = true;
    check(opts.validate() && VideoOptions::from_json(opts.to_json()).force_120, "save forced mode");
    opts.fps = 60;
    check(!opts.validate() && !VideoOptions::from_json(opts.to_json()).force_120, "ignore stale override");
    opts.fps = 121;
    check(!VideoOptions::from_json(opts.to_json()).force_120, "clamping invalid settings must not enable forced mode");
}

void check_status() {
    pb::session::RuntimeStatus rs;
    rs.state = "streaming";
    rs.endpoint_label = "Wi-Fi (192.168.1.25:9000)";
    rs.reconnect_count = 3;
    rs.requested_fps = rs.target_fps = 90;
    rs.timings = {25.7, 10.98, 27.25, 0.45, 0.07, 48.25};
    pb::ui::Dashboard dashboard;
    dashboard.update(rs);
    check(dashboard.details.find(L"自动重连：3 次") != std::wstring::npos, "show reconnects while streaming");
    check(dashboard.warning && dashboard.slow_column == 2, "highlight encoding");
    check(dashboard.values[3] == L"0.07" && dashboard.values[4] == L"0.45", "queue vs send order");
    check(dashboard.headline.ends_with(L"192.168.1.25") && dashboard.details.find(L":9000") != std::wstring::npos,
          "preserve full endpoint in details");
    rs.timings.actual_fps = 89.7;
    dashboard.update(rs);
    check(!dashboard.warning && dashboard.slow_column == -1, "clear bottleneck");
    rs.requested_fps = 120;
    rs.target_fps = 60;
    rs.display_max_fps = 120;
    rs.h264_max_fps = 60;
    dashboard.update(rs);
    check(dashboard.hint.find(L"120 Hz") != std::wstring::npos && dashboard.hint.find(L"H.264 60 FPS") != std::wstring::npos,
          "distinguish panel and decoder ceilings");
    rs.force_120 = true;
    rs.target_fps = 120;
    rs.display_max_fps = rs.capture_refresh_hz = 60;
    rs.timings.actual_fps = 54.8;
    dashboard.update(rs);
    check(dashboard.warning && dashboard.hint.find(L"强制 120 FPS") != std::wstring::npos &&
          dashboard.hint.find(L"60 Hz") != std::wstring::npos && dashboard.values[0] == L"54.8" &&
          dashboard.details.find(L"画面可能重复") != std::wstring::npos, "forced target must not mask real FPS or caps");
    rs.state = "off";
    dashboard.update(rs);
    check(dashboard.warning && dashboard.hint.find(L"丢帧") != std::wstring::npos, "warn before forced connection");
    rs.force_120 = false;
    rs.state = "reconnecting";
    rs.message = std::string(500, 'Z');
    dashboard.update(rs);
    check(!dashboard.live && dashboard.details.find(std::wstring(500, L'Z')) != std::wstring::npos,
          "long error should remain accessible");
}
} // namespace

int main() {
    pb::encoder::Nv12Converter converter;
    for (int width = 2; width <= 66; width += 2) {
        check_frame(converter, width, 24, width, 24);
        check_frame(converter, 83, 31, width, 18);
        check_frame(converter, 13, 7, width, 12);
    }
    check_frame(converter, 2360, 1640, 2360, 1640);
    check_frame(converter, 1938, 1124, 1938, 1082); // parallel, partial row batch and SIMD tail
    check_frame(converter, 1920, 1080, 1920, 1080);
    check_frame(converter, 2360, 1640, 2360, 1640);
    check_frame(converter, 3840, 2160, 1920, 1080);
    check_frame(converter, 1640, 2360, 1640, 2358);
    check_negotiation();
    check_forced_setting();
    check_status();
}
