using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Input;
using System.Windows.Media;
using Pastepin.Core;

namespace Pastepin.Capture;

public static class SelectionOverlay
{
    private static readonly Brush Shade = FrozenBrush(Color.FromArgb(132, 4, 9, 16));
    private static readonly Brush SelectionFill = FrozenBrush(Color.FromArgb(1, 255, 255, 255));
    private static readonly Brush HintBackground = FrozenBrush(Color.FromRgb(23, 32, 47));
    private static readonly Pen Outline = CreateOutline();

    public static Task<PixelRect?> SelectAsync()
    {
        var completion = new TaskCompletionSource<PixelRect?>(TaskCreationOptions.RunContinuationsAsynchronously);
        DesktopNative.Point? origin = null;
        PixelRect? selection = null;
        var overlays = CreateWindows(Cursors.Cross, () => selection, "拖动选择区域 · Esc 取消");
        foreach (var overlay in overlays)
        {
            overlay.PreviewMouseLeftButtonDown += (_, args) =>
            {
                if (!overlay.Surface.CaptureMouse())
                {
                    return;
                }

                origin = ScreenCapture.CursorPosition();
                args.Handled = true;
            };
            overlay.PreviewMouseMove += (_, _) =>
            {
                if (origin is { } start)
                {
                    selection = DragBounds(start, ScreenCapture.CursorPosition());
                    Redraw(overlays);
                }
            };
            overlay.PreviewMouseLeftButtonUp += (_, args) =>
            {
                if (origin is not { } start)
                {
                    return;
                }

                origin = null;
                overlay.Surface.ReleaseMouseCapture();
                var chosen = DragBounds(start, ScreenCapture.CursorPosition());
                if (chosen.Width > 0 && chosen.Height > 0)
                {
                    completion.TrySetResult(chosen);
                }
                else
                {
                    selection = null;
                    Redraw(overlays);
                }

                args.Handled = true;
            };
            overlay.LostMouseCapture += (_, _) =>
            {
                origin = null;
                selection = null;
                Redraw(overlays);
            };
        }

        return DesktopOverlay.RunAsync<PixelRect?>(overlays, completion, null);
    }

    public static Task<nint?> SelectWindowAsync()
    {
        var completion = new TaskCompletionSource<nint?>(TaskCreationOptions.RunContinuationsAsynchronously);
        PixelRect? selection = null;
        var overlays = CreateWindows(Cursors.Hand, () => selection, "点击要捕获的窗口 · Esc 取消");
        foreach (var overlay in overlays)
        {
            overlay.PreviewMouseMove += (_, _) =>
            {
                var hovered = FindWindow();
                selection = null;
                if (hovered != 0)
                {
                    try
                    {
                        selection = ScreenCapture.WindowBounds(hovered);
                    }
                    catch (InvalidOperationException)
                    {
                        // The target can close between the hit test and getting its bounds.
                    }
                }

                Redraw(overlays);
            };
            overlay.PreviewMouseLeftButtonDown += (_, args) =>
            {
                var chosen = FindWindow();
                if (chosen != 0)
                {
                    completion.TrySetResult(chosen);
                }

                args.Handled = true;
            };
        }

        return DesktopOverlay.RunAsync<nint?>(overlays, completion, null);

        nint FindWindow() => ScreenCapture.WindowAt(
            ScreenCapture.CursorPosition(), overlays.Select(overlay => overlay.Handle).ToHashSet());
    }

    private static DesktopOverlay[] CreateWindows(Cursor cursor, Func<PixelRect?> selection, string hint) =>
        ScreenCapture.Displays()
            .Select(display => new DesktopOverlay(display, cursor,
                (overlay, drawing, surface) => Paint(overlay, drawing, surface, selection(), hint)))
            .ToArray();

    private static void Paint(
        DesktopOverlay overlay, DrawingContext drawing, Rect surface, PixelRect? selection, string hint)
    {
        drawing.DrawRectangle(SelectionFill, null, surface);
        if (selection is { Width: > 0, Height: > 0 } region)
        {
            var outline = overlay.ToLocalRect(region);
            drawing.PushClip(new RectangleGeometry(surface));
            drawing.DrawGeometry(Shade, null, new CombinedGeometry(
                GeometryCombineMode.Exclude, new RectangleGeometry(surface), new RectangleGeometry(outline)));
            drawing.DrawRectangle(null, Outline, outline);
            drawing.Pop();
        }
        else
        {
            drawing.DrawRectangle(Shade, null, surface);
        }

        var text = overlay.Text(hint, 14, Brushes.White);
        var textOffset = Math.Max(12, (surface.Width - text.Width) / 2);
        var panel = new Rect(textOffset - 10, 16, text.Width + 20, 34);
        drawing.DrawRoundedRectangle(HintBackground, null, panel, 8, 8);
        drawing.DrawText(text, new Point(textOffset, panel.Y + (panel.Height - text.Height) / 2));
    }

    private static PixelRect DragBounds(DesktopNative.Point start, DesktopNative.Point end) =>
        PixelRect.FromEdges(start.X, start.Y, end.X, end.Y).Intersect(ScreenCapture.VirtualBounds);

    private static void Redraw(IEnumerable<DesktopOverlay> overlays)
    {
        foreach (var overlay in overlays)
        {
            overlay.Redraw();
        }
    }

    private static Brush FrozenBrush(Color color)
    {
        var brush = new SolidColorBrush(color);
        brush.Freeze();
        return brush;
    }

    private static Pen CreateOutline()
    {
        var pen = new Pen(FrozenBrush(Color.FromRgb(103, 229, 213)), 1.5);
        pen.Freeze();
        return pen;
    }
}
