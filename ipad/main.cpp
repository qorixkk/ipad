#include "annexb.hpp"
#include "capture.hpp"
#include "config.hpp"
#include "encoder.hpp"
#include "json.hpp"
#include "mdns.hpp"
#include "plist.hpp"
#include "protocol.hpp"
#include "session.hpp"
#include "transport.hpp"
#include "ui.hpp"
#include "usbmux.hpp"
#include "virtual_display.hpp"
#include "win_text.hpp"

#include <windows.h>
#include <shellapi.h>
#include <ws2tcpip.h>

#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

using pb::win::wide_to_utf8;

std::atomic<bool>* g_cli_stop = nullptr;

BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT || ctrl_type == CTRL_CLOSE_EVENT) {
        if (g_cli_stop) g_cli_stop->store(true);
        return TRUE;
    }
    return FALSE;
}

void attach_cli_console() {
    HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD ftype = hout ? GetFileType(hout) : FILE_TYPE_UNKNOWN;
    if (ftype == FILE_TYPE_PIPE || ftype == FILE_TYPE_DISK) {
        // Redirected/piped output already has valid handles (e.g. PowerShell capture / CI)
        SetConsoleOutputCP(CP_UTF8);
        return;
    }
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* fp = nullptr;
        freopen_s(&fp, "CONOUT$", "w", stdout);
        freopen_s(&fp, "CONOUT$", "w", stderr);
        SetConsoleOutputCP(CP_UTF8);
    }
}

void cli_print(const std::string& s) {
    HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hout && hout != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(hout, s.data(), static_cast<DWORD>(s.size()), &written, nullptr);
    } else {
        std::fwrite(s.data(), 1, s.size(), stdout);
        std::fflush(stdout);
    }
}

std::filesystem::path exe_directory() {
    wchar_t exe[32768]{};
    DWORD n = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    if (n == 0 || n >= std::size(exe)) return std::filesystem::current_path();
    return std::filesystem::path(exe).parent_path();
}

void print_help() {
    cli_print(
        "PadBridge C++ v0.4.0 — iPad USB(usbmuxd) + Wi-Fi(mDNS/TCP) 双通道低延迟显示器\n\n"
        "用法:\n"
        "  PadBridge.exe                        启动原生 Win32 图形界面与系统托盘\n"
        "  PadBridge.exe ui                     同上\n"
        "  PadBridge.exe doctor                 检查编码器、显示器、虚拟副屏驱动与 Apple USB 服务\n"
        "  PadBridge.exe monitors               列出当前活动显示器及拓扑参数\n"
        "  PadBridge.exe discover               通过局域网 mDNS (_opensidecar._tcp) 搜索 iPad\n"
        "  PadBridge.exe encoder-test           实测本机 Media Foundation H.264 硬件/软件编码器\n"
        "  PadBridge.exe status                 查看当前运行会话的实时遥测 JSON\n"
        "  PadBridge.exe install-display-driver [--interactive]\n"
        "                                       安装/修复 Virtual-Display-Driver 25.7.23 与免提权计划任务\n"
        "  PadBridge.exe run [选项]              前台运行双通道串流与自动重连 (Ctrl+C 退出并回收副屏)\n"
        "      --transport auto|usb|wifi        连接通道（默认 auto：USB 优先 + 拔线自动切 Wi-Fi）\n"
        "      --address <IP[:9000]>            Wi-Fi 目标地址（留空自动 mDNS 发现）\n"
        "      --display-mode extend|mirror     扩展屏幕或镜像主屏（默认 extend）\n"
        "      --display-position right|left    虚拟扩展屏位于主屏右侧或左侧（默认 right）\n"
        "      --sync-wallpaper on|off          自动扩展屏跟随主屏壁纸（默认 on）\n"
        "      --monitor auto|\\\\.\\DISPLAY2      使用自动虚拟屏或指定已有副屏\n"
        "      --resolution native|<宽x高>      分辨率（默认 native）\n"
        "      --fps <15..60>                   目标帧率（默认 60 FPS，按接收端上限协商）\n"
        "      --bitrate <0..50>                码率 Mbps（0=自动：USB 24M / Wi-Fi 10M）\n"
        "  PadBridge.exe --preview|--sample     导出控制面板预览截图 PadBridge-preview.png\n"
        "  PadBridge.exe --self-test            运行协议、双通道回环、抓屏编码与帧率自检\n"
    );
}

