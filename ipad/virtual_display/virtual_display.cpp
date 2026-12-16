#include "virtual_display.hpp"
#include "config.hpp"
#include "display_tasks.hpp"
#include "win_text.hpp"

#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <newdev.h>
#include <shellapi.h>
#include <taskschd.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <thread>
#include <vector>

namespace pb::vdd {

namespace {

using pb::win::wide_to_utf8;
using pb::win::utf8_to_wide;

constexpr const wchar_t* kHardwareId = L"Root\\MttVDD";
// Display class GUID: {4d36e968-e325-11ce-bfc1-08002be10318}
const GUID kGuidDevClassDisplay =
    {0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};

std::string to_upper(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return s;
}

std::wstring escape_ps_single_quoted(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (wchar_t ch : text) {
        if (ch == L'\'') out += L"''";
        else out.push_back(ch);
    }
    return out;
}

std::filesystem::path install_dir() {
    const wchar_t* pd = _wgetenv(L"ProgramData");
    std::filesystem::path base = (pd && *pd) ? std::filesystem::path(pd) : std::filesystem::path(L"C:\\ProgramData");
    return base / L"PadBridge" / L"VirtualDisplayDriver";
}

std::filesystem::path control_dir() {
    const wchar_t* pf = _wgetenv(L"ProgramFiles");
    std::filesystem::path base = (pf && *pf) ? std::filesystem::path(pf) : std::filesystem::path(L"C:\\Program Files");
    return base / L"PadBridge" / L"DisplayControl";
}

std::filesystem::path lease_path() {
    return config::runtime_dir() / L"virtual-display.json";
}

bool check_is_admin() {
    BOOL admin = FALSE;
    PSID group = nullptr;
    SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
    if (AllocateAndInitializeSid(&nt_auth, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                                 0, 0, 0, 0, 0, 0, &group)) {
        CheckTokenMembership(nullptr, group, &admin);
        FreeSid(group);
    }
    return admin == TRUE;
}

struct PnpVddDevice {
    std::string instance_id;
    bool disabled = false;
};

std::vector<PnpVddDevice> find_vdd_pnp_devices() {
    std::vector<PnpVddDevice> out;
    HDEVINFO hinfo = SetupDiGetClassDevsW(&kGuidDevClassDisplay, nullptr, nullptr, DIGCF_PRESENT);
    // Note: disabled devices are NOT in DIGCF_PRESENT! Omit DIGCF_PRESENT to find parked Root\MttVDD devices too!
    if (hinfo != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(hinfo);
    hinfo = SetupDiGetClassDevsW(&kGuidDevClassDisplay, nullptr, nullptr, 0);
    if (hinfo == INVALID_HANDLE_VALUE) return out;

    for (DWORD i = 0; i < 256; ++i) {
        SP_DEVINFO_DATA dev{};
        dev.cbSize = sizeof(dev);
        if (!SetupDiEnumDeviceInfo(hinfo, i, &dev)) {
            if (GetLastError() == ERROR_NO_MORE_ITEMS) break;
            continue;
        }
        wchar_t hwids[2048] = {};
        if (!SetupDiGetDeviceRegistryPropertyW(hinfo, &dev, SPDRP_HARDWAREID, nullptr,
                                               reinterpret_cast<PBYTE>(hwids), sizeof(hwids), nullptr)) {
            continue;
        }
        bool match = false;
        for (const wchar_t* p = hwids; *p; p += wcslen(p) + 1) {
            if (_wcsicmp(p, kHardwareId) == 0) {
                match = true;
                break;
            }
        }
        if (!match) continue;

        wchar_t inst[512] = {};
        if (!SetupDiGetDeviceInstanceIdW(hinfo, &dev, inst, 512, nullptr)) continue;

        ULONG status = 0, problem = 0;
        if (CM_Get_DevNode_Status(&status, &problem, dev.DevInst, 0) != CR_SUCCESS) {
            // Phantom / uninstalled node without devnode status
            continue;
        }
        PnpVddDevice item;
        item.instance_id = wide_to_utf8(inst);
        item.disabled = (problem == CM_PROB_DISABLED); // 22
        out.push_back(std::move(item));
    }

    SetupDiDestroyDeviceInfoList(hinfo);
    return out;
}

// Checking the two files alone cannot tell whether Windows can actually
// launch them. Read back both registered actions without starting a task.
std::string check_control_tasks(const std::string& instance_id) {
    const auto dir = control_dir();
    const auto script = dir / L"display_control.ps1";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(script, ec)) return "缺少副屏控制脚本。";
    const auto device = config::read_json_file(dir / L"device.json");
    if (_stricmp(device.get("instance_id").as_string().c_str(), instance_id.c_str()) != 0) {
        return "副屏控制配置与设备不匹配。";
    }

    struct Apartment {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        ~Apartment() { if (SUCCEEDED(hr)) CoUninitialize(); }
    } com;
    if (FAILED(com.hr) && com.hr != RPC_E_CHANGED_MODE) return "无法初始化任务计划程序。";
    using Microsoft::WRL::ComPtr;
    using Bstr = std::unique_ptr<wchar_t, decltype(&SysFreeString)>;
    ComPtr<ITaskService> service;
    ComPtr<ITaskFolder> folder;
    Bstr path(SysAllocString(L"\\PadBridgeDisplayControl"), SysFreeString);
    VARIANT empty{};
    if (!path || FAILED(CoCreateInstance(__uuidof(TaskScheduler), nullptr, CLSCTX_INPROC_SERVER,
                                         IID_PPV_ARGS(service.GetAddressOf()))) ||
        FAILED(service->Connect(empty, empty, empty, empty)) ||
        FAILED(service->GetFolder(path.get(), folder.GetAddressOf()))) {
        return "无法读取副屏启停计划任务。";
    }
    for (bool enable : {true, false}) {
        Bstr name(SysAllocString(enable ? L"Enable" : L"Disable"), SysFreeString);
        ComPtr<IRegisteredTask> task;
        ComPtr<ITaskDefinition> definition;
        ComPtr<ITaskSettings> settings;
        ComPtr<IActionCollection> actions;
        ComPtr<IAction> action;
        ComPtr<IExecAction> exec;
        VARIANT_BOOL enabled = VARIANT_FALSE, on_demand = VARIANT_FALSE;
        LONG count = 0;
        std::string label = enable ? "启用副屏任务" : "停用副屏任务";
        if (!name || FAILED(folder->GetTask(name.get(), task.GetAddressOf())) ||
            FAILED(task->get_Enabled(&enabled)) || !enabled ||
            FAILED(task->get_Definition(definition.GetAddressOf())) ||
            FAILED(definition->get_Settings(settings.GetAddressOf())) ||
            FAILED(settings->get_AllowDemandStart(&on_demand)) || !on_demand) {
            return label + "不存在、已禁用或不允许手动启动。";
        }
        if (FAILED(definition->get_Actions(actions.GetAddressOf())) ||
            FAILED(actions->get_Count(&count)) || count != 1 ||
            FAILED(actions->get_Item(1, action.GetAddressOf())) || FAILED(action.As(&exec))) {
            return label + "的执行操作无效。";
        }
        BSTR raw = nullptr;
        HRESULT hr = exec->get_Arguments(&raw);
        Bstr args(raw, SysFreeString);
        if (FAILED(hr) || !args || !tasks::valid_arguments(args.get(), script.wstring(), enable)) {
            return label + "的脚本路径或参数无效。";
        }
    }
    return {};
}

bool run_powershell_hidden(const std::wstring& command, DWORD timeout_ms = 35000) {
    wchar_t sys_dir[MAX_PATH] = {};
    GetSystemDirectoryW(sys_dir, MAX_PATH);
    std::filesystem::path ps = std::filesystem::path(sys_dir) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";

    std::wstring cmdline = L"\"" + ps.wstring() + L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \"" + command + L"\"";
    std::vector<wchar_t> mutable_cmd(cmdline.begin(), cmdline.end());
    mutable_cmd.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    if (!CreateProcessW(ps.c_str(), mutable_cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    DWORD wait_rc = WaitForSingleObject(pi.hProcess, timeout_ms);
    DWORD exit_code = 1;
    if (wait_rc == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exit_code);
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (wait_rc == WAIT_OBJECT_0 && exit_code == 0);
}

bool set_vdd_device_enabled(const std::string& instance_id, bool enable, std::string* err) {
    auto devs = find_vdd_pnp_devices();
    if (devs.size() != 1 || _stricmp(devs[0].instance_id.c_str(), instance_id.c_str()) != 0) {
        if (err) *err = "无法唯一确认 Root\\MttVDD 虚拟显示设备。";
        return false;
    }
    if (devs[0].disabled == !enable) {
        return true;
    }

    // Fast path: if running elevated, invoke CfgMgr32 directly in C++ (zero PowerShell startup latency!)
    if (check_is_admin()) {
        // Dynamically resolve CM_Enable_DevNode / CM_Disable_DevNode from cfgmgr32.dll
        HMODULE cfg = GetModuleHandleW(L"cfgmgr32.dll");
        if (!cfg) cfg = LoadLibraryW(L"cfgmgr32.dll");
        if (cfg) {
            using LocateFn = CONFIGRET(WINAPI*)(PDEVINST, DEVINSTID_W, ULONG);
            using EnableFn = CONFIGRET(WINAPI*)(DEVINST, ULONG);
            using DisableFn = CONFIGRET(WINAPI*)(DEVINST, ULONG);
            auto fn_loc = reinterpret_cast<LocateFn>(reinterpret_cast<void*>(GetProcAddress(cfg, "CM_Locate_DevNodeW")));
            auto fn_en  = reinterpret_cast<EnableFn>(reinterpret_cast<void*>(GetProcAddress(cfg, "CM_Enable_DevNode")));
            auto fn_dis = reinterpret_cast<DisableFn>(reinterpret_cast<void*>(GetProcAddress(cfg, "CM_Disable_DevNode")));
            if (fn_loc && fn_en && fn_dis) {
                std::wstring winst = utf8_to_wide(instance_id);
                DEVINST dn = 0;
                if (fn_loc(&dn, winst.data(), 0) == CR_SUCCESS) {
                    CONFIGRET cr = enable ? fn_en(dn, 0) : fn_dis(dn, 3 /* UI_NOT_OK | PERSIST */);
                    if (cr == CR_SUCCESS) return true;
                }
            }
        }
    }

    // Unelevated path: trigger \PadBridgeDisplayControl\Enable or Disable scheduled task (compatible with PadBridge!)
    std::wstring action = enable ? L"Enable" : L"Disable";
    std::wstring ps_cmd =
        L"$ErrorActionPreference='Stop'; "
        L"$s=New-Object -ComObject 'Schedule.Service'; $s.Connect(); "
        L"$t=$s.GetFolder('\\PadBridgeDisplayControl').GetTask('" + action + L"'); "
        L"$r=$t.Run($null); "
        L"$d=[DateTime]::UtcNow.AddSeconds(15); "
        L"do { Start-Sleep -Milliseconds 50; try { $r.Refresh() } catch { break }; "
        L"if ([DateTime]::UtcNow -gt $d) { throw 'timeout' } } while ($r.State -in @(2,4)); "
        L"if ($t.LastTaskResult -ne 0) { exit 1 }";

    // Task Scheduler can still report a running/stale LastTaskResult when the
    // task instance disappears. Verify the same device before tearing down TCP.
    const bool task_ok = run_powershell_hidden(ps_cmd, 20000);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(task_ok ? 10 : 2);
    while (std::chrono::steady_clock::now() < deadline) {
        auto cur = find_vdd_pnp_devices();
        if (cur.size() == 1 && _stricmp(cur[0].instance_id.c_str(), instance_id.c_str()) == 0 &&
            cur[0].disabled == !enable) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
    }
    if (err) *err = task_ok ? "Windows 未能及时切换虚拟显示器状态。"
                            : "启停虚拟显示设备失败（请点击“安装/修复虚拟副屏驱动”完成一次管理员授权）。";
    return false;
}

// --- Windows CCD DisplayConfig Topology Helpers ---

struct CcdVirtualState {
    bool found = false;
    std::string gdi_source_name;
    std::string target_monitor_path;
    bool active = false;
    bool shared_source = false;
    DISPLAYCONFIG_PATH_INFO path{};
};

bool query_ccd_topology(std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                        std::vector<DISPLAYCONFIG_MODE_INFO>& modes,
                        UINT32 flags = QDC_ALL_PATHS) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        UINT32 np = 0, nm = 0;
        if (GetDisplayConfigBufferSizes(flags, &np, &nm) != ERROR_SUCCESS) return false;
        paths.resize(np);
        modes.resize(nm);
        LONG rc = QueryDisplayConfig(flags, &np, paths.data(), &nm, modes.data(), nullptr);
        if (rc == ERROR_INSUFFICIENT_BUFFER) continue;
        if (rc != ERROR_SUCCESS) return false;
        paths.resize(np);
        modes.resize(nm);
        return true;
    }
    return false;
}

std::string ccd_source_gdi_name(const DISPLAYCONFIG_PATH_INFO& p) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME sname{};
    sname.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    sname.header.size = sizeof(sname);
    sname.header.adapterId = p.sourceInfo.adapterId;
    sname.header.id = p.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&sname.header) != ERROR_SUCCESS) return {};
    return wide_to_utf8(sname.viewGdiDeviceName);
}

