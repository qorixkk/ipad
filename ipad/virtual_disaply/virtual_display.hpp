#pragma once

#include "capture.hpp"

#include <string>
#include <utility>

namespace pb::vdd {

struct DriverStatus {
    bool pnp_installed = false;       // Root\MttVDD PnP device exists
    bool device_disabled = false;     // Currently parked / disabled
    bool task_ready = false;          // Both control tasks and their helper were checked.
    bool is_admin = false;
    std::string instance_id;
    std::string task_error;
};

DriverStatus query_status();

bool is_available(std::string* err = nullptr);

// Recover and park any orphaned virtual display recorded by a previous crashed session.
void recover_orphan();

// Install or repair Virtual-Display-Driver 25.7.23 (Root\MttVDD) + scheduled tasks.
// Must run as Administrator (UI can re-invoke PadBridge.exe install-display-driver via ShellExecute "runas").
bool install_or_repair_driver(bool interactive, std::string* err = nullptr);

// Manages one owned Virtual Display Driver output for an active streaming session.
class VirtualDisplaySession {
public:
    explicit VirtualDisplaySession(std::string position = "right");
    ~VirtualDisplaySession();

    void set_position(const std::string& pos) { position_ = (pos == "left") ? "left" : "right"; }

    // Enables Root\MttVDD if needed, configures independent extended desktop at `wanted` size & `refresh_hz`,
    // aligns it on Left or Right of the desktop without modifying physical monitors, and returns its MonitorInfo.
    bool attach(std::pair<int, int> wanted, int refresh_hz, capture::MonitorInfo& out_mon, std::string* err = nullptr);

    // The CCD device path is stable across moves. Never customize a borrowed output.
    const std::string& owned_monitor_path() const { return owned_monitor_path_; }

    // Detaches from Windows desktop topology and disables the PnP device so no ghost display remains.
    void close();

private:
    std::string position_ = "right";
    bool attached_ = false;
    bool borrowed_ = false;
    std::string monitor_name_;
    std::string owned_monitor_path_;
    std::pair<int, int> last_wanted_{0, 0};
    int last_refresh_ = 0;
    bool has_placed_pos_ = false;
    std::pair<int, int> placed_pos_{0, 0};
};

} // namespace pb::vdd
