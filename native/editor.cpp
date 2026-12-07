#include "pastepin.hpp"
#include "editor_layout.hpp"

#include <commctrl.h>
#include <commdlg.h>
#include <wtypes.h>
#include <gdiplus.h>
#include <imm.h>
#include <shellscalingapi.h>
#include <windowsx.h>

#include <array>
#include <cmath>
#include <cwctype>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace pastepin {
namespace {

constexpr wchar_t editor_class[] = L"Pastepin.ScreenshotEditor";
constexpr UINT_PTR sample_timer = 1;
const Gdiplus::Color accent(255, 47, 117, 247);
const Gdiplus::Color mark_color(255, 240, 62, 85);

enum class Tool { Selection, Rectangle, Ellipse, Arrow, Pen, Text, Mosaic, Color, Undo, Scroll, Record, Copy, Save, Cancel };
enum class Drag { None, Select, Move, Resize, Mark };
enum Edge { Left = 1, Top = 2, Right = 4, Bottom = 8 };

constexpr std::array tools{
    L"移动或调整选区", L"矩形", L"椭圆", L"箭头", L"画笔", L"文字",
    L"马赛克", L"标注颜色", L"撤销（Ctrl+Z）", L"用当前选区开始滚动长截图", L"录制当前选区",
    L"复制（Ctrl+C）", L"保存（Ctrl+S）", L"取消（Esc）"
};
static_assert(editor_tool_widths.size() == tools.size());

struct Mark {
    Tool tool = Tool::Selection;
    Point first{};
    Point last{};
    Gdiplus::Color color = mark_color;
    float stroke = 2.5f;
    float text_size = 18.0f;
    std::vector<Gdiplus::PointF> path;
    std::wstring text;
    Image tiles;
};

struct UndoStep {
    Rect previous_selection{};
    bool mark = false;
};

struct Sample {
    Point point;
    std::uint32_t pixel;
    bool operator==(const Sample&) const = default;
};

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
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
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

void draw_icon(Gdiplus::Graphics& graphics, Tool tool, Rect slot, float scale, Gdiplus::Color color) {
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

    switch (tool) {
    case Tool::Selection:
        line(3, 7, 3, 3); line(3, 3, 7, 3);
        line(11, 3, 15, 3); line(15, 3, 15, 7);
        line(15, 11, 15, 15); line(15, 15, 11, 15);
        line(7, 15, 3, 15); line(3, 15, 3, 11);
        break;
    case Tool::Rectangle:
        box(3, 4, 12, 10);
        break;
    case Tool::Ellipse:
        graphics.DrawEllipse(&pen, x(3), y(4), 12.0f * scale, 10.0f * scale);
        break;
    case Tool::Arrow:
        line(3, 14, 14, 4); line(8, 4, 14, 4); line(14, 4, 14, 10);
        break;
    case Tool::Pen:
        line(4, 11, 12, 3); line(12, 3, 15, 6); line(15, 6, 7, 14);
        line(7, 14, 3, 15); line(3, 15, 4, 11);
        break;
    case Tool::Text:
        line(4, 4, 14, 4); line(9, 4, 9, 14); line(7, 14, 11, 14);
        break;
    case Tool::Mosaic: {
        Gdiplus::SolidBrush brush(color);
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 3; ++col)
                if ((row + col) % 2 == 0)
                    graphics.FillRectangle(&brush, x(3.0f + 4 * col), y(3.0f + 4 * row), 3.0f * scale, 3.0f * scale);
        break;
    }
    case Tool::Color: {
        Gdiplus::SolidBrush brush(color);
        graphics.FillEllipse(&brush, x(3), y(3), 12.0f * scale, 12.0f * scale);
        break;
    }
    case Tool::Undo:
        line(3, 7, 7, 3); line(3, 7, 7, 11);
        graphics.DrawBezier(&pen, x(3), y(7), x(14), y(4), x(18), y(10), x(12), y(15));
        break;
    case Tool::Scroll:
        box(4, 2.5f, 10, 13);
        line(7, 6, 11, 6); line(7, 9, 11, 9); line(7, 12, 11, 12);
        break;
    case Tool::Record: {
        Gdiplus::SolidBrush brush(color);
        graphics.DrawEllipse(&pen, x(3), y(3), 12.0f * scale, 12.0f * scale);
        graphics.FillEllipse(&brush, x(6), y(6), 6.0f * scale, 6.0f * scale);
        break;
    }
    case Tool::Copy:
        box(6, 6, 9, 9); line(3, 12, 3, 3); line(3, 3, 12, 3);
        break;
    case Tool::Save:
        line(9, 3, 9, 11); line(5.5f, 8, 9, 11.5f); line(9, 11.5f, 12.5f, 8);
        line(3, 12, 3, 15); line(3, 15, 15, 15); line(15, 15, 15, 12);
        break;
    case Tool::Cancel:
        line(4.5f, 4.5f, 13.5f, 13.5f); line(4.5f, 13.5f, 13.5f, 4.5f);
        break;
    }
}

