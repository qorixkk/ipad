#include "transport.hpp"
#include "mdns.hpp"
#include "protocol.hpp"
#include "usbmux.hpp"

#include <ws2tcpip.h>
#include <algorithm>
#include <cctype>
#include <cstring>

namespace pb::transport {

namespace {

std::string trim(std::string s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

int64_t epoch_ms_now() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

bool read_initial_hello(SOCKET s, const std::string& expected_id, json::Value& out_hello, std::string* err) {
    DWORD tv_ms = 2500;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv_ms), sizeof(tv_ms));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv_ms), sizeof(tv_ms));

    uint8_t len_buf[4];
    if (!recv_exact(s, len_buf, 4)) {
        if (err) *err = "等待 OpenDisplay 接收端握手超时（请确认 iPad 已打开 OpenDisplay）。";
        return false;
    }
    uint32_t sz = read_be32(len_buf);
    if (sz == 0 || sz >= protocol::MAX_INBOUND) {
        if (err) *err = "OpenDisplay 握手帧长度异常。";
        return false;
    }
    std::vector<uint8_t> payload(sz);
    if (!recv_exact(s, payload.data(), sz)) {
        if (err) *err = "读取 OpenDisplay hello 载荷失败。";
        return false;
    }
    out_hello = protocol::decode_control(payload);
    if (!protocol::validate_hello(out_hello, expected_id, err)) {
        return false;
    }
    return true;
}

} // namespace

std::string mode_to_string(Mode m) {
    switch (m) {
        case Mode::Auto: return "auto";
        case Mode::Usb:  return "usb";
        case Mode::Wifi: return "wifi";
    }
    return "auto";
}

Mode mode_from_string(const std::string& s) {
    std::string low = s;
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (low == "usb") return Mode::Usb;
    if (low == "wifi") return Mode::Wifi;
    return Mode::Auto;
}

WinsockGuard::WinsockGuard() {
    WSADATA wsa{};
    ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
}

WinsockGuard::~WinsockGuard() {
    if (ok) WSACleanup();
}

std::string format_endpoint(const std::string& host, uint16_t port) {
    if (host.find(':') != std::string::npos && host.front() != '[') {
        return "[" + host + "]:" + std::to_string(port);
    }
    return host + ":" + std::to_string(port);
}

bool parse_endpoint(const std::string& text, std::string& out_host, uint16_t& out_port, std::string* err) {
    std::string val = trim(text);
    if (val.empty() || val.size() > 300) {
        if (err) *err = "请输入有效的 iPad IP 地址（或留空自动通过 mDNS 搜索）。";
        return false;
    }
    out_port = 9000;
    if (val.front() == '[') {
        auto close_br = val.find(']');
        if (close_br == std::string::npos || close_br <= 1) {
            if (err) *err = "IPv6 地址格式应为 [地址]:9000。";
            return false;
        }
        out_host = val.substr(1, close_br - 1);
        if (close_br + 1 < val.size()) {
            if (val[close_br + 1] != ':') {
                if (err) *err = "IPv6 端口格式错误。";
                return false;
            }
            int p = std::atoi(val.substr(close_br + 2).c_str());
            if (p < 1 || p > 65535) {
                if (err) *err = "端口必须在 1-65535 之间。";
                return false;
            }
            out_port = static_cast<uint16_t>(p);
        }
        return true;
    }

    size_t first_colon = val.find(':');
    size_t last_colon = val.rfind(':');
    if (first_colon != std::string::npos && first_colon == last_colon) {
        out_host = val.substr(0, first_colon);
        std::string pstr = val.substr(first_colon + 1);
        if (pstr.empty() || !std::all_of(pstr.begin(), pstr.end(), ::isdigit)) {
            if (err) *err = "端口必须是 1-65535 的数字。";
            return false;
        }
        int p = std::atoi(pstr.c_str());
        if (p < 1 || p > 65535) {
            if (err) *err = "端口必须在 1-65535 之间。";
            return false;
        }
        out_port = static_cast<uint16_t>(p);
    } else {
        out_host = val;
    }

    if (out_host.empty()) {
        if (err) *err = "主机地址不能为空。";
        return false;
    }
    return true;
}

void configure_video_socket(SOCKET s) {
    if (s == INVALID_SOCKET) return;
    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
    int sndbuf = 64 * 1024;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sndbuf), sizeof(sndbuf));
}

