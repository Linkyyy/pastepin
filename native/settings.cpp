#include "settings.hpp"
#include "desktop_ui.hpp"
#include "legacy_keys.hpp"
#include "resource.h"

#include <commctrl.h>
#include <shlobj.h>
#include <windowsx.h>

#include <charconv>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string_view>

namespace pastepin {
namespace {

constexpr wchar_t section[] = L"Shortcuts";
constexpr const char* legacy_names[] = {
    "Region", "Window", "Display", "Color", "Scroll", "RecordRegion", "RecordWindow", "RecordDisplay"
};

std::filesystem::path preference_path() {
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) return {};
    std::filesystem::path folder(local);
    CoTaskMemFree(local);
    return folder / L"Pastepin" / L"shortcuts.ini";
}

bool modifier_key(UINT key) {
    return key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU ||
        (key >= VK_LSHIFT && key <= VK_RMENU) || key == VK_LWIN || key == VK_RWIN;
}

bool permitted(Shortcut shortcut) {
    constexpr UINT supported = MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN;
    return !shortcut.key || (shortcut.key <= 0xfe && shortcut.key != VK_F12 &&
            !modifier_key(shortcut.key) && !(shortcut.modifiers & ~supported));
}

std::string_view property(std::string_view json, std::string_view name) {
    const auto quoted = "\"" + std::string(name) + "\"";
    auto field = json.find(quoted);
    if (field == std::string_view::npos) return {};
    auto colon = json.find(':', field + quoted.size());
    if (colon == std::string_view::npos) return {};
    auto start = json.find_first_not_of(" \r\n\t", colon + 1);
    return start == std::string_view::npos ? std::string_view{} : json.substr(start);
}

UINT number(std::string_view text) {
    UINT value = 0;
    if (!text.empty()) std::from_chars(text.data(), text.data() + text.size(), value);
    return value;
}

Shortcuts migrate_legacy(const std::filesystem::path& path, Shortcuts defaults) {
    auto legacy = path.parent_path() / L"shortcuts.json";
    std::error_code error;
    if (std::filesystem::file_size(legacy, error) > 16384 || error) return defaults;
    std::ifstream stream(legacy, std::ios::binary);
    std::string json{std::istreambuf_iterator<char>(stream), {}};
    for (std::size_t i = 0; i < defaults.size(); ++i) {
        auto value = property(json, legacy_names[i]);
        if (value.starts_with("null")) defaults[i] = {};
        if (!value.starts_with('{') || value.find('}') == std::string_view::npos) continue;
        auto record = value.substr(0, value.find('}'));
        UINT key = number(property(record, "Key"));
        if (key >= legacy_virtual_keys.size() || !legacy_virtual_keys[key]) continue;
        Shortcut converted{number(property(record, "Modifiers")), legacy_virtual_keys[key]};
        if (permitted(converted)) defaults[i] = converted;
    }
    return defaults;
}

bool save_shortcuts(const Shortcuts& shortcuts) {
    auto path = preference_path();
    if (path.empty()) return false;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) return false;
    auto temporary = path;
    temporary += L".tmp";
    std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
    stream << "[Shortcuts]\r\n";
    for (std::size_t i = 0; i < shortcuts.size(); ++i)
        stream << i << '=' << ((shortcuts[i].modifiers << 8) | shortcuts[i].key) << "\r\n";
    stream.close();
    bool saved = stream.good() && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!saved) DeleteFileW(temporary.c_str());
    return saved;
}

UINT held_modifiers() {
    UINT result = 0;
    if (GetKeyState(VK_SHIFT) < 0) result |= MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) < 0) result |= MOD_CONTROL;
    if (GetKeyState(VK_MENU) < 0) result |= MOD_ALT;
    if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) result |= MOD_WIN;
    return result;
}

struct Dialog {
    HWND owner;
    Shortcuts candidate;
    ui::Colors colors = ui::colors();
    ui::FloatingFrame frame{};
    HBRUSH background = CreateSolidBrush(colors.surface);
    HFONT title = nullptr;

    ~Dialog() {
        if (title) DeleteObject(title);
        if (background) DeleteObject(background);
    }
};

void update_binding(HWND input, std::size_t index, Shortcut binding) {
    const auto label = std::wstring(tool_names[index]) + L"  " + shortcut_label(binding);
    SetWindowTextW(input, label.c_str());
    InvalidateRect(input, nullptr, FALSE);
}

