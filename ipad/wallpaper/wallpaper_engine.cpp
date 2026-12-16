#include "wallpaper_engine.hpp"
#include "win_text.hpp"

#include <windows.h>
#include <softpub.h>
#include <tlhelp32.h>
#include <wintrust.h>

#include <algorithm>
#include <fstream>
#include <memory>

namespace pb::wallpaper::engine {
namespace {

namespace fs = std::filesystem;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

fs::path running_engine() {
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return {};
    HANDLE raw = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (raw == INVALID_HANDLE_VALUE) return {};
    Handle snapshot(raw, CloseHandle);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Process32FirstW(raw, &entry); ok; ok = Process32NextW(raw, &entry)) {
        if (_wcsicmp(entry.szExeFile, L"wallpaper64.exe") && _wcsicmp(entry.szExeFile, L"wallpaper32.exe")) continue;
        DWORD other = 0;
        if (!ProcessIdToSessionId(entry.th32ProcessID, &other) || other != session) continue;
        Handle proc(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID), CloseHandle);
        wchar_t path[32768];
        DWORD len = static_cast<DWORD>(std::size(path));
        if (proc && QueryFullProcessImageNameW(proc.get(), 0, path, &len)) return fs::path(path);
    }
    return {};
}

// Never execute a program merely because its process name matched. Use the
// local trust cache only; wallpaper sync must not require network access.
bool trusted_engine(const fs::path& exe) {
    WINTRUST_FILE_INFO file{};
    file.cbStruct = sizeof(file);
    file.pcwszFilePath = exe.c_str();
    WINTRUST_DATA trust{};
    trust.cbStruct = sizeof(trust);
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_NONE;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.pFile = &file;
    trust.dwStateAction = WTD_STATEACTION_VERIFY;
    trust.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    bool valid = false;
    if (WinVerifyTrust(nullptr, &action, &trust) == ERROR_SUCCESS) {
        auto* data = WTHelperProvDataFromStateData(trust.hWVTStateData);
        auto* signer = data ? WTHelperGetProvSignerFromChain(data, 0, FALSE, 0) : nullptr;
        if (signer && signer->csCertChain) {
            wchar_t name[256]{};
            CertGetNameStringW(signer->pasCertChain[0].pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0,
                               nullptr, name, static_cast<DWORD>(std::size(name)));
            valid = _wcsicmp(name, L"Skutta Software GmbH") == 0;
        }
    }
    trust.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &action, &trust);
    return valid;
}

struct Layout {
    bool cloned = false;
    std::optional<Selection> selection;
};

Layout read_layout(const fs::path& exe, const Monitors& monitors) {
    wchar_t username[257]{};
    DWORD size = static_cast<DWORD>(std::size(username));
    if (!GetUserNameW(username, &size)) return {};
    std::ifstream in(exe.parent_path() / L"config.json", std::ios::binary | std::ios::ate);
    auto length = in.tellg();
    if (length <= 0 || length > 8 * 1024 * 1024) return {};
    std::string text(static_cast<size_t>(length), '\0');
    if (!in.seekg(0).read(text.data(), length)) return {};
    auto root = json::parse_or_null(text);
    for (auto& [key, profile] : root.as_object()) {
        if (_wcsicmp(win::utf8_to_wide(key).c_str(), username) != 0) continue;
        const auto& general = profile.get("general");
        return {uses_clone(general), select(general, monitors)};
    }
    return {};
}

bool supported(const fs::path& path) {
    if (!path.is_absolute() || path.root_name().native().size() != 2 ||
        path.native().find_first_of(L"\"\r\n") != std::wstring::npos || path.native().find(L'\0') != std::wstring::npos) return false;
    // Don't load application wallpapers, arbitrary projects or executables.
    for (auto ext : {L".pkg", L".mp4", L".webm", L".avi", L".mkv", L".gif", L".png", L".jpg", L".jpeg"}) {
        if (_wcsicmp(path.extension().c_str(), ext) == 0) return true;
    }
    return false;
}

