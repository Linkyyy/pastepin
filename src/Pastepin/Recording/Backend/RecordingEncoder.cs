using System;
using System.Buffers.Binary;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using NAudio.CoreAudioApi;

namespace Pastepin.Recording.Backend;

internal sealed class RecordingEncoder : IDisposable
{
    private const int AudioChunkFrames = 1024;
    private const long AudioPacketDelay = TimeSpan.TicksPerMillisecond * 100;

    private readonly Mp4Sink _sink;
    private readonly WasapiEndpoint[] _audio;
    private readonly int _width;
    private readonly int _height;
    private readonly long _nominalFrameDuration;
    private readonly byte[] _bgr;
    private readonly byte[] _nv12;
    private readonly int[] _mix = new int[AudioChunkFrames * WasapiEndpoint.Channels];
    private readonly byte[] _pcm = new byte[AudioChunkFrames * WasapiEndpoint.Channels * sizeof(short)];

    private BitmapSource? _pendingFrame;
    private long _pendingTime;
    private long? _segmentStart;
    private long _elapsed;
    private long _audioCursor;
    private long _audioWritten;
    private bool _paused;
    private bool _finished;
    private bool _disposed;

    internal RecordingEncoder(string outputPath, int width, int height, int fps, bool captureSystemAudio, bool captureMicrophone)
    {
        if (width < 2 || height < 2 || (width & 1) != 0 || (height & 1) != 0)
            throw new ArgumentException("录制宽度和高度必须为正偶数。");
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(fps);

        _width = width;
        _height = height;
        _nominalFrameDuration = TimeSpan.TicksPerSecond / fps;
        _bgr = new byte[checked(width * height * 4)];
        _nv12 = new byte[checked(width * height * 3 / 2)];

        // The encoder, WASAPI clients and Media Foundation sink are owned by one MTA worker.
        const uint multiThreaded = 0;
        Marshal.ThrowExceptionForHR(CoInitializeEx(0, multiThreaded));
        WasapiEndpoint[] audio = [];
        Mp4Sink? sink = null;
        try
        {
            audio = CreateAudioEndpoints(captureSystemAudio, captureMicrophone);
            sink = new Mp4Sink(outputPath, width, height, fps, audio.Length != 0);
            StartAudio(audio);
            _audio = audio;
            _sink = sink;
        }
        catch
        {
            ReleaseResources(audio, sink);
            throw;
        }
    }

    internal void WriteFrame(BitmapSource source) => WriteFrame(source, Stopwatch.GetTimestamp());

    internal void WriteFrame(BitmapSource source, long captureTimestamp)
    {
        long now = ToQpcTime(captureTimestamp);
        if (_paused || _finished)
            throw new InvalidOperationException("当前无法接收录制帧。");

        if (_segmentStart is null)
        {
            _segmentStart = now;
            _audioCursor = WasapiEndpoint.FrameAt(now);
        }

        long position = _elapsed + now - _segmentStart.Value;
        CollectAudio(now);
        WriteAudioThrough(now - AudioPacketDelay, flushRemainder: false);
        WritePendingVideo(position);
        _pendingFrame = source;
        _pendingTime = position;
    }

    internal void Pause()
    {
        if (_paused || _finished)
            return;

        WriteSegmentEnd(minimumFrameDuration: 1);
        foreach (var endpoint in _audio)
            endpoint.Stop();

        _paused = true;
    }

    internal void Resume()
    {
        if (!_paused || _finished)
            return;

        StartAudio(_audio);
        _paused = false;
    }

    internal void Finish()
    {
        if (_finished)
            return;

        WriteSegmentEnd(_nominalFrameDuration);
        _sink.Finish();
        _finished = true;
    }

    public void Dispose()
    {
        if (_disposed)
            return;

        _disposed = true;
        ReleaseResources(_audio, _sink);
    }

    private static WasapiEndpoint[] CreateAudioEndpoints(bool systemAudio, bool microphone)
    {
        if (!systemAudio && !microphone)
            return [];

        using var devices = new MMDeviceEnumerator();
        WasapiEndpoint? system = null;
        WasapiEndpoint? mic = null;
        try
        {
            if (systemAudio)
                system = new WasapiEndpoint(devices, loopback: true);
            if (microphone)
                mic = new WasapiEndpoint(devices, loopback: false);
        }
        catch (Exception error) when (error is COMException or InvalidOperationException)
        {
            try
            {
                system?.Dispose();
            }
            finally
            {
                mic?.Dispose();
            }
            throw AudioStartError(error);
        }

        if (system is not null && mic is not null)
            return [system, mic];

        return [system ?? mic!];
    }

    private static InvalidOperationException AudioStartError(Exception error) =>
        new("无法启用所选声音来源。请检查 Windows 默认播放或录音设备及麦克风权限。", error);

    private static void StartAudio(WasapiEndpoint[] audio)
    {
        try
        {
            foreach (var endpoint in audio)
                endpoint.Start();
        }
        catch (COMException error)
        {
            throw AudioStartError(error);
        }
    }

    private static void ReleaseResources(WasapiEndpoint[] audio, Mp4Sink? sink)
    {
        try
        {
            try
            {
                if (audio.Length > 0)
                    audio[0].Dispose();
            }
            finally
            {
                if (audio.Length > 1)
                    audio[1].Dispose();
            }
        }
        finally
        {
            try
            {
                sink?.Dispose();
            }
            finally
            {
                CoUninitialize();
            }
        }
    }