LRESULT CALLBACK read_shortcut(HWND input, UINT message, WPARAM w, LPARAM l,
                               UINT_PTR index, DWORD_PTR data) {
    auto& value = reinterpret_cast<Dialog*>(data)->candidate[index];
    if (message == WM_GETDLGCODE) {
        if (l) {
            auto& event = *reinterpret_cast<MSG*>(l);
            bool navigation = w == VK_TAB || w == VK_ESCAPE || w == VK_RETURN;
            if ((event.message == WM_KEYDOWN || event.message == WM_SYSKEYDOWN) &&
                (!navigation || (held_modifiers() & (MOD_CONTROL | MOD_ALT | MOD_WIN))))
                return DLGC_WANTMESSAGE;
        }
        return 0;
    }
    const bool print_screen = w == VK_SNAPSHOT && (message == WM_KEYUP || message == WM_SYSKEYUP);
    if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN || print_screen) {
        UINT key = static_cast<UINT>(w);
        UINT mods = held_modifiers();
        if (!mods && (key == VK_BACK || key == VK_DELETE)) {
            value = {};
        } else if (modifier_key(key)) {
            return 0;
        } else {
            Shortcut proposed{mods, key};
            if (!permitted(proposed)) {
                SetDlgItemTextW(GetParent(input), IDC_SHORTCUT_STATUS, L"Windows 保留了这个按键。");
                return 0;
            }
            value = proposed;
        }
        SetDlgItemTextW(GetParent(input), IDC_SHORTCUT_STATUS, L"");
        update_binding(input, index, value);
        return 0;
    }
    if (message == BM_SETSTYLE)
        return DefSubclassProc(input, message, (w & ~BS_TYPEMASK) | BS_OWNERDRAW, l);
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS) InvalidateRect(input, nullptr, FALSE);
    if (message == WM_CHAR || message == WM_SYSCHAR) return 0;
    if (message == WM_NCDESTROY) RemoveWindowSubclass(input, read_shortcut, index);
    return DefSubclassProc(input, message, w, l);
}

LRESULT CALLBACK shortcut_action(HWND button, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    if (message == WM_GETDLGCODE)
        return DLGC_BUTTON | (id == IDOK ? DLGC_DEFPUSHBUTTON : DLGC_UNDEFPUSHBUTTON);
    if (message == BM_SETSTYLE)
        return DefSubclassProc(button, message, (w & ~BS_TYPEMASK) | BS_OWNERDRAW, l);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(button, shortcut_action, id);
    return DefSubclassProc(button, message, w, l);
}

void set_title_font(HWND window, Dialog& state, UINT dpi) {
    auto font = ui::make_font(20, dpi, FW_SEMIBOLD);
    if (!font) return;
    SendDlgItemMessageW(window, IDC_SHORTCUT_TITLE, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (state.title) DeleteObject(state.title);
    state.title = font;
}

void paint_action(const DRAWITEMSTRUCT& item, const ui::Colors& colors) {
    const auto dpi = GetDpiForWindow(item.hwndItem);
    const auto px = [&](int size) { return ui::px(size, dpi); };
    const auto bounds = item.rcItem;
    const auto dc = item.hDC;
    const int saved = SaveDC(dc);
    const bool primary = item.CtlID == IDOK;
    const bool close = item.CtlID == IDC_SHORTCUT_CLOSE;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const auto face = primary ? colors.active : pressed ? colors.hover : colors.surface;
    const auto ink = primary ? colors.active_ink : colors.ink;
    ui::fill(dc, bounds, colors.surface);
    ui::rounded(dc, bounds, px(13), face, close || primary ? face : colors.separator);
    const RECT glyph = close ? bounds : RECT{bounds.left + px(11), bounds.top, bounds.left + px(31), bounds.bottom};
    ui::draw_glyph(dc, primary ? ui::Glyph::Check : ui::Glyph::Close, glyph, dpi, ink);
    if (!close) {
        if (auto font = SendMessageW(item.hwndItem, WM_GETFONT, 0, 0)) SelectObject(dc, reinterpret_cast<HFONT>(font));
        ui::text(dc, {glyph.right, bounds.top, bounds.right - px(10), bounds.bottom},
                 primary ? L"保存" : L"取消", ink, DT_CENTER);
    }
    if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT)) {
        const RECT focus{bounds.left + 3, bounds.top + 3, bounds.right - 3, bounds.bottom - 3};
        DrawFocusRect(dc, &focus);
    }
    if (saved) RestoreDC(dc, saved);
}

void paint_binding(const DRAWITEMSTRUCT& item, Shortcut binding, const ui::Colors& colors) {
    const auto dpi = GetDpiForWindow(item.hwndItem);
    const auto px = [&](int size) { return ui::px(size, dpi); };
    const auto dc = item.hDC;
    const int saved = SaveDC(dc);
    const bool focused = GetFocus() == item.hwndItem;
    const auto bounds = item.rcItem;
    ui::fill(dc, bounds, colors.surface);
    const RECT field{bounds.left, bounds.top + px(3), bounds.right, bounds.bottom - px(3)};
    ui::rounded(dc, field, px(12), focused ? colors.active : colors.surface,
                focused ? colors.accent : colors.separator);
    if (auto font = SendMessageW(item.hwndItem, WM_GETFONT, 0, 0)) SelectObject(dc, reinterpret_cast<HFONT>(font));
    if (binding.key) {
        ui::draw_keycaps(dc, {field.left + px(7), field.top + px(3), field.right - px(7), field.bottom - px(3)},
                         shortcut_keys(binding), dpi, colors);
    } else {
        ui::text(dc, {field.left + px(9), field.top, field.right - px(7), field.bottom}, L"未设置", colors.muted, DT_LEFT);
    }
    if (saved) RestoreDC(dc, saved);
}

