#include "ui.hpp"
#include "panel.hpp"
#include "encoder.hpp"
#include "mdns.hpp"

#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace pb::ui {

namespace {

constexpr UINT WM_APP_TRAY         = WM_APP + 10;
constexpr UINT WM_APP_STATUS       = WM_APP + 11;
constexpr UINT WM_APP_DISCOVERED   = WM_APP + 12;
constexpr UINT WM_APP_SHOW_SELF    = WM_APP + 13;
constexpr UINT WM_APP_VDD_FINISHED = WM_APP + 14;

enum MenuCmd : int {
    IDM_MORE_DETAILS   = 2101,
    IDM_MORE_WALLPAPER = 2102,
    IDM_MORE_VDD       = 2103,
    IDM_MORE_DOCTOR    = 2104,
    IDM_MORE_LOG_DIR   = 2105,
    IDM_MORE_HIDE_TRAY = 2106,
    IDM_MORE_QUIT      = 2107,

    IDM_TRAY_SHOW      = 2201,
    IDM_TRAY_TOGGLE    = 2202,
    IDM_TRAY_DETAILS   = 2203,
    IDM_TRAY_EXIT      = 2204
};

struct GdiplusSession {
    HRESULT com_hr = E_FAIL;
    ULONG_PTR token = 0;
    bool ok = false;

