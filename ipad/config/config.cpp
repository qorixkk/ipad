#include "config.hpp"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>

namespace pb::config {

namespace {

std::filesystem::path known_folder(int csidl, const wchar_t* env_fallback) {
    wchar_t buf[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, csidl, nullptr, SHGFP_TYPE_CURRENT, buf)) && buf[0]) {
        return std::filesystem::path(buf);
    }
    const wchar_t* env = _wgetenv(env_fallback);
    if (env && *env) return std::filesystem::path(env);
    return std::filesystem::temp_directory_path();
}

bool parse_wh(const std::string& s, int& w, int& h) {
    auto x = s.find('x');
    if (x == std::string::npos) x = s.find('X');
    if (x == std::string::npos || x == 0 || x + 1 >= s.size()) return false;
    std::string sw = s.substr(0, x);
    std::string sh = s.substr(x + 1);
    if (!std::all_of(sw.begin(), sw.end(), ::isdigit)) return false;
    if (!std::all_of(sh.begin(), sh.end(), ::isdigit)) return false;
    w = std::atoi(sw.c_str());
    h = std::atoi(sh.c_str());
    return true;
}

} // namespace

bool VideoOptions::validate(std::string* err) const {
    if (resolution != "native") {
        int w = 0, h = 0;
        if (!parse_wh(resolution, w, h)) {
            if (err) *err = "分辨率请填写 native 或 宽x高（例如 1920x1440）。";
            return false;
        }
        if (!(320 <= h && h <= w && w <= 3840 && (w % 8 == 0) && (h % 2 == 0))) {
            if (err) *err = "自定义分辨率按横屏填写：320 <= 高 <= 宽 <= 3840，宽为 8 的倍数，高为偶数。";
            return false;
        }
    }
    if (fps < 15 || fps > 120) {
        if (err) *err = "目标帧率须在 15 ~ 120 FPS 之间。";
        return false;
    }
    if (force_120 && fps != 120) {
        if (err) *err = "强制发送模式仅适用于 120 FPS。";
        return false;
    }
    if (bitrate_mbps < 0 || bitrate_mbps > 50) {
        if (err) *err = "码率须为 0（自动）或 1 ~ 50 Mbps。";
        return false;
    }
    return true;
}

std::optional<std::pair<int, int>> VideoOptions::custom_size() const {
    if (resolution == "native") return std::nullopt;
    int w = 0, h = 0;
    if (!parse_wh(resolution, w, h)) return std::nullopt;
    return std::make_pair(w, h);
}

int VideoOptions::effective_bitrate_kbps(transport::Mode active_link) const {
    if (bitrate_mbps > 0) return bitrate_mbps * 1000;
    return (active_link == transport::Mode::Wifi) ? 10000 : 24000;
}

json::Value VideoOptions::to_json() const {
    return json::Value::object({
        {"resolution", resolution},
        {"fps", fps},
        {"force_120", force_120},
        {"bitrate_mbps", bitrate_mbps}
    });
}

VideoOptions VideoOptions::from_json(const json::Value& v) {
    VideoOptions opt;
    if (!v.is_object()) return opt;
    if (v.get("resolution").is_string()) opt.resolution = v.get("resolution").as_string();
    if (v.get("fps").is_int()) {
        const auto saved_fps = v.get("fps").as_int();
        opt.fps = static_cast<int>(std::clamp<int64_t>(saved_fps, 15, 120));
        opt.force_120 = saved_fps == 120 && v.get("force_120").as_bool();
    }
    if (v.get("bitrate_mbps").is_int()) opt.bitrate_mbps = std::clamp(static_cast<int>(v.get("bitrate_mbps").as_int()), 0, 50);
    if (!opt.validate(nullptr)) opt.resolution = "native";
    return opt;
}

json::Value AppSettings::to_json() const {
    return json::Value::object({
        {"transport", transport::mode_to_string(transport_mode)},
        {"wifi_address", wifi_address},
        {"last_wifi_endpoint", last_wifi_endpoint},
        {"display_mode", display_mode},
        {"monitor", monitor},
        {"display_position", display_position},
        {"sync_wallpaper", sync_wallpaper},
        {"receiver_id", receiver_id},
        {"video", video.to_json()}
    });
}

