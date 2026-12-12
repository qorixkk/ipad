#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pb::mdns {

constexpr const char* OPENDISPLAY_SERVICE = "_opensidecar._tcp.local.";
constexpr uint16_t DEFAULT_RECEIVER_PORT = 9000;

struct DiscoveredReceiver {
    std::string name;        // Friendly instance name (e.g., "iPad")
    std::string host;        // Target hostname (e.g., "iPad.local")
    std::string address;     // Unicast IPv4 (preferred) or IPv6
    uint16_t port = DEFAULT_RECEIVER_PORT;
    std::string identifier;  // TXT record "id" value

    std::string endpoint() const {
        if (address.find(':') != std::string::npos) {
            return "[" + address + "]:" + std::to_string(port);
        }
        return address + ":" + std::to_string(port);
    }
};

// Discover OpenDisplay receivers (_opensidecar._tcp.local.) over LAN mDNS multicast
// across all active IPv4 interfaces. Zero external service/library dependencies.
std::vector<DiscoveredReceiver> discover(int timeout_ms = 2500);

} // namespace pb::mdns
