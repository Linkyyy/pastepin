#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "geometry.hpp"
#include <cstdint>
#include <optional>
#include <vector>

namespace pastepin {

struct Image {
    int width = 0;
    int height = 0;
    std::vector<std::uint32_t> pixels; // Top-down, tightly packed BGRA.

    [[nodiscard]] bool empty() const { return width <= 0 || height <= 0 || pixels.empty(); }
};

enum class CaptureTarget { Region, Window, Display };
enum class SelectionAction { Scroll, Record };

struct SelectedAction {
    SelectionAction action;
    Rect area; // Absolute physical screen pixels.
};

Rect desktop_bounds();
Rect display_at_cursor();
Rect window_bounds(HWND window);
HWND window_at(Point cursor, HWND ignored = nullptr);
Image capture_rect(Rect area);
Image capture_window(HWND window);
void copy_image(const Image& image);
bool save_image(HWND owner, const Image& image, bool png_only = false);
void pick_color(HINSTANCE instance);
std::optional<Rect> select_region(HINSTANCE instance);
HWND select_window(HINSTANCE instance);
std::optional<SelectedAction> edit_selection(HINSTANCE instance, Image image,
                                              Rect source_bounds, bool existing_selection);
void scroll_capture(HINSTANCE instance, Rect box);
void record(HINSTANCE instance, CaptureTarget target);
void record_region(HINSTANCE instance, Rect area);
void stop_recording();

} // namespace pastepin
