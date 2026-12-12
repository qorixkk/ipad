#include "dashboard.hpp"
#include "win_text.hpp"

#include <algorithm>
#include <cwchar>
#include <string_view>

namespace pb::ui {
namespace {
using win::utf8_to_wide;
constexpr COLORREF kPanel = RGB(23, 37, 65);
constexpr COLORREF kWhite = RGB(255, 255, 255);
constexpr COLORREF kLight = RGB(184, 203, 231);
constexpr COLORREF kMint = RGB(102, 234, 197);
constexpr COLORREF kAmber = RGB(255, 201, 116);
constexpr const wchar_t* kMetrics[] = {L"发送帧率  FPS", L"采集  ms", L"编码  ms", L"排队  ms", L"发送  ms"};

std::wstring decimal(double value, int places = 1) {
    wchar_t buf[40]{};
    std::swprintf(buf, std::size(buf), L"%.*f", places, value);
    return buf;
}

std::wstring pixels(int w, int h) {
    return std::to_wstring(w) + L"×" + std::to_wstring(h);
}

void rounded(HDC dc, RECT rect, int radius, COLORREF fill, COLORREF edge) {
    auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, fill);
    SetDCPenColor(dc, edge);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
    SelectObject(dc, pen);
    SelectObject(dc, brush);
}

void focus(HDC dc, RECT rect, UINT state) {
    if (!(state & ODS_FOCUS) || (state & ODS_NOFOCUSRECT)) return;
    InflateRect(&rect, -4, -4);
    DrawFocusRect(dc, &rect);
}

void clear(HDC dc, const RECT& rect) {
    SetDCBrushColor(dc, kBackground);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}
} // namespace