std::string ccd_target_monitor_path(const DISPLAYCONFIG_PATH_INFO& p) {
    DISPLAYCONFIG_TARGET_DEVICE_NAME tname{};
    tname.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    tname.header.size = sizeof(tname);
    tname.header.adapterId = p.targetInfo.adapterId;
    tname.header.id = p.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&tname.header) != ERROR_SUCCESS) return {};
    return wide_to_utf8(tname.monitorDevicePath);
}

bool same_luid(LUID a, LUID b) {
    return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

bool same_target(const DISPLAYCONFIG_PATH_INFO& a, const DISPLAYCONFIG_PATH_INFO& b) {
    return same_luid(a.targetInfo.adapterId, b.targetInfo.adapterId) && a.targetInfo.id == b.targetInfo.id;
}

bool same_source(const DISPLAYCONFIG_PATH_INFO& a, const DISPLAYCONFIG_PATH_INFO& b) {
    return same_luid(a.sourceInfo.adapterId, b.sourceInfo.adapterId) && a.sourceInfo.id == b.sourceInfo.id;
}

CcdVirtualState find_ccd_virtual_target(const std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                                        const DISPLAYCONFIG_PATH_INFO* expected_target) {
    CcdVirtualState st;

    std::vector<DISPLAYCONFIG_PATH_INFO> candidates;
    for (const auto& p : paths) {
        if (!p.targetInfo.targetAvailable) continue;
        if (expected_target && !same_target(p, *expected_target)) continue;
        std::string tpath = to_upper(ccd_target_monitor_path(p));
        if (tpath.find("#MTT1337#") != std::string::npos || tpath.find("MTTVDD") != std::string::npos) {
            candidates.push_back(p);
        }
    }
    if (candidates.empty()) return st;

    // Prefer an active path for that target if one exists
    DISPLAYCONFIG_PATH_INFO chosen = candidates.front();
    for (const auto& c : candidates) {
        if (c.flags & DISPLAYCONFIG_PATH_ACTIVE) {
            chosen = c;
            break;
        }
    }

    st.found = true;
    st.path = chosen;
    st.active = (chosen.flags & DISPLAYCONFIG_PATH_ACTIVE) != 0;
    st.gdi_source_name = ccd_source_gdi_name(chosen);
    st.target_monitor_path = ccd_target_monitor_path(chosen);

    for (const auto& p : paths) {
        if ((p.flags & DISPLAYCONFIG_PATH_ACTIVE) && !same_target(p, chosen) && same_source(p, chosen)) {
            st.shared_source = true;
            break;
        }
    }
    return st;
}

CcdVirtualState find_ccd_virtual_target(const DISPLAYCONFIG_PATH_INFO* expected_target = nullptr,
                                        UINT32 flags = QDC_ALL_PATHS) {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    if (!query_ccd_topology(paths, modes, flags)) return {};
    return find_ccd_virtual_target(paths, expected_target);
}

bool get_extended_monitor(const CcdVirtualState& state, capture::MonitorInfo& out_mon) {
    if (!state.active || state.shared_source || state.gdi_source_name.empty()) return false;
    for (const auto& monitor : capture::enumerate_monitors()) {
        if (!monitor.primary && _stricmp(monitor.name.c_str(), state.gdi_source_name.c_str()) == 0) {
            out_mon = monitor;
            return true;
        }
    }
    return false;
}

bool apply_ccd_virtual_layout(const DISPLAYCONFIG_PATH_INFO& expected_target, int width, int height,
                              int pos_x, int pos_y, int refresh_hz, std::string* err) {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    if (!query_ccd_topology(paths, modes)) {
        if (err) *err = "无法读取 Windows CCD 显示拓扑。";
        return false;
    }

    CcdVirtualState vst = find_ccd_virtual_target(paths, &expected_target);
    if (!vst.found) {
        if (err) *err = "Windows 尚未枚举到虚拟显示目标 (#MTT1337#)。";
        return false;
    }

    std::vector<DISPLAYCONFIG_PATH_INFO> new_paths;
    for (const auto& p : paths) {
        if ((p.flags & DISPLAYCONFIG_PATH_ACTIVE) && !same_target(p, vst.path)) {
            new_paths.push_back(p);
        }
    }

    if (width > 0 && height > 0) {
        DISPLAYCONFIG_PATH_INFO target = vst.path;
        auto source_in_use = [&](const DISPLAYCONFIG_PATH_INFO& cand) {
            for (const auto& active_p : new_paths) {
                if (same_source(active_p, cand)) return true;
            }
            return false;
        };

        if (source_in_use(target)) {
            // Allocate an unused GDI display source on the same adapter so we split clone mode into extended desktop!
            bool found_unused = false;
            for (const auto& p : paths) {
                if (same_target(p, vst.path) && p.targetInfo.targetAvailable && !source_in_use(p)) {
                    target = p;
                    found_unused = true;
                    break;
                }
            }
            if (!found_unused) {
                if (err) *err = "显卡没有可分配给虚拟副屏的空闲显示源。";
                return false;
            }
        }

        DISPLAYCONFIG_MODE_INFO smode{};
        smode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
        smode.id = target.sourceInfo.id;
        smode.adapterId = target.sourceInfo.adapterId;
        smode.sourceMode.width = static_cast<UINT32>(width);
        smode.sourceMode.height = static_cast<UINT32>(height);
        smode.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
        smode.sourceMode.position.x = pos_x;
        smode.sourceMode.position.y = pos_y;

        auto existing = std::find_if(modes.begin(), modes.end(), [&](const DISPLAYCONFIG_MODE_INFO& mode) {
            return mode.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE &&
                   same_luid(mode.adapterId, smode.adapterId) && mode.id == smode.id;
        });
        if (existing == modes.end()) {
            target.sourceInfo.modeInfoIdx = static_cast<UINT32>(modes.size());
            modes.push_back(smode);
        } else {
            target.sourceInfo.modeInfoIdx = static_cast<UINT32>(existing - modes.begin());
            *existing = smode;
        }

        target.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        target.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
        target.targetInfo.refreshRate.Numerator = static_cast<UINT32>(std::max(30, refresh_hz));
        target.targetInfo.refreshRate.Denominator = 1;
        target.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
        target.flags = DISPLAYCONFIG_PATH_ACTIVE;

        new_paths.push_back(target);
    }

    if (new_paths.empty()) {
        if (err) *err = "拒绝停用最后一块活动屏幕。";
        return false;
    }

    UINT32 flags = SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE;
    LONG rc = SetDisplayConfig(static_cast<UINT32>(new_paths.size()), new_paths.data(),
                               static_cast<UINT32>(modes.size()), modes.data(), flags);
    if (rc != ERROR_SUCCESS) {
        // Retry without SDC_SAVE_TO_DATABASE if Windows restricts database write
        rc = SetDisplayConfig(static_cast<UINT32>(new_paths.size()), new_paths.data(),
                              static_cast<UINT32>(modes.size()), modes.data(),
                              SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    }
    if (rc != ERROR_SUCCESS) {
        if (err) *err = "SetDisplayConfig 应用虚拟副屏拓扑失败 (code=" + std::to_string(rc) + ")。";
        return false;
    }
    return true;
}

std::string find_vdd_gdi_adapter_name() {
    for (DWORD idx = 0; idx < 64; ++idx) {
        DISPLAY_DEVICEW dd{};
        dd.cb = sizeof(dd);
        if (!EnumDisplayDevicesW(nullptr, idx, &dd, 0)) break;
        std::string desc = wide_to_utf8(dd.DeviceString);
        std::string id_up = to_upper(wide_to_utf8(dd.DeviceID));
        if (desc == "Virtual Display Driver" && id_up.find("MTTVDD") != std::string::npos) {
            return wide_to_utf8(dd.DeviceName);
        }
    }
    return {};
}

struct ModeChoice {
    int w = 0;
    int h = 0;
    int hz = 60;
};

std::vector<ModeChoice> enumerate_adapter_modes(const std::string& gdi_adapter, int wanted_hz) {
    std::wstring wname = utf8_to_wide(gdi_adapter);
    std::map<std::pair<int, int>, int> best_hz;
    for (DWORD i = 0; i < 2048; ++i) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsExW(wname.c_str(), i, &dm, 0)) break;
        if (dm.dmBitsPerPel == 32 && dm.dmDisplayFrequency > 1 && dm.dmPelsWidth >= 320 && dm.dmPelsHeight >= 320) {
            auto key = std::make_pair(static_cast<int>(dm.dmPelsWidth), static_cast<int>(dm.dmPelsHeight));
            int hz = static_cast<int>(dm.dmDisplayFrequency);
            auto it = best_hz.find(key);
            if (it == best_hz.end()) {
                best_hz[key] = hz;
            } else {
                auto score = [&](int cand) {
                    return std::make_pair(cand < wanted_hz ? 1 : 0, std::abs(cand - wanted_hz));
                };
                if (score(hz) < score(it->second)) {
                    it->second = hz;
                }
            }
        }
    }
    std::vector<ModeChoice> out;
    out.reserve(best_hz.size());
    for (const auto& [sz, hz] : best_hz) {
        out.push_back(ModeChoice{sz.first, sz.second, hz});
    }
    return out;
}