AppSettings AppSettings::from_json(const json::Value& v) {
    AppSettings s;
    if (!v.is_object()) return s;
    if (v.get("transport").is_string()) s.transport_mode = transport::mode_from_string(v.get("transport").as_string());
    if (v.get("wifi_address").is_string()) s.wifi_address = v.get("wifi_address").as_string();
    if (v.get("last_wifi_endpoint").is_string()) s.last_wifi_endpoint = v.get("last_wifi_endpoint").as_string();
    if (v.get("display_mode").is_string()) {
        std::string dm = v.get("display_mode").as_string();
        if (dm == "mirror" || dm == "extend") s.display_mode = dm;
    }
    if (v.get("monitor").is_string()) s.monitor = v.get("monitor").as_string();
    if (v.get("display_position").is_string()) {
        std::string dp = v.get("display_position").as_string();
        if (dp == "left" || dp == "right") s.display_position = dp;
    }
    s.sync_wallpaper = v.get("sync_wallpaper").as_bool(s.sync_wallpaper);
    if (v.get("receiver_id").is_string()) s.receiver_id = v.get("receiver_id").as_string();
    if (v.contains("video")) s.video = VideoOptions::from_json(v.get("video"));
    return s;
}

std::filesystem::path appdata_dir() {
    return known_folder(CSIDL_APPDATA, L"APPDATA") / L"PadBridgeCpp";
}

std::filesystem::path local_appdata_dir() {
    return known_folder(CSIDL_LOCAL_APPDATA, L"LOCALAPPDATA") / L"PadBridgeCpp";
}

std::filesystem::path runtime_dir() {
    return local_appdata_dir() / L"runtime";
}

std::filesystem::path settings_path() {
    return appdata_dir() / L"connection.json";
}

std::filesystem::path state_path() {
    return runtime_dir() / L"state.json";
}

std::filesystem::path log_path() {
    return local_appdata_dir() / L"padbridge.log";
}

bool write_json_atomic(const std::filesystem::path& path, const json::Value& val) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    auto tmp = path;
    tmp += L".tmp." + std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) return false;
        std::string text = val.dump(true) + "\n";
        ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
        ofs.flush();
        if (!ofs) return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

json::Value read_json_file(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return json::Value::object();
    std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    json::Value v;
    if (!json::parse(content, v, nullptr) || !v.is_object()) {
        return json::Value::object();
    }
    return v;
}

AppSettings load_settings() {
    return AppSettings::from_json(read_json_file(settings_path()));
}

bool save_settings(const AppSettings& s) {
    return write_json_atomic(settings_path(), s.to_json());
}

LayoutHistory::LayoutHistory(std::filesystem::path path)
    : path_(std::move(path)),
      prev_(path_.empty() ? json::Value::object() : read_json_file(path_)) {}

bool LayoutHistory::needs_reset(const std::string& receiver_id, std::pair<int, int> size) const {
    if (receiver_id.empty()) return false;
    if (prev_.get("receiver_id").as_string() != receiver_id) return false;
    const auto& old = prev_.get("size");
    if (!old.is_array() || old.as_array().size() != 2) return false;
    int64_t ow = old.as_array()[0].as_int(0);
    int64_t oh = old.as_array()[1].as_int(0);
    if (ow < 2 || oh < 2) return false;
    int64_t left = ow * size.second;
    int64_t right = oh * size.first;
    int64_t diff = std::abs(left - right);
    return diff > static_cast<int64_t>(std::max(left, right) * 0.01);
}

void LayoutHistory::remember(const std::string& receiver_id, std::pair<int, int> size) {
    if (receiver_id.empty()) return;
    json::Value rec = json::Value::object({
        {"receiver_id", receiver_id},
        {"size", json::Value::array({size.first, size.second})}
    });
    if (rec.dump() != prev_.dump()) {
        if (!path_.empty()) write_json_atomic(path_, rec);
        prev_ = std::move(rec);
    }
}

} // namespace pb::config
