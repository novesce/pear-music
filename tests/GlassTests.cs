// SPDX-License-Identifier: GPL-3.0-only
using PearMusic;
using System.Numerics;

internal static class GlassTests
{
    internal static void Run()
    {
        var backdrop = LiquidGlass.Backdrop(64, 48, 0x131116, 0xff77bb, null, .8f);
        var cover = Enumerable.Repeat(0xff00ff00u, 4096).ToArray();
        if (backdrop.SequenceEqual(LiquidGlass.Backdrop(64, 48, 0x131116, 0xff77bb, LiquidGlass.SoftenCover(cover), .8f)))
            throw new Exception("Missing artwork tint.");
        var renderer = new LiquidGlass(64, 48, backdrop);
        var face = new LiquidGlass.Surface(200, 100, 24, new Vector2(-1,-1), new(66,50), 0x222222, .8f, false);
        var pixels = renderer.Render(face);
        if (pixels.Length != 20000 || pixels[0] != 0 || pixels[^1] != 0 || pixels[10100] >> 24 != 255 ||
            pixels[100] == pixels[10100] || !pixels.SequenceEqual(renderer.Render(face)) ||
            pixels.SequenceEqual(renderer.Render(face with { Strength = .15f })) ||
            pixels.SequenceEqual(renderer.Render(face with { Light = true })))
            throw new Exception("Glass coverage, edge light, intensity or deterministic rendering failed.");
        try { renderer.Render(face, new CancellationToken(true)); throw new Exception("Stale frame."); }
        catch (OperationCanceledException) { }
        try { renderer.Render(face with { Width = 8000 }); throw new Exception("Surface not bounded."); }
        catch (ArgumentOutOfRangeException) { }

        ArtworkWash();
        SoftwareLooks();
    }

    private static void ArtworkWash()
    {
        const int w = 384, h = 256;
        const uint red = 0xffff0000, blue = 0xff0000ff;
        // A neutral theme isolates the artwork's color from the background light.
        static uint[] Render(uint[]? art) => LiquidGlass.Backdrop(w, h, 0xff181818, 0xff888888,
            art == null ? null : LiquidGlass.SoftenCover(art), 1);
        static int Hue(uint pixel) => (byte)(pixel >> 16) - (byte)pixel;
        var plain = Render(null);
        var quadrants = Render(Enumerable.Range(0, 64 * 64)
            .Select(i => (i % 64 < 32) == (i / 64 < 32) ? red : blue).ToArray());
        if (Hue(quadrants[h / 4 * w + w / 4]) < 5 || Hue(quadrants[3 * h / 4 * w + w / 4]) > -5)
            throw new Exception("The backdrop lost the cover's broad red and blue regions.");
        for (int y = 1; y < h; y++)
        for (int x = 1; x < w; x++)
        {
            int i = y * w + x, hue = Hue(quadrants[i]);
            if (Math.Abs(hue - Hue(quadrants[i - 1])) > 12 || Math.Abs(hue - Hue(quadrants[i - w])) > 12)
                throw new Exception("A hard cover edge left a visible step in the backdrop.");
        }
        var checker = Render(Enumerable.Range(0, 64 * 64)
            .Select(i => ((i + i / 64) & 1) == 0 ? red : blue).ToArray());
        for (int y = h / 8; y < 7 * h / 8; y++)
        for (int x = w / 8; x < 7 * w / 8; x++)
            if (Math.Abs(Hue(checker[y * w + x])) > 4)
                throw new Exception("Fine checker texture is visible behind the controls.");
        if (plain.All(p => p == plain[0]) || !plain.SequenceEqual(Render(null)))
            throw new Exception("The no-art backdrop should retain its original light gradient.");
    }

    private static void SoftwareLooks()
    {
        // A small checkerboard exposes blur and edge dispersion without a GL
        // context, album art, window system, or machine-specific golden image.
        var chart = Enumerable.Range(0, 64 * 48)
            .Select(i => ((i % 64 / 3 + i / 64 / 3) & 1) == 0 ? 0xffe4cfb8u : 0xff314075u).ToArray();
        var renderer = new LiquidGlass(64, 48, chart);
        var face = new LiquidGlass.Surface(64, 48, 12, new Vector2(-.5f), new(64, 48), 0x242839, 1, false,
            Accent: 0xff0000);
        const int center = 24 * 64 + 32;
        foreach (bool light in new[] { false, true })
        {
            var frames = new Dictionary<GlassLook, uint[]>();
            foreach (var look in Enum.GetValues<GlassLook>())
            {
                var panel = face with { Look = look, Light = light };
                var image = renderer.Render(panel);
                if (frames.Values.Any(other => other.SequenceEqual(image)))
                    throw new Exception($"Indistinguishable software glass look {look}.");
                frames.Add(look, image);
                if (image.SequenceEqual(renderer.Render(panel with { Diffusion = 0 })) ||
                    image.SequenceEqual(renderer.Render(panel with { Diffusion = 100 })))
                    throw new Exception($"Software diffusion stalled for {look}.");

                var tinted = renderer.Render(panel with { TintAmount = 1 });
                if ((byte)(tinted[center] >> 16) <= (byte)(image[center] >> 16) ||
                    (byte)(tinted[center] >> 8) >= (byte)(image[center] >> 8))
                    throw new Exception($"Software accent tint missing for {look}.");
                var off = renderer.Render(panel with { Strength = 0, TintAmount = 1 });
                for (int i = 0; i < image.Length; i++)
                {
                    uint alpha = image[i] >> 24;
                    if (alpha != tinted[i] >> 24 || alpha != off[i] >> 24 ||
                        (alpha > 0 && (off[i] & 0xffffff) != panel.Tint))
                        throw new Exception($"Glass intensity or tint changed coverage or left a lens at zero for {look}.");
                }
            }
            static int Contrast(uint[] frame) => Math.Abs((byte)frame[center] - (byte)frame[center + 3]);
            if (Contrast(frames[GlassLook.Frosted]) >= Contrast(frames[GlassLook.Clear]))
                throw new Exception("Frosted software glass lost its softer focus.");
        }
    }
}
