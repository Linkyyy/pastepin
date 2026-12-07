#include "pastepin.hpp"
#include "resource.h"
#include "settings.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

namespace pastepin {
namespace {

constexpr UINT tray_event = WM_APP + 1;
constexpr UINT tray_command = WM_APP + 2;
constexpr UINT settings_command = 20;
constexpr UINT quit_command = 21;
constexpr wchar_t tray_class[] = L"Pastepin.TrayWindow";

std::wstring display_error(const char* error) {
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, error, -1, nullptr, 0);
    if (size <= 1) return L"操作失败，请重试。";
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, error, -1, result.data(), size);
    result.pop_back();
    return result;
}

struct Tray {
    HINSTANCE instance;
    HWND window = nullptr;
    HICON icon = nullptr;
    UINT explorer_restart = RegisterWindowMessageW(L"TaskbarCreated");
    Shortcuts shortcuts = load_shortcuts();
    bool choosing = false;
    bool exiting = false;

    NOTIFYICONDATAW notification() const {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = window;
        data.uID = 1;
        return data;
    }

    bool show_icon() const {
        auto data = notification();
        data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        data.uCallbackMessage = tray_event;
        data.hIcon = icon;
        lstrcpynW(data.szTip, L"Pastepin " PASTEPIN_VERSION_WIDE, static_cast<int>(std::size(data.szTip)));
        if (!Shell_NotifyIconW(NIM_ADD, &data)) return false;
        data.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &data);
        return true;
    }

    void notify(const std::wstring& message) const {
        auto data = notification();
        data.uFlags = NIF_INFO;
        data.dwInfoFlags = NIIF_WARNING;
        lstrcpynW(data.szInfoTitle, L"Pastepin", static_cast<int>(std::size(data.szInfoTitle)));
        lstrcpynW(data.szInfo, message.c_str(), static_cast<int>(std::size(data.szInfo)));
        Shell_NotifyIconW(NIM_MODIFY, &data);
    }

    void menu() const {
        HMENU popup = CreatePopupMenu();
        if (!popup) return;
        for (std::size_t i = 0; i < tool_names.size(); ++i) {
            if (i == 3 || i == 5) AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
            std::wstring label(tool_names[i]);
            if (shortcuts[i].key) label += L"\t" + shortcut_label(shortcuts[i]);
            AppendMenuW(popup, MF_STRING, i + 1, label.c_str());
        }
        AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(popup, MF_STRING, settings_command, L"快捷键设置…");
        AppendMenuW(popup, MF_STRING, quit_command, L"退出 Pastepin");
        SetMenuDefaultItem(popup, 1, FALSE);

        POINT point{};
        GetCursorPos(&point);
        SetForegroundWindow(window);
        UINT chosen = TrackPopupMenu(popup, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                     point.x, point.y, 0, window, nullptr);
        DestroyMenu(popup);
        PostMessageW(window, WM_NULL, 0, 0);
        if (chosen) PostMessageW(window, tray_command, chosen, 0);
    }

    void edit(Image image, Rect bounds, bool existing_selection) const {
        auto result = edit_selection(instance, std::move(image), bounds, existing_selection);
        if (!result) return;
        DwmFlush();
        switch (result->action) {
        case SelectionAction::Scroll:
            scroll_capture(instance, result->area);
            break;
        case SelectionAction::Record:
            record_region(instance, result->area);
            break;
        }
    }

    void invoke(UINT command) {
        if (exiting) return;
        if (command == quit_command) {
            // A modal selection still owns the active UI. Close it before quitting.
            if (choosing) return;
            exiting = true;
            stop_recording();
            DestroyWindow(window);
            return;
        }
        if (choosing) return;
        choosing = true;
        try {
            DwmFlush();
            switch (command) {
            case 1: {
                auto bounds = desktop_bounds();
                edit(capture_rect(bounds), bounds, false);
                break;
            }
            case 2:
                if (auto target = select_window(instance)) {
                    auto area = window_bounds(target);
                    auto image = capture_window(target);
                    if (area.width != image.width || area.height != image.height)
                        area = intersect(area, desktop_bounds());
                    area.width = image.width;
                    area.height = image.height;
                    edit(std::move(image), area, true);
                }
                break;
            case 3: {
                auto area = display_at_cursor();
                edit(capture_rect(area), area, true);
                break;
            }
            case 4:
                pick_color(instance);
                break;
            case 5:
                if (auto area = select_region(instance)) scroll_capture(instance, *area);
                break;
            case 6:
                record(instance, CaptureTarget::Region);
                break;
            case 7:
                record(instance, CaptureTarget::Window);
                break;
            case 8:
                record(instance, CaptureTarget::Display);
                break;
            case settings_command:
                configure_shortcuts(instance, window, shortcuts);
                break;
            }
        } catch (const std::exception& error) {
            MessageBoxW(window, display_error(error.what()).c_str(), L"Pastepin", MB_OK | MB_ICONWARNING);
        }
        choosing = false;
    }
};

