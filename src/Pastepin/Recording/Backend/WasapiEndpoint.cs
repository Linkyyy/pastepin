using System;
using System.Buffers;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using NAudio.CoreAudioApi;
using NAudio.Wave;

namespace Pastepin.Recording.Backend;

internal sealed class WasapiEndpoint : IDisposable
{
    internal const int SampleRate = 48_000;
    internal const int Channels = 2;
    internal const int BitsPerSample = 16;
    internal static WaveFormat Format { get; } = new(SampleRate, BitsPerSample, Channels);

    private readonly AudioClient _client;
    private readonly AudioCaptureClient _capture;
    private readonly Queue<AudioPacket> _packets = new();
    private long? _nextCaptureFrame;
    private bool _running;

    internal WasapiEndpoint(MMDeviceEnumerator devices, bool loopback)
    {
        using var device = devices.GetDefaultAudioEndpoint(loopback ? DataFlow.Render : DataFlow.Capture, Role.Multimedia);
        _client = device.AudioClient;
        var flags = AudioClientStreamFlags.AutoConvertPcm | AudioClientStreamFlags.SrcDefaultQuality;
        if (loopback)
            flags |= AudioClientStreamFlags.Loopback;

        try
        {
            // Request shared-mode conversion to the same format for both endpoints.
            _client.Initialize(AudioClientShareMode.Shared, flags, TimeSpan.TicksPerSecond, 0, Format, Guid.Empty);
            _capture = _client.AudioCaptureClient;
        }
        catch
        {
            _client.Dispose();
            throw;
        }
    }

    internal static long FrameAt(long qpcTime) =>
        qpcTime / TimeSpan.TicksPerSecond * SampleRate +
        qpcTime % TimeSpan.TicksPerSecond * SampleRate / TimeSpan.TicksPerSecond;

    internal void Start()
    {
        _client.Start();
        _running = true;
    }

    internal void Collect(long now)
    {
        while (_capture.GetNextPacketSize() > 0)
        {
            var pointer = _capture.GetBuffer(out var frames, out var flags, out _, out var qpcTime);
            try
            {
                // WASAPI packet timestamps and the video capture clock are both based on QPC.
                long firstFrame = FrameAt(qpcTime);
                if (qpcTime <= 0 || flags.HasFlag(AudioClientBufferFlags.TimestampError))
                    firstFrame = _nextCaptureFrame ?? FrameAt(now) - frames;
                else if (_nextCaptureFrame is { } expected &&
                         !flags.HasFlag(AudioClientBufferFlags.DataDiscontinuity) &&
                         Math.Abs(firstFrame - expected) < SampleRate / 1_000)
                    firstFrame = expected;

                _nextCaptureFrame = firstFrame + frames;
                if (flags.HasFlag(AudioClientBufferFlags.Silent))
                    continue;

                int sampleCount = frames * Channels;
                var samples = ArrayPool<short>.Shared.Rent(sampleCount);
                try
                {
                    Marshal.Copy(pointer, samples, 0, sampleCount);
                    _packets.Enqueue(new AudioPacket(firstFrame, frames, samples));
                }
                catch
                {
                    ArrayPool<short>.Shared.Return(samples);
                    throw;
                }
            }
            finally
            {
                _capture.ReleaseBuffer(frames);
            }
        }
    }

    internal void Mix(long startFrame, long endFrame, Span<int> output)
    {
        long nextFrame = startFrame;
        while (_packets.TryPeek(out var packet) && packet.StartFrame < endFrame)
        {
            long start = Math.Max(nextFrame, packet.StartFrame);
            long end = Math.Min(endFrame, packet.EndFrame);
            if (start < end)
            {
                int sampleCount = (int)(end - start) * Channels;
                int sourceIndex = (int)(start - packet.StartFrame) * Channels;
                int targetIndex = (int)(start - startFrame) * Channels;
                for (int i = 0; i < sampleCount; i++)
                    output[targetIndex + i] += packet.Samples[sourceIndex + i];

                nextFrame = end;
            }

            if (packet.EndFrame > endFrame)
                break;

            ArrayPool<short>.Shared.Return(_packets.Dequeue().Samples);
        }
    }

    internal void Stop()
    {
        if (!_running)
            return;

        _client.Stop();
        _running = false;
        _client.Reset();
        ClearPackets();
    }

    public void Dispose()
    {
        // Releasing the audio client destroys the stream, including when its device is unplugged.
        ClearPackets();
        _client.Dispose();
    }

    private void ClearPackets()
    {
        while (_packets.TryDequeue(out var packet))
            ArrayPool<short>.Shared.Return(packet.Samples);

        _nextCaptureFrame = null;
    }

    private readonly record struct AudioPacket(long StartFrame, int Frames, short[] Samples)
    {
        internal long EndFrame => StartFrame + Frames;
    }
}
