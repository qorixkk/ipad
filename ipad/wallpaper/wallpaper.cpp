#include "wallpaper.hpp"
#include "wallpaper_engine.hpp"
#include "win_text.hpp"

#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace pb::wallpaper {
namespace {

using ShellString = std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)>;

// GetMonitorDevicePathAt also reports disconnected monitors. Re-check the
// active desktop each time, including before restoring a Wallpaper Engine slot.
Monitors active_monitors(IDesktopWallpaper& desktop, const std::wstring& target) {
    UINT count = 0;
    if (target.empty() || FAILED(desktop.GetMonitorDevicePathCount(&count))) return {};
    Monitors result;
    for (UINT i = 0; i < count; ++i) {
        PWSTR raw = nullptr;
        HRESULT hr = desktop.GetMonitorDevicePathAt(i, &raw);
        ShellString id(raw, CoTaskMemFree);
        RECT rect{};
        if (FAILED(hr) || !id || !*id || desktop.GetMonitorRECT(id.get(), &rect) != S_OK || IsRectEmpty(&rect)) continue;
        bool primary = rect.left == 0 && rect.top == 0;
        if (_wcsicmp(target.c_str(), id.get()) == 0) {
            if (primary) return {};
            result.target = id.get();
        } else if (primary) {
            if (!result.primary.empty()) return {};
            result.primary = id.get();
        } else {
            result.others.emplace_back(id.get());
        }
    }
    return result;
}

const char* sync_picture(IDesktopWallpaper& desktop, const Monitors& monitors) {
    DESKTOP_SLIDESHOW_STATE state{};
    DESKTOP_WALLPAPER_POSITION position{};
    if (FAILED(desktop.GetStatus(&state)) || (state & (DSS_SLIDESHOW | DSS_DISABLED_BY_REMOTE_SESSION)) ||
        FAILED(desktop.GetPosition(&position)) || position == DWPOS_SPAN) {
        return "保留 Windows 当前背景模式";
    }
    auto get = [&](const std::wstring& id) {
        PWSTR raw = nullptr;
        HRESULT hr = desktop.GetWallpaper(id.c_str(), &raw);
        ShellString file(raw, CoTaskMemFree);
        if (FAILED(hr)) file.reset();
        return file;
    };
    auto source = get(monitors.primary);
    auto current = get(monitors.target);
    if (!source || !*source) return "主屏没有可同步的静态图片";
    if (!current) return "等待 Windows 识别副屏壁纸…";
    if (_wcsicmp(source.get(), current.get()) != 0) {
        // A null monitor ID would change every display. Never use a global fallback.
        if (GetFileAttributesW(source.get()) == INVALID_FILE_ATTRIBUTES ||
            FAILED(desktop.SetWallpaper(monitors.target.c_str(), source.get()))) {
            return "无法应用 Windows 壁纸，将自动重试";
        }
    }
    return "已跟随 Windows 主屏图片";
}

void run(std::stop_token stop, const std::wstring& target, std::atomic<const char*>& status) {
    std::mutex mu;
    std::condition_variable_any wake;
    engine::Session engine;
    auto refresh = [&](bool restore) {
        Microsoft::WRL::ComPtr<IDesktopWallpaper> desktop;
        if (FAILED(CoCreateInstance(__uuidof(DesktopWallpaper), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(desktop.GetAddressOf())))) return "Windows 壁纸服务不可用";
        auto monitors = active_monitors(*desktop.Get(), target);
        if (monitors.target.empty() || monitors.primary.empty()) return "等待识别虚拟副屏…";
        if (restore) {
            engine.restore(monitors);
            return "";
        }
        if (const char* message = engine.update(monitors)) return message;
        return sync_picture(*desktop.Get(), monitors);
    };
    while (!stop.stop_requested()) {
        status.store(refresh(false));
        std::unique_lock lock(mu);
        wake.wait_for(lock, stop, std::chrono::seconds(3), [] { return false; });
    }
    refresh(true);
}

} // namespace

void Sync::follow(const std::string& owned_device_path) {
    if (owned_device_path == target_) return;
    worker_ = {}; // Stop the previous watcher before switching outputs.
    target_ = owned_device_path;
    status_.store(owned_device_path.empty() ? "" : "正在读取主屏壁纸…");
    if (target_.empty()) return;
    try {
        worker_ = std::jthread([this](std::stop_token stop) {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (FAILED(hr)) {
                status_.store("Windows 壁纸服务不可用");
                return;
            }
            try {
                run(stop, win::utf8_to_wide(target_), status_);
            } catch (const std::exception&) {
                status_.store("无法同步壁纸，不影响串流");
            }
            CoUninitialize();
        });
    } catch (const std::system_error&) {
        status_.store("无法启动壁纸同步，不影响串流");
    }
}

} // namespace pb::wallpaper
