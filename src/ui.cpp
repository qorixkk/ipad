#include "ui.hpp"
#include "capture.hpp"
#include "config.hpp"
#include "encoder.hpp"
#include "mdns.hpp"
#include "session.hpp"
#include "usbmux.hpp"
#include "virtual_display.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace pb::ui {

namespace {

constexpr wchar_t kWindowClass[] = L"PadBridgeCppMainWindow";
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

    IDC_BTN_CONNECT   = 1020,
    IDC_BTN_VDD       = 1021,
    IDC_BTN_DOCTOR    = 1022,
    IDC_BTN_QUIT      = 1023,

    IDM_TRAY_SHOW     = 2001,
    IDM_TRAY_TOGGLE   = 2002,
    IDM_TRAY_EXIT     = 2003
};

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (len <= 1) return {};
    std::wstring out(static_cast<size_t>(len - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
    return out;
}

std::string wide_to_utf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, out.data(), len, nullptr, nullptr);
    return out;
}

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
    HFONT font_regular = nullptr;
    HFONT font_bold = nullptr;
    HBRUSH bg_brush = nullptr;
    HICON app_icon = nullptr;
    int dpi = 96;

    HWND cmb_transport = nullptr;
    HWND edt_wifi = nullptr;
    HWND btn_discover = nullptr;
    HWND cmb_mode = nullptr;
    HWND cmb_pos = nullptr;
    HWND cmb_res = nullptr;
    HWND cmb_fps = nullptr;
    HWND cmb_bitrate = nullptr;

    HWND lbl_state = nullptr;
    HWND lbl_device = nullptr;
    HWND lbl_pipeline = nullptr;
    HWND lbl_perf = nullptr;
    HWND lbl_vdd = nullptr;

    HWND btn_connect = nullptr;
    HWND btn_vdd = nullptr;
    HWND btn_doctor = nullptr;
    HWND btn_quit = nullptr;

    bool tray_added = false;
    bool tray_balloon_shown = false;
    bool discovering = false;

    std::vector<std::string> mode_values; // "extend", "mirror", or "\\.\DISPLAYx"
    config::AppSettings settings;
    session::StreamController controller;

    int S(int px) const { return MulDiv(px, dpi, 96); }
};

void refresh_vdd_banner(AppUiState* st) {
    if (!st || !st->lbl_vdd) return;
    auto vs = vdd::query_status();
    bool mux = usbmux::service_reachable("127.0.0.1", 27015, 250);

    std::wstring text = L"组件就绪度：虚拟副屏驱动 ";
    if (vs.pnp_installed && vs.task_ready) {
        text += L"[已就绪]";
    } else if (vs.pnp_installed) {
        text += L"[已安装驱动，待配置免提权计划任务]";
    } else {
        text += L"[未安装 - 点击下方按钮一键配置]";
    }
    text += L"  |  Apple USB 服务 (usbmuxd) ";
    text += mux ? L"[运行中]" : L"[未检测到，仍可用 Wi-Fi]";
    SetWindowTextW(st->lbl_vdd, text.c_str());
}

void update_controls_enabled(AppUiState* st) {
    bool running = st->controller.is_running();
    EnableWindow(st->cmb_transport, !running);
    EnableWindow(st->edt_wifi, !running);
    EnableWindow(st->btn_discover, !running && !st->discovering);
    EnableWindow(st->cmb_mode, !running);
    EnableWindow(st->cmb_pos, !running);
    EnableWindow(st->cmb_res, !running);
    EnableWindow(st->cmb_fps, !running);
    EnableWindow(st->cmb_bitrate, !running);
    EnableWindow(st->btn_vdd, !running);

    SetWindowTextW(st->btn_connect, running ? L"断开连接" : L"连接 iPad");
}

