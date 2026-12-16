#include "pastepin.hpp"
#include "editor_layout.hpp"
#include "recording_job.hpp"
#include "scroll_session.hpp"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <wtypes.h>
#include <gdiplus.h>
#include <imm.h>
#include <shellscalingapi.h>
#include <windowsx.h>

#include <array>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <cwchar>
#include <cwctype>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace pastepin {
namespace {

using Clock = std::chrono::steady_clock;

constexpr wchar_t editor_class[] = L"Pastepin.ScreenshotEditor";
constexpr UINT_PTR sample_timer = 1;
constexpr UINT_PTR capture_timer = 2;
const Gdiplus::Color screen_shade(151, 12, 17, 25);
const Gdiplus::Color accent(255, 47, 117, 247);
const Gdiplus::Color mark_color(255, 240, 62, 85);

enum class Tool { Selection, Rectangle, Ellipse, Arrow, Pen, Text, Mosaic, Undo, Scroll, Record, Pin, Copy, Save, Cancel };
enum class Icon {
    None, Selection, Rectangle, Ellipse, Arrow, Pen, Text, Mosaic, Undo, Scroll, Record, Pin,
    Copy, Save, Cancel, Palette, Trash, Play, Pause, Stop, Eye, Back, Speaker, Microphone, Folder, Width
};
enum class Drag { None, Select, Move, Resize, Mark, MoveMark, ResizeMark };
enum class Mode { Edit, Scroll, Record };
enum class RecordStage { Setup, Countdown, Running, Saving, Saved };
enum class MosaicMode { Area, Brush };
enum class MarkHit { None, Inside, Ink };
enum class Choice {
    Info, Stroke, Font, Color, CustomColor, MosaicArea, MosaicBrush, MosaicSize, EditText, Remove,
    ScrollPause, ScrollUndo, ScrollPreview, ScrollSave, Back,
    SystemAudio, Microphone, RecordPath, RecordStart, RecordPause, RecordStop, SavedPath, RecordFolder
};
enum Edge { Left = 1, Top = 2, Right = 4, Bottom = 8 };

constexpr std::array tools{
    L"选择标注或调整截图选区", L"矩形", L"椭圆", L"箭头", L"画笔", L"文字",
    L"马赛克", L"撤销（Ctrl+Z）", L"用当前选区开始滚动长截图", L"录制当前选区",
    L"钉在桌面", L"复制（Ctrl+C）", L"保存（Ctrl+S）", L"取消（Esc）"
};
static_assert(editor_tool_widths.size() == tools.size());
constexpr std::array tool_icons{
    Icon::Selection, Icon::Rectangle, Icon::Ellipse, Icon::Arrow, Icon::Pen, Icon::Text, Icon::Mosaic,
    Icon::Undo, Icon::Scroll, Icon::Record, Icon::Pin, Icon::Copy, Icon::Save, Icon::Cancel
};
static_assert(tool_icons.size() == tools.size());

struct Mark {
    Tool tool = Tool::Selection;
    Point first{};
    Point last{};
    Gdiplus::Color color = mark_color;
    float stroke = 3.0f;
    float text_size = 18.0f;
    float scale = 1.0f;
    Point text_extent{1, 1};
    MosaicMode mosaic = MosaicMode::Area;
    Rect mosaic_area{};
    std::vector<Gdiplus::PointF> path;
    std::wstring text;
    std::shared_ptr<Image> tiles;
};

enum class UndoType { Crop, Add, Change, Remove };

struct UndoStep {
    UndoType type;
    Rect previous_selection{};
    std::size_t index = 0;
    std::optional<Mark> mark;
};

struct Option {
    Choice action;
    Icon icon;
    std::wstring text;
    std::wstring hint;
    int width;
    int value = 0;
    bool checked = false;
    bool enabled = true;
};

struct Sample {
    Point point;
    std::uint32_t pixel;
    bool operator==(const Sample&) const = default;
};

std::wstring hex_text(std::uint32_t pixel) {
    constexpr wchar_t digits[] = L"0123456789ABCDEF";
    std::wstring text = L"#000000";
    for (int digit = 0; digit < 6; ++digit)
        text[digit + 1] = digits[(pixel >> ((5 - digit) * 4)) & 0xf];
    return text;
}

class GraphicsSession {
public:
    GraphicsSession() {
        Gdiplus::GdiplusStartupInput input;
        if (Gdiplus::GdiplusStartup(&token_, &input, nullptr) != Gdiplus::Ok)
            throw std::runtime_error("GDI+ startup failed");
    }

    ~GraphicsSession() { Gdiplus::GdiplusShutdown(token_); }

private:
    ULONG_PTR token_ = 0;
};

Gdiplus::Rect gdip_rect(Rect rect) {
    return {rect.x, rect.y, rect.width, rect.height};
}

RECT native_rect(Rect rect) {
    return {rect.x, rect.y, rect.right(), rect.bottom()};
}

Rect pixel_rect(const RECT& rect) {
    return {rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top};
}

void fill(Gdiplus::Graphics& graphics, Rect rect, const Gdiplus::Brush& brush) {
    if (!rect.empty())
        graphics.FillRectangle(&brush, gdip_rect(rect));
}

void rounded_rect(Gdiplus::Graphics& graphics, Rect rect, float radius, const Gdiplus::Brush& brush) {
    if (rect.empty()) return;
    const auto x = static_cast<float>(rect.x);
    const auto y = static_cast<float>(rect.y);
    const auto right = static_cast<float>(rect.right());
    const auto bottom = static_cast<float>(rect.bottom());
    auto diameter = std::min(radius * 2, static_cast<float>(std::min(rect.width, rect.height)));
    Gdiplus::GraphicsPath path;
    path.AddArc(x, y, diameter, diameter, 180.0f, 90.0f);
    path.AddArc(right - diameter, y, diameter, diameter, 270.0f, 90.0f);
    path.AddArc(right - diameter, bottom - diameter, diameter, diameter, 0.0f, 90.0f);
    path.AddArc(x, bottom - diameter, diameter, diameter, 90.0f, 90.0f);
    path.CloseFigure();
    graphics.FillPath(&brush, &path);
}

void draw_ui_text(Gdiplus::Graphics& graphics, Rect area, std::wstring_view text, int font_height, COLORREF color) {
    HDC dc = graphics.GetHDC();
    if (!dc) return;
    const int saved = SaveDC(dc);
    HFONT stock = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    LOGFONTW font{};
    HFONT scaled = nullptr;
    if (GetObjectW(stock, sizeof(font), &font) == sizeof(font)) {
        font.lfHeight = -std::max(1, font_height);
        scaled = CreateFontIndirectW(&font);
    }
    auto previous = SelectObject(dc, scaled ? scaled : stock);
    const auto previous_color = SetTextColor(dc, color);
    const auto previous_background = SetBkMode(dc, TRANSPARENT);
    auto rect = native_rect(area);
    DrawTextW(dc, text.data(), static_cast<int>(text.size()), &rect,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (saved) {
        RestoreDC(dc, saved);
    } else {
        SelectObject(dc, previous);
        SetTextColor(dc, previous_color);
        SetBkMode(dc, previous_background);
    }
    if (scaled) DeleteObject(scaled);
    graphics.ReleaseHDC(dc);
}

void draw_icon(Gdiplus::Graphics& graphics, Icon icon, Rect slot, float scale, Gdiplus::Color color) {
    const float left = slot.x + slot.width / 2.0f - 9.0f * scale;
    const float top = slot.y + slot.height / 2.0f - 9.0f * scale;
    Gdiplus::Pen pen(color, 1.45f * scale);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    const auto x = [=](float value) { return left + value * scale; };
    const auto y = [=](float value) { return top + value * scale; };
    const auto line = [&](float ax, float ay, float bx, float by) {
        graphics.DrawLine(&pen, x(ax), y(ay), x(bx), y(by));
    };
    const auto box = [&](float left, float top, float width, float height) {
        graphics.DrawRectangle(&pen, x(left), y(top), width * scale, height * scale);
    };

    switch (icon) {
    case Icon::None: break;
    case Icon::Selection:
        line(3, 7, 3, 3); line(3, 3, 7, 3);
        line(11, 3, 15, 3); line(15, 3, 15, 7);
        line(15, 11, 15, 15); line(15, 15, 11, 15);
        line(7, 15, 3, 15); line(3, 15, 3, 11);
        break;
    case Icon::Rectangle:
        box(3, 4, 12, 10);
        break;
    case Icon::Ellipse:
        graphics.DrawEllipse(&pen, x(3), y(4), 12.0f * scale, 10.0f * scale);
        break;
    case Icon::Arrow:
        line(3, 14, 14, 4); line(8, 4, 14, 4); line(14, 4, 14, 10);
        break;
    case Icon::Pen:
        line(4, 11, 12, 3); line(12, 3, 15, 6); line(15, 6, 7, 14);
        line(7, 14, 3, 15); line(3, 15, 4, 11);
        break;
    case Icon::Text:
        line(4, 4, 14, 4); line(9, 4, 9, 14); line(7, 14, 11, 14);
        break;
    case Icon::Mosaic: {
        Gdiplus::SolidBrush brush(color);
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 3; ++col)
                if ((row + col) % 2 == 0)
                    graphics.FillRectangle(&brush, x(3.0f + 4 * col), y(3.0f + 4 * row), 3.0f * scale, 3.0f * scale);
        break;
    }
    case Icon::Undo:
        line(3, 7, 7, 3); line(3, 7, 7, 11);
        graphics.DrawBezier(&pen, x(3), y(7), x(14), y(4), x(18), y(10), x(12), y(15));
        break;
    case Icon::Scroll:
        box(4, 2.5f, 10, 13);
        line(7, 6, 11, 6); line(7, 9, 11, 9); line(7, 12, 11, 12);
        break;
    case Icon::Record: {
        Gdiplus::SolidBrush brush(color);
        graphics.DrawEllipse(&pen, x(3), y(3), 12.0f * scale, 12.0f * scale);
        graphics.FillEllipse(&brush, x(6), y(6), 6.0f * scale, 6.0f * scale);
        break;
    }
    case Icon::Pin:
        line(5, 3, 13, 3); line(7, 3, 7, 9); line(11, 3, 11, 9);
        line(7, 9, 4, 12); line(11, 9, 14, 12); line(4, 12, 14, 12); line(9, 12, 9, 16);
        break;
    case Icon::Copy:
        box(6, 6, 9, 9); line(3, 12, 3, 3); line(3, 3, 12, 3);
        break;
    case Icon::Save:
        line(9, 3, 9, 11); line(5.5f, 8, 9, 11.5f); line(9, 11.5f, 12.5f, 8);
        line(3, 12, 3, 15); line(3, 15, 15, 15); line(15, 15, 15, 12);
        break;
    case Icon::Cancel:
        line(4.5f, 4.5f, 13.5f, 13.5f); line(4.5f, 13.5f, 13.5f, 4.5f);
        break;
    case Icon::Palette: {
        graphics.DrawArc(&pen, x(2.5f), y(2.5f), 13 * scale, 13 * scale, 42.0f, 292.0f);
        line(15, 6, 11, 8); line(11, 8, 11, 11); line(11, 11, 14, 13);
        Gdiplus::SolidBrush dot(color);
        for (const Point point : {Point{7, 4}, Point{4, 7}, Point{5, 11}})
            graphics.FillEllipse(&dot, x(float(point.x)), y(float(point.y)), 2 * scale, 2 * scale);
        break;
    }
    case Icon::Trash:
        line(3, 5, 15, 5); line(7, 3, 11, 3);
        line(5, 5, 6, 15); line(6, 15, 12, 15); line(12, 15, 13, 5);
        line(8, 8, 8, 12); line(10, 8, 10, 12);
        break;
    case Icon::Play: {
        const Gdiplus::PointF triangle[]{{x(5), y(3)}, {x(15), y(9)}, {x(5), y(15)}};
        Gdiplus::SolidBrush fill(color);
        graphics.FillPolygon(&fill, triangle, 3);
        break;
    }
    case Icon::Pause:
        pen.SetWidth(2.4f * scale);
        line(6, 4, 6, 14); line(12, 4, 12, 14);
        break;
    case Icon::Stop: {
        Gdiplus::SolidBrush fill(color);
        graphics.FillRectangle(&fill, x(4.5f), y(4.5f), 9 * scale, 9 * scale);
        break;
    }
    case Icon::Eye: {
        Gdiplus::GraphicsPath outline;
        outline.AddBezier(x(2), y(9), x(6), y(3), x(12), y(3), x(16), y(9));
        outline.AddBezier(x(16), y(9), x(12), y(15), x(6), y(15), x(2), y(9));
        outline.CloseFigure();
        graphics.DrawPath(&pen, &outline);
        graphics.DrawEllipse(&pen, x(7), y(7), 4 * scale, 4 * scale);
        break;
    }
    case Icon::Back:
        line(3, 9, 15, 9); line(3, 9, 8, 4); line(3, 9, 8, 14);
        break;
    case Icon::Speaker: {
        const Gdiplus::PointF body[]{
            {x(2), y(7)}, {x(5), y(7)}, {x(9), y(4)}, {x(9), y(14)}, {x(5), y(11)}, {x(2), y(11)}};
        graphics.DrawPolygon(&pen, body, 6);
        graphics.DrawArc(&pen, x(6), y(4), 10 * scale, 10 * scale, -49.0f, 98.0f);
        graphics.DrawArc(&pen, x(7), y(6.5f), 5 * scale, 5 * scale, -47.0f, 94.0f);
        break;
    }
    case Icon::Microphone:
        graphics.DrawEllipse(&pen, x(6.5f), y(2.5f), 5 * scale, 8 * scale);
        graphics.DrawArc(&pen, x(4), y(5.5f), 10 * scale, 8 * scale, 0.0f, 180.0f);
        line(9, 14, 9, 16); line(6, 16, 12, 16);
        break;
    case Icon::Folder: {
        const Gdiplus::PointF body[]{
            {x(2.5f), y(14)}, {x(2.5f), y(4)}, {x(7), y(4)}, {x(9), y(6)}, {x(15.5f), y(6)}, {x(15.5f), y(14)}};
        graphics.DrawPolygon(&pen, body, 6);
        break;
    }
    case Icon::Width:
        line(3, 9, 15, 9); line(3, 5, 3, 13); line(15, 5, 15, 13);
        break;
    }
}

BITMAPINFO bitmap_format(int width, int height) {
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = width;
    bitmap.bmiHeader.biHeight = -height;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    return bitmap;
}

void blit_image(HDC dc, const Image& image, Point to) {
    if (image.empty()) return;
    const auto bitmap = bitmap_format(image.width, image.height);
    SetDIBitsToDevice(dc, to.x, to.y, image.width, image.height, 0, 0, 0, image.height,
                      image.pixels.data(), &bitmap, DIB_RGB_COLORS);
}

std::uint32_t shade_pixel(std::uint32_t pixel) {
    const auto blend = [](unsigned channel, unsigned tint) {
        const unsigned opacity = screen_shade.GetA();
        return (channel * (255 - opacity) + tint * opacity + 127) / 255;
    };
    return 0xff000000u | (blend((pixel >> 16) & 0xff, screen_shade.GetR()) << 16) |
        (blend((pixel >> 8) & 0xff, screen_shade.GetG()) << 8) | blend(pixel & 0xff, screen_shade.GetB());
}

Image pixelate(const Image& source, Rect local, Rect mark, int block_size) {
    const int columns = (mark.width + block_size - 1) / block_size;
    const int rows = (mark.height + block_size - 1) / block_size;
    Image result{columns, rows, std::vector<std::uint32_t>(static_cast<std::size_t>(columns) * rows)};
    for (int row = 0; row < rows; ++row) {
        const int top = mark.y - local.y + row * mark.height / rows;
        const int bottom = mark.y - local.y + (row + 1) * mark.height / rows;
        for (int col = 0; col < columns; ++col) {
            const int left = mark.x - local.x + col * mark.width / columns;
            const int right = mark.x - local.x + (col + 1) * mark.width / columns;
            std::uint32_t red = 0, green = 0, blue = 0;
            for (int y = top; y < bottom; ++y) {
                for (int x = left; x < right; ++x) {
                    auto pixel = source.pixels[static_cast<std::size_t>(y) * source.width + x];
                    red += (pixel >> 16) & 0xff;
                    green += (pixel >> 8) & 0xff;
                    blue += pixel & 0xff;
                }
            }
            const auto counted = static_cast<std::uint32_t>((right - left) * (bottom - top));
            result.pixels[static_cast<std::size_t>(row) * columns + col] =
                0xff000000 | ((red / counted) << 16) | ((green / counted) << 8) | (blue / counted);
        }
    }
    return result;
}

struct FontExtent {
    Point extent;
    explicit FontExtent(const Mark& mark)
        : extent{std::max(1, static_cast<int>(mark.text.size() * mark.text_size * .65f) + 6),
                 std::max(1, static_cast<int>(mark.text_size * 1.4f) + 4)} {}

