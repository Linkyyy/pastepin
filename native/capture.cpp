#include "pastepin.hpp"

#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace pastepin {

namespace {

Rect as_rect(const RECT& rect) {
    return {rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top};
}

Rect native_window_bounds(HWND window) {
    RECT rect{};
    if (!IsWindow(window) || IsIconic(window) || !GetWindowRect(window, &rect) ||
        rect.right <= rect.left || rect.bottom <= rect.top) {
        throw std::runtime_error("所选窗口已关闭、最小化或不可用。");
    }
    return as_rect(rect);
}

Rect frame_bounds(HWND window, Rect native) {
    RECT rect{};
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect)))) {
        const auto frame = intersect(as_rect(rect), native);
        if (frame.width > 0 && frame.height > 0) {
            return frame;
        }
    }
    return native;
}

bool cloaked(HWND window) {
    DWORD value = 0;
    return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &value, sizeof(value))) && value != 0;
}

Point cursor_position() {
    POINT point{};
    if (!GetCursorPos(&point)) {
        throw std::runtime_error("无法获取光标位置。");
    }
    return {point.x, point.y};
}

class ScreenDc {
public:
    ScreenDc() : dc_(GetDC(nullptr)) {
        if (!dc_) {
            throw std::runtime_error("无法读取桌面像素。");
        }
    }

    ~ScreenDc() { ReleaseDC(nullptr, dc_); }
    ScreenDc(const ScreenDc&) = delete;
    ScreenDc& operator=(const ScreenDc&) = delete;

    HDC get() const { return dc_; }

private:
    HDC dc_;
};

BITMAPINFO bitmap_info(int width, int height) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    return info;
}

class Surface {
public:
    Surface(HDC screen, int width, int height) : width_(width), height_(height) {
        dc_ = CreateCompatibleDC(screen);
        auto info = bitmap_info(width, height);
        if (dc_) {
            bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &pixels_, nullptr, 0);
            if (bitmap_) {
                previous_ = SelectObject(dc_, bitmap_);
            }
        }

        if (!previous_ || previous_ == HGDI_ERROR) {
            if (bitmap_) {
                DeleteObject(bitmap_);
            }
            if (dc_) {
                DeleteDC(dc_);
            }
            throw std::runtime_error("无法为截图分配像素缓冲区。");
        }
    }

    ~Surface() {
        SelectObject(dc_, previous_);
        DeleteObject(bitmap_);
        DeleteDC(dc_);
    }

    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;

    HDC dc() const { return dc_; }

    Image read(Rect local) const {
        GdiFlush();
        Image image{local.width, local.height, std::vector<uint32_t>(size_t(local.width) * local.height)};
        const auto* source = static_cast<const uint32_t*>(pixels_);
        for (int y = 0; y < local.height; ++y) {
            auto* row = image.pixels.data() + size_t(y) * local.width;
            const auto* input = source + size_t(y + local.y) * width_ + local.x;
            std::transform(input, input + local.width, row, [](uint32_t value) {
                return value | 0xff000000u;
            });
        }
        return image;
    }

    Image read() const { return read({0, 0, width_, height_}); }

private:
    int width_;
    int height_;
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ previous_ = nullptr;
    void* pixels_ = nullptr;
};

std::vector<Rect> displays() {
    struct DisplayList {
        std::vector<Rect> bounds;
        std::exception_ptr error;
    } list;
    const auto collect = [](HMONITOR, HDC, LPRECT rect, LPARAM data) -> BOOL {
        auto& list = *reinterpret_cast<DisplayList*>(data);
        try {
            if (rect->right > rect->left && rect->bottom > rect->top) {
                list.bounds.push_back(as_rect(*rect));
            }
            return TRUE;
        } catch (...) {
            list.error = std::current_exception();
            return FALSE;
        }
    };
    if (!EnumDisplayMonitors(nullptr, nullptr, collect, reinterpret_cast<LPARAM>(&list)) ||
        list.bounds.empty()) {
        if (list.error) {
            std::rethrow_exception(list.error);
        }
        throw std::runtime_error("找不到可用的显示器。");
    }
    return list.bounds;
}

