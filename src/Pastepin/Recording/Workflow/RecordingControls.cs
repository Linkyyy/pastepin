using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Threading;
using Pastepin.Capture;
using Pastepin.Core;

namespace Pastepin.Recording;

internal sealed class RecordingControls : Window
{
    private readonly PixelRect recordingBounds;
    private readonly Action stopRecording;
    private readonly DispatcherTimer timer;
    private readonly TextBlock status = new() { FontWeight = FontWeights.SemiBold };
    private readonly TextBlock duration = new() { Margin = new Thickness(0, 6, 0, 0) };
    private readonly TextBlock notice = new()
    {
        TextWrapping = TextWrapping.Wrap,
        Margin = new Thickness(0, 8, 0, 0),
        Visibility = Visibility.Collapsed,
    };
    private readonly TextBox savedPath = new()
    {
        IsReadOnly = true,
        TextWrapping = TextWrapping.Wrap,
        Margin = new Thickness(0, 8, 0, 0),
        MaxHeight = 100,
        VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
        Visibility = Visibility.Collapsed,
    };
    private readonly Button pause = MakeButton("暂停");
    private readonly Button stop = MakeButton("取消");
    private readonly Button openFolder = MakeButton("打开文件夹");
    private RecordingSession? session;
    private bool closingAllowed;
    private bool stopping;
    private bool paused;

    public RecordingControls(PixelRect recordingBounds, Action stopRecording)
    {
        this.recordingBounds = recordingBounds;
        this.stopRecording = stopRecording;

        Title = "Pastepin 录制";
        Width = 300;
        SizeToContent = SizeToContent.Height;
        ResizeMode = ResizeMode.NoResize;
        Topmost = true;
        ShowActivated = false;
        ShowInTaskbar = false;

        timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(250) };
        timer.Tick += (_, _) => UpdateElapsed();
        SourceInitialized += (_, _) => ScreenCapture.ExcludeWindowFromCapture(this);
        Loaded += (_, _) => PlaceOutsideCapture();
        Closed += (_, _) => timer.Stop();

        AutomationProperties.SetName(savedPath, "保存位置");
        pause.Visibility = Visibility.Collapsed;
        pause.Click += (_, _) => TogglePause();
        stop.Click += (_, _) =>
        {
            if (closingAllowed)
            {
                Close();
            }
            else
            {
                RequestStop();
            }
        };
        openFolder.Visibility = Visibility.Collapsed;
        openFolder.Click += (_, _) => OpenFolder();

        var buttons = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            HorizontalAlignment = HorizontalAlignment.Right,
            Margin = new Thickness(0, 12, 0, 0),
        };
        buttons.Children.Add(pause);
        buttons.Children.Add(openFolder);
        buttons.Children.Add(stop);

        var layout = new StackPanel { Margin = new Thickness(16) };
        layout.Children.Add(status);
        layout.Children.Add(duration);
        layout.Children.Add(notice);
        layout.Children.Add(savedPath);
        layout.Children.Add(buttons);
        Content = layout;
    }

    public void ShowCountdown(int seconds)
    {
        status.Text = $"将在 {seconds} 秒后开始录制";
        duration.Text = "00:00:00";
    }

    public void ShowStarting()
    {
        status.Text = "正在启动录制…";
    }

    public void ShowRecording(RecordingSession currentSession)
    {
        session = currentSession;
        stop.Content = "停止";
        pause.Visibility = Visibility.Visible;
        status.Text = "正在录制";
        UpdateElapsed();
        timer.Start();
    }

    public void RequestStop()
    {
        if (closingAllowed || stopping)
        {
            return;
        }

        stopping = true;
        stop.IsEnabled = false;
        pause.IsEnabled = false;
        status.Text = session is null ? "正在取消…" : "正在保存视频…";
        stopRecording();
    }

    public void ShowSaved(string path, string? warning)
    {
        UpdateElapsed();
        timer.Stop();
        closingAllowed = true;
        session = null;
        status.Text = "视频已保存";
        savedPath.Text = path;
        savedPath.Visibility = Visibility.Visible;
        if (warning is not null)
        {
            notice.Text = warning;
            notice.Visibility = Visibility.Visible;
        }

        pause.Visibility = Visibility.Collapsed;
        openFolder.Visibility = Visibility.Visible;
        stop.Content = "关闭";
        stop.IsEnabled = true;
        Dispatcher.InvokeAsync(PlaceOutsideCapture, DispatcherPriority.Loaded);
    }

    public void Dismiss()
    {
        closingAllowed = true;
        Close();
    }

    protected override void OnClosing(CancelEventArgs e)
    {
        if (!closingAllowed)
        {
            e.Cancel = true;
            RequestStop();
        }

        base.OnClosing(e);
    }

    private void TogglePause()
    {
        if (session is not { } currentSession || stopping)
        {
            return;
        }

        paused = !paused;
        currentSession.SetPaused(paused);
        pause.Content = paused ? "继续" : "暂停";
        status.Text = paused ? "录制已暂停" : "正在录制";
    }

    private void UpdateElapsed()
    {
        if (session is { } currentSession)
        {
            TimeSpan elapsed = currentSession.Elapsed;
            duration.Text = string.Create(CultureInfo.InvariantCulture, $"{(int)elapsed.TotalHours:00}:{elapsed.Minutes:00}:{elapsed.Seconds:00}");
        }
    }

    private void OpenFolder()
    {
        try
        {
            string? folder = Path.GetDirectoryName(savedPath.Text);
            if (folder is not null)
            {
                using var explorer = Process.Start(new ProcessStartInfo(folder) { UseShellExecute = true });
            }
        }
        catch (Exception error) when (error is Win32Exception or InvalidOperationException)
        {
            MessageBox.Show(this, error.Message, "无法打开文件夹", MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    private void PlaceOutsideCapture()
    {
        if (IsVisible)
        {
            ToolbarPlacement.TryPlaceOutside(this, recordingBounds);
        }
    }

    private static Button MakeButton(string label) => new()
    {
        Content = label,
        Margin = new Thickness(8, 0, 0, 0),
        Padding = new Thickness(14, 5, 14, 5),
    };
}