ModeChoice pick_best_mode(const std::vector<ModeChoice>& modes, std::pair<int, int> wanted) {
    for (const auto& m : modes) {
        if (m.w == wanted.first && m.h == wanted.second) return m;
    }
    double target_ar = static_cast<double>(wanted.first) / std::max(1, wanted.second);
    double target_area = static_cast<double>(wanted.first) * wanted.second;
    return *std::min_element(modes.begin(), modes.end(), [&](const ModeChoice& a, const ModeChoice& b) {
        double ar_a = std::abs(static_cast<double>(a.w) / a.h - target_ar);
        double ar_b = std::abs(static_cast<double>(b.w) / b.h - target_ar);
        if (std::abs(ar_a - ar_b) > 1e-4) return ar_a < ar_b;
        return std::abs(static_cast<double>(a.w) * a.h - target_area) <
               std::abs(static_cast<double>(b.w) * b.h - target_area);
    });
}

std::pair<int, int> compute_side_position(const std::vector<capture::MonitorInfo>& screens,
                                          std::pair<int, int> size,
                                          const std::string& side,
                                          const std::string& exclude_name) {
    capture::MonitorInfo primary{};
    bool found_primary = false;
    for (const auto& m : screens) {
        if (m.primary) {
            primary = m;
            found_primary = true;
            break;
        }
    }
    if (!found_primary && !screens.empty()) primary = screens.front();

    int min_x = primary.x;
    int max_right = primary.x + primary.w;
    for (const auto& m : screens) {
        if (!m.primary && _stricmp(m.name.c_str(), exclude_name.c_str()) == 0) continue;
        if (m.y < primary.y + size.second && m.y + m.h > primary.y) {
            min_x = std::min(min_x, m.x);
            max_right = std::max(max_right, m.x + m.w);
        }
    }
    int x = (side == "left") ? (min_x - size.first) : max_right;
    return {x, primary.y};
}

