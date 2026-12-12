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

using Clock = std::chrono::steady_clock;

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

bool read_initial_hello(SOCKET s, const std::string& expected_id, json::Value& out_hello, std::string* err,
                        Clock::time_point deadline, const std::atomic<bool>* stop) {
    // One deadline for both the header and its payload, even for a fragmented hello.
    auto read_part = [&](uint8_t* data, int remaining) {
        while (remaining > 0) {
            const int n = recv_interruptible(s, data, remaining, stop, deadline);
            if (n <= 0) {
                const int code = n < 0 ? WSAGetLastError() : 0;
                if (err) {
                    if (code == WSAETIMEDOUT) *err = "已连通，但 OpenDisplay 未回应握手，请在 iPad 上保持应用前台运行。";
                    else if (!code) *err = "接收端在握手完成前已关闭连接。";
                    else *err = "OpenDisplay 握手中断（Winsock " + std::to_string(code) + "）。";
                }
                return false;
            }
            data += n;
            remaining -= n;
        }
        return true;
    };

    uint8_t len_buf[4];
    if (!read_part(len_buf, 4)) return false;
    uint32_t sz = read_be32(len_buf);
    if (sz == 0 || sz >= protocol::MAX_INBOUND) {
        if (err) *err = "OpenDisplay 握手帧长度异常。";
        return false;
    }
    std::vector<uint8_t> payload(sz);
    if (!read_part(payload.data(), static_cast<int>(sz))) return false;
    out_hello = protocol::decode_control(payload);
    if (!protocol::validate_hello(out_hello, expected_id, err)) {
        return false;
    }
    return true;
}

bool open_wifi(const std::string& host, uint16_t port, const std::string& expected_id,
               ConnectedSession& out, std::string* err, const std::atomic<bool>* stop,
               Clock::time_point deadline = Clock::time_point::max()) {
    using namespace std::chrono;
    const auto left = duration_cast<milliseconds>(deadline - Clock::now()).count();
    if (left <= 0 || (stop && stop->load())) return false;
    const int timeout = static_cast<int>(std::min<int64_t>(2200, left));
    SOCKET s = connect_tcp(host, port, timeout, err);
    if (s == INVALID_SOCKET) return false;
    configure_video_socket(s);
    json::Value hello;
    if (!read_initial_hello(s, expected_id, hello, err, std::min(deadline, Clock::now() + seconds(5)), stop)) {
        closesocket(s);
        return false;
    }
    out.sock = s;
    out.active_mode = Mode::Wifi;
    out.wifi_endpoint = format_endpoint(host, port);
    out.endpoint_label = "Wi-Fi (" + out.wifi_endpoint + ")";
    out.receiver_id = hello.get("id").as_string();
    out.hello = std::move(hello);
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

int recv_interruptible(SOCKET s, uint8_t* buf, int capacity, const std::atomic<bool>* stop,
                       std::chrono::steady_clock::time_point deadline) {
    using namespace std::chrono;
    while (!stop || !stop->load()) {
        const auto remaining = deadline - steady_clock::now();
        if (remaining <= steady_clock::duration::zero()) {
            WSASetLastError(WSAETIMEDOUT);
            return SOCKET_ERROR;
        }
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(s, &readable);
        timeval timeout{0, static_cast<long>(std::min<int64_t>(200000, duration_cast<microseconds>(remaining).count()))};
        const int ready = select(0, &readable, nullptr, nullptr, &timeout);
        if (ready == SOCKET_ERROR) return SOCKET_ERROR;
        if (ready > 0) return recv(s, reinterpret_cast<char*>(buf), capacity, 0);
    }
    WSASetLastError(WSAEINTR);
    return SOCKET_ERROR;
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
                   uint16_t mux_port,
                   const std::atomic<bool>* stop) {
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
                    if (read_initial_hello(s, expected_receiver_id, hello, &usb_err,
                                           Clock::now() + std::chrono::milliseconds(2500), stop)) {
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
            if (stop && stop->load()) return false;
            if (open_wifi(host, port, expected_receiver_id, out_conn, &wifi_err, stop)) return true;
        }
        return false;
    };

    if (!candidates.empty() && try_candidates()) {
        return true;
    }

    if (trim(configured_wifi_addr).empty() && !(stop && stop->load())) {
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

bool redial_wifi(const std::string& endpoint, const std::string& receiver_id,
                 ConnectedSession& out, std::string* err, const std::atomic<bool>& stop) {
    using namespace std::chrono;
    std::string host;
    uint16_t port = 0;
    if (receiver_id.empty() || !parse_endpoint(endpoint, host, port, err)) return false;
    const auto deadline = Clock::now() + seconds(10);
    // A recovering iPad may first accept TCP but reset the socket before hello.
    // Leave time for further attempts and cap the total time with an invisible screen.
    for (int attempt = 0; !stop.load() && Clock::now() < deadline; ++attempt) {
        const auto until = std::min(deadline, Clock::now() + milliseconds(3000));
        ConnectedSession candidate;
        // Check the ID here (including missing IDs) so a device change ends
        // recovery immediately instead of being retried as a socket failure.
        if (open_wifi(host, port, "", candidate, err, &stop, until)) {
            if (candidate.receiver_id != receiver_id) {
                closesocket(candidate.sock);
                if (err) *err = "未能确认原 iPad 身份，已结束快速重连。";
                return false;
            }
            if (err) err->clear();
            out = std::move(candidate);
            return true;
        }
        const auto retry_at = std::min(deadline, Clock::now() + milliseconds(std::min(1000, 300 + 200 * attempt)));
        while (!stop.load() && Clock::now() < retry_at) std::this_thread::sleep_for(milliseconds(50));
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

bool StreamSender::wait_for_video_slot(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lk(mu_);
    cv_video_slot_.wait_for(lk, timeout, [this]() {
        return queued_video_frames_ == 0 || closed_.load() || failed_.load() || stop_flag_.load();
    });
    return queued_video_frames_ == 0 && !closed_.load() && !failed_.load() && !stop_flag_.load();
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
                const auto code = WSAGetLastError();
                std::lock_guard<std::mutex> lk(mu_);
                err_msg_ = "TCP 控制帧发送失败（Winsock " + std::to_string(code) + "）。";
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
                const auto code = WSAGetLastError();
                std::lock_guard<std::mutex> lk(mu_);
                err_msg_ = "TCP 视频流发送失败（Winsock " + std::to_string(code) + "）。";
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