int cmd_monitors() {
    auto mons = pb::capture::enumerate_monitors();
    cli_print("检测到 " + std::to_string(mons.size()) + " 块活动显示器:\n");
    for (const auto& m : mons) {
        cli_print("  " + m.name + "  [" + m.friendly_name + "]  " +
                  std::to_string(m.w) + "x" + std::to_string(m.h) +
                  " pos=(" + std::to_string(m.x) + "," + std::to_string(m.y) + ") @" +
                  std::to_string(m.refresh_hz) + "Hz" +
                  (m.primary ? " [PRIMARY]" : "") +
                  (m.is_virtual ? " [VIRTUAL]" : "") + "\n");
    }
    return 0;
}

int cmd_discover() {
    cli_print("正在通过 mDNS (_opensidecar._tcp.local.) 搜索局域网内的 iPad OpenDisplay...\n");
    auto list = pb::mdns::discover(2500);
    if (list.empty()) {
        cli_print("未发现接收端（请确认同一 Wi-Fi 且 OpenDisplay 在前台运行）。\n");
        return 0;
    }
    for (const auto& r : list) {
        cli_print("  " + r.name + " -> " + r.endpoint() +
                  (r.identifier.empty() ? "" : (" (id=" + r.identifier + ")")) + "\n");
    }
    return 0;
}

int cmd_encoder_test() {
    pb::encoder::MediaFoundationGuard mf;
    std::string err;
    auto t0 = std::chrono::steady_clock::now();
    auto enc = pb::encoder::create_h264_encoder(1920, 1080, 60, 16000, &err);
    if (!enc) {
        cli_print("[FAIL] H.264 编码器不可用: " + err + "\n");
        return 1;
    }
    std::vector<uint8_t> bgra(1920 * 1080 * 4, 0x55);
    size_t total_bytes = 0;
    int idr_count = 0;
    auto enc_t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 15; ++i) {
        if (i == 10) enc->force_keyframe();
        std::vector<pb::encoder::EncodedPacket> pkts;
        if (!enc->encode_bgra(bgra.data(), 1920, 1080, pkts, &err)) {
            cli_print("[FAIL] 编码失败: " + err + "\n");
            return 1;
        }
        for (const auto& [au, is_idr] : pkts) {
            total_bytes += au.size();
            if (is_idr) ++idr_count;
        }
    }
    double avg_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - enc_t0).count() / 15.0;
    double init_ms = std::chrono::duration<double, std::milli>(enc_t0 - t0).count();
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "[OK] 编码器: %s | 初始化 %.1f ms | 1080p 单帧平均 %.2f ms | 输出 %zu bytes (IDR=%d)\n",
                  enc->name().c_str(), init_ms, avg_ms, total_bytes, idr_count);
    cli_print(buf);
    return 0;
}

int cmd_doctor() {
    cli_print("=== PadBridge C++ 环境诊断 ===\n");
    cmd_monitors();
    cmd_encoder_test();

    auto vs = pb::vdd::query_status();
    cli_print(std::string("虚拟副屏驱动 (Root\\MttVDD): ") +
              (vs.pnp_installed ? ("已安装 [" + vs.instance_id + "]") : "未安装") +
              " | 免提权计划任务: " + (vs.task_ready ? "已就绪" : (vs.task_error.empty() ? "未配置" : vs.task_error)) + "\n");

    bool mux = pb::usbmux::service_reachable("127.0.0.1", 27015, 500);
    cli_print(std::string("Apple USB 服务 (127.0.0.1:27015): ") + (mux ? "运行中" : "未检测到 (Wi-Fi 仍可用)") + "\n");
    if (mux) {
        std::vector<pb::usbmux::UsbDevice> devs;
        std::string uerr;
        if (pb::usbmux::list_devices(devs, &uerr)) {
            cli_print("当前已连接 USB iOS/iPadOS 设备数: " + std::to_string(devs.size()) + "\n");
        }
    }
    return 0;
}

