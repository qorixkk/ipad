#pragma once

#include <windows.h>
#include <objbase.h>
#include <gdiplus.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace pb::ui {

struct Box {
    float x = 0.f, y = 0.f, w = 0.f, h = 0.f;
    bool contains(float a, float b) const { return a >= x && a < x + w && b >= y && b < y + h; }
    Gdiplus::RectF rect() const { return Gdiplus::RectF(x, y, w, h); }
};

inline Gdiplus::Color c(unsigned rgb, int alpha = 255) {
    return Gdiplus::Color(static_cast<BYTE>(alpha),
                          static_cast<BYTE>((rgb >> 16) & 255),
                          static_cast<BYTE>((rgb >> 8) & 255),
                          static_cast<BYTE>(rgb & 255));
}

inline const Gdiplus::Color kWhite = c(0xf3f7ff);
inline const Gdiplus::Color kInk   = c(0x10141d);
inline const Gdiplus::Color kMuted = c(0x97a7c1);
inline const Gdiplus::Color kSoft  = c(0xc5d0e3);
inline const Gdiplus::Color kAqua  = c(0x73e8d0);
inline const Gdiplus::Color kAmber = c(0xffca75);
inline const Gdiplus::Color kEdge  = c(0xffffff, 26);

namespace detail {

struct CachedFontEntry {
    std::wstring face;
    int size_x10 = 0;
    bool bold = false;
    std::unique_ptr<Gdiplus::Font> font;
};

inline std::vector<CachedFontEntry>& font_cache_entries() {
    static std::vector<CachedFontEntry> entries;
    return entries;
}

inline const wchar_t* resolve_icon_font_face() {
    static const wchar_t* cached_face = []() -> const wchar_t* {
        Gdiplus::FontFamily fluent(L"Segoe Fluent Icons");
        if (fluent.IsAvailable()) return L"Segoe Fluent Icons";
        Gdiplus::FontFamily mdl2(L"Segoe MDL2 Assets");
        if (mdl2.IsAvailable()) return L"Segoe MDL2 Assets";
        return L"Segoe UI Symbol";
    }();
    return cached_face;
}

inline const Gdiplus::Font* cached_font(const wchar_t* face, float sz, bool bold) {
    const int size_x10 = static_cast<int>(std::lround(sz * 10.f));
    auto& entries = font_cache_entries();
    for (const auto& e : entries) {
        if (e.size_x10 == size_x10 && e.bold == bold && e.face == face) {
            return e.font.get();
        }
    }
    if (entries.size() >= 64) entries.clear();
    auto font = std::make_unique<Gdiplus::Font>(
        face, sz, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    const Gdiplus::Font* ptr = font.get();
    entries.push_back(CachedFontEntry{face, size_x10, bold, std::move(font)});
    return ptr;
}

} // namespace detail

// Must be called before GdiplusShutdown so all GDI+ Font handles are released while GDI+ is active.
inline void clear_font_cache() {
    detail::font_cache_entries().clear();
}

inline const wchar_t* select_text_face(const std::wstring& s, const wchar_t* face = nullptr) {
    if (face) return face;
    for (wchar_t ch : s) {
        if (ch > 255) return L"Microsoft YaHei UI";
    }
    return L"Segoe UI";
}

inline void roundPath(Gdiplus::GraphicsPath& p, Box b, float radius) {
    float d = std::min(std::min(b.w, b.h), radius * 2.f);
    if (d <= 0.f) {
        p.AddRectangle(b.rect());
        return;
    }
    p.AddArc(b.x, b.y, d, d, 180.f, 90.f);
    p.AddArc(b.x + b.w - d, b.y, d, d, 270.f, 90.f);
    p.AddArc(b.x + b.w - d, b.y + b.h - d, d, d, 0.f, 90.f);
    p.AddArc(b.x, b.y + b.h - d, d, d, 90.f, 90.f);
    p.CloseFigure();
}

inline void rounded(Gdiplus::Graphics& g, Box b, float r, Gdiplus::Color fill,
                    Gdiplus::Color stroke = Gdiplus::Color(0, 0, 0, 0), float w = 1.f) {
    Gdiplus::GraphicsPath p;
    roundPath(p, b, r);
    if (fill.GetA()) {
        Gdiplus::SolidBrush brush(fill);
        g.FillPath(&brush, &p);
    }
    if (stroke.GetA()) {
        Gdiplus::Pen pen(stroke, w);
        g.DrawPath(&pen, &p);
    }
}

inline void gradient(Gdiplus::Graphics& g, Box box, float r, Gdiplus::Color a, Gdiplus::Color b, float angle = 90.f) {
    Gdiplus::GraphicsPath p;
    roundPath(p, box, r);
    Gdiplus::LinearGradientBrush brush(Gdiplus::RectF(box.x - 1.f, box.y - 1.f, box.w + 2.f, box.h + 2.f), a, b, angle);
    g.FillPath(&brush, &p);
}

inline void line(Gdiplus::Graphics& g, float x, float y, float u, float v, Gdiplus::Color col, float width = 1.5f) {
    Gdiplus::Pen p(col, width);
    p.SetStartCap(Gdiplus::LineCapRound);
    p.SetEndCap(Gdiplus::LineCapRound);
    g.DrawLine(&p, x, y, u, v);
}

inline void disk(Gdiplus::Graphics& g, float x, float y, float r, Gdiplus::Color col) {
    Gdiplus::SolidBrush b(col);
    g.FillEllipse(&b, x - r, y - r, r * 2.f, r * 2.f);
}

inline void halo(Gdiplus::Graphics& g, float x, float y, float rx, float ry, Gdiplus::Color color) {
    Gdiplus::GraphicsPath area;
    area.AddEllipse(x - rx, y - ry, rx * 2.f, ry * 2.f);
    Gdiplus::PathGradientBrush radial(&area);
    radial.SetCenterPoint(Gdiplus::PointF(x, y));
    radial.SetCenterColor(color);
    Gdiplus::Color outer(0, color.GetR(), color.GetG(), color.GetB());
    int n = 1;
    radial.SetSurroundColors(&outer, &n);
    g.FillPath(&radial, &area);
}

inline void text(Gdiplus::Graphics& g, const std::wstring& s, Box b, float sz, Gdiplus::Color col,
                 bool bold = false, int align = 0, const wchar_t* face = nullptr) {
    const Gdiplus::Font* f = detail::cached_font(select_text_face(s, face), sz, bold);
    Gdiplus::StringFormat fmt(Gdiplus::StringFormat::GenericTypographic());
    fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    fmt.SetAlignment(align == 2 ? Gdiplus::StringAlignmentFar
                                : (align == 1 ? Gdiplus::StringAlignmentCenter : Gdiplus::StringAlignmentNear));
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    Gdiplus::SolidBrush brush(col);
    g.DrawString(s.c_str(), -1, f, b.rect(), &fmt, &brush);
}

inline float measureTextWidth(Gdiplus::Graphics& g, const std::wstring& s, float sz,
                              bool bold = false, const wchar_t* face = nullptr) {
    if (s.empty()) return 0.f;
    const Gdiplus::Font* f = detail::cached_font(select_text_face(s, face), sz, bold);
    Gdiplus::StringFormat fmt(Gdiplus::StringFormat::GenericTypographic());
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap | Gdiplus::StringFormatFlagsMeasureTrailingSpaces);
    Gdiplus::RectF bound;
    if (g.MeasureString(s.c_str(), -1, f, Gdiplus::PointF(0.f, 0.f), &fmt, &bound) != Gdiplus::Ok) {
        return static_cast<float>(s.size()) * sz * 0.58f;
    }
    return bound.Width;
}

