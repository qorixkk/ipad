#include "usbmux.hpp"
#include "json.hpp"
#include "plist.hpp"

#include <ws2tcpip.h>
#include <cstring>

namespace pb::usbmux {

namespace {

constexpr uint32_t VERSION_PLIST = 1;
constexpr uint32_t MESSAGE_PLIST = 8;

void write_le32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

uint32_t read_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::vector<uint8_t> build_request(json::Value msg, uint32_t tag = 1) {
    msg["ProgName"] = "PadBridgeCpp";
    msg["ClientVersionString"] = "0.4.0";
    std::string xml = plist::dump_xml(msg);
    uint32_t total = static_cast<uint32_t>(16 + xml.size());
    std::vector<uint8_t> pkt(total);
    write_le32(pkt.data() + 0, total);
    write_le32(pkt.data() + 4, VERSION_PLIST);
    write_le32(pkt.data() + 8, MESSAGE_PLIST);
    write_le32(pkt.data() + 12, tag);
    std::memcpy(pkt.data() + 16, xml.data(), xml.size());
    return pkt;
}

SOCKET connect_tcp_timeout(const std::string& host, uint16_t port, int timeout_ms) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* res = nullptr;
    std::string port_str = std::to_string(port);
    if (getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        return INVALID_SOCKET;
    }

    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET) {
        freeaddrinfo(res);
        return INVALID_SOCKET;
    }

    u_long nonblock = 1;
    ioctlsocket(s, FIONBIO, &nonblock);

    int rc = connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen));
    freeaddrinfo(res);

    if (rc == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        fd_set wfds, efds;
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        FD_SET(s, &wfds);
        FD_SET(s, &efds);
        timeval tv{};
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        int sel = select(0, nullptr, &wfds, &efds, &tv);
        if (sel <= 0 || FD_ISSET(s, &efds) || !FD_ISSET(s, &wfds)) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        int so_err = 0;
        int so_len = sizeof(so_err);
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &so_len);
        if (so_err != 0) {
            closesocket(s);
            return INVALID_SOCKET;
        }
    }

    nonblock = 0;
    ioctlsocket(s, FIONBIO, &nonblock);

    DWORD tv_ms = static_cast<DWORD>(timeout_ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv_ms), sizeof(tv_ms));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv_ms), sizeof(tv_ms));
    return s;
}

bool send_all(SOCKET s, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = send(s, reinterpret_cast<const char*>(data + sent), static_cast<int>(len - sent), 0);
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

bool mux_transaction(const json::Value& req,
                     SOCKET& out_sock,
                     json::Value& out_reply,
                     std::string* err,
                     const std::string& host,
                     uint16_t mux_port,
                     int timeout_ms) {
    out_sock = connect_tcp_timeout(host, mux_port, timeout_ms);
    if (out_sock == INVALID_SOCKET) {
        if (err) *err = "无法连接 Apple USB 服务 (127.0.0.1:27015)，请确认已安装 Apple Mobile Device Service。";
        return false;
    }

    auto pkt = build_request(req, 1);
    if (!send_all(out_sock, pkt.data(), pkt.size())) {
        closesocket(out_sock);
        out_sock = INVALID_SOCKET;
        if (err) *err = "向 usbmuxd 发送请求失败。";
        return false;
    }

    uint8_t hdr[16];
    if (!recv_exact(out_sock, hdr, sizeof(hdr))) {
        closesocket(out_sock);
        out_sock = INVALID_SOCKET;
        if (err) *err = "读取 usbmuxd 响应头超时或断开。";
        return false;
    }

    uint32_t length = read_le32(hdr + 0);
    uint32_t ver    = read_le32(hdr + 4);
    uint32_t kind   = read_le32(hdr + 8);
    uint32_t tag    = read_le32(hdr + 12);
    if (length <= 16 || length > (1u << 20) || ver != 1 || kind != 8 || tag != 1) {
        closesocket(out_sock);
        out_sock = INVALID_SOCKET;
        if (err) *err = "Apple USB 服务返回了无效数据包头。";
        return false;
    }

    std::string xml(length - 16, '\0');
    if (!recv_exact(out_sock, reinterpret_cast<uint8_t*>(xml.data()), xml.size())) {
        closesocket(out_sock);
        out_sock = INVALID_SOCKET;
        if (err) *err = "读取 usbmuxd Plist 数据体失败。";
        return false;
    }

    std::string perr;
    if (!plist::parse_xml(xml, out_reply, &perr) || !out_reply.is_object()) {
        closesocket(out_sock);
        out_sock = INVALID_SOCKET;
        if (err) *err = "解析 usbmuxd XML 响应失败: " + perr;
        return false;
    }
    return true;
}

std::string mux_error_text(int64_t code) {
    switch (code) {
        case 2: return "未找到指定的 USB iPad 设备 (BadDevice)";
        case 3: return "iPad 拒绝连接端口 9000（请在 iPad 上打开 OpenDisplay 并保持前台）";
        default: return "usbmuxd 错误码 " + std::to_string(code);
    }
}

} // namespace