int cmd_self_test() {
    cli_print("=== PadBridge C++ 自动化回环自检 (--self-test) ===\n");

    // 1. JSON + XML Plist round-trip test
    {
        auto req = pb::json::Value::object({
            {"MessageType", "DeviceList"},
            {"DeviceList", pb::json::Value::array({
                pb::json::Value::object({
                    {"DeviceID", 7},
                    {"Properties", pb::json::Value::object({
                        {"ConnectionType", "USB"},
                        {"SerialNumber", "TEST-IPAD-PRO"}
                    })}
                })
            })}
        });
        std::string xml = pb::plist::dump_xml(req);
        pb::json::Value parsed;
        std::string err;
        if (!pb::plist::parse_xml(xml, parsed, &err) ||
            parsed.get("DeviceList").as_array().size() != 1 ||
            parsed.get("DeviceList").as_array()[0].get("DeviceID").as_int() != 7) {
            cli_print("[FAIL] XML Plist 编解码测试失败: " + err + "\n");
            return 1;
        }
        cli_print("[PASS] 1/5 JSON 与 Apple XML Plist 协议解析正常\n");
    }

    // 2. OpenDisplay framing + Annex-B H.264 normalizer test
    {
        pb::annexb::Normaliser norm;
        const uint8_t raw_stream[] = {
            0x00, 0x00, 0x00, 0x01, 0x09, 0x10,             // AUD (should be stripped)
            0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1F,       // SPS (3-byte code -> 4-byte)
            0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80,       // PPS
            0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21  // IDR
        };
        auto [au1, idr1] = norm.access_unit(raw_stream, sizeof(raw_stream));
        if (!idr1 || au1.empty()) {
            cli_print("[FAIL] Annex-B IDR 归一化失败\n");
            return 1;
        }
        // Subsequent IDR missing SPS/PPS must automatically have cached SPS+PPS prepended!
        const uint8_t bare_idr[] = {0x00, 0x00, 0x01, 0x65, 0xAA, 0xBB};
        auto [au2, idr2] = norm.access_unit(bare_idr, sizeof(bare_idr));
        auto nals2 = pb::annexb::split_nals(au2.data(), au2.size());
        if (!idr2 || nals2.size() != 3 ||
            pb::annexb::nal_type(nals2[0]) != pb::annexb::NAL_SPS ||
            pb::annexb::nal_type(nals2[1]) != pb::annexb::NAL_PPS ||
            pb::annexb::nal_type(nals2[2]) != pb::annexb::NAL_IDR) {
            cli_print("[FAIL] Annex-B SPS/PPS 自动补齐测试失败\n");
            return 1;
        }
        cli_print("[PASS] 2/5 OpenDisplay 帧协议与 H.264 Annex-B 归一化正常\n");
    }

    // 3. Dual-channel Auto failover + Live Desktop Capture (DXGI/GDI) + Live MFT H.264 Streaming over TCP Loopback!
    {
        pb::capture::set_selftest_synthetic_fallback(true);
        pb::encoder::MediaFoundationGuard mf;

        // Bind a local mock OpenDisplay iPad receiver on 127.0.0.1:<ephemeral_port>
        SOCKET listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_sock == INVALID_SOCKET) {
            cli_print("[FAIL] 无法创建本地回环测试套接字\n");
            return 1;
        }
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(0);
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        if (bind(listen_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            listen(listen_sock, 2) != 0) {
            closesocket(listen_sock);
            cli_print("[FAIL] 回环监听失败\n");
            return 1;
        }
        int alen = sizeof(addr);
        getsockname(listen_sock, reinterpret_cast<sockaddr*>(&addr), &alen);
        uint16_t mock_port = ntohs(addr.sin_port);

        std::atomic<bool> got_welcome{false};
        int configured_fps = 0;
        constexpr int expected_fps = 60;
        constexpr int frame_goal = 8;
        std::atomic<int> video_frames_rx{0};
        std::atomic<int> idr_frames_rx{0};
        std::atomic<bool> stop_flag{false};

        std::thread mock_ipad([&]() {
            SOCKET client = accept(listen_sock, nullptr, nullptr);
            if (client == INVALID_SOCKET) return;
            DWORD rto = 500;
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rto), sizeof(rto));

            // Send OpenDisplay v3 hello handshake
            auto hello = pb::protocol::encode_control(pb::json::Value::object({
                {"type", "hello"},
                {"pv", 3},
                {"id", "loopback-ipad-001"},
                {"device", "Mock iPad 60 Hz"},
                {"displayMaxFrameRate", 60},
                {"panel", pb::json::Value::object({
                    {"pixelsWide", 1280},
                    {"pixelsHigh", 720},
                    {"scale", 2.0}
                })},
                {"videoCaps", pb::json::Value::array({
                    pb::json::Value::object({
                        {"codec", "h264"},
                        {"maxWidth", 1920},
                        {"maxHeight", 1080},
                        {"maxFrameRate", 60}
                    })
                })}
            }));
            pb::transport::send_all(client, hello.data(), hello.size());

            pb::protocol::Deframer deframer;
            uint8_t buf[65536];
            while (!stop_flag.load()) {
                int n = recv(client, reinterpret_cast<char*>(buf), sizeof(buf), 0);
                if (n < 0) {
                    int werr = WSAGetLastError();
                    if (werr == WSAETIMEDOUT || werr == WSAEWOULDBLOCK) continue;
                    break;
                }
                if (n == 0) break;
                std::vector<std::vector<uint8_t>> frames;
                if (!deframer.feed(buf, static_cast<size_t>(n), frames, nullptr)) break;
                for (const auto& f : frames) {
                    if (pb::protocol::is_control(f.data(), f.size())) {
                        auto ctrl = pb::protocol::decode_control(f);
                        std::string t = ctrl.get("type").as_string();
                        if (t == "welcome") got_welcome.store(true);
                        if (t == "streamConfig") configured_fps = static_cast<int>(ctrl.get("framesPerSecond").as_int());
                        if (t == "ping") {
                            auto pong = pb::protocol::pong( pb::json::Value(0), 1000 );
                            pb::transport::send_all(client, pong.data(), pong.size());
                        }
                    } else {
                        // Video frame: verify telemetry prefix {"cap":...,"snd":...} + H.264 Annex-B NALs
                        auto brace = std::find(f.begin(), f.end(), '}');
                        if (brace != f.end()) {
                            size_t h264_off = static_cast<size_t>(brace - f.begin()) + 1;
                            auto nals = pb::annexb::split_nals(f.data() + h264_off, f.size() - h264_off);
                            if (!nals.empty()) {
                                int cnt = ++video_frames_rx;
                                for (const auto& nal : nals) {
                                    if (pb::annexb::nal_type(nal) == pb::annexb::NAL_IDR) {
                                        ++idr_frames_rx;
                                    }
                                }
                                if (cnt >= frame_goal) {
                                    stop_flag.store(true);
                                    break;
                                }
                            }
                        }
                    }
                }
            }
            closesocket(client);
        });

        // Dial using Mode::Auto with unlistening usbmux port (1) so Auto cleanly fails over from USB -> Wi-Fi loopback!
        pb::transport::ConnectedSession conn;
        std::string dial_err;
        std::string loopback_ep = "127.0.0.1:" + std::to_string(mock_port);
        bool dialed = pb::transport::dial_receiver(
            pb::transport::Mode::Auto,
            loopback_ep,
            "",
            "loopback-ipad-001",
            conn,
            &dial_err,
            9000,
            "127.0.0.1",
            1 /* force USB miss to verify Auto -> Wi-Fi failover */);

        if (!dialed) {
            stop_flag.store(true);
            closesocket(listen_sock);
            if (mock_ipad.joinable()) mock_ipad.join();
            cli_print("[FAIL] 双通道 Auto 回退连接失败: " + dial_err + "\n");
            return 1;
        }
        cli_print("[PASS] 3/5 双通道 Auto (USB 探测 -> Wi-Fi 自动切换) 握手正常 [" + conn.endpoint_label + "]\n");

        pb::config::AppSettings cfg;
        cfg.transport_mode = pb::transport::Mode::Auto;
        cfg.display_mode = "mirror";
        cfg.video.resolution = "1280x720";
        cfg.video.bitrate_mbps = 8;

        pb::config::LayoutHistory lh(std::filesystem::path{});
        std::string sess_err;
        std::string cap_backend, enc_name;
        bool rate_status_ok = false;

        pb::session::StreamController::run_connected_session(
            conn,
            cfg,
            stop_flag,
            nullptr,
            lh,
            [&](const pb::session::RuntimeStatus& st) {
                if (!st.capture_backend.empty()) cap_backend = st.capture_backend;
                if (!st.encoder_name.empty()) enc_name = st.encoder_name;
                rate_status_ok = st.requested_fps == expected_fps && st.target_fps == expected_fps &&
                                 st.display_max_fps == 60 && st.h264_max_fps == 60;
            },
            &sess_err);

        stop_flag.store(true);
        closesocket(conn.sock);
        closesocket(listen_sock);
        if (mock_ipad.joinable()) mock_ipad.join();

        if (!got_welcome.load() || !rate_status_ok || configured_fps != expected_fps ||
            video_frames_rx.load() < frame_goal || idr_frames_rx.load() < 1) {
            cli_print("[FAIL] 端到端桌面串流验证未达预期 (frames=" + std::to_string(video_frames_rx.load()) +
                      ", streamConfig FPS=" + std::to_string(configured_fps) +
                      ", idr=" + std::to_string(idr_frames_rx.load()) + ", err=" + sess_err + ")\n");
            return 1;
        }
        cli_print("[PASS] 4/5 画面采集 (" + cap_backend + ") + 硬件/系统 H.264 编码 (" + enc_name +
                  ") -> OpenDisplay 视频流回环验证通过 (收帧=" + std::to_string(video_frames_rx.load()) +
                  ", IDR=" + std::to_string(idr_frames_rx.load()) + ", 模拟上限=60 FPS, 目标=" +
                  std::to_string(configured_fps) + " FPS)\n");
    }

    // 5. Mock usbmuxd server test: verify Mode::Auto prioritizes USB tunnel when iPad is plugged in!
    {
        SOCKET mux_srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in maddr{};
        maddr.sin_family = AF_INET;
        maddr.sin_port = htons(0);
        inet_pton(AF_INET, "127.0.0.1", &maddr.sin_addr);
        bind(mux_srv, reinterpret_cast<sockaddr*>(&maddr), sizeof(maddr));
        listen(mux_srv, 4);
        int mlen = sizeof(maddr);
        getsockname(mux_srv, reinterpret_cast<sockaddr*>(&maddr), &mlen);
        uint16_t fake_mux_port = ntohs(maddr.sin_port);

        auto send_plist_reply = [](SOCKET c, const pb::json::Value& dict) {
            std::string xml = pb::plist::dump_xml(dict);
            uint32_t total = static_cast<uint32_t>(16 + xml.size());
            std::vector<uint8_t> pkt(total);
            uint32_t hdr[4] = {total, 1, 8, 1};
            std::memcpy(pkt.data(), hdr, 16);
            std::memcpy(pkt.data() + 16, xml.data(), xml.size());
            pb::transport::send_all(c, pkt.data(), pkt.size());
        };

        std::thread fake_mux([&]() {
            // Connection 1: ListDevices
            SOCKET c1 = accept(mux_srv, nullptr, nullptr);
            if (c1 != INVALID_SOCKET) {
                uint8_t h[16];
                if (pb::transport::recv_exact(c1, h, 16)) {
                    uint32_t len = 0;
                    std::memcpy(&len, h, 4);
                    std::vector<uint8_t> body(len - 16);
                    pb::transport::recv_exact(c1, body.data(), body.size());
                    send_plist_reply(c1, pb::json::Value::object({
                        {"MessageType", "DeviceList"},
                        {"DeviceList", pb::json::Value::array({
                            pb::json::Value::object({
                                {"DeviceID", 42},
                                {"Properties", pb::json::Value::object({
                                    {"ConnectionType", "USB"},
                                    {"SerialNumber", "MOCK-USB-IPAD"}
                                })}
                            })
                        })}
                    }));
                }
                closesocket(c1);
            }
            // Connection 2: Connect -> raw OpenDisplay tunnel
            SOCKET c2 = accept(mux_srv, nullptr, nullptr);
            if (c2 != INVALID_SOCKET) {
                uint8_t h[16];
                if (pb::transport::recv_exact(c2, h, 16)) {
                    uint32_t len = 0;
                    std::memcpy(&len, h, 4);
                    std::vector<uint8_t> body(len - 16);
                    pb::transport::recv_exact(c2, body.data(), body.size());
                    send_plist_reply(c2, pb::json::Value::object({
                        {"MessageType", "Result"},
                        {"Number", 0}
                    }));
                    auto hello = pb::protocol::encode_control(pb::json::Value::object({
                        {"type", "hello"},
                        {"pv", 3},
                        {"id", "usb-ipad-042"},
                        {"device", "Mock USB iPad Air"},
                        {"pixelsWide", 2360},
                        {"pixelsHigh", 1640}
                    }));
                    pb::transport::send_all(c2, hello.data(), hello.size());
                }
                Sleep(50);
                closesocket(c2);
            }
        });

        pb::transport::ConnectedSession usb_conn;
        std::string uerr;
        bool ok_usb = pb::transport::dial_receiver(
            pb::transport::Mode::Auto,
            "127.0.0.1:1",
            "",
            "",
            usb_conn,
            &uerr,
            9000,
            "127.0.0.1",
            fake_mux_port);
        if (usb_conn.sock != INVALID_SOCKET) closesocket(usb_conn.sock);
        closesocket(mux_srv);
        if (fake_mux.joinable()) fake_mux.join();

        if (!ok_usb || usb_conn.active_mode != pb::transport::Mode::Usb || usb_conn.receiver_id != "usb-ipad-042") {
            cli_print("[FAIL] usbmuxd USB 优先通道测试失败: " + uerr + "\n");
            return 1;
        }
        cli_print("[PASS] 5/5 双通道 Auto (USB 插线优先隧道连接 usbmuxd -> OpenDisplay) 验证通过 [" +
                  usb_conn.endpoint_label + "]\n");
    }

    cli_print("=== 全部自检通过 (ALL SELF-TESTS PASSED) ===\n");
    return 0;
}

