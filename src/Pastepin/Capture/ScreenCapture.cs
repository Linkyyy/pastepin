using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Pastepin.Core;

namespace Pastepin.Capture;

public static class ScreenCapture
{
    public static PixelRect VirtualBounds => new(
        DesktopNative.GetSystemMetrics(76), DesktopNative.GetSystemMetrics(77),
        DesktopNative.GetSystemMetrics(78), DesktopNative.GetSystemMetrics(79));

    public static IReadOnlyList<PixelRect> Displays()
    {
        var displays = new List<PixelRect>();
        DesktopNative.EnumDisplayMonitors(0, 0, CollectMonitor, 0);
        if (displays.Count == 0)
        {
            throw new InvalidOperationException("找不到可用的显示器。");
        }

        return displays;

        bool CollectMonitor(nint monitor, nint dc, ref DesktopNative.Rect bounds, nint data)
        {
            var rect = bounds.ToPixelRect();
            if (rect.Width > 0 && rect.Height > 0)
            {
                displays.Add(rect);
            }

            return true;
        }
    }

    public static PixelRect DisplayAtCursor()
    {
        const uint nearestMonitor = 2;
        var monitor = DesktopNative.MonitorFromPoint(CursorPosition(), nearestMonitor);
        var info = new DesktopNative.MonitorInfo { Size = Marshal.SizeOf<DesktopNative.MonitorInfo>() };
        if (monitor == 0 || !DesktopNative.GetMonitorInfo(monitor, ref info))
        {
            throw new InvalidOperationException("找不到鼠标所在的显示器。");
        }

        return info.Monitor.ToPixelRect();
    }

    public static PixelRect WindowBounds(nint window)
    {
        var native = NativeWindowBounds(window);
        return FrameBounds(window, native);
    }

    public static BitmapSource Capture(PixelRect bounds)
    {
        if (bounds.Width <= 0 || bounds.Height <= 0 || bounds.Intersect(VirtualBounds) != bounds)
        {
            throw new ArgumentOutOfRangeException(nameof(bounds), "截图区域必须位于桌面范围内。");
        }

        var desktop = DesktopNative.GetDC(0);
        if (desktop == 0)
        {
            throw new Win32Exception(Marshal.GetLastWin32Error());
        }

        try
        {
            using var target = new GdiTarget(bounds.Width, bounds.Height);
            if (!DesktopNative.BitBlt(target.DeviceContext, 0, 0, bounds.Width, bounds.Height,
                                     desktop, bounds.X, bounds.Y, DesktopNative.ScreenCopy))
            {
                throw new Win32Exception(Marshal.GetLastWin32Error());
            }

            return target.ToBitmap();
        }
        finally
        {
            DesktopNative.ReleaseDC(0, desktop);
        }
    }

    public static BitmapSource CaptureWindow(nint window)
    {
        var native = NativeWindowBounds(window);
        var frame = FrameBounds(window, native);
        if (!DesktopNative.IsHungAppWindow(window))
        {
            using var target = new GdiTarget(native.Width, native.Height);
            if (DesktopNative.PrintWindow(window, target.DeviceContext, DesktopNative.RenderFullContent))
            {
                var bitmap = target.ToBitmap();
                if (frame == native)
                {
                    return bitmap;
                }

                var cropped = new CroppedBitmap(bitmap, new Int32Rect(
                    frame.X - native.X, frame.Y - native.Y, frame.Width, frame.Height));
                cropped.Freeze();
                return cropped;
            }
        }

        var visible = frame.Intersect(VirtualBounds);
        if (visible.Width == 0 || visible.Height == 0)
        {
            throw new InvalidOperationException("此窗口目前不在可见桌面范围内。");
        }

        // Some applications decline PrintWindow. Capture their visible desktop pixels.
        return Capture(visible);
    }

    public static bool ExcludeWindowFromCapture(Window window)
    {
        var handle = new WindowInteropHelper(window).Handle;
        return handle != 0 && DesktopNative.SetWindowDisplayAffinity(handle, DesktopNative.ExcludeFromCapture);
    }

