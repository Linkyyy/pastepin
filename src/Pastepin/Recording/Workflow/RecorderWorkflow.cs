using System;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using Microsoft.Win32;
using Pastepin.Capture;
using Pastepin.Core;

namespace Pastepin.Recording;

public enum RecordingTarget
{
    Region,
    Window,
    Display,
}

public static class RecorderWorkflow
{
    private static bool selectingTarget;
    private static RecordingControls? activeControls;
    private static Task? activeRecording;
    private static RecordingControls? savedControls;

    public static async Task StartAsync(RecordingTarget target)
    {
        if (activeControls is { } currentControls)
        {
            currentControls.Activate();
            return;
        }

        if (selectingTarget)
        {
            return;
        }

        selectingTarget = true;
        try
        {
            savedControls?.Close();
            savedControls = null;

            // Resolve the monitor at the moment the shortcut or tray action fires.
            PixelRect bounds = target == RecordingTarget.Display ? ScreenCapture.DisplayAtCursor() : default;
            var settings = new RecordingSettings(target);
            if (settings.ShowDialog() != true)
            {
                return;
            }

            var save = new SaveFileDialog
            {
                Title = "保存录制视频",
                Filter = "MP4 视频|*.mp4",
                DefaultExt = ".mp4",
                FileName = $"Pastepin-{DateTime.Now:yyyyMMdd-HHmmss}.mp4",
                InitialDirectory = Environment.GetFolderPath(Environment.SpecialFolder.MyVideos),
                AddExtension = true,
                OverwritePrompt = true,
            };
            if (save.ShowDialog() != true)
            {
                return;
            }

            bool replaceExisting = File.Exists(save.FileName);
            nint window = 0;
            switch (target)
            {
                case RecordingTarget.Region:
                    if (await SelectionOverlay.SelectAsync() is not { } selectedRegion)
                    {
                        return;
                    }

                    bounds = selectedRegion;
                    break;

                case RecordingTarget.Window:
                    if (await SelectionOverlay.SelectWindowAsync() is not { } selectedWindow)
                    {
                        return;
                    }

                    window = selectedWindow;
                    bounds = ScreenCapture.WindowBounds(window);
                    break;
            }

            if (bounds.Width < 16 || bounds.Height < 16)
            {
                MessageBox.Show("录制范围的宽度和高度至少需要 16 像素。", "Pastepin", MessageBoxButton.OK, MessageBoxImage.Information);
                return;
            }

            using var cancellation = new CancellationTokenSource();
            var controls = new RecordingControls(bounds, cancellation.Cancel);
            controls.Closed += (_, _) =>
            {
                if (savedControls == controls)
                {
                    savedControls = null;
                }
            };
            activeControls = controls;
            try
            {
                activeRecording = RecordAsync(controls, bounds, window, save.FileName, replaceExisting, settings.SystemAudio,
                    settings.Microphone, cancellation.Token);
                await activeRecording;
            }
            finally
            {
                if (controls != savedControls)
                {
                    controls.Dismiss();
                }

                activeControls = null;
                activeRecording = null;
            }
        }
        catch (Exception error)
        {
            MessageBox.Show(error.Message, "录制失败", MessageBoxButton.OK, MessageBoxImage.Error);
        }
        finally
        {
            selectingTarget = false;
        }
    }

    public static async Task StopAsync()
    {
        activeControls?.RequestStop();
        if (activeRecording is { } recording)
        {
            await recording;
        }
    }

    private static async Task RecordAsync(RecordingControls controls, PixelRect bounds, nint window, string path,
        bool replaceExisting, bool systemAudio, bool microphone, CancellationToken cancellation)
    {
        controls.Show();
        try
        {
            for (int seconds = 3; seconds > 0; seconds--)
            {
                controls.ShowCountdown(seconds);
                await Task.Delay(TimeSpan.FromSeconds(1), cancellation);
            }
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            return;
        }

        controls.ShowStarting();
        var session = new RecordingSession(bounds, window, path, replaceExisting, systemAudio, microphone, cancellation);
        await Task.WhenAny(session.Started, session.Completion);
        if (session.Started.IsCompletedSuccessfully && !cancellation.IsCancellationRequested)
        {
            controls.ShowRecording(session);
        }

        RecordingResult result = await session.Completion;
        if (result.Path is { } savedPath)
        {
            controls.ShowSaved(savedPath, result.Warning);
            savedControls = controls;
        }
    }
}
