#include "../native/geometry.hpp"
#include "../native/scroll_stitch.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>

using pastepin::detail::ScrollStitcher;
using pastepin::detail::StitchResult;

namespace {

constexpr int width = 19;
constexpr int height = 96;
constexpr int header_height = 11;

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

std::uint32_t color(int row, int column)
{
    return 0xff000000U | (static_cast<std::uint32_t>((row + 179) * 7319 + column * 11043) & 0xffffffU);
}

std::vector<std::uint32_t> viewport(int scroll)
{
    std::vector<std::uint32_t> pixels(width * height);
    for (int row = 0; row < height; ++row) {
        int source_row = row < header_height ? row - header_height : scroll + row - header_height;
        for (int column = 0; column < width; ++column)
            pixels[row * width + column] = color(source_row, column);
    }
    return pixels;
}

void physical_screen_geometry()
{
    using pastepin::Rect;
    Rect left{-1920, -400, 1920, 1080};
    Rect right{0, 0, 2560, 1440};
    auto selection = pastepin::rect_between({375, 250}, {-125, 50});
    require(selection == Rect{-125, 50, 500, 200}, "reverse drag uses the actual physical pixel span");
    require(pastepin::intersect(left, selection) == Rect{-125, 50, 125, 200}, "negative-origin screen clipping");
    require(pastepin::intersect(right, selection) == Rect{0, 50, 375, 200}, "positive-origin screen clipping");
    require(selection.contains({374, 249}) && !selection.contains({375, 250}), "half-open pixel edges");
}

void fixed_header_and_undo()
{
    ScrollStitcher capture(width, height, viewport(0));
    require(capture.add(viewport(28)) == StitchResult::added, "first overlap");
    require(capture.add(viewport(60)) == StitchResult::added, "second overlap");
    require(capture.height() == height + 60, "merged height");
    auto image = capture.render();
    for (int row = 0; row < height + 60; ++row) {
        for (int column = 0; column < width; ++column)
            require(image[row * width + column] == color(row - header_height, column), "no duplicated header or seam");
    }
    require(capture.undo() && capture.height() == height + 28, "undo restores preceding height");
    auto previous = capture.render();
    require(std::equal(previous.begin(), previous.end(), image.begin()), "undo restores preceding pixels");
    require(capture.add(viewport(44)) == StitchResult::added, "undo restores preceding overlap state");
}

void no_change_and_failed_match()
{
    auto initial = viewport(0);
    ScrollStitcher capture(width, height, initial);
    require(capture.add(initial) == StitchResult::duplicate, "duplicate viewport");
    require(capture.add(viewport(1'000)) == StitchResult::unreliable, "large skip rejected");
    require(capture.height() == height && capture.render() == initial, "reject without modification");
    require(capture.add(viewport(31)) == StitchResult::added, "retry from accepted content");
    require(capture.add(initial) == StitchResult::unreliable, "backward scroll rejected");
}

void ambiguous_pattern()
{
    auto repeating = [](int shift) {
        std::vector<std::uint32_t> pixels(width * height);
        for (int row = 0; row < height; ++row)
            std::fill_n(pixels.begin() + row * width, width, static_cast<std::uint32_t>((shift + row) % 8));
        return pixels;
    };
    ScrollStitcher capture(width, height, repeating(0));
    require(capture.add(repeating(3)) == StitchResult::unreliable, "repeating rows cannot anchor a stitch");
    require(!capture.undo(), "no undo after rejected frame");
}

} // namespace

int main()
{
    try {
        physical_screen_geometry();
        std::cout << "PASS  Physical selection across monitors\n";
        fixed_header_and_undo();
        std::cout << "PASS  Fixed header stitching and undo\n";
        no_change_and_failed_match();
        std::cout << "PASS  Duplicate frames, failed match and retry\n";
        ambiguous_pattern();
        std::cout << "PASS  Ambiguous pattern rejected\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL  " << error.what() << '\n';
        return 1;
    }
}