void Dashboard::update(const session::RuntimeStatus& rs) {
    *this = {};
    values.fill(L"—");
    live = rs.state == "streaming";
    const auto endpoint = utf8_to_wide(rs.endpoint_label);
    if (!live) {
        headline = L"未连接";
        if (rs.state == "dialing") headline = L"正在连接";
        if (rs.state == "reconnecting") headline = L"正在重连  ·  第 " + std::to_wstring(rs.reconnect_count) + L" 次";
        if (rs.state == "problem") headline = L"连接失败";
        warning = rs.state == "problem" || rs.state == "reconnecting";
        stream = endpoint;
        source = L"在 iPad 上打开 OpenDisplay，再点击「连接 iPad」。";
        hint = L"自动模式优先使用 USB，拔线后尝试通过 Wi-Fi 重连。";
        if (rs.state != "off" && !rs.message.empty()) {
            source = utf8_to_wide(rs.message);
            hint = L"请保持 OpenDisplay 在前台，或点击此处查看连接详情。";
        } else if (rs.force_120) {
            warning = true;
            hint = L"强制 120 FPS 会忽略接收端帧率上限，可能丢帧或增加延迟。60 Hz 屏幕仍以 60 Hz 刷新。";
        }
        details = headline + L"  " + endpoint + L"\n\n" + source + L"\n" + hint;
        return;
    }

    auto link = endpoint;
    constexpr std::wstring_view prefix = L"Wi-Fi (", suffix = L":9000)";
    if (link.starts_with(prefix) && link.ends_with(suffix)) {
        link = L"Wi-Fi  " + link.substr(prefix.size(), link.size() - prefix.size() - suffix.size());
    }
    headline = L"正在串流   " + link;
    stream = pixels(rs.stream_w, rs.stream_h) + L"  ·  " + std::to_wstring(rs.target_fps) + L" FPS  ·  " +
             decimal(rs.bitrate_kbps / 1000.0) + L" Mbps";
    auto screen = utf8_to_wide(rs.capture_monitor);
    if (screen.starts_with(L"\\\\.\\")) screen.erase(0, 4);
    const auto receiver = utf8_to_wide(rs.device_name) + L"  " + pixels(rs.panel_w, rs.panel_h);
    source = screen + L"  " + pixels(rs.capture_w, rs.capture_h) + L"   →   " + receiver;
    pipeline = utf8_to_wide(rs.capture_backend) + L"   ·   " + utf8_to_wide(rs.encoder_name);
    const auto& t = rs.timings;
    const double costs[] = {t.capture_avg_ms, t.encode_avg_ms, t.queue_avg_ms, t.send_avg_ms};
    const double budget = 1000.0 / std::max(1, rs.target_fps);
    if (t.actual_fps > 0) {
        values[0] = decimal(t.actual_fps);
        for (int i = 0; i < 4; ++i) values[i + 1] = decimal(costs[i], 2);
    }
    if (t.actual_fps <= 0) {
        hint = L"正在统计发送帧率与各阶段耗时…";
    } else if (t.actual_fps < 0.9 * rs.target_fps) {
        warning = true;
        const int i = static_cast<int>(std::max_element(std::begin(costs), std::end(costs)) - costs);
        if (costs[i] >= budget * 0.5) {
            slow_column = i + 1;
            constexpr const wchar_t* advice[] = {L"采集耗时较高，可降低源屏幕分辨率。", L"编码耗时较高，可降低分辨率或目标帧率。",
                                                 L"排队时间较长，可降低码率或检查连接。", L"发送耗时较高，可降低码率或检查连接。"};
            hint = advice[i];
        } else {
            hint = L"发送帧率低于目标。";
        }
        hint += L"    单帧预算 " + decimal(budget, 2) + L" ms";
    } else {
        hint = L"最近 2 秒平均值    ·    单帧预算 " + decimal(budget, 2) + L" ms";
    }
    const auto caps = L"接收端上限    屏幕 " +
                      (rs.display_max_fps ? std::to_wstring(*rs.display_max_fps) + L" Hz" : L"未报告") +
                      L"  ·  H.264 " + (rs.h264_max_fps ? std::to_wstring(*rs.h264_max_fps) + L" FPS" : L"未报告");
    const auto performance = hint;
    if (rs.force_120) {
        warning = true;
        hint = L"强制 120 FPS    ·    " + caps + L"    ·    可能丢帧或增加延迟";
    } else if (rs.target_fps < rs.requested_fps && !warning) {
        hint = caps + L"    ·    发送目标 " + std::to_wstring(rs.target_fps) + L" FPS";
    }
    details = L"正在串流    " + endpoint + L"\n\n接收端：" + receiver + L"\n源屏幕：" + utf8_to_wide(rs.capture_monitor) + L"  " +
              pixels(rs.capture_w, rs.capture_h) + L"  " + std::to_wstring(rs.capture_refresh_hz) + L" Hz" +
              L"\n传输目标：" + stream + L"\n采集与编码：" + pipeline +
              L"\n设置帧率：" + (rs.force_120 ? L"强制 " : L"") + std::to_wstring(rs.requested_fps) + L" FPS\n" + caps;
    if (rs.force_120) details += L"\n强制模式仅提高电脑发送目标。屏幕刷新率不变，可能丢帧或增加延迟。";
    if (rs.capture_refresh_hz > 0 && rs.capture_refresh_hz + 1 < rs.target_fps) {
        details += L"\n源屏幕刷新率低于发送目标，画面可能重复。";
    }
    details += L"\n\n最近 2 秒（电脑发送端）\n";
    for (size_t i = 0; i < values.size(); ++i) details += std::wstring(kMetrics[i]) + L"：" + values[i] + L"\n";
    details += L"最大发帧间隔：" + decimal(t.frame_interval_max_ms, 2) + L" ms\n";
    details += L"本次会话自动重连：" + std::to_wstring(rs.reconnect_count) + L" 次\n\n" + performance;
    if (!rs.wallpaper_status.empty()) details += L"\n壁纸：" + utf8_to_wide(rs.wallpaper_status);
}

Layout::~Layout() {
    for (auto font : fonts) if (font) DeleteObject(font);
}

void Layout::resize(HWND hwnd, int monitor_dpi, const RECT* suggested) {
    RECT bounds{};
    if (suggested) bounds = *suggested;
    else GetWindowRect(hwnd, &bounds);
    MONITORINFO monitor{sizeof(MONITORINFO), {}, {}, 0};
    GetMonitorInfoW(MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST), &monitor);
    const auto work = monitor.rcWork;
    RECT frame{};
    const auto style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
    if (!AdjustWindowRectExForDpi(&frame, style, FALSE, 0, monitor_dpi)) AdjustWindowRectEx(&frame, style, FALSE, 0);
    const int border_x = frame.right - frame.left, border_y = frame.bottom - frame.top;
    const int available_w = work.right - work.left - border_x;
    const int available_h = work.bottom - work.top - border_y;
    dpi = std::max(72, std::min({monitor_dpi, available_w * 96 / 656, available_h * 96 / 548}));
    const int width = S(656) + border_x, height = S(548) + border_y;
    const int left = std::max(work.left, std::min(bounds.left, work.right - width));
    const int top = std::max(work.top, std::min(bounds.top, work.bottom - height));
    SetWindowPos(hwnd, nullptr, left, top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);

    auto old = fonts;
    constexpr int sizes[] = {13, 12, 14, 21, 23};
    for (int i = 0; i < Count; ++i) {
        LOGFONTW lf{};
        lf.lfHeight = -S(sizes[i]);
        lf.lfWeight = i >= Heading ? FW_SEMIBOLD : FW_NORMAL;
        lf.lfCharSet = DEFAULT_CHARSET;
        lf.lfQuality = CLEARTYPE_QUALITY;
        wcscpy_s(lf.lfFaceName, i >= Brand ? L"Segoe UI" : L"Microsoft YaHei UI");
        fonts[i] = CreateFontIndirectW(&lf);
    }
    for (const auto& c : controls) {
        SendMessageW(c.hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(fonts[c.font]), FALSE);
        MoveWindow(c.hwnd, S(c.x), S(c.y), S(c.w), S(c.h), FALSE);
    }
    for (auto font : old) if (font) DeleteObject(font);
    RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void Layout::background(HWND hwnd, HDC dc, HICON icon) const {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    clear(dc, rc);
    DrawIconEx(dc, S(16), S(11), icon, S(34), S(34), 0, nullptr, DI_NORMAL);
    for (auto card : {RECT{S(18),S(218),S(638),S(384)}, RECT{S(18),S(396),S(638),S(480)}}) {
        rounded(dc, card, S(16), kWhite, RGB(220, 227, 238));
    }
}

