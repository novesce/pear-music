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
        if (!reader.ReadBytes(4).AsSpan().SequenceEqual("LGF2"u8))
            throw new InvalidDataException("Invalid glass fixture header.");
        int cases = reader.ReadInt32();
        if (cases is < 1 or > 100) throw new InvalidDataException("Invalid glass fixture count.");

        using var gl = new GlassDevice();
        var tested = new HashSet<GlassLook>();
        int frames = 0, worst = 0;
        long differences = 0, pixels = 0;
        for (int i = 0; i < cases; i++)
        {
            int width = reader.ReadInt32(), height = reader.ReadInt32();
            float radius = reader.ReadSingle();
            if (width < 1 || height < 1 || (long)width * height > 1_600_000 ||
                !float.IsFinite(radius) || radius < 0)
                throw new InvalidDataException("Invalid glass fixture geometry.");

            var settings = new (GlassLook Look, int Diffusion)[reader.ReadByte()];
            for (int j = 0; j < settings.Length; j++)
            {
                var look = (GlassLook)reader.ReadByte();
                int diffusion = reader.ReadByte();
                if (!Enum.IsDefined(look) || diffusion > 100)
                    throw new InvalidDataException("Invalid glass look or diffusion.");
                settings[j] = (look, diffusion);
                tested.Add(look);
            }
            if (!settings.Contains((GlassLook.Default, 50)))
                throw new InvalidDataException("Missing default glass panel.");
            var source = ReadRaster(reader, width * height);
            foreach (var (look, diffusion) in settings)
            foreach (var role in new[] { GlassRole.Regular, GlassRole.Dock, GlassRole.Popover })
            foreach (bool light in new[] { false, true })
            {
                var expected = ReadRaster(reader, source.Length);
                var actual = GlassPipeline.Render(gl, width, height, radius, role, light, source,
                    look: look, diffusion: diffusion);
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
                    Console.Error.WriteLine($"{width}x{height} r={radius} {look} {diffusion}% {role} {appearance} " +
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
        if (!tested.SetEquals(Enum.GetValues<GlassLook>()))
            throw new InvalidDataException("Missing reference frames for a glass look.");
        Console.WriteLine($"Glass parity on {gl.Renderer} over {tested.Count} looks and {frames} frames. " +
                          $"{differences}/{pixels} pixels differ, max channel error {worst}.");
        if (differences > 0) throw new InvalidOperationException("Glass output differs from the Rust reference.");
        CheckPanelBuffers(gl);
    }

    private static void CheckPanelBuffers(GlassDevice gl)
    {
        // Never let native glReadPixels write outside a caller-owned span.
        uint target = gl.Texture(2, 2);
        try
        {
            gl.Read(target, stackalloc float[15]);
            throw new Exception("Glass readback accepted a short destination.");
        }
        catch (ArgumentException) { }
        finally { gl.Delete(target); }

        // Measure the same two panes as the desktop after warming the JIT and
        // shader cache. The displayed rasters must survive their render jobs.
        var field = LiquidGlass.Backdrop(413, 286, 0xff112233, 0xffbeef, null, .7f);
        var renderer = new LiquidGlass(413, 286, field);
        var rail = new LiquidGlass.Surface(222, 835, 28, new(4, 26), new(59, 223), 0xff111111, .7f, false);
        var dock = new LiquidGlass.Surface(1520, 115, 35, new(4, 252), new(405, 30), 0xff191919,
            .7f, false, GlassRole.Dock);
        var expected = renderer.Render(rail, device: gl);
        _ = renderer.Render(dock, device: gl);
        long start = GC.GetAllocatedBytesForCurrentThread();
        var sidebar = renderer.Render(rail, device: gl);
        var player = renderer.Render(dock, device: gl);
        long allocated = GC.GetAllocatedBytesForCurrentThread() - start;
        long output = (sidebar.Length + player.Length) * sizeof(uint);
        if (!expected.AsSpan().SequenceEqual(sidebar) || ReferenceEquals(expected, sidebar))
            throw new Exception("A later panel overwrote a retained glass bitmap.");
        Console.WriteLine($"Glass pair allocated {allocated} managed bytes, including {output} bytes of output.");
        if (allocated > output + 64 * 1024)
            throw new Exception("Excess managed allocations during glass rendering.");
    }

    private static uint[] ReadRaster(BinaryReader reader, int pixels)
    {
        var image = new uint[pixels];
        for (int i = 0; i < image.Length; i++) image[i] = reader.ReadUInt32();
        return image;
    }
}
