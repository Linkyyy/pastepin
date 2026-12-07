#pragma once

#include <filesystem>
#include <memory>

namespace pastepin {

struct Image;

// All calls, including destruction, run on the same COM-initialized recording worker.
class RecordingEncoder {
public:
    RecordingEncoder(const std::filesystem::path& path, int width, int height, int fps,
                     bool system_audio, bool microphone);
    ~RecordingEncoder();

    void write_frame(const Image& frame);
    void pause();
    void resume();
    void finish();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
