#include "pastepin.hpp"

#include <shellscalingapi.h>
#include <windowsx.h>

#include <cmath>
#include <stdexcept>

namespace pastepin {
namespace {

constexpr wchar_t pin_class[] = L"Pastepin.PinnedImage";
constexpr int grip_x_offset = 0;
constexpr int grip_y_offset = sizeof(LONG);

BITMAPINFO bitmap_info(int width, int height) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    return info;
}

void paint_shadow(std::uint32_t* pixels, SIZE frame, Rect content, int radius, int offset) {
    const auto last_x = content.right() - 1;
    const auto last_y = content.bottom() - 1 + offset;
    for (int y = 0; y < frame.cy; ++y) {
        auto* row = pixels + static_cast<std::size_t>(y) * frame.cx;
        const auto dy = std::abs(y - std::clamp(y, content.y + offset, last_y));
        const auto shadow = [&](int x) {
            const auto dx = std::abs(x - std::clamp(x, content.x, last_x));
            const auto t = std::max(0.0, 1.0 - std::hypot(dx, dy) / radius);
            const auto alpha = static_cast<std::uint32_t>(std::lround(48 * t * t * (3 - 2 * t)));
            // UpdateLayeredWindow expects premultiplied BGRA.
            return (alpha << 24) | ((20 * alpha / 255) << 16) | ((30 * alpha / 255) << 8) | (46 * alpha / 255);
        };
        if (y < content.y || y >= content.bottom()) {
            for (int x = 0; x < frame.cx; ++x) row[x] = shadow(x);
        } else {
            for (int x = 0; x < content.x; ++x) row[x] = shadow(x);
            for (int x = content.x; x < content.right(); ++x) row[x] |= 0xff000000;
            for (int x = content.right(); x < frame.cx; ++x) row[x] = shadow(x);
        }
    }
}

bool show_layer(HWND window, POINT position, SIZE frame, Rect content, const Image& image, int radius, int offset) {
    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;

    const auto target = bitmap_info(frame.cx, frame.cy);
    void* pixels = nullptr;
    const auto bitmap = CreateDIBSection(dc, &target, DIB_RGB_COLORS, &pixels, nullptr, 0);
    const auto previous = bitmap ? SelectObject(dc, bitmap) : nullptr;
    bool shown = false;
    if (pixels && previous && previous != HGDI_ERROR) {
        const auto source = bitmap_info(image.width, image.height);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        const int written = StretchDIBits(dc, content.x, content.y, content.width, content.height,
            0, 0, image.width, image.height, image.pixels.data(), &source, DIB_RGB_COLORS, SRCCOPY);
        if (written > 0) {
            GdiFlush();
            paint_shadow(static_cast<std::uint32_t*>(pixels), frame, content, radius, offset);
            POINT origin{};
            BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            shown = UpdateLayeredWindow(window, nullptr, &position, &frame, dc, &origin, 0, &blend, ULW_ALPHA);
        }
        SelectObject(dc, previous);
    }
    if (bitmap) DeleteObject(bitmap);
    DeleteDC(dc);
    return shown;
}

void move_pin(HWND window, POINT cursor) {
    const auto x = cursor.x - GetWindowLongW(window, grip_x_offset);
    const auto y = cursor.y - GetWindowLongW(window, grip_y_offset);
    SetWindowPos(window, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

LRESULT CALLBACK pin_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_LBUTTONDOWN:
        SetWindowLongW(window, grip_x_offset, GET_X_LPARAM(lparam));
        SetWindowLongW(window, grip_y_offset, GET_Y_LPARAM(lparam));
        SetCapture(window);
        return 0;
    case WM_MOUSEMOVE:
        if (GetCapture() == window && (wparam & MK_LBUTTON)) {
            POINT cursor{};
            if (GetCursorPos(&cursor)) move_pin(window, cursor);
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (GetCapture() == window) {
            POINT cursor{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (ClientToScreen(window, &cursor)) move_pin(window, cursor);
            ReleaseCapture();
        }
        return 0;
    case WM_LBUTTONDBLCLK:
        DestroyWindow(window);
        return 0;
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE) {
            DestroyWindow(window);
            return 0;
        }
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace

void pin_image(Image image, Rect anchor) {
    if (image.empty()) return;
    auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW type{};
    type.style = CS_DBLCLKS;
    type.cbWndExtra = grip_y_offset + sizeof(LONG);
    type.lpfnWndProc = pin_proc;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpszClassName = pin_class;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        throw std::runtime_error("无法初始化贴图窗口。");

    RECT screen{anchor.x, anchor.y, anchor.right(), anchor.bottom()};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    const auto chosen = MonitorFromRect(&screen, MONITOR_DEFAULTTONEAREST);
    if (GetMonitorInfoW(chosen, &monitor)) screen = monitor.rcWork;
    UINT dpi = 96, vertical = 96;
    if (FAILED(GetDpiForMonitor(chosen, MDT_EFFECTIVE_DPI, &dpi, &vertical))) dpi = 96;
    const int radius = std::max(1, MulDiv(10, dpi, 96));
    const int offset = std::max(1, MulDiv(2, dpi, 96));
    const int padding = radius + offset;

    const double scale = std::min({1.0, std::max(1L, screen.right - screen.left - 2 * padding) / double(image.width),
                                       std::max(1L, screen.bottom - screen.top - 2 * padding) / double(image.height)});
    const Rect content{padding, padding, std::max(1, static_cast<int>(std::lround(image.width * scale))),
                                        std::max(1, static_cast<int>(std::lround(image.height * scale)))};
    const SIZE frame{content.right() + padding, content.bottom() + padding};
    const POINT position{
        std::clamp(anchor.x - padding, int(screen.left), std::max(int(screen.left), int(screen.right - frame.cx))),
        std::clamp(anchor.y - padding, int(screen.top), std::max(int(screen.top), int(screen.bottom - frame.cy)))
    };

    const auto window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED, pin_class, L"Pastepin 桌面贴图",
        WS_POPUP, position.x, position.y, frame.cx, frame.cy, nullptr, nullptr, instance, nullptr);
    if (!window) throw std::runtime_error("无法把截图钉在桌面。");
    if (!show_layer(window, position, frame, content, image, radius, offset)) {
        DestroyWindow(window);
        throw std::runtime_error("无法显示桌面贴图。");
    }
    ShowWindow(window, SW_SHOWNOACTIVATE);
    if (!SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) {
        DestroyWindow(window);
        throw std::runtime_error("无法将桌面贴图置顶。");
    }
}

} // namespace pastepin
