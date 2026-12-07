#include "settings.hpp"
#include "legacy_keys.hpp"
#include "resource.h"

#include <commctrl.h>
#include <shlobj.h>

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

bool permitted(Shortcut shortcut) {
    constexpr UINT supported = MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN;
    return !shortcut.key || (shortcut.key <= 0xfe && shortcut.key != VK_F12 &&
            (shortcut.modifiers & (MOD_CONTROL | MOD_ALT | MOD_WIN)) && !(shortcut.modifiers & ~supported));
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
};

LRESULT CALLBACK read_shortcut(HWND input, UINT message, WPARAM w, LPARAM l,
                               UINT_PTR index, DWORD_PTR data) {
    auto& value = reinterpret_cast<Dialog*>(data)->candidate[index];
    if (message == WM_GETDLGCODE && l) {
        auto& event = *reinterpret_cast<MSG*>(l);
        LRESULT normal = DefSubclassProc(input, message, w, l);
        bool dialog_key = w == VK_TAB || w == VK_ESCAPE || w == VK_RETURN;
        if ((event.message == WM_KEYDOWN || event.message == WM_SYSKEYDOWN) &&
            (!dialog_key || (held_modifiers() & (MOD_CONTROL | MOD_ALT | MOD_WIN))))
            return normal | DLGC_WANTMESSAGE;
        return normal;
    }
    if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) {
        UINT key = static_cast<UINT>(w);
        UINT mods = held_modifiers();
        if (!mods && (key == VK_BACK || key == VK_DELETE)) {
            value = {};
        } else if (key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU || key == VK_LWIN || key == VK_RWIN) {
            return 0;
        } else {
            Shortcut proposed{mods, key};
            if (!permitted(proposed)) return 0;
            value = proposed;
        }
        SetWindowTextW(input, shortcut_label(value).c_str());
        return 0;
    }
    if (message == WM_CHAR || message == WM_SYSCHAR) return 0;
    if (message == WM_NCDESTROY) RemoveWindowSubclass(input, read_shortcut, index);
    return DefSubclassProc(input, message, w, l);
}

INT_PTR CALLBACK edit_dialog(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_INITDIALOG) {
        auto* state = reinterpret_cast<Dialog*>(l);
        SetWindowLongPtrW(window, DWLP_USER, l);
        for (std::size_t i = 0; i < state->candidate.size(); ++i) {
            auto input = GetDlgItem(window, IDC_SHORTCUT_FIRST + static_cast<int>(i));
            SetWindowTextW(input, shortcut_label(state->candidate[i]).c_str());
            SetWindowSubclass(input, read_shortcut, i, reinterpret_cast<DWORD_PTR>(state));
        }
        return TRUE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(w) == IDCANCEL)) {
        EndDialog(window, IDCANCEL);
        return TRUE;
    }
    if (message == WM_COMMAND && LOWORD(w) == IDOK) {
        auto* state = reinterpret_cast<Dialog*>(GetWindowLongPtrW(window, DWLP_USER));
        auto conflicts = register_shortcuts(state->owner, state->candidate);
        if (conflicts.empty() && save_shortcuts(state->candidate)) {
            EndDialog(window, IDOK);
        } else {
            unregister_shortcuts(state->owner);
            auto error = conflicts.empty() ? L"无法保存快捷键设置。" : L"以下快捷键已被占用。\n\n" + conflicts;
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

std::wstring shortcut_label(Shortcut shortcut) {
    if (!shortcut.key) return L"未设置";
    std::wstring text;
    if (shortcut.modifiers & MOD_CONTROL) text += L"Ctrl+";
    if (shortcut.modifiers & MOD_ALT) text += L"Alt+";
    if (shortcut.modifiers & MOD_SHIFT) text += L"Shift+";
    if (shortcut.modifiers & MOD_WIN) text += L"Win+";
    if (shortcut.key >= VK_F1 && shortcut.key <= VK_F24)
        return text + L"F" + std::to_wstring(shortcut.key - VK_F1 + 1);
    if ((shortcut.key >= 'A' && shortcut.key <= 'Z') || (shortcut.key >= '0' && shortcut.key <= '9'))
        return text + static_cast<wchar_t>(shortcut.key);
    wchar_t key[64]{};
    UINT scan = MapVirtualKeyW(shortcut.key, MAPVK_VK_TO_VSC_EX);
    LONG param = static_cast<LONG>((scan & 0xff) << 16);
    if (scan & 0xff00) param |= 1 << 24;
    if (GetKeyNameTextW(param, key, static_cast<int>(std::size(key)))) return text + key;
    return text + L"VK " + std::to_wstring(shortcut.key);
}

std::wstring register_shortcuts(HWND window, const Shortcuts& shortcuts) {
    std::wstring conflicts;
    for (std::size_t i = 0; i < shortcuts.size(); ++i) {
        auto shortcut = shortcuts[i];
        if (!shortcut.key) continue;
        if (!RegisterHotKey(window, hotkey_id + static_cast<int>(i), shortcut.modifiers | MOD_NOREPEAT, shortcut.key))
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
