#include "encoder.hpp"
#include "pastepin.hpp"

#include <audioclient.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <mmreg.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <deque>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace pastepin {
namespace {

constexpr int sample_rate = 48'000;
constexpr int channels = 2;
constexpr int bits_per_sample = 16;
constexpr int bytes_per_audio_frame = channels * sizeof(std::int16_t);
constexpr int audio_chunk_frames = 1024;
constexpr std::int64_t ticks_per_second = 10'000'000;
constexpr auto audio_delay = std::chrono::milliseconds(100);
constexpr auto audio_delay_ticks = audio_delay.count() * ticks_per_second / 1000;

struct HResultError : std::runtime_error {
    HResultError(const char* operation, HRESULT result)
        : std::runtime_error(message(operation, result)) {}

private:
    static std::string message(const char* operation, HRESULT result) {
        char code[16]{};
        std::snprintf(code, sizeof(code), " (0x%08lX)", static_cast<unsigned long>(result));
        return operation + std::string(code);
    }
};

void check(HRESULT result, const char* operation) {
    if (FAILED(result)) {
        throw HResultError(operation, result);
    }
}

template <class T>
class ComPtr {
public:
    ComPtr() = default;
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ~ComPtr() { if (value_) value_->Release(); }

    T* get() const { return value_; }
    T* operator->() const { return value_; }
    T** put() { return &value_; }

private:
    T* value_ = nullptr;
};

constexpr char media_components_missing[] =
    "无法启动 Windows 媒体组件。Windows 11 N 用户可在设置中搜索“可选功能”，安装 Media Feature Pack 后重试。";

class SystemLibrary {
public:
    explicit SystemLibrary(const wchar_t* name) : handle_(LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        if (!handle_) {
            throw std::runtime_error(media_components_missing);
        }
    }

    ~SystemLibrary() { FreeLibrary(handle_); }
    SystemLibrary(const SystemLibrary&) = delete;
    SystemLibrary& operator=(const SystemLibrary&) = delete;

    template <class Function>
    Function function(const char* name) const {
        auto address = GetProcAddress(handle_, name);
        if (!address) {
            throw std::runtime_error(media_components_missing);
        }
        return std::bit_cast<Function>(address);
    }

private:
    HMODULE handle_;
};

class MediaFoundation {
    SystemLibrary platform_{L"mfplat.dll"};
    SystemLibrary read_write_{L"mfreadwrite.dll"};
    decltype(&MFShutdown) shutdown_ = platform_.function<decltype(&MFShutdown)>("MFShutdown");

public:
    const decltype(&MFCreateAttributes) create_attributes = platform_.function<decltype(&MFCreateAttributes)>("MFCreateAttributes");
    const decltype(&MFCreateMediaType) create_media_type = platform_.function<decltype(&MFCreateMediaType)>("MFCreateMediaType");
    const decltype(&MFCreateMemoryBuffer) create_memory_buffer = platform_.function<decltype(&MFCreateMemoryBuffer)>("MFCreateMemoryBuffer");
    const decltype(&MFCreateSample) create_sample = platform_.function<decltype(&MFCreateSample)>("MFCreateSample");
    const decltype(&MFCreateFile) create_file = platform_.function<decltype(&MFCreateFile)>("MFCreateFile");
    const decltype(&MFCreateSinkWriterFromURL) create_sink_writer =
        read_write_.function<decltype(&MFCreateSinkWriterFromURL)>("MFCreateSinkWriterFromURL");

    MediaFoundation() {
        auto startup = platform_.function<decltype(&MFStartup)>("MFStartup");
        check(startup(MF_VERSION, MFSTARTUP_FULL), media_components_missing);
    }