bool send(const fs::path& exe, int slot, const fs::path& file) {
    if (slot < 0) return false;
    std::error_code ec;
    if (!file.empty() && (!supported(file) || !fs::is_regular_file(file, ec))) return false;
    // Do not start a user-installed program with an elevated PadBridge token.
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
    Handle token(raw, CloseHandle);
    TOKEN_ELEVATION elevation{};
    DWORD bytes = 0;
    if (!GetTokenInformation(raw, TokenElevation, &elevation, sizeof(elevation), &bytes) || elevation.TokenIsElevated ||
        !trusted_engine(exe) || running_engine() != exe) return false;

    // -location is the managed key in selectedwallpapers, not an enumeration index.
    std::wstring cmd = L"\"" + exe.wstring() + L"\" -control ";
    cmd += file.empty() ? L"closeWallpaper" : L"openWallpaper -file \"" + file.wstring() + L"\"";
    cmd += L" -location Monitor" + std::to_wstring(slot);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, exe.parent_path().c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    Handle child(pi.hProcess, CloseHandle);
    DWORD code = 0;
    return WaitForSingleObject(child.get(), 1000) == WAIT_OBJECT_0 && GetExitCodeProcess(child.get(), &code) && code == 0;
}

} // namespace

bool uses_clone(const json::Value& general) {
    const auto& layout = general.get("wallpaperconfig").get("layout");
    return layout.is_int() && layout.as_int() == 2;
}

std::optional<Selection> select(const json::Value& general, const Monitors& monitors) {
    const auto& user = general.get("user");
    const auto& config = general.get("wallpaperconfig");
    if (user.get("monitordetection").as_string() != "managed" || !config.get("layout").is_int() ||
        config.get("layout").as_int() != 0) return {};
    auto slot_for = [&](const std::wstring& id) -> int {
        if (id.empty()) return -1;
        for (auto& [path, entry] : user.get("monitormap").as_object()) {
            auto name = win::utf8_to_wide(path);
            std::replace(name.begin(), name.end(), L'/', L'\\');
            if (_wcsicmp(name.c_str(), id.c_str()) != 0) continue;
            const auto& location = entry.get("location");
            if (location.is_int() && location.as_int() >= 0 && location.as_int() < 256) return static_cast<int>(location.as_int());
        }
        return -1;
    };
    int primary = slot_for(monitors.primary);
    int target = slot_for(monitors.target);
    if (primary < 0 || target < 0 || primary == target) return {};
    // Inactive displays can share a historical slot. Active ones must not.
    for (const auto& id : monitors.others) {
        int slot = slot_for(id);
        if (slot < 0 || slot == target || slot == primary) return {};
    }
    const auto& selected = config.get("selectedwallpapers");
    const auto& source = selected.get("Monitor" + std::to_string(primary));
    const auto& dest = selected.get("Monitor" + std::to_string(target));
    if (source.contains("playlist") || dest.contains("playlist")) return {};
    fs::path file = win::utf8_to_wide(source.get("file").as_string());
    fs::path current = win::utf8_to_wide(dest.get("file").as_string());
    if (!supported(file) || (!dest.is_null() && !supported(current))) return {};
    return Selection{target, file.make_preferred(), current.make_preferred()};
}

const char* Session::update(const Monitors& monitors) {
    auto exe = running_engine();
    if (exe.empty()) return nullptr;
    auto [cloned, next] = read_layout(exe, monitors);
    if (cloned) {
        // One playback clock already drives both outputs. Leave both wallpapers alone,
        // including when the user switched to clone mode during this session.
        applied_.reset();
        retry_at_ = {};
        return "Wallpaper Engine 正在克隆同一壁纸";
    }
    if (!next) return nullptr;
    if (next->current == next->source) {
        retry_at_ = {};
        return "已跟随 Wallpaper Engine 主屏壁纸";
    }
    if (applied_ && exe == executable_ && applied_->slot == next->slot) {
        // The CLI can exit before the engine updates config.json. Do not restart
        // the animation on every poll or overwrite a manual change on disconnect.
        if (applied_->source == next->source && std::chrono::steady_clock::now() < retry_at_) {
            return "已请求 Wallpaper Engine 同步，等待确认";
        }
        if (next->current == applied_->source) next->current = applied_->current;
    }
    if (!send(exe, next->slot, next->source)) return "同步失败，请检查壁纸文件并用普通权限运行";
    executable_ = exe;
    applied_ = next;
    retry_at_ = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    return "已请求 Wallpaper Engine 同步，等待确认";
}

void Session::restore(const Monitors& monitors) {
    if (!applied_ || running_engine() != executable_) return;
    auto now = read_layout(executable_, monitors).selection;
    if (now && now->slot == applied_->slot && now->current == applied_->source) {
        send(executable_, applied_->slot, applied_->current);
    }
}

} // namespace pb::wallpaper::engine
