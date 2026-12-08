#pragma once

#include "pastepin.hpp"
#include "scroll_stitch.hpp"

namespace pastepin {

enum class ScrollFrame { unchanged, first_frame, added, unreliable, full };

class ScrollSession {
public:
    ScrollFrame sample(Image frame);
    bool has_image() const { return stitcher_.has_value(); }
    int width() const { return stitcher_ ? stitcher_->width() : 0; }
    int height() const { return stitcher_ ? stitcher_->height() : 0; }
    bool can_undo() const { return stitcher_ && stitcher_->can_undo(); }
    bool undo();
    void resume() { pending_.clear(); }
    Image image() const;
    Image overview(int max_width, int max_height) const;

private:
    std::optional<detail::ScrollStitcher> stitcher_;
    std::vector<std::uint32_t> accepted_;
    std::vector<std::uint32_t> pending_;
};

} // namespace pastepin