// Automatically falls back from Windows 11 "Segoe Fluent Icons" to Windows 10 "Segoe MDL2 Assets".
inline void glyph(Gdiplus::Graphics& g, wchar_t code, float x, float y, float size, Gdiplus::Color col) {
    text(g, std::wstring(1, code), {x - size, y - size - 0.7f, 2.f * size, 2.f * size},
         size, col, false, 1, detail::resolve_icon_font_face());
}

inline void logo(Gdiplus::Graphics& g, float x, float y, float size) {
    auto saved = g.Save();
    g.TranslateTransform(x, y);
    g.ScaleTransform(size / 32.f, size / 32.f);
    gradient(g, {0, 0, 32, 32}, 9, c(0x8af6dd), c(0x69a7ff), 48);
    rounded(g, {6.f, 7.5f, 17, 12}, 2.25f, c(0, 0), c(0x102339), 2);
    line(g, 10, 23, 14, 23, c(0x102339), 1.9f);
    line(g, 13, 20, 13, 22, c(0x102339), 1.75f);
    rounded(g, {16.3f, 13.5f, 10.6f, 12}, 2.4f, c(0x102339), c(0x82d9e6), 1.1f);
    line(g, 20.5f, 23, 22.6f, 23, c(0x82eee6), 1.2f);
    g.Restore(saved);
}

