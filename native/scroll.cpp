#include "pastepin.hpp"
#include "scroll_stitch.hpp"
#include "toolbar.hpp"

#include <windowsx.h>

#include <cstdlib>
#include <memory>
#include <string>
#include <utility>

namespace pastepin {
namespace {

using detail::ScrollStitcher;
using detail::StitchResult;

constexpr wchar_t toolbar_class[] = L"PastepinScrollToolbar";
constexpr wchar_t preview_class[] = L"PastepinScrollPreview";
constexpr int toolbar_width = 348;
constexpr int toolbar_height = 92;
constexpr UINT_PTR capture_timer = 1;
constexpr UINT capture_interval_ms = 220;
constexpr int pause_button = 100;
constexpr int undo_button = 101;
constexpr int preview_button = 102;
constexpr int save_button = 103;
HWND active_toolbar = nullptr;

void register_window(HINSTANCE instance, const wchar_t* name, WNDPROC procedure)
{
    WNDCLASSEXW type{};
    type.cbSize = sizeof(type);
    type.lpfnWndProc = procedure;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    type.lpszClassName = name;
    RegisterClassExW(&type);
}

int dip(HWND window, int value)
{
    UINT dpi = GetDpiForWindow(window);
    return MulDiv(value, dpi ? dpi : 96, 96);
}

void apply_dpi_rect(HWND window, LPARAM data)
{
    auto& suggested = *reinterpret_cast<const RECT*>(data);
    SetWindowPos(window, nullptr, suggested.left, suggested.top, suggested.right - suggested.left,
        suggested.bottom - suggested.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

std::vector<std::uint32_t> thumbnail(const Image& image)
{
    int width = std::min(image.width, 96);
    int height = std::min(image.height, 96);
    std::vector<std::uint32_t> values;
    values.reserve(width * height);
    for (int row = 0; row < height; ++row) {
        auto y = (2LL * row + 1) * image.height / (2LL * height);
        for (int column = 0; column < width; ++column) {
            auto x = (2LL * column + 1) * image.width / (2LL * width);
            values.push_back(image.pixels[static_cast<std::size_t>(y) * image.width + x] & 0x00ffffffU);
        }
    }
    return values;
}

bool similar(const std::vector<std::uint32_t>& first, const std::vector<std::uint32_t>& second)
{
    if (first.size() != second.size())
        return false;
    auto changes_left = std::max<std::size_t>(1, first.size() / 250);
    for (std::size_t index = 0; index < first.size(); ++index) {
        auto a = first[index];
        auto b = second[index];
        bool changed = false;
        for (int shift = 0; shift < 24; shift += 8) {
            int difference = static_cast<int>((a >> shift) & 255) - static_cast<int>((b >> shift) & 255);
            changed |= std::abs(difference) > 3;
        }
        if (changed && --changes_left == 0)
            return false;
    }
    return true;
}

class Preview {
public:
    explicit Preview(Image image) : image_(std::move(image)) {}

    static void show(HINSTANCE instance, HWND owner, Image image)
    {
        register_window(instance, preview_class, proc);
        auto preview = std::make_unique<Preview>(std::move(image));
        int width = dip(owner, 640);
        int height = dip(owner, 720);
        int x = CW_USEDEFAULT;
        int y = CW_USEDEFAULT;
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) {
            const auto& work = monitor.rcWork;
            width = std::min(width, static_cast<int>(work.right - work.left));
            height = std::min(height, static_cast<int>(work.bottom - work.top));
            x = work.left + (work.right - work.left - width) / 2;
            y = work.top + (work.bottom - work.top - height) / 2;
        }
        auto title = L"长截图预览 · " + std::to_wstring(preview->image_.width) +
            L" × " + std::to_wstring(preview->image_.height);
        HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, preview_class, title.c_str(),
            WS_OVERLAPPEDWINDOW | WS_VSCROLL, x, y, width, height, owner, nullptr, instance, preview.get());
        if (!window)
            throw std::runtime_error("Unable to create the preview window");

        preview.release()->owned_ = true;
        EnableWindow(owner, FALSE);
        ShowWindow(window, SW_SHOW);
    }

private:
    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
    {
        if (message == WM_NCCREATE) {
            auto state = static_cast<Preview*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        }
        auto state = reinterpret_cast<Preview*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!state)
            return DefWindowProcW(window, message, wparam, lparam);

        switch (message) {
        case WM_DPICHANGED:
            apply_dpi_rect(window, lparam);
            return 0;
        case WM_SIZE:
            state->resize(window);
            return 0;
        case WM_VSCROLL:
            state->scroll(window, LOWORD(wparam));
            return 0;
        case WM_MOUSEWHEEL:
            state->wheel_ += GET_WHEEL_DELTA_WPARAM(wparam);
            while (std::abs(state->wheel_) >= WHEEL_DELTA) {
                bool up = state->wheel_ > 0;
                state->wheel_ += up ? -WHEEL_DELTA : WHEEL_DELTA;
                state->scroll(window, up ? SB_LINEUP : SB_LINEDOWN);
            }
            return 0;
        case WM_KEYDOWN:
            switch (wparam) {
            case VK_ESCAPE: DestroyWindow(window); return 0;
            case VK_UP: state->scroll(window, SB_LINEUP); return 0;
            case VK_DOWN: state->scroll(window, SB_LINEDOWN); return 0;
            case VK_HOME: state->scroll(window, SB_TOP); return 0;
            case VK_END: state->scroll(window, SB_BOTTOM); return 0;
            case VK_PRIOR: state->scroll(window, SB_PAGEUP); return 0;
            case VK_NEXT: state->scroll(window, SB_PAGEDOWN); return 0;
            }
            break;
        case WM_PAINT:
            state->paint(window);
            return 0;
        case WM_NCDESTROY: {
            HWND owner = GetWindow(window, GW_OWNER);
            auto result = DefWindowProcW(window, message, wparam, lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            if (state->owned_) {
                EnableWindow(owner, TRUE);
                SetActiveWindow(owner);
                delete state;
            }
            return result;
        }
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    void resize(HWND window)
    {
        RECT client{};
        GetClientRect(window, &client);
        int margin = dip(window, 8);
        display_width_ = std::clamp(static_cast<int>(client.right) - 2 * margin, 1, image_.width);
        display_height_ = std::max(1, MulDiv(image_.height, display_width_, image_.width));
        SCROLLINFO info{};
        info.cbSize = sizeof(info);
        info.fMask = SIF_RANGE | SIF_PAGE | SIF_DISABLENOSCROLL;
        info.nMax = display_height_ + 2 * margin - 1;
        info.nPage = static_cast<UINT>(std::max(0L, client.bottom));
        SetScrollInfo(window, SB_VERT, &info, TRUE);
        InvalidateRect(window, nullptr, TRUE);
    }

    void scroll(HWND window, int action)
    {
        SCROLLINFO info{};
        info.cbSize = sizeof(info);
        info.fMask = SIF_ALL;
        if (!GetScrollInfo(window, SB_VERT, &info))
            return;
        switch (action) {
        case SB_LINEUP: info.nPos -= dip(window, 44); break;
        case SB_LINEDOWN: info.nPos += dip(window, 44); break;
        case SB_PAGEUP: info.nPos -= static_cast<int>(info.nPage); break;
        case SB_PAGEDOWN: info.nPos += static_cast<int>(info.nPage); break;
        case SB_TOP: info.nPos = info.nMin; break;
        case SB_BOTTOM: info.nPos = info.nMax; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: info.nPos = info.nTrackPos; break;
        default: return;
        }
        info.fMask = SIF_POS;
        SetScrollInfo(window, SB_VERT, &info, TRUE);
        InvalidateRect(window, nullptr, TRUE);
    }

    void paint(HWND window) const
    {
        PAINTSTRUCT painting{};
        HDC dc = BeginPaint(window, &painting);
        RECT client{};
        GetClientRect(window, &client);
        BITMAPINFO image_info{};
        image_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        image_info.bmiHeader.biWidth = image_.width;
        image_info.bmiHeader.biHeight = -image_.height;
        image_info.bmiHeader.biPlanes = 1;
        image_info.bmiHeader.biBitCount = 32;
        image_info.bmiHeader.biCompression = BI_RGB;
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchDIBits(dc, (client.right - display_width_) / 2, dip(window, 8) - GetScrollPos(window, SB_VERT),
            display_width_, display_height_, 0, 0, image_.width, image_.height,
            image_.pixels.data(), &image_info, DIB_RGB_COLORS, SRCCOPY);
        EndPaint(window, &painting);
    }

    Image image_;
    int display_width_ = 1;
    int display_height_ = 1;
    int wheel_ = 0;
    bool owned_ = false;
};

class Toolbar {
public:
    Toolbar(HINSTANCE instance, Rect region) : instance_(instance), region_(region) {}

    static void show(HINSTANCE instance, Rect region)
    {
        register_window(instance, toolbar_class, proc);
        auto toolbar = std::make_unique<Toolbar>(instance, region);
        HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, toolbar_class, L"滚动长截图",
            WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
            toolbar_width, toolbar_height, nullptr, nullptr, instance, toolbar.get());
        if (!window)
            throw std::runtime_error("Unable to create the long capture controls");

        auto state = toolbar.release();
        state->owned_ = true;
        active_toolbar = window;
        place_outside_region(window, region, toolbar_width, toolbar_height);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        state->excluded_ = SetWindowDisplayAffinity(window, WDA_EXCLUDEFROMCAPTURE) != FALSE;
        state->resume();
    }

private:
    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
    {
        if (message == WM_NCCREATE) {
            auto state = static_cast<Toolbar*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            state->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        }
        auto state = reinterpret_cast<Toolbar*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!state)
            return DefWindowProcW(window, message, wparam, lparam);

        switch (message) {
        case WM_CREATE: return state->create_children() ? 0 : -1;
        case WM_DPICHANGED:
            apply_dpi_rect(window, lparam);
            state->layout();
            return 0;
        case WM_TIMER:
            if (wparam == capture_timer)
                state->capture();
            return 0;
        case WM_COMMAND:
            if (HIWORD(wparam) == BN_CLICKED)
                state->command(LOWORD(wparam));
            return 0;
        case WM_DESTROY:
            KillTimer(window, capture_timer);
            return 0;
        case WM_NCDESTROY: {
            auto result = DefWindowProcW(window, message, wparam, lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            if (state->font_)
                DeleteObject(state->font_);
            if (window == active_toolbar)
                active_toolbar = nullptr;
            if (state->owned_)
                delete state;
            return result;
        }
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    HWND create_child(const wchar_t* type, const wchar_t* text, DWORD style, int id)
    {
        return CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
    }

    bool create_children()
    {
        status_ = create_child(L"STATIC", L"正在读取选区…", SS_LEFT, -1);
        pause_ = create_child(L"BUTTON", L"暂停", BS_PUSHBUTTON | WS_TABSTOP, pause_button);
        undo_ = create_child(L"BUTTON", L"撤销一段", BS_PUSHBUTTON | WS_TABSTOP, undo_button);
        preview_ = create_child(L"BUTTON", L"预览", BS_PUSHBUTTON | WS_TABSTOP, preview_button);
        save_ = create_child(L"BUTTON", L"保存 PNG", BS_PUSHBUTTON | WS_TABSTOP, save_button);
        if (!status_ || !pause_ || !undo_ || !preview_ || !save_)
            return false;
        layout();
        update_controls();
        return true;
    }

    void layout()
    {
        HFONT old_font = font_;
        font_ = CreateFontW(-dip(window_, 13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH, L"Segoe UI");
        auto move = [this](HWND child, int x, int y, int width, int height) {
            MoveWindow(child, dip(window_, x), dip(window_, y), dip(window_, width), dip(window_, height), TRUE);
            auto font = font_ ? reinterpret_cast<WPARAM>(font_) : reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT));
            SendMessageW(child, WM_SETFONT, font, TRUE);
        };
        move(status_, 12, 10, toolbar_width - 24, 40);
        move(pause_, 12, 52, 61, 29);
        move(undo_, 80, 52, 84, 29);
        move(preview_, 171, 52, 58, 29);
        move(save_, 236, 52, 90, 29);
        if (old_font)
            DeleteObject(old_font);
    }

    void update_controls() const
    {
        SetWindowTextW(pause_, running_ ? L"暂停" : L"继续");
        EnableWindow(pause_, !limit_reached_);
        EnableWindow(undo_, stitcher_ && stitcher_->can_undo());
        EnableWindow(preview_, stitcher_.has_value());
        EnableWindow(save_, stitcher_.has_value());
    }

    void status(const wchar_t* text) const
    {
        SetWindowTextW(status_, text);
    }

    void pause(const wchar_t* instruction)
    {
        running_ = false;
        KillTimer(window_, capture_timer);
        status(instruction);
        update_controls();
    }

    void resume()
    {
        if (!excluded_ && toolbar_overlaps(window_, region_)) {
            pause(L"请将控制条移到选区外，或关闭后重新选择较小的内容区。");
            return;
        }
        if (SetTimer(window_, capture_timer, capture_interval_ms, nullptr) == 0) {
            pause(L"无法启动长截图采集。");
            return;
        }
        running_ = true;
        pending_.clear();
        status(stitcher_ ? L"在选区内缓慢向下滚动。" : L"正在读取选区…");
        update_controls();
    }

    void capture()
    {
        if (!running_)
            return;
        if (!excluded_ && toolbar_overlaps(window_, region_)) {
            pause(L"请将控制条移到选区外，再继续采集。");
            return;
        }

        try {
            Image frame = capture_rect(region_);
            if (frame.empty() || frame.width != region_.width || frame.height != region_.height) {
                pause(L"无法读取选区。请检查显示器和选区后重试。");
                return;
            }
            auto sample = thumbnail(frame);
            if (!stitcher_) {
                stitcher_.emplace(frame.width, frame.height, std::move(frame.pixels));
                accepted_ = std::move(sample);
                status(L"在选区内缓慢向下滚动。");
                update_controls();
                return;
            }
            if (similar(sample, accepted_)) {
                pending_.clear();
                return;
            }
            if (!similar(sample, pending_)) {
                // Wait for two stable samples before applying a scroll step.
                pending_ = std::move(sample);
                return;
            }
            pending_.clear();

            switch (stitcher_->add(frame.pixels)) {
            case StitchResult::added:
                accepted_ = std::move(sample);
                status((std::to_wstring(stitcher_->height()) + L" 像素高。继续向下滚动。").c_str());
                update_controls();
                break;
            case StitchResult::duplicate:
                accepted_ = std::move(sample);
                break;
            case StitchResult::unreliable:
                pause(L"拼接已暂停。请向上滚回有重叠的位置，再继续采集。");
                break;
            case StitchResult::limit_reached:
                limit_reached_ = true;
                pause(L"已达长图大小上限。可以保存已拼接的部分。");
                break;
            }
        } catch (const std::exception&) {
            pause(L"无法采集长截图。请缩小选区或重试。");
        }
    }

    void command(int id)
    {
        if (id == pause_button) {
            if (running_)
                pause(L"采集已暂停。");
            else if (!limit_reached_)
                resume();
            return;
        }
        if (!stitcher_)
            return;

        try {
            switch (id) {
            case undo_button:
                if (stitcher_->undo()) {
                    limit_reached_ = false;
                    accepted_.clear();
                    pause(L"已撤销一段。请滚回上一段再继续。");
                }
                break;
            case preview_button:
                pause(L"采集已暂停。关闭预览后可继续。");
                Preview::show(instance_, window_, stitched_image());
                break;
            case save_button:
                pause(L"采集已暂停。");
                if (save_image(window_, stitched_image(), true))
                    status(L"已保存 PNG。");
                break;
            }
        } catch (const std::exception&) {
            status(L"长截图操作失败。");
        }
    }

    Image stitched_image() const
    {
        return {stitcher_->width(), stitcher_->height(), stitcher_->render()};
    }

    HINSTANCE instance_;
    Rect region_;
    HWND window_ = nullptr;
    HWND status_ = nullptr;
    HWND pause_ = nullptr;
    HWND undo_ = nullptr;
    HWND preview_ = nullptr;
    HWND save_ = nullptr;
    HFONT font_ = nullptr;
    bool owned_ = false;
    bool running_ = false;
    bool excluded_ = false;
    bool limit_reached_ = false;
    std::optional<ScrollStitcher> stitcher_;
    std::vector<std::uint32_t> accepted_;
    std::vector<std::uint32_t> pending_;
};

} // namespace

void scroll_capture(HINSTANCE instance, Rect box)
{
    if (active_toolbar) {
        HWND window = GetLastActivePopup(active_toolbar);
        SetForegroundWindow(window);
        return;
    }
    if (box.width < 1 || box.height < 16) {
        MessageBoxW(nullptr, L"请为长截图选择更高的内容区。", L"滚动长截图", MB_OK | MB_ICONINFORMATION);
        return;
    }

    try {
        Toolbar::show(instance, box);
    } catch (const std::exception&) {
        MessageBoxW(nullptr, L"无法启动长截图。", L"滚动长截图", MB_OK | MB_ICONERROR);
    }
}

} // namespace pastepin
