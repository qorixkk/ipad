#pragma once

#include "art.hpp"
#include "host.hpp"

namespace pb::ui {

enum HitId : int {
    NOHIT = -1,
    POWER = 6,
    ADDRESS = 7,
    EYE = 8,
    SEARCH = 9,
    WALLPAPER = 10,
    DETAILS = 11,
    MORE = 12,
    MINIMIZE = 13,
    CLOSE = 14,
    HIT_COUNT = 15
};

struct UiViewState {
    int hover = NOHIT;
    int focus = NOHIT;
    bool reveal = false;
    bool keyboard = false;
    bool editing = false;
    float dpi_scale = 1.f;

    int px(float n) const { return static_cast<int>(std::lround(n * dpi_scale)); }
};

inline constexpr Box kPowerBox     = {50.f, 187.f, 136.f, 42.f};
inline constexpr Box kAddressBox   = {128.f, 599.f, 222.f, 36.f};
inline constexpr Box kEyeBox       = {354.f, 600.f, 34.f, 34.f};
inline constexpr Box kSearchBox    = {396.f, 599.f, 118.f, 36.f};
inline constexpr Box kWallpaperBox = {536.f, 599.f, 178.f, 36.f};
inline constexpr Box kDetailsBox   = {534.f, 13.f, 114.f, 36.f};
inline constexpr Box kMoreBox      = {605.f, 658.f, 130.f, 33.f};
inline constexpr Box kMinBox       = {669.f, 10.f, 40.f, 42.f};
inline constexpr Box kCloseBox     = {709.f, 10.f, 40.f, 42.f};

inline Box field_box(int i) {
    return {46.f + (i % 3) * 227.f, 462.f + (i / 3) * 70.f, 213.f, 37.f};
}

inline Box action_box(int id) {
    if (id >= 0 && id < 6) return field_box(id);
    switch (id) {
        case POWER:     return kPowerBox;
        case ADDRESS:   return kAddressBox;
        case EYE:       return kEyeBox;
        case SEARCH:    return kSearchBox;
        case WALLPAPER: return kWallpaperBox;
        case DETAILS:   return kDetailsBox;
        case MORE:      return kMoreBox;
        case MINIMIZE:  return kMinBox;
        case CLOSE:     return kCloseBox;
        default:        return {};
    }
}

inline bool is_available(const PanelModel& data, int id) {
    if (id < 0 || id >= HIT_COUNT) return false;
    if (id == DETAILS || id == MORE || id == MINIMIZE || id == CLOSE) return true;
    if (id == EYE) return !data.address.empty();
    if (id == POWER) return !data.installing_vdd;
    if (data.locked) return false;
    if (id == ADDRESS) return data.val[0] != 1;
    if (id == SEARCH) return data.val[0] != 1 && !data.discovering;
    if (id == WALLPAPER) return data.settings.auto_extend();
    if (id == 2) return data.settings.auto_extend();
    return id < 6;
}

inline int hit_test(const PanelModel& data, float x, float y) {
    for (int i = 0; i < HIT_COUNT; ++i) {
        if (action_box(i).contains(x, y) && is_available(data, i)) return i;
    }
    return NOHIT;
}

inline std::wstring mask_address(const PanelModel& data, const UiViewState& view) {
    if (data.address.empty()) return L"自动发现";
    if (view.reveal && !data.preview) return data.address;
    auto a = data.address.find(L'.'), b = data.address.rfind(L'.');
    if (a != std::wstring::npos && b != a && b != std::wstring::npos) {
        return data.address.substr(0, a) + L".•••.•••" + data.address.substr(b);
    }
    return L"••••••••";
}

inline void draw_header(Gdiplus::Graphics& g, const PanelModel& data, const UiViewState& view) {
    logo(g, 25.f, 16.f, 32.f);
    text(g, L"PadBridge", {68.f, 12.f, 180.f, 38.f}, 21.f, kWhite, true);

    if (view.hover == DETAILS) {
        rounded(g, kDetailsBox, 9.f, c(0xffffff, 14));
    }
    const bool good = data.stream;
    const auto color = good ? kAqua : (data.busy || data.installing_vdd) ? kAmber : kMuted;
    const float x = good ? 556.f : 548.f;
    disk(g, x, 31.f, 7.f, c(color.GetValue(), 24));
    disk(g, x, 31.f, 3.8f, color);
    text(g, data.status_badge, {x + 13.f, 15.f, 86.f, 32.f}, 13.6f, color, true);

    line(g, 654.f, 23.f, 654.f, 41.f, kEdge, 1.f);
    if (view.hover == MINIMIZE) rounded(g, kMinBox, 8.f, c(0xffffff, 13));
    if (view.hover == CLOSE) rounded(g, kCloseBox, 8.f, c(0xde4a5b, 186));
    line(g, 683.f, 32.f, 695.f, 32.f, kSoft, 1.4f);
    line(g, 724.f, 26.f, 735.f, 37.f, kWhite, 1.45f);
    line(g, 735.f, 26.f, 724.f, 37.f, kWhite, 1.45f);
}

inline void draw_hero(Gdiplus::Graphics& g, const PanelModel& data, const UiViewState& view) {
    const Box card = {24.f, 64.f, 712.f, 190.f};
    gradient(g, card, 21.f, c(0x1e304e), c(0x173050), 15.f);
    devices(g);
    rounded(g, card, 21.f, c(0, 0), c(0x98caff, 52), 1.f);
    text(g, L"iPad", {49.f, 84.f, 91.f, 52.f}, 36.f, kWhite, true);

    const bool wifi_link = data.link.find(L"Wi-Fi") != std::wstring::npos;
    const bool automatic = data.link.find(L"自动") != std::wstring::npos;
    const float badge = automatic ? 138.f : 83.f;
    rounded(g, {147.f, 98.f, badge, 26.f}, 13.f, c(0xafcfff, 27), c(0xb5ddff, 33));
    if (wifi_link) wifi(g, 164.f, 111.f, c(0xbcdfff));
    else glyph(g, 0xe88e, 164.f, 111.f, 13.f, c(0xbcdfff));
    text(g, data.link, {179.f, 97.f, badge - 34.f, 27.f}, 12.8f, c(0xd5e8ff), true);

    const std::wstring desc = data.options[1][static_cast<size_t>(data.val[1])] + L"   ·   " + data.size_text;
    text(g, desc, {51.f, 135.f, 320.f, 26.f}, 15.2f, c(0xc7d7ed));

    const bool on = view.hover == POWER && is_available(data, POWER);
    Gdiplus::Color bg = data.busy ? c(0xddeeff, on ? 57 : 30) : c(on ? 0xa7f9e5 : 0x83ebd3);
    if (!is_available(data, POWER)) bg = c(0xddeeff, 15);
    const Gdiplus::Color fg = data.busy ? kWhite : c(0x092432);
    rounded(g, kPowerBox, 12.f, bg, c(0xd4efff, data.busy ? 76 : 0), 1.f);
    connectIcon(g, 74.f, 207.5f, fg);
    text(g, data.busy ? L"断开连接" : L"连接 iPad", {92.f, 187.f, 90.f, 41.f}, 14.7f, fg, true);
}

inline void draw_metrics(Gdiplus::Graphics& g, const PanelModel& data) {
    constexpr const wchar_t* kNames[] = {L"发送帧率", L"屏幕采集", L"视频编码", L"网络发送"};
    const Gdiplus::Color colors[] = {kAqua, c(0x7aafff), c(0xb6a0ff), c(0x76d6f6)};
    for (int i = 0; i < 4; ++i) {
        const float x = 42.f + 178.f * i;
        if (i) line(g, x - 18.f, 279.f, x - 18.f, 371.f, kEdge, 1.f);
        text(g, kNames[i], {x, 272.f, 140.f, 23.f}, 13.8f, kMuted);
        const std::wstring val = data.stream ? format_number(data.metric[i], 1) : L"—";
        text(g, val, {x, 296.f, 112.f, 41.f}, 28.f, kWhite, true);
        if (data.stream) {
            const float measured_w = measureTextWidth(g, val, 28.f, true);
            const float unit_x = x + std::min(108.f, measured_w + 7.f);
            text(g, i ? L"ms" : L"FPS", {unit_x, 308.f, 48.f, 26.f}, 13.2f, colors[i], true);
        }
        chart(g, data.stream, data.history, data.metric[i], i, {x, 344.f, 139.f, 25.f}, colors[i]);
        if (!data.stream) line(g, x, 356.f, x + 137.f, 356.f, c(colors[i].GetValue(), 80), 1.2f);
    }
}

inline void draw_settings(Gdiplus::Graphics& g, const PanelModel& data, const UiViewState& view) {
    rounded(g, {24.f, 393.f, 712.f, 256.f}, 19.f, c(0x181f2b), c(0xb7d1f6, 29));
    tune(g, 55.f, 421.f, c(0xaecbff));
    text(g, L"连接与画面", {74.f, 404.f, 210.f, 33.f}, 16.3f, kWhite, true);

    if (data.locked) {
        glyph(g, 0xe72e, 566.f, 421.f, 13.f, kMuted);
        text(g, data.installing_vdd ? L"正在配置驱动，请稍候" : L"断开连接后可调整设置",
             {575.f, 409.f, 136.f, 24.f}, 12.5f, kMuted, false, 2);
    }

    for (int i = 0; i < 6; ++i) {
        const Box b = field_box(i);
        const bool on = is_available(data, i);
        const bool over = view.hover == i && on;
        text(g, PanelModel::kFieldLabels[i], {b.x + 1.f, b.y - 24.f, b.w, 21.f}, 13.3f, kMuted);
        rounded(g, b, 9.f,
                over ? c(0x2b394d) : (on ? c(0x212c3b) : c(0x141b26)),
                over ? c(0x6aa4ef) : (on ? c(0x3c4a5f) : c(0x2a3341)));
        std::wstring t = data.options[i][static_cast<size_t>(data.val[i])];
        if (i == 5 && data.bitrate_values[static_cast<size_t>(data.val[5])] == 0 &&
            data.stream && data.bitrate_mbps > 0.f) {
            t += L"  ·  " + format_number(data.bitrate_mbps, 1) + L" Mbps";
        }
        if (i == 2 && !data.settings.auto_extend()) {
            t = L"不适用";
        }
        text(g, t, {b.x + 13.f, b.y - 1.f, b.w - 43.f, b.h}, 14.2f, on ? kWhite : kSoft);
        const Gdiplus::Color chevron = on ? kMuted : c(0x627087);
        const float cx = b.x + b.w - 19.f, cy = b.y + 18.f;
        line(g, cx - 4.f, cy - 1.f, cx, cy + 3.f, chevron, 1.5f);
        line(g, cx, cy + 3.f, cx + 4.f, cy - 1.f, chevron, 1.5f);
    }

    line(g, 46.f, 587.f, 714.f, 587.f, c(0xffffff, 22), 1.f);
    text(g, L"iPad 地址", {46.f, 599.f, 80.f, 35.f}, 13.4f, kMuted);
    if (is_available(data, ADDRESS)) {
        rounded(g, kAddressBox, 8.f, c(0x111824), view.hover == ADDRESS ? c(0x6aa4ef) : kEdge);
    } else {
        rounded(g, kAddressBox, 8.f, c(0x141b26), c(0x2a3341));
    }
    if (!view.editing) {
        text(g, mask_address(data, view), {138.f, 598.f, 204.f, 36.f}, 14.f,
             is_available(data, ADDRESS) ? kSoft : kMuted);
    }

    const bool eye_ok = is_available(data, EYE);
    glyph(g, view.reveal ? 0xed1a : 0xe7b3, 371.f, 617.f, 15.5f,
          !eye_ok ? c(0x4c596e) : (view.hover == EYE ? kWhite : kMuted));

    const bool search_ok = is_available(data, SEARCH);
    const Gdiplus::Color act = search_ok ? c(0x9aceff) : c(0x77869d);
    if (view.hover == SEARCH && search_ok) rounded(g, kSearchBox, 9.f, c(0xffffff, 13));
    glyph(g, 0xe721, 412.f, 617.f, 14.f, act);
    text(g, data.discovering ? L"搜索中…" : L"搜索 iPad", {428.f, 600.f, 86.f, 33.f}, 13.3f, act);

    if (data.settings.auto_extend()) {
        const bool wp_ok = is_available(data, WALLPAPER);
        const bool wp_on = data.settings.sync_wallpaper;
        const bool wp_hover = view.hover == WALLPAPER && wp_ok;
        rounded(g, kWallpaperBox, 9.f,
                wp_hover ? c(0x263549) : (wp_on ? c(0x73e8d0, 18) : c(0xffffff, 8)),
                wp_hover ? c(0x6aa4ef) : (wp_on ? c(0x73e8d0, 72) : c(0xffffff, 22)));
        const Gdiplus::Color wp_col = wp_on ? kAqua : kMuted;
        glyph(g, 0xe7f4, 554.f, 617.f, 14.f, wp_col);
        text(g, wp_on ? L"壁纸同步 · 已开启" : L"壁纸同步 · 已关闭",
             {569.f, 600.f, 136.f, 33.f}, 12.7f, wp_on ? c(0xd7f8f0) : kMuted);
    }
}

inline void draw_footer(Gdiplus::Graphics& g, const PanelModel& data, const UiViewState& view) {
    text(g, data.footer_text, {30.f, 658.f, 565.f, 33.f}, 12.5f,
         data.footer_warning ? kAmber : kMuted);
    if (view.hover == MORE) rounded(g, kMoreBox, 9.f, c(0xffffff, 12));
    text(g, L"更多工具", {610.f, 658.f, 91.f, 33.f}, 13.4f, kSoft, false, 2);
    for (int i = 0; i < 3; ++i) disk(g, 712.f + 5.f * i, 675.f, 1.45f, kSoft);
}

inline void draw_panel(Gdiplus::Graphics& g, const PanelModel& data, const UiViewState& view) {
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    g.Clear(kInk);
    g.ScaleTransform(view.dpi_scale, view.dpi_scale);
    draw_header(g, data, view);
    draw_hero(g, data, view);
    draw_metrics(g, data);
    draw_settings(g, data, view);
    draw_footer(g, data, view);
    if (view.keyboard && view.focus >= 0 && is_available(data, view.focus)) {
        const auto b = action_box(view.focus);
        rounded(g, {b.x - 2.f, b.y - 2.f, b.w + 4.f, b.h + 4.f}, 10.f, c(0, 0), kAqua, 1.45f);
    }
}

inline bool save_preview_png(const PanelModel& data, const UiViewState& view, const std::filesystem::path& path) {
    Gdiplus::Bitmap b(view.px(static_cast<float>(kPanelW)),
                      view.px(static_cast<float>(kPanelH)),
                      PixelFormat32bppRGB);
    {
        Gdiplus::Graphics g(&b);
        draw_panel(g, data, view);
    }
    CLSID png = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0, 0, 0xf8, 0x1e, 0xf3, 0x2e}};
    return b.Save(path.c_str(), &png, nullptr) == Gdiplus::Ok;
}

} // namespace pb::ui