enum class ColorFormat { Hex, Rgb, Hsl };

COLORREF as_color(uint32_t pixel) {
    return RGB((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255);
}

std::wstring hsl(uint32_t pixel) {
    const double red = ((pixel >> 16) & 255) / 255.0;
    const double green = ((pixel >> 8) & 255) / 255.0;
    const double blue = (pixel & 255) / 255.0;
    const double max = std::max({red, green, blue});
    const double min = std::min({red, green, blue});
    const double light = (max + min) / 2;
    const double delta = max - min;
    double hue = 0;
    double saturation = 0;
    if (delta > 0) {
        saturation = delta / (1 - std::abs(2 * light - 1));
        if (max == red) {
            hue = (green - blue) / delta;
        } else if (max == green) {
            hue = (blue - red) / delta + 2;
        } else {
            hue = (red - green) / delta + 4;
        }
    }
    const auto degrees = std::lround(std::fmod(hue * 60 + 360, 360)) % 360;
    return L"hsl(" + std::to_wstring(degrees) + L", " +
           std::to_wstring(std::lround(saturation * 100)) + L"%, " +
           std::to_wstring(std::lround(light * 100)) + L"%)";
}

std::wstring format_color(uint32_t pixel, ColorFormat format) {
    if (format == ColorFormat::Hsl) {
        return hsl(pixel);
    }
    if (format == ColorFormat::Rgb) {
        return L"rgb(" + std::to_wstring((pixel >> 16) & 255) + L", " +
               std::to_wstring((pixel >> 8) & 255) + L", " +
               std::to_wstring(pixel & 255) + L")";
    }

    constexpr wchar_t digits[] = L"0123456789ABCDEF";
    std::wstring value = L"#000000";
    for (int index = 1; index <= 6; ++index) {
        value[index] = digits[(pixel >> (4 * (6 - index))) & 15];
    }
    return value;
}

struct PickerState;

struct PickerOverlay {
    PickerState* state;
    Rect bounds;
    Image image;
    HWND window = nullptr;
};

struct PickerState {
    std::vector<PickerOverlay> overlays;
    Point cursor{};
    ColorFormat format = ColorFormat::Hex;
    bool finished = false;
    std::optional<std::wstring> result;
    std::exception_ptr error;
};

constexpr wchar_t picker_class[] = L"PastepinColorPicker";
constexpr int escape_hotkey = 0x5045;
constexpr int radius = 5;

RECT picker_panel(const PickerOverlay& overlay, Point cursor) {
    const auto dpi = static_cast<int>(GetDpiForWindow(overlay.window));
    const auto scale = [dpi](int units) { return MulDiv(units, dpi, 96); };
    const auto width = scale(274);
    const auto height = scale(119);
    const auto gap = scale(18);
    const auto x = cursor.x - overlay.bounds.x;
    const auto y = cursor.y - overlay.bounds.y;
    const auto left = std::max(0, x + gap + width <= overlay.bounds.width ? x + gap : x - gap - width);
    const auto top = std::max(0, y + gap + height <= overlay.bounds.height ? y + gap : y - gap - height);
    return {left, top, left + width, top + height};
}

void invalidate_at(PickerOverlay& overlay, Point point) {
    if (!overlay.window || !overlay.bounds.contains(point)) {
        return;
    }
    const auto panel = picker_panel(overlay, point);
    const auto x = point.x - overlay.bounds.x;
    const auto y = point.y - overlay.bounds.y;
    const RECT reticle{x - 14, y - 14, x + 15, y + 15};
    InvalidateRect(overlay.window, &panel, FALSE);
    InvalidateRect(overlay.window, &reticle, FALSE);
}

void move_picker(PickerState& state) {
    const auto previous = state.cursor;
    state.cursor = cursor_position();
    for (auto& overlay : state.overlays) {
        invalidate_at(overlay, previous);
        invalidate_at(overlay, state.cursor);
    }
}

void cycle_format(PickerState& state, int offset) {
    state.format = static_cast<ColorFormat>((static_cast<int>(state.format) + offset + 3) % 3);
    for (auto& overlay : state.overlays) {
        invalidate_at(overlay, state.cursor);
    }
}

void fill(HDC dc, RECT bounds, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

uint32_t read_pixel(const PickerOverlay& overlay, int x, int y) {
    return overlay.image.pixels[size_t(y) * overlay.image.width + x];
}

void paint_picker(PickerOverlay& overlay, HDC dc) {
    const auto& image = overlay.image;
    const auto info = bitmap_info(image.width, image.height);
    StretchDIBits(dc, 0, 0, image.width, image.height, 0, 0, image.width, image.height,
                  image.pixels.data(), &info, DIB_RGB_COLORS, SRCCOPY);
    const auto cursor = overlay.state->cursor;
    if (!overlay.bounds.contains(cursor)) {
        return;
    }

    const auto dpi = static_cast<int>(GetDpiForWindow(overlay.window));
    const auto scale = [dpi](int units) { return MulDiv(units, dpi, 96); };
    const auto x = cursor.x - overlay.bounds.x;
    const auto y = cursor.y - overlay.bounds.y;
    const auto pixel = read_pixel(overlay, x, y);
    const auto panel = picker_panel(overlay, cursor);
    fill(dc, {x - 10, y - 1, x - 3, y + 2}, RGB(23, 32, 47));
    fill(dc, {x + 4, y - 1, x + 11, y + 2}, RGB(23, 32, 47));
    fill(dc, {x - 1, y - 10, x + 2, y - 3}, RGB(23, 32, 47));
    fill(dc, {x - 1, y + 4, x + 2, y + 11}, RGB(23, 32, 47));
    fill(dc, {x - 9, y, x - 4, y + 1}, RGB(255, 255, 255));
    fill(dc, {x + 5, y, x + 10, y + 1}, RGB(255, 255, 255));
    fill(dc, {x, y - 9, x + 1, y - 4}, RGB(255, 255, 255));
    fill(dc, {x, y + 5, x + 1, y + 10}, RGB(255, 255, 255));
    fill(dc, panel, RGB(23, 32, 47));
    FrameRect(dc, &panel, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));

    const int cell = std::max(3, scale(8));
    const int left = panel.left + scale(12);
    const int top = panel.top + scale(12);
    for (int row = -radius; row <= radius; ++row) {
        for (int column = -radius; column <= radius; ++column) {
            const int source_x = x + column;
            const int source_y = y + row;
            const auto color = source_x >= 0 && source_x < image.width && source_y >= 0 && source_y < image.height
                ? as_color(read_pixel(overlay, source_x, source_y)) : RGB(0, 0, 0);
            const int cell_x = left + (column + radius) * cell;
            const int cell_y = top + (row + radius) * cell;
            fill(dc, {cell_x, cell_y, cell_x + cell, cell_y + cell}, color);
        }
    }
    const RECT target{left + radius * cell, top + radius * cell,
                      left + (radius + 1) * cell, top + (radius + 1) * cell};
    FrameRect(dc, &target, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));

    const auto value = format_color(pixel, overlay.state->format);
    const int details = left + (2 * radius + 1) * cell + scale(12);
    const RECT sample{details, top, details + scale(21), top + scale(21)};
    fill(dc, sample, as_color(pixel));
    FrameRect(dc, &sample, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    const auto font = CreateFontW(-scale(15), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    const auto old_font = font ? SelectObject(dc, font) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(245, 248, 252));
    auto line = RECT{details, top + scale(28), panel.right - scale(7), top + scale(51)};
    DrawTextW(dc, value.c_str(), -1, &line, DT_NOPREFIX | DT_SINGLELINE | DT_VCENTER);
    SetTextColor(dc, RGB(180, 195, 215));
    line.top += scale(28);
    line.bottom += scale(28);
    DrawTextW(dc, L"点击复制 · Tab / 滚轮切换", -1, &line, DT_NOPREFIX | DT_SINGLELINE | DT_VCENTER);
    line.top += scale(18);
    line.bottom += scale(18);
    DrawTextW(dc, L"Esc 取消", -1, &line, DT_NOPREFIX | DT_SINGLELINE | DT_VCENTER);
    if (old_font) {
        SelectObject(dc, old_font);
    }
    if (font) {
        DeleteObject(font);
    }
}

LRESULT CALLBACK picker_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        auto* overlay = static_cast<PickerOverlay*>(create->lpCreateParams);
        overlay->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(overlay));
    }
    auto* overlay = reinterpret_cast<PickerOverlay*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!overlay) {
        return DefWindowProcW(window, message, wparam, lparam);
    }
    auto& state = *overlay->state;
    try {
        switch (message) {
        case WM_MOUSEMOVE:
            move_picker(state);
            return 0;
        case WM_MOUSEWHEEL:
            cycle_format(state, GET_WHEEL_DELTA_WPARAM(wparam) > 0 ? 1 : -1);
            return 0;
        case WM_LBUTTONDOWN: {
            const auto point = cursor_position();
            if (overlay->bounds.contains(point)) {
                state.result = format_color(read_pixel(*overlay, point.x - overlay->bounds.x,
                                                        point.y - overlay->bounds.y), state.format);
                state.finished = true;
            }
            return 0;
        }
        case WM_KEYDOWN:
            if (wparam == VK_TAB) {
                cycle_format(state, GetKeyState(VK_SHIFT) < 0 ? -1 : 1);
            } else if (wparam == VK_ESCAPE) {
                state.finished = true;
            }
            return 0;
        case WM_HOTKEY:
            if (wparam == escape_hotkey) {
                state.finished = true;
            }
            return 0;
        case WM_CLOSE:
            state.finished = true;
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(window, &paint);
            try {
                paint_picker(*overlay, dc);
            } catch (...) {
                EndPaint(window, &paint);
                throw;
            }
            EndPaint(window, &paint);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_NCDESTROY:
            overlay->window = nullptr;
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            break;
        default:
            break;
        }
    } catch (...) {
        state.error = std::current_exception();
        state.finished = true;
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void register_picker(HINSTANCE instance) {
    WNDCLASSEXW type{};
    type.cbSize = sizeof(type);
    type.hInstance = instance;
    type.lpfnWndProc = picker_proc;
    type.lpszClassName = picker_class;
    type.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    if (!RegisterClassExW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        throw std::runtime_error("无法创建屏幕取色窗口。");
    }
}

} // namespace