    ~MediaFoundation() { shutdown_(); }
};

std::int64_t qpc_now() {
    static const std::int64_t frequency = [] {
        LARGE_INTEGER value{};
        QueryPerformanceFrequency(&value);
        return value.QuadPart;
    }();
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart / frequency * ticks_per_second +
           value.QuadPart % frequency * ticks_per_second / frequency;
}

std::int64_t audio_frame_at(std::int64_t time) {
    return time / ticks_per_second * sample_rate +
           time % ticks_per_second * sample_rate / ticks_per_second;
}

std::int64_t audio_time(std::int64_t frames) {
    return frames * ticks_per_second / sample_rate;
}

class AudioEndpoint {
public:
    AudioEndpoint(IMMDeviceEnumerator& devices, bool loopback) {
        const char* select_endpoint = loopback ? "WASAPI default playback endpoint" : "WASAPI default microphone";
        ComPtr<IMMDevice> device;
        check(devices.GetDefaultAudioEndpoint(loopback ? eRender : eCapture, eMultimedia, device.put()), select_endpoint);
        check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                               reinterpret_cast<void**>(client_.put())), "WASAPI activate endpoint");

        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = channels;
        format.nSamplesPerSec = sample_rate;
        format.wBitsPerSample = bits_per_sample;
        format.nBlockAlign = bytes_per_audio_frame;
        format.nAvgBytesPerSec = sample_rate * bytes_per_audio_frame;
        DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        if (loopback) {
            flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
        }
        check(client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, ticks_per_second, 0, &format, nullptr),
              "WASAPI initialize capture");
        check(client_->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(capture_.put())),
              "WASAPI open capture service");
    }

    void start() {
        check(client_->Start(), "WASAPI start capture");
    }

    void stop() {
        check(client_->Stop(), "WASAPI stop capture");
        check(client_->Reset(), "WASAPI reset capture");
        packets_.clear();
        next_capture_frame_.reset();
    }

    void collect(std::int64_t now) {
        UINT32 packet_frames = 0;
        check(capture_->GetNextPacketSize(&packet_frames), "WASAPI get packet size");
        while (packet_frames != 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            UINT64 timestamp = 0;
            check(capture_->GetBuffer(&data, &frames, &flags, nullptr, &timestamp), "WASAPI read audio packet");
            try {
                // WASAPI reports the first sample's QPC time in 100 ns units.
                auto packet_time = static_cast<std::int64_t>(timestamp);
                auto start = audio_frame_at(packet_time);
                if (packet_time <= 0 || (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR)) {
                    start = next_capture_frame_.value_or(audio_frame_at(now) - frames);
                } else if (next_capture_frame_ && !(flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) &&
                           std::abs(start - *next_capture_frame_) < sample_rate / 1000) {
                    start = *next_capture_frame_;
                }
                next_capture_frame_ = start + frames;
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) == 0 && frames != 0) {
                    std::vector<std::int16_t> samples(static_cast<std::size_t>(frames) * channels);
                    std::memcpy(samples.data(), data, samples.size() * sizeof(std::int16_t));
                    packets_.push_back(AudioPacket{start, std::move(samples)});
                }
            } catch (...) {
                capture_->ReleaseBuffer(frames);
                throw;
            }
            check(capture_->ReleaseBuffer(frames), "WASAPI release audio packet");
            check(capture_->GetNextPacketSize(&packet_frames), "WASAPI get packet size");
        }
    }

    void mix(std::int64_t start, std::int64_t end, std::int32_t* output) {
        auto next = start;
        while (!packets_.empty() && packets_.front().start < end) {
            const auto& packet = packets_.front();
            auto first = std::max(next, packet.start);
            auto last = std::min(end, packet.end());
            if (first < last) {
                auto source = (first - packet.start) * channels;
                auto target = (first - start) * channels;
                auto count = (last - first) * channels;
                for (std::int64_t i = 0; i < count; ++i) {
                    output[target + i] += packet.samples[source + i];
                }
                next = last;
            }
            if (packet.end() > end) {
                break;
            }
            packets_.pop_front();
        }
    }

private:
    struct AudioPacket {
        std::int64_t start;
        std::vector<std::int16_t> samples;
        std::int64_t end() const { return start + static_cast<std::int64_t>(samples.size() / channels); }
    };

    ComPtr<IAudioClient> client_;
    ComPtr<IAudioCaptureClient> capture_;
    std::deque<AudioPacket> packets_;
    std::optional<std::int64_t> next_capture_frame_;
};

void set_video_format(IMFMediaType& type, const GUID& subtype, int width, int height, int fps) {
    check(type.SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "Media Foundation video type");
    check(type.SetGUID(MF_MT_SUBTYPE, subtype), "Media Foundation video subtype");
    check(MFSetAttributeSize(&type, MF_MT_FRAME_SIZE, width, height), "Media Foundation video size");
    check(MFSetAttributeRatio(&type, MF_MT_FRAME_RATE, fps, 1), "Media Foundation frame rate");
    check(MFSetAttributeRatio(&type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1), "Media Foundation pixel aspect ratio");
    check(type.SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive), "Media Foundation video interlace mode");
    check(type.SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709), "Media Foundation video matrix");
    check(type.SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, 2), "Media Foundation video range"); // 16–235.
}

void set_audio_format(IMFMediaType& type, const GUID& subtype) {
    check(type.SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio), "Media Foundation audio type");
    check(type.SetGUID(MF_MT_SUBTYPE, subtype), "Media Foundation audio subtype");
    check(type.SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels), "Media Foundation audio channels");
    check(type.SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, sample_rate), "Media Foundation sample rate");
    check(type.SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, bits_per_sample), "Media Foundation sample size");
}

