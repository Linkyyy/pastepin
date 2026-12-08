#include "desktop_ui.hpp"
#include "pastepin.hpp"
#include "resource.h"
#include "settings.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <windowsx.h>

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

struct TrayMenuStyle {
    ui::Colors colors = ui::colors();
    UINT dpi = 96;
    HFONT label = nullptr;
    HFONT key = nullptr;
    HFONT title = nullptr;
    HBRUSH background = CreateSolidBrush(colors.surface);
    int width = 0;

    explicit TrayMenuStyle(POINT anchor) {
        UINT vertical = 96;
        if (FAILED(GetDpiForMonitor(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI,
                                   &dpi, &vertical))) dpi = 96;
        label = ui::make_font(14, dpi);
        key = ui::make_font(12, dpi, FW_MEDIUM);
        title = ui::make_font(17, dpi, FW_SEMIBOLD);
        width = ui::px(264, dpi);
    }

    ~TrayMenuStyle() {
        if (label) DeleteObject(label);
        if (key) DeleteObject(key);
        if (title) DeleteObject(title);
        if (background) DeleteObject(background);
    }
};

struct TrayMenuRow {
    const TrayMenuStyle* style;
    ui::Glyph glyph;
    const wchar_t* label;
    std::vector<std::wstring> keys;
    HICON brand = nullptr;
};

void add_menu_row(HMENU menu, UINT command, const TrayMenuRow& row) {
    MENUITEMINFOW item{};
    item.cbSize = sizeof(item);
    item.fMask = MIIM_FTYPE | MIIM_STRING | MIIM_DATA | MIIM_ID | MIIM_STATE;
    item.fType = MFT_OWNERDRAW;
    if (!command) item.fState = MFS_DISABLED;
    item.wID = command;
    item.dwTypeData = const_cast<wchar_t*>(row.label ? row.label : L"");
    item.dwItemData = reinterpret_cast<ULONG_PTR>(&row);
    InsertMenuItemW(menu, GetMenuItemCount(menu), TRUE, &item);
}

bool measure_menu_row(MEASUREITEMSTRUCT* measure) {
    if (!measure || measure->CtlType != ODT_MENU || !measure->itemData) return false;
    const auto& row = *reinterpret_cast<const TrayMenuRow*>(measure->itemData);
    measure->itemWidth = row.style->width;
    measure->itemHeight = ui::px(!row.label ? 8 : row.brand ? 47 : 34, row.style->dpi);
    return true;
}

