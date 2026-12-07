#pragma once

#include <algorithm>

namespace pastepin {

struct Point {
    int x = 0;
    int y = 0;
    bool operator==(const Point&) const = default;
};

struct Rect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    [[nodiscard]] constexpr int right() const { return x + width; }
    [[nodiscard]] constexpr int bottom() const { return y + height; }
    [[nodiscard]] constexpr bool empty() const { return width <= 0 || height <= 0; }
    [[nodiscard]] constexpr bool contains(Point point) const {
        return point.x >= x && point.x < right() && point.y >= y && point.y < bottom();
    }
    constexpr bool operator==(const Rect&) const = default;
};

constexpr Rect rect_between(Point first, Point second) {
    int left = std::min(first.x, second.x);
    int top = std::min(first.y, second.y);
    return {left, top, std::max(first.x, second.x) - left, std::max(first.y, second.y) - top};
}

constexpr Rect intersect(Rect first, Rect second) {
    int left = std::max(first.x, second.x);
    int top = std::max(first.y, second.y);
    return {left, top, std::max(0, std::min(first.right(), second.right()) - left),
            std::max(0, std::min(first.bottom(), second.bottom()) - top)};
}

} // namespace pastepin