inline void wifi(Gdiplus::Graphics& g, float x, float y, Gdiplus::Color col) {
    Gdiplus::Pen p(col, 1.65f);
    p.SetStartCap(Gdiplus::LineCapRound);
    p.SetEndCap(Gdiplus::LineCapRound);
    for (float r : {5.f, 9.f}) g.DrawArc(&p, x - r, y + 4.f - r, r * 2.f, r * 2.f, 222.f, 96.f);
    disk(g, x, y + 4.f, 1.45f, col);
}

inline void connectIcon(Gdiplus::Graphics& g, float x, float y, Gdiplus::Color color) {
    Gdiplus::Pen p(color, 1.65f);
    p.SetStartCap(Gdiplus::LineCapRound);
    p.SetEndCap(Gdiplus::LineCapRound);
    g.DrawArc(&p, x - 6.5f, y - 6.f, 13.f, 13.f, -56.f, 292.f);
    line(g, x, y - 7.f, x, y - 1.f, color, 1.8f);
}

inline void tune(Gdiplus::Graphics& g, float x, float y, Gdiplus::Color col) {
    for (int n = 0; n < 2; ++n) {
        float a = x + (n ? -3.f : 3.f), b = y + (n ? 4.f : -4.f);
        line(g, x - 8.f, b, a - 2.5f, b, col, 1.55f);
        line(g, a + 2.5f, b, x + 8.f, b, col, 1.55f);
        Gdiplus::Pen pen(col, 1.5f);
        g.DrawEllipse(&pen, a - 2.2f, b - 2.2f, 4.4f, 4.4f);
    }
}

inline void landscape(Gdiplus::Graphics& g, Box frame, float radius) {
    auto saved = g.Save();
    Gdiplus::GraphicsPath clip;
    roundPath(clip, frame, radius);
    g.SetClip(&clip, Gdiplus::CombineModeIntersect);
    g.TranslateTransform(frame.x, frame.y);
    g.ScaleTransform(frame.w / 240.f, frame.h / 138.f);
    gradient(g, {-2, -2, 244, 142}, 0, c(0x213669), c(0x4789bc), 72);
    halo(g, 152, 58, 128, 85, c(0xacecf4, 174));
    halo(g, 37, 27, 96, 85, c(0x777be4, 130));
    halo(g, 150, 51, 43, 43, c(0xc4f9ff, 185));
    disk(g, 150, 51, 11, c(0xe5fdff));
    for (int i = 0; i < 30; ++i) {
        float x = std::fmod(7.f + i * 106.65f, 238.f);
        float y = std::fmod(10.f + i * i * 11.51f, 48.f);
        disk(g, x, y, i % 4 ? .48f : .87f, c(0xffffff, 85 + (i % 5) * 23));
    }
    auto hill = [&](Gdiplus::PointF a, Gdiplus::PointF b, Gdiplus::PointF d, Gdiplus::PointF e,
                    Gdiplus::PointF f, Gdiplus::PointF h, Gdiplus::PointF i, unsigned top, unsigned bottom) {
        Gdiplus::GraphicsPath p;
        p.StartFigure();
        p.AddBezier(a, b, d, e);
        p.AddBezier(e, f, h, i);
        p.AddLine(i, Gdiplus::PointF(244, 146));
        p.AddLine(244.f, 146.f, -3.f, 146.f);
        p.CloseFigure();
        Gdiplus::LinearGradientBrush brush(Gdiplus::RectF(-4.f, 5.f, 252.f, 144.f), c(top), c(bottom), 80.f);
        g.FillPath(&brush, &p);
        Gdiplus::Pen tip(c(0xcaf9ff, 62), .7f);
        g.DrawPath(&tip, &p);
    };
    hill({-3, 69}, {39, 48}, {61, 41}, {98, 60}, {156, 82}, {199, 31}, {244, 37}, 0x97d9ff, 0x4765b0);
    hill({-3, 55}, {35, 23}, {78, 74}, {130, 76}, {183, 75}, {207, 59}, {244, 66}, 0x798aff, 0x254079);
    hill({-3, 94}, {42, 63}, {71, 91}, {111, 86}, {194, 77}, {184, 39}, {244, 48}, 0x9ffff2, 0x087999);
    hill({-3, 72}, {44, 43}, {107, 112}, {166, 91}, {199, 81}, {223, 67}, {244, 76}, 0x286bbe, 0x102858);
    hill({-3, 122}, {23, 98}, {83, 91}, {117, 109}, {169, 136}, {221, 60}, {244, 59}, 0x21d5d4, 0x073965);
    hill({-3, 120}, {59, 74}, {97, 123}, {146, 122}, {202, 121}, {215, 79}, {244, 83}, 0x224683, 0x06162f);
    for (int i = 0; i < 5; ++i) {
        Gdiplus::Pen p(c(0x83e6ff, 55 - i * 8), .65f);
        g.DrawBezier(&p, -2.f, 120.f + 3 * i, 48.f, 88.f + 2 * i, 76.f, 115.f + 2 * i, 139.f, 125.f + 2 * i);
    }
    g.Restore(saved);
}

