#pragma once

#include <winsock2.h>
#include <cstdint>
#include <string>
#include <vector>

namespace pb::usbmux {

constexpr const char* DEFAULT_HOST = "127.0.0.1";
constexpr uint16_t DEFAULT_PORT = 27015;

struct UsbDevice {
    int64_t device_id = 0;
    std::string serial_number;
    int64_t product_id = 0;
};

// Check if Apple Mobile Device (usbmuxd) TCP service is reachable on 127.0.0.1:27015.
bool service_reachable(const std::string& host = DEFAULT_HOST, uint16_t mux_port = DEFAULT_PORT, int timeout_ms = 800);

// List currently attached USB iOS/iPadOS devices (ignores Wi-Fi paired iTunes entries).
bool list_devices(std::vector<UsbDevice>& out_devices,
                  std::string* err = nullptr,
                  const std::string& host = DEFAULT_HOST,
                  uint16_t mux_port = DEFAULT_PORT,
                  int timeout_ms = 2500);

// Open a raw TCP tunnel through usbmuxd to `device_port` (e.g., 9000) on `device_id`.
// Returns INVALID_SOCKET on failure.
SOCKET connect_device(int64_t device_id,
                      uint16_t device_port = 9000,
                      std::string* err = nullptr,
                      const std::string& host = DEFAULT_HOST,
                      uint16_t mux_port = DEFAULT_PORT,
                      int timeout_ms = 2500);

} // namespace pb::usbmux
