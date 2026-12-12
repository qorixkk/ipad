#include "session.hpp"
#include "high_res_timer.hpp"
#include "capture.hpp"
#include "encoder.hpp"
#include "input.hpp"
#include "protocol.hpp"
#include "virtual_display.hpp"
#include "wallpaper.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <fstream>

namespace pb::session {

namespace {

int64_t epoch_ms_now() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

void append_log(const std::string& line) {
    std::error_code ec;
    auto path = config::log_path();
    std::filesystem::create_directories(path.parent_path(), ec);
    if (std::filesystem::exists(path, ec) && std::filesystem::file_size(path, ec) > 2 * 1024 * 1024) {
        auto bak = path;
        bak += L".1";
        MoveFileExW(path.c_str(), bak.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    std::ofstream ofs(path, std::ios::binary | std::ios::app);
    if (ofs) {
        ofs << epoch_ms_now() << " " << line << "\n";
    }
}

} // namespace

StreamController::StreamController() = default;

StreamController::~StreamController() {
    stop();
}

void StreamController::set_callback(StatusCallback cb) {
    std::lock_guard<std::mutex> lk(mu_);
    callback_ = std::move(cb);
}

RuntimeStatus StreamController::status() const {
    std::lock_guard<std::mutex> lk(mu_);
    return status_;
}

void StreamController::publish(RuntimeStatus st) {
    StatusCallback cb;
    {
        std::lock_guard<std::mutex> lk(mu_);
        status_ = st;
        cb = callback_;
    }

    json::Value doc = json::Value::object({
        {"state", st.state},
        {"active_link", st.active_link},
        {"endpoint", st.endpoint_label},
        {"device_name", st.device_name},
        {"receiver_id", st.receiver_id},
        {"panel", json::Value::array({st.panel_w, st.panel_h})},
        {"capture_monitor", st.capture_monitor},
        {"capture_backend", st.capture_backend},
        {"wallpaper_status", st.wallpaper_status},
        {"capture_size", json::Value::array({st.capture_w, st.capture_h})},
        {"capture_refresh_hz", st.capture_refresh_hz},
        {"stream_size", json::Value::array({st.stream_w, st.stream_h})},
        {"requested_fps", st.requested_fps},
        {"target_fps", st.target_fps},
        {"force_120", st.force_120},
        {"display_max_fps", st.display_max_fps ? json::Value(*st.display_max_fps) : json::Value(nullptr)},
        {"h264_max_fps", st.h264_max_fps ? json::Value(*st.h264_max_fps) : json::Value(nullptr)},
        {"bitrate_kbps", st.bitrate_kbps},
        {"encoder", st.encoder_name},
        {"actual_fps", st.timings.actual_fps},
        {"capture_ms", st.timings.capture_avg_ms},
        {"encode_ms", st.timings.encode_avg_ms},
        {"send_ms", st.timings.send_avg_ms},
        {"queue_ms", st.timings.queue_avg_ms},
        {"reconnect_count", st.reconnect_count},
        {"message", st.message},
        {"updated_ms", epoch_ms_now()}
    });
    config::write_json_atomic(config::state_path(), doc);

    if (cb) cb(st);
}

bool StreamController::start(const config::AppSettings& settings, std::string* err) {
    if (running_.load()) {
        if (err) *err = "串流会话已在运行中。";
        return false;
    }
    if (!settings.video.validate(err)) {
        return false;
    }
    if (settings.auto_extend() && !vdd::is_available(err)) return false;

    stop();
    stop_flag_.store(false);
    running_.store(true);
    worker_ = std::thread([this, settings]() { worker_main(settings); });
    return true;
}

void StreamController::stop() {
    stop_flag_.store(true);
    if (worker_.joinable()) {
        worker_.join();
    }
    running_.store(false);
}

StreamController::SessionEnd StreamController::run_connected_session(transport::ConnectedSession& conn,
                                             const config::AppSettings& settings,
                                             std::atomic<bool>& stop_flag,
                                             vdd::VirtualDisplaySession* vdd_session,
                                             config::LayoutHistory& layout_history,
                                             const std::function<void(const RuntimeStatus&)>& publish_fn,
                                             std::string* err) {
    SessionEnd reason = SessionEnd::Closed;
    json::Value hello = conn.hello;
    std::string expected_id = settings.receiver_id.empty() ? hello.get("id").as_string() : settings.receiver_id;

    std::mutex msg_mu;
    std::deque<json::Value> inbound_msgs;
    std::atomic<bool> reader_stop{false};
    std::atomic<bool> reader_eof{false};
    std::string reader_err;
    bool reader_socket_error = false;
    std::atomic<ULONGLONG> last_rx_ms{GetTickCount64()};

    std::thread reader([&]() {
        protocol::Deframer deframer;
        uint8_t buf[32768];
        std::vector<std::vector<uint8_t>> frames;
        while (!reader_stop.load() && !stop_flag.load()) {
            int n = transport::recv_interruptible(conn.sock, buf, sizeof(buf), &reader_stop);
            if (n < 0) {
                int werr = WSAGetLastError();
                if (reader_stop.load() || stop_flag.load()) break;
                std::lock_guard<std::mutex> lk(msg_mu);
                reader_socket_error = true;
                reader_err = "与 iPad 的连接已中断（Winsock " + std::to_string(werr) + "）。";
                reader_eof.store(true);
                break;
            }
            if (n == 0) {
                std::lock_guard<std::mutex> lk(msg_mu);
                reader_err = "iPad 已断开连接。";
                reader_eof.store(true);
                break;
            }
            last_rx_ms.store(GetTickCount64());
            frames.clear();
            std::string perr;
            if (!deframer.feed(buf, static_cast<size_t>(n), frames, &perr)) {
                std::lock_guard<std::mutex> lk(msg_mu);
                reader_err = "协议帧解析错误: " + perr;
                reader_eof.store(true);
                break;
            }
            std::lock_guard<std::mutex> lk(msg_mu);
            for (const auto& f : frames) {
                auto ctrl = protocol::decode_control(f);
                if (!ctrl.is_null() && inbound_msgs.size() < 256) {
                    inbound_msgs.push_back(std::move(ctrl));
                }
            }
        }
    });

    transport::StreamSender sender(conn.sock, stop_flag);
    std::unique_ptr<capture::IFrameCapturer> capturer;
    std::unique_ptr<encoder::IH264Encoder> h264;
    std::unique_ptr<input::InputInjector> injector;

    capture::MonitorInfo current_mon{};
    std::pair<int, int> current_stream_size{0, 0};
    double current_cursor_scale = 1.0;
    protocol::VideoPlan video;
    bool pipeline_ready = false;

    bool remember_layout = false;
    bool reset_layout = false;
    bool cursor_resync_pending = false;
    std::chrono::steady_clock::time_point cursor_resync_tp{};
    bool aspect_reset_pending = false;
    std::chrono::steady_clock::time_point aspect_reset_tp{};

    wallpaper::Sync wallpaper;
    win::HighResTimer timer;
    auto next_check_tp = std::chrono::steady_clock::now();
    auto next_ping_tp = std::chrono::steady_clock::now();
    auto next_frame_tp = std::chrono::steady_clock::now();

    std::vector<encoder::EncodedPacket> encoded_pkts;
    int consecutive_grab_failures = 0;

    auto make_status = [&](const std::string& st_name, const std::string& msg_text) {
        RuntimeStatus st;
        st.state = st_name;
        st.active_link = transport::mode_to_string(conn.active_mode);
        st.endpoint_label = conn.endpoint_label;
        st.device_name = hello.get("device").as_string("iPad");
        st.receiver_id = expected_id;
        if (auto p = protocol::panel_pixels(hello)) {
            st.panel_w = p->first;
            st.panel_h = p->second;
        }
        st.capture_monitor = current_mon.name;
        st.wallpaper_status = wallpaper.status();
        if (settings.sync_wallpaper && vdd_session && vdd_session->owned_monitor_path().empty()) {
            st.wallpaper_status = "已有虚拟副屏，保留原壁纸";
        }
        st.capture_backend = capturer ? capturer->backend_name() : "";
        st.capture_w = current_mon.w;
        st.capture_h = current_mon.h;
        st.capture_refresh_hz = current_mon.refresh_hz;
        st.stream_w = current_stream_size.first;
        st.stream_h = current_stream_size.second;
        st.requested_fps = settings.video.fps;
        st.target_fps = video.fps;
        st.force_120 = settings.video.force_120;
        st.display_max_fps = video.display_max_fps;
        st.h264_max_fps = video.limits.max_fps;
        st.bitrate_kbps = settings.video.effective_bitrate_kbps(conn.active_mode);
        st.encoder_name = h264 ? h264->name() : "";
        st.timings = sender.stats();
        st.message = msg_text;
        return st;
    };

    sender.send_control(protocol::welcome());

    while (!stop_flag.load()) {
        // Process a final closing/sleeping message before treating EOF as link loss.
        bool session_closed_by_peer = false;
        for (int i = 0; i < 128; ++i) {
            json::Value msg;
            {
                std::lock_guard<std::mutex> lk(msg_mu);
                if (inbound_msgs.empty()) break;
                msg = std::move(inbound_msgs.front());
                inbound_msgs.pop_front();
            }
            const std::string& kind = msg.get("type").as_string();
            if (kind == "hello") {
                std::string herr;
                if (!protocol::validate_hello(msg, expected_id, &herr)) {
                    if (err) *err = herr;
                    session_closed_by_peer = true;
                    break;
                }
                hello = std::move(msg);
                sender.send_control(protocol::welcome());
                next_check_tp = std::chrono::steady_clock::now(); // Re-evaluate orientation/panel immediately
            } else if (kind == "ping") {
                sender.send_control(protocol::pong(msg.get("t"), epoch_ms_now()));
            } else if (kind == "kf") {
                if (h264) h264->force_keyframe();
            } else if (kind == "closing" || kind == "sleeping") {
                if (err) *err = "iPad OpenDisplay 已退出前台或锁屏休眠。";
                session_closed_by_peer = true;
                break;
            } else if ((kind == "touch" || kind == "scroll" || kind == "pencil") && injector) {
                injector->handle_message(msg);
            }
        }
        if (session_closed_by_peer) break;
        if (reader_eof.load()) {
            std::lock_guard<std::mutex> lk(msg_mu);
            if (reader_socket_error && sender.first_video_sent()) reason = SessionEnd::LostStream;
            if (err) *err = reader_err.empty() ? "连接已关闭。" : reader_err;
            break;
        }
        if (!sender.ok()) {
            if (sender.first_video_sent()) reason = SessionEnd::LostStream;
            if (err) *err = sender.error();
            break;
        }
        const auto last_rx = last_rx_ms.load();
        if (GetTickCount64() - last_rx > 15000) {
            if (sender.first_video_sent()) reason = SessionEnd::LostStream;
            if (err) *err = "iPad 接收端超过 15 秒无心跳响应，正在重连。";
            break;
        }

        auto now = std::chrono::steady_clock::now();

        // 1 Hz monitor & orientation geometry check
        if (now >= next_check_tp) {
            capture::MonitorInfo target_mon{};
            auto panel = protocol::panel_pixels(hello);
            if (!panel.has_value()) {
                if (err) *err = "接收端未报告有效的屏幕像素尺寸。";
                break;
            }

            const auto plan = protocol::negotiate_video(hello, settings.video.fps, settings.video.force_120);
            if (vdd_session) {
                auto wanted = settings.video.custom_size().value_or(*panel);
                // Match iPad portrait/landscape orientation if using custom landscape bound
                if (settings.video.custom_size().has_value() && panel->first < panel->second && wanted.first > wanted.second) {
                    std::swap(wanted.first, wanted.second);
                }
                if (!vdd_session->attach(wanted, plan.fps, target_mon, err)) {
                    break;
                }
            } else {
                if (!capture::choose_monitor(settings.display_mode, settings.monitor, target_mon, err)) {
                    break;
                }
            }

            auto new_stream_size = protocol::mirror_size(target_mon.w, target_mon.h, plan.limits,
                                                         vdd_session ? std::nullopt : settings.video.custom_size(),
                                                         plan.fps);

            // The receiver fits the video into its panel. Convert iPad points to
            // capture pixels so the cursor stays legible after encoding and display.
            double panel_fit = std::min(static_cast<double>(panel->first) / target_mon.w,
                                        static_cast<double>(panel->second) / target_mon.h);
            double panel_scale = hello.get("panel").get("scale").as_double(1.0);
            double cursor_scale = std::clamp(panel_scale / panel_fit, 1.0, 8.0);

            bool changed = !pipeline_ready ||
                           target_mon.name != current_mon.name ||
                           target_mon.w != current_mon.w ||
                           target_mon.h != current_mon.h ||
                           target_mon.x != current_mon.x ||
                           target_mon.y != current_mon.y ||
                           new_stream_size != current_stream_size ||
                           cursor_scale != current_cursor_scale ||
                           plan.fps != video.fps;

            // The receiver can update its caps while the forced rate stays unchanged.
            video = plan;
            current_mon = target_mon;

            if (changed) {
                if (injector) injector->release_all();
                capturer.reset();
                h264.reset();

                int bitrate_kbps = settings.video.effective_bitrate_kbps(conn.active_mode);
                h264 = encoder::create_h264_encoder(new_stream_size.first, new_stream_size.second,
                                                    video.fps, bitrate_kbps, err);
                if (!h264) break;

                capturer = capture::create_capturer(target_mon, err, cursor_scale, video.fps >= 60);
                if (!capturer) break;

                if (!injector) {
                    injector = std::make_unique<input::InputInjector>(target_mon);
                } else {
                    injector->set_monitor(target_mon);
                }

                current_stream_size = new_stream_size;
                current_cursor_scale = cursor_scale;
                pipeline_ready = true;

                sender.send_control(protocol::stream_config(current_stream_size.first,
                                                            current_stream_size.second,
                                                            video.fps));
                sender.send_control(protocol::cursor_hide());
                sender.reset_stats();

                reset_layout = layout_history.needs_reset(expected_id, current_stream_size);
                remember_layout = true;
                cursor_resync_pending = false;
                aspect_reset_pending = false;
                next_frame_tp = std::chrono::steady_clock::now();
            }

            if (settings.sync_wallpaper && vdd_session && !reset_layout) {
                wallpaper.follow(vdd_session->owned_monitor_path());
            }
            publish_fn(make_status(reset_layout ? "dialing" : "streaming",
                                   reset_layout ? "正在同步 iPad 画面比例…" : ("已连接 · " + conn.endpoint_label)));
            next_check_tp = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        }

        if (now >= next_ping_tp) {
            int cap_fps = static_cast<int>(std::llround(sender.stats().actual_fps));
            sender.send_control(protocol::ping(cap_fps));
            next_ping_tp = now + std::chrono::seconds(2);
        }

        if (remember_layout && sender.first_video_sent()) {
            layout_history.remember(expected_id, current_stream_size);
            remember_layout = false;
            auto t0 = sender.first_video_sent_at();
            cursor_resync_pending = true;
            cursor_resync_tp = t0 + std::chrono::milliseconds(100);
            if (reset_layout) {
                aspect_reset_pending = true;
                aspect_reset_tp = t0 + std::chrono::milliseconds(180);
            }
        }

        if (cursor_resync_pending && now >= cursor_resync_tp) {
            sender.send_control(protocol::cursor_hide());
            cursor_resync_pending = false;
        }

        if (aspect_reset_pending && now >= aspect_reset_tp) {
            reason = SessionEnd::ReopenForAspect;
            break;
        }

        if (now < next_frame_tp) {
            double rem_s = std::chrono::duration<double>(next_frame_tp - now).count();
            timer.sleep_seconds(std::min(rem_s, 0.004));
            continue;
        }

        // On slow Wi-Fi, yield before encoding so input and heartbeat processing
        // can continue without dropping an already encoded H.264 reference frame.
        if (conn.active_mode == transport::Mode::Wifi &&
            !sender.wait_for_video_slot(std::chrono::milliseconds(4))) continue;

        // Capture -> H.264 Encode -> Ordered Bounded Send
        int64_t cap_epoch = epoch_ms_now();
        auto t_cap0 = std::chrono::steady_clock::now();
        const uint8_t* raw_bgra = capturer->grab(err);
        if (!raw_bgra) {
            if (++consecutive_grab_failures >= 15) {
                if (err && err->empty()) *err = "桌面画面采集连续失败（可能处于受保护桌面或锁屏）。";
                break;
            }
            timer.sleep_seconds(0.015);
            next_check_tp = std::chrono::steady_clock::now();
            continue;
        }
        consecutive_grab_failures = 0;
        const auto readback = capturer->readback_timing();
        if (readback.captured_epoch_ms) cap_epoch = readback.captured_epoch_ms;
        auto t_enc0 = std::chrono::steady_clock::now();
        if (!h264->encode_bgra(raw_bgra, current_mon.w, current_mon.h, encoded_pkts, err)) {
            break;
        }
        auto t_enc1 = std::chrono::steady_clock::now();

        double cap_ms = readback.copy_ms + std::chrono::duration<double, std::milli>(t_enc0 - t_cap0).count();
        double enc_ms = std::chrono::duration<double, std::milli>(t_enc1 - t_enc0).count();

        if (!encoded_pkts.empty()) {
            if (!sender.submit_video(std::move(encoded_pkts), cap_epoch, cap_ms, enc_ms)) {
                if (sender.first_video_sent()) reason = SessionEnd::LostStream;
                if (err) *err = sender.error();
                break;
            }
        }

        auto frame_step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(1.0 / std::max(1, video.fps)));
        auto after_submit = std::chrono::steady_clock::now();
        next_frame_tp = std::max(next_frame_tp + frame_step, after_submit);
    }

    reader_stop.store(true);
    shutdown(conn.sock, SD_BOTH);
    sender.close();
    if (reader.joinable()) reader.join();
    if (injector) injector->release_all();
    return stop_flag.load() ? SessionEnd::Stopped : reason;
}

void StreamController::worker_main(config::AppSettings settings) {
    encoder::MediaFoundationGuard mf_guard;

    vdd::recover_orphan();
    std::unique_ptr<vdd::VirtualDisplaySession> vdd_session;
    if (settings.auto_extend()) {
        vdd_session = std::make_unique<vdd::VirtualDisplaySession>(settings.display_position);
    }

    config::LayoutHistory layout_history;
    std::string cached_wifi = settings.last_wifi_endpoint;
    std::string retry_wifi_id;
    std::string last_dial_error;
    int reconnects = 0;

    RuntimeStatus init_st;
    init_st.state = "dialing";
    init_st.message = "正在连接 iPad（请在 iPad 上打开 OpenDisplay）…";
    publish(init_st);
    append_log("Session controller started (mode=" + transport::mode_to_string(settings.transport_mode) + ")");

    while (!stop_flag_.load()) {
        transport::ConnectedSession conn;
        std::string dial_err;

        // Keep the desktop only for the bounded recovery window on the same iPad.
        const bool quick_retry = !retry_wifi_id.empty();
        const bool dialed = quick_retry
            ? transport::redial_wifi(cached_wifi, retry_wifi_id, conn, &dial_err, stop_flag_)
            : transport::dial_receiver(settings.transport_mode, settings.wifi_address, cached_wifi,
                                       settings.receiver_id, conn, &dial_err, 9000, "127.0.0.1", 27015, &stop_flag_);
        retry_wifi_id.clear();
        if (!dialed) {
            if (stop_flag_.load()) break;
            if (vdd_session) vdd_session->close();
            if (last_dial_error != dial_err) {
                append_log("Connection attempt failed (" + dial_err + ")");
                last_dial_error = dial_err;
            }

            RuntimeStatus wait_st;
            wait_st.state = (reconnects > 0) ? "reconnecting" : "dialing";
            wait_st.reconnect_count = reconnects;
            wait_st.message = dial_err;
            publish(wait_st);

            for (int i = 0; i < 15 && !stop_flag_.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            continue;
        }

        // Remember working Wi-Fi endpoint so Auto mode can fail over instantaneously if USB cable is unplugged!
        if (!conn.wifi_endpoint.empty() && conn.wifi_endpoint != cached_wifi) {
            cached_wifi = conn.wifi_endpoint;
            settings.last_wifi_endpoint = cached_wifi;
            config::save_settings(settings);
        }

        last_dial_error.clear();
        append_log((quick_retry ? "Reconnected to same iPad via " : "Connected via ") + conn.endpoint_label);
        std::string session_err;

        const auto reason = run_connected_session(
            conn,
            settings,
            stop_flag_,
            vdd_session.get(),
            layout_history,
            [this, reconnects](RuntimeStatus st) {
                st.reconnect_count = reconnects;
                publish(std::move(st));
            },
            &session_err);

        closesocket(conn.sock);
        conn.sock = INVALID_SOCKET;

        if (stop_flag_.load()) break;

        if (reason == SessionEnd::ReopenForAspect) {
            append_log("Reopening video socket once for iPad aspect-ratio sync (keeping virtual display)");
            for (int i = 0; i < 35 && !stop_flag_.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            continue;
        }

        if (reason == SessionEnd::LostStream && conn.active_mode == transport::Mode::Wifi &&
            !conn.wifi_endpoint.empty() && !conn.receiver_id.empty()) {
            retry_wifi_id = conn.receiver_id;
        } else if (vdd_session) {
            vdd_session->close();
        }
        ++reconnects;
        append_log("Disconnected (" + session_err + "), entering auto-reconnect #" + std::to_string(reconnects));

        RuntimeStatus rec_st;
        rec_st.state = "reconnecting";
        rec_st.reconnect_count = reconnects;
        rec_st.message = (session_err.empty() ? "连接中断" : session_err) +
                         (retry_wifi_id.empty() ? " · 正在自动重连…" : " · 正在快速重连原 iPad…");
        publish(rec_st);

        const int delay_ticks = retry_wifi_id.empty() ? 12 : 2;
        for (int i = 0; i < delay_ticks && !stop_flag_.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    if (vdd_session) {
        vdd_session->close();
    }

    RuntimeStatus off_st;
    off_st.state = "off";
    off_st.message = "已断开连接";
    publish(off_st);
    append_log("Session controller stopped cleanly");
    running_.store(false);
}

} // namespace pb::session
