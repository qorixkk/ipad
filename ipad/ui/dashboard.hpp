#pragma once

#include "session.hpp"

#include <windows.h>
#include <array>
#include <string>
#include <vector>

namespace pb::ui {

struct Dashboard {
    std::wstring headline, stream, source, pipeline, hint, details;
    std::array<std::wstring, 5> values;
    bool live = false;
    bool warning = false;
    int slow_column = -1;

    void update(const session::RuntimeStatus& rs, int requested_fps);
};

// All positions are in 96-DPI client coordinates. Keep the original bounds
// so changing monitors cannot accumulate rounding errors or reset inputs.
struct Layout {
    enum Font { Regular, Small, Heading, Brand, Metric, Count };
    struct Control { HWND hwnd; int x, y, w, h; Font font; };
    std::vector<Control> controls;
    std::array<HFONT, Count> fonts{};
    int dpi = 96;
    int S(int px) const { return MulDiv(px, dpi, 96); }
    void resize(HWND hwnd, int monitor_dpi, const RECT* suggested = nullptr);
    void background(HWND hwnd, HDC dc, HICON icon) const;
    void draw_status(const DRAWITEMSTRUCT& di, const Dashboard& data) const;
    void draw_connect(const DRAWITEMSTRUCT& di, bool running) const;
    ~Layout();
};

inline constexpr COLORREF kBackground = RGB(243, 246, 251);
inline constexpr COLORREF kText = RGB(26, 39, 63);
inline constexpr COLORREF kMuted = RGB(83, 100, 125);

} // namespace pb::ui
