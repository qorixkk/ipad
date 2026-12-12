#pragma once

#include "json.hpp"
#include "transport.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <utility>

namespace pb::config {

struct VideoOptions {
    std::string resolution = "native"; // "native" or "WxH" (width multiple of 8, height even, 320..3840)
    int fps = 60;                      // 15..120
    int bitrate_mbps = 0;              // 0 = auto (USB 24 Mbps, Wi-Fi 10 Mbps), or 1..50
    bool force_120 = false;            // Explicit sender override, distinct from negotiated 120 FPS.

    bool validate(std::string* err = nullptr) const;
    std::optional<std::pair<int, int>> custom_size() const;
    int effective_bitrate_kbps(transport::Mode active_link) const;

    json::Value to_json() const;
    static VideoOptions from_json(const json::Value& v);
};

struct AppSettings {
    transport::Mode transport_mode = transport::Mode::Auto; // auto (USB+Wi-Fi), usb, wifi
    std::string wifi_address;                               // e.g. "192.168.1.20" or "192.168.1.20:9000" or ""
    std::string last_wifi_endpoint;                         // Cached resolved IP:port for fast dual-channel failover
    std::string display_mode = "extend";                    // "mirror" or "extend"
    std::string monitor = "auto";                           // "auto" or "\\.\DISPLAY2"
    std::string display_position = "right";                 // "right" or "left"
    bool sync_wallpaper = true;                            // Only for the virtual output owned by PadBridge
    std::string receiver_id;                                // Optional bound receiver ID
    VideoOptions video;

    bool auto_extend() const {
        return display_mode == "extend" && (monitor.empty() || monitor == "auto");
    }

    json::Value to_json() const;
    static AppSettings from_json(const json::Value& v);
};

std::filesystem::path appdata_dir();       // %APPDATA%\PadBridgeCpp
std::filesystem::path local_appdata_dir(); // %LOCALAPPDATA%\PadBridgeCpp
std::filesystem::path runtime_dir();       // %LOCALAPPDATA%\PadBridgeCpp\runtime
std::filesystem::path settings_path();     // %APPDATA%\PadBridgeCpp\connection.json
std::filesystem::path state_path();        // %LOCALAPPDATA%\PadBridgeCpp\runtime\state.json
std::filesystem::path log_path();          // %LOCALAPPDATA%\PadBridgeCpp\padbridge.log

bool write_json_atomic(const std::filesystem::path& path, const json::Value& val);
json::Value read_json_file(const std::filesystem::path& path);

AppSettings load_settings();
bool save_settings(const AppSettings& s);

// Tracks last decoded stream aspect ratio per receiver_id to trigger single connection reset
// on legacy iOS OpenDisplay views when switching between 16:9 mirror and 4:3 native extend.
class LayoutHistory {
public:
    // An empty path keeps loopback tests isolated from the real receiver.
    explicit LayoutHistory(std::filesystem::path path = runtime_dir() / L"receiver-layout.json");
    bool needs_reset(const std::string& receiver_id, std::pair<int, int> size) const;
    void remember(const std::string& receiver_id, std::pair<int, int> size);

private:
    std::filesystem::path path_;
    json::Value prev_;
};

} // namespace pb::config