void paint_dialog(HWND window, const ui::Colors& colors) {
    PAINTSTRUCT paint{};
    const auto dc = BeginPaint(window, &paint);
    const auto dpi = GetDpiForWindow(window);
    const auto units = [&](RECT bounds) {
        MapDialogRect(window, &bounds);
        return bounds;
    };
    RECT client{};
    GetClientRect(window, &client);
    ui::fill(dc, client, colors.surface);
    ui::draw_glyph(dc, ui::Glyph::Keyboard, units({15, 12, 30, 30}), dpi, colors.ink);
    for (const auto y : {52, 160, 228}) {
        auto rule = units({16, y, 294, y});
        rule.bottom = rule.top + 1;
        ui::fill(dc, rule, colors.separator);
    }
    const RECT area = units({16, 0, 30, 0});
    for (std::size_t i = 0; i < tool_names.size(); ++i) {
        RECT row{};
        const auto key = GetDlgItem(window, IDC_SHORTCUT_FIRST + static_cast<int>(i));
        if (!GetWindowRect(key, &row)) continue;
        MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&row), 2);
        ui::draw_glyph(dc, ui::tool_glyphs[i], {area.left, row.top, area.right, row.bottom}, dpi, colors.ink);
    }
    EndPaint(window, &paint);
}

INT_PTR CALLBACK edit_dialog(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_INITDIALOG) {
        auto* state = reinterpret_cast<Dialog*>(l);
        SetWindowLongPtrW(window, DWLP_USER, l);
        SetWindowTextW(window, L"Pastepin 快捷键");
        set_title_font(window, *state, GetDpiForWindow(window));
        for (std::size_t i = 0; i < state->candidate.size(); ++i) {
            auto input = GetDlgItem(window, IDC_SHORTCUT_FIRST + static_cast<int>(i));
            update_binding(input, i, state->candidate[i]);
            SetWindowSubclass(input, read_shortcut, i, reinterpret_cast<DWORD_PTR>(state));
        }
        for (const auto id : {IDOK, IDCANCEL, IDC_SHORTCUT_CLOSE})
            SetWindowSubclass(GetDlgItem(window, id), shortcut_action, id, 0);
        SendMessageW(window, DM_SETDEFID, IDOK, 0);
        return TRUE;
    }
    auto* state = reinterpret_cast<Dialog*>(GetWindowLongPtrW(window, DWLP_USER));
    if (!state) return FALSE;
    if (message == WM_WINDOWPOSCHANGED) {
        state->frame.sync(window, GetDpiForWindow(window));
    }
    if (message == WM_DESTROY) state->frame.close();
    if (message == WM_NCHITTEST) {
        POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(window, &point);
        RECT heading{0, 0, 273, 32};
        MapDialogRect(window, &heading);
        if (PtInRect(&heading, point)) {
            SetWindowLongPtrW(window, DWLP_MSGRESULT, HTCAPTION);
            return TRUE;
        }
    }
    if (message == WM_CTLCOLORDLG || message == WM_CTLCOLORSTATIC) {
        const auto dc = reinterpret_cast<HDC>(w);
        const auto id = GetDlgCtrlID(reinterpret_cast<HWND>(l));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, id == IDC_SHORTCUT_HINT ? state->colors.muted :
                        id == IDC_SHORTCUT_STATUS ? state->colors.error : state->colors.ink);
        return reinterpret_cast<INT_PTR>(state->background);
    }
    if (message == WM_PAINT) {
        paint_dialog(window, state->colors);
        return TRUE;
    }
    if (message == WM_DRAWITEM && w >= IDC_SHORTCUT_FIRST && w < IDC_SHORTCUT_FIRST + state->candidate.size()) {
        paint_binding(*reinterpret_cast<DRAWITEMSTRUCT*>(l), state->candidate[w - IDC_SHORTCUT_FIRST], state->colors);
        return TRUE;
    }
    if (message == WM_DRAWITEM && (w == IDOK || w == IDCANCEL || w == IDC_SHORTCUT_CLOSE)) {
        paint_action(*reinterpret_cast<DRAWITEMSTRUCT*>(l), state->colors);
        return TRUE;
    }
    if (message == WM_DPICHANGED) set_title_font(window, *state, LOWORD(w));
    if (message == WM_CLOSE || (message == WM_COMMAND && (LOWORD(w) == IDCANCEL || LOWORD(w) == IDC_SHORTCUT_CLOSE))) {
        EndDialog(window, IDCANCEL);
        return TRUE;
    }
    if (message == WM_COMMAND && LOWORD(w) == IDOK) {
        auto conflicts = register_shortcuts(state->owner, state->candidate);
        if (conflicts.empty() && save_shortcuts(state->candidate)) {
            EndDialog(window, IDOK);
        } else {
            unregister_shortcuts(state->owner);
            auto error = conflicts.empty() ? L"无法保存快捷键设置。" : L"以下快捷键已被占用。\n\n" + conflicts;
            SetDlgItemTextW(window, IDC_SHORTCUT_STATUS,
                conflicts.empty() ? L"无法写入设置，请重试。" : L"请更换被占用的快捷键。");
            MessageBoxW(window, error.c_str(), L"Pastepin", MB_OK | MB_ICONWARNING);
        }
        return TRUE;
    }
    return FALSE;
}

} // namespace