Rect desktop_bounds() {
    return {GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
            GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}

Rect display_at_cursor() {
    const auto cursor = cursor_position();
    const auto monitor = MonitorFromPoint({cursor.x, cursor.y}, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) {
        throw std::runtime_error("找不到光标所在的显示器。");
    }
    return as_rect(info.rcMonitor);
}

Rect window_bounds(HWND window) {
    const auto bounds = native_window_bounds(window);
    return frame_bounds(window, bounds);
}

HWND window_at(Point cursor, HWND ignored) {
    struct Search {
        Point cursor;
        HWND ignore;
        HWND shell;
        HWND result;
    } search{cursor, ignored, GetShellWindow(), nullptr};
    const auto find_window = [](HWND window, LPARAM data) -> BOOL {
        auto& search = *reinterpret_cast<Search*>(data);
        RECT raw{};
        if (window == search.ignore || window == search.shell || !IsWindowVisible(window) ||
            IsIconic(window) || !GetWindowRect(window, &raw)) {
            return TRUE;
        }
        const auto bounds = as_rect(raw);
        if (bounds.contains(search.cursor) && GetWindowTextLengthW(window) != 0 && !cloaked(window) &&
            frame_bounds(window, bounds).contains(search.cursor)) {
            search.result = window;
            return FALSE;
        }
        return TRUE;
    };
    EnumWindows(find_window, reinterpret_cast<LPARAM>(&search));
    return search.result;
}

Image capture_rect(Rect region) {
    const auto visible = intersect(region, desktop_bounds());
    if (region.width <= 0 || region.height <= 0 ||
        visible.width != region.width || visible.height != region.height) {
        throw std::runtime_error("截图区域必须位于可见的桌面范围内。");
    }
    ScreenDc screen;
    Surface surface(screen.get(), region.width, region.height);
    if (!BitBlt(surface.dc(), 0, 0, region.width, region.height, screen.get(), region.x, region.y,
                SRCCOPY | CAPTUREBLT)) {
        throw std::runtime_error("无法捕获所选区域。");
    }
    return surface.read();
}

Image capture_window(HWND window) {
    const auto native = native_window_bounds(window);
    const auto frame = frame_bounds(window, native);
    if (!IsHungAppWindow(window)) {
        ScreenDc screen;
        Surface surface(screen.get(), native.width, native.height);
        constexpr UINT render_full_content = 2;
        if (PrintWindow(window, surface.dc(), render_full_content)) {
            return surface.read({frame.x - native.x, frame.y - native.y, frame.width, frame.height});
        }
    }

    const auto visible = intersect(frame, desktop_bounds());
    if (visible.width == 0 || visible.height == 0) {
        throw std::runtime_error("此窗口目前不在可见桌面范围内。");
    }
    return capture_rect(visible);
}

void pick_color(HINSTANCE instance) {
    DwmFlush();
    PickerState state;
    for (const auto monitor : displays()) {
        state.overlays.push_back({&state, monitor, capture_rect(monitor)});
    }
    state.cursor = cursor_position();
    register_picker(instance);

    struct DestroyOverlays {
        PickerState& state;
        HWND escape_window = nullptr;
        ~DestroyOverlays() {
            if (escape_window) {
                UnregisterHotKey(escape_window, escape_hotkey);
            }
            for (auto& overlay : state.overlays) {
                if (overlay.window) {
                    DestroyWindow(overlay.window);
                }
            }
        }
    } cleanup{state};

    HWND active = nullptr;
    for (auto& overlay : state.overlays) {
        const auto bounds = overlay.bounds;
        const auto window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, picker_class, L"", WS_POPUP,
                                            bounds.x, bounds.y, bounds.width, bounds.height, nullptr,
                                            nullptr, instance, &overlay);
        if (!window) {
            throw std::runtime_error("无法打开屏幕取色窗口。");
        }
        ShowWindow(window, SW_SHOWNOACTIVATE);
        if (!active || bounds.contains(state.cursor)) {
            active = window;
        }
    }

    SetForegroundWindow(active);
    SetFocus(active);
    if (RegisterHotKey(active, escape_hotkey, MOD_NOREPEAT, VK_ESCAPE)) {
        cleanup.escape_window = active;
    }

    MSG message{};
    while (!state.finished) {
        const auto status = GetMessageW(&message, nullptr, 0, 0);
        if (status == 0) {
            PostQuitMessage(static_cast<int>(message.wParam));
            break;
        }
        if (status < 0) {
            throw std::runtime_error("无法处理屏幕取色事件。");
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (state.error) {
        std::rethrow_exception(state.error);
    }
    if (state.result) {
        for (const auto& overlay : state.overlays) {
            ShowWindow(overlay.window, SW_HIDE);
        }
        copy_text(*state.result);
    }
}

} // namespace pastepin
