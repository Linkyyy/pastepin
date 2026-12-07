using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;
using Pastepin.Core;

namespace Pastepin.Capture;

internal static class ToolbarPlacement
{
    private const uint KeepSizeAndActivation = 0x0001 | 0x0004 | 0x0010;

    internal static bool TryPlaceOutside(Window window, PixelRect region)
    {
        var handle = new WindowInteropHelper(window).Handle;
        double windowWidth = window.ActualWidth;
        double windowHeight = window.ActualHeight;
        if (windowWidth <= 0 || windowHeight <= 0)
            return false;

        var displays = ScreenCapture.Displays()
            .OrderBy(display => DistanceSquared(display, region.X + region.Width / 2, region.Y + region.Height / 2));
        (int X, int Y)? fallback = null;
        foreach (var display in displays)
        {
            var center = new DesktopNative.Point { X = display.X + display.Width / 2, Y = display.Y + display.Height / 2 };
            nint monitor = DesktopNative.MonitorFromPoint(center, 2);
            var info = new DesktopNative.MonitorInfo { Size = Marshal.SizeOf<DesktopNative.MonitorInfo>() };
            var work = DesktopNative.GetMonitorInfo(monitor, ref info) ? info.WorkArea.ToPixelRect() : display;
            double scale = GetDpiForMonitor(monitor, 0, out uint dpi, out _) == 0 ? dpi / 96.0 : 1;
            int width = (int)Math.Ceiling(windowWidth * scale);
            int height = (int)Math.Ceiling(windowHeight * scale);
            int margin = (int)Math.Ceiling(12 * scale);
            fallback ??= (Math.Max(work.X, work.Right - width - margin),
                Math.Max(work.Y, work.Bottom - height - margin));

            foreach (var space in AvailableSpace(work, region))
            {
                if (space.Width < width + 2 * margin || space.Height < height + 2 * margin)
                    continue;

                int x = Math.Clamp(region.X, space.X + margin, space.Right - width - margin);
                int y = Math.Clamp(region.Y, space.Y + margin, space.Bottom - height - margin);
                if (DesktopNative.SetWindowPos(handle, 0, x, y, 0, 0, KeepSizeAndActivation) && IsOutside(window, region))
                    return true;
            }
        }

        if (fallback is { } corner)
            DesktopNative.SetWindowPos(handle, 0, corner.X, corner.Y, 0, 0, KeepSizeAndActivation);
        return IsOutside(window, region);
    }

    internal static bool IsOutside(Window window, PixelRect region)
    {
        var handle = new WindowInteropHelper(window).Handle;
        if (!DesktopNative.GetWindowRect(handle, out var bounds))
            return false;
        PixelRect overlap = bounds.ToPixelRect().Intersect(region);
        return overlap.Width == 0 || overlap.Height == 0;
    }

    private static IEnumerable<PixelRect> AvailableSpace(PixelRect area, PixelRect region)
    {
        var intersection = area.Intersect(region);
        if (intersection.Width == 0 || intersection.Height == 0)
        {
            yield return area;
            yield break;
        }

        yield return new PixelRect(area.X, area.Y, area.Width, intersection.Y - area.Y);
        yield return new PixelRect(area.X, intersection.Bottom, area.Width, area.Bottom - intersection.Bottom);
        yield return new PixelRect(area.X, area.Y, intersection.X - area.X, area.Height);
        yield return new PixelRect(intersection.Right, area.Y, area.Right - intersection.Right, area.Height);
    }

    private static double DistanceSquared(PixelRect display, int x, int y)
    {
        double dx = x - Math.Clamp(x, display.X, display.Right);
        double dy = y - Math.Clamp(y, display.Y, display.Bottom);
        return dx * dx + dy * dy;
    }

    [DllImport("shcore.dll")]
    private static extern int GetDpiForMonitor(nint monitor, int type, out uint dpiX, out uint dpiY);
}
