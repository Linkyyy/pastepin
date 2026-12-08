#include "pastepin.hpp"

#include <shellscalingapi.h>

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

void paint_pin(HWND window, const Pin& pin) {
    const auto& image = pin.image;
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(window, &paint);
    RECT client{};
    GetClientRect(window, &client);
    TRIVERTEX stops[]{
        {0, 0, 0x3c00, 0x9b00, 0xff00, 0},
        {client.right, client.bottom, 0x9400, 0x5600, 0xf800, 0}
    };
    GRADIENT_RECT strip{0, 1};
    if (!GradientFill(dc, stops, 2, &strip, 1, GRADIENT_FILL_RECT_H))
        FillRect(dc, &client, GetSysColorBrush(COLOR_HIGHLIGHT));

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
    case WM_NCHITTEST: return HTCAPTION;
    case WM_NCLBUTTONDBLCLK:
        DestroyWindow(window);
        return 0;
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE) {
            DestroyWindow(window);
            return 0;
        }
        break;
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
    type.style = CS_DBLCLKS;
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
    const int frame = 2 * std::max(2, MulDiv(3, dpi, 96));

    double scale = std::min({1.0, std::max(1L, screen.right - screen.left - frame) / double(image.width),
                                  std::max(1L, screen.bottom - screen.top - frame) / double(image.height)});
    const Point size{std::max(1, static_cast<int>(std::lround(image.width * scale))),
                     std::max(1, static_cast<int>(std::lround(image.height * scale)))};
    const int width = size.x + frame;
    const int height = size.y + frame;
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
