namespace Pastepin.Core;

public enum PixelColorFormat
{
    Hex,
    Rgb,
    Hsl
}

public readonly record struct RgbPixel(byte Red, byte Green, byte Blue)
{
    public static RgbPixel FromBgr32(ReadOnlySpan<byte> pixel)
    {
        if (pixel.Length < 4)
        {
            throw new ArgumentException("Bgr32 requires four bytes per pixel.", nameof(pixel));
        }

        return new RgbPixel(pixel[2], pixel[1], pixel[0]);
    }

    public string Format(PixelColorFormat format) => format switch
    {
        PixelColorFormat.Hex => $"#{Red:X2}{Green:X2}{Blue:X2}",
        PixelColorFormat.Rgb => FormattableString.Invariant($"rgb({Red}, {Green}, {Blue})"),
        PixelColorFormat.Hsl => FormatHsl(),
        _ => throw new ArgumentOutOfRangeException(nameof(format))
    };

    private string FormatHsl()
    {
        var red = Red / 255d;
        var green = Green / 255d;
        var blue = Blue / 255d;
        var max = Math.Max(red, Math.Max(green, blue));
        var min = Math.Min(red, Math.Min(green, blue));
        var light = (max + min) / 2;
        var delta = max - min;
        var hue = 0d;
        var saturation = 0d;
        if (delta > 0)
        {
            saturation = delta / (1 - Math.Abs(2 * light - 1));
            if (max == red)
            {
                hue = (green - blue) / delta;
            }
            else if (max == green)
            {
                hue = (blue - red) / delta + 2;
            }
            else
            {
                hue = (red - green) / delta + 4;
            }
        }

        var degrees = (int)Math.Round((hue * 60 + 360) % 360) % 360;
        return FormattableString.Invariant($"hsl({degrees}, {saturation * 100:0.#}%, {light * 100:0.#}%)");
    }
}
