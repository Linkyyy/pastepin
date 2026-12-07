using System;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Pastepin.Core;
using Pastepin.Editor;

namespace Pastepin.Capture;

public static class PixelPicker
{
    private const int Radius = 5;
    private const double Cell = 8;
    private const double MagnifierSize = (2 * Radius + 1) * Cell;
    private static readonly Brush Panel = Freeze(new SolidColorBrush(Color.FromRgb(23, 32, 47)));
    private static readonly Brush Muted = Freeze(new SolidColorBrush(Color.FromRgb(180, 195, 215)));
    private static readonly Pen ContrastOutline = Freeze(new Pen(Brushes.Black, 3));
    private static readonly Pen WhiteOutline = Freeze(new Pen(Brushes.White, 1));

    public static async Task PickAsync()
    {
        // Let tray menus close before freezing the desktop.
        await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
        DesktopNative.DwmFlush();
        var screens = await Task.Run(() => ScreenCapture.Displays().Select(
            bounds => (Bounds: bounds, Image: ScreenCapture.Capture(bounds))).ToArray());
        var completion = new TaskCompletionSource<string?>(TaskCreationOptions.RunContinuationsAsynchronously);
        var format = PixelColorFormat.Hex;
        var cursor = ScreenCapture.CursorPosition();
        var overlays = screens.Select(screen => new DesktopOverlay(screen.Bounds, Cursors.Cross,
            (overlay, drawing, surface) => Paint(overlay, drawing, surface, screen.Image, cursor, format)))
            .ToArray();

        for (var index = 0; index < overlays.Length; index++)
        {
            var overlay = overlays[index];
            var image = screens[index].Image;
            RenderOptions.SetBitmapScalingMode(overlay.Surface, BitmapScalingMode.NearestNeighbor);
            overlay.PreviewMouseMove += (_, _) =>
            {
                cursor = ScreenCapture.CursorPosition();
                Redraw();
            };
            overlay.PreviewMouseLeftButtonDown += (_, args) =>
            {
                var point = ScreenCapture.CursorPosition();
                if (overlay.Bounds.Contains(point.X, point.Y))
                {
                    var color = ReadPixel(image, point.X - overlay.Bounds.X, point.Y - overlay.Bounds.Y);
                    completion.TrySetResult(color.Format(format));
                    args.Handled = true;
                }
            };
            overlay.PreviewMouseWheel += (_, args) =>
            {
                CycleFormat(args.Delta > 0 ? 1 : -1);
                args.Handled = true;
            };
            overlay.PreviewKeyDown += (_, args) =>
            {
                if (args.Key == Key.Tab)
                {
                    CycleFormat(Keyboard.Modifiers.HasFlag(ModifierKeys.Shift) ? -1 : 1);
                    args.Handled = true;
                }
            };
        }

        var text = await DesktopOverlay.RunAsync<string?>(overlays, completion, null);
        if (text is not null && !await ClipboardRetry.TryAsync(() => Clipboard.SetText(text)))
        {
            throw new InvalidOperationException("剪贴板正在被使用。请稍后重新取色。");
        }

        void CycleFormat(int direction)
        {
            format = (PixelColorFormat)(((int)format + direction + 3) % 3);
            Redraw();
        }

        void Redraw()
        {
            foreach (var overlay in overlays)
            {
                overlay.Redraw();
            }
        }
    }