void Layout::draw_status(const DRAWITEMSTRUCT& di, const Dashboard& data) const {
    const RECT rc = di.rcItem;
    const int w = rc.right, h = rc.bottom;
    // Buffer the frequently refreshed area only; no repaint of the settings.
    HDC dc = CreateCompatibleDC(di.hDC);
    HBITMAP bitmap = CreateCompatibleBitmap(di.hDC, w, h);
    if (!dc || !bitmap) {
        if (dc) DeleteDC(dc);
        if (bitmap) DeleteObject(bitmap);
        return;
    }
    auto original = SelectObject(dc, bitmap);
    clear(dc, rc);
    rounded(dc, rc, S(20), kPanel, kPanel);
    SetBkMode(dc, TRANSPARENT);
    auto text = [&](const std::wstring& value, int x, int y, int width, int height, Font font, COLORREF color, UINT align = DT_LEFT) {
        RECT r{S(x), S(y), S(x+width), S(y+height)};
        SelectObject(dc, fonts[font]);
        SetTextColor(dc, color);
        DrawTextW(dc, value.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | align);
    };
    const auto accent = data.live ? kMint : data.warning ? kAmber : kLight;
    rounded(dc, {S(18),S(20),S(26),S(28)}, S(8), accent, accent);
    text(data.headline, 34, 11, 263, 26, Heading, kWhite);
    text(data.stream, 305, 11, 236, 26, Regular, kWhite, DT_RIGHT);
    text(L"详情  ›", 546, 11, 56, 26, Regular, kLight, DT_RIGHT);
    for (int i = 0; i < 5; ++i) {
        const int x = 18 + i * 120;
        text(kMetrics[i], x, 45, 104, 18, Small, kLight);
        COLORREF color = data.slow_column == i ? kAmber : (i == 0 ? accent : kWhite);
        text(data.values[i], x, 61, 104, 33, Metric, color);
    }
    RECT rule{S(18),S(100),S(602),S(100)+1};
    SetDCBrushColor(dc, RGB(57, 75, 104));
    FillRect(dc, &rule, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    text(data.source, 18, 106, data.live ? 304 : 584, 19, Small, kLight);
    text(data.pipeline, 324, 106, 278, 19, Small, kLight, DT_RIGHT);
    text(data.hint, 18, 125, 584, 18, Small, data.warning ? kAmber : kLight);
    focus(dc, rc, di.itemState);
    BitBlt(di.hDC, 0, 0, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, original);
    DeleteObject(bitmap);
    DeleteDC(dc);
}

void Layout::draw_connect(const DRAWITEMSTRUCT& di, bool running) const {
    HDC dc = di.hDC;
    RECT rc = di.rcItem;
    int saved = SaveDC(dc);
    clear(dc, rc);
    const bool pressed = (di.itemState & ODS_SELECTED) != 0;
    const auto fill = running ? (pressed ? RGB(154, 38, 57) : RGB(190, 49, 72))
                              : (pressed ? RGB(41, 61, 171) : RGB(59, 83, 219));
    rounded(dc, rc, S(14), fill, fill);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, kWhite);
    SelectObject(dc, fonts[Heading]);
    DrawTextW(dc, running ? L"断开连接" : L"连接 iPad", -1, &rc, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    focus(dc, rc, di.itemState);
    RestoreDC(dc, saved);
}

} // namespace pb::ui
