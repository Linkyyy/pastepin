using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Shapes;
using ArrowShape = System.Windows.Shapes.Path;

namespace Pastepin.Editor;

public sealed class ScreenshotEditor : Window
{
    private enum Tool
    {
        Crop,
        Arrow,
        Text,
        Mosaic
    }

    private readonly Canvas _artboard = new() { Background = Brushes.Transparent, ClipToBounds = true, Focusable = true };
    private readonly Image _preview = new() { Stretch = Stretch.Fill, IsHitTestVisible = false };
    private readonly Rectangle _outline = new()
    {
        Stroke = Brushes.White,
        Fill = new SolidColorBrush(Color.FromArgb(64, 24, 143, 228)),
        StrokeThickness = 2d,
        StrokeDashArray = [4, 3],
        IsHitTestVisible = false,
        Visibility = Visibility.Collapsed
    };
    private readonly ArrowShape _arrowGuide = new()
    {
        Stroke = RasterEdits.ArrowBrush,
        StrokeLineJoin = PenLineJoin.Round,
        IsHitTestVisible = false,
        Visibility = Visibility.Collapsed
    };
    private readonly TextBox _entry = new() { MinWidth = 230, VerticalContentAlignment = VerticalAlignment.Center };
    private readonly StackPanel _textControls = new() { Orientation = Orientation.Horizontal, Visibility = Visibility.Collapsed };
    private readonly Button _undo = MakeButton("撤销", "撤销最后一次编辑（Ctrl+Z）");
    private readonly Button _copy = MakeButton("复制", "复制到剪贴板（Ctrl+C）");
    private readonly TextBlock _dimensions = new();
    private readonly TextBlock _status = new() { TextWrapping = TextWrapping.Wrap };

    private BitmapSource _image;
    private BitmapSource? _previousImage;
    private Tool _tool;
    private Point? _dragStart;

    public ScreenshotEditor(BitmapSource source)
    {
        _image = source;
        Title = "Pastepin 截图编辑";
        Width = 1040;
        Height = 760;
        MinWidth = 520;
        MinHeight = 360;
        WindowStartupLocation = WindowStartupLocation.CenterScreen;

        var panel = new DockPanel();
        var controls = new StackPanel { Margin = new Thickness(10, 8, 10, 4) };
        var toolbar = new WrapPanel();
        toolbar.Children.Add(MakeTool("裁剪", Tool.Crop));
        toolbar.Children.Add(MakeTool("箭头", Tool.Arrow));
        toolbar.Children.Add(MakeTool("文字", Tool.Text));
        toolbar.Children.Add(MakeTool("马赛克", Tool.Mosaic));
        toolbar.Children.Add(_undo);
        toolbar.Children.Add(_copy);
        var save = MakeButton("另存为", "保存 PNG 或 JPEG（Ctrl+S）");
        toolbar.Children.Add(save);
        controls.Children.Add(toolbar);

        var textLabel = new Label { Content = "文字", Target = _entry, Padding = new Thickness(0, 4, 8, 4) };
        _textControls.Children.Add(textLabel);
        _textControls.Children.Add(_entry);
        controls.Children.Add(_textControls);
        _undo.IsEnabled = false;
        _undo.Click += (_, _) => Undo();
        _copy.Click += async (_, _) => await CopyAsync();
        save.Click += (_, _) => Save();
        DockPanel.SetDock(controls, Dock.Top);
        panel.Children.Add(controls);

        var footer = new DockPanel { Margin = new Thickness(12, 8, 12, 10) };
        _dimensions.Margin = new Thickness(16, 0, 0, 0);
        DockPanel.SetDock(_dimensions, Dock.Right);
        footer.Children.Add(_dimensions);
        footer.Children.Add(_status);
        DockPanel.SetDock(footer, Dock.Bottom);
        panel.Children.Add(footer);

        _artboard.Children.Add(_preview);
        _artboard.Children.Add(_outline);
        _artboard.Children.Add(_arrowGuide);
        _artboard.MouseLeftButtonDown += OnPress;
        _artboard.MouseMove += OnDrag;
        _artboard.MouseLeftButtonUp += OnRelease;
        _artboard.LostMouseCapture += (_, _) => ClearDrag();
        RenderOptions.SetBitmapScalingMode(_preview, BitmapScalingMode.HighQuality);

        var viewport = new Border
        {
            Margin = new Thickness(10, 0, 10, 0),
            Padding = new Thickness(10),
            CornerRadius = new CornerRadius(5),
            Background = new SolidColorBrush(Color.FromRgb(32, 37, 43)),
            Child = new Viewbox { Stretch = Stretch.Uniform, Child = _artboard }
        };
        panel.Children.Add(viewport);
        Content = panel;

        SelectTool(Tool.Crop);
        DisplayImage(source);
    }

    protected override async void OnPreviewKeyDown(KeyEventArgs e)
    {
        base.OnPreviewKeyDown(e);
        if (e.Key == Key.Escape && _dragStart.HasValue)
        {
            EndDrag();
            e.Handled = true;
            return;
        }

        if (Keyboard.Modifiers != ModifierKeys.Control)
            return;

        if (e.Key == Key.S)
        {
            e.Handled = true;
            Save();
        }
        else if (Keyboard.FocusedElement != _entry && e.Key == Key.Z)
        {
            e.Handled = true;
            Undo();
        }
        else if (Keyboard.FocusedElement != _entry && e.Key == Key.C)
        {
            e.Handled = true;
            await CopyAsync();
        }
    }