int run_cli_stream(const std::vector<std::string>& args) {
    pb::config::AppSettings settings = pb::config::load_settings();
    for (size_t i = 2; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next_val = [&]() -> std::string {
            return (i + 1 < args.size()) ? args[++i] : "";
        };
        if (a == "--transport") settings.transport_mode = pb::transport::mode_from_string(next_val());
        else if (a == "--address") settings.wifi_address = next_val();
        else if (a == "--display-mode") settings.display_mode = next_val();
        else if (a == "--display-position") settings.display_position = next_val();
        else if (a == "--sync-wallpaper") {
            auto value = next_val();
            if (value != "on" && value != "off") {
                cli_print("参数错误: --sync-wallpaper 只接受 on 或 off。\n");
                return 1;
            }
            settings.sync_wallpaper = value == "on";
        }
        else if (a == "--monitor") settings.monitor = next_val();
        else if (a == "--resolution") settings.video.resolution = next_val();
        else if (a == "--fps") {
            const auto value = next_val();
            const auto end = value.data() + value.size();
            const auto result = std::from_chars(value.data(), end, settings.video.fps);
            if (result.ec != std::errc{} || result.ptr != end) {
                cli_print("参数错误：--fps 需要 15 到 60 之间的整数。\n");
                return 1;
            }
        }
        else if (a == "--bitrate") settings.video.bitrate_mbps = std::atoi(next_val().c_str());
        else {
            cli_print("不支持的串流参数：" + a + "。请使用 --help 查看可用选项。\n");
            return 1;
        }
    }

    std::string err;
    if (!settings.video.validate(&err)) {
        cli_print("参数错误: " + err + "\n");
        return 1;
    }

    std::atomic<bool> stop_req{false};
    g_cli_stop = &stop_req;
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    pb::session::StreamController ctrl;
    std::string last_line;
    ctrl.set_callback([&](const pb::session::RuntimeStatus& st) {
        char line[512];
        std::snprintf(line, sizeof(line),
                      "[%s] %s | %dx%d -> %dx%d | FPS=%.1f/%d (cap=%.2fms enc=%.2fms snd=%.2fms) | %s\n",
                      st.state.c_str(),
                      st.endpoint_label.empty() ? "-" : st.endpoint_label.c_str(),
                      st.capture_w, st.capture_h,
                      st.stream_w, st.stream_h,
                      st.timings.actual_fps, st.target_fps,
                      st.timings.capture_avg_ms,
                      st.timings.encode_avg_ms,
                      st.timings.send_avg_ms,
                      st.message.c_str());
        std::string s(line);
        if (s != last_line) {
            cli_print(s);
            last_line = s;
        }
    });

    if (!ctrl.start(settings, &err)) {
        cli_print("启动失败: " + err + "\n");
        return 1;
    }

    cli_print("PadBridge C++ 串流已启动，按 Ctrl+C 安全停止并回收虚拟副屏...\n");
    while (!stop_req.load() && ctrl.is_running()) {
        Sleep(100);
    }
    ctrl.stop();
    cli_print("已安全退出。\n");
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    pb::capture::enable_per_monitor_dpi();
    pb::transport::WinsockGuard ws_guard;

    int argc = 0;
    LPWSTR* argv_w = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> args;
    if (argv_w) {
        for (int i = 0; i < argc; ++i) {
            args.push_back(wide_to_utf8(argv_w[i]));
        }
        LocalFree(argv_w);
    }

    if (args.size() <= 1 || args[1] == "ui") {
        return pb::ui::run_gui(hInstance);
    }

    const std::string& cmd = args[1];
    if (cmd == "--preview" || cmd == "/preview" || cmd == "--sample" || cmd == "/sample") {
        bool sample = (cmd == "--sample" || cmd == "/sample");
        return pb::ui::run_preview(hInstance, sample, exe_directory() / L"PadBridge-preview.png");
    }
    if (cmd == "--export-icon" || cmd == "/icon") {
        std::filesystem::path out = (args.size() >= 3)
            ? std::filesystem::path(pb::win::utf8_to_wide(args[2]))
            : (exe_directory() / L"ui" / L"panel.ico");
        return pb::ui::export_icon(out) ? 0 : 8;
    }

    attach_cli_console();

    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        print_help();
        return 0;
    }
    if (cmd == "monitors") return cmd_monitors();
    if (cmd == "discover") return cmd_discover();
    if (cmd == "encoder-test") return cmd_encoder_test();
    if (cmd == "doctor") return cmd_doctor();
    if (cmd == "--self-test") {
        if (args.size() != 2) {
            cli_print("参数错误：--self-test 无需其他参数。\n");
            return 1;
        }
        return cmd_self_test();
    }
    if (cmd == "status") {
        auto st = pb::config::read_json_file(pb::config::state_path());
        cli_print(st.dump(true) + "\n");
        return 0;
    }
    if (cmd == "install-display-driver") {
        bool interactive = false;
        for (size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "--interactive") interactive = true;
        }
        std::string err;
        if (!pb::vdd::install_or_repair_driver(interactive, &err)) {
            cli_print("[FAIL] " + err + "\n");
            return 1;
        }
        cli_print("[OK] 虚拟显示驱动与免提权计划任务已配置就绪。\n");
        return 0;
    }
    if (cmd == "run" || cmd == "start") {
        return run_cli_stream(args);
    }

    cli_print("未知命令: " + cmd + "\n\n");
    print_help();
    return 1;
}
