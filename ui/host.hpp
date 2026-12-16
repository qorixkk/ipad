#pragma once

#include "capture.hpp"
#include "config.hpp"
#include "session.hpp"
#include "transport.hpp"
#include "usbmux.hpp"
#include "virtual_display.hpp"
#include "win_text.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

namespace pb::ui {

inline constexpr int kPanelW = 760;
inline constexpr int kPanelH = 700;
inline constexpr wchar_t kAppClass[] = L"PadBridge.ControlPanel.1";
inline constexpr wchar_t kAppTitle[] = L"PadBridge";
inline constexpr wchar_t kSingletonMutex[] = L"Local\\PadBridgeCpp_GuiSingleton";

inline std::wstring format_number(double f, int places = 1) {
    wchar_t s[48]{};
    std::swprintf(s, std::size(s), L"%.*f", places, f);
    return s;
}

inline std::wstring format_pixels(int w, int h) {
    return std::to_wstring(w) + L" × " + std::to_wstring(h);
}

inline std::wstring trim_wide(std::wstring s) {
    auto first = s.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) return {};
    auto last = s.find_last_not_of(L" \t\r\n");
    return s.substr(first, last - first + 1);
}

struct PanelModel {
    static inline constexpr const wchar_t* kFieldLabels[6] = {
        L"传输通道", L"显示模式", L"副屏位置", L"分辨率", L"目标帧率", L"视频码率"
    };

    config::AppSettings settings;
    session::RuntimeStatus runtime;
    vdd::DriverStatus vdd_status;
    bool mux_ready = false;

    std::array<std::vector<std::wstring>, 6> options;
    std::vector<std::string> mode_values;
    std::vector<std::string> res_values;
    std::vector<int> fps_values;
    std::vector<int> bitrate_values;
    std::array<int, 6> val{};

    bool stream = false;
    bool busy = false;
    bool locked = false;
    bool discovering = false;
    bool installing_vdd = false;
    bool preview = false;
    bool footer_warning = false;

    std::wstring address;
    std::wstring link;
    std::wstring size_text;
    std::wstring encoder;
    std::wstring status_badge = L"未连接";
    std::wstring backend;
    std::wstring footer_text;
    std::wstring details_report;

    std::array<float, 4> metric{};
    float queue_ms = 0.f;
    float bitrate_mbps = 0.f;
    std::vector<std::array<float, 4>> history;
    int64_t last_sample_ms = 0;

    bool vdd_ready() const {
        return vdd_status.pnp_installed && (vdd_status.is_admin || vdd_status.task_ready);
    }

    void refresh_environment() {
        vdd_status = vdd::query_status();
        mux_ready = usbmux::service_reachable("127.0.0.1", 27015, 180);
    }