    private RadioButton MakeTool(string label, Tool tool)
    {
        var button = new RadioButton
        {
            GroupName = nameof(ScreenshotEditor),
            Content = label,
            IsChecked = tool == Tool.Crop,
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(4, 2, 12, 6)
        };
        button.Checked += (_, _) => SelectTool(tool);
        return button;
    }

    private static Button MakeButton(string label, string tooltip) =>
        new()
        {
            Content = label,
            ToolTip = tooltip,
            Padding = new Thickness(12, 5, 12, 5),
            Margin = new Thickness(0, 0, 6, 6)
        };

    private void SelectTool(Tool tool)
    {
        EndDrag();
        _tool = tool;
        _textControls.Visibility = tool == Tool.Text ? Visibility.Visible : Visibility.Collapsed;
        _status.Text = tool switch
        {
            Tool.Crop => "拖动鼠标选择要保留的范围。",
            Tool.Arrow => "从箭尾拖到箭头指向的位置。",
            Tool.Text => "输入文字，然后点击图片放置。",
            Tool.Mosaic => "拖动鼠标选择要打马赛克的范围。",
            _ => throw new ArgumentOutOfRangeException(nameof(tool))
        };
        if (tool == Tool.Text)
            _entry.Focus();
    }

    private void OnPress(object sender, MouseButtonEventArgs e)
    {
        Point position = ImagePoint(e);
        if (_tool == Tool.Text)
        {
            string text = _entry.Text.Trim();
            if (text.Length == 0)
            {
                _entry.Focus();
                _status.Text = "请先输入文字。";
            }
            else
            {
                _artboard.Focus();
                Commit(RasterEdits.Text(_image, position, text), "已添加文字。");
            }
            e.Handled = true;
            return;
        }

        _artboard.Focus();
        if (_artboard.CaptureMouse())
            _dragStart = position;
        e.Handled = true;
    }

    private void OnDrag(object sender, MouseEventArgs e)
    {
        if (_dragStart is not { } start)
            return;
        Point end = ImagePoint(e);

        if (_tool == Tool.Arrow)
        {
            double thickness = RasterEdits.ArrowThickness(_image);
            _arrowGuide.Data = RasterEdits.ArrowGeometry(start, end, thickness);
            _arrowGuide.StrokeThickness = thickness;
            _arrowGuide.Visibility = Visibility.Visible;
            return;
        }

        _outline.Width = Math.Abs(start.X - end.X);
        _outline.Height = Math.Abs(start.Y - end.Y);
        Canvas.SetLeft(_outline, Math.Min(start.X, end.X));
        Canvas.SetTop(_outline, Math.Min(start.Y, end.Y));
        _outline.Visibility = Visibility.Visible;
    }

    private void OnRelease(object sender, MouseButtonEventArgs e)
    {
        if (_dragStart is not { } start)
            return;
        Point end = ImagePoint(e);
        EndDrag();
        e.Handled = true;

        if (_tool == Tool.Arrow)
        {
            if ((end - start).Length >= 1)
                Commit(RasterEdits.Arrow(_image, start, end), "已添加箭头。");
            return;
        }

        if (Math.Abs(start.X - end.X) < 1 || Math.Abs(start.Y - end.Y) < 1)
            return;

        Int32Rect bounds = RasterEdits.PixelBounds(_image, start, end);
        if (_tool == Tool.Crop)
            Commit(RasterEdits.Crop(_image, bounds), "已裁剪。");
        else
            Commit(RasterEdits.Mosaic(_image, bounds), "已添加马赛克。");
    }

    // The Viewbox maps pointer positions back into the source image's pixel dimensions.
    private Point ImagePoint(MouseEventArgs e)
    {
        Point point = e.GetPosition(_artboard);
        return new Point(
            Math.Clamp(point.X, 0, _image.PixelWidth),
            Math.Clamp(point.Y, 0, _image.PixelHeight));
    }

    private void ClearDrag()
    {
        _dragStart = null;
        _outline.Visibility = Visibility.Collapsed;
        _arrowGuide.Visibility = Visibility.Collapsed;
    }

    private void EndDrag()
    {
        ClearDrag();
        if (_artboard.IsMouseCaptured)
            _artboard.ReleaseMouseCapture();
    }

    private void Commit(BitmapSource image, string status)
    {
        _previousImage = _image;
        _undo.IsEnabled = true;
        DisplayImage(image);
        _status.Text = status;
    }

    private void DisplayImage(BitmapSource image)
    {
        _image = image;
        _artboard.Width = _preview.Width = image.PixelWidth;
        _artboard.Height = _preview.Height = image.PixelHeight;
        _preview.Source = image;
        _dimensions.Text = $"{image.PixelWidth} × {image.PixelHeight} 像素";
    }

    private void Undo()
    {
        if (_previousImage is not { } previous)
            return;

        DisplayImage(previous);
        _previousImage = null;
        _undo.IsEnabled = false;
        _status.Text = "已撤销最后一次编辑。";
    }

    private async Task CopyAsync()
    {
        if (!_copy.IsEnabled)
            return;

        BitmapSource snapshot = _image;
        _copy.IsEnabled = false;
        try
        {
            bool copied = await ClipboardRetry.TryAsync(() => Clipboard.SetImage(snapshot));
            _status.Text = copied ? "已复制到剪贴板。" : "剪贴板正忙，请重试。";
        }
        finally
        {
            _copy.IsEnabled = true;
        }
    }

    private void Save()
    {
        try
        {
            string? path = ImageFile.Save(this, _image);
            if (path is not null)
                _status.Text = $"已保存到 {path}";
        }
        catch (Exception exception) when (exception is IOException or UnauthorizedAccessException
            or NotSupportedException or InvalidOperationException or ExternalException)
        {
            _status.Text = $"保存失败。{exception.Message}";
        }
    }
}
