#include "ui.hpp"
#include "dashboard.hpp"
#include "capture.hpp"
#include "config.hpp"
#include "encoder.hpp"
#include "mdns.hpp"
#include "session.hpp"
#include "usbmux.hpp"
#include "virtual_display.hpp"
#include "win_text.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace pb::ui {

namespace {

using pb::win::wide_to_utf8;
using pb::win::utf8_to_wide;

constexpr wchar_t kWindowClass[] = L"PadBridgeCppMainWindow";
constexpr wchar_t kHighFpsUi[]   = L"PadBridgeCpp.Force120";
constexpr wchar_t kMutexName[]   = L"Local\\PadBridgeCpp_GuiSingleton";

constexpr UINT WM_APP_TRAY       = WM_APP + 10;
constexpr UINT WM_APP_STATUS     = WM_APP + 11;
constexpr UINT WM_APP_DISCOVERED = WM_APP + 12;
constexpr UINT WM_APP_SHOW_SELF  = WM_APP + 13;

enum ControlId : int {
    IDC_CMB_TRANSPORT = 1001,
    IDC_EDT_WIFI_IP   = 1002,
    IDC_BTN_DISCOVER  = 1003,
    IDC_CMB_MODE      = 1004,
    IDC_CMB_POS       = 1005,
    IDC_CMB_RES       = 1006,
    IDC_CMB_FPS       = 1007,
    IDC_CMB_BITRATE   = 1008,
    IDC_SYNC_WALLPAPER = 1009,

    IDC_BTN_CONNECT   = 1020,
    IDC_BTN_VDD       = 1021,
    IDC_BTN_DOCTOR    = 1022,
    IDC_BTN_QUIT      = 1023,
    IDC_STATUS        = 1024,

    IDM_TRAY_SHOW     = 2001,
    IDM_TRAY_TOGGLE   = 2002,
    IDM_TRAY_EXIT     = 2003
};

std::wstring get_wnd_text(HWND h) {
    if (!h) return {};
    int len = GetWindowTextLengthW(h);
    if (len <= 0) return {};
    std::wstring s(static_cast<size_t>(len), L'\0');
    GetWindowTextW(h, s.data(), len + 1);
    return s;
}

// Programmatically create a crisp 32x32 purple-blue PadBridge app icon so we don't need an external .ico file!
HICON create_padbridge_icon() {
    constexpr int N = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = N;
    bi.bV5Height = -N; // top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask   = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask  = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    HDC hdc = GetDC(nullptr);
    uint32_t* px = nullptr;
    HBITMAP color_bmp = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS,
                                         reinterpret_cast<void**>(&px), nullptr, 0);
    HBITMAP mask_bmp = CreateBitmap(N, N, 1, 1, nullptr);
    ReleaseDC(nullptr, hdc);

    if (color_bmp && px) {
        for (int y = 0; y < N; ++y) {
            for (int x = 0; x < N; ++x) {
                // Rounded tablet bezel
                bool inside = (x >= 2 && x < N - 2 && y >= 4 && y < N - 4);
                if (!inside) {
                    px[y * N + x] = 0x00000000;
                    continue;
                }
                bool border = (x < 4 || x >= N - 4 || y < 6 || y >= N - 6);
                if (border) {
                    px[y * N + x] = 0xFF5B4BFA; // Indigo bezel
                } else {
                    // Screen gradient + dual-link bridge motif
                    uint8_t r = static_cast<uint8_t>(45 + (x * 75) / N);
                    uint8_t g = static_cast<uint8_t>(110 + (y * 90) / N);
                    uint8_t b = 248;
                    if (y >= 14 && y <= 17 && x >= 8 && x <= 23) {
                        r = 255; g = 255; b = 255;
                    }
                    px[y * N + x] = (0xFFu << 24) | (static_cast<uint32_t>(r) << 16) |
                                    (static_cast<uint32_t>(g) << 8) | b;
                }
            }
        }
    }

    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = color_bmp;
    ii.hbmMask = mask_bmp;
    HICON icon = CreateIconIndirect(&ii);
    if (color_bmp) DeleteObject(color_bmp);
    if (mask_bmp) DeleteObject(mask_bmp);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

struct AppUiState {
    HWND hwnd = nullptr;
    HINSTANCE hinst = nullptr;
    Layout layout;
    Dashboard dashboard;
    HICON app_icon = nullptr;
    HWND title = nullptr;