    internal static DesktopNative.Point CursorPosition()
    {
        if (!DesktopNative.GetCursorPos(out var point))
        {
            throw new Win32Exception(Marshal.GetLastWin32Error());
        }

        return point;
    }

    internal static nint WindowAt(DesktopNative.Point point, IReadOnlySet<nint> excluded)
    {
        nint result = 0;
        var shell = DesktopNative.GetShellWindow();
        DesktopNative.EnumWindows(FindWindow, 0);
        return result;

        bool FindWindow(nint window, nint data)
        {
            if (window == shell || excluded.Contains(window) ||
                !DesktopNative.IsWindowVisible(window) || DesktopNative.IsIconic(window) ||
                DesktopNative.GetWindowTextLength(window) == 0 ||
                IsCloaked(window) ||
                !DesktopNative.GetWindowRect(window, out var native))
            {
                return true;
            }

            var frame = FrameBounds(window, native.ToPixelRect());
            if (!frame.Contains(point.X, point.Y))
            {
                return true;
            }

            result = window;
            return false;
        }
    }

    private static bool IsCloaked(nint window) =>
        DesktopNative.GetCloaked(window, DesktopNative.CloakedAttribute, out var value, sizeof(uint)) == 0 && value != 0;

    private static PixelRect NativeWindowBounds(nint window)
    {
        if (!DesktopNative.IsWindow(window) || DesktopNative.IsIconic(window) ||
            !DesktopNative.GetWindowRect(window, out var rect) ||
            rect.Right <= rect.Left || rect.Bottom <= rect.Top)
        {
            throw new InvalidOperationException("所选窗口已关闭、最小化或不可用。");
        }

        return rect.ToPixelRect();
    }

    private static PixelRect FrameBounds(nint window, PixelRect native)
    {
        if (DesktopNative.GetFrameBounds(window, DesktopNative.FrameBoundsAttribute,
                                         out var rect, Marshal.SizeOf<DesktopNative.Rect>()) == 0)
        {
            var frame = native.Intersect(rect.ToPixelRect());
            if (frame.Width > 0 && frame.Height > 0)
            {
                return frame;
            }
        }

        return native;
    }

    private sealed class GdiTarget : IDisposable
    {
        private readonly int width;
        private readonly int height;
        private readonly int stride;
        private readonly nint bitmap;
        private readonly nint previous;
        private readonly nint bits;

        public GdiTarget(int width, int height)
        {
            this.width = width;
            this.height = height;
            stride = checked(width * 4);
            _ = checked(stride * height);
            DeviceContext = DesktopNative.CreateCompatibleDC(0);
            if (DeviceContext == 0)
            {
                throw new Win32Exception(Marshal.GetLastWin32Error());
            }

            var info = new DesktopNative.BitmapInfo
            {
                HeaderSize = (uint)Marshal.SizeOf<DesktopNative.BitmapInfo>(),
                Width = width,
                Height = -height,
                Planes = 1,
                BitsPerPixel = 32
            };
            bitmap = DesktopNative.CreateDIBSection(DeviceContext, in info, 0, out bits, 0, 0);
            if (bitmap == 0)
            {
                var error = Marshal.GetLastWin32Error();
                DesktopNative.DeleteDC(DeviceContext);
                throw new Win32Exception(error);
            }

            previous = DesktopNative.SelectObject(DeviceContext, bitmap);
            if (previous == 0 || previous == -1)
            {
                var error = Marshal.GetLastWin32Error();
                DesktopNative.DeleteObject(bitmap);
                DesktopNative.DeleteDC(DeviceContext);
                throw new Win32Exception(error);
            }
        }

        public nint DeviceContext { get; }

        public BitmapSource ToBitmap()
        {
            DesktopNative.GdiFlush();
            // WPF copies the pixels into its cached bitmap before returning.
            var image = BitmapSource.Create(width, height, 96, 96, PixelFormats.Bgr32, null,
                bits, stride * height, stride);
            image.Freeze();
            return image;
        }

        public void Dispose()
        {
            DesktopNative.SelectObject(DeviceContext, previous);
            DesktopNative.DeleteObject(bitmap);
            DesktopNative.DeleteDC(DeviceContext);
        }
    }
}