std::string build_vdd_settings_xml() {
    const std::pair<int, int> sizes[] = {
        {2224, 1668}, {1920, 1440}, {1920, 1200}, {1600, 1200}, {1280, 960},
        {1920, 1080}, {1280, 720},  {2560, 1600}, {2560, 1440}, {2048, 1536},
        {2360, 1640}, {2388, 1668}, {2732, 2048}, {2266, 1488}, {2420, 1668}, {2752, 2064}
    };
    std::string xml =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<vdd_settings>\n"
        "  <monitors><count>1</count></monitors>\n"
        "  <gpu><friendlyname>default</friendlyname></gpu>\n"
        "  <resolutions>\n";
    for (auto [w, h] : sizes) {
        const std::pair<int, int> orientations[] = {{w, h}, {h, w}};
        for (auto [ow, oh] : orientations) {
            xml += "    <resolution><width>" + std::to_string(ow) + "</width><height>" + std::to_string(oh) +
                   "</height><refresh_rate>60</refresh_rate></resolution>\n";
        }
    }
    xml +=
        "  </resolutions>\n"
        "  <options>\n"
        "    <CustomEdid>false</CustomEdid><PreventSpoof>false</PreventSpoof>\n"
        "    <EdidCeaOverride>false</EdidCeaOverride><SDR10bit>false</SDR10bit>\n"
        "    <HDRPlus>false</HDRPlus><logging>false</logging><debuglogging>false</debuglogging>\n"
        "    <HardwareCursor>true</HardwareCursor>\n"
        "  </options>\n"
        "</vdd_settings>\n";
    return xml;
}

} // namespace

