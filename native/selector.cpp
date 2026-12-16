#include "pastepin.hpp"

#include <dwmapi.h>

#include <stdexcept>

namespace pastepin {
namespace {

const wchar_t selector_class[] = L"Pastepin.TargetSelector";

Point cursor_position() {
    POINT point{};
    GetCursorPos(&point);
    return {point.x, point.y};
}

struct Selection {
    Image desktop;
    Image shade;
    Rect bounds;
    Point start;
    Rect region;
    HMONITOR hint_monitor = nullptr;
    HWND target = nullptr;
    bool window_mode = false;
    bool dragging = false;
    bool accepted = false;
    bool done = false;
};

void draw_bitmap(HDC dc, const Image& image) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = image.width;
    info.bmiHeader.biHeight = -image.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(dc, 0, 0, image.width, image.height, 0, 0, 0, image.height,
                      image.pixels.data(), &info, DIB_RGB_COLORS);
}

void paint(Selection& selection, HWND window) {
    PAINTSTRUCT update{};
    auto dc = BeginPaint(window, &update);
    draw_bitmap(dc, selection.shade);
    auto region = intersect(selection.bounds, selection.region);
    if (!region.empty()) {
        RECT area{region.x - selection.bounds.x, region.y - selection.bounds.y,
                  region.right() - selection.bounds.x, region.bottom() - selection.bounds.y};
        int saved = SaveDC(dc);
        IntersectClipRect(dc, area.left, area.top, area.right, area.bottom);
        draw_bitmap(dc, selection.desktop);
        RestoreDC(dc, saved);
        HBRUSH outline = CreateSolidBrush(RGB(57, 116, 255));
        FrameRect(dc, &area, outline);
        InflateRect(&area, 1, 1);
        FrameRect(dc, &area, outline);
        DeleteObject(outline);
    } else {
        auto cursor = cursor_position();
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        Rect monitor = selection.bounds;
        selection.hint_monitor = MonitorFromPoint({cursor.x, cursor.y}, MONITOR_DEFAULTTONEAREST);
        if (GetMonitorInfoW(selection.hint_monitor, &info)) {
            auto area = info.rcMonitor;
            monitor = {area.left, area.top, area.right - area.left, area.bottom - area.top};
        }
        RECT label{monitor.x - selection.bounds.x, monitor.y - selection.bounds.y + 34,
                   monitor.right() - selection.bounds.x, monitor.y - selection.bounds.y + 80};
        auto hint = selection.window_mode ? L"点击选择窗口 · Esc 取消" : L"拖动鼠标框选范围 · Esc 取消";
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        auto font = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
        DrawTextW(dc, hint, -1, &label, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, font);
    }
    EndPaint(window, &update);
}

void update_target(Selection& state, HWND window) {
    const auto cursor = cursor_position();
    const auto previous = state.region;
    if (state.window_mode) {
        state.target = window_at(cursor, window);
        try {
            state.region = state.target ? window_bounds(state.target) : Rect{};
        } catch (const std::exception&) {
            state.target = nullptr;
            state.region = {};
        }
    } else if (state.dragging) {
        state.region = intersect(state.bounds, rect_between(state.start, cursor));
    }
    if (state.region == previous && (!state.region.empty() ||
        state.hint_monitor == MonitorFromPoint({cursor.x, cursor.y}, MONITOR_DEFAULTTONEAREST))) return;
    InvalidateRect(window, nullptr, FALSE);
}

LRESULT CALLBACK handle_message(HWND window, UINT event, WPARAM w, LPARAM l) {
    if (event == WM_NCCREATE) {
        auto creation = reinterpret_cast<CREATESTRUCTW*>(l);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
    }
    auto state = reinterpret_cast<Selection*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!state) return DefWindowProcW(window, event, w, l);
    switch (event) {
    case WM_PAINT:
        paint(*state, window);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE:
        if (state->window_mode || state->dragging) update_target(*state, window);
        return 0;
    case WM_LBUTTONDOWN:
        if (state->window_mode) {
            update_target(*state, window);
            if (state->target) {
                state->accepted = true;
                DestroyWindow(window);
            }
        } else {
            state->start = cursor_position();
            state->dragging = true;
            SetCapture(window);
        }
        return 0;
    case WM_LBUTTONUP:
        if (state->dragging) {
            update_target(*state, window);
            state->dragging = false;
            ReleaseCapture();
            if (!state->region.empty()) {
                state->accepted = true;
                DestroyWindow(window);
            }
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (state->dragging) {
            state->dragging = false;
            state->region = {};
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_KEYDOWN:
        if (w != VK_ESCAPE) break;
        [[fallthrough]];
    case WM_RBUTTONDOWN:
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        state->done = true;
        return 0;
    }
    return DefWindowProcW(window, event, w, l);
}

void run(HINSTANCE instance, Selection& state) {
    state.bounds = desktop_bounds();
    state.desktop = capture_rect(state.bounds);
    state.shade = state.desktop;
    for (auto& pixel : state.shade.pixels) {
        // Keep each BGRA channel independent while reducing its brightness.
        pixel = (((pixel & 0x00fefefeU) >> 1) & 0x007f7f7fU) | 0xff000000U;
    }

    WNDCLASSW klass{};
    klass.lpfnWndProc = handle_message;
    klass.hInstance = instance;
    klass.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    klass.lpszClassName = selector_class;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        throw std::runtime_error("无法注册选区窗口。");

    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, selector_class, L"Pastepin",
        WS_POPUP, state.bounds.x, state.bounds.y, state.bounds.width, state.bounds.height,
        nullptr, nullptr, instance, &state);
    if (!window) throw std::runtime_error("无法打开选区窗口。");
    ShowWindow(window, SW_SHOWNORMAL);
    SetForegroundWindow(window);
    SetFocus(window);
    if (state.window_mode) update_target(state, window);
    while (!state.done) {
        MSG message{};
        BOOL received = GetMessageW(&message, nullptr, 0, 0);
        if (received <= 0) {
            if (IsWindow(window)) DestroyWindow(window);
            if (received == 0) PostQuitMessage(static_cast<int>(message.wParam));
            break;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    DwmFlush();
}
} // namespace

std::optional<Rect> select_region(HINSTANCE instance) {
    Selection state;
    run(instance, state);
    if (state.accepted) return state.region;
    return std::nullopt;
}

HWND select_window(HINSTANCE instance) {
    Selection state;
    state.window_mode = true;
    run(instance, state);
    return state.accepted ? state.target : nullptr;
}

} // namespace pastepin
