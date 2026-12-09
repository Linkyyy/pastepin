#include "tray_menu.hpp"

#include "desktop_ui.hpp"
#include "resource.h"

#include <commctrl.h>
#include <shellscalingapi.h>

namespace pastepin {
namespace {

constexpr int first_button = 400;
constexpr int row_count = static_cast<int>(tool_names.size()) + 2;

struct Row {
    UINT command = 0;
    ui::Glyph glyph = ui::Glyph::Region;
    const wchar_t* label = nullptr;
    std::wstring shortcut;
    HWND button = nullptr;
};

struct Menu {
    POINT anchor;
    const Shortcuts& shortcuts;
    HWND& opened;
    ui::Colors colors = ui::colors();
    ui::FloatingFrame frame{};
    std::array<Row, row_count> rows{};
    std::array<int, 2> dividers{};
    UINT dpi = 96;
    HFONT label = nullptr;
    HFONT keys = nullptr;
    HBRUSH paper = CreateSolidBrush(colors.surface);
    HWND hover = nullptr;
    bool keyboard = false;
    bool active = false;

    ~Menu() {
        if (label) DeleteObject(label);
        if (keys) DeleteObject(keys);
        if (paper) DeleteObject(paper);
    }

    void set_hover(HWND next) {
        if (hover == next) return;
        if (hover) InvalidateRect(hover, nullptr, FALSE);
        hover = next;
        if (hover) InvalidateRect(hover, nullptr, FALSE);
    }
};

LRESULT CALLBACK row_proc(HWND button, UINT message, WPARAM w, LPARAM l, UINT_PTR index, DWORD_PTR context) {
    auto& menu = *reinterpret_cast<Menu*>(context);
    const HWND panel = GetParent(button);
    if (message == WM_GETDLGCODE) {
        const auto* key = reinterpret_cast<const MSG*>(l);
        if (key && key->message == WM_KEYDOWN) {
            if (w == VK_TAB) {
                menu.keyboard = true;
                menu.set_hover(nullptr);
            }
            if (w == VK_RETURN || w == VK_HOME || w == VK_END || w == VK_UP || w == VK_DOWN)
                return DLGC_BUTTON | DLGC_WANTMESSAGE;
        }
        return DLGC_BUTTON;
    }
    if (message == BM_SETSTYLE)
        return DefSubclassProc(button, message, (w & ~BS_TYPEMASK) | BS_OWNERDRAW, l);

    if (message == WM_MOUSEMOVE) {
        if (menu.keyboard) {
            menu.keyboard = false;
            if (const auto focus = GetFocus()) InvalidateRect(focus, nullptr, FALSE);
        }
        if (menu.hover != button) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, button, 0};
            TrackMouseEvent(&track);
            menu.set_hover(button);
        }
    } else if (message == WM_MOUSELEAVE && menu.hover == button) {
        menu.set_hover(nullptr);
    } else if (message == WM_SETFOCUS || message == WM_KILLFOCUS) {
        InvalidateRect(button, nullptr, FALSE);
    } else if (message == WM_RBUTTONUP) {
        EndDialog(panel, menu.rows[index].command);
        return 0;
    } else if (message == WM_KEYDOWN) {
        int next = static_cast<int>(index);
        switch (w) {
        case VK_RETURN: EndDialog(panel, menu.rows[index].command); return 0;
        case VK_HOME: next = 0; break;
        case VK_END: next = row_count - 1; break;
        case VK_UP: next = (next + row_count - 1) % row_count; break;
        case VK_DOWN: next = (next + 1) % row_count; break;
        default: return DefSubclassProc(button, message, w, l);
        }
        menu.keyboard = true;
        menu.set_hover(nullptr);
        SetFocus(menu.rows[next].button);
        InvalidateRect(menu.rows[next].button, nullptr, FALSE);
        return 0;
    } else if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(button, row_proc, index);
    }
    return DefSubclassProc(button, message, w, l);
}