bool send_all(SOCKET s, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int chunk = static_cast<int>(std::min<size_t>(len - sent, 256 * 1024));
        int n = send(s, reinterpret_cast<const char*>(data + sent), chunk, 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool recv_exact(SOCKET s, uint8_t* buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        int n = recv(s, reinterpret_cast<char*>(buf + got), static_cast<int>(len - got), 0);
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

SOCKET connect_tcp(const std::string& host, uint16_t port, int timeout_ms, std::string* err) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* res = nullptr;
    std::string port_str = std::to_string(port);
    if (getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        if (err) *err = "无法解析地址: " + host;
        return INVALID_SOCKET;
    }

    SOCKET connected = INVALID_SOCKET;
    for (addrinfo* cur = res; cur != nullptr; cur = cur->ai_next) {
        SOCKET s = socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
        if (s == INVALID_SOCKET) continue;

        u_long nonblock = 1;
        ioctlsocket(s, FIONBIO, &nonblock);

        int rc = connect(s, cur->ai_addr, static_cast<int>(cur->ai_addrlen));
        bool ok = (rc == 0);
        if (!ok) {
            int werr = WSAGetLastError();
            if (werr == WSAEWOULDBLOCK || werr == WSAEINPROGRESS) {
                fd_set wfds, efds;
                FD_ZERO(&wfds);
                FD_ZERO(&efds);
                FD_SET(s, &wfds);
                FD_SET(s, &efds);
                timeval tv{};
                tv.tv_sec = timeout_ms / 1000;
                tv.tv_usec = (timeout_ms % 1000) * 1000;
                int sel = select(0, nullptr, &wfds, &efds, &tv);
                if (sel > 0 && FD_ISSET(s, &wfds) && !FD_ISSET(s, &efds)) {
                    int so_err = 0;
                    int so_len = sizeof(so_err);
                    getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &so_len);
                    ok = (so_err == 0);
                }
            }
        }

        if (ok) {
            nonblock = 0;
            ioctlsocket(s, FIONBIO, &nonblock);
            connected = s;
            break;
        }
        closesocket(s);
    }

    freeaddrinfo(res);
    if (connected == INVALID_SOCKET && err) {
        *err = "无法连接 Wi-Fi 接收端 " + format_endpoint(host, port) + "（请确认同一局域网且 OpenDisplay 在前台）。";
    }
    return connected;
}

bool dial_receiver(Mode requested_mode,
                   const std::string& configured_wifi_addr,
                   const std::string& last_known_wifi_addr,
                   const std::string& expected_receiver_id,
                   ConnectedSession& out_conn,
                   std::string* err,
                   uint16_t usb_target_port,
                   const std::string& mux_host,
                   uint16_t mux_port) {
    std::string usb_err;
    if (requested_mode == Mode::Usb || requested_mode == Mode::Auto) {
        std::vector<usbmux::UsbDevice> devs;
        if (usbmux::list_devices(devs, &usb_err, mux_host, mux_port, 1500)) {
            if (devs.empty()) {
                usb_err = "未检测到 USB 连接的 iPad（请插好数据线并在 iPad 上点击“信任此电脑”）。";
            } else {
                for (const auto& d : devs) {
                    SOCKET s = usbmux::connect_device(d.device_id, usb_target_port, &usb_err, mux_host, mux_port, 2000);
                    if (s == INVALID_SOCKET) continue;
                    configure_video_socket(s);
                    json::Value hello;
                    if (read_initial_hello(s, expected_receiver_id, hello, &usb_err)) {
                        out_conn.sock = s;
                        out_conn.active_mode = Mode::Usb;
                        out_conn.endpoint_label = "USB 有线 (DeviceID " + std::to_string(d.device_id) + ")";
                        out_conn.receiver_id = hello.get("id").as_string();
                        out_conn.hello = std::move(hello);
                        return true;
                    }
                    closesocket(s);
                }
            }
        }
        if (requested_mode == Mode::Usb) {
            if (err) *err = usb_err;
            return false;
        }
    }

    // Wi-Fi path (explicit Mode::Wifi or Mode::Auto fallback when USB is unplugged)
    std::string wifi_err;
    std::vector<std::pair<std::string, uint16_t>> candidates;

    auto add_candidate = [&](const std::string& raw) {
        if (trim(raw).empty()) return;
        std::string h;
        uint16_t p = 9000;
        if (parse_endpoint(raw, h, p, &wifi_err)) {
            for (const auto& c : candidates) {
                if (c.first == h && c.second == p) return;
            }
            candidates.emplace_back(h, p);
        }
    };

    add_candidate(configured_wifi_addr);
    if (candidates.empty()) {
        add_candidate(last_known_wifi_addr);
    }

    // If no explicit address or cached address fails, run mDNS _opensidecar._tcp discovery
    auto try_candidates = [&]() -> bool {
        for (const auto& [host, port] : candidates) {
            SOCKET s = connect_tcp(host, port, 2200, &wifi_err);
            if (s == INVALID_SOCKET) continue;
            configure_video_socket(s);
            json::Value hello;
            if (read_initial_hello(s, expected_receiver_id, hello, &wifi_err)) {
                out_conn.sock = s;
                out_conn.active_mode = Mode::Wifi;
                out_conn.wifi_endpoint = format_endpoint(host, port);
                out_conn.endpoint_label = "Wi-Fi (" + out_conn.wifi_endpoint + ")";
                out_conn.receiver_id = hello.get("id").as_string();
                out_conn.hello = std::move(hello);
                return true;
            }
            closesocket(s);
        }
        return false;
    };

    if (!candidates.empty() && try_candidates()) {
        return true;
    }

    if (trim(configured_wifi_addr).empty()) {
        candidates.clear();
        auto found = mdns::discover(1800);
        if (found.empty()) {
            wifi_err = "局域网 mDNS 未搜索到 OpenDisplay 接收端（请确认同一 Wi-Fi 并允许本地网络权限，或填写 iPad IP）。";
        } else {
            for (const auto& r : found) {
                if (!expected_receiver_id.empty() && !r.identifier.empty() && r.identifier != expected_receiver_id) {
                    continue;
                }
                candidates.emplace_back(r.address, r.port);
            }
            if (candidates.empty()) {
                for (const auto& r : found) candidates.emplace_back(r.address, r.port);
            }
            if (try_candidates()) {
                return true;
            }
        }
    }

    if (err) {
        if (requested_mode == Mode::Auto) {
            *err = "USB: " + usb_err + " | Wi-Fi: " + wifi_err;
        } else {
            *err = wifi_err;
        }
    }
    return false;
}

// --- StreamSender ---

StreamSender::StreamSender(SOCKET sock, std::atomic<bool>& stop_flag)
    : sock_(sock), stop_flag_(stop_flag) {
    DWORD snd_to = 5000;
    setsockopt(sock_, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&snd_to), sizeof(snd_to));
    worker_ = std::thread([this]() { run_loop(); });
}