void blit_image(HDC dc, const Image& image, Point to) {
    if (image.empty()) return;
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = image.width;
    bitmap.bmiHeader.biHeight = -image.height;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(dc, to.x, to.y, image.width, image.height, 0, 0, 0, image.height,
                      image.pixels.data(), &bitmap, DIB_RGB_COLORS);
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

void draw_mark(Gdiplus::Graphics& graphics, Mark& mark) {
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
        if (mark.path.size() > 1) {
            graphics.DrawLines(&pen, mark.path.data(), static_cast<int>(mark.path.size()));
        } else if (!mark.path.empty()) {
            Gdiplus::SolidBrush brush(mark.color);
            auto dot = mark.path.front();
            graphics.FillEllipse(&brush, dot.X - mark.stroke / 2, dot.Y - mark.stroke / 2, mark.stroke, mark.stroke);
        }
        break;
    case Tool::Text: {
        Gdiplus::Font font(L"Segoe UI", mark.text_size, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush shadow(Gdiplus::Color(215, 0, 0, 0));
        Gdiplus::SolidBrush ink(mark.color);
        graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        const float x = static_cast<float>(mark.first.x);
        const float y = static_cast<float>(mark.first.y);
        graphics.DrawString(mark.text.c_str(), -1, &font, {x + 1.5f, y + 1.5f}, &shadow);
        graphics.DrawString(mark.text.c_str(), -1, &font, {x, y}, &ink);
        break;
    }
    case Tool::Mosaic:
        if (mark.tiles.empty()) {
            Gdiplus::SolidBrush highlight(Gdiplus::Color(76, 47, 117, 247));
            fill(graphics, area, highlight);
        } else {
            const auto state = graphics.Save();
            graphics.SetInterpolationMode(Gdiplus::InterpolationModeNearestNeighbor);
            graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            Gdiplus::Bitmap bitmap(mark.tiles.width, mark.tiles.height, mark.tiles.width * 4, PixelFormat32bppRGB,
                reinterpret_cast<BYTE*>(mark.tiles.pixels.data()));
            Gdiplus::ImageAttributes attributes;
            attributes.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
            graphics.DrawImage(&bitmap, gdip_rect(area), 0, 0, mark.tiles.width, mark.tiles.height,
                Gdiplus::UnitPixel, &attributes);
            graphics.Restore(state);
        }
        break;
    default:
        break;
    }
}

class Editor {
public:
    Editor(Image source, Rect bounds, bool selected)
        : desktop_(desktop_bounds()), image_(std::move(source)),
          source_{bounds.x - desktop_.x, bounds.y - desktop_.y, image_.width, image_.height},
          canvas_{0, 0, desktop_.width, desktop_.height}, selected_(selected ? source_ : Rect{}),
          monitor_(canvas_) {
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
        if (text_font_) DeleteObject(text_font_);
    }

    std::optional<SelectedAction> run(HINSTANCE instance) {
        EnumDisplayMonitors(nullptr, nullptr, collect_display, reinterpret_cast<LPARAM>(this));
        if (displays_.empty()) displays_.push_back({canvas_, 96});

        WNDCLASSW wc{};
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

        MSG message{};
        while (hwnd_) {
            const BOOL result = GetMessageW(&message, nullptr, 0, 0);
            if (result <= 0) {
                DestroyWindow(hwnd_);
                if (result == 0) PostQuitMessage(static_cast<int>(message.wParam));
                return std::nullopt;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return result_;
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
            create_tooltips();
            update_toolbar();
            return 0;
        case WM_PAINT:
            paint();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_LBUTTONDOWN:
            mouse_down(cursor);
            return 0;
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
        case WM_DISPLAYCHANGE:
            DestroyWindow(hwnd_);
            return 0;
        case WM_CAPTURECHANGED:
            cancel_drag();
            return 0;
        case WM_ACTIVATE:
            refresh_sample();
            break;
        case WM_TIMER:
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
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd_, &ps);
        if (!dc) return;
        try {
            make_buffer(dc);
            HDC target = memory_ ? memory_ : dc;
            if (!background_.empty()) {
                blit_image(target, background_, {0, 0});
            }
            blit_image(target, image_, {source_.x, source_.y});
            GdiFlush();
            {
                Gdiplus::Graphics graphics(target);
                Gdiplus::SolidBrush shade(Gdiplus::Color(151, 12, 17, 25));
                Rect visible = intersect(selected_, canvas_);
                if (visible.empty()) {
                    fill(graphics, canvas_, shade);
                    if (drag_ == Drag::None) draw_hint(graphics);
                } else {
                    fill(graphics, {0, 0, canvas_.width, visible.y}, shade);
                    fill(graphics, {0, visible.bottom(), canvas_.width, canvas_.height - visible.bottom()}, shade);
                    fill(graphics, {0, visible.y, visible.x, visible.height}, shade);
                    fill(graphics, {visible.right(), visible.y, canvas_.width - visible.right(), visible.height}, shade);
                    const auto state = graphics.Save();
                    graphics.SetClip(gdip_rect(selected_));
                    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                    for (auto& mark : marks_) draw_mark(graphics, mark);
                    if (draft_) draw_mark(graphics, *draft_);
                    graphics.Restore(state);
                    draw_selection(graphics);
                    draw_toolbar(graphics);
                }
                if (sample_) draw_sample(graphics, *sample_);
                graphics.Flush(Gdiplus::FlushIntentionSync);
            }
            if (memory_)
                BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left,
                    ps.rcPaint.bottom - ps.rcPaint.top, memory_, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
        } catch (...) {
            EndPaint(hwnd_, &ps);
            throw;
        }
        EndPaint(hwnd_, &ps);
    }

    void make_buffer(HDC dc) {
        if (memory_) return;
        buffer_ = CreateCompatibleBitmap(dc, canvas_.width, canvas_.height);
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
        }
    }

    void draw_hint(Gdiplus::Graphics& graphics) {
        const Rect hint{monitor_.x, monitor_.y + 34, monitor_.width, 30};
        Gdiplus::Font font(L"Segoe UI", 15.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush ink(Gdiplus::Color(255, 244, 248, 255));
        Gdiplus::StringFormat centered;
        centered.SetAlignment(Gdiplus::StringAlignmentCenter);
        graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        graphics.DrawString(L"拖动选择截图区域  ·  Esc 取消", -1, &font,
            Gdiplus::RectF(static_cast<float>(hint.x), static_cast<float>(hint.y),
                static_cast<float>(hint.width), static_cast<float>(hint.height)), &centered, &ink);
    }

    void draw_selection(Gdiplus::Graphics& graphics) {
        Gdiplus::SolidBrush border(accent);
        const int bottom = selected_.bottom() - 1;
        const int right = selected_.right() - 1;
        const int middle_x = selected_.x + selected_.width / 2;
        const int middle_y = selected_.y + selected_.height / 2;
        fill(graphics, {selected_.x, selected_.y, selected_.width, 1}, border);
        fill(graphics, {selected_.x, bottom, selected_.width, 1}, border);
        fill(graphics, {selected_.x, selected_.y, 1, selected_.height}, border);
        fill(graphics, {right, selected_.y, 1, selected_.height}, border);

        if (!toolbar_.bounds.empty()) {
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

        const auto visible = intersect(selected_, monitor_);
        if (!visible.empty()) {
            std::wstring text = std::to_wstring(selected_.width) + L" × " + std::to_wstring(selected_.height);
            const int height = dip(20);
            const int width = dip(8 * static_cast<int>(text.size()) + 12);
            if (width > monitor_.width || height > monitor_.height) return;
            const int left = std::clamp(visible.x, monitor_.x, monitor_.right() - width);
            const int above = visible.y - height - dip(5);
            const int inside = visible.y + dip(7);
            for (int y : {above, inside}) {
                const Rect label{left, y, width, height};
                if (y < monitor_.y || label.bottom() > monitor_.bottom()
                    || !intersect(label, toolbar_.bounds).empty())
                    continue;
                Gdiplus::SolidBrush badge(accent);
                graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                rounded_rect(graphics, label, 4 * scale_, badge);
                draw_ui_text(graphics, label, text, dip(12), RGB(255, 255, 255));
                break;
            }
        }
    }

    void draw_toolbar(Gdiplus::Graphics& graphics) {
        if (toolbar_.bounds.empty()) return;
        const float scale = toolbar_.scale;
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::SolidBrush shadow(Gdiplus::Color(58, 12, 18, 26));
        Gdiplus::SolidBrush surface(Gdiplus::Color(255, 253, 254, 255));
        Gdiplus::SolidBrush active(Gdiplus::Color(255, 232, 240, 255));
        Gdiplus::SolidBrush hover(Gdiplus::Color(255, 233, 238, 245));
        Gdiplus::SolidBrush primary(accent);
        Gdiplus::SolidBrush primary_hover(Gdiplus::Color(255, 29, 97, 224));
        Rect cast = toolbar_.bounds;
        cast.y += editor_pixels(2, scale);
        rounded_rect(graphics, cast, 9 * scale, shadow);
        rounded_rect(graphics, toolbar_.bounds, 9 * scale, surface);
        for (int index = 0; index < static_cast<int>(tools.size()); ++index) {
            const auto tool = static_cast<Tool>(index);
            const auto box = button(index);
            const bool selected = tool_ == tool;
            const bool enabled = tool != Tool::Undo || !history_.empty();
            const bool highlighted = box.contains(pointer_) || focused_ == index;
            const bool copy = tool == Tool::Copy;
            if (copy)
                rounded_rect(graphics, box, 5 * scale, highlighted ? primary_hover : primary);
            else if (selected || (enabled && highlighted))
                rounded_rect(graphics, box, 5 * scale, selected ? active : hover);
            const auto color = copy ? Gdiplus::Color(255, 255, 255, 255) : selected ? accent
                : enabled ? Gdiplus::Color(255, 47, 57, 72) : Gdiplus::Color(255, 161, 171, 185);
            const wchar_t* label = nullptr;
            switch (tool) {
            case Tool::Scroll: label = L"长截图"; break;
            case Tool::Record: label = L"录屏"; break;
            case Tool::Copy: label = L"复制"; break;
            case Tool::Save: label = L"保存"; break;
            default: break;
            }
            if (label) {
                Rect icon{box.x + editor_pixels(2, scale), box.y, editor_pixels(22, scale), box.height};
                draw_icon(graphics, tool, icon, scale, color);
                Rect title{icon.right(), box.y, box.right() - icon.right() - editor_pixels(4, scale), box.height};
                draw_ui_text(graphics, title, label, editor_pixels(13, scale),
                    copy ? RGB(255, 255, 255) : RGB(47, 57, 72));
            } else {
                draw_icon(graphics, tool, box, scale, tool == Tool::Color ? color_ : color);
            }
        }
    }

    void refresh_sample() {
        const bool held = GetForegroundWindow() == hwnd_ && (GetAsyncKeyState(VK_CONTROL) & 0x8000);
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
            sample_ = next;
            redraw();
        }
    }

    void draw_sample(Gdiplus::Graphics& graphics, const Sample& sample) {
        const auto& display = selection_display({sample.point.x, sample.point.y, 1, 1}, displays_);
        const auto monitor = display.bounds;
        const float scale = editor_scale(display.dpi);
        const auto px = [scale](int dip) { return editor_pixels(dip, scale); };
        const int width = std::min(px(112), monitor.width);
        const int height = std::min(px(34), monitor.height);
        const int offset = px(18);
        const std::array origins{
            Point{sample.point.x + offset, sample.point.y + offset},
            Point{sample.point.x - offset - width, sample.point.y + offset},
            Point{sample.point.x + offset, sample.point.y - offset - height},
            Point{sample.point.x - offset - width, sample.point.y - offset - height}
        };
        Rect bubble{};
        for (auto origin : origins) {
            const Rect candidate{
                std::clamp(origin.x, monitor.x, monitor.right() - width),
                std::clamp(origin.y, monitor.y, monitor.bottom() - height), width, height
            };
            if (bubble.empty()) bubble = candidate;
            if (!candidate.contains(sample.point) && intersect(candidate, toolbar_.bounds).empty()) {
                bubble = candidate;
                break;
            }
        }
        Gdiplus::SolidBrush surface(Gdiplus::Color(255, 24, 33, 49));
        Gdiplus::SolidBrush white(Gdiplus::Color(255, 255, 255, 255));
        Gdiplus::SolidBrush swatch(Gdiplus::Color(sample.pixel | 0xff000000u));
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        rounded_rect(graphics, bubble, 7 * scale, surface);
        const Rect chip{bubble.x + px(8), bubble.y + (height - px(16)) / 2, px(16), px(16)};
        fill(graphics, chip, white);
        fill(graphics, {chip.x + 1, chip.y + 1, chip.width - 2, chip.height - 2}, swatch);
        constexpr wchar_t digits[] = L"0123456789ABCDEF";
        wchar_t hex[] = L"#000000";
        for (int digit = 0; digit < 6; ++digit)
            hex[digit + 1] = digits[(sample.pixel >> ((5 - digit) * 4)) & 0xf];
        draw_ui_text(graphics, {chip.right() + px(4), bubble.y, bubble.right() - chip.right() - px(10), height},
            hex, px(13), RGB(255, 255, 255));
    }

    int dip(int value) const { return editor_pixels(value, scale_); }

    Rect button(int index) const { return toolbar_.buttons[index]; }

    int button_at(Point point) const {
        if (!toolbar_.bounds.contains(point)) return -1;
        for (int index = 0; index < static_cast<int>(tools.size()); ++index)
            if (button(index).contains(point)) return index;
        return -1;
    }

    void create_tooltips() {
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
        InitCommonControlsEx(&controls);
        tooltip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
            hwnd_, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!tooltip_) return;
        SendMessageW(tooltip_, TTM_SETDELAYTIME, TTDT_INITIAL, 440);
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
            toolbar_ = place_editor_toolbar(visible, displays_, editor_tool_widths);
        }
        if (tooltip_) {
            SendMessageW(tooltip_, TTM_POP, 0, 0);
            for (std::size_t i = 0; i < tools.size(); ++i) {
                TTTOOLINFOW tool{};
                tool.cbSize = sizeof(tool);
                tool.hwnd = hwnd_;
                tool.uId = i + 1;
                tool.rect = toolbar_.bounds.empty() ? RECT{} : native_rect(button(static_cast<int>(i)));
                SendMessageW(tooltip_, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&tool));
            }
        }
    }

    int edges_at(Point point) const {
        if (selected_.empty() || toolbar_.bounds.contains(point)) return 0;
        const int margin = std::max(3, dip(5));
        if (point.x < selected_.x - margin || point.x > selected_.right() + margin ||
            point.y < selected_.y - margin || point.y > selected_.bottom() + margin)
            return 0;
        const int left = std::abs(point.x - selected_.x);
        const int right = std::abs(point.x - selected_.right());
        const int top = std::abs(point.y - selected_.y);
        const int bottom = std::abs(point.y - selected_.bottom());
        int edges = 0;
        if (std::min(left, right) <= margin) edges |= left <= right ? Left : Right;
        if (std::min(top, bottom) <= margin) edges |= top <= bottom ? Top : Bottom;
        return edges;
    }

    void set_cursor(Point point) {
        LPCWSTR icon = IDC_CROSS;
        const int edges = drag_ == Drag::Resize ? resize_edges_ : edges_at(point);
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
        } else if (drag_ == Drag::Move || (tool_ == Tool::Selection && selected_.contains(point))) {
            icon = IDC_SIZEALL;
        } else if (tool_ == Tool::Text && selected_.contains(point)) {
            icon = IDC_IBEAM;
        }
        SetCursor(LoadCursorW(nullptr, icon));
    }

    static Point constrain(Point point, Rect bounds) {
        return {std::clamp(point.x, bounds.x, bounds.right()), std::clamp(point.y, bounds.y, bounds.bottom())};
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

        previous_ = selected_;
        const auto available = intersect(canvas_, source_);
        drag_origin_ = constrain(point, available);
        resize_edges_ = edges_at(point);
        if (resize_edges_ != 0) {
            drag_ = Drag::Resize;
        } else if (selected_.contains(point)) {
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
                draft_->stroke = std::max(2.0f, 2.6f * scale_);
                if (tool_ == Tool::Pen)
                    draft_->path.emplace_back(static_cast<float>(point.x), static_cast<float>(point.y));
            }
        } else if (tool_ == Tool::Selection && available.contains(point)) {
            drag_ = Drag::Select;
        } else {
            redraw();
            return;
        }
        SetCapture(hwnd_);
        update_toolbar();
        redraw();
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
        const auto available = intersect(canvas_, source_);
        const auto limit = constrain(point, available);
        switch (drag_) {
        case Drag::Select:
            selected_ = rect_between(drag_origin_, limit);
            break;
        case Drag::Resize: {
            int left = previous_.x, top = previous_.y;
            int right = previous_.right(), bottom = previous_.bottom();
            if (resize_edges_ & Left) left = std::min(limit.x, right - 1);
            if (resize_edges_ & Right) right = std::max(limit.x, left + 1);
            if (resize_edges_ & Top) top = std::min(limit.y, bottom - 1);
            if (resize_edges_ & Bottom) bottom = std::max(limit.y, top + 1);
            selected_ = {left, top, right - left, bottom - top};
            break;
        }
        case Drag::Move: {
            int dx = point.x - drag_origin_.x, dy = point.y - drag_origin_.y;
            int max_x = available.right() - previous_.width;
            int max_y = available.bottom() - previous_.height;
            selected_.x = max_x < available.x ? previous_.x : std::clamp(previous_.x + dx, available.x, max_x);
            selected_.y = max_y < available.y ? previous_.y : std::clamp(previous_.y + dy, available.y, max_y);
            break;
        }
        case Drag::Mark:
            if (draft_) {
                const auto end = constrain(point, selected_);
                if (draft_->tool == Tool::Pen && draft_->last != end)
                    draft_->path.emplace_back(static_cast<float>(end.x), static_cast<float>(end.y));
                draft_->last = end;
            }
            break;
        case Drag::None:
            return;
        }
        redraw();
    }

    void mouse_up(Point point) {
        if (pressed_ >= 0) {
            const int index = std::exchange(pressed_, -1);
            ReleaseCapture();
            if (button_at(point) == index) activate(static_cast<Tool>(index));
            return;
        }
        if (drag_ == Drag::None) return;
        update_drag(point);
        const auto drag = std::exchange(drag_, Drag::None);
        ReleaseCapture();
        if (drag == Drag::Mark) {
            auto mark = std::exchange(draft_, std::nullopt);
            if (mark) commit_draft(std::move(*mark));
        } else if (selected_.empty()) {
            selected_ = previous_;
        } else if (!previous_.empty() && selected_ != previous_) {
            history_.push_back({previous_, false});
        }
        update_toolbar();
        redraw();
    }

    void cancel_drag() {
        pressed_ = -1;
        if (drag_ == Drag::None) return;
        drag_ = Drag::None;
        selected_ = previous_;
        draft_.reset();
        update_toolbar();
        redraw();
    }

    void commit_draft(Mark mark) {
        const auto bounds = rect_between(mark.first, mark.last);
        if (mark.tool == Tool::Mosaic) {
            if (bounds.empty()) return;
            mark.tiles = pixelate(image_, source_, bounds, std::max(8, dip(13)));
        } else if (mark.tool == Tool::Arrow) {
            if (mark.first == mark.last) return;
        } else if (mark.tool != Tool::Pen && bounds.empty()) {
            return;
        }
        commit_mark(std::move(mark));
    }

    void commit_mark(Mark mark) {
        marks_.push_back(std::move(mark));
        try {
            history_.push_back({{}, true});
        } catch (...) {
            marks_.pop_back();
            throw;
        }
    }

    static LRESULT CALLBACK text_proc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data) {
        auto* self = reinterpret_cast<Editor*>(data);
        if ((message == WM_KEYDOWN || message == WM_KEYUP) && wparam == VK_CONTROL)
            self->refresh_sample();
        if (message == WM_NCDESTROY) {
            RemoveWindowSubclass(edit, text_proc, id);
            if (self->text_ == edit) self->text_ = nullptr;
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

    void open_text(Point point) {
        const auto visible = intersect(selected_, canvas_);
        const int height = dip(30);
        const int width = std::min(dip(250), canvas_.width);
        const int left = std::clamp(point.x, 0, canvas_.right() - width);
        const int top = std::clamp(point.y, 0, std::max(0, canvas_.bottom() - height));
        text_anchor_ = {std::min(point.x, std::max(visible.x, visible.right() - dip(12))),
                        std::min(point.y, std::max(visible.y, visible.bottom() - dip(20)))};
        if (text_font_) DeleteObject(text_font_);
        text_font_ = CreateFontW(-dip(17), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        text_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            left, top, width, height, hwnd_, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!text_) throw std::runtime_error("Cannot create text input");
        if (text_font_) SendMessageW(text_, WM_SETFONT, reinterpret_cast<WPARAM>(text_font_), TRUE);
        SendMessageW(text_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"输入文字后按 Enter"));
        if (!SetWindowSubclass(text_, text_proc, 1, reinterpret_cast<DWORD_PTR>(this))) {
            HWND failed = std::exchange(text_, nullptr);
            DestroyWindow(failed);
            throw std::runtime_error("Cannot initialize text input");
        }
        SetFocus(text_);
    }

    void finish_text(bool commit) {
        if (!text_) return;
        HWND input = text_;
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
            Mark mark;
            mark.tool = Tool::Text;
            mark.color = color_;
            mark.first = text_anchor_;
            mark.text_size = 18.0f * scale_;
            mark.text = std::move(text);
            commit_mark(std::move(mark));
        }
        redraw();
    }

    bool key(WPARAM key) {
        if (key == VK_ESCAPE) {
            DestroyWindow(hwnd_);
            return true;
        }
        if (toolbar_.bounds.empty()) return false;
        if (key == VK_TAB) {
            const auto count = static_cast<int>(tools.size());
            const bool backwards = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            focused_ = focused_ < 0 ? (backwards ? count - 1 : 0)
                : (focused_ + (backwards ? count - 1 : 1)) % count;
            redraw();
            return true;
        }
        if (key == VK_RETURN || (key == VK_SPACE && focused_ >= 0)) {
            activate(focused_ >= 0 ? static_cast<Tool>(focused_) : Tool::Copy);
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

    void choose_color() {
        CHOOSECOLORW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = hwnd_;
        dialog.rgbResult = RGB(color_.GetR(), color_.GetG(), color_.GetB());
        dialog.lpCustColors = custom_colors_.data();
        dialog.Flags = CC_RGBINIT | CC_FULLOPEN;
        if (ChooseColorW(&dialog)) {
            color_ = Gdiplus::Color(255, GetRValue(dialog.rgbResult), GetGValue(dialog.rgbResult), GetBValue(dialog.rgbResult));
        }
    }

    void activate(Tool tool) {
        switch (tool) {
        case Tool::Cancel:
            DestroyWindow(hwnd_);
            return;
        case Tool::Color:
            choose_color();
            break;
        case Tool::Undo:
            if (!history_.empty()) {
                if (history_.back().mark) marks_.pop_back();
                else selected_ = history_.back().previous_selection;
                history_.pop_back();
                update_toolbar();
            }
            break;
        case Tool::Copy:
            copy_image(export_image());
            DestroyWindow(hwnd_);
            return;
        case Tool::Save:
            if (save_image(hwnd_, export_image()))
                DestroyWindow(hwnd_);
            return;
        case Tool::Scroll:
        case Tool::Record:
            if (intersect(selected_, canvas_) != selected_) {
                MessageBoxW(hwnd_, L"请将选区调整到屏幕范围内，再开始长截图或录屏。",
                    L"Pastepin", MB_OK | MB_ICONINFORMATION);
                return;
            }
            result_ = SelectedAction{tool == Tool::Scroll ? SelectionAction::Scroll : SelectionAction::Record,
                {selected_.x + desktop_.x, selected_.y + desktop_.y, selected_.width, selected_.height}};
            DestroyWindow(hwnd_);
            return;
        default:
            tool_ = tool;
            break;
        }
        redraw();
    }

    Image export_image() {
        Image image{selected_.width, selected_.height, std::vector<std::uint32_t>(
            static_cast<std::size_t>(selected_.width) * selected_.height)};
        for (int y = 0; y < selected_.height; ++y) {
            const auto origin = static_cast<std::size_t>(selected_.y - source_.y + y) * image_.width + selected_.x - source_.x;
            const auto row = static_cast<std::size_t>(y) * image.width;
            std::copy_n(image_.pixels.data() + origin, image.width, image.pixels.data() + row);
        }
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
    std::optional<SelectedAction> result_;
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

    std::vector<Mark> marks_;
    std::vector<UndoStep> history_;
    std::optional<Mark> draft_;
    HWND hwnd_ = nullptr;
    HWND tooltip_ = nullptr;
    HWND text_ = nullptr;
    HFONT text_font_ = nullptr;
    Point text_anchor_{};
    HDC memory_ = nullptr;
    HBITMAP buffer_ = nullptr;
    HGDIOBJ old_bitmap_ = nullptr;
};

} // namespace

std::optional<SelectedAction> edit_selection(HINSTANCE instance, Image image, Rect source_bounds, bool existing_selection) {
    GraphicsSession graphics;
    Editor editor(std::move(image), source_bounds, existing_selection);
    return editor.run(instance);
}

} // namespace pastepin