LRESULT CALLBACK handle_tray(HWND window, UINT event, WPARAM w, LPARAM l) {
    if (event == WM_NCCREATE) {
        auto create = reinterpret_cast<CREATESTRUCTW*>(l);
        auto* tray = reinterpret_cast<Tray*>(create->lpCreateParams);
        tray->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(tray));
    }
    auto tray = reinterpret_cast<Tray*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!tray) return DefWindowProcW(window, event, w, l);
    if (event && event == tray->explorer_restart) {
        tray->show_icon();
        return 0;
    }
    switch (event) {
    case tray_event:
        if (LOWORD(l) == WM_CONTEXTMENU || LOWORD(l) == WM_RBUTTONUP) {
            tray->menu();
        } else if (LOWORD(l) == NIN_SELECT || LOWORD(l) == NIN_KEYSELECT || LOWORD(l) == WM_LBUTTONDBLCLK) {
            PostMessageW(window, tray_command, 1, 0);
        }
        return 0;
    case tray_command:
        tray->invoke(static_cast<UINT>(w));
        return 0;
    case WM_HOTKEY:
        if (w >= hotkey_id && w < hotkey_id + tool_names.size())
            tray->invoke(static_cast<UINT>(w - hotkey_id + 1));
        return 0;
    case WM_CLOSE:
        tray->invoke(quit_command);
        return 0;
    case WM_DESTROY: {
        auto data = tray->notification();
        Shell_NotifyIconW(NIM_DELETE, &data);
        unregister_shortcuts(window);
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(window, event, w, l);
}

int run(HINSTANCE instance) {
    Tray tray{instance};
    tray.icon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_PASTEPIN));
    WNDCLASSW klass{};
    klass.hInstance = instance;
    klass.lpfnWndProc = handle_tray;
    klass.lpszClassName = tray_class;
    klass.hIcon = tray.icon;
    if (!RegisterClassW(&klass)) throw std::runtime_error("无法注册 Pastepin 窗口。");

    auto window = CreateWindowExW(WS_EX_TOOLWINDOW, tray_class, L"Pastepin", WS_POPUP,
                                   0, 0, 0, 0, nullptr, nullptr, instance, &tray);
    if (!window) throw std::runtime_error("无法启动 Pastepin。");
    if (!tray.show_icon()) {
        DestroyWindow(window);
        throw std::runtime_error("无法添加系统托盘图标。桌面启动后请重试。");
    }
    auto conflicts = register_shortcuts(window, tray.shortcuts);
    if (!conflicts.empty()) tray.notify(L"部分快捷键被占用。可在托盘菜单中修改。\n" + conflicts);
    MSG message{};
    BOOL status;
    while ((status = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return status == -1 ? 1 : static_cast<int>(message.wParam);
}
} // namespace
} // namespace pastepin

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\Pastepin.Tray");
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        MessageBoxW(nullptr, L"已有 Pastepin 在运行。若要切换版本，请先在系统托盘退出当前实例，再双击本文件。",
                    L"Pastepin " PASTEPIN_VERSION_WIDE, MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);
    HRESULT com = OleInitialize(nullptr);
    int result = 1;
    try {
        if (FAILED(com)) throw std::runtime_error("无法初始化 Windows 剪贴板和媒体组件。");
        result = pastepin::run(instance);
    } catch (const std::exception& error) {
        MessageBoxW(nullptr, pastepin::display_error(error.what()).c_str(), L"Pastepin", MB_OK | MB_ICONERROR);
    }
    if (SUCCEEDED(com)) OleUninitialize();
    CloseHandle(mutex);
    return result;
}
