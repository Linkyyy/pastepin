using Pastepin.Core;

(string Name, Action Check)[] checks =
[
    ("Physical coordinates round-trip between displays at 100%, 150% and 200%", CheckDisplays),
    ("Cross-display selection and edge clipping", CheckRegion),
    ("A known Bgr32 pixel produces the expected HEX, RGB and HSL values", CheckColor),
    ("Long capture stitches three frames and keeps one fixed header", CheckStitching),
    ("Duplicate frames, backward scrolling and wrong content keep the accepted image", CheckRejectedFrames),
    ("Repeating patterns are rejected when their displacement is ambiguous", CheckAmbiguousFrames),
    ("Undo restores the preceding image and matching state", CheckUndo),
    ("A malformed frame is rejected without changing output", CheckFrameSize)
];

int failures = 0;
foreach (var (name, check) in checks)
{
    try
    {
        check();
        Console.WriteLine($"PASS  {name}");
    }
    catch (Exception error)
    {
        failures++;
        Console.Error.WriteLine($"FAIL  {name}\n      {error.Message}");
    }
}
Console.WriteLine($"{checks.Length - failures}/{checks.Length} checks passed.");
return failures == 0 ? 0 : 1;

static void CheckDisplays()
{
    DisplayTransform[] displays =
    [
        new(new(-1920, 0, 1920, 1080), 1, 1),
        new(new(0, 0, 2560, 1440), 1.5, 1.5),
        new(new(2560, -800, 3200, 1800), 2, 2)
    ];
    Equal(new DipPoint(120, 90), displays[0].ToLocalDip(-1800, 90));
    Equal(new DipPoint(120, 90), displays[1].ToLocalDip(180, 135));
    Equal(new DipPoint(120, 90), displays[2].ToLocalDip(2800, -620));
    Equal(new DipPoint(-1800, 90), displays[0].ToScreenPixels(120, 90));
    Equal(new DipPoint(180, 135), displays[1].ToScreenPixels(120, 90));
    Equal(new DipPoint(2800, -620), displays[2].ToScreenPixels(120, 90));
    Equal(new DipPoint(181, 136), displays[1].ToScreenPixels(
        displays[1].ToLocalDip(181, 136).X, displays[1].ToLocalDip(181, 136).Y));
}

static void CheckRegion()
{
    PixelRect selection = PixelRect.FromEdges(150, 240, -300, 40);
    Equal(new PixelRect(-300, 40, 450, 200), selection);
    Equal(new PixelRect(-300, 40, 300, 200), selection.Intersect(new(-1920, 0, 1920, 1080)));
    Equal(new PixelRect(0, 40, 150, 200), selection.Intersect(new(0, 0, 2560, 1440)));
    Equal(false, selection.Contains(150, 100));
    Equal(true, selection.Contains(-300, 40));
}

static void CheckColor()
{
    var sample = RgbPixel.FromBgr32([0x56, 0x34, 0x12, 0xFF]);
    Equal("#123456", sample.Format(PixelColorFormat.Hex));
    Equal("rgb(18, 52, 86)", sample.Format(PixelColorFormat.Rgb));
    Equal("hsl(210, 65.4%, 20.4%)", sample.Format(PixelColorFormat.Hsl));
    Equal(sample, RgbPixel.FromBgr32([0x56, 0x34, 0x12, 0]));
    Equal("hsl(0, 0%, 100%)", new RgbPixel(255, 255, 255).Format(PixelColorFormat.Hsl));
}

static void CheckStitching()
{
    var stitch = new ScrollStitcher(24, 100, Frame(0));
    Equal(StitchResult.Added, stitch.AddFrame(Frame(29)));
    Equal(StitchResult.Added, stitch.AddFrame(Frame(75)));
    Equal(175, stitch.Height);
    Pixels(Frame(0, height: 175), stitch.Render());
}

static void CheckRejectedFrames()
{
    var stitch = new ScrollStitcher(24, 100, Frame(0));
    Equal(StitchResult.Duplicate, stitch.AddFrame(Frame(0)));
    Equal(StitchResult.Added, stitch.AddFrame(Frame(23)));
    Equal(StitchResult.Unreliable, stitch.AddFrame(Frame(7)));
    Equal(StitchResult.Unreliable, stitch.AddFrame(Frame(800)));
    Pixels(Frame(0, height: 123), stitch.Render());
    Equal(StitchResult.Added, stitch.AddFrame(Frame(48)));
    Pixels(Frame(0, height: 148), stitch.Render());
}

static void CheckAmbiguousFrames()
{
    var stitch = new ScrollStitcher(24, 100, Frame(0, pattern: 7));
    Equal(StitchResult.Unreliable, stitch.AddFrame(Frame(2, pattern: 7)));
    Equal(100, stitch.Height);
}

static void CheckUndo()
{
    var stitch = new ScrollStitcher(24, 100, Frame(0));
    Equal(false, stitch.Undo());
    Equal(StitchResult.Added, stitch.AddFrame(Frame(31)));
    Equal(StitchResult.Added, stitch.AddFrame(Frame(74)));
    Equal(true, stitch.Undo());
    Pixels(Frame(0, height: 131), stitch.Render());
    Equal(StitchResult.Duplicate, stitch.AddFrame(Frame(31)));
    Equal(StitchResult.Added, stitch.AddFrame(Frame(62)));
    Pixels(Frame(0, height: 162), stitch.Render());
}

static void CheckFrameSize()
{
    var stitch = new ScrollStitcher(24, 100, Frame(0));
    try
    {
        stitch.AddFrame(new byte[32]);
        throw new InvalidOperationException("Accepted a frame with incompatible dimensions.");
    }
    catch (ArgumentException)
    {
        Pixels(Frame(0), stitch.Render());
    }
}

static byte[] Frame(int offset, int height = 100, int pattern = 2048)
{
    const int width = 24;
    const int header = 13;
    var image = new byte[width * height * 4];
    for (int y = 0; y < height; y++)
    {
        int sourceRow = y < header ? 4096 + y : (y - header + offset) % pattern;
        for (int x = 0; x < width; x++)
        {
            int index = (y * width + x) * 4;
            image[index] = (byte)sourceRow;
            image[index + 1] = (byte)(sourceRow >> 8);
            image[index + 2] = (byte)(x * 17 + sourceRow * 13);
            image[index + 3] = 255;
        }
    }
    return image;
}

static void Equal<T>(T expected, T actual)
{
    if (!EqualityComparer<T>.Default.Equals(expected, actual))
        throw new InvalidOperationException($"Expected {expected}. Got {actual}.");
}

static void Pixels(byte[] expected, byte[] actual)
{
    if (!expected.AsSpan().SequenceEqual(actual))
        throw new InvalidOperationException("Output pixels differ from the unscrolled document.");
}