struct Mp4File {
    ComPtr<IMFByteStream> stream;

    ~Mp4File() {
        if (stream.get()) stream->Close();
    }
};

class Mp4Sink {
public:
    Mp4Sink(const MediaFoundation& media, const std::filesystem::path& path, int width, int height,
            int fps, bool audio, bool hardware) : media_(media) {
        ComPtr<IMFAttributes> attributes;
        check(media_.create_attributes(attributes.put(), 1), "MFCreateAttributes");
        check(attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware ? TRUE : FALSE),
              "Media Foundation encoder selection");
        check(media_.create_file(MF_ACCESSMODE_WRITE, MF_OPENMODE_DELETE_IF_EXIST, MF_FILEFLAGS_NONE,
                                 path.c_str(), file_.stream.put()), "Media Foundation open MP4");
        check(media_.create_sink_writer(path.c_str(), file_.stream.get(), attributes.get(), writer_.put()),
              "Media Foundation create MP4 writer");
        configure_video(width, height, fps);
        if (audio) {
            configure_audio();
        }
        check(writer_->BeginWriting(), "Media Foundation start MP4");
    }

    void write_video(const std::vector<std::uint8_t>& frame, std::int64_t start, std::int64_t end) {
        write_sample(video_, frame.data(), static_cast<DWORD>(frame.size()), start, end);
    }

    void write_audio(const std::int16_t* samples, int frames, std::int64_t start, std::int64_t end) {
        write_sample(audio_, samples, frames * bytes_per_audio_frame, start, end);
    }

    void finish() {
        check(writer_->Finalize(), "Media Foundation finish MP4");
    }

private:
    const MediaFoundation& media_;
    Mp4File file_; // Close the stream after releasing the writer, including on a failed encoder initialization.
    ComPtr<IMFSinkWriter> writer_;
    DWORD video_ = 0;
    DWORD audio_ = 0;

    void configure_video(int width, int height, int fps) {
        ComPtr<IMFMediaType> output;
        check(media_.create_media_type(output.put()), "Media Foundation create H.264 format");
        set_video_format(*output.get(), MFVideoFormat_H264, width, height, fps);
        check(output->SetUINT32(MF_MT_AVG_BITRATE, std::clamp(width * height * fps / 12, 400'000, 12'000'000)),
              "Media Foundation video bit rate");
        check(writer_->AddStream(output.get(), &video_), "Media Foundation add H.264 stream");

        ComPtr<IMFMediaType> input;
        check(media_.create_media_type(input.put()), "Media Foundation create NV12 format");
        set_video_format(*input.get(), MFVideoFormat_NV12, width, height, fps);
        check(input->SetUINT32(MF_MT_DEFAULT_STRIDE, width), "Media Foundation video stride");
        check(input->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE), "Media Foundation video sample type");
        check(input->SetUINT32(MF_MT_SAMPLE_SIZE, width * height * 3 / 2), "Media Foundation video sample size");
        check(writer_->SetInputMediaType(video_, input.get(), nullptr), "Media Foundation configure H.264 input");
    }

    void configure_audio() {
        ComPtr<IMFMediaType> output;
        check(media_.create_media_type(output.put()), "Media Foundation create AAC format");
        set_audio_format(*output.get(), MFAudioFormat_AAC);
        check(output->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16'000), "Media Foundation AAC bit rate");
        check(writer_->AddStream(output.get(), &audio_), "Media Foundation add AAC stream");

        ComPtr<IMFMediaType> input;
        check(media_.create_media_type(input.put()), "Media Foundation create PCM format");
        set_audio_format(*input.get(), MFAudioFormat_PCM);
        check(input->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, bytes_per_audio_frame), "Media Foundation PCM alignment");
        check(input->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, sample_rate * bytes_per_audio_frame),
              "Media Foundation PCM bit rate");
        check(writer_->SetInputMediaType(audio_, input.get(), nullptr), "Media Foundation configure AAC input");
    }

    void write_sample(DWORD stream, const void* data, DWORD bytes, std::int64_t start, std::int64_t end) {
        ComPtr<IMFMediaBuffer> buffer;
        check(media_.create_memory_buffer(bytes, buffer.put()), "Media Foundation allocate sample buffer");
        BYTE* target = nullptr;
        check(buffer->Lock(&target, nullptr, nullptr), "Media Foundation lock sample buffer");
        std::memcpy(target, data, bytes);
        check(buffer->Unlock(), "Media Foundation unlock sample buffer");
        check(buffer->SetCurrentLength(bytes), "Media Foundation set sample length");

        ComPtr<IMFSample> sample;
        check(media_.create_sample(sample.put()), "Media Foundation allocate sample");
        check(sample->AddBuffer(buffer.get()), "Media Foundation attach sample buffer");
        check(sample->SetSampleTime(start), "Media Foundation set timestamp");
        check(sample->SetSampleDuration(end - start), "Media Foundation set duration");
        check(writer_->WriteSample(stream, sample.get()), "Media Foundation write sample");
    }
};