bool draw_menu_row(const DRAWITEMSTRUCT* item) {
    if (!item || item->CtlType != ODT_MENU || !item->itemData) return false;
    const auto& row = *reinterpret_cast<const TrayMenuRow*>(item->itemData);
    const auto& style = *row.style;
    const auto px = [&](int value) { return ui::px(value, style.dpi); };
    const auto bounds = item->rcItem;
    const bool selected = (item->itemState & ODS_SELECTED) != 0;
    const auto dc = item->hDC;
    const int state = SaveDC(dc);
    ui::fill(dc, bounds, style.colors.surface);
    if (row.brand) {
        const RECT band{bounds.left + px(5), bounds.top + px(4), bounds.right - px(5), bounds.bottom - px(4)};
        ui::rounded(dc, band, px(10), style.colors.page, style.colors.page);
        const int side = px(25);
        DrawIconEx(dc, band.left + px(10), (band.top + band.bottom - side) / 2, row.brand, side, side, 0, nullptr,
                   DI_NORMAL);
        if (style.title) SelectObject(dc, style.title);
        ui::text(dc, {band.left + px(45), band.top, band.right - px(10), band.bottom}, row.label,
                 style.colors.ink, DT_LEFT);
        if (state) RestoreDC(dc, state);
        return true;
    }
    if (!row.label) {
        const int y = (bounds.top + bounds.bottom) / 2;
        ui::fill(dc, {bounds.left + px(13), y, bounds.right - px(13), y + 1}, style.colors.border);
        if (state) RestoreDC(dc, state);
        return true;
    }
    if (selected) {
        ui::rounded(dc, {bounds.left + px(5), bounds.top + px(1), bounds.right - px(5), bounds.bottom - px(1)},
                    px(10), style.colors.hover, style.colors.hover);
    }

    const RECT tile{bounds.left + px(12), bounds.top + px(5), bounds.left + px(36), bounds.bottom - px(5)};
    ui::rounded(dc, tile, px(8), style.colors.tile, style.colors.tile);
    ui::draw_glyph(dc, row.glyph, tile, style.dpi,
        row.glyph == ui::Glyph::Exit ? style.colors.error : style.colors.active_ink);
    auto text_right = bounds.right - px(14);
    if (!row.keys.empty()) {
        if (style.key) SelectObject(dc, style.key);
        const auto key_left = std::max(bounds.left + px(132), text_right - ui::keycaps_width(dc, row.keys, style.dpi));
        ui::draw_keycaps(dc, {key_left, bounds.top + px(7), text_right, bounds.bottom - px(7)},
                         row.keys, style.dpi, style.colors);
        text_right = key_left - px(8);
    }
    if (style.label) SelectObject(dc, style.label);
    ui::text(dc, {bounds.left + px(46), bounds.top, text_right, bounds.bottom}, row.label,
             row.glyph == ui::Glyph::Exit ? style.colors.error : selected ? style.colors.active_ink : style.colors.ink,
             DT_LEFT);
    if (state) RestoreDC(dc, state);
    return true;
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

    void menu(POINT point) const {
        HMENU popup = CreatePopupMenu();
        if (!popup) return;
        TrayMenuStyle style(point);
        MENUINFO info{};
        info.cbSize = sizeof(info);
        info.fMask = MIM_BACKGROUND;
        info.hbrBack = style.background;
        if (info.hbrBack) SetMenuInfo(popup, &info);
        std::array<TrayMenuRow, tool_names.size()> rows{};
        const TrayMenuRow header{&style, ui::Glyph::Region, L"Pastepin", {}, icon};
        const TrayMenuRow divider{&style, ui::Glyph::Region, nullptr, {}};
        const HDC measure = GetDC(window);
        const auto previous = measure && style.key ? SelectObject(measure, style.key) : nullptr;
        for (std::size_t i = 0; i < tool_names.size(); ++i) {
            rows[i] = {&style, ui::tool_glyphs[i], tool_names[i], shortcut_keys(shortcuts[i])};
            if (measure) style.width = std::max(style.width,
                ui::px(153, style.dpi) + ui::keycaps_width(measure, rows[i].keys, style.dpi));
        }
        if (measure) {
            if (previous) SelectObject(measure, previous);
            ReleaseDC(window, measure);
        }
        if (icon) add_menu_row(popup, 0, header);
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (i == 3 || i == 5) add_menu_row(popup, 0, divider);
            add_menu_row(popup, static_cast<UINT>(i + 1), rows[i]);
        }
        const TrayMenuRow settings{&style, ui::Glyph::Keyboard, L"快捷键设置…", {}};
        const TrayMenuRow quit{&style, ui::Glyph::Exit, L"退出 Pastepin", {}};
        add_menu_row(popup, 0, divider);
        add_menu_row(popup, settings_command, settings);
        add_menu_row(popup, quit_command, quit);
        SetMenuDefaultItem(popup, 1, FALSE);

        SetForegroundWindow(window);
        UINT chosen = TrackPopupMenu(popup, TPM_RIGHTBUTTON | TPM_RETURNCMD,
                                     point.x, point.y, 0, window, nullptr);
        DestroyMenu(popup);
        PostMessageW(window, WM_NULL, 0, 0);
        if (chosen) PostMessageW(window, tray_command, chosen, 0);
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
        Shortcuts suspended{};
        if (command >= 1 && command <= tool_names.size()) {
            // Let the capture overlay and its text fields receive ordinary keystrokes.
            for (std::size_t i = 0; i < shortcuts.size(); ++i) {
                const auto shortcut = shortcuts[i];
                if (shortcut.key && !(shortcut.modifiers & (MOD_CONTROL | MOD_ALT | MOD_WIN)) &&
                    UnregisterHotKey(window, hotkey_id + static_cast<int>(i))) suspended[i] = shortcut;
            }
        }
        try {
            DwmFlush();
            switch (command) {
            case 1:
            case 5:
            case 6: {
                auto bounds = desktop_bounds();
                auto entry = command == 5 ? EditorEntry::Scroll :
                    command == 6 ? EditorEntry::Record : EditorEntry::Screenshot;
                edit_selection(instance, capture_rect(bounds), bounds, false, entry);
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
                    edit_selection(instance, std::move(image), area, true);
                }
                break;
            case 3: {
                auto area = display_at_cursor();
                edit_selection(instance, capture_rect(area), area, true);
                break;
            }
            case 4:
                pick_color(instance);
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
        const auto conflicts = register_shortcuts(window, suspended);
        if (!conflicts.empty()) notify(L"部分快捷键被占用。可在托盘菜单中修改。\n" + conflicts);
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
            POINT point{GET_X_LPARAM(w), GET_Y_LPARAM(w)};
            if (LOWORD(l) == WM_RBUTTONUP || (point.x == -1 && point.y == -1)) GetCursorPos(&point);
            tray->menu(point);
        } else if (LOWORD(l) == NIN_SELECT || LOWORD(l) == NIN_KEYSELECT || LOWORD(l) == WM_LBUTTONDBLCLK) {
            PostMessageW(window, tray_command, 1, 0);
        }
        return 0;
    case WM_MEASUREITEM:
        if (measure_menu_row(reinterpret_cast<MEASUREITEMSTRUCT*>(l))) return TRUE;
        break;
    case WM_DRAWITEM:
        if (draw_menu_row(reinterpret_cast<const DRAWITEMSTRUCT*>(l))) return TRUE;
        break;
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