DriverStatus query_status() {
    DriverStatus st;
    st.is_admin = check_is_admin();
    auto devs = find_vdd_pnp_devices();
    if (devs.size() == 1) {
        st.pnp_installed = true;
        st.device_disabled = devs[0].disabled;
        st.instance_id = devs[0].instance_id;
    }
    if (st.pnp_installed) {
        st.task_error = check_control_tasks(st.instance_id);
        st.task_ready = st.task_error.empty();
    }
    return st;
}

bool is_available(std::string* err) {
    auto st = query_status();
    if (st.pnp_installed && (st.is_admin || st.task_ready)) return true;
    if (err) {
        *err = st.pnp_installed ? st.task_error : "未检测到虚拟副屏驱动。";
        *err += "请点击“安装/修复虚拟副屏驱动”并允许管理员授权，或改用“镜像主屏”。";
    }
    return false;
}

void recover_orphan() {
    auto lease = config::read_json_file(lease_path());
    if (!lease.is_object() || !lease.contains("instance_id")) return;

    auto st = query_status();
    if (!st.pnp_installed || _stricmp(st.instance_id.c_str(), lease.get("instance_id").as_string().c_str()) != 0) {
        return;
    }

    auto vst = find_ccd_virtual_target();
    if (vst.found && vst.active) {
        // Never detach if the user manually made the virtual display their primary screen
        for (const auto& m : capture::enumerate_monitors()) {
            if (!vst.shared_source && m.primary && _stricmp(m.name.c_str(), vst.gdi_source_name.c_str()) == 0) {
                std::error_code ec;
                std::filesystem::remove(lease_path(), ec);
                return;
            }
        }
        std::string dummy;
        apply_ccd_virtual_layout(vst.path, 0, 0, 0, 0, 60, &dummy);
    }

    std::string dummy_err;
    if (!set_vdd_device_enabled(st.instance_id, false, &dummy_err)) return;
    std::error_code ec;
    std::filesystem::remove(lease_path(), ec);
}

