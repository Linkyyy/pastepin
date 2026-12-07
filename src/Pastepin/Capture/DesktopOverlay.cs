using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Globalization;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Media;
using Pastepin.Core;

namespace Pastepin.Capture;

internal sealed class DesktopOverlay : Window
{
    private readonly OverlayCanvas canvas;

    public DesktopOverlay(PixelRect bounds, Cursor cursor, Action<DesktopOverlay, DrawingContext, Rect> paint)
    {
        Bounds = bounds;
        WindowStyle = WindowStyle.None;
        ResizeMode = ResizeMode.NoResize;
        AllowsTransparency = true;
        Background = Brushes.Transparent;
        ShowInTaskbar = false;
        Topmost = true;
        ShowActivated = false;
        WindowStartupLocation = WindowStartupLocation.Manual;
        Left = bounds.X;
        Top = bounds.Y;
        Cursor = cursor;

        canvas = new OverlayCanvas((drawing, area) => paint(this, drawing, area))
        {
            Focusable = true,
            FocusVisualStyle = null
        };
        Content = canvas;
        SourceInitialized += (_, _) => Place();
    }

    public PixelRect Bounds { get; }

    public nint Handle => new WindowInteropHelper(this).Handle;

    public FrameworkElement Surface => canvas;

    public void Redraw() => canvas.InvalidateVisual();

    public Rect ToLocalRect(PixelRect region)
    {
        var transform = GetDisplayTransform();
        var topLeft = transform.ToLocalDip(region.X, region.Y);
        var bottomRight = transform.ToLocalDip(region.X + region.Width, region.Y + region.Height);
        return new Rect(topLeft.X, topLeft.Y, bottomRight.X - topLeft.X, bottomRight.Y - topLeft.Y);
    }

    public System.Windows.Point ToLocalPoint(DesktopNative.Point point)
    {
        var dip = GetDisplayTransform().ToLocalDip(point.X, point.Y);
        return new System.Windows.Point(dip.X, dip.Y);
    }

    public FormattedText Text(string text, double size, Brush color) =>
        new(text, CultureInfo.CurrentUICulture, FlowDirection.LeftToRight, new Typeface("Segoe UI"),
            size, color, VisualTreeHelper.GetDpi(this).PixelsPerDip);

    public static async Task<T> RunAsync<T>(
        IReadOnlyList<DesktopOverlay> windows, TaskCompletionSource<T> result, T cancelled)
    {
        const int escapeHotkey = 0x5045;
        const int hotkeyMessage = 0x0312;
        const uint noRepeat = 0x4000;
        const uint escapeKey = 0x1b;

        HwndSource? source = null;
        var registered = false;
        try
        {
            foreach (var window in windows)
            {
                window.Closed += (_, _) => result.TrySetResult(cancelled);
                window.PreviewKeyDown += (_, args) =>
                {
                    if (args.Key == Key.Escape)
                    {
                        args.Handled = true;
                        result.TrySetResult(cancelled);
                    }
                };
                window.Show();
                window.Place();
            }

            var cursor = ScreenCapture.CursorPosition();
            var active = windows.FirstOrDefault(window => window.Bounds.Contains(cursor.X, cursor.Y)) ?? windows[0];
            active.Activate();
            active.Surface.Focus();
            source = HwndSource.FromHwnd(active.Handle);
            if (source is not null && DesktopNative.RegisterHotKey(active.Handle, escapeHotkey, noRepeat, escapeKey))
            {
                registered = true;
                source.AddHook(HandleEscape);
            }

            return await result.Task;
        }
        finally
        {
            if (registered && source?.IsDisposed == false)
            {
                DesktopNative.UnregisterHotKey(source.Handle, escapeHotkey);
                source.RemoveHook(HandleEscape);
            }

            foreach (var window in windows.Where(window => window.IsVisible))
            {
                window.Close();
            }

            DesktopNative.DwmFlush();
        }

        nint HandleEscape(nint hwnd, int message, nint wParam, nint lParam, ref bool handled)
        {
            if (message == hotkeyMessage && wParam == escapeHotkey)
            {
                result.TrySetResult(cancelled);
                handled = true;
            }

            return 0;
        }
    }

    private void Place()
    {
        const uint noActivateOrZOrder = 0x0014;
        if (!DesktopNative.SetWindowPos(Handle, 0, Bounds.X, Bounds.Y, Bounds.Width, Bounds.Height,
                                        noActivateOrZOrder))
        {
            throw new Win32Exception(Marshal.GetLastWin32Error());
        }
    }

    private DisplayTransform GetDisplayTransform()
    {
        var dpi = VisualTreeHelper.GetDpi(canvas);
        return new DisplayTransform(Bounds, dpi.DpiScaleX, dpi.DpiScaleY);
    }

    private sealed class OverlayCanvas(Action<DrawingContext, Rect> paint) : FrameworkElement
    {
        protected override void OnRender(DrawingContext drawingContext) =>
            paint(drawingContext, new Rect(RenderSize));
    }
}
