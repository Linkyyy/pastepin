using System;
using System.IO;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Pastepin.Capture;
using Pastepin.Core;
using Pastepin.Editor;

namespace Pastepin.Scrolling;

public sealed class ScrollCapture : Window
{
    private readonly PixelRect _region;
    private readonly DispatcherTimer _timer;
    private readonly TextBlock _status;
    private readonly Button _pause;
    private readonly Button _undo;
    private readonly Button _preview;
    private readonly Button _save;
    private ScrollStitcher? _stitcher;
    private Task? _pollTask;
    private byte[]? _pendingThumbnail;
    private byte[]? _lastThumbnail;
    private bool _capturing;
    private bool _working;
    private bool _limitReached;
    private bool _closed;
    private bool _excludedFromCapture;
    private int _segments;

    public ScrollCapture(PixelRect region)
    {
        _region = region;
        Title = "滚动长截图";
        Width = 348;
        Height = 162;
        ResizeMode = ResizeMode.NoResize;
        WindowStartupLocation = WindowStartupLocation.Manual;
        ShowActivated = false;
        Topmost = true;
        Opacity = 0;

        _status = new TextBlock
        {
            TextWrapping = TextWrapping.Wrap,
            FontSize = 13,
            Margin = new Thickness(0, 0, 0, 10),
            Text = "正在读取选区…"
        };
        _pause = CreateButton("暂停", ToggleCapture);
        _undo = CreateButton("撤销一段", async (_, _) => await UndoAsync());
        _preview = CreateButton("预览", async (_, _) => await PreviewAsync());
        _save = CreateButton("保存 PNG", async (_, _) => await SaveAsync());
        var actions = new StackPanel { Orientation = Orientation.Horizontal };
        actions.Children.Add(_pause);
        actions.Children.Add(_undo);
        actions.Children.Add(_preview);
        actions.Children.Add(_save);
        var panel = new DockPanel
        {
            Margin = new Thickness(12),
            LastChildFill = true
        };
        DockPanel.SetDock(actions, Dock.Bottom);
        panel.Children.Add(actions);
        panel.Children.Add(_status);
        Content = panel;

        _timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(220) };
        _timer.Tick += Poll;
        UpdateControls();
        Loaded += Initialize;
        Closed += (_, _) =>
        {
            _closed = true;
            _timer.Stop();
            _timer.Tick -= Poll;
        };
    }

    private async void Initialize(object sender, RoutedEventArgs e)
    {
        Loaded -= Initialize;
        try
        {
            bool outsideRegion = ToolbarPlacement.TryPlaceOutside(this, _region);
            _excludedFromCapture = ScreenCapture.ExcludeWindowFromCapture(this);
            Opacity = 1;
            if (!outsideRegion && !_excludedFromCapture)
            {
                _status.Text = "控制条与选区重叠。请关闭后重新选择较小的内容区。";
                return;
            }

            await Task.Delay(150);
            if (_closed)
                return;

            var initial = await Task.Run(() =>
            {
                var source = ScreenCapture.Capture(_region);
                return (
                    Stitcher: new ScrollStitcher(_region.Width, _region.Height, ReadPixels(source)),
                    Thumbnail: ReadThumbnail(source));
            });
            if (_closed)
                return;

            _stitcher = initial.Stitcher;
            _lastThumbnail = initial.Thumbnail;
            _segments = 1;
            ResumeCapture();
        }
        catch (Exception error)
        {
            if (!_closed)
            {
                Opacity = 1;
                _status.Text = $"无法开始长截图。{error.Message}";
            }
        }
    }

    private async void Poll(object? sender, EventArgs e)
    {
        if (!_capturing || _pollTask is not null || _stitcher is null)
            return;
        if (!_excludedFromCapture && !ToolbarPlacement.IsOutside(this, _region))
        {
            PauseCapture("请将控制条移到选区外，再继续采集。");
            return;
        }

        _pollTask = ObserveAsync(_stitcher);
        try
        {
            await _pollTask;
        }
        finally
        {
            _pollTask = null;
        }
    }

    private async Task ObserveAsync(ScrollStitcher stitcher)
    {
        try
        {
            var frame = await Task.Run(() =>
            {
                var source = ScreenCapture.Capture(_region);
                return (Source: source, Thumbnail: ReadThumbnail(source));
            });
            if (_closed || !_capturing)
                return;

            if (Similar(_lastThumbnail, frame.Thumbnail))
            {
                _pendingThumbnail = null;
                return;
            }
            if (!Similar(_pendingThumbnail, frame.Thumbnail))
            {
                _pendingThumbnail = frame.Thumbnail;
                return;
            }

            _pendingThumbnail = null;
            var result = await Task.Run(() => stitcher.AddFrame(ReadPixels(frame.Source)));
            if (_closed)
                return;

            switch (result)
            {
                case StitchResult.Added:
                    _segments++;
                    _lastThumbnail = frame.Thumbnail;
                    if (_capturing)
                        _status.Text = $"{stitcher.Height:N0} 像素高。继续向下滚动。";
                    break;
                case StitchResult.Duplicate:
                    _lastThumbnail = frame.Thumbnail;
                    break;
                case StitchResult.Unreliable:
                    PauseCapture("拼接已暂停。请向上滚回有重叠的位置，再继续采集。");
                    break;
                case StitchResult.LimitReached:
                    _limitReached = true;
                    PauseCapture("已达长图大小上限。可以保存已拼接的部分。");
                    break;
            }
            UpdateControls();
        }
        catch (Exception error)
        {
            if (!_closed)
                PauseCapture($"采集暂停。{error.Message}");
        }
    }

    private void ToggleCapture(object sender, RoutedEventArgs e)
    {
        if (_capturing)
            PauseCapture("采集已暂停。");
        else
            ResumeCapture();
    }

    private void ResumeCapture()
    {
        _pendingThumbnail = null;
        _capturing = true;
        _status.ToolTip = null;
        _status.Text = $"{_stitcher!.Height:N0} 像素高。在选区内向下滚动。";
        _timer.Start();
        UpdateControls();
    }

    private void PauseCapture(string message)
    {
        _capturing = false;
        _timer.Stop();
        _status.Text = message;
        UpdateControls();
    }

    private Task UndoAsync() => WhilePausedAsync(stitcher =>
    {
        if (stitcher.Undo())
        {
            _segments--;
            _limitReached = false;
            _lastThumbnail = null;
            _status.Text = $"{stitcher.Height:N0} 像素高。已撤销，请滚回上一段再继续。";
        }
        return Task.CompletedTask;
    });

    private Task PreviewAsync() => WhilePausedAsync(async stitcher =>
    {
        var image = await Task.Run(() => Render(stitcher));
        if (_closed)
            return;

        var dialog = new Window
        {
            Owner = this,
            Title = $"长截图预览 · {image.PixelWidth:N0} × {image.PixelHeight:N0}",
            Width = 620,
            Height = 680,
            WindowStartupLocation = WindowStartupLocation.CenterScreen,
            Content = new ScrollViewer
            {
                HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
                VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
                Content = new Image { Source = image, Stretch = Stretch.Uniform }
            }
        };
        dialog.ShowDialog();
    });

    private Task SaveAsync() => WhilePausedAsync(async stitcher =>
    {
        var image = await Task.Run(() => Render(stitcher));
        if (_closed)
            return;

        var path = ImageFile.Save(this, image, pngOnly: true);
        if (path is not null)
        {
            _status.Text = $"已保存 {Path.GetFileName(path)}";
            _status.ToolTip = path;
        }
    });

    private async Task WhilePausedAsync(Func<ScrollStitcher, Task> action)
    {
        if (_stitcher is null || _working)
            return;

        _working = true;
        PauseCapture("采集已暂停。");
        try
        {
            if (_pollTask is not null)
                await _pollTask;
            if (!_closed)
                await action(_stitcher);
        }
        catch (Exception error)
        {
            if (!_closed)
                _status.Text = $"长截图操作失败。{error.Message}";
        }
        finally
        {
            _working = false;
            if (!_closed)
                UpdateControls();
        }
    }

    private void UpdateControls()
    {
        bool ready = _stitcher is not null && !_working;
        _pause.Content = _capturing ? "暂停" : "继续";
        _pause.IsEnabled = ready && !_limitReached;
        _undo.IsEnabled = ready && _segments > 1;
        _preview.IsEnabled = ready;
        _save.IsEnabled = ready;
    }

    private static Button CreateButton(string text, RoutedEventHandler action)
    {
        var button = new Button
        {
            Content = text,
            Margin = new Thickness(0, 0, 7, 0),
            Padding = new Thickness(9, 4, 9, 4),
            MinHeight = 30
        };
        button.Click += action;
        return button;
    }

    private static byte[] ReadPixels(BitmapSource source)
    {
        var converted = new FormatConvertedBitmap(source, PixelFormats.Bgra32, null, 0);
        int stride = checked(converted.PixelWidth * 4);
        var pixels = new byte[checked(stride * converted.PixelHeight)];
        converted.CopyPixels(pixels, stride, 0);
        return pixels;
    }

    private static byte[] ReadThumbnail(BitmapSource source)
    {
        const int thumbnailSize = 128;
        // Sample twice before stitching so capture during scrolling can settle.
        // Keep the longer dimension bounded and both sample dimensions at least one pixel.
        int reference = Math.Max(source.PixelWidth, source.PixelHeight);
        double scale = Math.Min(1, (double)thumbnailSize / reference);
        double scaleX = Math.Max(scale, 1.0 / source.PixelWidth);
        double scaleY = Math.Max(scale, 1.0 / source.PixelHeight);
        var thumbnail = new TransformedBitmap(source, new ScaleTransform(scaleX, scaleY));
        var gray = new FormatConvertedBitmap(thumbnail, PixelFormats.Gray8, null, 0);
        var pixels = new byte[gray.PixelWidth * gray.PixelHeight];
        gray.CopyPixels(pixels, gray.PixelWidth, 0);
        return pixels;
    }

    private static bool Similar(byte[]? previous, byte[] current)
    {
        if (previous is null || previous.Length != current.Length)
            return false;

        int changesRemaining = Math.Max(1, current.Length / 250);
        for (int index = 0; index < current.Length; index++)
        {
            if (Math.Abs(previous[index] - current[index]) > 3 && --changesRemaining == 0)
                return false;
        }
        return true;
    }

    private static BitmapSource Render(ScrollStitcher stitcher)
    {
        var bitmap = BitmapSource.Create(
            stitcher.Width, stitcher.Height, 96, 96, PixelFormats.Bgra32,
            null, stitcher.Render(), stitcher.Width * 4);
        bitmap.Freeze();
        return bitmap;
    }
}