    HWND cmb_transport = nullptr;
    HWND edt_wifi = nullptr;
    HWND btn_discover = nullptr;
    HWND cmb_mode = nullptr;
    HWND cmb_pos = nullptr;
    HWND chk_wallpaper = nullptr;
    HWND lbl_wallpaper = nullptr;
    HWND cmb_res = nullptr;
    HWND cmb_fps = nullptr;
    LRESULT force_120_index = CB_ERR;
    HWND cmb_bitrate = nullptr;

    HWND status = nullptr;
    HWND lbl_vdd = nullptr;

    HWND btn_connect = nullptr;
    HWND btn_vdd = nullptr;

    bool tray_added = false;
    bool tray_balloon_shown = false;
    bool discovering = false;

    std::vector<std::string> mode_values; // "extend", "mirror", or "\\.\DISPLAYx"
    config::AppSettings settings;
    session::StreamController controller;
};

void refresh_vdd_banner(AppUiState* st) {
    if (!st || !st->lbl_vdd) return;
    auto vs = vdd::query_status();
    bool mux = usbmux::service_reachable("127.0.0.1", 27015, 250);

    std::wstring text = L"虚拟副屏  ";
    if (vs.pnp_installed && vs.task_ready) text += L"已就绪";
    else if (vs.pnp_installed) text += L"启停任务待修复";
    else text += L"未安装";
    text += mux ? L"     |     Apple USB  已就绪" : L"     |     Apple USB  未检测到，仍可用 Wi-Fi";
    SetWindowTextW(st->lbl_vdd, text.c_str());
}

void update_controls_enabled(AppUiState* st) {
    bool running = st->controller.is_running();
    EnableWindow(st->cmb_transport, !running);
    const bool wifi = SendMessageW(st->cmb_transport, CB_GETCURSEL, 0, 0) != 1;
    EnableWindow(st->edt_wifi, !running && wifi);
    EnableWindow(st->btn_discover, !running && wifi && !st->discovering);
    EnableWindow(st->cmb_mode, !running);
    bool auto_extend = SendMessageW(st->cmb_mode, CB_GETCURSEL, 0, 0) == 0;
    EnableWindow(st->cmb_pos, !running && auto_extend);
    EnableWindow(st->chk_wallpaper, !running && auto_extend);
    if (running && IsWindowEnabled(st->cmb_res)) SendMessageW(st->cmb_res, CB_SETEDITSEL, 0, MAKELPARAM(-1, 0));
    EnableWindow(st->cmb_res, !running);
    EnableWindow(st->cmb_fps, !running);
    EnableWindow(st->cmb_bitrate, !running);
    EnableWindow(st->btn_vdd, !running);

    const wchar_t* label = running ? L"断开连接" : L"连接 iPad";
    if (get_wnd_text(st->btn_connect) != label) {
        SetWindowTextW(st->btn_connect, label);
        InvalidateRect(st->btn_connect, nullptr, FALSE);
    }
}

bool force_120_selected(const AppUiState* st) {
    return st->force_120_index >= 0 && SendMessageW(st->cmb_fps, CB_GETCURSEL, 0, 0) == st->force_120_index;
}

void render_runtime_status(AppUiState* st, session::RuntimeStatus rs) {
    if (rs.state == "off") rs.force_120 = force_120_selected(st);
    st->dashboard.update(rs);
    SetWindowTextW(st->status, st->dashboard.details.c_str());
    InvalidateRect(st->status, nullptr, FALSE);
    std::wstring wallpaper = utf8_to_wide(rs.wallpaper_status);
    if (wallpaper.empty() && !st->controller.is_running() &&
        SendMessageW(st->cmb_mode, CB_GETCURSEL, 0, 0) == 0) {
        wallpaper = L"支持 Windows 图片与 Wallpaper Engine";
    }
    if (get_wnd_text(st->lbl_wallpaper) != wallpaper) SetWindowTextW(st->lbl_wallpaper, wallpaper.c_str());
    update_controls_enabled(st);
}

bool read_ui_into_settings(AppUiState* st, std::string* err) {
    int tr_idx = static_cast<int>(SendMessageW(st->cmb_transport, CB_GETCURSEL, 0, 0));
    if (tr_idx == 1) st->settings.transport_mode = transport::Mode::Usb;
    else if (tr_idx == 2) st->settings.transport_mode = transport::Mode::Wifi;
    else st->settings.transport_mode = transport::Mode::Auto;

    st->settings.wifi_address = wide_to_utf8(get_wnd_text(st->edt_wifi));

    int mode_idx = static_cast<int>(SendMessageW(st->cmb_mode, CB_GETCURSEL, 0, 0));
    if (mode_idx >= 0 && static_cast<size_t>(mode_idx) < st->mode_values.size()) {
        const std::string& mv = st->mode_values[static_cast<size_t>(mode_idx)];
        if (mv == "mirror") {
            st->settings.display_mode = "mirror";
            st->settings.monitor = "";
        } else if (mv == "extend_auto") {
            st->settings.display_mode = "extend";
            st->settings.monitor = "auto";
        } else {
            st->settings.display_mode = "extend";
            st->settings.monitor = mv;
        }
    }

    int pos_idx = static_cast<int>(SendMessageW(st->cmb_pos, CB_GETCURSEL, 0, 0));
    st->settings.sync_wallpaper = SendMessageW(st->chk_wallpaper, BM_GETCHECK, 0, 0) == BST_CHECKED;
    st->settings.display_position = (pos_idx == 1) ? "left" : "right";

    std::string res_raw = wide_to_utf8(get_wnd_text(st->cmb_res));
    if (res_raw.find("native") != std::string::npos || res_raw.find("原生") != std::string::npos || res_raw.empty()) {
        st->settings.video.resolution = "native";
    } else {
        auto sp = res_raw.find(' ');
        st->settings.video.resolution = (sp == std::string::npos) ? res_raw : res_raw.substr(0, sp);
    }

    auto selected_value = [](HWND combo) {
        auto i = SendMessageW(combo, CB_GETCURSEL, 0, 0);
        return static_cast<int>(SendMessageW(combo, CB_GETITEMDATA, i, 0));
    };
    st->settings.video.fps = selected_value(st->cmb_fps);
    st->settings.video.force_120 = force_120_selected(st);
    st->settings.video.bitrate_mbps = selected_value(st->cmb_bitrate);

    if (!st->settings.video.validate(err)) {
        return false;
    }
    config::save_settings(st->settings);
    return true;
}

void add_tray_icon(AppUiState* st) {
    if (st->tray_added) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = st->hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = st->app_icon;
    wcscpy_s(nid.szTip, L"PadBridge C++ (USB + Wi-Fi iPad 显示器)");
    st->tray_added = (Shell_NotifyIconW(NIM_ADD, &nid) == TRUE);
}

void show_tray_balloon(AppUiState* st, const wchar_t* title, const wchar_t* info) {
    if (!st->tray_added) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = st->hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    wcscpy_s(nid.szInfoTitle, title);
    wcscpy_s(nid.szInfo, info);
    nid.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void remove_tray_icon(AppUiState* st) {
    if (!st->tray_added) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = st->hwnd;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    st->tray_added = false;
}

void toggle_connection(AppUiState* st) {
    if (st->controller.is_running()) {
        st->controller.stop();
        render_runtime_status(st, st->controller.status());
        return;
    }
    std::string err;
    if (!read_ui_into_settings(st, &err)) {
        MessageBoxW(st->hwnd, utf8_to_wide(err).c_str(), L"参数校验失败", MB_ICONWARNING | MB_OK);
        return;
    }
    if (!st->controller.start(st->settings, &err)) {
        MessageBoxW(st->hwnd, utf8_to_wide(err).c_str(), L"无法启动串流", MB_ICONWARNING | MB_OK);
        return;
    }
    update_controls_enabled(st);
}

void run_doctor_dialog(AppUiState* st) {
    encoder::MediaFoundationGuard mf;
    std::string enc_err;
    auto enc = encoder::create_h264_encoder(1280, 720, 60, 10000, &enc_err);
    auto mons = capture::enumerate_monitors();
    auto vs = vdd::query_status();
    bool mux = usbmux::service_reachable("127.0.0.1", 27015, 500);
    std::vector<usbmux::UsbDevice> usb_devs;
    std::string usb_err;
    bool usb_listed = mux && usbmux::list_devices(usb_devs, &usb_err, "127.0.0.1", 27015, 1000);

    std::wstring report = L"【PadBridge C++ 本机环境诊断】\r\n\r\n";
    report += L"1. H.264 视频编码器：\r\n   ";
    report += enc ? (L"可用 — " + utf8_to_wide(enc->name())) : (L"不可用 — " + utf8_to_wide(enc_err));
    report += L"\r\n\r\n2. 活动显示器 (" + std::to_wstring(mons.size()) + L" 块)：\r\n";
    for (const auto& m : mons) {
        report += L"   • " + utf8_to_wide(m.name) + L" (" + utf8_to_wide(m.friendly_name) + L") " +
                  std::to_wstring(m.w) + L"x" + std::to_wstring(m.h) + L" @" + std::to_wstring(m.refresh_hz) +
                  L"Hz" + (m.primary ? L" [主屏]" : L"") + (m.is_virtual ? L" [虚拟屏]" : L"") + L"\r\n";
    }
    report += L"\r\n3. 虚拟副屏组件 (Root\\MttVDD)：\r\n   ";
    if (vs.pnp_installed && vs.task_ready) {
        report += L"已就绪 (" + utf8_to_wide(vs.instance_id) + (vs.device_disabled ? L", 空闲已停靠)" : L", 已启用)");
    } else {
        report += vs.pnp_installed ? utf8_to_wide(vs.task_error) : L"未安装虚拟副屏驱动。";
        report += L"请点击主界面的“安装/修复虚拟副屏驱动”。";
    }
    report += L"\r\n\r\n4. Apple USB 通道 (usbmuxd 127.0.0.1:27015)：\r\n   ";
    if (!mux) {
        report += L"未检测到服务（若需 USB 有线连接，请安装 Apple Mobile Device Support；Wi-Fi 不受影响）";
    } else if (usb_listed) {
        report += L"服务正常，当前已识别 USB iPad 数量：" + std::to_wstring(usb_devs.size());
    } else {
        report += L"服务在线，查询状态：" + utf8_to_wide(usb_err);
    }

    MessageBoxW(st->hwnd, report.c_str(), L"PadBridge 诊断自检 (Doctor)", MB_ICONINFORMATION | MB_OK);
    refresh_vdd_banner(st);
}

void trigger_vdd_install(AppUiState* st) {
    auto vs = vdd::query_status();
    if (vs.is_admin) {
        std::string err;
        SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        bool ok = vdd::install_or_repair_driver(true, &err);
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        refresh_vdd_banner(st);
        if (ok) {
            MessageBoxW(st->hwnd, L"虚拟副屏驱动与免提权计划任务已配置完成！现在可以直接使用“扩展屏幕”模式。",
                        L"安装成功", MB_ICONINFORMATION | MB_OK);
        } else {
            MessageBoxW(st->hwnd, utf8_to_wide(err).c_str(), L"安装失败", MB_ICONERROR | MB_OK);
        }
        return;
    }

    wchar_t exe_path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.hwnd = st->hwnd;
    sei.lpVerb = L"runas";
    sei.lpFile = exe_path;
    sei.lpParameters = L"install-display-driver --interactive";
    sei.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) {
        return;
    }
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 90000);
        DWORD code = 1;
        GetExitCodeProcess(sei.hProcess, &code);
        CloseHandle(sei.hProcess);
        refresh_vdd_banner(st);
        if (code == 0) {
            MessageBoxW(st->hwnd, L"虚拟副屏驱动配置成功！", L"扩展组件就绪", MB_ICONINFORMATION | MB_OK);
        } else {
            MessageBoxW(st->hwnd, L"虚拟副屏驱动未完成配置，请检查网络连接或系统驱动签名提示。",
                        L"扩展组件提示", MB_ICONWARNING | MB_OK);
        }
    }
}