    void measure(HDC dc, const Mark& mark) {
        Gdiplus::Graphics graphics(dc);
        Gdiplus::Font font(L"Segoe UI", mark.text_size, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::RectF measure;
        if (graphics.MeasureString(mark.text.c_str(), -1, &font, Gdiplus::PointF(), &measure) == Gdiplus::Ok &&
            measure.Width > 0 && measure.Height > 0) {
            extent = {static_cast<int>(std::ceil(measure.Width)) + 3,
                      static_cast<int>(std::ceil(measure.Height)) + 3};
        }
    }
};

Rect mark_bounds(const Mark& mark) {
    if (mark.tool == Tool::Text) return {mark.first.x, mark.first.y, mark.text_extent.x, mark.text_extent.y};
    if (!mark.path.empty()) {
        auto left = mark.path.front().X, right = left;
        auto top = mark.path.front().Y, bottom = top;
        for (auto point : mark.path) {
            left = std::min(left, point.X);
            right = std::max(right, point.X);
            top = std::min(top, point.Y);
            bottom = std::max(bottom, point.Y);
        }
        const int x = static_cast<int>(std::floor(left));
        const int y = static_cast<int>(std::floor(top));
        return {x, y, std::max(1, static_cast<int>(std::ceil(right)) - x),
                      std::max(1, static_cast<int>(std::ceil(bottom)) - y)};
    }
    auto bounds = rect_between(mark.first, mark.last);
    bounds.width = std::max(1, bounds.width);
    bounds.height = std::max(1, bounds.height);
    return bounds;
}

Rect outset(Rect box, int margin) {
    return {box.x - margin, box.y - margin, box.width + 2 * margin, box.height + 2 * margin};
}

float distance_to_segment(Point point, Gdiplus::PointF first, Gdiplus::PointF last) {
    const float dx = last.X - first.X;
    const float dy = last.Y - first.Y;
    const float length = dx * dx + dy * dy;
    const float along = length > 0
        ? std::clamp(((point.x - first.X) * dx + (point.y - first.Y) * dy) / length, 0.0f, 1.0f)
        : 0.0f;
    return std::hypot(point.x - first.X - along * dx, point.y - first.Y - along * dy);
}

MarkHit hit_mark(const Mark& mark, Point point, int tolerance) {
    auto bounds = mark_bounds(mark);
    auto margin = static_cast<int>(std::ceil(mark.stroke / 2)) + tolerance;
    if (!outset(bounds, margin).contains(point)) return MarkHit::None;
    if (!mark.path.empty()) {
        auto previous = mark.path.front();
        for (auto next : mark.path) {
            if (distance_to_segment(point, previous, next) <= margin) return MarkHit::Ink;
            previous = next;
        }
        return MarkHit::None;
    }
    if (mark.tool == Tool::Arrow) {
        return distance_to_segment(point,
            {static_cast<float>(mark.first.x), static_cast<float>(mark.first.y)},
            {static_cast<float>(mark.last.x), static_cast<float>(mark.last.y)}) <= margin ? MarkHit::Ink : MarkHit::None;
    }
    if (mark.tool == Tool::Ellipse) {
        const float half_width = bounds.width * .5f;
        const float half_height = bounds.height * .5f;
        const auto x = point.x - bounds.x - half_width;
        const auto y = point.y - bounds.y - half_height;
        const auto within_ellipse = [=](float radius_x, float radius_y) {
            return std::hypot(x / radius_x, y / radius_y) <= 1.0f;
        };
        if (!within_ellipse(half_width + margin, half_height + margin)) return MarkHit::None;
        if (half_width > margin && half_height > margin && within_ellipse(half_width - margin, half_height - margin))
            return MarkHit::Inside;
        return MarkHit::Ink;
    }
    if (mark.tool == Tool::Rectangle && bounds.width > 2 * margin && bounds.height > 2 * margin &&
        outset(bounds, -margin).contains(point)) return MarkHit::Inside;
    return MarkHit::Ink;
}

void paint_path(Gdiplus::Graphics& graphics, const Mark& mark, Gdiplus::Color ink) {
    if (mark.path.empty()) return;
    if (mark.path.size() == 1) {
        Gdiplus::SolidBrush brush(ink);
        const auto point = mark.path.front();
        graphics.FillEllipse(&brush, point.X - mark.stroke / 2, point.Y - mark.stroke / 2, mark.stroke, mark.stroke);
        return;
    }
    Gdiplus::Pen stroke(ink, mark.stroke);
    stroke.SetStartCap(Gdiplus::LineCapRound);
    stroke.SetEndCap(Gdiplus::LineCapRound);
    stroke.SetLineJoin(Gdiplus::LineJoinRound);
    graphics.DrawLines(&stroke, mark.path.data(), static_cast<int>(mark.path.size()));
}

void mosaic_clip(Gdiplus::GraphicsPath& mask, const Mark& mark) {
    const float radius = mark.stroke / 2;
    auto previous = mark.path.front();
    for (auto next : mark.path) {
        const float dx = next.X - previous.X;
        const float dy = next.Y - previous.Y;
        const float length = std::hypot(dx, dy);
        if (length > 0) {
            const float x = -dy * radius / length;
            const float y = dx * radius / length;
            const Gdiplus::PointF sides[]{
                {previous.X + x, previous.Y + y}, {previous.X - x, previous.Y - y},
                {next.X - x, next.Y - y}, {next.X + x, next.Y + y}
            };
            mask.AddPolygon(sides, 4);
        }
        mask.AddEllipse(next.X - radius, next.Y - radius, mark.stroke, mark.stroke);
        previous = next;
    }
}

Rect resize_bounds(Rect box, Point point, int edges) {
    int left = box.x, top = box.y, right = box.right(), bottom = box.bottom();
    if (edges & Left) left = std::min(point.x, right - 1);
    if (edges & Right) right = std::max(point.x, left + 1);
    if (edges & Top) top = std::min(point.y, bottom - 1);
    if (edges & Bottom) bottom = std::max(point.y, top + 1);
    return {left, top, right - left, bottom - top};
}

void transform_mark(Mark& mark, Rect from, Rect to) {
    const float scale_x = static_cast<float>(to.width) / from.width;
    const float scale_y = static_cast<float>(to.height) / from.height;
    const auto move = [&](Point point) {
        return Point{static_cast<int>(std::lround(to.x + (point.x - from.x) * scale_x)),
                     static_cast<int>(std::lround(to.y + (point.y - from.y) * scale_y))};
    };
    mark.first = move(mark.first);
    mark.last = move(mark.last);
    for (auto& point : mark.path) {
        point.X = to.x + (point.X - from.x) * scale_x;
        point.Y = to.y + (point.Y - from.y) * scale_y;
    }
    if (mark.tool == Tool::Text) {
        mark.text_size = std::clamp(mark.text_size * std::max(scale_x, scale_y), 8.0f, 192.0f);
        mark.text_extent = {to.width, to.height};
    }
    mark.tiles.reset();
}

void draw_mark(Gdiplus::Graphics& graphics, const Mark& mark) {
    const auto area = rect_between(mark.first, mark.last);
    Gdiplus::Pen pen(mark.color, mark.stroke);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    switch (mark.tool) {
    case Tool::Rectangle:
        if (!area.empty()) graphics.DrawRectangle(&pen, gdip_rect(area));
        break;
    case Tool::Ellipse:
        if (!area.empty()) graphics.DrawEllipse(&pen, gdip_rect(area));
        break;
    case Tool::Arrow: {
        const auto dx = static_cast<float>(mark.last.x - mark.first.x);
        const auto dy = static_cast<float>(mark.last.y - mark.first.y);
        const auto length = std::hypot(dx, dy);
        if (length < 1.0f) break;
        const float x = static_cast<float>(mark.last.x);
        const float y = static_cast<float>(mark.last.y);
        const float head = std::min(length * 0.48f, mark.stroke * 4.0f);
        const float back_x = -dx * head / length;
        const float back_y = -dy * head / length;
        const Gdiplus::PointF wings[] = {
            {x + back_x - back_y * 0.55f, y + back_y + back_x * 0.55f},
            {x, y},
            {x + back_x + back_y * 0.55f, y + back_y - back_x * 0.55f}
        };
        graphics.DrawLine(&pen, static_cast<float>(mark.first.x), static_cast<float>(mark.first.y), x, y);
        graphics.DrawLines(&pen, wings, 3);
        break;
    }
    case Tool::Pen:
        paint_path(graphics, mark, mark.color);
        break;
    case Tool::Text: {
        Gdiplus::Font font(L"Segoe UI", mark.text_size, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush shadow(Gdiplus::Color(100, 0, 0, 0));
        Gdiplus::SolidBrush ink(mark.color);
        graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        const float x = static_cast<float>(mark.first.x);
        const float y = static_cast<float>(mark.first.y);
        graphics.DrawString(mark.text.c_str(), -1, &font, {x, y + 1.0f}, &shadow);
        graphics.DrawString(mark.text.c_str(), -1, &font, {x, y}, &ink);
        break;
    }
    case Tool::Mosaic: {
        const bool brush = mark.mosaic == MosaicMode::Brush && !mark.path.empty();
        if (!mark.tiles) {
            auto ink = Gdiplus::Color(92, 47, 117, 247);
            if (brush) paint_path(graphics, mark, ink);
            else {
                Gdiplus::SolidBrush highlight(ink);
                fill(graphics, area, highlight);
            }
            break;
        }
        const auto state = graphics.Save();
        Gdiplus::GraphicsPath mask(Gdiplus::FillModeWinding);
        if (brush) {
            mosaic_clip(mask, mark);
            graphics.SetClip(&mask, Gdiplus::CombineModeIntersect);
        }
        graphics.SetInterpolationMode(Gdiplus::InterpolationModeNearestNeighbor);
        graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        const auto& tiles = *mark.tiles;
        Gdiplus::Bitmap bitmap(tiles.width, tiles.height, tiles.width * 4, PixelFormat32bppRGB,
            reinterpret_cast<BYTE*>(mark.tiles->pixels.data()));
        Gdiplus::ImageAttributes attributes;
        attributes.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
        graphics.DrawImage(&bitmap, gdip_rect(mark.mosaic_area), 0, 0, tiles.width, tiles.height,
            Gdiplus::UnitPixel, &attributes);
        graphics.Restore(state);
        break;
    }
    default:
        break;
    }
}

class Editor {
public:
    Editor(Image source, Rect bounds, bool selected, EditorEntry entry)
        : desktop_(desktop_bounds()), image_(std::move(source)),
          source_{bounds.x - desktop_.x, bounds.y - desktop_.y, image_.width, image_.height},
          canvas_{0, 0, desktop_.width, desktop_.height}, selected_(selected ? source_ : Rect{}),
          monitor_(canvas_), entry_(entry) {
        if (desktop_.empty() || image_.empty() || intersect(canvas_, source_).empty())
            throw std::runtime_error("No visible image to edit");
        if (source_ != canvas_)
            background_ = capture_rect(desktop_);
        if (!selected) {
            monitor_ = display_at_cursor();
            monitor_.x -= desktop_.x;
            monitor_.y -= desktop_.y;
        }
    }

    ~Editor() {
        if (memory_) {
            SelectObject(memory_, old_bitmap_);
            DeleteDC(memory_);
        }
        if (buffer_) DeleteObject(buffer_);
        if (paint_region_) DeleteObject(paint_region_);
        if (text_font_) DeleteObject(text_font_);
    }

    void run(HINSTANCE instance) {
        EnumDisplayMonitors(nullptr, nullptr, collect_display, reinterpret_cast<LPARAM>(this));
        if (displays_.empty()) displays_.push_back({canvas_, 96});

        WNDCLASSW wc{};
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = window_proc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.lpszClassName = editor_class;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("Cannot register the screenshot window");

        hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"Pastepin 截图",
            WS_POPUP | WS_CLIPCHILDREN, desktop_.x, desktop_.y, desktop_.width, desktop_.height,
            nullptr, nullptr, instance, this);
        if (!hwnd_) throw std::runtime_error("Cannot open the screenshot window");
        ShowWindow(hwnd_, SW_SHOW);
        SetForegroundWindow(hwnd_);
        SetFocus(hwnd_);
        refresh_sample();
        if (!selected_.empty() && entry_ != EditorEntry::Screenshot)
            enter_mode(entry_ == EditorEntry::Scroll ? Mode::Scroll : Mode::Record);

        MSG message{};
        while (hwnd_) {
            const BOOL result = GetMessageW(&message, nullptr, 0, 0);
            if (result <= 0) {
                DestroyWindow(hwnd_);
                if (result == 0) PostQuitMessage(static_cast<int>(message.wParam));
                return;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

private:
    static BOOL CALLBACK collect_display(HMONITOR monitor, HDC, LPRECT bounds, LPARAM parameter) {
        auto& editor = *reinterpret_cast<Editor*>(parameter);
        UINT dpi = 96, vertical = 96;
        if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi, &vertical))) dpi = 96;
        editor.displays_.push_back({
            {bounds->left - editor.desktop_.x, bounds->top - editor.desktop_.y,
             bounds->right - bounds->left, bounds->bottom - bounds->top},
            dpi
        });
        return TRUE;
    }

    static LRESULT CALLBACK window_proc(HWND window, UINT msg, WPARAM wparam, LPARAM lparam) {
        Editor* self = reinterpret_cast<Editor*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Editor*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            self->hwnd_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(window, msg, wparam, lparam);

        try {
            return self->on_message(msg, wparam, lparam);
        } catch (...) {
            if (msg == WM_CREATE) return -1;
            if (msg == WM_PAINT) {
                DestroyWindow(window);
            } else {
                self->cancel_drag();
                if (GetCapture() == window) ReleaseCapture();
                MessageBoxW(window, L"无法完成截图操作，请重试。", L"Pastepin", MB_OK | MB_ICONERROR);
            }
            return 0;
        }
    }

    LRESULT on_message(UINT msg, WPARAM wparam, LPARAM lparam) {
        const Point cursor{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        switch (msg) {
        case WM_CREATE:
            paint_region_ = CreateRectRgn(0, 0, 0, 0);
            create_tooltips();
            update_toolbar();
            return 0;
        case WM_NOTIFY: {
            auto* notification = reinterpret_cast<NMHDR*>(lparam);
            if (notification && notification->hwndFrom == tooltip_ && notification->code == TTN_GETDISPINFOW) {
                auto* info = reinterpret_cast<NMTTDISPINFOW*>(notification);
                if (info->hdr.idFrom > tools.size()) {
                    const auto index = info->hdr.idFrom - tools.size() - 1;
                    tooltip_text_ = index < options_.size() ? options_[index].hint : std::wstring{};
                    info->lpszText = tooltip_text_.data();
                }
                return 0;
            }
            break;
        }
        case WM_PAINT:
            paint();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_LBUTTONDOWN:
            mouse_down(cursor);
            return 0;
        case WM_LBUTTONDBLCLK:
            double_click(cursor);
            return 0;
        case WM_MOUSEWHEEL:
            if (!preview_.empty()) {
                const int step = GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA;
                const int offset = std::clamp(preview_offset_ - step * std::max(30, selected_.height / 6),
                    0, std::max(0, preview_.height - selected_.height));
                if (offset != preview_offset_) {
                    preview_offset_ = offset;
                    redraw(selected_);
                    redraw(overview_bounds_);
                }
                return 0;
            }
            break;
        case WM_MOUSEMOVE:
            mouse_move(cursor);
            return 0;
        case WM_MOUSELEAVE:
            tracking_mouse_ = false;
            pointer_ = {-1, -1};
            redraw();
            return 0;
        case WM_LBUTTONUP:
            mouse_up(cursor);
            return 0;
        case WM_RBUTTONUP:
            if (mode_ == Mode::Edit) close_editor();
            else leave_mode();
            return 0;
        case WM_CLOSE:
        case WM_DISPLAYCHANGE:
            close_editor();
            return 0;
        case WM_CAPTURECHANGED:
            cancel_drag();
            return 0;
        case WM_ACTIVATE:
            refresh_sample();
            break;
        case WM_TIMER:
            if (wparam == capture_timer) {
                if (mode_ == Mode::Scroll) scroll_tick();
                else if (mode_ == Mode::Record) record_tick();
                return 0;
            }
            if (wparam == sample_timer) {
                refresh_sample();
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (wparam == VK_CONTROL) refresh_sample();
            if (key(wparam)) return 0;
            break;
        case WM_KEYUP:
            if (wparam == VK_CONTROL) refresh_sample();
            break;
        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT) {
                POINT screen{};
                GetCursorPos(&screen);
                ScreenToClient(hwnd_, &screen);
                set_cursor({static_cast<int>(screen.x), static_cast<int>(screen.y)});
                return TRUE;
            }
            break;
        case WM_NCDESTROY: {
            const HWND window = hwnd_;
            hwnd_ = nullptr;
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            return DefWindowProcW(window, msg, wparam, lparam);
        }
        }
        return DefWindowProcW(hwnd_, msg, wparam, lparam);
    }

    void paint() {
        const int region_type = paint_region_ ? GetUpdateRgn(hwnd_, paint_region_, FALSE) : ERROR;
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd_, &ps);
        if (!dc) return;
        const auto dirty = intersect(canvas_, pixel_rect(ps.rcPaint));
        if (dirty.empty()) {
            EndPaint(hwnd_, &ps);
            return;
        }
        try {
            make_buffer(dc);
            HDC target = memory_ ? memory_ : dc;
            const auto visible = intersect(selected_, canvas_);
            // Preserve the disjoint edge strips in the update region when a large selection moves.
            struct {
                RGNDATAHEADER header;
                RECT rectangles[32];
            } region_data{};
            std::span<const RECT> rectangles{&ps.rcPaint, 1};
            if (memory_ && region_type == COMPLEXREGION &&
                GetRegionData(paint_region_, sizeof(region_data), reinterpret_cast<RGNDATA*>(&region_data))) {
                rectangles = {region_data.rectangles, region_data.header.nCount};
            }
            if (memory_) {
                GdiFlush();
                for (const auto& rect : rectangles) {
                    const auto area = intersect(canvas_, pixel_rect(rect));
                    if (!background_.empty()) restore_pixels(background_, area, {});
                    restore_pixels(image_, intersect(area, source_), {source_.x, source_.y});
                    for (auto block : subtract_rect(area, visible)) shade_pixels(block);
                }
                if (region_type == COMPLEXREGION)
                    SelectClipRgn(memory_, paint_region_);
                else
                    IntersectClipRect(memory_, dirty.x, dirty.y, dirty.right(), dirty.bottom());
            } else {
                blit_image(target, background_, {0, 0});
                blit_image(target, image_, {source_.x, source_.y});
                GdiFlush();
            }
            {
                Gdiplus::Graphics graphics(target);
                if (memory_ && region_type == COMPLEXREGION) graphics.SetClip(paint_region_);
                else graphics.SetClip(gdip_rect(dirty));
                if (!memory_) {
                    Gdiplus::SolidBrush shade(screen_shade);
                    for (auto block : subtract_rect(dirty, visible)) fill(graphics, block, shade);
                }
                if (visible.empty()) {
                    if (drag_ == Drag::None) draw_hint(graphics);
                } else {
                    const auto state = graphics.Save();
                    graphics.SetClip(gdip_rect(selected_), Gdiplus::CombineModeIntersect);
                    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                    if (mode_ == Mode::Edit) {
                        for (std::size_t index = 0; index < marks_.size(); ++index)
                            if (editing_text_ != index) draw_mark(graphics, marks_[index]);
                        if (draft_) draw_mark(graphics, *draft_);
                        if (active_mark_ && !text_) draw_focused_mark(graphics);
                    } else if (!preview_.empty()) {
                        draw_scroll_preview(graphics);
                    }
                    graphics.Restore(state);
                    draw_selection(graphics);
                    draw_toolbar(graphics);
                    draw_scroll_overview(graphics);
                }
                if (sample_) draw_sample(graphics, *sample_);
                graphics.Flush(Gdiplus::FlushIntentionSync);
            }
            if (memory_) {
                SelectClipRgn(memory_, nullptr);
                for (const auto& rect : rectangles) {
                    const auto area = intersect(canvas_, pixel_rect(rect));
                    if (!area.empty()) BitBlt(dc, area.x, area.y, area.width, area.height, memory_, area.x, area.y, SRCCOPY);
                }
            }
        } catch (...) {
            EndPaint(hwnd_, &ps);
            throw;
        }
        EndPaint(hwnd_, &ps);
    }

    void make_buffer(HDC dc) {
        if (memory_) return;
        const auto bitmap = bitmap_format(canvas_.width, canvas_.height);
        void* pixels = nullptr;
        buffer_ = CreateDIBSection(dc, &bitmap, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!buffer_) return;
        memory_ = CreateCompatibleDC(dc);
        if (!memory_) {
            DeleteObject(buffer_);
            buffer_ = nullptr;
            return;
        }
        old_bitmap_ = SelectObject(memory_, buffer_);
        if (!old_bitmap_ || old_bitmap_ == HGDI_ERROR) {
            DeleteDC(memory_);
            DeleteObject(buffer_);
            memory_ = nullptr;
            buffer_ = nullptr;
            return;
        }
        buffer_pixels_ = static_cast<std::uint32_t*>(pixels);
    }

    void restore_pixels(const Image& source, Rect area, Point origin) {
        if (area.empty()) return;
        for (int y = area.y; y < area.bottom(); ++y) {
            const auto* row = source.pixels.data() + static_cast<std::size_t>(y - origin.y) * source.width;
            auto* output = buffer_pixels_ + static_cast<std::size_t>(y) * canvas_.width + area.x;
            std::copy_n(row + area.x - origin.x, area.width, output);
        }
    }

    void shade_pixels(Rect area) {
        if (area.empty()) return;
        for (int y = area.y; y < area.bottom(); ++y) {
            auto* row = buffer_pixels_ + static_cast<std::size_t>(y) * canvas_.width + area.x;
            std::transform(row, row + area.width, row, shade_pixel);
        }
    }

    Rect hint_bounds() const { return {monitor_.x, monitor_.y + 34, monitor_.width, 30}; }

    void draw_hint(Gdiplus::Graphics& graphics) {
        const auto hint = hint_bounds();
        Gdiplus::Font font(L"Segoe UI", 15.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush ink(Gdiplus::Color(255, 244, 248, 255));
        Gdiplus::StringFormat centered;
        centered.SetAlignment(Gdiplus::StringAlignmentCenter);
        graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        graphics.DrawString(L"拖动选择截图区域  ·  Esc 取消", -1, &font,
            Gdiplus::RectF(static_cast<float>(hint.x), static_cast<float>(hint.y),
                static_cast<float>(hint.width), static_cast<float>(hint.height)), &centered, &ink);
    }

    Rect selection_badge(Rect selection) const {
        const auto visible = intersect(selection, monitor_);
        if (visible.empty()) return {};
        const int chars = static_cast<int>(std::to_wstring(selection.width).size() +
                                           std::to_wstring(selection.height).size()) + 3;
        const int height = dip(20);
        const int width = dip(8 * chars + 12);
        if (width > monitor_.width || height > monitor_.height) return {};
        const int left = std::clamp(visible.x, monitor_.x, monitor_.right() - width);
        for (const int y : {visible.y - height - dip(5), visible.y + dip(7)}) {
            const Rect label{left, y, width, height};
            if (y >= monitor_.y && label.bottom() <= monitor_.bottom() && intersect(label, toolbar_.bounds).empty())
                return label;
        }
        return {};
    }

    void draw_selection(Gdiplus::Graphics& graphics) {
        Gdiplus::SolidBrush border(accent);
        if (live_) {
            fill(graphics, {selected_.x - 1, selected_.y - 1, selected_.width + 2, 1}, border);
            fill(graphics, {selected_.x - 1, selected_.bottom(), selected_.width + 2, 1}, border);
            fill(graphics, {selected_.x - 1, selected_.y, 1, selected_.height}, border);
            fill(graphics, {selected_.right(), selected_.y, 1, selected_.height}, border);
            return;
        }
        const int bottom = selected_.bottom() - 1;
        const int right = selected_.right() - 1;
        const int middle_x = selected_.x + selected_.width / 2;
        const int middle_y = selected_.y + selected_.height / 2;
        fill(graphics, {selected_.x, selected_.y, selected_.width, 1}, border);
        fill(graphics, {selected_.x, bottom, selected_.width, 1}, border);
        fill(graphics, {selected_.x, selected_.y, 1, selected_.height}, border);
        fill(graphics, {right, selected_.y, 1, selected_.height}, border);

        if (!toolbar_.bounds.empty() && mode_ == Mode::Edit) {
            const int radius = std::max(2, static_cast<int>(std::lround(2.5f * scale_)));
            Gdiplus::SolidBrush inner(Gdiplus::Color(255, 255, 255, 255));
            const std::array handles{
                Point{selected_.x, selected_.y}, Point{middle_x, selected_.y}, Point{right, selected_.y},
                Point{selected_.x, middle_y}, Point{right, middle_y},
                Point{selected_.x, bottom}, Point{middle_x, bottom}, Point{right, bottom}
            };
            for (auto handle : handles) {
                fill(graphics, {handle.x - radius, handle.y - radius, radius * 2 + 1, radius * 2 + 1}, border);
                fill(graphics, {handle.x - radius + 1, handle.y - radius + 1, radius * 2 - 1, radius * 2 - 1}, inner);
            }
        }

        const auto label = selection_badge(selected_);
        if (!label.empty()) {
            std::wstring text = std::to_wstring(selected_.width) + L" × " + std::to_wstring(selected_.height);
            Gdiplus::SolidBrush badge(accent);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            rounded_rect(graphics, label, 4 * scale_, badge);
            draw_ui_text(graphics, label, text, dip(12), RGB(255, 255, 255));
        }
    }

    bool tool_enabled(Tool tool) const {
        if (mode_ == Mode::Scroll) {
            if (tool == Tool::Undo) return scroll_ && scroll_->can_undo();
            if (tool == Tool::Pin || tool == Tool::Copy || tool == Tool::Save) return scroll_->has_image();
            return tool == Tool::Scroll || tool == Tool::Selection || tool == Tool::Cancel;
        }
        if (mode_ == Mode::Record) return tool == Tool::Record || tool == Tool::Selection || tool == Tool::Cancel;
        return tool != Tool::Undo || !history_.empty();
    }

    void draw_toolbar(Gdiplus::Graphics& graphics) {
        if (toolbar_.bounds.empty()) return;
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        const float scale = toolbar_.scale;
        Gdiplus::SolidBrush shadow(Gdiplus::Color(55, 12, 18, 26));
        Gdiplus::SolidBrush surface(Gdiplus::Color(255, 249, 250, 252));
        Gdiplus::SolidBrush active(Gdiplus::Color(255, 223, 236, 255));
        Gdiplus::SolidBrush hover(Gdiplus::Color(255, 235, 239, 245));
        for (Rect bar : {toolbar_.main, toolbar_.options}) {
            if (bar.empty()) continue;
            Rect cast = bar;
            cast.y += editor_pixels(2, scale);
            rounded_rect(graphics, cast, 9 * scale, shadow);
            rounded_rect(graphics, bar, 9 * scale, surface);
        }
        for (int index = 0; index < static_cast<int>(tools.size()); ++index) {
            const auto tool = static_cast<Tool>(index);
            const auto box = button(index);
            const bool selected = mode_ == Mode::Edit
                ? tool_ == tool
                : tool == (mode_ == Mode::Scroll ? Tool::Scroll : Tool::Record);
            const bool enabled = tool_enabled(tool);
            if (selected || (enabled && (box.contains(pointer_) || focused_ == index)))
                rounded_rect(graphics, box, 5 * scale, selected ? active : hover);
            const auto ink = selected ? accent : enabled ? Gdiplus::Color(255, 47, 57, 72) : Gdiplus::Color(255, 161, 171, 185);
            draw_icon(graphics, tool_icons[index], box, scale, ink);
        }
        for (std::size_t index = 0; index < options_.size(); ++index) {
            const auto& option = options_[index];
            const auto box = toolbar_.option_buttons[index];
            const bool highlighted = option.enabled && (box.contains(pointer_) || focused_ == int(tools.size() + index));
            if (option.checked || highlighted) rounded_rect(graphics, box, 5 * scale, option.checked ? active : hover);
            draw_option(graphics, option, box, scale);
        }
    }

    void draw_option(Gdiplus::Graphics& graphics, const Option& option, Rect box, float scale) {
        if (option.action == Choice::Color) {
            const auto rgb = static_cast<COLORREF>(option.value);
            const int side = editor_pixels(14, scale);
            const int x = box.x + (box.width - side) / 2;
            const int y = box.y + (box.height - side) / 2;
            Gdiplus::SolidBrush swatch(Gdiplus::Color(255, GetRValue(rgb), GetGValue(rgb), GetBValue(rgb)));
            graphics.FillEllipse(&swatch, x, y, side, side);
            Gdiplus::Pen outline(Gdiplus::Color(72, 25, 40, 64), scale);
            graphics.DrawEllipse(&outline, x, y, side, side);
            return;
        }

        const auto ink = option.checked ? accent :
            option.enabled ? Gdiplus::Color(255, 47, 57, 72) : Gdiplus::Color(255, 144, 155, 170);
        if (option.action == Choice::Stroke) {
            const float x = box.x + box.width * .5f;
            const float y = box.y + box.height * .5f;
            Gdiplus::Pen sample(ink, std::max(1.4f, option.value * .52f) * scale);
            sample.SetStartCap(Gdiplus::LineCapRound);
            sample.SetEndCap(Gdiplus::LineCapRound);
            graphics.DrawLine(&sample, x - 5.5f * scale, y, x + 5.5f * scale, y);
            return;
        }

        Rect label = box;
        const int padding = editor_pixels(4, scale);
        if (option.icon != Icon::None) {
            auto glyph = box;
            if (!option.text.empty()) {
                glyph.x += padding;
                glyph.width = editor_pixels(17, scale);
                label.x = glyph.right() + editor_pixels(2, scale);
                label.width = box.right() - label.x;
            }
            draw_icon(graphics, option.icon, glyph, scale, ink);
        } else {
            label.x += padding;
            label.width -= padding;
        }
        if (!option.text.empty()) {
            label.width -= padding;
            auto color = option.action == Choice::Info ? RGB(65, 82, 105) : RGB(ink.GetR(), ink.GetG(), ink.GetB());
            draw_ui_text(graphics, label, option.text, editor_pixels(13, scale), color);
        }
    }

    Gdiplus::Color annotation_color() const { return active_mark_ ? marks_[*active_mark_].color : color_; }

    void update_options() {
        options_.clear();
        const auto add = [&](Choice action, Icon glyph, std::wstring hint, int width = 32,
                             bool checked = false, bool enabled = true, std::wstring text = {}, int value = 0) {
            options_.push_back({action, glyph, std::move(text), std::move(hint), width, value, checked, enabled});
        };
        const auto info = [&](int width) {
            add(Choice::Info, Icon::None, status_, width, false, false, status_);
        };
        if (mode_ == Mode::Scroll) {
            info(166);
            add(Choice::ScrollPause, scroll_running_ ? Icon::Pause : Icon::Play,
                scroll_running_ ? L"暂停采集" : L"继续采集", 32, false, !scroll_full_);
            add(Choice::ScrollUndo, Icon::Undo, L"撤销上一段", 32, false, scroll_->can_undo());
            const bool previewing = !preview_.empty();
            add(Choice::ScrollPreview, Icon::Eye, previewing ? L"返回采集" : L"预览长图",
                32, previewing, scroll_->has_image());
            add(Choice::ScrollSave, Icon::Save, L"保存长图为 PNG", 32, false, scroll_->has_image());
            add(Choice::Back, Icon::Back, L"返回标注");
            return;
        }
        if (mode_ == Mode::Record) {
            if (record_stage_ == RecordStage::Setup) {
                add(Choice::SystemAudio, Icon::Speaker, system_audio_ ? L"关闭系统声音" : L"开启系统声音", 32, system_audio_);
                add(Choice::Microphone, Icon::Microphone, microphone_ ? L"关闭麦克风" : L"开启麦克风", 32, microphone_);
                add(Choice::RecordPath, Icon::Folder,
                    record_output_.empty() ? L"选择视频保存位置" : record_output_.wstring(), 130, false, true,
                    record_output_.empty() ? L"视频文件夹" : record_output_.filename().wstring());
                add(Choice::RecordStart, Icon::Record, L"开始录制");
                add(Choice::Back, Icon::Back, L"返回标注");
                if (!status_.empty()) info(160);
            } else if (record_stage_ == RecordStage::Saved) {
                info(135);
                add(Choice::SavedPath, Icon::Copy, record_outcome_.saved_path.wstring() + L"\n点击复制保存路径",
                    212, false, true, record_outcome_.saved_path.filename().wstring());
                add(Choice::RecordFolder, Icon::Folder, L"打开保存文件夹");
                add(Choice::Back, Icon::Back, L"返回标注");
            } else {
                info(148);
                add(Choice::RecordPause, record_paused_ ? Icon::Play : Icon::Pause,
                    record_paused_ ? L"继续录制" : L"暂停录制", 32, record_paused_,
                    record_stage_ == RecordStage::Running && recording_ && recording_->started());
                const bool counting = record_stage_ == RecordStage::Countdown;
                add(Choice::RecordStop, counting ? Icon::Cancel : Icon::Stop,
                    counting ? L"取消倒计时" : L"停止录制", 32, false, record_stage_ != RecordStage::Saving);
            }
            return;
        }

        const Mark* mark = active_mark_ ? &marks_[*active_mark_] : nullptr;
        const auto style = mark ? mark->tool : tool_;
        if (style == Tool::Mosaic) {
            const auto mode = mark ? mark->mosaic : mosaic_mode_;
            const bool area = mode == MosaicMode::Area;
            const int size = mark ? static_cast<int>(std::lround(mark->stroke / mark->scale)) : mosaic_size(mode);
            add(Choice::MosaicArea, Icon::Selection, L"区域马赛克", 32, area);
            add(Choice::MosaicBrush, Icon::Pen, L"马赛克画笔", 32, !area);
            const auto sizes = area ? std::array{6, 12, 20, 32} : std::array{16, 28, 44, 68};
            for (const auto step : sizes) {
                auto label = std::to_wstring(step) + L" px";
                add(Choice::MosaicSize, area ? Icon::Mosaic : Icon::Width,
                    (area ? L"像素块 " : L"画笔直径 ") + label, 59, step == size, true, label, step);
            }
        } else if (style >= Tool::Rectangle && style <= Tool::Text) {
            if (style == Tool::Text) {
                const int size = mark ? static_cast<int>(std::lround(mark->text_size / mark->scale)) : font_size_;
                for (const auto step : {14, 18, 24, 32, 48})
                    add(Choice::Font, Icon::Text, L"字号 " + std::to_wstring(step),
                        46, step == size, true, std::to_wstring(step), step);
            } else {
                const int size = mark ? static_cast<int>(std::lround(mark->stroke / mark->scale)) : stroke_size_;
                for (const auto step : {2, 3, 5, 8, 12})
                    add(Choice::Stroke, Icon::None, L"线宽 " + std::to_wstring(step), 26, step == size, true, {}, step);
            }
            const auto color = annotation_color();
            const COLORREF selected = RGB(color.GetR(), color.GetG(), color.GetB());
            for (const auto value : {RGB(240, 62, 85), RGB(249, 134, 55), RGB(245, 194, 42), RGB(39, 161, 103),
                                     RGB(47, 117, 247), RGB(159, 88, 222), RGB(255, 255, 255), RGB(24, 33, 49)}) {
                const Gdiplus::Color swatch(255, GetRValue(value), GetGValue(value), GetBValue(value));
                add(Choice::Color, Icon::None, hex_text(swatch.GetValue()), 24, value == selected,
                    true, {}, static_cast<int>(value));
            }
            add(Choice::CustomColor, Icon::Palette, L"自定义颜色");
        }
        if (mark) {
            if (mark->tool == Tool::Text) add(Choice::EditText, Icon::Pen, L"编辑文字（F2）");
            add(Choice::Remove, Icon::Trash, L"删除标注（Delete）");
        }
        if (!status_.empty()) info(188);
    }

    void refresh_sample() {
        const bool held = !live_ && GetForegroundWindow() == hwnd_ && (GetAsyncKeyState(VK_CONTROL) & 0x8000);
        std::optional<Sample> next;
        if (held) {
            if (!sampling_) sampling_ = SetTimer(hwnd_, sample_timer, 33, nullptr) != 0;
            POINT cursor{};
            if (GetCursorPos(&cursor) && ScreenToClient(hwnd_, &cursor)) {
                const Point point{cursor.x, cursor.y};
                if (source_.contains(point)) {
                    const auto row = static_cast<std::size_t>(point.y - source_.y) * image_.width;
                    next = Sample{point, image_.pixels[row + point.x - source_.x]};
                } else if (canvas_.contains(point) && !background_.empty()) {
                    const auto row = static_cast<std::size_t>(point.y) * background_.width;
                    next = Sample{point, background_.pixels[row + point.x]};
                }
            }
        } else if (sampling_) {
            KillTimer(hwnd_, sample_timer);
            sampling_ = false;
        }
        if (next != sample_) {
            if (sample_) redraw(sample_bubble(sample_->point).first);
            if (next) redraw(sample_bubble(next->point).first);
            sample_ = next;
        }
    }

    std::pair<Rect, float> sample_bubble(Point point) const {
        const auto& display = selection_display({point.x, point.y, 1, 1}, displays_);
        const auto monitor = display.bounds;
        const float scale = editor_scale(display.dpi);
        const auto px = [scale](int dip) { return editor_pixels(dip, scale); };
        const int width = std::min(px(112), monitor.width);
        const int height = std::min(px(34), monitor.height);
        const int offset = px(18);
        const std::array origins{
            Point{point.x + offset, point.y + offset},
            Point{point.x - offset - width, point.y + offset},
            Point{point.x + offset, point.y - offset - height},
            Point{point.x - offset - width, point.y - offset - height}
        };
        Rect bubble{};
        for (auto origin : origins) {
            const Rect candidate{
                std::clamp(origin.x, monitor.x, monitor.right() - width),
                std::clamp(origin.y, monitor.y, monitor.bottom() - height), width, height
            };
            if (bubble.empty()) bubble = candidate;
            if (!candidate.contains(point) && intersect(candidate, toolbar_.bounds).empty()) {
                bubble = candidate;
                break;
            }
        }
        return {bubble, scale};
    }

    void draw_sample(Gdiplus::Graphics& graphics, const Sample& sample) {
        const auto [bubble, scale] = sample_bubble(sample.point);
        const auto px = [scale](int dip) { return editor_pixels(dip, scale); };
        Gdiplus::SolidBrush surface(Gdiplus::Color(255, 24, 33, 49));
        Gdiplus::SolidBrush white(Gdiplus::Color(255, 255, 255, 255));
        Gdiplus::SolidBrush swatch(Gdiplus::Color(sample.pixel | 0xff000000u));
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        rounded_rect(graphics, bubble, 7 * scale, surface);
        const Rect chip{bubble.x + px(8), bubble.y + (bubble.height - px(16)) / 2, px(16), px(16)};
        fill(graphics, chip, white);
        fill(graphics, {chip.x + 1, chip.y + 1, chip.width - 2, chip.height - 2}, swatch);
        draw_ui_text(graphics, {chip.right() + px(4), bubble.y, bubble.right() - chip.right() - px(10), bubble.height},
            hex_text(sample.pixel), px(13), RGB(255, 255, 255));
    }

    int dip(int value) const { return editor_pixels(value, scale_); }

    Rect button(int index) const { return toolbar_.buttons[index]; }

    bool button_enabled(int index) const {
        if (index < 0) return false;
        if (index < static_cast<int>(tools.size())) return tool_enabled(static_cast<Tool>(index));
        const auto option = index - tools.size();
        return option < options_.size() && options_[option].enabled;
    }

    int button_at(Point point) const {
        if (!toolbar_.bounds.contains(point)) return -1;
        for (int index = 0; index < static_cast<int>(toolbar_.buttons.size()); ++index)
            if (button(index).contains(point) && button_enabled(index)) return index;
        for (std::size_t index = 0; index < toolbar_.option_buttons.size(); ++index) {
            if (options_[index].enabled && toolbar_.option_buttons[index].contains(point))
                return static_cast<int>(tools.size() + index);
        }
        return -1;
    }

    void create_tooltips() {
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
        InitCommonControlsEx(&controls);
        tooltip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
            hwnd_, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!tooltip_) return;
        SendMessageW(tooltip_, TTM_SETDELAYTIME, TTDT_INITIAL, 440);
        SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, 440);
        for (std::size_t i = 0; i < tools.size(); ++i) {
            TTTOOLINFOW tool{};
            tool.cbSize = sizeof(tool);
            tool.uFlags = TTF_SUBCLASS;
            tool.hwnd = hwnd_;
            tool.uId = i + 1;
            tool.lpszText = const_cast<wchar_t*>(tools[i]);
            SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
        }
    }