std::uint8_t luminance(std::uint32_t pixel) {
    auto blue = static_cast<int>(pixel & 255);
    auto green = static_cast<int>((pixel >> 8) & 255);
    auto red = static_cast<int>((pixel >> 16) & 255);
    return static_cast<std::uint8_t>(16 + ((16 * blue + 157 * green + 47 * red + 128) >> 8));
}

void encode_nv12(const std::uint32_t* bgra, int width, int height, std::uint8_t* nv12) {
    auto* chroma = nv12 + width * height;
    for (int y = 0; y < height; y += 2) {
        auto* top = bgra + y * width;
        auto* bottom = top + width;
        auto* luma = nv12 + y * width;
        for (int x = 0; x < width; x += 2) {
            std::uint32_t a = top[x];
            std::uint32_t b = top[x + 1];
            std::uint32_t c = bottom[x];
            std::uint32_t d = bottom[x + 1];
            luma[x] = luminance(a);
            luma[x + 1] = luminance(b);
            luma[x + width] = luminance(c);
            luma[x + width + 1] = luminance(d);

            // Limited-range BT.709 chroma uses the average color of a 2x2 block.
            auto blue = static_cast<int>((a & 255) + (b & 255) + (c & 255) + (d & 255));
            auto green = static_cast<int>(((a >> 8) & 255) + ((b >> 8) & 255) + ((c >> 8) & 255) + ((d >> 8) & 255));
            auto red = static_cast<int>(((a >> 16) & 255) + ((b >> 16) & 255) + ((c >> 16) & 255) + ((d >> 16) & 255));
            *chroma++ = static_cast<std::uint8_t>(128 + ((112 * blue - 86 * green - 26 * red + 512) >> 10));
            *chroma++ = static_cast<std::uint8_t>(128 + ((112 * red - 102 * green - 10 * blue + 512) >> 10));
        }
    }
}

}

struct RecordingEncoder::Impl {
    MediaFoundation media_foundation;
    std::vector<std::unique_ptr<AudioEndpoint>> audio;
    std::unique_ptr<Mp4Sink> sink;
    int width;
    int height;
    std::int64_t nominal_duration;
    std::vector<std::uint32_t> scaled;
    std::vector<std::uint8_t> nv12;
    std::array<std::int32_t, audio_chunk_frames * channels> mixed{};
    std::array<std::int16_t, audio_chunk_frames * channels> pcm{};
    std::optional<std::int64_t> segment_start;
    std::optional<std::int64_t> pending_time;
    std::int64_t elapsed = 0;
    std::int64_t audio_cursor = 0;
    std::int64_t audio_written = 0;
    bool paused = false;
    bool finished = false;

