#pragma once

#include "geometry.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace pastepin {

inline constexpr std::array editor_tool_widths{28, 28, 28, 28, 28, 28, 28, 28, 28, 72, 58, 58, 58, 28};

struct EditorDisplay {
    Rect bounds;
    unsigned dpi = 96;
};

struct EditorToolbar {
    Rect bounds;
    std::vector<Rect> buttons;
    float scale = 1.0f;
};

inline int editor_pixels(int dips, float scale) {
    return static_cast<int>(std::lround(dips * scale));
}

inline float editor_scale(unsigned dpi) {
    return std::clamp(static_cast<float>(dpi ? dpi : 96) / 96.0f, 0.75f, 3.0f);
}

inline const EditorDisplay& selection_display(Rect selected, std::span<const EditorDisplay> displays) {
    const auto overlap_area = [&](const EditorDisplay& display) {
        Rect overlap = intersect(display.bounds, selected);
        return static_cast<std::int64_t>(overlap.width) * overlap.height;
    };
    return *std::max_element(displays.begin(), displays.end(), [&](const auto& first, const auto& second) {
        return overlap_area(first) < overlap_area(second);
    });
}

namespace editor_layout_detail {

struct Candidate {
    EditorToolbar toolbar;
    Rect display;
    int margin;
};

inline std::optional<Candidate> pack(EditorDisplay display, std::span<const int> widths) {
    const auto monitor = display.bounds;
    if (monitor.empty() || widths.empty()) return std::nullopt;

    // Keep buttons at the display's scale when wrapping can make them all visible.
    for (float scale = editor_scale(display.dpi); scale >= 0.25f; scale *= 0.85f) {
        const int margin = editor_pixels(8, scale);
        const int padding = std::max(1, editor_pixels(4, scale));
        const int row_height = std::max(1, editor_pixels(28, scale));
        const int available = monitor.width - 2 * (margin + padding);
        if (editor_pixels(*std::max_element(widths.begin(), widths.end()), scale) > available)
            continue;

        EditorToolbar layout{{}, {}, scale};
        int row_width = 0;
        int max_row_width = 0;
        int y = padding;
        for (const int width_dip : widths) {
            const int width = editor_pixels(width_dip, scale);
            if (row_width + width > available) {
                y += row_height;
                row_width = 0;
            }
            layout.buttons.push_back({padding + row_width, y, width, row_height});
            row_width += width;
            max_row_width = std::max(max_row_width, row_width);
        }

        layout.bounds = {0, 0, max_row_width + 2 * padding, y + row_height + padding};
        if (layout.bounds.height + 2 * margin <= monitor.height)
            return Candidate{std::move(layout), monitor, margin};
    }
    return std::nullopt;
}

inline EditorToolbar position(Candidate candidate, int x, int y) {
    candidate.toolbar.bounds.x = x;
    candidate.toolbar.bounds.y = y;
    for (auto& button : candidate.toolbar.buttons) {
        button.x += x;
        button.y += y;
    }
    return std::move(candidate.toolbar);
}

} // namespace editor_layout_detail

inline EditorToolbar place_editor_toolbar(Rect selected, std::span<const EditorDisplay> displays,
                                          std::span<const int> widths) {
    using namespace editor_layout_detail;
    std::vector<Candidate> candidates;
    for (auto display : displays) {
        if (auto fit = pack(display, widths))
            candidates.push_back(std::move(*fit));
    }

    const auto center_x = [&](const Candidate& c) {
        return std::clamp(selected.x + (selected.width - c.toolbar.bounds.width) / 2,
            c.display.x + c.margin, c.display.right() - c.toolbar.bounds.width - c.margin);
    };

    // An adjacent display can host the bar when it offers space along the same horizontal span.
    const auto align = [&](bool below) -> std::optional<EditorToolbar> {
        const Candidate* best = nullptr;
        int best_x = 0, best_y = 0, best_gap = 0, best_alignment = 0;
        for (const auto& c : candidates) {
            const int x = center_x(c);
            if (x >= selected.right() || x + c.toolbar.bounds.width <= selected.x)
                continue;

            const int height = c.toolbar.bounds.height;
            const int top = c.display.y + c.margin;
            const int bottom = c.display.bottom() - c.margin;
            const int y = below ? std::max(selected.bottom() + c.margin, top)
                                : std::min(selected.y - c.margin, bottom) - height;
            if (y < top || y + height > bottom)
                continue;
            const int gap = below ? y - selected.bottom() : selected.y - (y + height);
            if (gap > c.margin + height)
                continue;

            const int alignment = std::abs(x + c.toolbar.bounds.width / 2 - (selected.x + selected.width / 2));
            if (!best || gap < best_gap || (gap == best_gap && alignment < best_alignment)) {
                best = &c;
                best_x = x;
                best_y = y;
                best_gap = gap;
                best_alignment = alignment;
            }
        }
        if (best) return position(*best, best_x, best_y);
        return std::nullopt;
    };

    if (auto below = align(true)) return std::move(*below);
    if (auto above = align(false)) return std::move(*above);
    if (candidates.empty()) return {};

    const auto overlap = [&](const Candidate& c) {
        const auto visible = intersect(selected, c.display);
        return static_cast<std::int64_t>(visible.width) * visible.height;
    };
    const auto& best = *std::max_element(candidates.begin(), candidates.end(), [&](const auto& first, const auto& second) {
        return overlap(first) < overlap(second);
    });
    const int height = best.toolbar.bounds.height;
    return position(best, center_x(best),
        std::clamp(selected.bottom() - best.margin - height, best.display.y + best.margin,
            best.display.bottom() - best.margin - height));
}

} // namespace pastepin