    GdiplusSession() {
        com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        Gdiplus::GdiplusStartupInput input;
        ok = (Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok);
    }
    ~GdiplusSession() {
        if (ok) {
            clear_font_cache();
            Gdiplus::GdiplusShutdown(token);
        }
        if (SUCCEEDED(com_hr)) {
            CoUninitialize();
        }
    }
};

struct VddInstallResult {
    bool ok = false;
    bool cancelled = false;
    std::wstring message;
};

int64_t epoch_ms_now() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

HICON create_fallback_icon() {
    Gdiplus::Bitmap bmp(64, 64, PixelFormat32bppARGB);
    {
        Gdiplus::Graphics g(&bmp);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        logo(g, 0.f, 0.f, 64.f);
    }
    HICON icon = nullptr;
    bmp.GetHICON(&icon);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

struct WindowController {
    HWND hwnd = nullptr;
    HINSTANCE hinst = nullptr;
    HWND input = nullptr;
    WNDPROC orig_edit_proc = nullptr;
    HFONT input_font = nullptr;
    HBRUSH input_bg = nullptr;
    HICON app_icon = nullptr;
    bool owns_icon = false;

    bool tray_added = false;
    bool tray_balloon_shown = false;
    bool selecting = false;
    bool in_menu = false;
    bool exiting = false;
    int pressed = NOHIT;

    PanelModel model;
    UiViewState view;
    session::StreamController controller;

    void repaint() const {
        if (hwnd && IsWindow(hwnd)) {
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    }

    void note(const std::wstring& msg, UINT flags = MB_OK | MB_ICONINFORMATION) const {
        MessageBoxW(hwnd, msg.c_str(), kAppTitle, flags);
    }

    void sync_status(int64_t sample_ms = 0) {
        model.update_runtime(controller.status(), controller.is_running(), sample_ms);
        if (hwnd && IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
            repaint();
        }
    }

    void add_tray_icon() {
        if (tray_added || !hwnd) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = 1;
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid.uCallbackMessage = WM_APP_TRAY;
        nid.hIcon = app_icon;
        wcscpy_s(nid.szTip, L"PadBridge — iPad 无线/有线副屏");
        tray_added = (Shell_NotifyIconW(NIM_ADD, &nid) == TRUE);
    }

    void show_tray_balloon(const wchar_t* title, const wchar_t* info) {
        if (!tray_added) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = 1;
        nid.uFlags = NIF_INFO;
        wcscpy_s(nid.szInfoTitle, title);
        wcscpy_s(nid.szInfo, info);
        nid.dwInfoFlags = NIIF_INFO;
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    void remove_tray_icon() {
        if (!tray_added) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        tray_added = false;
    }

    void restore_from_tray() {
        if (!hwnd) return;
        ShowWindow(hwnd, SW_SHOW);
        ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
        model.refresh_environment();
        sync_status(0);
    }

    void hide_to_tray() {
        if (!tray_added) {
            request_quit();
            return;
        }
        close_editor(false);
        view.reveal = false;
        ShowWindow(hwnd, SW_HIDE);
        if (!tray_balloon_shown) {
            show_tray_balloon(L"PadBridge 已隐藏到系统托盘",
                              L"后台串流会继续保持；点击托盘图标可重新打开控制面板，右键可完全退出。");
            tray_balloon_shown = true;
        }
    }

    void request_quit() {
        if (exiting) return;
        if (controller.is_running()) {
            int ans = MessageBoxW(hwnd,
                                  L"退出 PadBridge 会断开正在使用的 iPad 连接。确定退出？",
                                  kAppTitle,
                                  MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
            if (ans != IDYES) return;
        }
        exiting = true;
        close_editor(false);
        controller.stop();
        remove_tray_icon();
        DestroyWindow(hwnd);
    }

    void close_editor(bool commit) {
        if (!view.editing) return;
        view.editing = false;
        std::wstring err_msg;
        bool invalid = false;
        if (commit && input && !model.locked) {
            wchar_t raw[256]{};
            GetWindowTextW(input, raw, static_cast<int>(std::size(raw)));
            if (!model.apply_address(raw, &err_msg)) {
                invalid = true;
            }
        }
        if (input) ShowWindow(input, SW_HIDE);
        view.reveal = false;
        repaint();
        if (invalid && !err_msg.empty()) {
            note(err_msg, MB_OK | MB_ICONWARNING);
        }
    }

    void open_editor() {
        if (!input || model.locked) return;
        view.editing = true;
        const Box b = action_box(ADDRESS);
        SetWindowTextW(input, model.address.c_str());
        SetWindowPos(input, HWND_TOP,
                     view.px(b.x + 9.f), view.px(b.y + 7.f),
                     view.px(b.w - 18.f), view.px(23.f),
                     SWP_SHOWWINDOW);
        SendMessageW(input, EM_SETSEL, 0, -1);
        SetFocus(input);
        repaint();
    }

    int popup_menu(HMENU menu, float x, float y, bool right_align = false) {
        POINT pt = {view.px(x), view.px(y)};
        ClientToScreen(hwnd, &pt);
        in_menu = true;
        int choice = TrackPopupMenu(
            menu,
            TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | (right_align ? TPM_RIGHTALIGN : TPM_LEFTALIGN),
            pt.x, pt.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        in_menu = false;
        view.hover = NOHIT;
        repaint();
        return choice;
    }

    void choose_setting(int index) {
        if (index == 1) {
            model.rebuild_monitor_choices();
        }
        HMENU menu = CreatePopupMenu();
        for (int j = 0; j < static_cast<int>(model.options[index].size()); ++j) {
            AppendMenuW(menu, MF_STRING | (j == model.val[index] ? MF_CHECKED : 0),
                        100 + j, model.options[index][static_cast<size_t>(j)].c_str());
        }
        const Box b = field_box(index);
        int v = popup_menu(menu, b.x, b.y + b.h + 3.f);
        if (!v || v - 100 == model.val[index]) return;
        model.apply_choice(index, v - 100);
        repaint();
    }

    void start_async_discover() {
        if (model.discovering || model.locked) return;
        model.discovering = true;
        model.sync_derived_fields(false);
        repaint();

        HWND target = hwnd;
        std::thread([target]() {
            auto* list = new std::vector<mdns::DiscoveredReceiver>(mdns::discover(2200));
            if (!IsWindow(target) || !PostMessageW(target, WM_APP_DISCOVERED, 0, reinterpret_cast<LPARAM>(list))) {
                delete list;
            }
        }).detach();
    }

    void start_async_vdd_install() {
        if (model.installing_vdd || controller.is_running()) return;
        auto vs = vdd::query_status();
        model.installing_vdd = true;
        model.locked = true;
        model.sync_derived_fields(false);
        repaint();

        HWND target = hwnd;
        bool is_admin = vs.is_admin;
        std::thread([target, is_admin]() {
            auto* res = new VddInstallResult();
            if (is_admin) {
                std::string err;
                res->ok = vdd::install_or_repair_driver(true, &err);
                res->message = res->ok
                    ? L"虚拟副屏驱动与免提权计划任务已配置完成！现在可以直接点击「连接 iPad」使用扩展屏幕。"
                    : win::utf8_to_wide(err);
            } else {
                wchar_t exe_path[32768]{};
                GetModuleFileNameW(nullptr, exe_path, static_cast<DWORD>(std::size(exe_path)));
                SHELLEXECUTEINFOW sei{};
                sei.cbSize = sizeof(sei);
                sei.fMask = SEE_MASK_NOCLOSEPROCESS;
                sei.hwnd = target;
                sei.lpVerb = L"runas";
                sei.lpFile = exe_path;
                sei.lpParameters = L"install-display-driver --interactive";
                sei.nShow = SW_SHOWNORMAL;

                if (!ShellExecuteExW(&sei)) {
                    if (GetLastError() == ERROR_CANCELLED) {
                        res->cancelled = true;
                    } else {
                        res->message = L"未能启动管理员授权安装进程。";
                    }
                } else if (sei.hProcess) {
                    WaitForSingleObject(sei.hProcess, 90000);
                    DWORD code = 1;
                    GetExitCodeProcess(sei.hProcess, &code);
                    CloseHandle(sei.hProcess);
                    res->ok = (code == 0);
                    res->message = res->ok
                        ? L"虚拟副屏驱动配置成功！现在可以直接点击「连接 iPad」使用扩展屏幕。"
                        : L"虚拟副屏驱动未完成配置，请检查网络连接或系统驱动签名提示。";
                }
            }
            if (!IsWindow(target) || !PostMessageW(target, WM_APP_VDD_FINISHED, 0, reinterpret_cast<LPARAM>(res))) {
                delete res;
            }
        }).detach();
    }

    void run_doctor_dialog() {
        HCURSOR prev_cur = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        encoder::MediaFoundationGuard mf;
        std::string enc_err;
        auto enc = encoder::create_h264_encoder(1280, 720, 60, 10000, &enc_err);
        auto mons = capture::enumerate_monitors();
        model.refresh_environment();
        const auto& vs = model.vdd_status;
        std::vector<usbmux::UsbDevice> usb_devs;
        std::string usb_err;
        bool usb_listed = model.mux_ready && usbmux::list_devices(usb_devs, &usb_err, "127.0.0.1", 27015, 1000);
        SetCursor(prev_cur);

        std::wstring report = L"【PadBridge 本机环境诊断】\r\n\r\n";
        report += L"1. H.264 视频编码器：\r\n   ";
        report += enc ? (L"可用 — " + win::utf8_to_wide(enc->name())) : (L"不可用 — " + win::utf8_to_wide(enc_err));
        report += L"\r\n\r\n2. 活动显示器 (" + std::to_wstring(mons.size()) + L" 块)：\r\n";
        for (const auto& m : mons) {
            report += L"   • " + win::utf8_to_wide(m.name) + L" (" + win::utf8_to_wide(m.friendly_name) + L") " +
                      std::to_wstring(m.w) + L"×" + std::to_wstring(m.h) + L" @" + std::to_wstring(m.refresh_hz) +
                      L"Hz" + (m.primary ? L" [主屏]" : L"") + (m.is_virtual ? L" [虚拟屏]" : L"") + L"\r\n";
        }
        report += L"\r\n3. 虚拟副屏组件 (Root\\MttVDD)：\r\n   ";
        if (vs.pnp_installed && (vs.task_ready || vs.is_admin)) {
            report += L"已就绪 (" + win::utf8_to_wide(vs.instance_id) +
                      (vs.device_disabled ? L", 空闲已停靠)" : L", 已启用)");
        } else {
            report += vs.pnp_installed ? win::utf8_to_wide(vs.task_error) : L"未安装虚拟副屏驱动。";
            report += L"可在「更多工具」中选择“安装/修复虚拟副屏驱动”。";
        }
        report += L"\r\n\r\n4. Apple USB 通道 (usbmuxd 127.0.0.1:27015)：\r\n   ";
        if (!model.mux_ready) {
            report += L"未检测到服务（若需 USB 有线连接，请安装 Apple Mobile Device Support；Wi-Fi 不受影响）";
        } else if (usb_listed) {
            report += L"服务正常，当前已识别 USB iPad 数量：" + std::to_wstring(usb_devs.size());
        } else {
            report += L"服务在线，查询状态：" + win::utf8_to_wide(usb_err);
        }

        model.sync_derived_fields(false);
        repaint();
        MessageBoxW(hwnd, report.c_str(), L"PadBridge · 环境诊断", MB_ICONINFORMATION | MB_OK);
    }

    void toggle_connection() {
        if (controller.is_running()) {
            HCURSOR prev_cur = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
            controller.stop();
            SetCursor(prev_cur);
            sync_status(0);
            return;
        }

        close_editor(true);
        std::string err;
        if (!model.settings.video.validate(&err)) {
            note(win::utf8_to_wide(err), MB_OK | MB_ICONWARNING);
            return;
        }
        if (model.settings.auto_extend() && !vdd::is_available(&err)) {
            model.refresh_environment();
            model.sync_derived_fields(false);
            repaint();
            std::wstring prompt = win::utf8_to_wide(err) +
                                  L"\n\n是否现在自动安装或修复虚拟副屏驱动（需管理员授权）？";
            if (MessageBoxW(hwnd, prompt.c_str(), L"PadBridge · 虚拟副屏驱动",
                            MB_YESNO | MB_ICONQUESTION) == IDYES) {
                start_async_vdd_install();
            }
            return;
        }

        config::save_settings(model.settings);
        if (!controller.start(model.settings, &err)) {
            note(win::utf8_to_wide(err), MB_OK | MB_ICONWARNING);
            return;
        }
        sync_status(0);
    }

    void open_more_menu() {
        model.refresh_environment();
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, IDM_MORE_DETAILS, L"连接详情…");

        UINT wp_flags = MF_STRING |
                        (model.settings.sync_wallpaper ? MF_CHECKED : 0) |
                        ((model.locked || !model.settings.auto_extend()) ? MF_GRAYED : 0);
        AppendMenuW(m, wp_flags, IDM_MORE_WALLPAPER, L"同步主屏壁纸");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);

        UINT vdd_flags = MF_STRING | (model.locked ? MF_GRAYED : 0);
        AppendMenuW(m, vdd_flags, IDM_MORE_VDD,
                    model.vdd_ready() ? L"修复虚拟副屏驱动…" : L"安装/修复虚拟副屏驱动…");
        AppendMenuW(m, MF_STRING, IDM_MORE_DOCTOR, L"环境诊断…");
        AppendMenuW(m, MF_STRING, IDM_MORE_LOG_DIR, L"打开日志与配置目录");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, IDM_MORE_HIDE_TRAY, L"隐藏到系统托盘");
        AppendMenuW(m, MF_STRING, IDM_MORE_QUIT, L"退出 PadBridge");

        int choice = popup_menu(m, 728.f, 654.f, true);
        switch (choice) {
            case IDM_MORE_DETAILS:
                MessageBoxW(hwnd, model.details_report.c_str(), L"PadBridge · 连接详情", MB_OK | MB_ICONINFORMATION);
                break;
            case IDM_MORE_WALLPAPER:
                model.toggle_wallpaper();
                repaint();
                break;
            case IDM_MORE_VDD:
                start_async_vdd_install();
                break;
            case IDM_MORE_DOCTOR:
                run_doctor_dialog();
                break;
            case IDM_MORE_LOG_DIR: {
                std::error_code ec;
                auto dir = config::local_appdata_dir();
                std::filesystem::create_directories(dir, ec);
                ShellExecuteW(hwnd, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                break;
            }
            case IDM_MORE_HIDE_TRAY:
                hide_to_tray();
                break;
            case IDM_MORE_QUIT:
                request_quit();
                break;
        }
    }

    void activate_hit(int id) {
        if (!is_available(model, id) || in_menu) return;
        switch (id) {
            case CLOSE:     hide_to_tray(); return;
            case MINIMIZE:  ShowWindow(hwnd, SW_MINIMIZE); return;
            case EYE:       view.reveal = !view.reveal; repaint(); return;
            case DETAILS:
                MessageBoxW(hwnd, model.details_report.c_str(), L"PadBridge · 连接详情", MB_OK | MB_ICONINFORMATION);
                return;
            case MORE:      open_more_menu(); return;
            case POWER:     toggle_connection(); return;
            case ADDRESS:   open_editor(); return;
            case SEARCH:    start_async_discover(); return;
            case WALLPAPER: model.toggle_wallpaper(); repaint(); return;
            default:
                if (id >= 0 && id < 6) choose_setting(id);
                return;
        }
    }

    void resize_window(UINT dpi, int x, int y) {
        view.dpi_scale = dpi / 96.f;
        MONITORINFO m{};
        m.cbSize = sizeof(m);
        GetMonitorInfoW(MonitorFromPoint({x, y}, MONITOR_DEFAULTTONEAREST), &m);
        const auto area = m.rcWork;
        view.dpi_scale = std::min({
            view.dpi_scale,
            (area.right - area.left - 24) / static_cast<float>(kPanelW),
            (area.bottom - area.top - 34) / static_cast<float>(kPanelH)
        });
        x = std::clamp(x, static_cast<int>(area.left), static_cast<int>(area.right) - view.px(static_cast<float>(kPanelW)));
        y = std::clamp(y, static_cast<int>(area.top), static_cast<int>(area.bottom) - view.px(static_cast<float>(kPanelH)));
        SetWindowPos(hwnd, nullptr, x, y,
                     view.px(static_cast<float>(kPanelW)),
                     view.px(static_cast<float>(kPanelH)),
                     SWP_NOACTIVATE | SWP_NOZORDER);
        if (input) {
            HFONT f = CreateFontW(-view.px(14.f), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            SendMessageW(input, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
            if (input_font) DeleteObject(input_font);
            input_font = f;
        }
    }

    void paint_window() const {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        int w = rc.right, ht = rc.bottom;
        if (w > 0 && ht > 0) {
            HDC buffer = CreateCompatibleDC(dc);
            HBITMAP bitmap = CreateCompatibleBitmap(dc, w, ht);
            if (buffer && bitmap) {
                auto old = SelectObject(buffer, bitmap);
                {
                    Gdiplus::Graphics g(buffer);
                    draw_panel(g, model, view);
                }
                BitBlt(dc, 0, 0, w, ht, buffer, 0, 0, SRCCOPY);
                SelectObject(buffer, old);
            }
            if (bitmap) DeleteObject(bitmap);
            if (buffer) DeleteDC(buffer);
        }
        EndPaint(hwnd, &ps);
    }
};

LRESULT CALLBACK edit_subclass_proc(HWND edit_hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<WindowController*>(GetWindowLongPtrW(edit_hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(edit_hwnd, msg, wp, lp);
    if (msg == WM_KEYDOWN && (wp == VK_RETURN || wp == VK_ESCAPE || wp == VK_TAB)) {
        self->close_editor(wp != VK_ESCAPE);
        SetFocus(self->hwnd);
        return 0;
    }
    if (msg == WM_KILLFOCUS && self->view.editing) {
        self->close_editor(true);
    }
    return CallWindowProcW(self->orig_edit_proc, edit_hwnd, msg, wp, lp);
}

LRESULT CALLBACK panel_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<WindowController*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    auto hit_at_lparam = [&]() {
        return self ? hit_test(self->model,
                               GET_X_LPARAM(lp) / self->view.dpi_scale,
                               GET_Y_LPARAM(lp) / self->view.dpi_scale)
                    : NOHIT;
    };

    switch (msg) {
        case WM_NCHITTEST: {
            if (!self) break;
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            float lx = pt.x / self->view.dpi_scale;
            float ly = pt.y / self->view.dpi_scale;
            if (ly < 63.f && lx < 654.f && !kDetailsBox.contains(lx, ly)) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }

        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            self = reinterpret_cast<WindowController*>(cs->lpCreateParams);
            self->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            ChangeWindowMessageFilterEx(hwnd, WM_APP_SHOW_SELF, MSGFLT_ALLOW, nullptr);

            self->input_bg = CreateSolidBrush(RGB(17, 24, 36));
            self->input = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
                                          0, 0, 1, 1, hwnd, reinterpret_cast<HMENU>(44), self->hinst, nullptr);
            if (self->input) {
                SetWindowLongPtrW(self->input, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
                self->orig_edit_proc = reinterpret_cast<WNDPROC>(
                    SetWindowLongPtrW(self->input, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(edit_subclass_proc)));
                SendMessageW(self->input, EM_SETLIMITTEXT, 160, 0);
            }

            self->add_tray_icon();
            self->controller.set_callback([hwnd](const session::RuntimeStatus&) {
                if (IsWindow(hwnd)) {
                    PostMessageW(hwnd, WM_APP_STATUS, 0, 0);
                }
            });
            return 0;
        }

        case WM_CTLCOLOREDIT:
            if (!self) break;
            SetBkColor(reinterpret_cast<HDC>(wp), RGB(17, 24, 36));
            SetTextColor(reinterpret_cast<HDC>(wp), RGB(229, 235, 246));
            return reinterpret_cast<LRESULT>(self->input_bg);

        case WM_DPICHANGED: {
            if (!self) return 0;
            auto* r = reinterpret_cast<RECT*>(lp);
            self->close_editor(true);
            self->resize_window(HIWORD(wp), r->left, r->top);
            self->repaint();
            return 0;
        }

        case WM_SIZE:
            if (!self) return 0;
            if (wp == SIZE_MINIMIZED) {
                self->view.reveal = false;
            } else if (wp == SIZE_RESTORED) {
                self->sync_status(0);
            }
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            if (self) self->paint_window();
            return 0;

        case WM_MOUSEMOVE: {
            if (!self) return 0;
            int id = hit_at_lparam();
            if (self->view.hover != id || self->view.keyboard) {
                self->view.hover = id;
                self->view.keyboard = false;
                TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                SetCursor(LoadCursorW(nullptr, id == NOHIT ? IDC_ARROW : (id == ADDRESS ? IDC_IBEAM : IDC_HAND)));
                self->repaint();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (self) {
                self->view.hover = NOHIT;
                self->repaint();
            }
            return 0;

        case WM_SETCURSOR:
            if (self && LOWORD(lp) == HTCLIENT) {
                int hv = self->view.hover;
                SetCursor(LoadCursorW(nullptr, hv == NOHIT ? IDC_ARROW : (hv == ADDRESS ? IDC_IBEAM : IDC_HAND)));
                return TRUE;
            }
            break;

        case WM_LBUTTONDOWN:
            if (!self) return 0;
            SetFocus(hwnd);
            self->view.keyboard = false;
            self->view.focus = self->pressed = hit_at_lparam();
            self->selecting = true;
            SetCapture(hwnd);
            return 0;

        case WM_CAPTURECHANGED:
            if (self) self->selecting = false;
            return 0;

        case WM_LBUTTONUP: {
            if (!self) return 0;
            bool valid = self->selecting && hit_at_lparam() == self->pressed;
            int id = self->pressed;
            self->selecting = false;
            ReleaseCapture();
            if (valid) self->activate_hit(id);
            return 0;
        }

        case WM_KEYDOWN: {
            if (!self) return 0;
            if (wp == VK_TAB) {
                self->view.keyboard = true;
                int step = (GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1;
                int next = self->view.focus < 0 ? (step > 0 ? -1 : 0) : self->view.focus;
                for (int tries = 0; tries < HIT_COUNT; ++tries) {
                    next = (next + step + HIT_COUNT) % HIT_COUNT;
                    if (is_available(self->model, next)) {
                        self->view.focus = next;
                        break;
                    }
                }
                self->repaint();
            } else if ((wp == VK_RETURN || wp == VK_SPACE) && self->view.keyboard) {
                self->activate_hit(self->view.focus);
            } else if (wp == VK_ESCAPE) {
                ShowWindow(hwnd, SW_MINIMIZE);
            }
            return 0;
        }

        case WM_ACTIVATE:
            if (self && LOWORD(wp) == WA_INACTIVE && self->view.reveal) {
                self->view.reveal = false;
                self->repaint();
            }
            break;

        case WM_APP_STATUS:
            if (self) {
                self->sync_status(epoch_ms_now());
            }
            return 0;

        case WM_APP_DISCOVERED: {
            auto* list = reinterpret_cast<std::vector<mdns::DiscoveredReceiver>*>(lp);
            if (self) {
                self->model.discovering = false;
                self->model.sync_derived_fields(false);
                if (!list || list->empty()) {
                    self->repaint();
                    MessageBoxW(hwnd,
                                L"未在当前局域网发现 OpenDisplay 接收端。\r\n\r\n"
                                L"请确认：\r\n"
                                L"1. iPad 与电脑处于同一 Wi-Fi（未开启路由器设备隔离）；\r\n"
                                L"2. iPad 已打开 OpenDisplay 并允许“本地网络”权限；\r\n"
                                L"3. 也可以点击「iPad 地址」手动填写 IP:9000。",
                                L"PadBridge · 局域网搜索", MB_ICONINFORMATION | MB_OK);
                } else {
                    const auto& first = list->front();
                    self->model.apply_address(win::utf8_to_wide(first.endpoint()));
                    self->repaint();
                    std::wstring msg_txt = L"已发现 " + std::to_wstring(list->size()) +
                                           L" 台 OpenDisplay 设备，已自动填入第一台地址：\r\n\r\n";
                    for (const auto& r : *list) {
                        msg_txt += L"• " + win::utf8_to_wide(r.name) + L"  (" + win::utf8_to_wide(r.endpoint()) + L")\r\n";
                    }
                    MessageBoxW(hwnd, msg_txt.c_str(), L"PadBridge · 发现 iPad", MB_ICONINFORMATION | MB_OK);
                }
            }
            delete list;
            return 0;
        }

        case WM_APP_VDD_FINISHED: {
            auto* res = reinterpret_cast<VddInstallResult*>(lp);
            if (self) {
                self->model.installing_vdd = false;
                self->model.refresh_environment();
                self->sync_status(0);
                if (res && !res->cancelled && !res->message.empty()) {
                    MessageBoxW(hwnd, res->message.c_str(), L"PadBridge · 虚拟副屏驱动",
                                res->ok ? (MB_OK | MB_ICONINFORMATION) : (MB_OK | MB_ICONWARNING));
                }
            }
            delete res;
            return 0;
        }

        case WM_APP_SHOW_SELF:
            if (self) self->restore_from_tray();
            return 0;

        case WM_APP_TRAY: {
            if (!self) break;
            if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
                self->restore_from_tray();
                return 0;
            }
            if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                POINT pt{};
                GetCursorPos(&pt);
                HMENU menu = CreatePopupMenu();
                AppendMenuW(menu, MF_STRING, IDM_TRAY_SHOW, L"打开控制面板");
                SetMenuDefaultItem(menu, IDM_TRAY_SHOW, FALSE);
                AppendMenuW(menu, MF_STRING | (self->model.installing_vdd ? MF_GRAYED : 0), IDM_TRAY_TOGGLE,
                            self->controller.is_running() ? L"断开 iPad 连接" : L"连接 iPad");
                AppendMenuW(menu, MF_STRING, IDM_TRAY_DETAILS, L"连接详情…");
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"退出 PadBridge");
                SetForegroundWindow(hwnd);
                int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
                DestroyMenu(menu);
                if (cmd == IDM_TRAY_SHOW) self->restore_from_tray();
                else if (cmd == IDM_TRAY_TOGGLE) self->toggle_connection();
                else if (cmd == IDM_TRAY_DETAILS) {
                    MessageBoxW(hwnd, self->model.details_report.c_str(), L"PadBridge · 连接详情", MB_OK | MB_ICONINFORMATION);
                } else if (cmd == IDM_TRAY_EXIT) {
                    self->request_quit();
                }
                return 0;
            }
            break;
        }

        case WM_CLOSE:
            if (self && !self->exiting) {
                self->hide_to_tray();
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            if (self) {
                self->exiting = true;
                self->controller.stop();
                self->remove_tray_icon();
                if (self->input_font) {
                    DeleteObject(self->input_font);
                    self->input_font = nullptr;
                }
                if (self->input_bg) {
                    DeleteObject(self->input_bg);
                    self->input_bg = nullptr;
                }
            }
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

bool export_icon(const std::filesystem::path& out_path) {
    GdiplusSession gdip;
    if (!gdip.ok) return false;

    CLSID png = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0, 0, 0xf8, 0x1e, 0xf3, 0x2e}};
    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || !stream) return false;

    Gdiplus::Bitmap image(256, 256, PixelFormat32bppARGB);
    {
        Gdiplus::Graphics g(&image);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        logo(g, 0.f, 0.f, 256.f);
    }
    if (image.Save(stream, &png, nullptr) != Gdiplus::Ok) {
        stream->Release();
        return false;
    }
    STATSTG stat{};
    stream->Stat(&stat, STATFLAG_NONAME);
    DWORD bytes = stat.cbSize.LowPart;
    std::vector<BYTE> buffer(bytes);
    LARGE_INTEGER zero{};
    ULONG n = 0;
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    stream->Read(buffer.data(), bytes, &n);
    stream->Release();
    if (!n || bytes != n) return false;

    std::error_code ec;
    if (out_path.has_parent_path()) {
        std::filesystem::create_directories(out_path.parent_path(), ec);
    }
    FILE* f = _wfopen(out_path.c_str(), L"wb");
    if (!f) return false;
    WORD header[] = {0, 1, 1, 0, 0, 1, 32};
    DWORD offset = 22;
    bool wrote = std::fwrite(header, 1, sizeof(header), f) == sizeof(header) &&
                 std::fwrite(&bytes, 4, 1, f) == 1 &&
                 std::fwrite(&offset, 4, 1, f) == 1 &&
                 std::fwrite(buffer.data(), 1, bytes, f) == bytes;
    return std::fclose(f) == 0 && wrote;
}

int run_preview(HINSTANCE, bool sample_mode, const std::filesystem::path& out_path) {
    GdiplusSession gdip;
    if (!gdip.ok) return 1;

    PanelModel model;
    model.preview = true;
    model.load_from_settings(config::load_settings());
    model.refresh_environment();
    model.load_snapshot_from_disk();
    if (sample_mode && model.stream) {
        for (int i = 0; i < 23; ++i) {
            Sleep(1060);
            model.load_snapshot_from_disk();
        }
    }

    UiViewState view;
    view.dpi_scale = 1.25f;
    return save_preview_png(model, view, out_path) ? 0 : 2;
}

int run_gui(HINSTANCE hInstance) {
    HANDLE single_mutex = nullptr;
    for (;;) {
        single_mutex = CreateMutexW(nullptr, FALSE, kSingletonMutex);
        const DWORD error = GetLastError();
        if (single_mutex && error != ERROR_ALREADY_EXISTS) break;
        if (single_mutex) CloseHandle(single_mutex);

        HWND existing = FindWindowW(kAppClass, nullptr);
        if (existing && PostMessageW(existing, WM_APP_SHOW_SELF, 0, 0)) {
            return 0;
        }
        if (MessageBoxW(nullptr,
                        L"另一个 PadBridge 实例正在运行或退出的过程中。\n\n请右键系统托盘中的 PadBridge 图标选择「退出 PadBridge」，或点击「重试」。",
                        L"PadBridge · 启动提示",
                        MB_RETRYCANCEL | MB_ICONINFORMATION) != IDRETRY) {
            return 0;
        }
    }

    struct MutexGuard {
        HANDLE h = nullptr;
        ~MutexGuard() { if (h) CloseHandle(h); }
    } mutex_guard{single_mutex};

    GdiplusSession gdip;
    if (!gdip.ok) return 1;

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);

    vdd::recover_orphan();

    WindowController state;
    state.hinst = hInstance;
    state.app_icon = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    if (!state.app_icon) {
        state.app_icon = create_fallback_icon();
        state.owns_icon = true;
    }
    state.model.load_from_settings(config::load_settings());
    state.model.refresh_environment();
    state.model.update_runtime(state.controller.status(), false, 0);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInstance;
    wc.lpfnWndProc = panel_wnd_proc;
    wc.lpszClassName = kAppClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = state.app_icon;
    wc.hIconSm = state.app_icon;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        if (state.owns_icon && state.app_icon) DestroyIcon(state.app_icon);
        return 3;
    }

    state.view.dpi_scale = GetDpiForSystem() / 96.f;
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    int x = std::max(static_cast<int>(area.left),
                     (static_cast<int>(area.right + area.left) - state.view.px(static_cast<float>(kPanelW))) / 2);
    int y = std::max(static_cast<int>(area.top),
                     (static_cast<int>(area.bottom + area.top) - state.view.px(static_cast<float>(kPanelH))) / 2);

    HWND hwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        kAppClass,
        kAppTitle,
        WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
        x, y,
        state.view.px(static_cast<float>(kPanelW)),
        state.view.px(static_cast<float>(kPanelH)),
        nullptr, nullptr, hInstance, &state);
    if (!hwnd) {
        if (state.owns_icon && state.app_icon) DestroyIcon(state.app_icon);
        return 4;
    }

    state.resize_window(GetDpiForWindow(hwnd), x, y);
    DWORD corner = 2, dark = 1, border = RGB(46, 57, 74);
    DwmSetWindowAttribute(hwnd, 33, &corner, sizeof(corner));
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd, 34, &border, sizeof(border));

    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (state.owns_icon && state.app_icon) {
        DestroyIcon(state.app_icon);
    }
    return 0;
}

} // namespace pb::ui