    void update_toolbar() {
        Rect visible = intersect(selected_, canvas_);
        toolbar_ = {};
        if (!visible.empty() && drag_ != Drag::Select && drag_ != Drag::Resize && drag_ != Drag::Move) {
            const auto& display = selection_display(visible, displays_);
            monitor_ = display.bounds;
            scale_ = editor_scale(display.dpi);
            update_options();
            std::vector<int> widths;
            widths.reserve(options_.size());
            for (const auto& option : options_) widths.push_back(option.width);
            toolbar_ = place_editor_toolbar(visible, displays_, editor_tool_widths, widths);
            if (focused_ >= 0 && !button_enabled(focused_)) focused_ = -1;
        } else {
            options_.clear();
        }
        update_scroll_overview(visible);
        if (live_ && (live_main_ != toolbar_.main || live_options_ != toolbar_.options ||
                      live_overview_ != overview_in_selection()) && !apply_live_region()) {
            if (recording_) recording_->stop();
            else {
                pause_scroll();
                set_live(false);
            }
        }
        if (tooltip_) update_tooltips();
    }

    void update_tooltips() {
        std::vector<Rect> next(tools.size() + toolbar_.option_buttons.size());
        std::copy(toolbar_.buttons.begin(), toolbar_.buttons.end(), next.begin());
        for (std::size_t i = 0; i < toolbar_.option_buttons.size(); ++i)
            if (!options_[i].hint.empty()) next[tools.size() + i] = toolbar_.option_buttons[i];
        if (next == tooltip_rects_) return;

        SendMessageW(tooltip_, TTM_POP, 0, 0);
        TTTOOLINFOW tool{};
        tool.cbSize = sizeof(tool);
        tool.hwnd = hwnd_;
        tool.uFlags = TTF_SUBCLASS;
        tool.lpszText = LPSTR_TEXTCALLBACKW;
        while (tooltip_options_ < toolbar_.option_buttons.size()) {
            tool.uId = tools.size() + tooltip_options_ + 1;
            if (!SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool))) break;
            ++tooltip_options_;
        }
        for (std::size_t i = 0; i < tools.size() + tooltip_options_; ++i) {
            tool.uId = i + 1;
            tool.rect = i < next.size() ? native_rect(next[i]) : RECT{};
            SendMessageW(tooltip_, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&tool));
        }
        tooltip_rects_ = std::move(next);
    }

    static int edges_at_box(Point point, Rect box, int margin) {
        if (box.empty() || !outset(box, margin + 1).contains(point)) return 0;
        const int left = std::abs(point.x - box.x), right = std::abs(point.x - box.right());
        const int top = std::abs(point.y - box.y), bottom = std::abs(point.y - box.bottom());
        int edges = 0;
        if (std::min(left, right) <= margin) edges |= left <= right ? Left : Right;
        if (std::min(top, bottom) <= margin) edges |= top <= bottom ? Top : Bottom;
        return edges;
    }

    Rect mark_focus_box() const {
        return active_mark_ ? outset(mark_bounds(marks_[*active_mark_]), std::max(3, dip(4))) : Rect{};
    }

    void draw_focused_mark(Gdiplus::Graphics& graphics) {
        const auto box = mark_focus_box();
        Gdiplus::Pen outline(accent, 1.0f);
        outline.SetDashStyle(Gdiplus::DashStyleDash);
        graphics.DrawRectangle(&outline, gdip_rect(box));
        Gdiplus::SolidBrush white(Gdiplus::Color(255, 255, 255, 255));
        const auto radius = std::max(2, dip(3));
        for (auto corner : {Point{box.x, box.y}, Point{box.right(), box.y}, Point{box.x, box.bottom()}, Point{box.right(), box.bottom()}}) {
            const Rect handle{corner.x - radius, corner.y - radius, radius * 2, radius * 2};
            fill(graphics, handle, white);
            Gdiplus::Pen edge(accent, 1.0f);
            graphics.DrawRectangle(&edge, gdip_rect(handle));
        }
    }

    std::optional<std::size_t> mark_at(Point point) const {
        if (!selected_.contains(point)) return std::nullopt;
        std::optional<std::size_t> interior;
        for (std::size_t i = marks_.size(); i > 0; --i) {
            const auto index = i - 1;
            const auto hit = hit_mark(marks_[index], point, std::max(3, dip(4)));
            if (hit == MarkHit::Ink) return index;
            if (hit == MarkHit::Inside && !interior && (tool_ == Tool::Selection || active_mark_ == index))
                interior = index;
        }
        return interior;
    }

    int mark_edges(Point point) const {
        if (!active_mark_) return 0;
        const int edges = edges_at_box(point, mark_focus_box(), std::max(3, dip(5)));
        // Only the four displayed corner handles resize an annotation.
        return (edges & (Left | Right)) && (edges & (Top | Bottom)) ? edges : 0;
    }

    void set_cursor(Point point) {
        LPCWSTR icon = mode_ == Mode::Edit ? IDC_CROSS : IDC_ARROW;
        int edges = 0;
        bool over_mark = false;
        if (mode_ == Mode::Edit && !toolbar_.bounds.contains(point)) {
            if (drag_ == Drag::Resize || drag_ == Drag::ResizeMark) {
                edges = resize_edges_;
            } else if (drag_ == Drag::None && !draw_over_annotation()) {
                edges = mark_edges(point);
                if (!edges) over_mark = mark_at(point).has_value();
                if (!edges && !over_mark) edges = edges_at_box(point, selected_, std::max(3, dip(5)));
            }
        }
        if (toolbar_.bounds.contains(point) && drag_ == Drag::None) {
            icon = button_at(point) >= 0 ? IDC_HAND : IDC_ARROW;
        } else if (edges == (Left | Top) || edges == (Right | Bottom)) {
            icon = IDC_SIZENWSE;
        } else if (edges == (Right | Top) || edges == (Left | Bottom)) {
            icon = IDC_SIZENESW;
        } else if (edges & (Left | Right)) {
            icon = IDC_SIZEWE;
        } else if (edges & (Top | Bottom)) {
            icon = IDC_SIZENS;
        } else if (drag_ == Drag::MoveMark || drag_ == Drag::Move || over_mark ||
                   (mode_ == Mode::Edit && tool_ == Tool::Selection && selected_.contains(point))) {
            icon = IDC_SIZEALL;
        } else if (tool_ == Tool::Text && selected_.contains(point) && mode_ == Mode::Edit) {
            icon = IDC_IBEAM;
        }
        SetCursor(LoadCursorW(nullptr, icon));
    }

    static Point constrain(Point point, Rect bounds) {
        return {std::clamp(point.x, bounds.x, bounds.right()), std::clamp(point.y, bounds.y, bounds.bottom())};
    }

    int mosaic_size(MosaicMode mode) const {
        return mode == MosaicMode::Area ? mosaic_area_size_ : mosaic_brush_size_;
    }

    bool draw_over_annotation() const {
        return tool_ != Tool::Selection && (GetKeyState(VK_SHIFT) & 0x8000);
    }

    void mouse_down(Point point) {
        if (text_) finish_text(true);
        SetFocus(hwnd_);
        focused_ = -1;
        if (toolbar_.bounds.contains(point)) {
            pressed_ = button_at(point);
            if (pressed_ >= 0) SetCapture(hwnd_);
            redraw();
            return;
        }
        if (mode_ != Mode::Edit) return;

        status_.clear();
        previous_ = selected_;
        const auto available = intersect(canvas_, source_);
        drag_origin_ = constrain(point, available);
        const bool draw_over = draw_over_annotation();
        resize_edges_ = draw_over ? 0 : mark_edges(point);
        const auto found = resize_edges_ || draw_over ? std::nullopt : mark_at(point);
        if (resize_edges_ != 0) {
            drag_mark_ = marks_[*active_mark_];
            drag_ = Drag::ResizeMark;
        } else if (found) {
            active_mark_ = found;
            drag_mark_ = marks_[*active_mark_];
            drag_ = Drag::MoveMark;
        } else if (!draw_over && (resize_edges_ = edges_at_box(point, selected_, std::max(3, dip(5)))) != 0) {
            active_mark_.reset();
            drag_ = Drag::Resize;
        } else if (selected_.contains(point)) {
            active_mark_.reset();
            if (tool_ == Tool::Text) {
                open_text(point);
                return;
            }
            if (tool_ == Tool::Selection) {
                drag_ = Drag::Move;
            } else {
                drag_ = Drag::Mark;
                draft_.emplace();
                draft_->tool = tool_;
                draft_->first = point;
                draft_->last = point;
                draft_->color = color_;
                draft_->scale = scale_;
                draft_->mosaic = mosaic_mode_;
                draft_->stroke = std::max(1.0f,
                    (tool_ == Tool::Mosaic ? mosaic_size(mosaic_mode_) : stroke_size_) * scale_);
                if (tool_ == Tool::Pen || (tool_ == Tool::Mosaic && mosaic_mode_ == MosaicMode::Brush))
                    draft_->path.emplace_back(static_cast<float>(point.x), static_cast<float>(point.y));
            }
        } else if (tool_ == Tool::Selection && available.contains(point)) {
            active_mark_.reset();
            drag_ = Drag::Select;
        } else {
            active_mark_.reset();
            update_toolbar();
            redraw();
            return;
        }
        SetCapture(hwnd_);
        update_toolbar();
        if (drag_ == Drag::Select && previous_.empty()) redraw(hint_bounds());
        else redraw();
    }

    void double_click(Point point) {
        if (mode_ != Mode::Edit || draw_over_annotation() || text_ || toolbar_.bounds.contains(point)) return;
        auto found = mark_at(point);
        if (found && marks_[*found].tool == Tool::Text) {
            active_mark_ = found;
            update_toolbar();
            open_text(marks_[*found].first, found);
        }
    }

    void mouse_move(Point point) {
        const int previous_button = button_at(pointer_);
        pointer_ = point;
        if (!tracking_mouse_) {
            TRACKMOUSEEVENT tracker{sizeof(tracker), TME_LEAVE, hwnd_, 0};
            tracking_mouse_ = TrackMouseEvent(&tracker) != FALSE;
        }
        if (sampling_) refresh_sample();
        if (drag_ != Drag::None)
            update_drag(point);
        else if (previous_button != button_at(point))
            redraw();
        set_cursor(point);
    }

    void update_drag(Point point) {
        const auto previous_selection = selected_;
        const auto available = intersect(canvas_, source_);
        const auto limit = constrain(point, available);
        switch (drag_) {
        case Drag::Select:
            selected_ = rect_between(drag_origin_, limit);
            break;
        case Drag::Resize:
            selected_ = resize_bounds(previous_, limit, resize_edges_);
            break;
        case Drag::Move: {
            int max_x = available.right() - previous_.width;
            int max_y = available.bottom() - previous_.height;
            selected_.x = max_x < available.x ? previous_.x : std::clamp(previous_.x + point.x - drag_origin_.x, available.x, max_x);
            selected_.y = max_y < available.y ? previous_.y : std::clamp(previous_.y + point.y - drag_origin_.y, available.y, max_y);
            break;
        }
        case Drag::Mark:
            if (draft_) {
                const auto end = constrain(point, selected_);
                if (!draft_->path.empty() && draft_->last != end)
                    draft_->path.emplace_back(static_cast<float>(end.x), static_cast<float>(end.y));
                draft_->last = end;
            }
            break;
        case Drag::MoveMark:
        case Drag::ResizeMark: {
            const auto original = mark_bounds(*drag_mark_);
            const Point delta{limit.x - drag_origin_.x, limit.y - drag_origin_.y};
            auto adjusted = original;
            if (drag_ == Drag::MoveMark && (delta.x != 0 || delta.y != 0)) {
                adjusted.x += delta.x;
                adjusted.y += delta.y;
                if (delta.x && original.width <= selected_.width)
                    adjusted.x = std::clamp(adjusted.x, selected_.x, selected_.right() - original.width);
                if (delta.y && original.height <= selected_.height)
                    adjusted.y = std::clamp(adjusted.y, selected_.y, selected_.bottom() - original.height);
            } else if (drag_ == Drag::ResizeMark && (delta.x != 0 || delta.y != 0)) {
                const Point handle{
                    delta.x + (resize_edges_ & Left ? original.x : original.right()),
                    delta.y + (resize_edges_ & Top ? original.y : original.bottom())
                };
                adjusted = resize_bounds(original, constrain(handle, selected_), resize_edges_);
            }
            drag_changed_ = adjusted != original;
            auto next = *drag_mark_;
            if (drag_changed_) transform_mark(next, original, adjusted);
            marks_[*active_mark_] = std::move(next);
            break;
        }
        case Drag::None: return;
        }
        if (drag_ == Drag::Select || drag_ == Drag::Move || drag_ == Drag::Resize) {
            if (selected_ != previous_selection) redraw_selection(previous_selection);
        } else {
            redraw();
        }
    }

    void mouse_up(Point point) {
        if (pressed_ >= 0) {
            const int index = std::exchange(pressed_, -1);
            ReleaseCapture();
            if (button_at(point) == index) press_button(index);
            else redraw();
            return;
        }
        if (drag_ == Drag::None) return;
        update_drag(point);
        const auto drag = std::exchange(drag_, Drag::None);
        ReleaseCapture();
        if (drag == Drag::Mark) {
            auto mark = std::exchange(draft_, std::nullopt);
            if (mark) commit_draft(std::move(*mark));
        } else if (drag == Drag::MoveMark || drag == Drag::ResizeMark) {
            if (drag_changed_) {
                auto& mark = marks_[*active_mark_];
                prepare_mark(mark);
                history_.push_back({UndoType::Change, {}, *active_mark_, std::move(drag_mark_)});
            }
            drag_mark_.reset();
            drag_changed_ = false;
        } else if (selected_.empty()) {
            selected_ = previous_;
        } else if (!previous_.empty() && selected_ != previous_) {
            history_.push_back({UndoType::Crop, previous_, 0, {}});
        }
        update_toolbar();
        if (drag == Drag::Select && !selected_.empty() && entry_ != EditorEntry::Screenshot) {
            const auto entry = std::exchange(entry_, EditorEntry::Screenshot);
            enter_mode(entry == EditorEntry::Scroll ? Mode::Scroll : Mode::Record);
        }
        redraw();
    }

    void cancel_drag() {
        const int pressed = std::exchange(pressed_, -1);
        if (drag_ == Drag::None) {
            if (pressed >= 0) redraw();
            return;
        }
        drag_ = Drag::None;
        selected_ = previous_;
        if (drag_mark_ && active_mark_) marks_[*active_mark_] = std::move(*drag_mark_);
        drag_mark_.reset();
        drag_changed_ = false;
        draft_.reset();
        update_toolbar();
        redraw();
    }

    void prepare_mark(Mark& mark) {
        if (mark.tool == Tool::Text) {
            HDC dc = GetDC(hwnd_);
            FontExtent measured(mark);
            if (dc) {
                measured.measure(dc, mark);
                ReleaseDC(hwnd_, dc);
            }
            mark.text_extent = measured.extent;
        }
        if (mark.tool == Tool::Mosaic) {
            const bool brush = mark.mosaic == MosaicMode::Brush;
            auto bounds = mark_bounds(mark);
            if (brush) bounds = outset(bounds, static_cast<int>(std::ceil(mark.stroke / 2)) + 1);
            mark.mosaic_area = intersect(bounds, source_);
            if (!mark.mosaic_area.empty()) {
                const int block = std::max(4, static_cast<int>(std::lround(mark.stroke * (brush ? .35f : 1.0f))));
                mark.tiles = std::make_shared<Image>(pixelate(image_, source_, mark.mosaic_area, block));
            }
        }
    }

    void commit_draft(Mark mark) {
        if (mark.path.empty()) {
            if (mark.tool == Tool::Arrow) {
                if (mark.first == mark.last) return;
            } else if (rect_between(mark.first, mark.last).empty()) {
                return;
            }
        }
        commit_mark(std::move(mark));
    }

    void commit_mark(Mark mark) {
        prepare_mark(mark);
        const auto index = marks_.size();
        marks_.push_back(std::move(mark));
        try {
            history_.push_back({UndoType::Add, {}, index, {}});
        } catch (...) {
            marks_.pop_back();
            throw;
        }
        active_mark_ = index;
    }

    void change_mark(std::size_t index, Mark mark) {
        prepare_mark(mark);
        history_.push_back({UndoType::Change, {}, index, marks_[index]});
        marks_[index] = std::move(mark);
    }

    void remove_mark() {
        if (!active_mark_) return;
        const auto index = *active_mark_;
        history_.push_back({UndoType::Remove, {}, index, marks_[index]});
        marks_.erase(marks_.begin() + static_cast<std::ptrdiff_t>(index));
        active_mark_.reset();
    }

    void undo_edit() {
        if (history_.empty()) return;
        auto step = std::move(history_.back());
        history_.pop_back();
        active_mark_.reset();
        switch (step.type) {
        case UndoType::Crop: selected_ = step.previous_selection; break;
        case UndoType::Add: marks_.erase(marks_.begin() + static_cast<std::ptrdiff_t>(step.index)); break;
        case UndoType::Change:
            marks_[step.index] = std::move(*step.mark);
            active_mark_ = step.index;
            break;
        case UndoType::Remove:
            marks_.insert(marks_.begin() + static_cast<std::ptrdiff_t>(step.index), std::move(*step.mark));
            active_mark_ = step.index;
            break;
        }
    }

    static LRESULT CALLBACK text_proc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data) {
        auto* self = reinterpret_cast<Editor*>(data);
        if ((message == WM_KEYDOWN || message == WM_KEYUP) && wparam == VK_CONTROL)
            self->refresh_sample();
        if (message == WM_NCDESTROY) {
            RemoveWindowSubclass(edit, text_proc, id);
            if (self->text_ == edit) {
                self->text_ = nullptr;
                self->editing_text_.reset();
            }
        }
        if (message == WM_KEYDOWN && (wparam == VK_RETURN || wparam == VK_ESCAPE)) {
            // Let an active IME composition consume Enter and Escape first.
            HIMC input = ImmGetContext(edit);
            const bool composing = input && ImmGetCompositionStringW(input, GCS_COMPSTR, nullptr, 0) > 0;
            if (input) ImmReleaseContext(edit, input);
            if (!composing) {
                try {
                    self->finish_text(wparam == VK_RETURN);
                } catch (...) {
                    MessageBoxW(self->hwnd_, L"无法添加文字。", L"Pastepin", MB_OK | MB_ICONERROR);
                }
                return 0;
            }
        }
        return DefSubclassProc(edit, message, wparam, lparam);
    }

    void open_text(Point point, std::optional<std::size_t> editing = std::nullopt) {
        if (text_) return;
        const auto visible = intersect(selected_, canvas_);
        const int height = dip(30);
        const int width = std::min(dip(250), canvas_.width);
        const int left = std::clamp(point.x, 0, canvas_.right() - width);
        const int top = std::clamp(point.y, 0, std::max(0, canvas_.bottom() - height));
        text_anchor_ = editing ? marks_[*editing].first
            : Point{std::min(point.x, std::max(visible.x, visible.right() - dip(12))),
                    std::min(point.y, std::max(visible.y, visible.bottom() - dip(20)))};
        if (text_font_) DeleteObject(text_font_);
        text_font_ = CreateFontW(-dip(17), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        text_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", editing ? marks_[*editing].text.c_str() : L"",
            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            left, top, width, height, hwnd_, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!text_) throw std::runtime_error("Cannot create text input");
        if (text_font_) SendMessageW(text_, WM_SETFONT, reinterpret_cast<WPARAM>(text_font_), TRUE);
        SendMessageW(text_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"输入文字后按 Enter"));
        if (!SetWindowSubclass(text_, text_proc, 1, reinterpret_cast<DWORD_PTR>(this))) {
            HWND failed = std::exchange(text_, nullptr);
            DestroyWindow(failed);
            throw std::runtime_error("Cannot initialize text input");
        }
        editing_text_ = editing;
        SetFocus(text_);
        if (editing) SendMessageW(text_, EM_SETSEL, 0, -1);
        update_toolbar();
        redraw();
    }

    void finish_text(bool commit) {
        if (!text_) return;
        HWND input = text_;
        auto editing = std::exchange(editing_text_, std::nullopt);
        std::wstring text;
        if (commit) {
            const auto length = GetWindowTextLengthW(input);
            text.resize(static_cast<std::size_t>(length) + 1);
            text.resize(GetWindowTextW(input, text.data(), length + 1));
        }
        text_ = nullptr;
        DestroyWindow(input);
        SetFocus(hwnd_);
        if (std::any_of(text.begin(), text.end(), [](wchar_t ch) { return !std::iswspace(ch); })) {
            if (editing) {
                auto mark = marks_[*editing];
                if (mark.text != text) {
                    mark.text = std::move(text);
                    change_mark(*editing, std::move(mark));
                }
            } else {
                Mark mark;
                mark.tool = Tool::Text;
                mark.color = color_;
                mark.first = text_anchor_;
                mark.scale = scale_;
                mark.text_size = font_size_ * scale_;
                mark.text = std::move(text);
                commit_mark(std::move(mark));
            }
        }
        update_toolbar();
        redraw();
    }

    bool key(WPARAM key) {
        if (key == VK_ESCAPE) {
            if (mode_ == Mode::Edit) close_editor();
            else leave_mode();
            return true;
        }
        if (toolbar_.bounds.empty()) return false;
        if (key == VK_F2 && mode_ == Mode::Edit && active_mark_ && marks_[*active_mark_].tool == Tool::Text) {
            open_text(marks_[*active_mark_].first, active_mark_);
            return true;
        }
        if (key == VK_DELETE && mode_ == Mode::Edit && active_mark_) {
            remove_mark();
            update_toolbar();
            redraw();
            return true;
        }
        if (key == VK_TAB) {
            const int count = static_cast<int>(tools.size() + options_.size());
            const bool backwards = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            int next = focused_ < 0 ? (backwards ? 0 : count - 1) : focused_;
            for (int i = 0; i < count; ++i) {
                next = (next + (backwards ? count - 1 : 1)) % count;
                if (button_enabled(next)) {
                    focused_ = next;
                    break;
                }
            }
            redraw();
            return true;
        }
        if (key == VK_RETURN || (key == VK_SPACE && focused_ >= 0)) {
            if (focused_ >= 0) press_button(focused_);
            else if (mode_ == Mode::Edit) activate(Tool::Copy);
            return true;
        }
        if ((GetKeyState(VK_CONTROL) & 0x8000) == 0) return false;
        switch (key) {
        case 'Z': activate(Tool::Undo); return true;
        case 'C': activate(Tool::Copy); return true;
        case 'S': activate(Tool::Save); return true;
        default: return false;
        }
    }

    void change_color(COLORREF color) {
        color_ = Gdiplus::Color(255, GetRValue(color), GetGValue(color), GetBValue(color));
        if (active_mark_) {
            auto mark = marks_[*active_mark_];
            if (mark.color.GetValue() == color_.GetValue()) return;
            mark.color = color_;
            change_mark(*active_mark_, std::move(mark));
        }
    }

    void choose_color() {
        auto ink = annotation_color();
        CHOOSECOLORW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = hwnd_;
        dialog.rgbResult = RGB(ink.GetR(), ink.GetG(), ink.GetB());
        dialog.lpCustColors = custom_colors_.data();
        dialog.Flags = CC_RGBINIT | CC_FULLOPEN;
        if (ChooseColorW(&dialog)) change_color(dialog.rgbResult);
    }

    void change_size(Choice type, int value) {
        switch (type) {
        case Choice::Font: font_size_ = value; break;
        case Choice::MosaicSize: {
            auto mode = active_mark_ ? marks_[*active_mark_].mosaic : mosaic_mode_;
            if (mode == MosaicMode::Area) mosaic_area_size_ = value;
            else mosaic_brush_size_ = value;
            break;
        }
        default: stroke_size_ = value; break;
        }
        if (active_mark_) {
            auto mark = marks_[*active_mark_];
            auto& size = type == Choice::Font ? mark.text_size : mark.stroke;
            if (size == value * mark.scale) return;
            size = value * mark.scale;
            if (mark.tool == Tool::Mosaic) mark.tiles.reset();
            change_mark(*active_mark_, std::move(mark));
        }
    }

    void change_mosaic_mode(MosaicMode mode) {
        mosaic_mode_ = mode;
        if (active_mark_ && marks_[*active_mark_].mosaic != mode) {
            active_mark_.reset();
            tool_ = Tool::Mosaic;
        }
    }

    void undo_scroll() {
        if (!scroll_->undo()) return;
        pause_scroll();
        scroll_full_ = false;
        status_ = L"已撤销。请滚回上一段";
        if (!preview_.empty()) {
            preview_ = scroll_->image();
            preview_offset_ = std::clamp(preview_offset_, 0, std::max(0, preview_.height - selected_.height));
            status_ = L"已撤销上一段";
        }
    }

    void choose_option(Option option) {
        switch (option.action) {
        case Choice::Info: return;
        case Choice::Stroke:
        case Choice::Font:
        case Choice::MosaicSize: change_size(option.action, option.value); break;
        case Choice::Color: change_color(static_cast<COLORREF>(option.value)); break;
        case Choice::CustomColor: choose_color(); break;
        case Choice::MosaicArea: change_mosaic_mode(MosaicMode::Area); break;
        case Choice::MosaicBrush: change_mosaic_mode(MosaicMode::Brush); break;
        case Choice::EditText:
            if (active_mark_) open_text(marks_[*active_mark_].first, active_mark_);
            return;
        case Choice::Remove: remove_mark(); break;
        case Choice::ScrollPause:
            if (scroll_running_) {
                pause_scroll();
                status_ = L"采集已暂停";
            } else {
                resume_scroll();
            }
            break;
        case Choice::ScrollUndo: undo_scroll(); break;
        case Choice::ScrollPreview: show_scroll_preview(); break;
        case Choice::ScrollSave: activate(Tool::Save); return;
        case Choice::Back: leave_mode(); return;
        case Choice::SystemAudio: system_audio_ = !system_audio_; break;
        case Choice::Microphone: microphone_ = !microphone_; break;
        case Choice::RecordPath: {
            auto path = choose_recording_path(hwnd_);
            if (!path.empty()) {
                record_replace_ = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
                record_output_ = std::move(path);
                status_.clear();
            }
            break;
        }
        case Choice::RecordStart: begin_inline_recording(); break;
        case Choice::RecordPause:
            if (recording_ && recording_->started() && record_stage_ == RecordStage::Running) {
                record_paused_ = !record_paused_;
                recording_->pause(record_paused_);
            }
            break;
        case Choice::RecordStop: stop_inline_recording(); return;
        case Choice::SavedPath:
            copy_text(record_outcome_.saved_path.wstring());
            status_ = L"保存路径已复制";
            break;
        case Choice::RecordFolder:
            if (open_recording_folder(hwnd_, record_outcome_.saved_path)) {
                DestroyWindow(hwnd_);
                return;
            }
            status_ = L"无法打开保存文件夹";
            break;
        }
        update_toolbar();
        redraw();
    }

    void press_button(int index) {
        if (!button_enabled(index)) return;
        if (index < static_cast<int>(tools.size())) activate(static_cast<Tool>(index));
        else choose_option(options_[index - tools.size()]);
    }

    void activate(Tool tool) {
        if (!tool_enabled(tool)) return;
        if (mode_ != Mode::Edit && (tool == Tool::Selection || tool == Tool::Cancel)) {
            leave_mode();
            return;
        }
        switch (tool) {
        case Tool::Cancel: close_editor(); return;
        case Tool::Undo:
            if (mode_ == Mode::Scroll) undo_scroll();
            else undo_edit();
            break;
        case Tool::Pin:
        case Tool::Copy:
        case Tool::Save: {
            const bool stitched = mode_ == Mode::Scroll;
            if (stitched) {
                pause_scroll();
                status_ = L"采集已暂停";
                update_toolbar();
                redraw();
            }
            auto image = stitched ? scroll_->image() : export_image();
            if (tool == Tool::Pin) {
                pin_image(std::move(image), screen_area());
                DestroyWindow(hwnd_);
                return;
            }
            const bool complete = tool == Tool::Copy ? (copy_image(image), true) : save_image(hwnd_, image, stitched);
            if (complete) {
                if (tool == Tool::Copy || !stitched) {
                    DestroyWindow(hwnd_);
                    return;
                }
                status_ = L"长图已保存";
            }
            break;
        }
        case Tool::Scroll: enter_mode(Mode::Scroll); return;
        case Tool::Record: enter_mode(Mode::Record); return;
        default:
            status_.clear();
            active_mark_.reset();
            tool_ = tool;
            break;
        }
        update_toolbar();
        redraw();
    }

    Rect screen_area() const {
        return {selected_.x + desktop_.x, selected_.y + desktop_.y, selected_.width, selected_.height};
    }

    Rect overview_in_selection() const {
        return intersect(overview_bounds_, selected_).empty() ? Rect{} : overview_bounds_;
    }

    bool apply_live_region() {
        const bool bars_overlap = !intersect(toolbar_.main, selected_).empty() ||
                                  !intersect(toolbar_.options, selected_).empty();
        auto overview = overview_in_selection();
        bool overlap = bars_overlap || !overview.empty();
        if (overlap && !excluded_ && !SetWindowDisplayAffinity(hwnd_, WDA_EXCLUDEFROMCAPTURE)) {
            if (bars_overlap) {
                status_ = L"请缩小选区，为控制栏留出空间。";
                return false;
            }
            overview_overlaps_allowed_ = false;
            overview_bounds_ = {};
            overview = {};
            overlap = false;
        }

        HRGN shape = CreateRectRgn(0, 0, canvas_.width, canvas_.height);
        HRGN hole = CreateRectRgn(selected_.x, selected_.y, selected_.right(), selected_.bottom());
        bool success = shape && hole && CombineRgn(shape, shape, hole, RGN_DIFF) != ERROR;
        if (success && overlap) {
            for (auto bar : {toolbar_.main, toolbar_.options, overview}) {
                if (bar.empty()) continue;
                SetRectRgn(hole, bar.x, bar.y, bar.right(), bar.bottom());
                if (CombineRgn(shape, shape, hole, RGN_OR) == ERROR) success = false;
            }
        }
        if (hole) DeleteObject(hole);
        if (!success || !SetWindowRgn(hwnd_, shape, TRUE)) {
            if (shape) DeleteObject(shape);
            if (overlap) SetWindowDisplayAffinity(hwnd_, WDA_NONE);
            status_ = L"无法显示实时选区，请重新选择。";
            return false;
        }

        if (!overlap && excluded_) SetWindowDisplayAffinity(hwnd_, WDA_NONE);
        excluded_ = overlap;
        live_main_ = toolbar_.main;
        live_options_ = toolbar_.options;
        live_overview_ = overview;
        return true;
    }

    bool set_live(bool live) {
        if (live == live_) return true;
        if (!live) {
            SetWindowRgn(hwnd_, nullptr, TRUE);
            if (excluded_) SetWindowDisplayAffinity(hwnd_, WDA_NONE);
            excluded_ = false;
            live_ = false;
            redraw();
            return true;
        }
        if (!apply_live_region()) return false;
        live_ = true;
        sample_.reset();
        if (sampling_) KillTimer(hwnd_, sample_timer);
        sampling_ = false;
        DwmFlush();
        const auto region = screen_area();
        if (HWND target = WindowFromPoint({region.x + region.width / 2, region.y + region.height / 2});
            target && target != hwnd_) {
            SetForegroundWindow(GetAncestor(target, GA_ROOT));
        }
        redraw();
        return true;
    }

    void enter_mode(Mode mode) {
        if (mode_ == mode) return;
        if (mode_ != Mode::Edit || selected_.empty()) return;
        if (intersect(selected_, canvas_) != selected_ || selected_.height < 16 ||
            (mode == Mode::Record && selected_.width < 16)) {
            status_ = mode == Mode::Record ? L"请在屏幕内选择至少 16 × 16 像素。"
                                           : L"请在屏幕内选择至少 16 像素高的区域。";
            update_toolbar();
            redraw();
            return;
        }
        if (mode == Mode::Record && recording_in_progress()) {
            status_ = L"请先停止正在进行的录制。";
            update_toolbar();
            redraw();
            return;
        }
        focused_ = -1;
        active_mark_.reset();
        record_output_.clear();
        record_outcome_ = {};
        record_stage_ = RecordStage::Setup;
        record_replace_ = false;
        mode_ = mode;
        status_.clear();
        if (mode == Mode::Scroll) {
            scroll_.emplace();
            scroll_full_ = false;
            overview_overlaps_allowed_ = true;
            try {
                // Start with the visible desktop we froze before showing the overlay.
                if (background_.empty()) {
                    scroll_->sample(crop_selected(image_, {source_.x, source_.y}));
                } else {
                    scroll_->sample(crop_selected(background_, {}));
                }
            } catch (const std::exception&) {
                scroll_full_ = true;
                status_ = L"无法开始长截图，请缩小选区";
                update_toolbar();
                redraw();
                return;
            }
            resume_scroll();
        } else {
            update_toolbar();
        }
        redraw();
    }

    void leave_mode() {
        if (recording_) {
            stop_inline_recording();
            return;
        }
        KillTimer(hwnd_, capture_timer);
        set_live(false);
        scroll_.reset();
        scroll_running_ = false;
        scroll_full_ = false;
        preview_ = {};
        mode_ = Mode::Edit;
        focused_ = -1;
        status_.clear();
        update_toolbar();
        SetForegroundWindow(hwnd_);
        redraw();
    }

    void pause_scroll() {
        scroll_running_ = false;
        KillTimer(hwnd_, capture_timer);
    }

    void resume_scroll() {
        if (scroll_full_) return;
        preview_ = {};
        scroll_->resume();
        scroll_running_ = true;
        status_ = L"在选区内缓慢向下滚动";
        update_toolbar();
        if (!set_live(true)) {
            scroll_running_ = false;
        } else if (!SetTimer(hwnd_, capture_timer, 200, nullptr)) {
            scroll_running_ = false;
            set_live(false);
            status_ = L"暂时无法启动长截图";
        }
        update_toolbar();
    }

    void scroll_tick() {
        if (!scroll_running_ || !live_) return;
        const auto area = screen_area();
        try {
            switch (scroll_->sample(capture_rect(area))) {
            case ScrollFrame::unchanged: return;
            case ScrollFrame::first_frame:
            case ScrollFrame::added:
                status_ = L"已拼接 " + std::to_wstring(scroll_->height()) + L" px";
                break;
            case ScrollFrame::unreliable:
                pause_scroll();
                status_ = L"请滚回重叠内容后继续";
                break;
            case ScrollFrame::full:
                pause_scroll();
                scroll_full_ = true;
                status_ = L"已达长图大小上限";
                break;
            }
        } catch (const std::exception&) {
            pause_scroll();
            status_ = L"暂时无法采集选区";
        }
        update_toolbar();
        redraw();
    }

    void show_scroll_preview() {
        if (!preview_.empty()) {
            if (scroll_full_) {
                preview_ = {};
                status_ = L"已达长图大小上限";
            } else {
                resume_scroll();
            }
            return;
        }
        auto image = scroll_->image();
        if (image.empty()) return;
        pause_scroll();
        set_live(false);
        preview_ = std::move(image);
        preview_offset_ = 0;
        status_ = L"在选区内滚动查看长图";
    }

    void draw_scroll_preview(Gdiplus::Graphics& graphics) {
        if (preview_.empty()) return;
        Gdiplus::Bitmap bitmap(preview_.width, preview_.height, preview_.width * 4, PixelFormat32bppRGB,
            reinterpret_cast<BYTE*>(preview_.pixels.data()));
        const int length = std::min(selected_.height, preview_.height - preview_offset_);
        const Rect destination{selected_.x, selected_.y, selected_.width, length};
        graphics.DrawImage(&bitmap, gdip_rect(destination), 0, preview_offset_, preview_.width, length, Gdiplus::UnitPixel);
    }

    void update_scroll_overview(Rect visible) {
        if (mode_ != Mode::Scroll || visible.empty() || !scroll_->has_image()) {
            overview_ = {};
            overview_dock_ = {};
            overview_bounds_ = {};
            return;
        }
        const auto dock = place_scroll_overview(visible, toolbar_.bounds, displays_);
        if (dock.empty() || (!overview_overlaps_allowed_ && !intersect(dock, visible).empty())) {
            overview_bounds_ = {};
            return;
        }
        if (dock == overview_dock_ && overview_source_height_ == scroll_->height()) return;
        overview_scale_ = editor_scale(selection_display(dock, displays_).dpi);
        const int padding = editor_pixels(8, overview_scale_);
        const int header = editor_pixels(22, overview_scale_);
        overview_ = scroll_->overview(dock.width - 2 * padding, dock.height - header - padding);
        overview_dock_ = dock;
        overview_source_height_ = scroll_->height();
        overview_bounds_ = {dock.x, dock.y, dock.width, header + overview_.height + padding};
    }

    void draw_scroll_overview(Gdiplus::Graphics& graphics) {
        if (overview_bounds_.empty() || overview_.empty()) return;
        const int header = editor_pixels(22, overview_scale_);
        const auto& panel = overview_bounds_;
        Gdiplus::SolidBrush surface(Gdiplus::Color(255, 249, 250, 252));
        Gdiplus::SolidBrush shadow(Gdiplus::Color(52, 12, 18, 26));
        rounded_rect(graphics, {panel.x, panel.y + 2, panel.width, panel.height}, 8 * overview_scale_, shadow);
        rounded_rect(graphics, panel, 8 * overview_scale_, surface);
        const auto label = std::to_wstring(scroll_->width()) + L" × " + std::to_wstring(scroll_->height());
        draw_ui_text(graphics, {panel.x, panel.y, panel.width, header}, label,
                     editor_pixels(12, overview_scale_), RGB(61, 75, 97));

        Gdiplus::Bitmap bitmap(overview_.width, overview_.height, overview_.width * 4, PixelFormat32bppRGB,
            reinterpret_cast<BYTE*>(overview_.pixels.data()));
        const Rect image{panel.x + (panel.width - overview_.width) / 2, panel.y + header,
                         overview_.width, overview_.height};
        graphics.DrawImage(&bitmap, gdip_rect(image), 0, 0, overview_.width, overview_.height, Gdiplus::UnitPixel);
        const int source_height = scroll_->height();
        const int offset = preview_.empty() ? source_height - selected_.height : preview_offset_;
        const int top = image.y + offset * image.height / source_height;
        const int bottom = image.y + (offset + selected_.height) * image.height / source_height;
        Gdiplus::Pen border(accent, overview_scale_);
        graphics.DrawRectangle(&border, image.x, top, image.width, std::max(1, bottom - top));
    }

    void begin_inline_recording() {
        if (record_output_.empty()) record_output_ = default_recording_path();
        if (record_output_.empty()) {
            status_ = L"请选择视频保存位置";
            return;
        }
        record_stage_ = RecordStage::Countdown;
        record_paused_ = false;
        countdown_end_ = Clock::now() + std::chrono::seconds(3);
        status_ = L"3 秒后开始录制";
        update_toolbar();
        if (!set_live(true)) {
            record_stage_ = RecordStage::Setup;
        } else if (!SetTimer(hwnd_, capture_timer, 125, nullptr)) {
            set_live(false);
            record_stage_ = RecordStage::Setup;
            status_ = L"暂时无法启动倒计时";
        }
    }

    void stop_inline_recording() {
        if (record_stage_ == RecordStage::Countdown) {
            KillTimer(hwnd_, capture_timer);
            set_live(false);
            record_stage_ = RecordStage::Setup;
            status_.clear();
        } else if (recording_) {
            recording_->stop();
            record_stage_ = RecordStage::Saving;
            status_ = L"正在保存视频…";
        }
        update_toolbar();
        redraw();
    }

    void record_tick() {
        if (record_stage_ == RecordStage::Countdown) {
            auto left = std::chrono::ceil<std::chrono::seconds>(countdown_end_ - Clock::now()).count();
            if (left > 0) {
                auto text = std::to_wstring(left) + L" 秒后开始录制";
                if (text == status_) return;
                status_ = std::move(text);
            } else {
                try {
                    recording_.emplace(RecordingRequest{
                        screen_area(), nullptr, record_output_, record_replace_, system_audio_, microphone_});
                    record_stage_ = RecordStage::Running;
                    status_ = L"正在启动录制…";
                } catch (const std::exception&) {
                    KillTimer(hwnd_, capture_timer);
                    set_live(false);
                    record_stage_ = RecordStage::Setup;
                    status_ = L"无法启动录制";
                }
            }
        } else if (recording_ && recording_->done()) {
            record_outcome_ = recording_->finish();
            recording_.reset();
            KillTimer(hwnd_, capture_timer);
            set_live(false);
            record_stage_ = record_outcome_.saved_path.empty() ? RecordStage::Setup : RecordStage::Saved;
            if (!record_outcome_.error.empty()) status_ = record_outcome_.error;
            else if (!record_outcome_.warning.empty()) status_ = record_outcome_.warning;
            else status_ = record_stage_ == RecordStage::Saved ? L"视频已保存" : L"";
        } else if (recording_ && record_stage_ == RecordStage::Running && recording_->started()) {
            using std::chrono::seconds;
            auto count = std::chrono::duration_cast<seconds>(recording_->elapsed()).count();
            wchar_t clock[64]{};
            std::swprintf(clock, std::size(clock), L"%ls %02lld:%02lld",
                record_paused_ ? L"已暂停" : L"正在录制",
                static_cast<long long>(count / 60), static_cast<long long>(count % 60));
            if (status_ == clock) return;
            status_ = clock;
        } else return;
        update_toolbar();
        redraw();
    }

    void close_editor() {
        if (recording_) {
            stop_inline_recording();
            return;
        }
        DestroyWindow(hwnd_);
    }

    Image crop_selected(const Image& source, Point origin) const {
        Image image{selected_.width, selected_.height, std::vector<std::uint32_t>(
            static_cast<std::size_t>(selected_.width) * selected_.height)};
        for (int y = 0; y < selected_.height; ++y) {
            const auto start = static_cast<std::size_t>(selected_.y - origin.y + y) * source.width + selected_.x - origin.x;
            const auto row = static_cast<std::size_t>(y) * image.width;
            std::copy_n(source.pixels.data() + start, image.width, image.pixels.data() + row);
        }
        return image;
    }

    Image export_image() {
        auto image = crop_selected(image_, {source_.x, source_.y});
        if (!marks_.empty()) {
            Gdiplus::Bitmap bitmap(image.width, image.height, image.width * 4, PixelFormat32bppPARGB,
                reinterpret_cast<BYTE*>(image.pixels.data()));
            Gdiplus::Graphics graphics(&bitmap);
            if (bitmap.GetLastStatus() != Gdiplus::Ok || graphics.GetLastStatus() != Gdiplus::Ok)
                throw std::runtime_error("Cannot render screenshot annotations");
            graphics.TranslateTransform(static_cast<float>(-selected_.x), static_cast<float>(-selected_.y));
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            for (auto& mark : marks_) draw_mark(graphics, mark);
            graphics.Flush(Gdiplus::FlushIntentionSync);
        }
        return image;
    }

    void redraw_selection(Rect previous) {
        const auto before = intersect(previous, canvas_);
        const auto after = intersect(selected_, canvas_);
        const auto changed = enclosing_rect(before, after);
        if (!changed.empty()) {
            // The interior of both selections keeps its original pixels and annotation clip.
            const auto unchanged = outset(intersect(before, after), -2);
            for (auto area : subtract_rect(outset(changed, 2), unchanged)) redraw(area);
        }
        redraw(selection_badge(previous));
        redraw(selection_badge(selected_));
    }

    void redraw(Rect region) {
        const auto area = intersect(canvas_, region);
        if (area.empty()) return;
        const auto bounds = native_rect(area);
        InvalidateRect(hwnd_, &bounds, FALSE);
    }

    void redraw() { InvalidateRect(hwnd_, nullptr, FALSE); }

    Rect desktop_{};
    Image image_;
    Rect source_{};
    Rect canvas_{};
    Rect selected_{};
    Image background_;
    Rect previous_{};
    Rect monitor_{};
    EditorToolbar toolbar_{};
    std::vector<EditorDisplay> displays_;
    std::optional<Sample> sample_;
    EditorEntry entry_;
    Mode mode_ = Mode::Edit;
    std::wstring status_;
    std::optional<ScrollSession> scroll_;
    Image preview_;
    int preview_offset_ = 0;
    Image overview_;
    Rect overview_dock_;
    Rect overview_bounds_;
    int overview_source_height_ = 0;
    float overview_scale_ = 1.0f;
    bool overview_overlaps_allowed_ = true;
    Rect live_main_;
    Rect live_options_;
    Rect live_overview_;
    bool live_ = false;
    bool excluded_ = false;
    bool scroll_running_ = false;
    bool scroll_full_ = false;

    bool system_audio_ = false;
    bool microphone_ = false;
    bool record_paused_ = false;
    bool record_replace_ = false;
    RecordStage record_stage_ = RecordStage::Setup;
    Clock::time_point countdown_end_{};
    std::filesystem::path record_output_;
    RecordingResult record_outcome_;
    std::optional<RecordingJob> recording_;
    Tool tool_ = Tool::Selection;
    Gdiplus::Color color_ = mark_color;
    std::array<COLORREF, 16> custom_colors_{};
    Drag drag_ = Drag::None;
    int resize_edges_ = 0;
    int pressed_ = -1;
    int focused_ = -1;
    Point drag_origin_{};
    Point pointer_{-1, -1};
    float scale_ = 1.0f;
    bool tracking_mouse_ = false;
    bool sampling_ = false;

    std::vector<Option> options_;
    int stroke_size_ = 3;
    int font_size_ = 18;
    MosaicMode mosaic_mode_ = MosaicMode::Area;
    int mosaic_area_size_ = 12;
    int mosaic_brush_size_ = 28;
    std::optional<std::size_t> active_mark_;
    std::optional<std::size_t> editing_text_;
    std::optional<Mark> drag_mark_;
    bool drag_changed_ = false;
    std::vector<Mark> marks_;
    std::vector<UndoStep> history_;
    std::optional<Mark> draft_;
    HWND hwnd_ = nullptr;
    HWND tooltip_ = nullptr;
    std::wstring tooltip_text_;
    std::vector<Rect> tooltip_rects_;
    std::size_t tooltip_options_ = 0;
    HWND text_ = nullptr;
    HFONT text_font_ = nullptr;
    Point text_anchor_{};
    HDC memory_ = nullptr;
    HBITMAP buffer_ = nullptr;
    HGDIOBJ old_bitmap_ = nullptr;
    std::uint32_t* buffer_pixels_ = nullptr;
    HRGN paint_region_ = nullptr;
};

} // namespace

void edit_selection(HINSTANCE instance, Image image, Rect source_bounds, bool existing_selection, EditorEntry entry) {
    GraphicsSession graphics;
    Editor editor(std::move(image), source_bounds, existing_selection, entry);
    editor.run(instance);
}

} // namespace pastepin
