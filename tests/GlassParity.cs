// SPDX-License-Identifier: GPL-3.0-only
namespace PearMusic;

// Compare the complete composed output against tools/glass/reference.rs,
// including the untouched backdrop outside the rounded corners.
internal static class GlassParity
{
    internal static void Run(string directory)
    {
        using var file = File.OpenRead(Path.Combine(directory, "reference.bin"));
        using var reader = new BinaryReader(file);
        if (!reader.ReadBytes(4).AsSpan().SequenceEqual("LGF1"u8))
            throw new InvalidDataException("Invalid glass fixture header.");
        int cases = reader.ReadInt32();
        if (cases is < 1 or > 100) throw new InvalidDataException("Invalid glass fixture count.");

        using var gl = new GlassDevice();
        int frames = 0, worst = 0;
        long differences = 0, pixels = 0;
        for (int i = 0; i < cases; i++)
        {
            int width = reader.ReadInt32(), height = reader.ReadInt32();
            float radius = reader.ReadSingle();
            if (width < 1 || height < 1 || (long)width * height > 1_600_000 ||
                !float.IsFinite(radius) || radius < 0)
                throw new InvalidDataException("Invalid glass fixture geometry.");

            var source = ReadRaster(reader, width * height);
            foreach (var role in new[] { GlassRole.Regular, GlassRole.Dock, GlassRole.Popover })
            foreach (bool light in new[] { false, true })
            {
                var expected = ReadRaster(reader, source.Length);
                var actual = GlassPipeline.Render(gl, width, height, radius, role, light, source);
                if (actual.Length != expected.Length) throw new InvalidDataException("Wrong rendered image size.");
                int different = 0, max = 0, first = -1;
                for (int p = 0; p < actual.Length; p++)
                {
                    if (expected[p] == actual[p]) continue;
                    if (different++ == 0) first = p;
                    for (int shift = 0; shift < 32; shift += 8)
                        max = Math.Max(max, Math.Abs((byte)(expected[p] >> shift) - (byte)(actual[p] >> shift)));
                }
                if (different > 0)
                {
                    string appearance = light ? "light" : "dark";
                    Console.Error.WriteLine($"{width}x{height} r={radius} {role} {appearance} " +
                        $"{different}/{actual.Length} pixels differ, max channel error {max}. " +
                        $"First mismatch at ({first % width},{first / width}) " +
                        $"Rust {expected[first]:X8}, C# {actual[first]:X8}.");
                }
                differences += different;
                pixels += actual.Length;
                worst = Math.Max(worst, max);
                frames++;
            }
        }
        if (file.Position != file.Length) throw new InvalidDataException("Trailing glass fixture data.");
        Console.WriteLine($"Glass parity on {gl.Renderer} over {frames} frames. " +
                          $"{differences}/{pixels} pixels differ, max channel error {worst}.");
        if (differences > 0) throw new InvalidOperationException("Glass output differs from the Rust reference.");
    }

    private static uint[] ReadRaster(BinaryReader reader, int pixels)
    {
        var image = new uint[pixels];
        for (int i = 0; i < image.Length; i++) image[i] = reader.ReadUInt32();
        return image;
    }
}
