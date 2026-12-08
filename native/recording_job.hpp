#pragma once

#include "pastepin.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>

namespace pastepin {

class RecordingEncoder;

struct RecordingRequest {
    Rect bounds;
    HWND target = nullptr;
    std::filesystem::path output;
    bool replace = false;
    bool system_audio = false;
    bool microphone = false;
};

struct RecordingResult {
    std::filesystem::path saved_path;
    std::wstring warning;
    std::wstring error;
};

// Owns capture and encoder work. Both recording interfaces poll the same job.
class RecordingJob {
public:
    explicit RecordingJob(RecordingRequest request);

    bool started() const { return started_.load(); }
    bool done() const { return done_.load(); }
    auto elapsed() const { return std::chrono::milliseconds(elapsed_ms_.load()); }
    void pause(bool paused) { paused_ = paused; }
    void stop() { worker_.request_stop(); }
    RecordingResult finish();

private:
    void run(std::stop_token stop);
    bool capture_frames(RecordingEncoder& encoder, std::stop_token stop);

    RecordingRequest request_;
    RecordingResult result_;
    std::atomic<bool> started_{false};
    std::atomic<bool> done_{false};
    std::atomic<bool> paused_{false};
    std::atomic<std::int64_t> elapsed_ms_{0};
    std::jthread worker_; // Joined first when the owner goes away.
};

bool recording_in_progress();
std::filesystem::path default_recording_path();
std::filesystem::path choose_recording_path(HWND owner);
bool open_recording_folder(HWND owner, const std::filesystem::path& file);

} // namespace pastepin