    Impl(const std::filesystem::path& path, int width, int height, int fps, bool system_audio, bool microphone)
        : width(width), height(height), nominal_duration(ticks_per_second / fps), nv12(width * height * 3 / 2) {
        if (system_audio || microphone) {
            ComPtr<IMMDeviceEnumerator> devices;
            check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                   __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(devices.put())),
                  "WASAPI enumerate audio devices");
            if (system_audio) {
                audio.push_back(std::make_unique<AudioEndpoint>(*devices.get(), true));
            }
            if (microphone) {
                audio.push_back(std::make_unique<AudioEndpoint>(*devices.get(), false));
            }
        }
        try {
            sink = std::make_unique<Mp4Sink>(media_foundation, path, width, height, fps, !audio.empty(), true);
        } catch (const HResultError&) {
            // Release the failed hardware writer and replace only its temporary file.
            DeleteFileW(path.c_str());
            sink = std::make_unique<Mp4Sink>(media_foundation, path, width, height, fps, !audio.empty(), false);
        }
        start_audio();
    }

    void start_audio() {
        for (auto& endpoint : audio) {
            endpoint->start();
        }
    }

    void collect_audio(std::int64_t now) {
        for (auto& endpoint : audio) {
            endpoint->collect(now);
        }
    }

    void write_audio_through(std::int64_t time, bool flush_remainder) {
        if (audio.empty()) {
            return;
        }
        auto end = audio_frame_at(time);
        auto minimum = flush_remainder ? 1 : audio_chunk_frames;
        while (end - audio_cursor >= minimum) {
            auto frames = static_cast<int>(std::min<std::int64_t>(audio_chunk_frames, end - audio_cursor));
            auto samples = frames * channels;
            std::fill_n(mixed.begin(), samples, 0);
            for (auto& endpoint : audio) {
                endpoint->mix(audio_cursor, audio_cursor + frames, mixed.data());
            }
            for (int i = 0; i < samples; ++i) {
                pcm[i] = static_cast<std::int16_t>(std::clamp(mixed[i], -32768, 32767));
            }
            sink->write_audio(pcm.data(), frames, audio_time(audio_written), audio_time(audio_written + frames));
            audio_cursor += frames;
            audio_written += frames;
        }
    }

    void write_pending_video(std::int64_t end) {
        if (pending_time && end > *pending_time) {
            sink->write_video(nv12, *pending_time, end);
            pending_time.reset();
        }
    }

    void end_segment(std::int64_t minimum_last_frame) {
        if (!segment_start || !pending_time) {
            return;
        }
        auto now = qpc_now();
        auto end = std::max(elapsed + now - *segment_start, *pending_time + minimum_last_frame);
        if (!audio.empty()) {
            // Give the endpoint time to return the last packets, and clip them to the actual cut.
            std::this_thread::sleep_for(audio_delay);
            collect_audio(qpc_now());
            write_audio_through(*segment_start + end - elapsed, true);
        }
        write_pending_video(end);
        elapsed = end;
        segment_start.reset();
    }

    const std::uint32_t* video_pixels(const Image& image) {
        if (image.width == width && image.height == height) {
            return image.pixels.data();
        }
        double scale = std::min(static_cast<double>(width) / image.width, static_cast<double>(height) / image.height);
        int fitted_width = std::clamp(static_cast<int>(std::lround(scale * image.width)), 1, width);
        int fitted_height = std::clamp(static_cast<int>(std::lround(scale * image.height)), 1, height);
        int x_offset = (width - fitted_width) / 2;
        int y_offset = (height - fitted_height) / 2;
        scaled.assign(width * height, 0);
        for (int y = 0; y < fitted_height; ++y) {
            auto* target = scaled.data() + (y_offset + y) * width + x_offset;
            auto* source = image.pixels.data() + (y * image.height / fitted_height) * image.width;
            for (int x = 0; x < fitted_width; ++x) {
                target[x] = source[x * image.width / fitted_width];
            }
        }
        return scaled.data();
    }
};

RecordingEncoder::RecordingEncoder(const std::filesystem::path& path, int width, int height, int fps,
                                   bool system_audio, bool microphone) {
    if (width < 2 || height < 2 || width > 1920 || height > 1080 || width % 2 || height % 2 || fps <= 0 || fps > 60) {
        throw std::invalid_argument("Unsupported video dimensions or frame rate");
    }
    impl_ = std::make_unique<Impl>(path, width, height, fps, system_audio, microphone);
}

RecordingEncoder::~RecordingEncoder() = default;

void RecordingEncoder::write_frame(const Image& frame) {
    auto now = qpc_now();
    if (impl_->paused || impl_->finished) {
        throw std::logic_error("Recording encoder is not accepting frames");
    }
    if (frame.width <= 0 || frame.height <= 0 ||
        frame.pixels.size() != static_cast<std::size_t>(frame.width) * frame.height) {
        throw std::invalid_argument("Invalid recording frame");
    }
    if (!impl_->segment_start) {
        impl_->segment_start = now;
        impl_->audio_cursor = audio_frame_at(now);
    }
    auto position = impl_->elapsed + now - *impl_->segment_start;
    impl_->collect_audio(now);
    impl_->write_audio_through(now - audio_delay_ticks, false);
    impl_->write_pending_video(position);
    encode_nv12(impl_->video_pixels(frame), impl_->width, impl_->height, impl_->nv12.data());
    impl_->pending_time = position;
}

void RecordingEncoder::pause() {
    if (impl_->paused || impl_->finished) {
        return;
    }
    impl_->end_segment(1);
    for (auto& endpoint : impl_->audio) {
        endpoint->stop();
    }
    impl_->paused = true;
}

void RecordingEncoder::resume() {
    if (!impl_->paused || impl_->finished) {
        return;
    }
    impl_->start_audio();
    impl_->paused = false;
}

void RecordingEncoder::finish() {
    if (impl_->finished) {
        return;
    }
    impl_->end_segment(impl_->nominal_duration);
    impl_->sink->finish();
    impl_->finished = true;
}

}