    private void WriteSegmentEnd(long minimumFrameDuration)
    {
        if (_segmentStart is not { } start)
            return;

        long now = ToQpcTime(Stopwatch.GetTimestamp());
        long end = Math.Max(_elapsed + now - start, _pendingTime + minimumFrameDuration);
        if (_audio.Length > 0)
        {
            // At a segment boundary, allow late packets to arrive and trim them to the cut time.
            Thread.Sleep(TimeSpan.FromTicks(AudioPacketDelay));
            CollectAudio(ToQpcTime(Stopwatch.GetTimestamp()));
            WriteAudioThrough(start + end - _elapsed, flushRemainder: true);
        }
        WritePendingVideo(end);
        _elapsed = end;
        _segmentStart = null;
    }

    private void CollectAudio(long now)
    {
        foreach (var endpoint in _audio)
            endpoint.Collect(now);
    }

    private void WriteAudioThrough(long end, bool flushRemainder)
    {
        if (_audio.Length == 0)
            return;

        long endFrame = WasapiEndpoint.FrameAt(end);
        int minimumFrames = flushRemainder ? 1 : AudioChunkFrames;
        while (endFrame - _audioCursor >= minimumFrames)
        {
            int frames = (int)Math.Min(AudioChunkFrames, endFrame - _audioCursor);
            int samples = frames * WasapiEndpoint.Channels;
            Span<int> mixed = _mix.AsSpan(0, samples);
            mixed.Clear();
            foreach (var endpoint in _audio)
                endpoint.Mix(_audioCursor, _audioCursor + frames, mixed);

            for (int i = 0; i < samples; i++)
            {
                short sample = (short)Math.Clamp(mixed[i], short.MinValue, short.MaxValue);
                BinaryPrimitives.WriteInt16LittleEndian(_pcm.AsSpan(i * sizeof(short), sizeof(short)), sample);
            }
            _sink.WriteAudio(_pcm, samples * sizeof(short), AudioTime(_audioWritten), AudioTime(_audioWritten + frames));
            _audioWritten += frames;
            _audioCursor += frames;
        }
    }

    private static long AudioTime(long frames) => frames * TimeSpan.TicksPerSecond / WasapiEndpoint.SampleRate;

    private static long ToQpcTime(long timestamp) =>
        timestamp / Stopwatch.Frequency * TimeSpan.TicksPerSecond +
        timestamp % Stopwatch.Frequency * TimeSpan.TicksPerSecond / Stopwatch.Frequency;

    private void WritePendingVideo(long end)
    {
        if (_pendingFrame is null || end <= _pendingTime)
            return;

        PreparePixels(_pendingFrame);
        EncodeNv12();
        _sink.WriteVideo(_nv12, _pendingTime, end);
        _pendingFrame = null;
    }

    private void PreparePixels(BitmapSource source)
    {
        double scale = Math.Min((double)_width / source.PixelWidth, (double)_height / source.PixelHeight);
        if (source.PixelWidth != _width || source.PixelHeight != _height)
        {
            // Preserve proportions when resizing a captured window or reducing desktop resolution.
            var transform = new ScaleTransform(Math.Max(scale, 1.0 / source.PixelWidth), Math.Max(scale, 1.0 / source.PixelHeight));
            source = new TransformedBitmap(source, transform);
        }

        if (source.Format != PixelFormats.Bgr32)
            source = new FormatConvertedBitmap(source, PixelFormats.Bgr32, null, 0);

        int width = Math.Min(_width, source.PixelWidth);
        int height = Math.Min(_height, source.PixelHeight);
        if (width < _width || height < _height)
            Array.Clear(_bgr);

        int stride = _width * 4;
        int offset = (_height - height) / 2 * stride + (_width - width) / 2 * 4;
        source.CopyPixels(new Int32Rect(0, 0, width, height), _bgr, stride, offset);
    }

    private void EncodeNv12()
    {
        int stride = _width * 4;
        int uv = _width * _height;
        for (int y = 0; y < _height; y += 2)
        {
            int top = y * stride;
            int bottom = top + stride;
            int luminance = y * _width;
            for (int x = 0; x < _width; x += 2)
            {
                int offset = x * 4;
                int first = top + offset;
                int second = bottom + offset;
                _nv12[luminance + x] = Luma(first);
                _nv12[luminance + x + 1] = Luma(first + 4);
                _nv12[luminance + _width + x] = Luma(second);
                _nv12[luminance + _width + x + 1] = Luma(second + 4);

                // Convert the mean color of each 2x2 block to limited-range BT.709 chroma.
                int blue = _bgr[first] + _bgr[first + 4] + _bgr[second] + _bgr[second + 4];
                int green = _bgr[first + 1] + _bgr[first + 5] + _bgr[second + 1] + _bgr[second + 5];
                int red = _bgr[first + 2] + _bgr[first + 6] + _bgr[second + 2] + _bgr[second + 6];
                _nv12[uv++] = (byte)(128 + ((112 * blue - 86 * green - 26 * red + 512) >> 10));
                _nv12[uv++] = (byte)(128 + ((112 * red - 102 * green - 10 * blue + 512) >> 10));
            }
        }
    }

    private byte Luma(int offset) =>
        (byte)(16 + ((16 * _bgr[offset] + 157 * _bgr[offset + 1] + 47 * _bgr[offset + 2] + 128) >> 8));

    [DllImport("ole32.dll", ExactSpelling = true)]
    private static extern int CoInitializeEx(nint reserved, uint concurrencyModel);

    [DllImport("ole32.dll", ExactSpelling = true)]
    private static extern void CoUninitialize();
}
