using System;
using System.Runtime.InteropServices;
using NAudio.MediaFoundation;

namespace Pastepin.Recording.Backend;

internal sealed class Mp4Sink : IDisposable
{
    // Video attribute GUIDs and FourCC media subtypes from the Windows SDK (mfapi.h).
    private static readonly Guid H264 = new("34363248-0000-0010-8000-00aa00389b71");
    private static readonly Guid Nv12 = new("3231564e-0000-0010-8000-00aa00389b71");
    private static readonly Guid FrameSize = new("1652c33d-d6b2-4012-b834-72030849a37d");
    private static readonly Guid FrameRate = new("c459a2e8-3d2c-4e44-b132-fee5156c7bb0");
    private static readonly Guid PixelAspectRatio = new("c6376a1e-8d0a-4027-be45-6d9a0ad39bb6");
    private static readonly Guid InterlaceMode = new("e2724bb8-e676-4806-b4b2-a8d6efb44ccd");
    private static readonly Guid DefaultStride = new("644b4e48-1e02-4516-b0eb-c01ca9d49ac6");
    private static readonly Guid SampleSize = new("dad3ab78-1990-408b-bce2-eba673dacc10");
    private static readonly Guid YuvMatrix = new("3e23d450-2c75-4d25-a00e-b91670d12327");
    private static readonly Guid NominalRange = new("c21b8ee5-b956-4071-8daf-325edf5cab11");

    private readonly IMFSinkWriter _writer;
    private readonly int _videoStream;
    private readonly int _audioStream = -1;
    private bool _disposed;

    internal Mp4Sink(string path, int width, int height, int fps, bool withAudio)
    {
        MediaFoundationInterop.MFStartup(MediaFoundationInterop.MF_VERSION);
        try
        {
            try
            {
                _writer = Open(path, width, height, fps, withAudio, useHardware: true, out _videoStream, out _audioStream);
            }
            catch (COMException)
            {
                _writer = Open(path, width, height, fps, withAudio, useHardware: false, out _videoStream, out _audioStream);
            }
        }
        catch
        {
            MediaFoundationInterop.MFShutdown();
            throw;
        }
    }

    internal void WriteVideo(byte[] frame, long start, long end) =>
        WriteSample(_videoStream, frame, frame.Length, start, end);

    internal void WriteAudio(byte[] pcm, int length, long start, long end) =>
        WriteSample(_audioStream, pcm, length, start, end);

    internal void Finish() => _writer.DoFinalize();

    public void Dispose()
    {
        if (_disposed)
            return;

        _disposed = true;
        try
        {
            Marshal.ReleaseComObject(_writer);
        }
        finally
        {
            MediaFoundationInterop.MFShutdown();
        }
    }

    private static IMFSinkWriter Open(string path, int width, int height, int fps, bool withAudio,
        bool useHardware, out int videoStream, out int audioStream)
    {
        var attributes = MediaFoundationApi.CreateAttributes(1);
        IMFSinkWriter writer;
        try
        {
            attributes.SetUINT32(MediaFoundationAttributes.MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, useHardware ? 1 : 0);
            MediaFoundationInterop.MFCreateSinkWriterFromURL(path, null, attributes, out writer);
        }
        finally
        {
            Marshal.ReleaseComObject(attributes);
        }

        try
        {
            videoStream = AddVideoStream(writer, width, height, fps);
            audioStream = withAudio ? AddAudioStream(writer) : -1;
            writer.BeginWriting();
            return writer;
        }
        catch
        {
            Marshal.ReleaseComObject(writer);
            throw;
        }
    }

    private static int AddVideoStream(IMFSinkWriter writer, int width, int height, int fps)
    {
        var output = MediaFoundationApi.CreateMediaType();
        try
        {
            SetVideoFormat(output, H264, width, height, fps);
            output.SetUINT32(MediaFoundationAttributes.MF_MT_AVG_BITRATE,
                Math.Clamp(width * height * fps / 12, 400_000, 12_000_000));
            writer.AddStream(output, out int stream);

            var input = MediaFoundationApi.CreateMediaType();
            try
            {
                SetVideoFormat(input, Nv12, width, height, fps);
                input.SetUINT32(DefaultStride, width);
                input.SetUINT32(MediaFoundationAttributes.MF_MT_FIXED_SIZE_SAMPLES, 1);
                input.SetUINT32(SampleSize, width * height * 3 / 2);
                writer.SetInputMediaType(stream, input, null);
                return stream;
            }
            finally
            {
                Marshal.ReleaseComObject(input);
            }
        }
        finally
        {
            Marshal.ReleaseComObject(output);
        }
    }

    private static void SetVideoFormat(IMFMediaType type, Guid subtype, int width, int height, int fps)
    {
        type.SetGUID(MediaFoundationAttributes.MF_MT_MAJOR_TYPE, MediaTypes.MFMediaType_Video);
        type.SetGUID(MediaFoundationAttributes.MF_MT_SUBTYPE, subtype);
        type.SetUINT64(FrameSize, Pair(width, height));
        type.SetUINT64(FrameRate, Pair(fps, 1));
        type.SetUINT64(PixelAspectRatio, Pair(1, 1));
        type.SetUINT32(InterlaceMode, 2); // Progressive.
        type.SetUINT32(YuvMatrix, 1); // BT.709.
        type.SetUINT32(NominalRange, 2); // Studio range.
    }

    private static long Pair(int high, int low) => ((long)high << 32) | (uint)low;

    private static int AddAudioStream(IMFSinkWriter writer)
    {
        var output = MediaFoundationApi.CreateMediaType();
        try
        {
            output.SetGUID(MediaFoundationAttributes.MF_MT_MAJOR_TYPE, MediaTypes.MFMediaType_Audio);
            output.SetGUID(MediaFoundationAttributes.MF_MT_SUBTYPE, AudioSubtypes.MFAudioFormat_AAC);
            output.SetUINT32(MediaFoundationAttributes.MF_MT_AUDIO_NUM_CHANNELS, WasapiEndpoint.Channels);
            output.SetUINT32(MediaFoundationAttributes.MF_MT_AUDIO_SAMPLES_PER_SECOND, WasapiEndpoint.SampleRate);
            output.SetUINT32(MediaFoundationAttributes.MF_MT_AUDIO_BITS_PER_SAMPLE, WasapiEndpoint.BitsPerSample);
            output.SetUINT32(MediaFoundationAttributes.MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16_000);
            writer.AddStream(output, out int stream);

            var input = MediaFoundationApi.CreateMediaTypeFromWaveFormat(WasapiEndpoint.Format);
            try
            {
                writer.SetInputMediaType(stream, input, null);
                return stream;
            }
            finally
            {
                Marshal.ReleaseComObject(input);
            }
        }
        finally
        {
            Marshal.ReleaseComObject(output);
        }
    }

    private void WriteSample(int index, byte[] data, int length, long start, long end)
    {
        var buffer = MediaFoundationApi.CreateMemoryBuffer(length);
        try
        {
            buffer.Lock(out var address, out _, out _);
            try
            {
                Marshal.Copy(data, 0, address, length);
            }
            finally
            {
                buffer.Unlock();
            }
            buffer.SetCurrentLength(length);

            var sample = MediaFoundationApi.CreateSample();
            try
            {
                sample.AddBuffer(buffer);
                sample.SetSampleTime(start);
                sample.SetSampleDuration(end - start);
                _writer.WriteSample(index, sample);
            }
            finally
            {
                Marshal.ReleaseComObject(sample);
            }
        }
        finally
        {
            Marshal.ReleaseComObject(buffer);
        }
    }
}