bool install_or_repair_driver(bool interactive, std::string* err) {
    SYSTEM_INFO sys_info{};
    GetNativeSystemInfo(&sys_info);
    if (sys_info.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64 &&
        sys_info.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_INTEL) {
        if (err) *err = "虚拟副屏驱动安装包仅支持 x64/x86 Windows 系统，暂不支持当前处理器架构。";
        return false;
    }
    if (!check_is_admin()) {
        if (err) *err = "安装虚拟副屏驱动需要管理员权限（请通过界面按钮提权运行，或以管理员终端执行 install-display-driver）。";
        return false;
    }

    std::error_code ec;
    auto dir = install_dir();
    std::filesystem::create_directories(dir, ec);

    // Use 60 Hz for new virtual displays. Leave existing driver settings intact.
    auto xml_path = dir / L"vdd_settings.xml";
    if (!std::filesystem::exists(xml_path, ec)) {
        std::ofstream ofs(xml_path, std::ios::binary | std::ios::trunc);
        std::string xml = build_vdd_settings_xml();
        ofs.write(xml.data(), static_cast<std::streamsize>(xml.size()));
    }

    // Download signed VirtualDrivers Virtual-Display-Driver 25.7.23 if INF/DLL missing
    auto inf_path = dir / L"MttVDD.inf";
    if (!std::filesystem::exists(inf_path, ec)) {
        std::wstring dl_script =
            L"$ErrorActionPreference='Stop'; "
            L"$url='https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/download/25.7.23/VirtualDisplayDriver-x86.Driver.Only.zip'; "
            L"$expected='e24210692b442b39af763536330ce78b423f19342b7a7792c26de3944e418b3a'; "
            L"$tmp=Join-Path $env:TEMP ('vdd-' + [guid]::NewGuid().ToString()); "
            L"New-Item -ItemType Directory -Path $tmp | Out-Null; "
            L"$zip=Join-Path $tmp 'driver.zip'; "
            L"Invoke-WebRequest -Uri $url -OutFile $zip -UseBasicParsing; "
            L"if ((Get-FileHash -Path $zip -Algorithm SHA256).Hash.ToLower() -ne $expected) { throw 'SHA256 mismatch' }; "
            L"Expand-Archive -Path $zip -DestinationPath $tmp -Force; "
            L"$dst='" + escape_ps_single_quoted(dir.wstring()) + L"'; "
            L"foreach ($f in @('MttVDD.inf','MttVDD.dll','mttvdd.cat')) { "
            L"  Copy-Item -LiteralPath (Join-Path $tmp ('VirtualDisplayDriver\\' + $f)) -Destination (Join-Path $dst $f) -Force "
            L"}; "
            L"Remove-Item -Recurse -Force $tmp";
        if (!run_powershell_hidden(dl_script, 60000)) {
            if (err) *err = "下载或校验官方 Virtual-Display-Driver 25.7.23 驱动包失败，请检查网络连接。";
            return false;
        }
    }

    // Set HKLM\SOFTWARE\MikeTheTech\VirtualDisplayDriver -> VDDPATH
    HKEY hkey = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver", 0, nullptr,
                        0, KEY_WRITE, nullptr, &hkey, nullptr) == ERROR_SUCCESS) {
        std::wstring ws = dir.wstring();
        RegSetValueExW(hkey, L"VDDPATH", 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(ws.c_str()),
                       static_cast<DWORD>((ws.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(hkey);
    }

    // Create Root\MttVDD PnP device if not yet registered
    auto devs = find_vdd_pnp_devices();
    if (devs.empty()) {
        HDEVINFO hinfo = SetupDiCreateDeviceInfoList(&kGuidDevClassDisplay, nullptr);
        if (hinfo == INVALID_HANDLE_VALUE) {
            if (err) *err = "SetupDiCreateDeviceInfoList 失败。";
            return false;
        }
        SP_DEVINFO_DATA dev{};
        dev.cbSize = sizeof(dev);
        if (!SetupDiCreateDeviceInfoW(hinfo, L"Display", &kGuidDevClassDisplay, L"PadBridge virtual display",
                                      nullptr, DICD_GENERATE_ID, &dev)) {
            SetupDiDestroyDeviceInfoList(hinfo);
            if (err) *err = "SetupDiCreateDeviceInfoW 失败。";
            return false;
        }
        wchar_t hwids[64] = L"Root\\MttVDD\0";
        if (!SetupDiSetDeviceRegistryPropertyW(hinfo, &dev, SPDRP_HARDWAREID,
                                               reinterpret_cast<const BYTE*>(hwids),
                                               static_cast<DWORD>((wcslen(kHardwareId) + 2) * sizeof(wchar_t))) ||
            !SetupDiCallClassInstaller(DIF_REGISTERDEVICE, hinfo, &dev)) {
            SetupDiDestroyDeviceInfoList(hinfo);
            if (err) *err = "注册虚拟显示 PnP 节点失败。";
            return false;
        }

        BOOL reboot = FALSE;
        DWORD flags = INSTALLFLAG_FORCE | (interactive ? 0 : INSTALLFLAG_NONINTERACTIVE);
        if (!UpdateDriverForPlugAndPlayDevicesW(nullptr, kHardwareId, inf_path.c_str(), flags, &reboot)) {
            DWORD werr = GetLastError();
            SetupDiCallClassInstaller(DIF_REMOVE, hinfo, &dev);
            SetupDiDestroyDeviceInfoList(hinfo);
            if (err) *err = "安装虚拟显示驱动失败 (WinError=" + std::to_string(werr) + ")；首次安装请在弹窗中允许驱动发布者。";
            return false;
        }
        SetupDiDestroyDeviceInfoList(hinfo);
        devs = find_vdd_pnp_devices();
    }

    if (devs.size() != 1) {
        if (err) *err = "未能唯一识别已安装的 Root\\MttVDD 设备。";
        return false;
    }

    // Record ownership metadata compatible with PadBridge
    config::write_json_atomic(dir / L"padbridge-driver.json", json::Value::object({
        {"hardware_id", "Root\\MttVDD"},
        {"instance_id", devs[0].instance_id},
        {"device_control_version", 1}
    }));

    // Install protected helper script + SYSTEM scheduled tasks \PadBridgeDisplayControl\Enable & Disable
    auto cdir = control_dir();
    std::filesystem::create_directories(cdir, ec);
    config::write_json_atomic(cdir / L"device.json", json::Value::object({
        {"instance_id", devs[0].instance_id}
    }));

    const char* helper_ps1 =
        "param([Parameter(Mandatory=$true)][ValidateRange(0, 1)][int]$Enabled)\n"
        "$ErrorActionPreference = 'Stop'\n"
        "$device = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'device.json') -Raw | ConvertFrom-Json\n"
        "if ($device.instance_id -notmatch '^ROOT\\\\DISPLAY\\\\[0-9]{4}$') { throw 'Unexpected display instance.' }\n"
        "Add-Type -TypeDefinition @'\n"
        "using System;\n"
        "using System.Runtime.InteropServices;\n"
        "public static class PadBridgeDisplayControl {\n"
        "    [DllImport(\"cfgmgr32.dll\", CharSet=CharSet.Unicode)]\n"
        "    static extern uint CM_Locate_DevNodeW(out uint instance, string id, uint flags);\n"
        "    [DllImport(\"cfgmgr32.dll\")]\n"
        "    static extern uint CM_Enable_DevNode(uint instance, uint flags);\n"
        "    [DllImport(\"cfgmgr32.dll\")]\n"
        "    static extern uint CM_Disable_DevNode(uint instance, uint flags);\n"
        "    public static void SetEnabled(string id, bool enabled) {\n"
        "        uint instance;\n"
        "        if (CM_Locate_DevNodeW(out instance, id, 0) != 0) throw new Exception(\"Locate failed\");\n"
        "        uint rc = enabled ? CM_Enable_DevNode(instance, 0) : CM_Disable_DevNode(instance, 3);\n"
        "        if (rc != 0) throw new Exception(\"State change failed: \" + rc);\n"
        "    }\n"
        "}\n"
        "'@\n"
        "[PadBridgeDisplayControl]::SetEnabled($device.instance_id, [bool]$Enabled)\n";
    {
        std::ofstream ofs(cdir / L"display_control.ps1", std::ios::binary | std::ios::trunc);
        ofs.write(helper_ps1, static_cast<std::streamsize>(std::strlen(helper_ps1)));
    }

    std::wstring ps_task =
        L"$ErrorActionPreference='Stop'; "
        L"$s=New-Object -ComObject 'Schedule.Service'; $s.Connect(); "
        L"$sec='D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGX;;;IU)'; "
        L"try { $f=$s.GetFolder('\\PadBridgeDisplayControl') } catch { $f=$s.GetFolder('\\').CreateFolder('PadBridgeDisplayControl',$sec) }; "
        L"$f.SetSecurityDescriptor($sec,0); "
        L"$ps=Join-Path $env:SystemRoot 'System32\\WindowsPowerShell\\v1.0\\powershell.exe'; "
        L"$script='" + escape_ps_single_quoted((cdir / L"display_control.ps1").wstring()) + L"'; "
        L"foreach ($en in @(0,1)) { "
        L"  $n=if($en){'Enable'}else{'Disable'}; "
        L"  $d=$s.NewTask(0); $d.Principal.UserId='S-1-5-18'; $d.Principal.LogonType=5; $d.Principal.RunLevel=1; "
        L"  $d.Settings.DisallowStartIfOnBatteries=$false; $d.Settings.StopIfGoingOnBatteries=$false; "
        L"  $d.Settings.ExecutionTimeLimit='PT30S'; $d.Settings.MultipleInstances=2; "
        L"  $a=$d.Actions.Create(0); $a.Path=$ps; "
        + std::wstring(tasks::kAssignArguments) +
        L"  if (-not $en) { $null=$d.Triggers.Create(8) }; "
        L"  $null=$f.RegisterTaskDefinition($n,$d,6,'SYSTEM',$null,5,$sec) "
        L"}";

    if (!run_powershell_hidden(ps_task, 30000)) {
        if (err) *err = "注册免提权计划任务 (\\PadBridgeDisplayControl) 失败。";
        return false;
    }

    const auto task_error = check_control_tasks(devs[0].instance_id);
    if (!task_error.empty()) {
        if (err) *err = "注册后检查失败：" + task_error;
        return false;
    }

    // Park the newly installed virtual display until an iPad connects
    auto vst = find_ccd_virtual_target();
    if (vst.found && vst.active) {
        std::string dummy;
        apply_ccd_virtual_layout(vst.path, 0, 0, 0, 0, 60, &dummy);
    }
    std::string dummy_err;
    set_vdd_device_enabled(devs[0].instance_id, false, &dummy_err);
    return true;
}

// --- VirtualDisplaySession ---

VirtualDisplaySession::VirtualDisplaySession(std::string position)
    : position_(position == "left" ? "left" : "right") {}

VirtualDisplaySession::~VirtualDisplaySession() {
    close();
}

bool VirtualDisplaySession::attach(std::pair<int, int> wanted,
                                   int refresh_hz,
                                   capture::MonitorInfo& out_mon,
                                   std::string* err) {
    if (attached_ && (borrowed_ || (last_wanted_ == wanted && last_refresh_ == refresh_hz))) {
        const auto active = find_ccd_virtual_target(nullptr, QDC_ONLY_ACTIVE_PATHS);
        if (_stricmp(active.gdi_source_name.c_str(), monitor_name_.c_str()) == 0 &&
            get_extended_monitor(active, out_mon)) {
            if (!borrowed_) owned_monitor_path_ = active.target_monitor_path;
            return true;
        }
    }

    auto st = query_status();
    if (!st.pnp_installed) {
        if (err) *err = "未检测到虚拟副屏驱动 (Root\\MttVDD)，请先点击“安装/修复虚拟副屏驱动”。";
        return false;
    }

    auto vst = find_ccd_virtual_target();
    if (!attached_) {
        borrowed_ = (vst.found && vst.active && !vst.shared_source);
        if (!borrowed_) {
            config::write_json_atomic(lease_path(), json::Value::object({
                {"instance_id", st.instance_id}
            }));
            if (!set_vdd_device_enabled(st.instance_id, true, err)) {
                return false;
            }
            // close() must release this device even if configuring its display path fails.
            attached_ = true;
        }
    }

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (!vst.found && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        vst = find_ccd_virtual_target();
    }
    if (!vst.found) {
        if (err) *err = "Windows 尚未就绪虚拟显示目标，请重试连接。";
        return false;
    }

    std::string adapter_gdi = find_vdd_gdi_adapter_name();
    if (adapter_gdi.empty()) adapter_gdi = vst.gdi_source_name;

    if (!borrowed_ && (!vst.active || vst.shared_source || last_wanted_ != wanted || last_refresh_ != refresh_hz)) {
        auto avail_modes = enumerate_adapter_modes(adapter_gdi, refresh_hz);
        ModeChoice chosen{wanted.first, wanted.second, refresh_hz};
        if (!avail_modes.empty()) {
            chosen = pick_best_mode(avail_modes, wanted);
        }

        auto screens = capture::enumerate_monitors();
        std::pair<int, int> pos;
        bool manual_moved = false;
        if (attached_ && has_placed_pos_) {
            for (const auto& m : screens) {
                if (!m.primary && _stricmp(m.name.c_str(), vst.gdi_source_name.c_str()) == 0) {
                    if (std::make_pair(m.x, m.y) != placed_pos_) {
                        pos = {m.x, m.y};
                        manual_moved = true;
                    }
                    break;
                }
            }
        }
        if (!manual_moved) {
            pos = compute_side_position(screens, {chosen.w, chosen.h}, position_, vst.gdi_source_name);
        }

        config::write_json_atomic(lease_path(), json::Value::object({
            {"instance_id", st.instance_id},
            {"monitor_path", vst.target_monitor_path}
        }));

        if (!apply_ccd_virtual_layout(vst.path, chosen.w, chosen.h, pos.first, pos.second, chosen.hz, err)) {
            return false;
        }

        has_placed_pos_ = !manual_moved;
        placed_pos_ = pos;
        last_wanted_ = wanted;
        last_refresh_ = refresh_hz;
    }

    attached_ = true;

    auto mon_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < mon_deadline) {
        const auto active = find_ccd_virtual_target(&vst.path, QDC_ONLY_ACTIVE_PATHS);
        if (get_extended_monitor(active, out_mon)) {
            monitor_name_ = out_mon.name;
            if (!borrowed_) owned_monitor_path_ = active.target_monitor_path;
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
    }

    if (err) *err = "Windows 未能激活虚拟扩展屏幕，请在系统显示设置中检查。";
    return false;
}

void VirtualDisplaySession::close() {
    if (attached_ && !borrowed_) {
        recover_orphan();
    }
    attached_ = false;
    borrowed_ = false;
    monitor_name_.clear();
    owned_monitor_path_.clear();
    last_wanted_ = {0, 0};
    last_refresh_ = 0;
    has_placed_pos_ = false;
}

} // namespace pb::vdd