    private static void Paint(
        DesktopOverlay overlay, DrawingContext drawing, Rect surface,
        BitmapSource image, DesktopNative.Point cursor, PixelColorFormat format)
    {
        drawing.DrawImage(image, overlay.ToLocalRect(overlay.Bounds));
        if (!overlay.Bounds.Contains(cursor.X, cursor.Y))
        {
            return;
        }

        var location = overlay.ToLocalPoint(cursor);
        var x = cursor.X - overlay.Bounds.X;
        var y = cursor.Y - overlay.Bounds.Y;
        var color = ReadPixel(image, x, y);
        DrawReticle(drawing, location);

        const double panelWidth = 270;
        const double panelHeight = 120;
        const double gap = 18;
        const double padding = 12;
        var left = location.X + gap + panelWidth <= surface.Width ? location.X + gap : location.X - gap - panelWidth;
        var top = location.Y + gap + panelHeight <= surface.Height ? location.Y + gap : location.Y - gap - panelHeight;
        var panel = new Rect(Math.Max(0, left), Math.Max(0, top), panelWidth, panelHeight);
        drawing.DrawRoundedRectangle(Panel, WhiteOutline, panel, 8, 8);

        var magnifier = new Point(panel.X + padding, panel.Y + padding);
        DrawMagnifier(drawing, image, x, y, magnifier);
        var detailsX = magnifier.X + MagnifierSize + padding;
        drawing.DrawRectangle(new SolidColorBrush(Color.FromRgb(color.Red, color.Green, color.Blue)), WhiteOutline, new Rect(detailsX, magnifier.Y, 22, 22));
        drawing.DrawText(overlay.Text(format.ToString().ToUpperInvariant(), 12, Muted),
                         new Point(detailsX + 32, magnifier.Y + 3));
        drawing.DrawText(overlay.Text(color.Format(format), 14, Brushes.White),
                         new Point(detailsX, magnifier.Y + 30));
        drawing.DrawText(overlay.Text("点击复制 · Tab 或滚轮切换", 11, Muted),
                         new Point(detailsX, magnifier.Y + 58));
        drawing.DrawText(overlay.Text("Esc 取消", 11, Muted), new Point(detailsX, magnifier.Y + 74));
    }

    private static void DrawReticle(DrawingContext drawing, Point location)
    {
        foreach (var pen in new[] { ContrastOutline, WhiteOutline })
        {
            drawing.DrawLine(pen, new Point(location.X - 10, location.Y), new Point(location.X - 3, location.Y));
            drawing.DrawLine(pen, new Point(location.X + 3, location.Y), new Point(location.X + 10, location.Y));
            drawing.DrawLine(pen, new Point(location.X, location.Y - 10), new Point(location.X, location.Y - 3));
            drawing.DrawLine(pen, new Point(location.X, location.Y + 3), new Point(location.X, location.Y + 10));
        }
    }

    private static void DrawMagnifier(DrawingContext drawing, BitmapSource image, int x, int y, Point origin)
    {
        var left = Math.Max(0, x - Radius);
        var top = Math.Max(0, y - Radius);
        var width = Math.Min(image.PixelWidth, x + Radius + 1) - left;
        var height = Math.Min(image.PixelHeight, y + Radius + 1) - top;
        var patch = new CroppedBitmap(image, new Int32Rect(left, top, width, height));
        var destination = new Point(origin.X + (left - x + Radius) * Cell, origin.Y + (top - y + Radius) * Cell);
        var frame = new Rect(origin.X, origin.Y, MagnifierSize, MagnifierSize);
        drawing.DrawRectangle(Brushes.Black, null, frame);
        drawing.DrawImage(patch, new Rect(destination.X, destination.Y, width * Cell, height * Cell));
        drawing.DrawRectangle(null, WhiteOutline, frame);

        var target = new Rect(origin.X + Radius * Cell, origin.Y + Radius * Cell, Cell, Cell);
        drawing.DrawRectangle(null, ContrastOutline, target);
        drawing.DrawRectangle(null, WhiteOutline, target);
    }

    private static RgbPixel ReadPixel(BitmapSource image, int x, int y)
    {
        var bytes = new byte[4];
        image.CopyPixels(new Int32Rect(x, y, 1, 1), bytes, 4, 0);
        return RgbPixel.FromBgr32(bytes);
    }

    private static T Freeze<T>(T resource) where T : Freezable
    {
        resource.Freeze();
        return resource;
    }
}
