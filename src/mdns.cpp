#include "mdns.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include <set>

namespace pb::mdns {

namespace {

constexpr uint16_t MDNS_PORT = 5353;
constexpr const char* MDNS_GROUP_V4 = "224.0.0.251";

constexpr uint16_t QTYPE_A   = 1;
constexpr uint16_t QTYPE_PTR = 12;
constexpr uint16_t QTYPE_TXT = 16;
constexpr uint16_t QTYPE_AAAA = 28;
constexpr uint16_t QTYPE_SRV = 33;
constexpr uint16_t QTYPE_ANY = 255;

std::string to_lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string strip_trailing_dot(std::string s) {
    while (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

void append_be16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
}

uint16_t read_be16(const uint8_t* p) {
    return (static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]);
}

void encode_dns_name(std::vector<uint8_t>& buf, std::string_view name) {
    size_t start = 0;
    while (start < name.size()) {
        size_t dot = name.find('.', start);
        if (dot == std::string_view::npos) dot = name.size();
        size_t len = dot - start;
        if (len > 0 && len <= 63) {
            buf.push_back(static_cast<uint8_t>(len));
            for (size_t i = 0; i < len; ++i) {
                buf.push_back(static_cast<uint8_t>(name[start + i]));
            }
        }
        start = dot + 1;
    }
    buf.push_back(0);
}

std::vector<uint8_t> build_query(const std::vector<std::pair<std::string, uint16_t>>& questions, bool unicast_response) {
    std::vector<uint8_t> pkt;
    pkt.reserve(256);
    append_be16(pkt, 0); // ID = 0 for mDNS
    append_be16(pkt, 0); // Flags = standard query
    append_be16(pkt, static_cast<uint16_t>(questions.size()));
    append_be16(pkt, 0); // ANCOUNT
    append_be16(pkt, 0); // NSCOUNT
    append_be16(pkt, 0); // ARCOUNT
    for (const auto& [qname, qtype] : questions) {
        encode_dns_name(pkt, qname);
        append_be16(pkt, qtype);
        uint16_t qclass = 0x0001 | (unicast_response ? 0x8000 : 0x0000);
        append_be16(pkt, qclass);
    }
    return pkt;
}

bool decode_dns_name(const uint8_t* pkt, size_t pkt_len, size_t& offset, std::string& out_name) {
    out_name.clear();
    size_t cur = offset;
    bool jumped = false;
    size_t next_offset = 0;
    int jumps = 0;

    while (cur < pkt_len) {
        uint8_t len = pkt[cur];
        if (len == 0) {
            if (!jumped) next_offset = cur + 1;
            offset = next_offset;
            return true;
        }
        if ((len & 0xC0) == 0xC0) {
            if (cur + 1 >= pkt_len) return false;
            if (!jumped) next_offset = cur + 2;
            jumped = true;
            cur = ((static_cast<size_t>(len & 0x3F) << 8) | pkt[cur + 1]);
            if (++jumps > 32 || cur >= pkt_len) return false;
            continue;
        }
        if ((len & 0xC0) != 0) return false;
        ++cur;
        if (cur + len > pkt_len) return false;
        if (!out_name.empty()) out_name.push_back('.');
        out_name.append(reinterpret_cast<const char*>(pkt + cur), len);
        cur += len;
    }
    return false;
}

std::vector<in_addr> enumerate_lan_ipv4() {
    std::vector<in_addr> addrs;
    ULONG buf_len = 32768;
    std::vector<uint8_t> buf(buf_len);
    auto* aa = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
    ULONG rc = GetAdaptersAddresses(AF_INET,
                                    GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                    nullptr, aa, &buf_len);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        aa = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
        rc = GetAdaptersAddresses(AF_INET,
                                  GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                  nullptr, aa, &buf_len);
    }
    if (rc == NO_ERROR) {
        for (auto* cur = aa; cur != nullptr; cur = cur->Next) {
            if (cur->OperStatus != IfOperStatusUp) continue;
            if (cur->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            for (auto* u = cur->FirstUnicastAddress; u != nullptr; u = u->Next) {
                if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
                auto* sin = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
                uint32_t ip = ntohl(sin->sin_addr.s_addr);
                if ((ip >> 24) == 127) continue;
                addrs.push_back(sin->sin_addr);
            }
        }
    }
    if (addrs.empty()) {
        in_addr any{};
        any.s_addr = INADDR_ANY;
        addrs.push_back(any);
    }
    return addrs;
}

struct ServiceDraft {
    std::string instance_full;
    std::string srv_host;
    uint16_t port = DEFAULT_RECEIVER_PORT;
    bool has_srv = false;
    std::map<std::string, std::string> txt;
};

} // namespace

std::vector<DiscoveredReceiver> discover(int timeout_ms) {
    auto ifaces = enumerate_lan_ipv4();
    std::vector<SOCKET> socks;

    sockaddr_in mcast_dst{};
    mcast_dst.sin_family = AF_INET;
    mcast_dst.sin_port = htons(MDNS_PORT);
    inet_pton(AF_INET, MDNS_GROUP_V4, &mcast_dst.sin_addr);

    for (const auto& iface : ifaces) {
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) continue;

        BOOL reuse = TRUE;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_port = htons(0); // Ephemeral port receives unicast QU responses cleanly without conflicting with Bonjour 5353
        local.sin_addr = iface;
        if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR) {
            closesocket(s);
            continue;
        }

        setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&iface), sizeof(iface));
        DWORD ttl = 255;
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof(ttl));

        ip_mreq mreq{};
        mreq.imr_multiaddr = mcast_dst.sin_addr;
        mreq.imr_interface = iface;
        setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&mreq), sizeof(mreq));

        socks.push_back(s);
    }

    // Also open one shared listener on port 5353 if available to catch multicast-only responders
    {
        SOCKET s5353 = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s5353 != INVALID_SOCKET) {
            BOOL reuse = TRUE;
            setsockopt(s5353, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
            sockaddr_in bind5353{};
            bind5353.sin_family = AF_INET;
            bind5353.sin_port = htons(MDNS_PORT);
            bind5353.sin_addr.s_addr = INADDR_ANY;
            if (bind(s5353, reinterpret_cast<sockaddr*>(&bind5353), sizeof(bind5353)) == 0) {
                for (const auto& iface : ifaces) {
                    ip_mreq mreq{};
                    mreq.imr_multiaddr = mcast_dst.sin_addr;
                    mreq.imr_interface = iface;
                    setsockopt(s5353, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&mreq), sizeof(mreq));
                }
                socks.push_back(s5353);
            } else {
                closesocket(s5353);
            }
        }
    }

    if (socks.empty()) {
        return {};
    }

    const std::string service_norm = to_lower(strip_trailing_dot(OPENDISPLAY_SERVICE));
    std::map<std::string, ServiceDraft> services; // key: lower(instance_full)
    std::map<std::string, std::string> host_ipv4; // key: lower(hostname) -> IPv4
    std::map<std::string, std::string> host_ipv6; // key: lower(hostname) -> IPv6
    std::map<std::string, std::string> inst_sender_ip; // fallback IP from UDP sender

    auto send_queries = [&](const std::vector<std::pair<std::string, uint16_t>>& qlist) {
        auto pkt_qu = build_query(qlist, true);
        auto pkt_qm = build_query(qlist, false);
        for (SOCKET s : socks) {
            sendto(s, reinterpret_cast<const char*>(pkt_qu.data()), static_cast<int>(pkt_qu.size()), 0,
                   reinterpret_cast<const sockaddr*>(&mcast_dst), sizeof(mcast_dst));
            sendto(s, reinterpret_cast<const char*>(pkt_qm.data()), static_cast<int>(pkt_qm.size()), 0,
                   reinterpret_cast<const sockaddr*>(&mcast_dst), sizeof(mcast_dst));
        }
    };

    send_queries({{OPENDISPLAY_SERVICE, QTYPE_PTR}});

    auto start = std::chrono::steady_clock::now();
    auto deadline = start + std::chrono::milliseconds(std::max(200, timeout_ms));
    auto next_retransmit = start + std::chrono::milliseconds(600);

    uint8_t rx_buf[4096];
    while (std::chrono::steady_clock::now() < deadline) {
        auto now = std::chrono::steady_clock::now();
        if (now >= next_retransmit) {
            std::vector<std::pair<std::string, uint16_t>> qlist = {{OPENDISPLAY_SERVICE, QTYPE_PTR}};
            for (const auto& [k, svc] : services) {
                if (!svc.has_srv) {
                    qlist.emplace_back(svc.instance_full, QTYPE_SRV);
                    qlist.emplace_back(svc.instance_full, QTYPE_TXT);
                } else if (!svc.srv_host.empty() && host_ipv4.find(to_lower(svc.srv_host)) == host_ipv4.end()) {
                    qlist.emplace_back(svc.srv_host, QTYPE_A);
                }
            }
            send_queries(qlist);
            next_retransmit = now + std::chrono::milliseconds(700);
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        for (SOCKET s : socks) FD_SET(s, &rfds);

        auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        long wait_ms = static_cast<long>(std::min<long long>(80, std::max<long long>(10, rem_ms)));
        timeval tv{};
        tv.tv_sec = wait_ms / 1000;
        tv.tv_usec = (wait_ms % 1000) * 1000;

        int ready = select(0, &rfds, nullptr, nullptr, &tv);
        if (ready <= 0) {
            // Early exit if we already resolved at least one complete receiver and waited >= 450ms
            auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count();
            if (elapsed_ms >= 450 && !services.empty()) {
                bool all_complete = true;
                for (const auto& [k, svc] : services) {
                    if (!svc.has_srv || host_ipv4.find(to_lower(svc.srv_host)) == host_ipv4.end()) {
                        all_complete = false;
                        break;
                    }
                }
                if (all_complete) break;
            }
            continue;
        }

        for (SOCKET s : socks) {
            if (!FD_ISSET(s, &rfds)) continue;
            sockaddr_in from{};
            int from_len = sizeof(from);
            int n = recvfrom(s, reinterpret_cast<char*>(rx_buf), sizeof(rx_buf), 0,
                             reinterpret_cast<sockaddr*>(&from), &from_len);
            if (n < 12) continue;

            char sender_ip_buf[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &from.sin_addr, sender_ip_buf, sizeof(sender_ip_buf));
            std::string sender_ip = sender_ip_buf;

            size_t pkt_len = static_cast<size_t>(n);
            uint16_t qdcount = read_be16(rx_buf + 4);
            uint16_t ancount = read_be16(rx_buf + 6);
            uint16_t nscount = read_be16(rx_buf + 8);
            uint16_t arcount = read_be16(rx_buf + 10);

            size_t off = 12;
            bool ok = true;
            for (uint16_t q = 0; q < qdcount; ++q) {
                std::string qname;
                if (!decode_dns_name(rx_buf, pkt_len, off, qname) || off + 4 > pkt_len) {
                    ok = false;
                    break;
                }
                off += 4;
            }
            if (!ok) continue;

            uint32_t total_rr = static_cast<uint32_t>(ancount) + nscount + arcount;
            std::vector<std::pair<std::string, uint16_t>> followup;

            for (uint32_t r = 0; r < total_rr && off < pkt_len; ++r) {
                std::string rr_name;
                if (!decode_dns_name(rx_buf, pkt_len, off, rr_name) || off + 10 > pkt_len) break;
                uint16_t rtype = read_be16(rx_buf + off);
                uint16_t rdlen = read_be16(rx_buf + off + 8);
                off += 10;
                if (off + rdlen > pkt_len) break;
                size_t rdata_off = off;
                off += rdlen;

                std::string rr_norm = to_lower(strip_trailing_dot(rr_name));
                if (rtype == QTYPE_PTR && rr_norm == service_norm) {
                    size_t ptr_off = rdata_off;
                    std::string target_inst;
                    if (decode_dns_name(rx_buf, pkt_len, ptr_off, target_inst)) {
                        std::string clean = strip_trailing_dot(target_inst);
                        std::string key = to_lower(clean);
                        auto& draft = services[key];
                        draft.instance_full = clean;
                        if (!sender_ip.empty()) inst_sender_ip[key] = sender_ip;
                        if (!draft.has_srv) {
                            followup.emplace_back(clean, QTYPE_ANY);
                        }
                    }
                } else if (rtype == QTYPE_SRV && rdlen >= 6) {
                    uint16_t port = read_be16(rx_buf + rdata_off + 4);
                    size_t host_off = rdata_off + 6;
                    std::string target_host;
                    if (decode_dns_name(rx_buf, pkt_len, host_off, target_host)) {
                        // Only track SRV if it belongs to _opensidecar._tcp
                        if (rr_norm.find(service_norm) != std::string::npos) {
                            auto& draft = services[rr_norm];
                            if (draft.instance_full.empty()) draft.instance_full = strip_trailing_dot(rr_name);
                            draft.port = port;
                            draft.srv_host = strip_trailing_dot(target_host);
                            draft.has_srv = true;
                            if (!sender_ip.empty()) inst_sender_ip[rr_norm] = sender_ip;
                            if (host_ipv4.find(to_lower(draft.srv_host)) == host_ipv4.end()) {
                                followup.emplace_back(draft.srv_host, QTYPE_A);
                            }
                        }
                    }
                } else if (rtype == QTYPE_TXT) {
                    if (rr_norm.find(service_norm) != std::string::npos) {
                        auto& draft = services[rr_norm];
                        if (draft.instance_full.empty()) draft.instance_full = strip_trailing_dot(rr_name);
                        size_t p = rdata_off;
                        while (p < rdata_off + rdlen) {
                            uint8_t slen = rx_buf[p++];
                            if (p + slen > rdata_off + rdlen) break;
                            std::string kv(reinterpret_cast<const char*>(rx_buf + p), slen);
                            p += slen;
                            auto eq = kv.find('=');
                            if (eq != std::string::npos) {
                                draft.txt[kv.substr(0, eq)] = kv.substr(eq + 1);
                            }
                        }
                    }
                } else if (rtype == QTYPE_A && rdlen == 4) {
                    char ip4[INET_ADDRSTRLEN] = {};
                    inet_ntop(AF_INET, rx_buf + rdata_off, ip4, sizeof(ip4));
                    host_ipv4[rr_norm] = ip4;
                } else if (rtype == QTYPE_AAAA && rdlen == 16) {
                    char ip6[INET6_ADDRSTRLEN] = {};
                    inet_ntop(AF_INET6, rx_buf + rdata_off, ip6, sizeof(ip6));
                    host_ipv6[rr_norm] = ip6;
                }
            }

            if (!followup.empty()) {
                send_queries(followup);
            }
        }
    }

    for (SOCKET s : socks) {
        closesocket(s);
    }

    std::vector<DiscoveredReceiver> result;
    std::set<std::string> dedup;
    const std::string suffix = "." + service_norm;

    for (const auto& [key, svc] : services) {
        std::string host_key = to_lower(svc.srv_host);
        std::string addr;
        if (auto it4 = host_ipv4.find(host_key); it4 != host_ipv4.end()) {
            addr = it4->second;
        } else if (auto it_sender = inst_sender_ip.find(key); it_sender != inst_sender_ip.end()) {
            addr = it_sender->second;
        } else if (auto it6 = host_ipv6.find(host_key); it6 != host_ipv6.end()) {
            addr = it6->second;
        }
        if (addr.empty()) continue;

        DiscoveredReceiver rec;
        rec.name = svc.instance_full;
        if (rec.name.size() > suffix.size() &&
            to_lower(rec.name.substr(rec.name.size() - suffix.size())) == suffix) {
            rec.name.resize(rec.name.size() - suffix.size());
        }
        rec.host = svc.srv_host.empty() ? (rec.name + ".local") : svc.srv_host;
        rec.address = addr;
        rec.port = svc.has_srv ? svc.port : DEFAULT_RECEIVER_PORT;
        if (auto it_id = svc.txt.find("id"); it_id != svc.txt.end()) {
            rec.identifier = it_id->second;
        }

        std::string uniq = rec.address + ":" + std::to_string(rec.port) + "#" + rec.identifier;
        if (dedup.insert(uniq).second) {
            result.push_back(std::move(rec));
        }
    }

    std::sort(result.begin(), result.end(), [](const DiscoveredReceiver& a, const DiscoveredReceiver& b) {
        return to_lower(a.name) < to_lower(b.name);
    });
    return result;
}

} // namespace pb::mdns
