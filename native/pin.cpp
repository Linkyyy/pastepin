#include "pastepin.hpp"

#include <windowsx.h>

#include <cmath>
#include <memory>
#include <stdexcept>
#include <utility>

namespace pastepin {
namespace {

constexpr wchar_t pin_class[] = L"Pastepin.PinnedImage";

struct Pin {
    Image image;
    Point size;
    bool owned = false;
};

RECT close_button(RECT client) {
    constexpr int side = 24;
    return {client.right - side - 4, 4, client.right - 4, side + 4};
}

void paint_pin(HWND window, const Pin& pin) {
    const auto& image = pin.image;
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(window, &paint);
    RECT client{};
    GetClientRect(window, &client);
    FillRect(dc, &client, GetSysColorBrush(COLOR_WINDOW));

    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = image.width;
    bitmap.bmiHeader.biHeight = -image.height;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    const int x_image = (client.right - pin.size.x) / 2;
    const int y_image = (client.bottom - pin.size.y) / 2;
    StretchDIBits(dc, x_image, y_image, pin.size.x, pin.size.y, 0, 0, image.width, image.height,
        image.pixels.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY);

    const auto close = close_button(client);
    SetDCBrushColor(dc, RGB(22, 32, 48));
    FillRect(dc, &close, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SetDCPenColor(dc, RGB(255, 255, 255));
    const auto previous = SelectObject(dc, GetStockObject(DC_PEN));
    const int x = close.left + 12, y = close.top + 12;
    MoveToEx(dc, x - 4, y - 4, nullptr);
    LineTo(dc, x + 5, y + 5);
    MoveToEx(dc, x + 4, y - 4, nullptr);
    LineTo(dc, x - 5, y + 5);
    SelectObject(dc, previous);
    EndPaint(window, &paint);
}

LRESULT CALLBACK pin_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* pin = reinterpret_cast<Pin*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!pin) return DefWindowProcW(window, message, wparam, lparam);

    switch (message) {
    case WM_PAINT:
        paint_pin(window, *pin);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window, &point);
        RECT client{};
        GetClientRect(window, &client);
        const auto button = close_button(client);
        return PtInRect(&button, point) ? HTCLIENT : HTCAPTION;
    }
    case WM_LBUTTONUP: {
        RECT client{};
        GetClientRect(window, &client);
        const auto button = close_button(client);
        if (PtInRect(&button, {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)})) DestroyWindow(window);
        return 0;
    }
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE) {
            DestroyWindow(window);
            return 0;
        }
        break;
    case WM_NCLBUTTONDBLCLK:
        return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        if (pin->owned) delete pin;
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace

void pin_image(Image image, Rect anchor) {
    if (image.empty()) return;
    auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW type{};
    type.lpfnWndProc = pin_proc;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpszClassName = pin_class;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        throw std::runtime_error("无法初始化贴图窗口。");

    RECT screen{anchor.x, anchor.y, anchor.right(), anchor.bottom()};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (auto chosen = MonitorFromRect(&screen, MONITOR_DEFAULTTONEAREST);
        GetMonitorInfoW(chosen, &monitor)) screen = monitor.rcWork;

    double scale = std::min({1.0, std::max(1L, screen.right - screen.left - 2) / double(image.width),
                                  std::max(1L, screen.bottom - screen.top - 2) / double(image.height)});
    const Point size{std::max(1, static_cast<int>(std::lround(image.width * scale))),
                     std::max(1, static_cast<int>(std::lround(image.height * scale)))};
    const int width = std::max(36, size.x + 2);
    const int height = std::max(34, size.y + 2);
    int x = std::clamp(anchor.x, int(screen.left), std::max(int(screen.left), int(screen.right) - width));
    int y = std::clamp(anchor.y, int(screen.top), std::max(int(screen.top), int(screen.bottom) - height));

    auto pin = std::make_unique<Pin>(Pin{std::move(image), size});
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, pin_class, L"Pastepin 桌面贴图",
        WS_POPUP, x, y, width, height, nullptr, nullptr, instance, pin.get());
    if (!window) throw std::runtime_error("无法把截图钉在桌面。");
    pin.release()->owned = true;
    ShowWindow(window, SW_SHOWNOACTIVATE);
}

} // namespace pastepin