    void rebuild_monitor_choices() {
        options[1] = {L"扩展屏幕", L"镜像电脑主屏"};
        mode_values = {"extend_auto", "mirror"};
        for (const auto& m : capture::enumerate_monitors()) {
            if (!m.primary) {
                std::wstring disp = win::utf8_to_wide(m.name);
                if (disp.starts_with(L"\\\\.\\")) disp.erase(0, 4);
                options[1].push_back(L"已有副屏 " + disp + L" (" + std::to_wstring(m.w) + L"×" + std::to_wstring(m.h) + L")");
                mode_values.push_back(m.name);
            }
        }
        int sel = (settings.display_mode == "mirror") ? 1 : 0;
        if (settings.display_mode == "extend" && !settings.monitor.empty() && settings.monitor != "auto") {
            bool matched = false;
            for (size_t i = 2; i < mode_values.size(); ++i) {
                if (_stricmp(mode_values[i].c_str(), settings.monitor.c_str()) == 0) {
                    sel = static_cast<int>(i);
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                std::wstring saved_disp = win::utf8_to_wide(settings.monitor);
                options[1].push_back(L"已有副屏 " + saved_disp);
                mode_values.push_back(settings.monitor);
                sel = static_cast<int>(mode_values.size()) - 1;
            }
        }
        val[1] = sel;
    }

    void load_from_settings(const config::AppSettings& loaded) {
        settings = loaded;

        options[0] = {L"自动 · USB 优先", L"USB 有线", L"Wi-Fi 无线"};
        val[0] = (settings.transport_mode == transport::Mode::Usb) ? 1
               : (settings.transport_mode == transport::Mode::Wifi) ? 2 : 0;

        rebuild_monitor_choices();

        options[2] = {L"主屏右侧", L"主屏左侧"};
        val[2] = (settings.display_position == "left") ? 1 : 0;

        struct ResPreset { const char* raw; const wchar_t* label; };
        constexpr ResPreset kPresets[] = {
            {"native",    L"iPad 原生"},
            {"2732x2048", L"2732 × 2048"},
            {"2388x1668", L"2388 × 1668"},
            {"2360x1640", L"2360 × 1640"},
            {"2224x1668", L"2224 × 1668"},
            {"2048x1536", L"2048 × 1536"},
            {"1920x1440", L"1920 × 1440"},
            {"1920x1080", L"1920 × 1080"},
            {"1600x1200", L"1600 × 1200"},
            {"1280x960",  L"1280 × 960"}
        };
        options[3].clear();
        res_values.clear();
        int res_sel = -1;
        for (size_t i = 0; i < std::size(kPresets); ++i) {
            options[3].push_back(kPresets[i].label);
            res_values.push_back(kPresets[i].raw);
            if (_stricmp(settings.video.resolution.c_str(), kPresets[i].raw) == 0) {
                res_sel = static_cast<int>(i);
            }
        }
        if (res_sel < 0) {
            if (auto custom = settings.video.custom_size()) {
                res_sel = static_cast<int>(options[3].size());
                options[3].push_back(format_pixels(custom->first, custom->second));
                res_values.push_back(std::to_string(custom->first) + "x" + std::to_string(custom->second));
            } else {
                res_sel = 0;
                settings.video.resolution = "native";
            }
        }
        val[3] = res_sel;

        fps_values = {60, 30};
        if (std::find(fps_values.begin(), fps_values.end(), settings.video.fps) == fps_values.end()) {
            fps_values.push_back(settings.video.fps);
        }
        options[4].clear();
        val[4] = 0;
        for (size_t i = 0; i < fps_values.size(); ++i) {
            options[4].push_back(std::to_wstring(fps_values[i]) + L" FPS");
            if (fps_values[i] == settings.video.fps) val[4] = static_cast<int>(i);
        }

        bitrate_values = {0, 35, 24, 16, 10, 6};
        if (std::find(bitrate_values.begin(), bitrate_values.end(), settings.video.bitrate_mbps) == bitrate_values.end()) {
            bitrate_values.push_back(settings.video.bitrate_mbps);
        }
        options[5].clear();
        val[5] = 0;
        for (size_t i = 0; i < bitrate_values.size(); ++i) {
            options[5].push_back(bitrate_values[i] == 0 ? L"自动" : (std::to_wstring(bitrate_values[i]) + L" Mbps"));
            if (bitrate_values[i] == settings.video.bitrate_mbps) val[5] = static_cast<int>(i);
        }

        address = win::utf8_to_wide(settings.wifi_address);
    }

    bool apply_choice(int field_idx, int selection) {
        if (locked || field_idx < 0 || field_idx >= 6) return false;
        if (selection < 0 || static_cast<size_t>(selection) >= options[field_idx].size()) return false;
        val[field_idx] = selection;

        switch (field_idx) {
            case 0:
                settings.transport_mode = (selection == 1) ? transport::Mode::Usb
                                        : (selection == 2) ? transport::Mode::Wifi
                                                           : transport::Mode::Auto;
                break;
            case 1: {
                const std::string& mv = mode_values[static_cast<size_t>(selection)];
                if (mv == "mirror") {
                    settings.display_mode = "mirror";
                    settings.monitor.clear();
                } else if (mv == "extend_auto") {
                    settings.display_mode = "extend";
                    settings.monitor = "auto";
                } else {
                    settings.display_mode = "extend";
                    settings.monitor = mv;
                }
                break;
            }
            case 2:
                settings.display_position = (selection == 1) ? "left" : "right";
                break;
            case 3:
                settings.video.resolution = res_values[static_cast<size_t>(selection)];
                break;
            case 4:
                settings.video.fps = fps_values[static_cast<size_t>(selection)];
                break;
            case 5:
                settings.video.bitrate_mbps = bitrate_values[static_cast<size_t>(selection)];
                break;
        }
        config::save_settings(settings);
        sync_derived_fields(false);
        return true;
    }

    bool apply_address(const std::wstring& raw_input, std::wstring* err_out = nullptr) {
        if (locked) return false;
        std::wstring cleaned = trim_wide(raw_input);
        std::string utf8 = win::wide_to_utf8(cleaned);
        if (!utf8.empty()) {
            std::string host, err;
            uint16_t port = 9000;
            if (!transport::parse_endpoint(utf8, host, port, &err)) {
                if (err_out) *err_out = win::utf8_to_wide(err);
                return false;
            }
        }
        address = cleaned;
        settings.wifi_address = utf8;
        config::save_settings(settings);
        return true;
    }

    void toggle_wallpaper() {
        if (locked || !settings.auto_extend()) return;
        settings.sync_wallpaper = !settings.sync_wallpaper;
        config::save_settings(settings);
        sync_derived_fields(false);
    }

    void update_runtime(const session::RuntimeStatus& rs, bool controller_running, int64_t sample_ms) {
        runtime = rs;
        bool was_stream = stream;
        locked = controller_running || installing_vdd;
        busy = controller_running;
        stream = controller_running && rs.state == "streaming";
        if (!stream && was_stream) {
            history.clear();
        }

        metric[0] = static_cast<float>(rs.timings.actual_fps);
        metric[1] = static_cast<float>(rs.timings.capture_avg_ms);
        metric[2] = static_cast<float>(rs.timings.encode_avg_ms);
        metric[3] = static_cast<float>(rs.timings.send_avg_ms);
        queue_ms = static_cast<float>(rs.timings.queue_avg_ms);
        bitrate_mbps = static_cast<float>(rs.bitrate_kbps) / 1000.f;

        if (stream && sample_ms > 0 && sample_ms != last_sample_ms) {
            last_sample_ms = sample_ms;
            history.push_back(metric);
            if (history.size() > 36) {
                history.erase(history.begin());
            }
        }
        sync_derived_fields(true);
    }

    void sync_derived_fields(bool) {
        const auto& rs = runtime;
        if (stream) {
            status_badge = L"正在串流";
        } else if (busy) {
            status_badge = (rs.state == "reconnecting") ? L"正在重连" : L"连接中";
        } else if (installing_vdd) {
            status_badge = L"配置驱动";
        } else {
            status_badge = L"未连接";
        }

        if (busy && rs.active_link == "wifi") link = L"Wi-Fi";
        else if (busy && rs.active_link == "usb") link = L"USB";
        else link = (val[0] == 2) ? L"Wi-Fi" : (val[0] == 1) ? L"USB" : L"自动 · USB 优先";

        if (stream && rs.stream_w > 0 && rs.stream_h > 0) {
            size_text = format_pixels(rs.stream_w, rs.stream_h);
        } else {
            size_text = options[3][static_cast<size_t>(val[3])];
        }

        backend = win::utf8_to_wide(rs.capture_backend);
        encoder = win::utf8_to_wide(rs.encoder_name);
        auto enc_pos = encoder.find(L" Encoder");
        if (enc_pos != std::wstring::npos) encoder.resize(enc_pos);

        footer_warning = false;
        if (installing_vdd) {
            footer_text = L"正在安装并配置虚拟副屏驱动与免提权计划任务…";
        } else if (discovering) {
            footer_text = L"正在通过局域网 mDNS 搜索 iPad OpenDisplay…";
        } else if (stream) {
            footer_text = backend + L"    ·    " + encoder + L"    ·    排队 " + format_number(queue_ms, 1) + L" ms";
            if (rs.timings.actual_fps > 0.0 && rs.timings.actual_fps < 0.88 * std::max(1, rs.target_fps)) {
                footer_warning = true;
            }
        } else if (busy) {
            footer_warning = (rs.state == "reconnecting" || rs.state == "problem");
            footer_text = rs.message.empty() ? L"正在与 iPad 建立连接…" : win::utf8_to_wide(rs.message);
        } else if (settings.auto_extend() && !vdd_ready()) {
            footer_warning = true;
            footer_text = vdd_status.pnp_installed
                ? L"虚拟副屏启停任务待修复 — 请在「更多工具」点击安装/修复虚拟副屏驱动"
                : L"未安装虚拟副屏驱动 — 请在「更多工具」安装，或切换为镜像主屏";
        } else if (val[0] == 1 && !mux_ready) {
            footer_warning = true;
            footer_text = L"未检测到 Apple USB 服务 — 请安装 Apple Mobile Device Support 或改用 Wi-Fi";
        } else {
            footer_text = settings.auto_extend()
                ? L"虚拟副屏已就绪    ·    请在 iPad 上打开 OpenDisplay"
                : L"请在 iPad 上打开 OpenDisplay";
        }

        build_details_report();
    }

    void build_details_report() {
        const auto& rs = runtime;
        const std::wstring endpoint = win::utf8_to_wide(rs.endpoint_label);
        if (!stream) {
            std::wstring head = L"当前状态：" + status_badge;
            if (!endpoint.empty()) head += L"  (" + endpoint + L")";
            std::wstring msg = (!busy || rs.message.empty())
                ? L"在 iPad 上打开 OpenDisplay，确认配置后点击「连接 iPad」。"
                : win::utf8_to_wide(rs.message);
            std::wstring env = L"\n\n虚拟副屏组件：";
            if (vdd_ready()) env += L"已就绪";
            else if (vdd_status.pnp_installed) env += win::utf8_to_wide(vdd_status.task_error);
            else env += L"未安装";
            env += mux_ready ? L"\nApple USB 服务：运行中" : L"\nApple USB 服务：未检测到（Wi-Fi 不受影响）";
            if (busy && rs.reconnect_count > 0) {
                env += L"\n本次会话自动重连：" + std::to_wstring(rs.reconnect_count) + L" 次";
            }
            details_report = head + L"\n\n" + msg + env;
            return;
        }

        const std::wstring receiver = win::utf8_to_wide(rs.device_name) + L"  " + format_pixels(rs.panel_w, rs.panel_h);
        const std::wstring stream_line = format_pixels(rs.stream_w, rs.stream_h) + L"  ·  " +
                                         std::to_wstring(rs.target_fps) + L" FPS  ·  " +
                                         format_number(rs.bitrate_kbps / 1000.0, 1) + L" Mbps";
        const std::wstring caps = L"接收端上限：屏幕 " +
            (rs.display_max_fps ? std::to_wstring(*rs.display_max_fps) + L" Hz" : L"未报告") +
            L"  ·  H.264 " + (rs.h264_max_fps ? std::to_wstring(*rs.h264_max_fps) + L" FPS" : L"未报告");

        details_report = L"正在串流    " + endpoint +
            L"\n\n接收端：" + receiver +
            L"\n源屏幕：" + win::utf8_to_wide(rs.capture_monitor) + L"  " +
            format_pixels(rs.capture_w, rs.capture_h) + L"  @" + std::to_wstring(rs.capture_refresh_hz) + L" Hz" +
            L"\n传输目标：" + stream_line +
            L"\n采集与编码：" + win::utf8_to_wide(rs.capture_backend) + L"  ·  " + win::utf8_to_wide(rs.encoder_name) +
            L"\n设置帧率：" + std::to_wstring(rs.requested_fps) + L" FPS\n" + caps;

        if (rs.capture_refresh_hz > 0 && rs.capture_refresh_hz + 1 < rs.target_fps) {
            details_report += L"\n提示：源屏幕刷新率低于发送目标，画面可能包含重复帧。";
        }

        const auto& t = rs.timings;
        details_report += L"\n\n最近 2 秒（电脑发送端）："
            L"\n• 发送帧率：" + format_number(t.actual_fps, 1) + L" FPS"
            L"\n• 屏幕采集：" + format_number(t.capture_avg_ms, 2) + L" ms"
            L"\n• 视频编码：" + format_number(t.encode_avg_ms, 2) + L" ms"
            L"\n• 发送排队：" + format_number(t.queue_avg_ms, 2) + L" ms"
            L"\n• 网络发送：" + format_number(t.send_avg_ms, 2) + L" ms"
            L"\n• 最大发帧间隔：" + format_number(t.frame_interval_max_ms, 2) + L" ms"
            L"\n• 本次会话自动重连：" + std::to_wstring(rs.reconnect_count) + L" 次";

        const double budget = 1000.0 / std::max(1, rs.target_fps);
        const double costs[] = {t.capture_avg_ms, t.encode_avg_ms, t.queue_avg_ms, t.send_avg_ms};
        if (t.actual_fps > 0.0 && t.actual_fps < 0.9 * rs.target_fps) {
            int idx = static_cast<int>(std::max_element(std::begin(costs), std::end(costs)) - std::begin(costs));
            if (costs[idx] >= budget * 0.5) {
                constexpr const wchar_t* kAdvice[] = {
                    L"采集耗时偏高，建议降低分辨率。",
                    L"编码耗时偏高，建议降低分辨率或改选 30 FPS。",
                    L"排队耗时偏高，建议降低视频码率或改用 USB。",
                    L"发送耗时偏高，建议降低视频码率或检查无线网络。"
                };
                details_report += std::wstring(L"\n\n诊断建议：") + kAdvice[idx] +
                                  L"（单帧预算 " + format_number(budget, 2) + L" ms）";
            }
        }
        if (!rs.wallpaper_status.empty()) {
            details_report += L"\n壁纸状态：" + win::utf8_to_wide(rs.wallpaper_status);
        }
    }

    // Populates the model from %LOCALAPPDATA%\PadBridgeCpp\runtime\state.json for --preview / --sample mode.
    void load_snapshot_from_disk() {
        const auto doc = config::read_json_file(config::state_path());
        if (!doc.is_object() || doc.as_object().empty()) {
            sync_derived_fields(false);
            return;
        }
        session::RuntimeStatus rs;
        rs.state = doc.get("state").as_string("off");
        rs.active_link = doc.get("active_link").as_string();
        rs.endpoint_label = doc.get("endpoint").as_string();
        rs.device_name = doc.get("device_name").as_string("iPad");
        rs.receiver_id = doc.get("receiver_id").as_string();
        if (doc.get("panel").is_array() && doc.get("panel").as_array().size() == 2) {
            rs.panel_w = static_cast<int>(doc.get("panel").as_array()[0].as_int());
            rs.panel_h = static_cast<int>(doc.get("panel").as_array()[1].as_int());
        }
        if (doc.get("capture_size").is_array() && doc.get("capture_size").as_array().size() == 2) {
            rs.capture_w = static_cast<int>(doc.get("capture_size").as_array()[0].as_int());
            rs.capture_h = static_cast<int>(doc.get("capture_size").as_array()[1].as_int());
        }
        if (doc.get("stream_size").is_array() && doc.get("stream_size").as_array().size() == 2) {
            rs.stream_w = static_cast<int>(doc.get("stream_size").as_array()[0].as_int());
            rs.stream_h = static_cast<int>(doc.get("stream_size").as_array()[1].as_int());
        }
        rs.capture_monitor = doc.get("capture_monitor").as_string();
        rs.capture_backend = doc.get("capture_backend").as_string();
        rs.wallpaper_status = doc.get("wallpaper_status").as_string();
        rs.capture_refresh_hz = static_cast<int>(doc.get("capture_refresh_hz").as_int());
        rs.requested_fps = static_cast<int>(doc.get("requested_fps").as_int(settings.video.fps));
        rs.target_fps = static_cast<int>(doc.get("target_fps").as_int(settings.video.fps));
        if (doc.get("display_max_fps").is_int()) rs.display_max_fps = static_cast<int>(doc.get("display_max_fps").as_int());
        if (doc.get("h264_max_fps").is_int()) rs.h264_max_fps = static_cast<int>(doc.get("h264_max_fps").as_int());
        rs.bitrate_kbps = static_cast<int>(doc.get("bitrate_kbps").as_int());
        rs.encoder_name = doc.get("encoder").as_string();
        rs.timings.actual_fps = doc.get("actual_fps").as_double();
        rs.timings.capture_avg_ms = doc.get("capture_ms").as_double();
        rs.timings.encode_avg_ms = doc.get("encode_ms").as_double();
        rs.timings.send_avg_ms = doc.get("send_ms").as_double();
        rs.timings.queue_avg_ms = doc.get("queue_ms").as_double();
        rs.reconnect_count = static_cast<int>(doc.get("reconnect_count").as_int());
        rs.message = doc.get("message").as_string();

        int64_t updated_ms = doc.get("updated_ms").as_int(0);
        int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        bool active_now = (rs.state == "streaming" || rs.state == "dialing" || rs.state == "reconnecting") &&
                          (updated_ms > 0 && std::abs(now_ms - updated_ms) < 8000);
        update_runtime(rs, active_now, updated_ms);
    }
};

} // namespace pb::ui