void create_controls(AppUiState* st) {
    auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int x, int y, int w, int h,
                  int id = 0, DWORD ex = 0, Layout::Font font = Layout::Regular) {
        HWND hc = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style,
                                  x, y, w, h, st->hwnd, reinterpret_cast<HMENU>(static_cast<intptr_t>(id)),
                                  st->hinst, nullptr);
        st->layout.controls.push_back({hc, x, y, w, h, font});
        return hc;
    };
    auto label = [&](const wchar_t* text, int x, int y, int w, Layout::Font font = Layout::Regular, DWORD align = SS_LEFT) {
        return mk(L"STATIC", text, SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS | align,
                  x, y, w, 26, 0, 0, font);
    };
    st->title = label(L"PadBridge", 57, 15, 139, Layout::Brand);
    st->lbl_vdd = label(L"正在检查驱动与 USB 服务…", 202, 15, 434, Layout::Small, SS_RIGHT);
    st->status = mk(L"BUTTON", L"连接详情", BS_OWNERDRAW | WS_TABSTOP, 18, 56, 620, 150, IDC_STATUS);

    label(L"连接与显示", 36, 226, 107, Layout::Heading);
    st->lbl_wallpaper = label(L"", 146, 226, 337, Layout::Small, SS_RIGHT);
    st->chk_wallpaper = mk(L"BUTTON", L"同步主屏壁纸", BS_AUTOCHECKBOX | WS_TABSTOP,
                           501, 226, 119, 26, IDC_SYNC_WALLPAPER);
    SendMessageW(st->chk_wallpaper, BM_SETCHECK, st->settings.sync_wallpaper ? BST_CHECKED : BST_UNCHECKED, 0);

    constexpr DWORD drop = CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL;
    label(L"传输通道", 36, 260, 76);
    st->cmb_transport = mk(L"COMBOBOX", L"", drop, 116, 260, 504, 200, IDC_CMB_TRANSPORT);
    for (auto text : {L"自动  ·  优先 USB，拔线后切换至 Wi-Fi", L"仅 USB  ·  使用 Apple 数据线", L"仅 Wi-Fi  ·  自动搜索或指定地址"}) {
        SendMessageW(st->cmb_transport, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
    }
    int tr_sel = (st->settings.transport_mode == transport::Mode::Usb) ? 1 :
                 (st->settings.transport_mode == transport::Mode::Wifi) ? 2 : 0;
    SendMessageW(st->cmb_transport, CB_SETCURSEL, tr_sel, 0);

    label(L"iPad 地址", 36, 300, 76);
    st->edt_wifi = mk(L"EDIT", utf8_to_wide(st->settings.wifi_address).c_str(),
                      ES_AUTOHSCROLL | WS_TABSTOP, 116, 300, 386, 26, IDC_EDT_WIFI_IP, WS_EX_CLIENTEDGE);
    SendMessageW(st->edt_wifi, 0x1501 /* EM_SETCUEBANNER */, FALSE,
                 reinterpret_cast<LPARAM>(L"留空自动搜索，或填写 IP 地址和端口"));
    st->btn_discover = mk(L"BUTTON", L"搜索 iPad", BS_PUSHBUTTON | WS_TABSTOP, 512, 299, 108, 28, IDC_BTN_DISCOVER);

    label(L"显示模式", 36, 340, 76);
    st->cmb_mode = mk(L"COMBOBOX", L"", drop, 116, 340, 275, 200, IDC_CMB_MODE);
    st->mode_values.clear();
    SendMessageW(st->cmb_mode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"扩展屏幕  ·  自动创建和回收副屏"));
    st->mode_values.push_back("extend_auto");
    SendMessageW(st->cmb_mode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"镜像主屏  ·  保持主屏分辨率"));
    st->mode_values.push_back("mirror");
    for (const auto& m : capture::enumerate_monitors()) {
        if (!m.primary) {
            std::wstring item = L"使用已有副屏 " + utf8_to_wide(m.name) + L" (" +
                                std::to_wstring(m.w) + L"x" + std::to_wstring(m.h) + L")";
            SendMessageW(st->cmb_mode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.c_str()));
            st->mode_values.push_back(m.name);
        }
    }
    int mode_sel = (st->settings.display_mode == "mirror") ? 1 : 0;
    if (st->settings.display_mode == "extend" && !st->settings.monitor.empty() && st->settings.monitor != "auto") {
        for (size_t i = 2; i < st->mode_values.size(); ++i) {
            if (_stricmp(st->mode_values[i].c_str(), st->settings.monitor.c_str()) == 0) {
                mode_sel = static_cast<int>(i);
                break;
            }
        }
    }
    SendMessageW(st->cmb_mode, CB_SETCURSEL, mode_sel, 0);

    label(L"副屏位置", 412, 340, 70);
    st->cmb_pos = mk(L"COMBOBOX", L"", drop, 486, 340, 134, 160, IDC_CMB_POS);
    SendMessageW(st->cmb_pos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"主屏右侧"));
    SendMessageW(st->cmb_pos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"主屏左侧"));
    SendMessageW(st->cmb_pos, CB_SETCURSEL, (st->settings.display_position == "left") ? 1 : 0, 0);

    label(L"画面设置", 36, 403, 110, Layout::Heading);
    label(L"自动码率：USB 24 Mbps    /    Wi-Fi 10 Mbps", 253, 403, 367, Layout::Small, SS_RIGHT);
    label(L"分辨率", 36, 437, 70);
    st->cmb_res = mk(L"COMBOBOX", L"", CBS_DROPDOWN | WS_TABSTOP | WS_VSCROLL, 116, 437, 144, 240, IDC_CMB_RES);
    const wchar_t* res_items[] = {
        L"iPad 原生",
        L"2732x2048",
        L"2388x1668",
        L"2360x1640",
        L"2224x1668",
        L"2048x1536",
        L"1920x1440",
        L"1920x1080",
        L"1600x1200",
        L"1280x960"
    };
    for (const wchar_t* r : res_items) {
        SendMessageW(st->cmb_res, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(r));
    }
    if (st->settings.video.resolution == "native") {
        SendMessageW(st->cmb_res, CB_SETCURSEL, 0, 0);
    } else {
        SetWindowTextW(st->cmb_res, utf8_to_wide(st->settings.video.resolution).c_str());
    }

    label(L"帧率", 278, 437, 40);
    st->cmb_fps = mk(L"COMBOBOX", L"", drop, 319, 437, 118, 200, IDC_CMB_FPS);
    label(L"码率", 456, 437, 40);
    st->cmb_bitrate = mk(L"COMBOBOX", L"", drop, 497, 437, 123, 220, IDC_CMB_BITRATE);
    // Preserve exact CLI settings (e.g. 75 FPS or 12 Mbps) across GUI reconnects.
    auto choices = [](HWND combo, std::vector<int> options, int selected, const wchar_t* unit) {
        if (std::find(options.begin(), options.end(), selected) == options.end()) options.push_back(selected);
        for (int value : options) {
            std::wstring text = value ? std::to_wstring(value) + unit : L"自动";
            auto index = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
            SendMessageW(combo, CB_SETITEMDATA, index, value);
            if (value == selected) SendMessageW(combo, CB_SETCURSEL, index, 0);
        }
    };
    choices(st->cmb_fps, {120, 90, 60, 30}, st->settings.video.fps, L" FPS");
    st->force_120_index = SendMessageW(st->cmb_fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"强制 120 FPS"));
    if (st->force_120_index >= 0) {
        SendMessageW(st->cmb_fps, CB_SETITEMDATA, st->force_120_index, 120);
        if (st->settings.video.force_120) SendMessageW(st->cmb_fps, CB_SETCURSEL, st->force_120_index, 0);
    }
    choices(st->cmb_bitrate, {0, 35, 24, 16, 10, 6}, st->settings.video.bitrate_mbps, L" Mbps");

    st->btn_connect = mk(L"BUTTON", L"连接 iPad", BS_OWNERDRAW | WS_TABSTOP, 462, 494, 176, 36, IDC_BTN_CONNECT);
    st->btn_vdd = mk(L"BUTTON", L"安装/修复虚拟副屏驱动", BS_PUSHBUTTON | WS_TABSTOP, 18, 494, 175, 36, IDC_BTN_VDD);
    mk(L"BUTTON", L"环境诊断", BS_PUSHBUTTON | WS_TABSTOP, 202, 494, 101, 36, IDC_BTN_DOCTOR);
    mk(L"BUTTON", L"退出程序", BS_PUSHBUTTON | WS_TABSTOP, 312, 494, 101, 36, IDC_BTN_QUIT);

    render_runtime_status(st, st->controller.status());
}