void render_runtime_status(AppUiState* st, const session::RuntimeStatus& rs) {
    std::wstring headline;
    if (rs.state == "streaming") {
        headline = L"● 正在串流  —  " + utf8_to_wide(rs.endpoint_label);
    } else if (rs.state == "reconnecting") {
        headline = L"↻ 断线自动重连中 (#" + std::to_wstring(rs.reconnect_count) + L")  —  " + utf8_to_wide(rs.message);
    } else if (rs.state == "dialing") {
        headline = L"… 正在握手连接  —  " + utf8_to_wide(rs.message);
    } else if (rs.state == "problem") {
        headline = L"✖ 错误  —  " + utf8_to_wide(rs.message);
    } else {
        headline = L"○ 未连接（空闲零采集零编码占用）";
    }
    SetWindowTextW(st->lbl_state, headline.c_str());

    if (rs.panel_w > 0 && rs.panel_h > 0) {
        wchar_t buf[256];
        std::swprintf(buf, 256, L"接收端：%ls (%dx%d)   |   源屏幕：%ls (%dx%d) -> 传输：%dx%d @ %d FPS",
                      utf8_to_wide(rs.device_name).c_str(), rs.panel_w, rs.panel_h,
                      utf8_to_wide(rs.capture_monitor).c_str(), rs.capture_w, rs.capture_h,
                      rs.stream_w, rs.stream_h, rs.target_fps);
        SetWindowTextW(st->lbl_device, buf);
    } else {
        SetWindowTextW(st->lbl_device, L"接收端：等待 iPad OpenDisplay 握手…");
    }

    if (!rs.encoder_name.empty()) {
        wchar_t buf[256];
        std::swprintf(buf, 256, L"采集后端：%ls   |   编码器：%ls   |   目标码率：%.1f Mbps",
                      utf8_to_wide(rs.capture_backend).c_str(),
                      utf8_to_wide(rs.encoder_name).c_str(),
                      rs.bitrate_kbps / 1000.0);
        SetWindowTextW(st->lbl_pipeline, buf);
    } else {
        SetWindowTextW(st->lbl_pipeline, L"采集与编码管线：未启动");
    }

    if (rs.state == "streaming") {
        wchar_t buf[256];
        std::swprintf(buf, 256,
                      L"实时发送帧率：%.1f FPS   |   耗时 — 采集 %.2f ms · 编码 %.2f ms · 发送 %.2f ms · 排队 %.2f ms",
                      rs.timings.actual_fps,
                      rs.timings.capture_avg_ms,
                      rs.timings.encode_avg_ms,
                      rs.timings.send_avg_ms,
                      rs.timings.queue_avg_ms);
        SetWindowTextW(st->lbl_perf, buf);
    } else {
        SetWindowTextW(st->lbl_perf, L"实时发送帧率：-- FPS   |   耗时：--");
    }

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
    st->settings.display_position = (pos_idx == 1) ? "left" : "right";

    std::string res_raw = wide_to_utf8(get_wnd_text(st->cmb_res));
    if (res_raw.find("native") != std::string::npos || res_raw.find("原生") != std::string::npos || res_raw.empty()) {
        st->settings.video.resolution = "native";
    } else {
        auto sp = res_raw.find(' ');
        st->settings.video.resolution = (sp == std::string::npos) ? res_raw : res_raw.substr(0, sp);
    }

    const int fps_choices[] = {120, 90, 60, 30};
    int fps_idx = static_cast<int>(SendMessageW(st->cmb_fps, CB_GETCURSEL, 0, 0));
    if (fps_idx >= 0 && fps_idx < 4) {
        st->settings.video.fps = fps_choices[fps_idx];
    } else {
        int custom_fps = std::atoi(wide_to_utf8(get_wnd_text(st->cmb_fps)).c_str());
        st->settings.video.fps = (custom_fps >= 15 && custom_fps <= 120) ? custom_fps : 60;
    }

    const int br_choices[] = {0, 35, 24, 16, 10, 6};
    int br_idx = static_cast<int>(SendMessageW(st->cmb_bitrate, CB_GETCURSEL, 0, 0));
    if (br_idx >= 0 && br_idx < 6) {
        st->settings.video.bitrate_mbps = br_choices[br_idx];
    } else {
        st->settings.video.bitrate_mbps = 0;
    }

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
        report += L"未就绪（点击主界面“安装/修复虚拟副屏驱动”可一键安装）";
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
    auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int x, int y, int w, int h, int id = 0, DWORD ex = 0) {
        HWND hc = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style,
                                  st->S(x), st->S(y), st->S(w), st->S(h),
                                  st->hwnd, reinterpret_cast<HMENU>(static_cast<intptr_t>(id)), st->hinst, nullptr);
        SendMessageW(hc, WM_SETFONT, reinterpret_cast<WPARAM>(st->font_regular), TRUE);
        return hc;
    };

    // Header title
    HWND title = mk(L"STATIC", L"PadBridge C++  ·  iPad 双通道低延迟显示器 (OpenDisplay)", SS_LEFT, 18, 14, 580, 24);
    SendMessageW(title, WM_SETFONT, reinterpret_cast<WPARAM>(st->font_bold), TRUE);
    st->lbl_vdd = mk(L"STATIC", L"正在检查驱动与 USB 服务…", SS_LEFT, 18, 40, 580, 20);

    // Group 1: Connection & Dual-Channel Transport
    HWND g1 = mk(L"BUTTON", L" 连接与双通道设置 ", BS_GROUPBOX, 16, 68, 588, 152);
    SendMessageW(g1, WM_SETFONT, reinterpret_cast<WPARAM>(st->font_bold), TRUE);

    mk(L"STATIC", L"传输通道：", SS_LEFT, 32, 97, 85, 22);
    st->cmb_transport = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 120, 93, 464, 200, IDC_CMB_TRANSPORT);
    SendMessageW(st->cmb_transport, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"自动双通道 (USB 有线优先 + 拔线自动切 Wi-Fi / 自动重连)"));
    SendMessageW(st->cmb_transport, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"仅 USB 有线 (通过 Apple usbmuxd 零路由延迟)"));
    SendMessageW(st->cmb_transport, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"仅 Wi-Fi 无线 (同一局域网 mDNS 自动发现或指定 IP)"));
    int tr_sel = (st->settings.transport_mode == transport::Mode::Usb) ? 1 :
                 (st->settings.transport_mode == transport::Mode::Wifi) ? 2 : 0;
    SendMessageW(st->cmb_transport, CB_SETCURSEL, tr_sel, 0);

    mk(L"STATIC", L"iPad 地址：", SS_LEFT, 32, 134, 85, 22);
    st->edt_wifi = mk(L"EDIT", utf8_to_wide(st->settings.wifi_address).c_str(),
                      ES_AUTOHSCROLL | WS_TABSTOP, 120, 130, 344, 26, IDC_EDT_WIFI_IP, WS_EX_CLIENTEDGE);
    SendMessageW(st->edt_wifi, 0x1501 /* EM_SETCUEBANNER */, FALSE,
                 reinterpret_cast<LPARAM>(L"留空自动 mDNS 搜索，或填如 192.168.1.25:9000"));
    st->btn_discover = mk(L"BUTTON", L"搜索 iPad", BS_PUSHBUTTON | WS_TABSTOP, 474, 129, 110, 28, IDC_BTN_DISCOVER);

    mk(L"STATIC", L"显示模式：", SS_LEFT, 32, 173, 85, 22);
    st->cmb_mode = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 120, 169, 250, 200, IDC_CMB_MODE);
    st->mode_values.clear();
    SendMessageW(st->cmb_mode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"扩展屏幕 (自动创建/回收虚拟副屏)"));
    st->mode_values.push_back("extend_auto");
    SendMessageW(st->cmb_mode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"镜像电脑主屏 (不改变主屏分辨率)"));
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

    mk(L"STATIC", L"副屏位置：", SS_LEFT, 386, 173, 76, 22);
    st->cmb_pos = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 464, 169, 120, 160, IDC_CMB_POS);
    SendMessageW(st->cmb_pos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"主屏右侧"));
    SendMessageW(st->cmb_pos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"主屏左侧"));
    SendMessageW(st->cmb_pos, CB_SETCURSEL, (st->settings.display_position == "left") ? 1 : 0, 0);

    // Group 2: Video & Hardware Encoding Options
    HWND g2 = mk(L"BUTTON", L" 画面与硬件编码参数 ", BS_GROUPBOX, 16, 230, 588, 78);
    SendMessageW(g2, WM_SETFONT, reinterpret_cast<WPARAM>(st->font_bold), TRUE);

    mk(L"STATIC", L"分辨率：", SS_LEFT, 32, 261, 65, 22);
    st->cmb_res = mk(L"COMBOBOX", L"", CBS_DROPDOWN | WS_TABSTOP, 96, 257, 170, 240, IDC_CMB_RES);
    const wchar_t* res_items[] = {
        L"native (iPad 原生)",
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

    mk(L"STATIC", L"帧率：", SS_LEFT, 280, 261, 46, 22);
    st->cmb_fps = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 326, 257, 92, 180, IDC_CMB_FPS);
    SendMessageW(st->cmb_fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"120 FPS"));
    SendMessageW(st->cmb_fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"90 FPS"));
    SendMessageW(st->cmb_fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"60 FPS"));
    SendMessageW(st->cmb_fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"30 FPS"));
    int fps_sel = (st->settings.video.fps >= 110) ? 0 :
                  (st->settings.video.fps >= 85)  ? 1 :
                  (st->settings.video.fps <= 35)  ? 3 : 2;
    SendMessageW(st->cmb_fps, CB_SETCURSEL, fps_sel, 0);

    mk(L"STATIC", L"码率：", SS_LEFT, 430, 261, 46, 22);
    st->cmb_bitrate = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 476, 257, 108, 200, IDC_CMB_BITRATE);
    SendMessageW(st->cmb_bitrate, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"自动 (24/10M)"));
    SendMessageW(st->cmb_bitrate, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"35 Mbps"));
    SendMessageW(st->cmb_bitrate, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"24 Mbps"));
    SendMessageW(st->cmb_bitrate, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"16 Mbps"));
    SendMessageW(st->cmb_bitrate, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"10 Mbps"));
    SendMessageW(st->cmb_bitrate, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"6 Mbps"));
    int br_sel = 0;
    if (st->settings.video.bitrate_mbps >= 30) br_sel = 1;
    else if (st->settings.video.bitrate_mbps >= 20) br_sel = 2;
    else if (st->settings.video.bitrate_mbps >= 14) br_sel = 3;
    else if (st->settings.video.bitrate_mbps >= 9) br_sel = 4;
    else if (st->settings.video.bitrate_mbps > 0) br_sel = 5;
    SendMessageW(st->cmb_bitrate, CB_SETCURSEL, br_sel, 0);

    // Group 3: Live Telemetry
    HWND g3 = mk(L"BUTTON", L" 实时连接状态与遥测 ", BS_GROUPBOX, 16, 318, 588, 128);
    SendMessageW(g3, WM_SETFONT, reinterpret_cast<WPARAM>(st->font_bold), TRUE);

    st->lbl_state = mk(L"STATIC", L"○ 未连接", SS_LEFT, 32, 344, 554, 22);
    SendMessageW(st->lbl_state, WM_SETFONT, reinterpret_cast<WPARAM>(st->font_bold), TRUE);
    st->lbl_device   = mk(L"STATIC", L"接收端：等待连接…", SS_LEFT, 32, 369, 554, 20);
    st->lbl_pipeline = mk(L"STATIC", L"采集与编码管线：未启动", SS_LEFT, 32, 392, 554, 20);
    st->lbl_perf     = mk(L"STATIC", L"实时发送帧率：-- FPS   |   耗时：--", SS_LEFT, 32, 415, 554, 20);

    // Bottom Action Buttons
    st->btn_connect = mk(L"BUTTON", L"连接 iPad", BS_DEFPUSHBUTTON | WS_TABSTOP, 16, 460, 170, 36, IDC_BTN_CONNECT);
    SendMessageW(st->btn_connect, WM_SETFONT, reinterpret_cast<WPARAM>(st->font_bold), TRUE);

    st->btn_vdd    = mk(L"BUTTON", L"安装/修复虚拟副屏驱动", BS_PUSHBUTTON | WS_TABSTOP, 198, 460, 184, 36, IDC_BTN_VDD);
    st->btn_doctor = mk(L"BUTTON", L"环境诊断 (Doctor)", BS_PUSHBUTTON | WS_TABSTOP, 394, 460, 124, 36, IDC_BTN_DOCTOR);
    st->btn_quit   = mk(L"BUTTON", L"退出程序", BS_PUSHBUTTON | WS_TABSTOP, 528, 460, 76, 36, IDC_BTN_QUIT);

    refresh_vdd_banner(st);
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

            HDC hdc = GetDC(hwnd);
            st->dpi = GetDeviceCaps(hdc, LOGPIXELSY);
            ReleaseDC(hwnd, hdc);

            LOGFONTW lf{};
            lf.lfHeight = -MulDiv(10, st->dpi, 72);
            lf.lfWeight = FW_NORMAL;
            lf.lfCharSet = DEFAULT_CHARSET;
            lf.lfQuality = CLEARTYPE_QUALITY;
            wcscpy_s(lf.lfFaceName, L"Microsoft YaHei UI");
            st->font_regular = CreateFontIndirectW(&lf);

            lf.lfWeight = FW_SEMIBOLD;
            st->font_bold = CreateFontIndirectW(&lf);

            st->bg_brush = CreateSolidBrush(RGB(249, 250, 252));

            // Resize client area cleanly for current monitor DPI
            RECT rc{0, 0, st->S(620), st->S(512)};
            AdjustWindowRectEx(&rc, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)), FALSE,
                               static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE)));
            SetWindowPos(hwnd, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                         SWP_NOMOVE | SWP_NOZORDER);

            create_controls(st);
            add_tray_icon(st);

            st->controller.set_callback([hwnd](const session::RuntimeStatus&) {
                PostMessageW(hwnd, WM_APP_STATUS, 0, 0);
            });
            return 0;
        }

        case WM_CTLCOLORSTATIC: {
            if (st && st->bg_brush) {
                HDC hdc = reinterpret_cast<HDC>(wp);
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, RGB(28, 32, 42));
                return reinterpret_cast<LRESULT>(st->bg_brush);
            }
            break;
        }

        case WM_ERASEBKGND: {
            if (st && st->bg_brush) {
                HDC hdc = reinterpret_cast<HDC>(wp);
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(hdc, &rc, st->bg_brush);
                return 1;
            }
            break;
        }

        case WM_COMMAND: {
            if (!st) break;
            int id = LOWORD(wp);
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
            if (st) {
                st->controller.stop();
                remove_tray_icon(st);
                if (st->font_regular) DeleteObject(st->font_regular);
                if (st->font_bold) DeleteObject(st->font_bold);
                if (st->bg_brush) DeleteObject(st->bg_brush);
            }
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int run_gui(HINSTANCE hInstance) {
    HANDLE single_mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (single_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(kWindowClass, nullptr);
        if (existing) {
            PostMessageW(existing, WM_APP_SHOW_SELF, 0, 0);
        }
        CloseHandle(single_mutex);
        return 0;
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

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    HWND hwnd = CreateWindowExW(0, kWindowClass,
                                L"PadBridge C++ — USB / Wi-Fi iPad 显示器",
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