bool service_reachable(const std::string& host, uint16_t mux_port, int timeout_ms) {
    SOCKET s = connect_tcp_timeout(host, mux_port, timeout_ms);
    if (s == INVALID_SOCKET) return false;
    closesocket(s);
    return true;
}

bool list_devices(std::vector<UsbDevice>& out_devices,
                  std::string* err,
                  const std::string& host,
                  uint16_t mux_port,
                  int timeout_ms) {
    out_devices.clear();
    SOCKET s = INVALID_SOCKET;
    json::Value reply;
    json::Value req = json::Value::object({{"MessageType", "ListDevices"}});
    if (!mux_transaction(req, s, reply, err, host, mux_port, timeout_ms)) {
        return false;
    }
    closesocket(s);

    int64_t num = reply.get("Number").as_int(0);
    if (num != 0) {
        if (err) *err = mux_error_text(num);
        return false;
    }

    const auto& list = reply.get("DeviceList");
    if (list.is_array()) {
        for (const auto& entry : list.as_array()) {
            if (!entry.is_object()) continue;
            const auto& props = entry.get("Properties");
            if (!props.is_object()) continue;
            if (props.get("ConnectionType").as_string() != "USB") continue;

            UsbDevice dev;
            dev.device_id = entry.contains("DeviceID")
                                ? entry.get("DeviceID").as_int()
                                : props.get("DeviceID").as_int();
            dev.serial_number = props.get("SerialNumber").as_string();
            dev.product_id = props.get("ProductID").as_int();
            if (dev.device_id > 0) {
                out_devices.push_back(std::move(dev));
            }
        }
    }
    return true;
}

SOCKET connect_device(int64_t device_id,
                      uint16_t device_port,
                      std::string* err,
                      const std::string& host,
                      uint16_t mux_port,
                      int timeout_ms) {
    SOCKET s = INVALID_SOCKET;
    json::Value reply;
    // usbmuxd expects PortNumber in network byte order (big-endian uint16).
    uint16_t net_port = htons(device_port);
    json::Value req = json::Value::object({
        {"MessageType", "Connect"},
        {"DeviceID", device_id},
        {"PortNumber", static_cast<int64_t>(net_port)}
    });
    if (!mux_transaction(req, s, reply, err, host, mux_port, timeout_ms)) {
        return INVALID_SOCKET;
    }

    int64_t num = reply.get("Number").as_int(-1);
    if (num != 0) {
        closesocket(s);
        if (err) *err = mux_error_text(num);
        return INVALID_SOCKET;
    }

    // Clear handshake timeout for streaming; session sets its own timeouts.
    DWORD zero = 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&zero), sizeof(zero));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&zero), sizeof(zero));
    return s;
}

} // namespace pb::usbmux