bool place_menu(HWND panel, Menu& menu) {
    const auto monitor = MonitorFromPoint(menu.anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO screen{};
    screen.cbSize = sizeof(screen);
    if (!GetMonitorInfoW(monitor, &screen)) return false;
    const auto& work = screen.rcWork;
    UINT vertical = 96;
    if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &menu.dpi, &vertical))) menu.dpi = 96;
    constexpr int top_padding_dips = 4;
    constexpr int inset_dips = 8;
    constexpr int row_height_dips = 36;
    constexpr int divider_gap_dips = 8;
    constexpr int height_dips = top_padding_dips + inset_dips + row_count * row_height_dips + 2 * divider_gap_dips;
    const int height_available = std::max(1L, work.bottom - work.top - 12);
    menu.dpi = std::min(menu.dpi, static_cast<UINT>(std::max(1, MulDiv(height_available, 96, height_dips))));
    const auto px = [&](int n) { return ui::px(n, menu.dpi); };

    menu.label = ui::make_font(15, menu.dpi);
    menu.keys = ui::make_font(13, menu.dpi);
    for (std::size_t i = 0; i < tool_names.size(); ++i) {
        menu.rows[i] = {static_cast<UINT>(i + 1), ui::tool_glyphs[i], tool_names[i],
                        menu.shortcuts[i].key ? shortcut_label(menu.shortcuts[i]) : std::wstring{}};
    }
    menu.rows[row_count - 2] = {settings_command, ui::Glyph::Keyboard, L"快捷键设置…", {}};
    menu.rows[row_count - 1] = {quit_command, ui::Glyph::Close, L"退出 Pastepin", {}};

    int width = px(274);
    if (const auto dc = GetDC(panel)) {
        const auto previous = menu.keys ? SelectObject(dc, menu.keys) : nullptr;
        for (auto& row : menu.rows) {
            SIZE text{};
            GetTextExtentPoint32W(dc, row.shortcut.c_str(), static_cast<int>(row.shortcut.size()), &text);
            width = std::max(width, px(146) + static_cast<int>(text.cx));
        }
        if (previous) SelectObject(dc, previous);
        ReleaseDC(panel, dc);
    }
    const int margin = std::max(1, px(6));
    width = std::min(width, std::max<int>(1, work.right - work.left - 2 * margin));
    const int row_height = std::max(1, px(row_height_dips));
    const int inset = px(inset_dips);
    const int gap = px(divider_gap_dips);
    const int top_padding = px(top_padding_dips);
    const int height = top_padding + inset + row_count * row_height + 2 * gap;
    int x = menu.anchor.x;
    if (x + width > work.right - margin) x -= width;
    int y = menu.anchor.y + px(4);
    if (y + height > work.bottom - margin) y = menu.anchor.y - px(4) - height;
    const auto left = std::clamp<int>(x, work.left + margin, std::max(work.left + margin, work.right - margin - width));
    const auto top = std::clamp<int>(y, work.top + margin, std::max(work.top + margin, work.bottom - margin - height));
    SetWindowPos(panel, HWND_TOPMOST, left, top, width, height, SWP_NOACTIVATE);

    const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(panel, GWLP_HINSTANCE));
    int row_top = top_padding;
    for (std::size_t i = 0; i < menu.rows.size(); ++i) {
        if (i == 5 || i == tool_names.size()) {
            menu.dividers[i == 5 ? 0 : 1] = row_top + gap / 2;
            row_top += gap;
        }
        auto& row = menu.rows[i];
        std::wstring name = row.label;
        if (!row.shortcut.empty()) name += L"  " + row.shortcut;
        row.button = CreateWindowExW(0, L"BUTTON", name.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            inset, row_top, std::max(1, width - 2 * inset), row_height, panel,
            reinterpret_cast<HMENU>(static_cast<UINT_PTR>(first_button + i)), instance, nullptr);
        if (!row.button ||
            !SetWindowSubclass(row.button, row_proc, i, reinterpret_cast<DWORD_PTR>(&menu))) return false;
        row_top += row_height;
    }
    return true;
}

