#pragma once

#include "json.hpp"

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace pb::wallpaper {

struct Monitors {
    std::wstring primary;
    std::wstring target;
    std::vector<std::wstring> others;
};

namespace engine {

// Wallpaper Engine's managed MonitorN slots are NOT Windows DISPLAY numbers.
struct Selection {
    int slot;
    std::filesystem::path source;
    std::filesystem::path current;
};

bool uses_clone(const json::Value& general);
std::optional<Selection> select(const json::Value& general, const Monitors& monitors);

class Session {
public:
    // nullptr: no applicable Wallpaper Engine selection; try Windows instead.
    const char* update(const Monitors& monitors);
    void restore(const Monitors& monitors);

private:
    std::filesystem::path executable_;
    std::optional<Selection> applied_; // current holds the wallpaper to restore
    std::chrono::steady_clock::time_point retry_at_{};
};

} // namespace engine
} // namespace pb::wallpaper
