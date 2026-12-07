using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Media.Imaging;
using Pastepin.Capture;
using Pastepin.Core;
using Pastepin.Recording.Backend;

namespace Pastepin.Recording;

internal readonly record struct RecordingResult(string? Path, string? Warning);

internal sealed class RecordingSession
{
    private const int FramesPerSecond = 30;

    private readonly TaskCompletionSource started = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private readonly Stopwatch activeTime = new();
    private readonly object clockLock = new();
    private int pauseRequested;

    public RecordingSession(PixelRect bounds, nint window, string outputPath, bool replaceExisting, bool systemAudio, bool microphone,
        CancellationToken cancellation)
    {
        Completion = Task.Factory.StartNew(
            () => Record(bounds, window, outputPath, replaceExisting, systemAudio, microphone, cancellation),
            CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default);
    }

    public Task Started => started.Task;

    public Task<RecordingResult> Completion { get; }

    public TimeSpan Elapsed
    {
        get
        {
            lock (clockLock)
            {
                return activeTime.Elapsed;
            }
        }
    }

    public void SetPaused(bool paused)
    {
        Volatile.Write(ref pauseRequested, paused ? 1 : 0);
    }

    private RecordingResult Record(PixelRect bounds, nint window, string outputPath, bool replaceExisting, bool systemAudio, bool microphone,
        CancellationToken cancellation)
    {
        if (cancellation.IsCancellationRequested)
        {
            return default;
        }

        double scale = Math.Min(1, Math.Min(1920d / bounds.Width, 1080d / bounds.Height));
        int width = Math.Max(64, (int)(bounds.Width * scale) & ~1);
        int height = Math.Max(64, (int)(bounds.Height * scale) & ~1);
        string pendingPath = Path.Combine(Path.GetDirectoryName(outputPath)!, $".Pastepin-{Guid.NewGuid():N}.mp4");
        bool completeFile = false;
        string? warning = null;

        try
        {
            using (var encoder = new RecordingEncoder(pendingPath, width, height, FramesPerSecond, systemAudio, microphone))
            {
                bool hasFrames = CaptureFrames(encoder, bounds, window, cancellation, out warning);
                if (!hasFrames)
                {
                    return default;
                }

                encoder.Finish();
                completeFile = true;
            }

            try
            {
                File.Move(pendingPath, outputPath, overwrite: replaceExisting);
                return new RecordingResult(outputPath, warning);
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                string locationWarning = $"无法移动到所选文件名（{error.Message}）。视频已保存在下方位置。";
                return new RecordingResult(pendingPath, warning is null ? locationWarning : $"{warning}\n{locationWarning}");
            }
        }
        finally
        {
            if (!completeFile)
            {
                DeleteIncompleteFile(pendingPath);
            }
        }
    }

    private bool CaptureFrames(RecordingEncoder encoder, PixelRect bounds, nint window, CancellationToken cancellation,
        out string? warning)
    {
        warning = null;
        bool paused = false;
        bool hasFrames = false;
        long interval = Stopwatch.Frequency / FramesPerSecond;
        long nextFrame = Stopwatch.GetTimestamp();

        try
        {
            while (!cancellation.IsCancellationRequested)
            {
                bool requested = Volatile.Read(ref pauseRequested) != 0;
                if (requested != paused)
                {
                    paused = requested;
                    if (paused)
                    {
                        encoder.Pause();
                        StopClock();
                    }
                    else
                    {
                        encoder.Resume();
                        StartClock();
                        nextFrame = Stopwatch.GetTimestamp();
                    }
                }

                if (paused)
                {
                    cancellation.WaitHandle.WaitOne(20);
                    continue;
                }

                long now = Stopwatch.GetTimestamp();
                if (now < nextFrame)
                {
                    double remaining = (nextFrame - now) * 1000d / Stopwatch.Frequency;
                    cancellation.WaitHandle.WaitOne(Math.Max(1, (int)Math.Ceiling(remaining)));
                    continue;
                }

                BitmapSource frame;
                try
                {
                    frame = window == 0 ? ScreenCapture.Capture(bounds) : ScreenCapture.CaptureWindow(window);
                }
                catch (Exception error) when (hasFrames && error is (InvalidOperationException or Win32Exception or ArgumentOutOfRangeException))
                {
                    warning = $"无法继续采集目标。已保存到中断前的录制内容。{error.Message}";
                    break;
                }

                encoder.WriteFrame(frame);
                if (!hasFrames)
                {
                    hasFrames = true;
                    StartClock();
                    started.TrySetResult();
                }

                // Keep the next frame on the 30 fps schedule, even when capture stalls.
                long afterFrame = Stopwatch.GetTimestamp();
                nextFrame += interval;
                if (nextFrame < afterFrame - interval)
                {
                    nextFrame = afterFrame;
                }
            }

            return hasFrames;
        }
        finally
        {
            StopClock();
        }
    }

    private void StartClock()
    {
        lock (clockLock)
        {
            activeTime.Start();
        }
    }

    private void StopClock()
    {
        lock (clockLock)
        {
            activeTime.Stop();
        }
    }

    private static void DeleteIncompleteFile(string path)
    {
        try
        {
            File.Delete(path);
        }
        catch (IOException)
        {
            // Keep the original encoding error when cleanup also fails.
        }
        catch (UnauthorizedAccessException)
        {
            // Keep the original encoding error when cleanup also fails.
        }
    }
}
