#pragma once

#include "settings.hpp"

namespace pastepin {

inline constexpr UINT settings_command = 20;
inline constexpr UINT quit_command = 21;

UINT show_tray_menu(HINSTANCE instance, HWND owner, POINT anchor, const Shortcuts& shortcuts, HWND& opened);

} // namespace pastepin
