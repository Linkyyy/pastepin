#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pastepin::detail {

enum class StitchResult { added, duplicate, unreliable, limit_reached };

// Retain the first frame and only the newly exposed rows of subsequent frames.
class ScrollStitcher {
public:
    ScrollStitcher(int width, int height, std::vector<std::uint32_t> initial)
        : width_(width), viewport_height_(height), height_(height)
    {
        if (width < 1 || height < 1 || !fits(height))
            throw std::invalid_argument("Capture region exceeds the long screenshot size limit");
        validate(initial);
        auto rows = fingerprints(initial);
        segments_.push_back({std::move(rows), std::move(initial)});
    }

    int width() const { return width_; }
    int height() const { return height_; }
    bool can_undo() const { return segments_.size() > 1; }

    StitchResult add(const std::vector<std::uint32_t>& frame)
    {
        validate(frame);
        auto rows = fingerprints(frame);
        const auto& previous = segments_.back().rows;
        if (rows == previous)
            return StitchResult::duplicate;

        int offset = match(previous, rows);
        if (offset == 0)
            return StitchResult::unreliable;
        if (!fits(height_ + offset))
            return StitchResult::limit_reached;

        auto tail = frame.end() - static_cast<std::ptrdiff_t>(offset) * width_;
        segments_.push_back({std::move(rows), {tail, frame.end()}});
        height_ += offset;
        return StitchResult::added;
    }

    bool undo()
    {
        if (!can_undo())
            return false;
        height_ -= static_cast<int>(segments_.back().pixels.size() / width_);
        segments_.pop_back();
        return true;
    }

    std::vector<std::uint32_t> render() const
    {
        std::vector<std::uint32_t> pixels;
        pixels.reserve(static_cast<std::size_t>(width_) * height_);
        for (const auto& segment : segments_)
            pixels.insert(pixels.end(), segment.pixels.begin(), segment.pixels.end());
        return pixels;
    }

    std::vector<std::uint32_t> sample_image(int width, int height) const
    {
        if (width < 1 || height < 1 || width > width_ || height > height_)
            throw std::invalid_argument("Invalid long screenshot preview size");

        std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * height);
        std::size_t segment = 0;
        int top = 0;
        int bottom = static_cast<int>(segments_.front().pixels.size() / width_);
        for (int y = 0; y < height; ++y) {
            int source_y = static_cast<int>((2LL * y + 1) * height_ / (2LL * height));
            while (source_y >= bottom) {
                top = bottom;
                ++segment;
                bottom += static_cast<int>(segments_[segment].pixels.size() / width_);
            }
            const auto* row = segments_[segment].pixels.data() + static_cast<std::size_t>(source_y - top) * width_;
            for (int x = 0; x < width; ++x) {
                int source_x = static_cast<int>((2LL * x + 1) * width_ / (2LL * width));
                pixels[static_cast<std::size_t>(y) * width + x] = row[source_x];
            }
        }
        return pixels;
    }

private:
    struct Segment {
        std::vector<std::uint64_t> rows;
        std::vector<std::uint32_t> pixels;
    };

    bool fits(int height) const
    {
        constexpr std::size_t max_pixels = 96 * 1024 * 1024 / sizeof(std::uint32_t);
        return height <= 30'000 && static_cast<std::size_t>(width_) <= max_pixels / height;
    }

    void validate(const std::vector<std::uint32_t>& pixels) const
    {
        if (pixels.size() != static_cast<std::size_t>(width_) * viewport_height_)
            throw std::invalid_argument("Frame dimensions changed during scroll capture");
    }

    std::vector<std::uint64_t> fingerprints(const std::vector<std::uint32_t>& frame) const
    {
        std::vector<std::uint64_t> rows(viewport_height_);
        int samples = (std::min)(128, width_);
        for (int y = 0; y < viewport_height_; ++y) {
            std::uint64_t hash = 14695981039346656037ULL;
            for (int sample = 0; sample < samples; ++sample) {
                auto x = static_cast<std::size_t>((2LL * sample + 1) * width_ / (2LL * samples));
                auto rgb = frame[static_cast<std::size_t>(y) * width_ + x] & 0x00ffffffU;
                hash = (hash ^ rgb) * 1099511628211ULL;
            }
            rows[y] = hash;
        }
        return rows;
    }

    static int match(const std::vector<std::uint64_t>& previous, const std::vector<std::uint64_t>& current)
    {
        int height = static_cast<int>(previous.size());
        int min_overlap = std::clamp(height / 8, 12, 72);
        int fixed_top = 0;
        while (fixed_top < height && previous[fixed_top] == current[fixed_top])
            ++fixed_top;

        // Use distinctive rows to distinguish true content overlap from a
        // repeated solid background. An unchanged header stays in the first frame.
        std::unordered_map<std::uint64_t, int> repetitions;
        for (auto row : previous)
            ++repetitions[row];
        std::vector<unsigned char> distinctive(height);
        for (int row = 0; row < height; ++row)
            distinctive[row] = repetitions[previous[row]] <= 3;

        double best = 0;
        double runner_up = 0;
        int best_offset = 0;
        for (int offset = 1; offset <= height - fixed_top - min_overlap; ++offset) {
            int length = height - offset - fixed_top;
            int matches = 0;
            int distinctive_matches = 0;
            int max_misses = length / 10;
            for (int row = fixed_top; row < height - offset; ++row) {
                if (previous[row + offset] == current[row]) {
                    ++matches;
                    distinctive_matches += distinctive[row + offset];
                } else if (--max_misses < 0) {
                    break;
                }
            }
            if (max_misses < 0 || distinctive_matches < (std::min)(6, min_overlap / 2))
                continue;
            double agreement = static_cast<double>(matches) / length;
            double score = agreement * .7 + (std::min)(1.0, distinctive_matches / 24.0) * .3;
            if (score > best) {
                runner_up = best;
                best = score;
                best_offset = offset;
            } else {
                runner_up = (std::max)(runner_up, score);
            }
        }
        return best - runner_up >= .06 ? best_offset : 0;
    }

    int width_;
    int viewport_height_;
    int height_;
    std::vector<Segment> segments_;
};

} // namespace pastepin::detail