StreamSender::~StreamSender() {
    close();
}

bool StreamSender::send_control(std::vector<uint8_t> framed_control) {
    if (framed_control.empty() || closed_.load() || failed_.load()) return false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        Item item;
        item.is_video = false;
        item.control_bytes = std::move(framed_control);
        item.queued_at = std::chrono::steady_clock::now();
        queue_.push_back(std::move(item));
    }
    cv_not_empty_.notify_one();
    return true;
}

bool StreamSender::submit_video(std::vector<std::pair<std::vector<uint8_t>, bool>>&& encoded_aus,
                                int64_t captured_epoch_ms,
                                double capture_ms,
                                double encode_ms,
                                bool* out_first_sent) {
    if (encoded_aus.empty()) return true;
    const auto queued_at = std::chrono::steady_clock::now(); // include backpressure waiting for the slot
    std::unique_lock<std::mutex> lk(mu_);
    cv_video_slot_.wait(lk, [this]() {
        return queued_video_frames_ < 1 || closed_.load() || failed_.load() || stop_flag_.load();
    });
    if (closed_.load() || failed_.load() || stop_flag_.load()) return false;

    Item item;
    item.is_video = true;
    item.raw_aus.reserve(encoded_aus.size());
    for (auto& [au, is_idr] : encoded_aus) {
        if (!au.empty()) item.raw_aus.push_back(std::move(au));
    }
    if (item.raw_aus.empty()) return true;

    item.captured_epoch_ms = captured_epoch_ms;
    item.capture_ms = capture_ms;
    item.encode_ms = encode_ms;
    item.queued_at = queued_at;

    ++queued_video_frames_;
    queue_.push_back(std::move(item));
    lk.unlock();
    cv_not_empty_.notify_one();

    if (out_first_sent) {
        *out_first_sent = first_video_sent_.load();
    }
    return true;
}

std::string StreamSender::error() const {
    std::lock_guard<std::mutex> lk(mu_);
    return err_msg_;
}

