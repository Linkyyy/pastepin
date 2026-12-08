#pragma once

#include "pastepin.hpp"

#include <array>
#include <string>
#include <vector>

namespace pastepin {

inline constexpr std::array tool_names{
    L"区域截图", L"窗口截图", L"显示器截图", L"屏幕取色", L"滚动长截图",
    L"区域录制", L"窗口录制", L"显示器录制"
};
inline constexpr int hotkey_id = 100;

struct Shortcut {
    UINT modifiers = 0;
    UINT key = 0;
    bool operator==(const Shortcut&) const = default;
};
using Shortcuts = std::array<Shortcut, tool_names.size()>;

Shortcuts load_shortcuts();
std::vector<std::wstring> shortcut_keys(Shortcut shortcut);
std::wstring shortcut_label(Shortcut shortcut);
std::wstring register_shortcuts(HWND window, const Shortcuts& shortcuts);
void unregister_shortcuts(HWND window);
void configure_shortcuts(HINSTANCE instance, HWND window, Shortcuts& shortcuts);

} // namespace pastepin
