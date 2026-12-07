namespace Pastepin.Core;

public readonly record struct PixelRect(int X, int Y, int Width, int Height)
{
    public int Right => X + Width;
    public int Bottom => Y + Height;

    public static PixelRect FromEdges(int x1, int y1, int x2, int y2) =>
        new(Math.Min(x1, x2), Math.Min(y1, y2), Math.Abs(x2 - x1), Math.Abs(y2 - y1));

    public PixelRect Intersect(PixelRect other)
    {
        var left = Math.Max(X, other.X);
        var top = Math.Max(Y, other.Y);
        return new PixelRect(left, top, Math.Max(0, Math.Min(Right, other.Right) - left),
            Math.Max(0, Math.Min(Bottom, other.Bottom) - top));
    }

    public bool Contains(int x, int y) => x >= X && x < Right && y >= Y && y < Bottom;
}

public readonly record struct DipPoint(double X, double Y);

public readonly record struct DisplayTransform(PixelRect PixelBounds, double ScaleX, double ScaleY)
{
    public DipPoint ToLocalDip(double screenX, double screenY) =>
        new((screenX - PixelBounds.X) / ScaleX, (screenY - PixelBounds.Y) / ScaleY);

    public DipPoint ToScreenPixels(double localX, double localY) =>
        new(PixelBounds.X + localX * ScaleX, PixelBounds.Y + localY * ScaleY);
}