inline void devices(Gdiplus::Graphics& g) {
    auto saved = g.Save();
    Gdiplus::GraphicsPath bound;
    roundPath(bound, {24, 64, 712, 190}, 21);
    g.SetClip(&bound);
    halo(g, 518, 178, 264, 192, c(0x498fea, 96));
    halo(g, 701, 169, 189, 169, c(0x21eac4, 60));
    for (int i = 0; i < 7; ++i) {
        Gdiplus::Pen contour(c(0x91d7ff, 25 - i * 2), .85f);
        g.DrawBezier(&contour, 300.f + i * 10, 260.f, 425.f + i * 4, 190.f, 436.f, 99.f + i * 7, 746.f, 43.f + i * 10);
    }
    halo(g, 525, 231, 192, 13, c(0x030b19, 175));
    gradient(g, {474, 199, 37, 28}, 4, c(0x243349), c(0x7189a3));
    gradient(g, {450, 224, 86, 5}, 2.4f, c(0xc5def5), c(0x556782));
    for (int i = 11; i >= 1; --i) rounded(g, {380.f - i * .5f, 88.f + i, 225.f + i, 130}, 11, c(0x020c24, 10));
    gradient(g, {380, 86, 225, 129}, 10, c(0xc6d7ea), c(0x627797), 116);
    rounded(g, {381.3f, 87.3f, 222.4f, 126.4f}, 9, c(0x080f20));
    landscape(g, {386, 92, 213, 117}, 5);
    for (int i = 14; i >= 1; --i) rounded(g, {550.f - i * .83f, 135.f + i * .3f, 141.f + i, 100}, 12, c(0x020b25, 9));
    gradient(g, {552, 132, 144, 101}, 12, c(0xe2eeff), c(0x849bb5), 127.f);
    rounded(g, {553.3f, 133.3f, 141.4f, 98.4f}, 11, c(0x060c19));
    landscape(g, {559, 139, 130, 87}, 6.5f);
    line(g, 610, 223.5f, 639, 223.5f, c(0xe7eef9, 222), 1.6f);
    disk(g, 556.3f, 181, 1.15f, c(0x426087));
    g.Restore(saved);
}

inline void chart(Gdiplus::Graphics& g, bool active, const std::vector<std::array<float, 4>>& history,
                  float current_metric, int idx, Box b, Gdiplus::Color col) {
    if (!active || history.empty()) return;
    float lo = current_metric, hi = lo;
    for (const auto& row : history) {
        lo = std::min(lo, row[idx]);
        hi = std::max(hi, row[idx]);
    }
    float diff = std::max(hi - lo, idx == 3 ? .4f : 1.f);
    float mid = (lo + hi) * .5f;
    int count = static_cast<int>(history.size());
    float dx = b.w / std::max(1, count - 1);
    std::vector<Gdiplus::PointF> pts;
    pts.reserve(static_cast<size_t>(count));
    for (int k = 0; k < count; ++k) {
        float y = b.y + b.h * (.5f - (history[k][idx] - mid) * .82f / diff);
        pts.emplace_back(b.x + b.w - dx * (count - k - 1), y);
    }
    if (count > 1) {
        Gdiplus::GraphicsPath path;
        path.AddLines(pts.data(), count);
        Gdiplus::Pen pen(col, 1.45f);
        pen.SetLineJoin(Gdiplus::LineJoinRound);
        g.DrawPath(&pen, &path);
        path.AddLine(pts.back(), Gdiplus::PointF(b.x + b.w, b.y + b.h + 3.f));
        path.AddLine(b.x + b.w, b.y + b.h + 3.f, pts.front().X, b.y + b.h + 3.f);
        path.CloseFigure();
        Gdiplus::LinearGradientBrush fill(
            Gdiplus::PointF(b.x, b.y - 1.f),
            Gdiplus::PointF(b.x, b.y + b.h + 4.f),
            c(col.GetValue(), 64), c(col.GetValue(), 0));
        g.FillPath(&fill, &path);
    } else {
        line(g, b.x, pts.back().Y, b.x + b.w, pts.back().Y, c(col.GetValue(), 100), 1.f);
    }
    disk(g, pts.back().X, pts.back().Y, 2.25f, col);
}

} // namespace pb::ui
