#include "scroll_session.hpp"

#include <cstdlib>
#include <utility>

namespace pastepin {
namespace {

std::vector<std::uint32_t> thumbnail(const Image& image)
{
    int width = std::min(image.width, 96);
    int height = std::min(image.height, 96);
    std::vector<std::uint32_t> values;
    values.reserve(width * height);
    for (int row = 0; row < height; ++row) {
        auto y = (2LL * row + 1) * image.height / (2LL * height);
        for (int column = 0; column < width; ++column) {
            auto x = (2LL * column + 1) * image.width / (2LL * width);
            values.push_back(image.pixels[static_cast<std::size_t>(y) * image.width + x] & 0x00ffffffU);
        }
    }
    return values;
}

bool similar(const std::vector<std::uint32_t>& first, const std::vector<std::uint32_t>& second)
{
    if (first.size() != second.size())
        return false;
    auto changes_left = std::max<std::size_t>(1, first.size() / 250);
    for (std::size_t index = 0; index < first.size(); ++index) {
        auto a = first[index];
        auto b = second[index];
        bool changed = false;
        for (int shift = 0; shift < 24; shift += 8) {
            int difference = static_cast<int>((a >> shift) & 255) - static_cast<int>((b >> shift) & 255);
            changed |= std::abs(difference) > 3;
        }
        if (changed && --changes_left == 0)
            return false;
    }
    return true;
}

} // namespace

ScrollFrame ScrollSession::sample(Image frame)
{
    if (frame.empty()) throw std::runtime_error("没有取得长截图画面。");
    auto preview = thumbnail(frame);
    if (!stitcher_) {
        stitcher_.emplace(frame.width, frame.height, std::move(frame.pixels));
        accepted_ = std::move(preview);
        return ScrollFrame::first_frame;
    }
    if (similar(preview, accepted_)) {
        pending_.clear();
        return ScrollFrame::unchanged;
    }
    if (!similar(preview, pending_)) {
        // Require a stable viewport before trying to stitch an animated scroll.
        pending_ = std::move(preview);
        return ScrollFrame::unchanged;
    }
    pending_.clear();

    switch (stitcher_->add(frame.pixels)) {
    case detail::StitchResult::added:
        accepted_ = std::move(preview);
        return ScrollFrame::added;
    case detail::StitchResult::duplicate:
        accepted_ = std::move(preview);
        return ScrollFrame::unchanged;
    case detail::StitchResult::unreliable:
        return ScrollFrame::unreliable;
    case detail::StitchResult::limit_reached:
        return ScrollFrame::full;
    }
    return ScrollFrame::unchanged;
}

bool ScrollSession::undo()
{
    if (!stitcher_ || !stitcher_->undo()) return false;
    accepted_.clear();
    pending_.clear();
    return true;
}

Image ScrollSession::image() const
{
    return stitcher_ ? Image{stitcher_->width(), stitcher_->height(), stitcher_->render()} : Image{};
}

Image ScrollSession::overview(int max_width, int max_height) const
{
    if (!stitcher_ || max_width < 1 || max_height < 1) return {};
    const double scale = std::min({1.0, double(max_width) / width(), double(max_height) / height()});
    int scaled_width = std::max(1, static_cast<int>(width() * scale));
    int scaled_height = std::max(1, static_cast<int>(height() * scale));
    return {scaled_width, scaled_height, stitcher_->sample_image(scaled_width, scaled_height)};
}

} // namespace pastepin
