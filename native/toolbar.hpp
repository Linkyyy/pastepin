#pragma once

#include "pastepin.hpp"

#include <array>
#include <bit>

namespace pastepin {

inline bool toolbar_overlaps(HWND window, Rect region)
{
    RECT bounds{};
    if (!GetWindowRect(window, &bounds))
        return true;
    return !intersect(region, {bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top}).empty();
}

// Size a tool window in device pixels and place it near the selected region.
// If no outside space is available, move it to the nearest work area's corner.
inline bool place_outside_region(HWND window, Rect region, int width_dip, int height_dip)
{
    using GetMonitorDpi = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    HMODULE shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto get_monitor_dpi = shcore
        ? std::bit_cast<GetMonitorDpi>(GetProcAddress(shcore, "GetDpiForMonitor"))
        : nullptr;

    struct Placement {
        HWND window;
        Rect region;
        int width_dip;
        int height_dip;
        GetMonitorDpi get_monitor_dpi;
        HMONITOR nearest = nullptr;
        RECT fallback{};
        bool found = false;

        void move(int x, int y, int width, int height) const
        {
            SetWindowPos(window, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        }

        bool try_monitor(HMONITOR monitor)
        {
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            if (!GetMonitorInfoW(monitor, &info))
                return false;

            UINT dpi = GetDpiForWindow(window);
            UINT dpi_y;
            if (get_monitor_dpi)
                get_monitor_dpi(monitor, 0, &dpi, &dpi_y);
            if (!dpi)
                dpi = 96;

            RECT size{0, 0, MulDiv(width_dip, dpi, 96), MulDiv(height_dip, dpi, 96)};
            AdjustWindowRectExForDpi(&size, static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)),
                FALSE, static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE)), dpi);
            int width = size.right - size.left;
            int height = size.bottom - size.top;
            int margin = MulDiv(12, dpi, 96);
            const auto& bounds = info.rcWork;
            Rect work{bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top};
            if (monitor == nearest) {
                int x = std::max(work.x, work.right() - width - margin);
                int y = std::max(work.y, work.bottom() - height - margin);
                fallback = {x, y, x + width, y + height};
            }

            Rect overlap = intersect(work, region);
            std::array<Rect, 4> spaces{};
            if (overlap.empty()) {
                spaces[0] = work;
            } else {
                spaces = {
                    Rect{work.x, work.y, work.width, overlap.y - work.y},
                    Rect{work.x, overlap.bottom(), work.width, work.bottom() - overlap.bottom()},
                    Rect{work.x, work.y, overlap.x - work.x, work.height},
                    Rect{overlap.right(), work.y, work.right() - overlap.right(), work.height}
                };
            }
            for (auto space : spaces) {
                if (space.width < width + 2 * margin || space.height < height + 2 * margin)
                    continue;
                int x = std::clamp(region.x, space.x + margin, space.right() - width - margin);
                int y = std::clamp(region.y, space.y + margin, space.bottom() - height - margin);
                move(x, y, width, height);
                if (!toolbar_overlaps(window, region))
                    return true;
            }
            return false;
        }

        static BOOL CALLBACK visit(HMONITOR monitor, HDC, LPRECT, LPARAM data)
        {
            auto& placement = *reinterpret_cast<Placement*>(data);
            if (monitor == placement.nearest)
                return TRUE;
            placement.found = placement.try_monitor(monitor);
            return !placement.found;
        }
    };

    Placement placement{window, region, width_dip, height_dip, get_monitor_dpi};
    RECT target{region.x, region.y, region.right(), region.bottom()};
    placement.nearest = MonitorFromRect(&target, MONITOR_DEFAULTTONEAREST);
    placement.found = placement.try_monitor(placement.nearest);
    if (!placement.found)
        EnumDisplayMonitors(nullptr, nullptr, Placement::visit, reinterpret_cast<LPARAM>(&placement));
    if (shcore)
        FreeLibrary(shcore);

    if (!placement.found && placement.fallback.right > placement.fallback.left) {
        const auto& fallback = placement.fallback;
        placement.move(fallback.left, fallback.top, fallback.right - fallback.left, fallback.bottom - fallback.top);
    }
    return !toolbar_overlaps(window, region);
}

} // namespace pastepin