Shortcuts load_shortcuts() {
    Shortcuts result{};
    for (std::size_t i = 0; i < result.size(); ++i)
        result[i] = {MOD_CONTROL | MOD_SHIFT, static_cast<UINT>(VK_F1 + i)};
    auto path = preference_path();
    if (path.empty()) return result;
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return migrate_legacy(path, result);
    for (std::size_t i = 0; i < result.size(); ++i) {
        UINT packed = GetPrivateProfileIntW(section, std::to_wstring(i).c_str(),
            (result[i].modifiers << 8) | result[i].key, path.c_str());
        Shortcut saved{packed >> 8, packed & 0xff};
        if (permitted(saved)) result[i] = saved;
    }
    return result;
}

static std::wstring key_name(UINT key_code) {
    if (key_code >= VK_F1 && key_code <= VK_F24)
        return L"F" + std::to_wstring(key_code - VK_F1 + 1);
    if ((key_code >= 'A' && key_code <= 'Z') || (key_code >= '0' && key_code <= '9'))
        return std::wstring(1, static_cast<wchar_t>(key_code));
    wchar_t key[64]{};
    UINT scan = MapVirtualKeyW(key_code, MAPVK_VK_TO_VSC_EX);
    LONG param = static_cast<LONG>((scan & 0xff) << 16);
    if (scan & 0xff00) param |= 1 << 24;
    if (GetKeyNameTextW(param, key, static_cast<int>(std::size(key)))) return key;
    return L"VK " + std::to_wstring(key_code);
}

std::vector<std::wstring> shortcut_keys(Shortcut shortcut) {
    if (!shortcut.key) return {};
    std::vector<std::wstring> keys;
    if (shortcut.modifiers & MOD_CONTROL) keys.emplace_back(L"Ctrl");
    if (shortcut.modifiers & MOD_ALT) keys.emplace_back(L"Alt");
    if (shortcut.modifiers & MOD_SHIFT) keys.emplace_back(L"Shift");
    if (shortcut.modifiers & MOD_WIN) keys.emplace_back(L"Win");
    keys.push_back(key_name(shortcut.key));
    return keys;
}

std::wstring shortcut_label(Shortcut shortcut) {
    const auto keys = shortcut_keys(shortcut);
    if (keys.empty()) return L"未设置";
    std::wstring label;
    for (const auto& key : keys) {
        if (!label.empty()) label += L'+';
        label += key;
    }
    return label;
}

std::wstring register_shortcuts(HWND window, const Shortcuts& shortcuts) {
    std::wstring conflicts;
    for (std::size_t i = 0; i < shortcuts.size(); ++i) {
        auto shortcut = shortcuts[i];
        if (!shortcut.key) continue;
        const auto prior = shortcuts.begin() + i;
        if (std::find(shortcuts.begin(), prior, shortcut) != prior ||
            !RegisterHotKey(window, hotkey_id + static_cast<int>(i), shortcut.modifiers | MOD_NOREPEAT, shortcut.key))
            conflicts += tool_names[i] + std::wstring(L"  ") + shortcut_label(shortcut) + L"\n";
    }
    return conflicts;
}

void unregister_shortcuts(HWND window) {
    for (std::size_t i = 0; i < tool_names.size(); ++i)
        UnregisterHotKey(window, hotkey_id + static_cast<int>(i));
}

void configure_shortcuts(HINSTANCE instance, HWND owner, Shortcuts& shortcuts) {
    unregister_shortcuts(owner);
    Dialog state{owner, shortcuts};
    if (DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_SHORTCUTS), owner,
                        edit_dialog, reinterpret_cast<LPARAM>(&state)) == IDOK) {
        shortcuts = state.candidate;
    } else {
        register_shortcuts(owner, shortcuts);
    }
}

} // namespace pastepin