void StreamSender::reset_stats() {
    std::lock_guard<std::mutex> lk(stats_mu_);
    samples_.clear();
    first_video_sent_.store(false);
}

std::chrono::steady_clock::time_point StreamSender::first_video_sent_at() const {
    std::lock_guard<std::mutex> lk(stats_mu_);
    return first_sent_tp_;
}

SenderTimings StreamSender::stats() const {
    std::lock_guard<std::mutex> lk(stats_mu_);
    SenderTimings t{};
    if (samples_.empty()) return t;

    auto now = std::chrono::steady_clock::now();
    auto cutoff = now - std::chrono::seconds(2);

    std::vector<const Sample*> recent;
    for (const auto& s : samples_) {
        if (s.sent_at >= cutoff) recent.push_back(&s);
    }
    if (recent.empty()) return t;

    for (const Sample* s : recent) {
        t.capture_avg_ms += s->capture_ms;
        t.encode_avg_ms += s->encode_ms;
        t.send_avg_ms += s->send_ms;
        t.queue_avg_ms += s->queue_ms;
    }
    double n = static_cast<double>(recent.size());
    t.capture_avg_ms /= n;
    t.encode_avg_ms /= n;
    t.send_avg_ms /= n;
    t.queue_avg_ms /= n;

    if (recent.size() >= 2) {
        double span_s = std::chrono::duration<double>(recent.back()->sent_at - recent.front()->sent_at).count();
        if (span_s > 0.05) {
            t.actual_fps = static_cast<double>(recent.size() - 1) / span_s;
        }
        for (size_t i = 1; i < recent.size(); ++i) {
            double dt_ms = std::chrono::duration<double, std::milli>(recent[i]->sent_at - recent[i - 1]->sent_at).count();
            if (dt_ms > t.frame_interval_max_ms) t.frame_interval_max_ms = dt_ms;
        }
    }
    return t;
}

void StreamSender::close() {
    bool expected = false;
    if (!closed_.compare_exchange_strong(expected, true)) return;
    cv_not_empty_.notify_all();
    cv_video_slot_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void StreamSender::run_loop() {
    while (!closed_.load() && !stop_flag_.load()) {
        Item item;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_not_empty_.wait_for(lk, std::chrono::milliseconds(50), [this]() {
                return !queue_.empty() || closed_.load() || stop_flag_.load();
            });
            if (closed_.load() || stop_flag_.load()) break;
            if (queue_.empty()) continue;

            item = std::move(queue_.front());
            queue_.pop_front();
            if (item.is_video) {
                --queued_video_frames_;
                cv_video_slot_.notify_all();
            }
        }

        if (!item.is_video) {
            if (!send_all(sock_, item.control_bytes.data(), item.control_bytes.size())) {
                std::lock_guard<std::mutex> lk(mu_);
                err_msg_ = "TCP 控制帧发送失败（连接已中断）。";
                failed_.store(true);
                cv_video_slot_.notify_all();
                break;
            }
        } else {
            auto send_start = std::chrono::steady_clock::now();
            double queue_ms = std::chrono::duration<double, std::milli>(send_start - item.queued_at).count();
            int64_t snd_ms = epoch_ms_now();

            bool send_ok = true;
            for (const auto& au : item.raw_aus) {
                auto framed = protocol::encode_video(au, item.captured_epoch_ms, snd_ms);
                if (!send_all(sock_, framed.data(), framed.size())) {
                    send_ok = false;
                    break;
                }
            }
            if (!send_ok) {
                std::lock_guard<std::mutex> lk(mu_);
                err_msg_ = "TCP 视频流发送失败（连接已中断）。";
                failed_.store(true);
                cv_video_slot_.notify_all();
                break;
            }

            auto sent_at = std::chrono::steady_clock::now();
            double send_ms = std::chrono::duration<double, std::milli>(sent_at - send_start).count();

            {
                std::lock_guard<std::mutex> lk(stats_mu_);
                if (!first_video_sent_.load()) {
                    first_sent_tp_ = sent_at;
                    first_video_sent_.store(true);
                }
                samples_.push_back(Sample{sent_at, item.capture_ms, item.encode_ms, send_ms, queue_ms});
                auto cutoff = sent_at - std::chrono::seconds(3);
                while (!samples_.empty() && samples_.front().sent_at < cutoff) {
                    samples_.pop_front();
                }
            }
        }
    }
}

} // namespace pb::transport
