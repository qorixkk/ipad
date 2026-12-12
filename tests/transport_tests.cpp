#include "transport.hpp"
#include "protocol.hpp"

#include <ws2tcpip.h>
#include <cstdio>
#include <cstdlib>

namespace {
using namespace std::chrono_literals;
using namespace pb::transport;
using Clock = std::chrono::steady_clock;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "%s\n", what);
        std::exit(1);
    }
}

std::vector<uint8_t> hello(const char* id) {
    using pb::json::Value;
    return pb::protocol::encode_control(Value::object({
        {"type", "hello"}, {"pv", 3}, {"id", id},
        {"panel", Value::object({{"pixelsWide", 2360}, {"pixelsHigh", 1640}, {"scale", 2.0}})}
    }));
}
} // namespace

int main() {
    WinsockGuard wsa;
    check(wsa.ok, "WSAStartup");
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof(addr);
    check(bind(listener, reinterpret_cast<sockaddr*>(&addr), len) == 0 &&
          listen(listener, 2) == 0 && getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &len) == 0,
          "listen on loopback");
    std::string endpoint = "127.0.0.1:" + std::to_string(ntohs(addr.sin_port));
    std::atomic<bool> cancel{false};
    std::thread ipad([&] {
        for (int i = 0; i < 6; ++i) {
            SOCKET peer = accept(listener, nullptr, nullptr);
            check(peer != INVALID_SOCKET, "accept");
            if (i == 5) {
                std::this_thread::sleep_for(100ms);
                cancel.store(true);
                std::this_thread::sleep_for(500ms);
            } else if (i == 3) {
                // A second reset during the first redial must not release the screen.
                std::this_thread::sleep_for(100ms);
                linger reset{1, 0};
                setsockopt(peer, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&reset), sizeof(reset));
            } else {
                const auto packet = hello(i == 1 || i == 2 ? "other" : "known");
                if (i == 0) std::this_thread::sleep_for(2700ms); // exceeded old 2.5s Wi-Fi timeout
                check(send_all(peer, packet.data(), 2), "partial header");
                std::this_thread::sleep_for(25ms);
                check(send_all(peer, packet.data() + 2, packet.size() - 2), "remaining hello");
                if (i == 0) {
                    std::this_thread::sleep_for(350ms);
                    linger reset{1, 0};
                    setsockopt(peer, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&reset), sizeof(reset));
                }
            }
            closesocket(peer);
        }
    });
    ConnectedSession conn;
    std::string err;
    auto dial = [&] {
        return dial_receiver(Mode::Wifi, endpoint, "", "known", conn, &err, 9000, "127.0.0.1", 27015, &cancel);
    };
    check(dial() && conn.receiver_id == "known", "delayed, fragmented handshake");
    uint8_t b;
    check(recv_interruptible(conn.sock, &b, 1, &cancel, Clock::now() + 60ms) == SOCKET_ERROR &&
          WSAGetLastError() == WSAETIMEDOUT, "enforce read deadline");
    check(recv_interruptible(conn.sock, &b, 1, &cancel, Clock::now() + 2s) == SOCKET_ERROR &&
          WSAGetLastError() == WSAECONNRESET, "distinguish reset from read timeout");
    closesocket(conn.sock);
    conn = {};
    check(!dial() && conn.sock == INVALID_SOCKET, "reject a different receiver");
    check(!redial_wifi(endpoint, "known", conn, &err, cancel) && conn.sock == INVALID_SOCKET,
          "stop fast reconnect immediately on identity change");
    check(redial_wifi(endpoint, "known", conn, &err, cancel) && conn.wifi_endpoint == endpoint &&
          conn.receiver_id == "known" && err.empty(), "reconnect to known receiver after handshake reset");
    check(recv_interruptible(conn.sock, &b, 1, &cancel, Clock::now() + 2s) == 0, "graceful EOF");
    closesocket(conn.sock);
    conn = {};
    check(!dial() && cancel && err.find(std::to_string(WSAEINTR)) != std::string::npos,
          "cancel a pending handshake without waiting for peer shutdown");
    ipad.join();

    // Keep the receiver from reading so the TCP writer stalls on its first frame.
    SOCKET writer = connect_tcp("127.0.0.1", ntohs(addr.sin_port));
    check(writer != INVALID_SOCKET, "connect slow receiver");
    SOCKET slow = accept(listener, nullptr, nullptr);
    check(slow != INVALID_SOCKET, "accept slow receiver");
    int small = 4096;
    setsockopt(writer, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&small), sizeof(small));
    setsockopt(slow, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&small), sizeof(small));
    std::atomic<bool> stop{false};
    StreamSender sender(writer, stop);
    std::vector<std::pair<std::vector<uint8_t>, bool>> large;
    large.emplace_back(std::vector<uint8_t>(4 * 1024 * 1024, 1), true);
    check(sender.submit_video(std::move(large), 0, 0, 0), "submit large frame");
    check(sender.wait_for_video_slot(1s), "first frame passed to TCP writer");
    check(sender.submit_video({{{1, 2, 3}, false}}, 0, 0, 0), "queue second frame");
    check(!sender.wait_for_video_slot(4ms) && sender.ok(), "yield to control loop while queue is full");
    stop.store(true);
    shutdown(writer, SD_BOTH);
    closesocket(slow);
    sender.close();
    check(!sender.wait_for_video_slot(4ms), "no more capture after shutdown");
    closesocket(writer);
    closesocket(listener);
}
