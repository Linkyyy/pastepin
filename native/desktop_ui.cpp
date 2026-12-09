#include "desktop_ui.hpp"

#include <cmath>

namespace pastepin::ui {
namespace {

constexpr wchar_t shadow_class[] = L"Pastepin.PanelShadow";

HWND make_shadow(HWND panel) {
    const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(panel, GWLP_HINSTANCE));
    WNDCLASSW type{};
    type.lpfnWndProc = DefWindowProcW;
    type.hInstance = instance;
    type.lpszClassName = shadow_class;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;
    return CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        shadow_class, L"", WS_POPUP, 0, 0, 0, 0, panel, nullptr, instance, nullptr);
}

bool draw_shadow(HWND window, POINT position, SIZE body, int radius, int blur) {
    const int offset = std::max(1, blur / 4);
    const int padding = blur + offset;
    SIZE size{body.cx + 2 * padding, body.cy + 2 * padding};
    BITMAPINFO format{};
    format.bmiHeader.biSize = sizeof(format.bmiHeader);
    format.bmiHeader.biWidth = size.cx;
    format.bmiHeader.biHeight = -size.cy;
    format.bmiHeader.biPlanes = 1;
    format.bmiHeader.biBitCount = 32;
    format.bmiHeader.biCompression = BI_RGB;

    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    void* data = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc, &format, DIB_RGB_COLORS, &data, nullptr, 0);
    const auto previous = bitmap ? SelectObject(dc, bitmap) : nullptr;
    bool ready = false;
    if (data && previous && previous != HGDI_ERROR) {
        auto* pixels = static_cast<std::uint32_t*>(data);
        const float center_x = padding + body.cx / 2.0f;
        const float center_y = padding + body.cy / 2.0f;
        const float core_x = body.cx / 2.0f - radius;
        const float core_y = body.cy / 2.0f - radius;
        const auto distance = [&](float x, float y) {
            return std::hypot(std::max(0.0f, std::abs(x - center_x) - core_x),
                              std::max(0.0f, std::abs(y - center_y) - core_y)) - radius;
        };
        for (int y = 0; y < size.cy; ++y) {
            auto* row = pixels + static_cast<std::size_t>(y) * size.cx;
            for (int x = 0; x < size.cx; ++x) {
                const float at_edge = distance(x + .5f, y + .5f);
                if (at_edge < 0) {
                    row[x] = 0;
                    continue;
                }
                const float drop = distance(x + .5f, y + .5f - offset);
                const float fade = std::clamp(1.0f - drop / blur, 0.0f, 1.0f);
                const auto alpha = static_cast<std::uint32_t>(std::lround(46 * fade * fade));
                row[x] = (alpha << 24) | ((12 * alpha / 255) << 16) | ((18 * alpha / 255) << 8) | (26 * alpha / 255);
            }
        }
        POINT origin{};
        BLENDFUNCTION blending{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        ready = UpdateLayeredWindow(window, nullptr, &position, &size, dc, &origin, 0, &blending, ULW_ALPHA) != FALSE;
        SelectObject(dc, previous);
    }
    if (bitmap) DeleteObject(bitmap);
    DeleteDC(dc);
    return ready;
}

} // namespace

FloatingFrame::~FloatingFrame() {
    close();
}

void FloatingFrame::sync(HWND panel, UINT dpi) {
    if (syncing_) return;
    RECT bounds{};
    if (!GetWindowRect(panel, &bounds)) return;
    const SIZE body{bounds.right - bounds.left, bounds.bottom - bounds.top};
    if (body.cx <= 0 || body.cy <= 0) return;
    const int radius = std::min({px(19, dpi), static_cast<int>(body.cx / 2), static_cast<int>(body.cy / 2)});
    const bool reshape = body.cx != body_.cx || body.cy != body_.cy || radius != radius_;
    if (reshape) {
        body_ = body;
        radius_ = radius;
        syncing_ = true;
        const auto rounding = CreateRoundRectRgn(0, 0, body.cx + 1, body.cy + 1, 2 * radius, 2 * radius);
        if (rounding && !SetWindowRgn(panel, rounding, TRUE)) DeleteObject(rounding);
        syncing_ = false;
    }

    if (!IsWindowVisible(panel)) {
        if (shadow_) ShowWindow(shadow_, SW_HIDE);
        return;
    }
    const int blur = std::max(1, px(13, dpi));
    const int padding = blur + std::max(1, blur / 4);
    const POINT position{bounds.left - padding, bounds.top - padding};
    const bool new_shadow = !shadow_;
    if (new_shadow) shadow_ = make_shadow(panel);
    if (!shadow_) return;
    if (new_shadow || reshape || blur != blur_) {
        if (!draw_shadow(shadow_, position, body_, radius_, blur)) {
            close();
            return;
        }
        blur_ = blur;
    } else {
        SetWindowPos(shadow_, nullptr, position.x, position.y, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
    }
    ShowWindow(shadow_, SW_SHOWNOACTIVATE);
}

void FloatingFrame::close() {
    if (shadow_) DestroyWindow(shadow_);
    shadow_ = nullptr;
}

} // namespace pastepin::ui
