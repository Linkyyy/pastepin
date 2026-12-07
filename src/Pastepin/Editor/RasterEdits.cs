using System;
using System.Globalization;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Pastepin.Editor;

internal static class RasterEdits
{
    internal static readonly Brush ArrowBrush = CreateArrowBrush();

    public static Int32Rect PixelBounds(BitmapSource image, Point first, Point last)
    {
        int left = Math.Max(0, (int)Math.Floor(Math.Min(first.X, last.X)));
        int top = Math.Max(0, (int)Math.Floor(Math.Min(first.Y, last.Y)));
        int right = Math.Min(image.PixelWidth, (int)Math.Ceiling(Math.Max(first.X, last.X)));
        int bottom = Math.Min(image.PixelHeight, (int)Math.Ceiling(Math.Max(first.Y, last.Y)));
        return new Int32Rect(left, top, right - left, bottom - top);
    }

    public static BitmapSource Crop(BitmapSource image, Int32Rect bounds)
    {
        var cropped = new CroppedBitmap(image, bounds);
        cropped.Freeze();
        return cropped;
    }

    public static double ArrowThickness(BitmapSource image) =>
        Math.Clamp(Math.Max(image.PixelWidth, image.PixelHeight) / 280d, 3d, 16d);

    public static Geometry ArrowGeometry(Point start, Point end, double thickness)
    {
        Vector direction = end - start;
        double length = direction.Length;
        if (length < 1)
            return Geometry.Empty;

        direction /= length;
        var normal = new Vector(-direction.Y, direction.X);
        double headLength = Math.Min(length * 0.6, thickness * 4);
        Point basePoint = end - direction * headLength;
        var geometry = new StreamGeometry();
        using (StreamGeometryContext context = geometry.Open())
        {
            context.BeginFigure(start, isFilled: false, isClosed: false);
            context.LineTo(end, isStroked: true, isSmoothJoin: false);
            context.BeginFigure(basePoint + normal * (headLength * 0.55), isFilled: false, isClosed: false);
            context.LineTo(end, isStroked: true, isSmoothJoin: false);
            context.LineTo(basePoint - normal * (headLength * 0.55), isStroked: true, isSmoothJoin: false);
        }
        geometry.Freeze();
        return geometry;
    }

    public static BitmapSource Arrow(BitmapSource image, Point start, Point end)
    {
        double thickness = ArrowThickness(image);
        Geometry geometry = ArrowGeometry(start, end, thickness);
        var outline = new Pen(Brushes.White, thickness + 2d) { LineJoin = PenLineJoin.Round };
        var pen = new Pen(ArrowBrush, thickness) { LineJoin = PenLineJoin.Round };
        return Compose(image, context =>
        {
            context.DrawGeometry(null, outline, geometry);
            context.DrawGeometry(null, pen, geometry);
        });
    }

    public static BitmapSource Text(BitmapSource image, Point position, string text)
    {
        double fontSize = Math.Clamp(Math.Max(image.PixelWidth, image.PixelHeight) / 55d, 16d, 72d);
        var typeface = new Typeface(new FontFamily("Segoe UI"), FontStyles.Normal, FontWeights.SemiBold, FontStretches.Normal);
        var label = new FormattedText(
            text, CultureInfo.CurrentUICulture, FlowDirection.LeftToRight, typeface, fontSize, Brushes.White, pixelsPerDip: 1)
        {
            MaxTextWidth = image.PixelWidth
        };
        var origin = new Point(
            Math.Clamp(position.X, 0, Math.Max(0, image.PixelWidth - label.WidthIncludingTrailingWhitespace)),
            Math.Clamp(position.Y, 0, Math.Max(0, image.PixelHeight - label.Height)));
        Geometry geometry = label.BuildGeometry(origin);
        var outline = new Pen(Brushes.Black, Math.Max(2d, fontSize / 10d))
        {
            LineJoin = PenLineJoin.Round
        };
        return Compose(image, context => context.DrawGeometry(Brushes.White, outline, geometry));
    }

    public static BitmapSource Mosaic(BitmapSource image, Int32Rect bounds)
    {
        BitmapSource converted = image.Format == PixelFormats.Bgra32
            ? image
            : new FormatConvertedBitmap(image, PixelFormats.Bgra32, null, 0);
        var edited = new WriteableBitmap(converted);
        int stride = checked(bounds.Width * 4);
        byte[] pixels = new byte[checked(stride * bounds.Height)];
        converted.CopyPixels(bounds, pixels, stride, 0);

        int blockSize = Math.Clamp(Math.Max(image.PixelWidth, image.PixelHeight) / 100, 12, 40);
        for (int blockY = 0; blockY < bounds.Height; blockY += blockSize)
        {
            for (int blockX = 0; blockX < bounds.Width; blockX += blockSize)
            {
                int right = Math.Min(blockX + blockSize, bounds.Width);
                int bottom = Math.Min(blockY + blockSize, bounds.Height);
                AverageBlock(pixels, stride, blockX, blockY, right, bottom);
            }
        }

        edited.WritePixels(new Int32Rect(0, 0, bounds.Width, bounds.Height), pixels, stride, bounds.X, bounds.Y);
        edited.Freeze();
        return edited;
    }

    private static void AverageBlock(byte[] pixels, int stride, int left, int top, int right, int bottom)
    {
        int blue = 0;
        int green = 0;
        int red = 0;
        int alpha = 0;
        for (int y = top; y < bottom; y++)
        {
            for (int x = left; x < right; x++)
            {
                int offset = y * stride + x * 4;
                blue += pixels[offset];
                green += pixels[offset + 1];
                red += pixels[offset + 2];
                alpha += pixels[offset + 3];
            }
        }

        int count = (right - left) * (bottom - top);
        byte averageBlue = (byte)(blue / count);
        byte averageGreen = (byte)(green / count);
        byte averageRed = (byte)(red / count);
        byte averageAlpha = (byte)(alpha / count);
        for (int y = top; y < bottom; y++)
        {
            for (int x = left; x < right; x++)
            {
                int offset = y * stride + x * 4;
                pixels[offset] = averageBlue;
                pixels[offset + 1] = averageGreen;
                pixels[offset + 2] = averageRed;
                pixels[offset + 3] = averageAlpha;
            }
        }
    }

    private static BitmapSource Compose(BitmapSource image, Action<DrawingContext> draw)
    {
        var visual = new DrawingVisual();
        using (DrawingContext context = visual.RenderOpen())
        {
            context.DrawImage(image, new Rect(0, 0, image.PixelWidth, image.PixelHeight));
            draw(context);
        }

        var result = new RenderTargetBitmap(image.PixelWidth, image.PixelHeight, 96, 96, PixelFormats.Pbgra32);
        result.Render(visual);
        result.Freeze();
        return result;
    }

    private static Brush CreateArrowBrush()
    {
        var brush = new SolidColorBrush(Color.FromRgb(232, 53, 76));
        brush.Freeze();
        return brush;
    }
}