void paint_row(const Menu& menu, const DRAWITEMSTRUCT& item) {
    const auto& row = menu.rows[item.CtlID - first_button];
    const auto px = [&](int n) { return ui::px(n, menu.dpi); };
    const auto& colors = menu.colors;
    const auto dc = item.hDC;
    const int saved = SaveDC(dc);
    const auto bounds = item.rcItem;
    ui::fill(dc, bounds, colors.surface);
    const bool keyboard_focus = menu.keyboard && (item.itemState & ODS_FOCUS);
    const bool hovered = menu.hover == row.button || (item.itemState & ODS_SELECTED);
    if (hovered || keyboard_focus) {
        const auto background = keyboard_focus ? colors.active : colors.hover;
        ui::rounded(dc, {bounds.left, bounds.top + px(1), bounds.right, bounds.bottom - px(1)},
                    px(14), background, background);
    }

    const auto ink = hovered || keyboard_focus ? colors.active_ink : colors.ink;
    const RECT glyph{bounds.left + px(10), bounds.top, bounds.left + px(30), bounds.bottom};
    ui::draw_glyph(dc, row.glyph, glyph, menu.dpi, ink);
    auto label_right = bounds.right - px(12);
    if (!row.shortcut.empty()) {
        if (menu.keys) SelectObject(dc, menu.keys);
        SIZE size{};
        GetTextExtentPoint32W(dc, row.shortcut.c_str(), static_cast<int>(row.shortcut.size()), &size);
        const LONG key_left = std::max(bounds.left + px(114), label_right - size.cx);
        ui::text(dc, {key_left, bounds.top, label_right, bounds.bottom}, row.shortcut,
                 hovered || keyboard_focus ? ink : colors.muted, DT_RIGHT);
        label_right = key_left - px(9);
    }
    if (menu.label) SelectObject(dc, menu.label);
    const auto label_ink = row.command == quit_command ? colors.quit_ink.value_or(ink) : ink;
    ui::text(dc, {glyph.right + px(8), bounds.top, label_right, bounds.bottom}, row.label, label_ink, DT_LEFT);
    if (saved) RestoreDC(dc, saved);
}

INT_PTR CALLBACK menu_proc(HWND panel, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_INITDIALOG) {
        auto& menu = *reinterpret_cast<Menu*>(l);
        SetWindowLongPtrW(panel, DWLP_USER, l);
        SetWindowTextW(panel, L"Pastepin 菜单");
        menu.opened = panel;
        if (!place_menu(panel, menu)) EndDialog(panel, 0);
        return TRUE;
    }
    const auto menu = reinterpret_cast<Menu*>(GetWindowLongPtrW(panel, DWLP_USER));
    if (!menu) return FALSE;
    switch (message) {
    case WM_WINDOWPOSCHANGED:
        menu->frame.sync(panel, menu->dpi);
        return FALSE;
    case WM_CTLCOLORDLG:
        return reinterpret_cast<INT_PTR>(menu->paper);
    case WM_DRAWITEM:
        if (w >= first_button && w < first_button + row_count) {
            paint_row(*menu, *reinterpret_cast<const DRAWITEMSTRUCT*>(l));
            return TRUE;
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(panel, &paint);
        RECT bounds{};
        GetClientRect(panel, &bounds);
        ui::fill(dc, bounds, menu->colors.surface);
        const int inset = ui::px(14, menu->dpi);
        for (const auto y : menu->dividers)
            ui::fill(dc, {inset, y, bounds.right - inset, y + 1}, menu->colors.separator);
        EndPaint(panel, &paint);
        return TRUE;
    }
    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE) {
            if (menu->active && IsWindowVisible(panel)) EndDialog(panel, 0);
        } else {
            menu->active = true;
        }
        return FALSE;
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDCANCEL) {
            EndDialog(panel, 0);
            return TRUE;
        }
        if (id >= first_button && id < first_button + row_count && HIWORD(w) == BN_CLICKED) {
            EndDialog(panel, menu->rows[id - first_button].command);
            return TRUE;
        }
        break;
    }
    case WM_CLOSE:
        EndDialog(panel, 0);
        return TRUE;
    case WM_DESTROY:
        menu->frame.close();
        menu->opened = nullptr;
        return FALSE;
    }
    return FALSE;
}

} // namespace

UINT show_tray_menu(HINSTANCE instance, HWND owner, POINT anchor, const Shortcuts& shortcuts, HWND& opened) {
    Menu menu{anchor, shortcuts, opened};
    const auto result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_TRAY_MENU), owner,
                                       menu_proc, reinterpret_cast<LPARAM>(&menu));
    return result > 0 ? static_cast<UINT>(result) : 0;
}

} // namespace pastepin
