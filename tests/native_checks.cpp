#include "../native/editor_layout.hpp"
#include "../native/geometry.hpp"
#include "../native/scroll_stitch.hpp"

#include <algorithm>
#include <array>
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

void bounded_selection_repaint()
{
    using pastepin::Rect;
    constexpr Rect before{-18, 3, 25, 17};
    constexpr Rect after{-16, 5, 26, 16};
    constexpr auto bounds = pastepin::enclosing_rect(before, after);
    constexpr auto overlap = pastepin::intersect(before, after);
    require(bounds == Rect{-18, 3, 28, 18}, "drag bounds cover both positions");
    for (Rect cutout : {overlap, Rect{}, Rect{20, 0, 3, 12}, bounds, Rect{-34, 8, 28, 35}}) {
        const auto strips = pastepin::subtract_rect(bounds, cutout);
        for (int y = bounds.y - 1; y <= bounds.bottom(); ++y) {
            for (int x = bounds.x - 1; x <= bounds.right(); ++x) {
                const pastepin::Point pixel{x, y};
                const auto count = std::count_if(strips.begin(), strips.end(),
                    [pixel](Rect strip) { return strip.contains(pixel); });
                require(count == (bounds.contains(pixel) && !cutout.contains(pixel)),
                    "paint strips cover each changed pixel exactly once");
            }
        }
    }
}

void toolbar_placement()
{
    using pastepin::EditorDisplay;
    using pastepin::Rect;
    constexpr auto& sizes = pastepin::editor_tool_widths;
    const std::array one{EditorDisplay{{0, 0, 1180, 800}, 96}};

    Rect area{160, 160, 600, 350};
    auto toolbar = pastepin::place_editor_toolbar(area, one, sizes);
    require(toolbar.bounds.y > area.bottom(), "normal placement is below the selected pixels");
    require(toolbar.buttons.size() == sizes.size(), "all controls present below");

    area.y = 440;
    toolbar = pastepin::place_editor_toolbar(area, one, sizes);
    require(toolbar.bounds.bottom() < area.y, "single display with no room below falls back above");

    const std::array stacked{EditorDisplay{{-400, 0, 1000, 600}, 144},
                             EditorDisplay{{-100, 600, 900, 500}, 96}};
    area = {-50, 370, 480, 230};
    toolbar = pastepin::place_editor_toolbar(area, stacked, sizes);
    require(toolbar.bounds.y > area.bottom() &&
            pastepin::intersect(stacked[1].bounds, toolbar.bounds) == toolbar.bounds,
            "adjacent lower display can host the bar before falling back above");

    const std::array narrow{EditorDisplay{{-380, 0, 380, 800}, 240}};
    toolbar = pastepin::place_editor_toolbar(narrow[0].bounds, narrow, sizes);
    require(toolbar.buttons.size() == sizes.size() &&
            pastepin::intersect(narrow[0].bounds, toolbar.bounds) == toolbar.bounds,
            "full selection at high DPI keeps all buttons inside the display");
    for (Rect button : toolbar.buttons)
        require(pastepin::intersect(toolbar.bounds, button) == button,
                "wrapped toolbar contains every button");
}

void option_bar_placement()
{
    using pastepin::EditorDisplay;
    using pastepin::Rect;
    const std::array widths{36, 26, 26, 26, 26, 26, 24, 24, 24, 24, 24, 56, 49};
    const std::array standard{EditorDisplay{{0, 0, 1180, 800}, 96}};
    auto layout = pastepin::place_editor_toolbar({160, 160, 600, 350}, standard, pastepin::editor_tool_widths, widths);
    require(layout.main.y > 510 && layout.options.y > layout.main.bottom(), "options stay below the icon bar");
    require(layout.option_buttons.size() == widths.size(), "every option is clickable");

    const std::array narrow{EditorDisplay{{-380, 0, 380, 800}, 240}};
    layout = pastepin::place_editor_toolbar(narrow[0].bounds, narrow, pastepin::editor_tool_widths, widths);
    require(pastepin::intersect(narrow[0].bounds, layout.bounds) == layout.bounds, "two toolbars fit at high DPI");
    require(layout.options.y > layout.main.bottom(), "wrapped options stay on a separate bar");
    for (Rect button : layout.option_buttons)
        require(pastepin::intersect(layout.options, button) == button, "no option is clipped");
}

void overview_placement()
{
    using pastepin::EditorDisplay;
    using pastepin::Rect;
    const std::array displays{EditorDisplay{{0, 0, 1180, 800}, 96}};
    auto area = Rect{144, 100, 780, 480};
    auto toolbar = Rect{320, 590, 428, 76};
    auto panel = pastepin::place_scroll_overview(area, toolbar, displays);
    require(panel.x > area.right() && pastepin::intersect(displays[0].bounds, panel) == panel,
            "long screenshot preview prefers the right side");

    area = {170, 100, 992, 620};
    toolbar = {480, 20, 428, 76};
    panel = pastepin::place_scroll_overview(area, toolbar, displays);
    require(panel.right() < area.x, "long screenshot preview uses the left side when needed");

    area = displays[0].bounds;
    toolbar = {406, 706, 428, 76};
    panel = pastepin::place_scroll_overview(area, toolbar, displays);
    require(!panel.empty() && pastepin::intersect(area, panel) == panel &&
            pastepin::intersect(toolbar, panel).empty(), "full selection keeps the preview away from the toolbar");

    const std::array adjacent{EditorDisplay{{-1180, 0, 1180, 800}, 96},
                              EditorDisplay{{0, 0, 1920, 1080}, 144}};
    panel = pastepin::place_scroll_overview(adjacent[0].bounds, {}, adjacent);
    require(panel.width == 228 && pastepin::intersect(adjacent[1].bounds, panel) == panel,
            "preview docks to an adjacent screen at that screen's scale");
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

void sampled_overview_matches_stitched_pixels()
{
    ScrollStitcher capture(width, height, viewport(0));
    require(capture.add(viewport(28)) == StitchResult::added, "first overview segment");
    require(capture.add(viewport(60)) == StitchResult::added, "second overview segment");
    constexpr int scaled_width = 7, scaled_height = 31;
    auto check_pixels = [&](int source_height) {
        const auto sampled = capture.sample_image(scaled_width, scaled_height);
        const auto image = capture.render();
        for (int y = 0; y < scaled_height; ++y) {
            int row = (2 * y + 1) * source_height / (2 * scaled_height);
            for (int x = 0; x < scaled_width; ++x) {
                int column = (2 * x + 1) * width / (2 * scaled_width);
                require(sampled[y * scaled_width + x] == image[row * width + column], "overview samples across seams");
            }
        }
    };
    check_pixels(height + 60);
    require(capture.undo(), "overview source removes last segment");
    check_pixels(height + 28);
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
        bounded_selection_repaint();
        std::cout << "PASS  Bounded selection repaint across physical pixels\n";
        toolbar_placement();
        std::cout << "PASS  Toolbar docking and high-DPI wrapping\n";
        option_bar_placement();
        std::cout << "PASS  Separate option row and wrapped controls\n";
        overview_placement();
        std::cout << "PASS  Live overview docking and mixed-DPI placement\n";
        fixed_header_and_undo();
        std::cout << "PASS  Fixed header stitching and undo\n";
        sampled_overview_matches_stitched_pixels();
        std::cout << "PASS  Live overview pixels before and after undo\n";
        no_change_and_failed_match();
        std::cout << "PASS  Duplicate frames, failed match and retry\n";
        ambiguous_pattern();
        std::cout << "PASS  Ambiguous pattern rejected\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL  " << error.what() << '\n';
        return 1;
    }
}