void start_async_discover(AppUiState* st) {
    if (st->discovering) return;
    st->discovering = true;
    SetWindowTextW(st->btn_discover, L"搜索中…");
    EnableWindow(st->btn_discover, FALSE);

    HWND target_hwnd = st->hwnd;
    std::thread([target_hwnd]() {
        auto* list = new std::vector<mdns::DiscoveredReceiver>(mdns::discover(2200));
        if (!PostMessageW(target_hwnd, WM_APP_DISCOVERED, 0, reinterpret_cast<LPARAM>(list))) {
            delete list;
        }
    }).detach();
}

LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<AppUiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            st = reinterpret_cast<AppUiState*>(cs->lpCreateParams);
            st->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));

            create_controls(st);
            SetPropW(hwnd, kHighFpsUi, st->cmb_fps);
            refresh_vdd_banner(st);
            st->layout.resize(hwnd, GetDpiForWindow(hwnd));
            add_tray_icon(st);

            st->controller.set_callback([hwnd](const session::RuntimeStatus&) {
                PostMessageW(hwnd, WM_APP_STATUS, 0, 0);
            });
            return 0;
        }

        case WM_DPICHANGED:
            if (st) st->layout.resize(hwnd, HIWORD(wp), reinterpret_cast<RECT*>(lp));
            return 0;

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            if (!st) break;
            HDC dc = reinterpret_cast<HDC>(wp);
            auto child = reinterpret_cast<HWND>(lp);
            const bool header = child == st->title || child == st->lbl_vdd;
            auto font = reinterpret_cast<HFONT>(SendMessageW(child, WM_GETFONT, 0, 0));
            SetTextColor(dc, font == st->layout.fonts[Layout::Small] ? kMuted : kText);
            const auto bg = header ? kBackground : RGB(255, 255, 255);
            SetBkColor(dc, bg);
            SetDCBrushColor(dc, bg);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }

        case WM_ERASEBKGND:
            if (!st) break;
            st->layout.background(hwnd, reinterpret_cast<HDC>(wp), st->app_icon);
            return 1;

        case WM_DRAWITEM: {
            if (!st) break;
            const auto& di = *reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            if (wp == IDC_STATUS) st->layout.draw_status(di, st->dashboard);
            else if (wp == IDC_BTN_CONNECT) st->layout.draw_connect(di, st->controller.is_running());
            else break;
            return TRUE;
        }

        case WM_COMMAND: {
            if (!st) break;
            int id = LOWORD(wp);
            if (id == IDC_STATUS) {
                const auto text = st->dashboard.details;
                MessageBoxW(hwnd, text.c_str(), L"PadBridge · 连接详情", MB_OK | MB_ICONINFORMATION);
                return 0;
            }
            if ((id == IDC_CMB_MODE || id == IDC_CMB_TRANSPORT || id == IDC_CMB_FPS) && HIWORD(wp) == CBN_SELCHANGE) {
                render_runtime_status(st, st->controller.status());
                return 0;
            }
            if (id == IDC_BTN_CONNECT || id == IDM_TRAY_TOGGLE) {
                toggle_connection(st);
                return 0;
            }
            if (id == IDC_BTN_DISCOVER) {
                start_async_discover(st);
                return 0;
            }
            if (id == IDC_BTN_VDD) {
                trigger_vdd_install(st);
                return 0;
            }
            if (id == IDC_BTN_DOCTOR) {
                run_doctor_dialog(st);
                return 0;
            }
            if (id == IDM_TRAY_SHOW) {
                ShowWindow(hwnd, SW_SHOW);
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
                return 0;
            }
            if (id == IDC_BTN_QUIT || id == IDM_TRAY_EXIT) {
                st->controller.stop();
                remove_tray_icon(st);
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }

        case WM_APP_STATUS: {
            if (st) {
                render_runtime_status(st, st->controller.status());
            }
            return 0;
        }

        case WM_APP_DISCOVERED: {
            auto* list = reinterpret_cast<std::vector<mdns::DiscoveredReceiver>*>(lp);
            if (st) {
                st->discovering = false;
                SetWindowTextW(st->btn_discover, L"搜索 iPad");
                update_controls_enabled(st);

                if (!list || list->empty()) {
                    MessageBoxW(hwnd,
                                L"未在当前局域网发现 OpenDisplay 接收端。\r\n\r\n"
                                L"请确认：\r\n"
                                L"1. iPad 与电脑处于同一 Wi-Fi（未开启路由器 AP 隔离）；\r\n"
                                L"2. iPad 已打开 OpenDisplay 并授予“本地网络”权限；\r\n"
                                L"3. 也可以直接在输入框手动填写 iPad 的 IP:9000。",
                                L"局域网搜索结果", MB_ICONINFORMATION | MB_OK);
                } else {
                    const auto& first = list->front();
                    SetWindowTextW(st->edt_wifi, utf8_to_wide(first.endpoint()).c_str());
                    std::wstring msg_txt = L"已发现 " + std::to_wstring(list->size()) + L" 台 OpenDisplay 设备，已自动填入：\r\n\r\n";
                    for (const auto& r : *list) {
                        msg_txt += L"• " + utf8_to_wide(r.name) + L"  (" + utf8_to_wide(r.endpoint()) + L")\r\n";
                    }
                    MessageBoxW(hwnd, msg_txt.c_str(), L"发现 iPad", MB_ICONINFORMATION | MB_OK);
                }
            }
            delete list;
            return 0;
        }

        case WM_APP_SHOW_SELF: {
            ShowWindow(hwnd, SW_SHOW);
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
            return 0;
        }

        case WM_APP_TRAY: {
            if (!st) break;
            if (lp == WM_LBUTTONDBLCLK || lp == WM_LBUTTONUP) {
                ShowWindow(hwnd, SW_SHOW);
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
                return 0;
            }
            if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                POINT pt{};
                GetCursorPos(&pt);
                HMENU menu = CreatePopupMenu();
                AppendMenuW(menu, MF_STRING, IDM_TRAY_SHOW, L"显示主窗口");
                AppendMenuW(menu, MF_STRING, IDM_TRAY_TOGGLE,
                            st->controller.is_running() ? L"断开 iPad 连接" : L"连接 iPad");
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"退出 PadBridge");
                SetForegroundWindow(hwnd);
                TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
                DestroyMenu(menu);
                return 0;
            }
            break;
        }

        case WM_CLOSE: {
            // Matching PadBridge UX: clicking [X] hides to system tray while keeping active stream alive!
            if (st && st->tray_added) {
                ShowWindow(hwnd, SW_HIDE);
                if (!st->tray_balloon_shown) {
                    show_tray_balloon(st, L"PadBridge 已最小化到托盘",
                                      L"串流在后台继续保持；右键托盘图标或点击“退出程序”可完全退出。");
                    st->tray_balloon_shown = true;
                }
                return 0;
            }
            if (st) st->controller.stop();
            DestroyWindow(hwnd);
            return 0;
        }

        case WM_DESTROY: {
            RemovePropW(hwnd, kHighFpsUi);
            if (st) {
                st->controller.stop();
                remove_tray_icon(st);
            }
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int run_gui(HINSTANCE hInstance) {
    HANDLE single_mutex = nullptr;
    for (;;) {
        // Don't enter orphan recovery if another GUI owns the display, even
        // when that GUI is elevated and we cannot open its mutex for write.
        single_mutex = CreateMutexW(nullptr, FALSE, kMutexName);
        const DWORD error = GetLastError();
        if (single_mutex && error != ERROR_ALREADY_EXISTS) break;
        if (single_mutex) CloseHandle(single_mutex); // allow the old instance to exit before Retry

        HWND existing = FindWindowW(kWindowClass, nullptr);
        bool old_gui = existing && GetDlgItem(existing, IDC_BTN_CONNECT) && !GetPropW(existing, kHighFpsUi);
        if (!old_gui && existing && PostMessageW(existing, WM_APP_SHOW_SELF, 0, 0)) return 0;

        const wchar_t* text = old_gui
            ? L"旧版 PadBridge 仍在运行，无法使用「强制 120 FPS」。\n\n请右键任务栏托盘里的 PadBridge，选择「退出 PadBridge」，再点「重试」启动新版。点击 × 只会隐藏窗口。\n\n如需保持当前连接，请点「取消」。"
            : L"无法启动独立的 PadBridge 窗口。请确认其他实例已从托盘退出后重试。";
        if (MessageBoxW(nullptr, text, L"PadBridge · 启动提示",
                        MB_RETRYCANCEL | MB_ICONINFORMATION) != IDRETRY) return 0;
    }

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);

    vdd::recover_orphan();

    AppUiState state;
    state.hinst = hInstance;
    state.app_icon = create_padbridge_icon();
    state.settings = config::load_settings();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = main_wnd_proc;
    wc.hInstance = hInstance;
    wc.hIcon = state.app_icon;
    wc.hIconSm = state.app_icon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CLIPCHILDREN | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    HWND hwnd = CreateWindowExW(0, kWindowClass,
                                L"PadBridge  —  iPad 显示器",
                                style,
                                CW_USEDEFAULT, CW_USEDEFAULT, 640, 550,
                                nullptr, nullptr, hInstance, &state);
    if (!hwnd) {
        if (single_mutex) CloseHandle(single_mutex);
        return 1;
    }

    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (state.app_icon) DestroyIcon(state.app_icon);
    if (single_mutex) CloseHandle(single_mutex);
    return static_cast<int>(msg.wParam);
}

} // namespace pb::ui
