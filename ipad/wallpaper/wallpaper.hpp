#pragma once

#include <atomic>
#include <string>
#include <thread>

namespace pb::wallpaper {

// Scoped to a connected session. No work for mirrors, borrowed or named displays.
class Sync {
public:
    void follow(const std::string& owned_device_path);
    const char* status() const { return status_.load(); }

private:
    std::string target_;
    std::atomic<const char*> status_{""}; // String literals only
    std::jthread worker_; // Stops and joins before the monitor lease is released.
};

} // namespace pb::wallpaper
