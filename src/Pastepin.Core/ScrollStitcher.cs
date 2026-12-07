namespace Pastepin.Core;

public enum StitchResult
{
    Added,
    Duplicate,
    Unreliable,
    LimitReached
}

/// <summary>Stitches downward scroll steps from overlapping, tightly packed BGRA frames.</summary>
public sealed class ScrollStitcher
{
    private const int MaxImageHeight = 30_000;
    private const long MaxImageBytes = 96L * 1024 * 1024;
    private readonly int frameHeight;
    private readonly int stride;
    private readonly List<Segment> segments;

    public ScrollStitcher(int width, int height, byte[] initialFrame)
    {
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(width);
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(height);
        Width = width;
        Height = frameHeight = height;
        stride = checked(width * 4);
        if (height > MaxImageHeight || (long)stride * height > MaxImageBytes)
            throw new ArgumentOutOfRangeException(nameof(height), "The capture region is too large.");

        ValidateFrame(initialFrame);
        segments = [new Segment(FingerprintRows(initialFrame), (byte[])initialFrame.Clone())];
    }

    public int Width { get; }
    public int Height { get; private set; }

    public StitchResult AddFrame(byte[] frame)
    {
        ValidateFrame(frame);
        var current = FingerprintRows(frame);
        var previous = segments[^1].Rows;
        if (current.AsSpan().SequenceEqual(previous))
            return StitchResult.Duplicate;

        var offset = FindOffset(previous, current);
        if (offset == 0)
            return StitchResult.Unreliable;

        int nextHeight = Height + offset;
        if (nextHeight > MaxImageHeight || (long)stride * nextHeight > MaxImageBytes)
            return StitchResult.LimitReached;

        // Only the newly revealed rows are needed in the output. Keep compact
        // fingerprints for Undo so earlier full frames don't accumulate in memory.
        var tail = frame.AsSpan((frameHeight - offset) * stride).ToArray();
        segments.Add(new Segment(current, tail));
        Height = nextHeight;
        return StitchResult.Added;
    }

    public bool Undo()
    {
        if (segments.Count == 1)
            return false;

        Height -= segments[^1].Pixels.Length / stride;
        segments.RemoveAt(segments.Count - 1);
        return true;
    }

    public byte[] Render()
    {
        var pixels = new byte[Height * stride];
        int nextByte = 0;
        foreach (var segment in segments)
        {
            segment.Pixels.CopyTo(pixels, nextByte);
            nextByte += segment.Pixels.Length;
        }
        return pixels;
    }

    private void ValidateFrame(byte[] frame)
    {
        ArgumentNullException.ThrowIfNull(frame);
        if (frame.Length != stride * frameHeight)
            throw new ArgumentException("The frame dimensions changed during capture.", nameof(frame));
    }

    private ulong[] FingerprintRows(byte[] frame)
    {
        // Sample across each row at full vertical resolution. Use all columns on
        // narrow captures and ignore alpha because desktop capture provides RGB.
        var rows = new ulong[frameHeight];
        int samples = Math.Min(128, Width);
        for (int y = 0; y < rows.Length; y++)
        {
            ulong hash = 14695981039346656037UL;
            int start = y * stride;
            for (int sample = 0; sample < samples; sample++)
            {
                int x = (int)((2L * sample + 1) * Width / (2L * samples));
                int index = start + x * 4;
                uint rgb = (uint)(frame[index] | frame[index + 1] << 8 | frame[index + 2] << 16);
                hash = unchecked((hash ^ rgb) * 1099511628211UL);
            }
            rows[y] = hash;
        }
        return rows;
    }

    private static int FindOffset(ulong[] previous, ulong[] current)
    {
        int height = previous.Length;
        int minOverlap = Math.Clamp(height / 8, 12, 72);
        int fixedTop = 0;
        while (fixedTop < height && previous[fixedTop] == current[fixedTop])
            fixedTop++;

        // Weight distinctive rows so repeated backgrounds and ruled lines do
        // not produce confident matches on their own.
        var repetitions = new Dictionary<ulong, int>();
        foreach (ulong row in previous)
            repetitions[row] = repetitions.GetValueOrDefault(row) + 1;
        var distinctive = Array.ConvertAll(previous, row => repetitions[row] <= 3);
        double best = 0;
        double nextBest = 0;
        int bestOffset = 0;
        for (int offset = 1; offset <= height - fixedTop - minOverlap; offset++)
        {
            int length = height - offset - fixedTop;
            int totalMatches = 0;
            int distinctiveMatches = 0;
            for (int row = fixedTop; row < height - offset; row++)
            {
                int previousRow = row + offset;
                if (previous[previousRow] != current[row])
                    continue;

                totalMatches++;
                if (distinctive[previousRow])
                    distinctiveMatches++;
            }

            double agreement = (double)totalMatches / length;
            if (agreement < .90 || distinctiveMatches < Math.Min(6, minOverlap / 2))
                continue;

            double score = agreement * .7 + Math.Min(1, distinctiveMatches / 24d) * .3;
            if (score > best)
            {
                nextBest = best;
                best = score;
                bestOffset = offset;
            }
            else
            {
                nextBest = Math.Max(nextBest, score);
            }
        }

        return best - nextBest >= .06 ? bestOffset : 0;
    }

    private sealed record Segment(ulong[] Rows, byte[] Pixels);
}
