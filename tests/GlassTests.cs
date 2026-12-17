// SPDX-License-Identifier: GPL-3.0-only
using PearMusic;
using System.Numerics;

internal static class GlassTests
{
    internal static void Run()
    {
        var backdrop = LiquidGlass.Backdrop(64, 48, 0x131116, 0xff77bb, null, .8f);
        var cover = Enumerable.Repeat(0xff00ff00u, 4096).ToArray();
        if (backdrop.SequenceEqual(LiquidGlass.Backdrop(64, 48, 0x131116, 0xff77bb, cover, .8f)))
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
    }
}
