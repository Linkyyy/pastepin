#pragma once

#include "settings.hpp"

#include <optional>
#include <string_view>

namespace pastepin::ui {

enum class Glyph { Region, Window, Display, Color, Scroll, Video, Keyboard, Check, Close };
inline constexpr std::array tool_glyphs{Glyph::Region, Glyph::Window, Glyph::Display, Glyph::Color,
    Glyph::Scroll, Glyph::Video, Glyph::Video, Glyph::Video};
static_assert(tool_glyphs.size() == tool_names.size());

struct Colors {
    // Match the screenshot toolbar's surface, ink, and interaction colors.
    COLORREF surface = RGB(249, 250, 252);
    COLORREF ink = RGB(47, 57, 72);
    COLORREF muted = RGB(65, 82, 105);
    COLORREF separator = RGB(224, 229, 237);
    COLORREF hover = RGB(235, 239, 245);
    COLORREF active = RGB(223, 236, 255);
    COLORREF accent = RGB(47, 117, 247);
    COLORREF active_ink = RGB(23, 78, 177);
    COLORREF error = RGB(160, 49, 64);
    std::optional<COLORREF> quit_ink = RGB(151, 79, 86);
};

inline Colors colors() {
    HIGHCONTRASTW high{};
    high.cbSize = sizeof(high);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(high), &high, 0) && (high.dwFlags & HCF_HIGHCONTRASTON)) {
        return {GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_HIGHLIGHT), GetSysColor(COLOR_HIGHLIGHT),
            GetSysColor(COLOR_HIGHLIGHT), GetSysColor(COLOR_HIGHLIGHTTEXT), GetSysColor(COLOR_WINDOWTEXT), std::nullopt};
    }
    return {};
}

inline int px(int dips, UINT dpi) {
    return MulDiv(dips, dpi ? dpi : 96, 96);
}

inline HFONT make_font(int size, UINT dpi, int weight = FW_NORMAL) {
    return CreateFontW(-px(size, dpi), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

inline void fill(HDC dc, RECT bounds, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

inline void rounded(HDC dc, RECT bounds, int radius, COLORREF surface, COLORREF border) {
    const auto old_brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    const auto old_pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, surface);
    SetDCPenColor(dc, border);
    RoundRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom, radius, radius);
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
}

inline void text(HDC dc, RECT bounds, std::wstring_view label, COLORREF color, UINT alignment) {
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, label.data(), static_cast<int>(label.size()), &bounds,
        alignment | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

inline int keycap_width(HDC dc, const std::wstring& key, UINT dpi) {
    SIZE measured{};
    GetTextExtentPoint32W(dc, key.c_str(), static_cast<int>(key.size()), &measured);
    return std::max(px(24, dpi), static_cast<int>(measured.cx) + px(12, dpi));
}

inline int keycaps_width(HDC dc, const std::vector<std::wstring>& keys, UINT dpi) {
    if (keys.empty()) return 0;
    int width = px(4, dpi) * static_cast<int>(keys.size() - 1);
    for (const auto& key : keys) width += keycap_width(dc, key, dpi);
    return width;
}

inline void draw_keycaps(HDC dc, RECT area, const std::vector<std::wstring>& keys, UINT dpi, const Colors& colors) {
    for (const auto& key : keys) {
        const auto right = std::min(area.right, area.left + keycap_width(dc, key, dpi));
        if (right - area.left < px(12, dpi)) break;
        const RECT cap{area.left, area.top, right, area.bottom};
        rounded(dc, cap, px(8, dpi), colors.surface, colors.separator);
        const auto inset = px(4, dpi);
        text(dc, {cap.left + inset, cap.top, cap.right - inset, cap.bottom}, key, colors.ink, DT_CENTER);
        area.left = cap.right + px(4, dpi);
    }
}

class FloatingFrame {
public:
    ~FloatingFrame();
    FloatingFrame() = default;
    FloatingFrame(const FloatingFrame&) = delete;
    FloatingFrame& operator=(const FloatingFrame&) = delete;

    void sync(HWND panel, UINT dpi);
    void close();

private:
    HWND shadow_ = nullptr;
    SIZE body_{};
    int radius_ = 0;
    int blur_ = 0;
    bool syncing_ = false;
};

inline void draw_glyph(HDC dc, Glyph glyph, RECT bounds, UINT dpi, COLORREF ink) {
    const int side = px(20, dpi);
    const int origin_x = (bounds.left + bounds.right - side) / 2;
    const int origin_y = (bounds.top + bounds.bottom - side) / 2;
    const auto x = [=](int point) { return origin_x + MulDiv(point, side, 16); };
    const auto y = [=](int point) { return origin_y + MulDiv(point, side, 16); };
    HPEN pen = CreatePen(PS_SOLID, std::max(1, px(1, dpi)), ink);
    const auto old_pen = SelectObject(dc, pen ? static_cast<HGDIOBJ>(pen) : GetStockObject(DC_PEN));
    if (!pen) SetDCPenColor(dc, ink);
    const auto old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    const auto line = [&](int first_x, int first_y, int last_x, int last_y) {
        MoveToEx(dc, x(first_x), y(first_y), nullptr);
        LineTo(dc, x(last_x), y(last_y));
    };
    const auto box = [&](int left, int top, int right, int bottom) {
        RoundRect(dc, x(left), y(top), x(right), y(bottom), px(3, dpi), px(3, dpi));
    };

    switch (glyph) {
    case Glyph::Region:
        line(2, 6, 2, 2); line(2, 2, 7, 2);
        line(10, 2, 14, 2); line(14, 2, 14, 7);
        line(14, 10, 14, 14); line(14, 14, 9, 14);
        line(6, 14, 2, 14); line(2, 14, 2, 9);
        break;
    case Glyph::Window:
        box(1, 2, 15, 14); line(1, 6, 15, 6);
        break;
    case Glyph::Display:
        box(1, 2, 15, 12); line(8, 11, 8, 15); line(5, 14, 12, 14);
        break;
    case Glyph::Color:
        line(11, 2, 14, 5); line(10, 4, 12, 6); line(12, 6, 6, 12);
        line(6, 12, 2, 14); line(2, 14, 4, 10); line(4, 10, 11, 3);
        break;
    case Glyph::Scroll:
        box(3, 1, 13, 15); line(6, 5, 11, 5); line(6, 8, 11, 8); line(6, 11, 10, 11);
        break;
    case Glyph::Video:
        Ellipse(dc, x(2), y(2), x(14), y(14));
        Ellipse(dc, x(6), y(6), x(10), y(10));
        break;
    case Glyph::Keyboard:
        box(1, 3, 15, 13); line(4, 6, 6, 6); line(7, 6, 9, 6); line(10, 6, 12, 6);
        line(4, 9, 6, 9); line(7, 9, 12, 9);
        break;
    case Glyph::Check:
        line(3, 8, 7, 12); line(7, 12, 14, 4);
        break;
    case Glyph::Close:
        line(3, 3, 13, 13); line(13, 3, 3, 13);
        break;
    }
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
    if (pen) DeleteObject(pen);
}

} // namespace pastepin::ui
