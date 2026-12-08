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

inline constexpr std::array editor_tool_widths{38, 36, 34, 34, 34, 34, 34, 38, 34, 34, 34, 42, 34, 34};

struct EditorDisplay {
    Rect bounds;
    unsigned dpi = 96;
};

struct EditorToolbar {
    Rect bounds;
    Rect main;
    Rect options;
    std::vector<Rect> buttons;
    std::vector<Rect> option_buttons;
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

inline std::optional<Candidate> pack(EditorDisplay display, std::span<const int> widths,
                                     std::span<const int> option_widths)
{
    const auto monitor = display.bounds;
    if (monitor.empty() || widths.empty()) return std::nullopt;

    for (float scale = editor_scale(display.dpi); scale >= 0.25f; scale *= 0.85f) {
        const int margin = editor_pixels(10, scale);
        const int padding = std::max(1, editor_pixels(5, scale));
        const int available = monitor.width - 2 * (margin + padding);
        const auto make_bar = [&](std::span<const int> sizes, std::vector<Rect>& buttons, int height) {
            if (sizes.empty()) return Rect{};
            const int row_height = std::max(1, editor_pixels(height, scale));
            int row_width = 0;
            int max_width = 0;
            int y = padding;
            for (int size : sizes) {
                const int width = editor_pixels(size, scale);
                if (width > available) return Rect{};
                if (row_width + width > available) {
                    y += row_height;
                    row_width = 0;
                }
                buttons.push_back({padding + row_width, y, width, row_height});
                row_width += width;
                max_width = std::max(max_width, row_width);
            }
            return Rect{0, 0, max_width + 2 * padding, y + row_height + padding};
        };
        EditorToolbar layout;
        layout.scale = scale;
        layout.main = make_bar(widths, layout.buttons, 32);
        layout.options = make_bar(option_widths, layout.option_buttons, 28);
        if (layout.main.empty() || (!option_widths.empty() && layout.options.empty())) continue;
        const int width = std::max(layout.main.width, layout.options.width);
        const auto align_bar = [width](Rect& bar, std::vector<Rect>& buttons, int y) {
            if (bar.empty()) return;
            bar.x = (width - bar.width) / 2;
            bar.y = y;
            for (auto& button : buttons) {
                button.x += bar.x;
                button.y += bar.y;
            }
        };
        align_bar(layout.main, layout.buttons, 0);
        align_bar(layout.options, layout.option_buttons, layout.main.height + editor_pixels(6, scale));
        layout.bounds = {0, 0, width, std::max(layout.main.height, layout.options.bottom())};
        if (layout.bounds.height + 2 * margin <= monitor.height)
            return Candidate{std::move(layout), monitor, margin};
    }
    return std::nullopt;
}

inline EditorToolbar position(Candidate candidate, int x, int y)
{
    auto& layout = candidate.toolbar;
    const auto move = [&](Rect& rect) { rect.x += x; rect.y += y; };
    move(layout.bounds);
    move(layout.main);
    if (!layout.options.empty()) move(layout.options);
    for (auto& button : layout.buttons) move(button);
    for (auto& button : layout.option_buttons) move(button);
    return std::move(layout);
}

} // namespace editor_layout_detail

inline EditorToolbar place_editor_toolbar(Rect selected, std::span<const EditorDisplay> displays,
                                          std::span<const int> widths,
                                          std::span<const int> options = {}) {
    using namespace editor_layout_detail;
    std::vector<Candidate> candidates;
    for (auto display : displays) {
        if (auto fit = pack(display, widths, options))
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
    for (const auto& c : candidates) {
        const int y = std::clamp(selected.y + (selected.height - c.toolbar.bounds.height) / 2,
            c.display.y + c.margin, c.display.bottom() - c.toolbar.bounds.height - c.margin);
        if (y >= selected.bottom() || y + c.toolbar.bounds.height <= selected.y) continue;
        const int right = std::max(selected.right() + c.margin, c.display.x + c.margin);
        if (right + c.toolbar.bounds.width <= c.display.right() - c.margin && right - selected.right() <= 2 * c.margin)
            return position(c, right, y);
        const int left = std::min(selected.x - c.margin, c.display.right() - c.margin) - c.toolbar.bounds.width;
        if (left >= c.display.x + c.margin && selected.x - (left + c.toolbar.bounds.width) <= 2 * c.margin)
            return position(c, left, y);
    }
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

inline Rect place_scroll_overview(Rect selected, Rect toolbar, std::span<const EditorDisplay> displays) {
    enum class Side { Right, Left, Below, Above, Inside };
    for (auto side : {Side::Right, Side::Left, Side::Below, Side::Above, Side::Inside}) {
        Rect best{};
        int best_distance = 0;
        for (const auto& display : displays) {
            const auto px = [scale = editor_scale(display.dpi)](int dip) { return editor_pixels(dip, scale); };
            const int gap = px(8);
            const Rect screen{display.bounds.x + gap, display.bounds.y + gap,
                display.bounds.width - 2 * gap, display.bounds.height - 2 * gap};
            if (screen.empty()) continue;

            Rect space = screen;
            if (side == Side::Right) {
                space.x = std::max(space.x, selected.right() + gap);
                space.width = screen.right() - space.x;
            } else if (side == Side::Left) {
                space.width = std::min(screen.right(), selected.x - gap) - space.x;
            } else if (side == Side::Below) {
                space.y = std::max(space.y, selected.bottom() + gap);
                space.height = screen.bottom() - space.y;
            } else if (side == Side::Above) {
                space.height = std::min(screen.bottom(), selected.y - gap) - space.y;
            } else {
                space = intersect(space, selected);
            }
            if (space.empty()) continue;
            if ((side == Side::Right || side == Side::Left) &&
                (space.y >= selected.bottom() || space.bottom() <= selected.y)) continue;
            if ((side == Side::Below || side == Side::Above) &&
                (space.x >= selected.right() || space.right() <= selected.x)) continue;

            auto occupied = intersect(space, toolbar);
            std::array<Rect, 4> rooms{space};
            if (!occupied.empty()) rooms = {
                Rect{space.x, space.y, occupied.x - space.x, space.height},
                Rect{occupied.right(), space.y, space.right() - occupied.right(), space.height},
                Rect{space.x, space.y, space.width, occupied.y - space.y},
                Rect{space.x, occupied.bottom(), space.width, space.bottom() - occupied.bottom()}
            };
            for (auto room : rooms) {
                if (room.width < px(86) || room.height < px(72)) continue;
                const int width = std::min(room.width, px(152));
                const int height = std::min(room.height, px(318));
                int x = selected.right() - width;
                int y = selected.y;
                if (side == Side::Right) x = selected.right() + gap;
                if (side == Side::Left) x = selected.x - gap - width;
                if (side == Side::Below) y = selected.bottom() + gap;
                if (side == Side::Above) y = selected.y - gap - height;
                const int left = std::clamp(x, room.x, room.right() - width);
                const int top = std::clamp(y, room.y, room.bottom() - height);
                const int distance = std::abs(left - x) + std::abs(top - y);
                if (best.empty() || distance < best_distance) {
                    best = {left, top, width, height};
                    best_distance = distance;
                }
            }
        }
        if (!best.empty()) return best;
    }
    return {};
}

} // namespace pastepin
