// SPDX-License-Identifier: GPL-3.0-only
using System.Buffers;
using System.Numerics;

namespace PearMusic;

// Sample Pear's own backdrop for each panel. On displays without GL 4.5,
// use a reduced CPU blur and analytic lens so the UI remains usable.
internal sealed class LiquidGlass
{
    internal const int CoverSide = 64;
    private readonly int width, height;
    private readonly Vector3[] sharp;
    private Vector3[]? fallback;

    internal LiquidGlass(int width, int height, uint[] pixels)
    {
        if (width < 2 || height < 2 || width > 1024 || height > 1024 || pixels.Length != width * height)
            throw new ArgumentException("Invalid glass backdrop.");
        this.width = width;
        this.height = height;
        sharp = Array.ConvertAll(pixels, Rgb);
    }

    private Vector3[] Frost()
    {
        var frost = new Vector3[sharp.Length];
        Soften(sharp, frost, width, height);
        return frost;
    }

    private static void Soften(Vector3[] source, Vector3[] result, int width, int height,
        int radius = 4, CancellationToken stop = default)
    {
        // Two separable boxes approximate a Gaussian. Extend edge pixels
        // rather than importing a dark fringe from outside the window.
        var scratch = ArrayPool<Vector3>.Shared.Rent(width * height);
        try
        {
            for (int i = 0; i < 2; i++)
            {
                stop.ThrowIfCancellationRequested();
                Blur(i == 0 ? source : result, scratch, width, height, 1, width, radius);
                Blur(scratch, result, height, width, width, 1, radius);
            }
        }
        finally { ArrayPool<Vector3>.Shared.Return(scratch); }
    }

    private static void Blur(Vector3[] from, Vector3[] to, int count, int rows, int dx, int dy, int radius)
    {
        for (int y = 0; y < rows; y++)
        {
            var sum = Vector3.Zero;
            int start = y * dy;
            for (int i = -radius; i <= radius; i++) sum += from[start + Math.Clamp(i, 0, count - 1) * dx];
            for (int i = 0; i < count; i++)
            {
                to[start + i * dx] = sum / (2 * radius + 1);
                sum += from[start + Math.Min(i + radius + 1, count - 1) * dx]
                     - from[start + Math.Max(0, i - radius) * dx];
            }
        }
    }

    private static Vector3 Rgb(uint pixel) => new((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255);
    private static uint Pack(Vector3 color, byte alpha = 255)
    {
        var c = Vector3.Clamp(color + new Vector3(.5f), Vector3.Zero, new Vector3(255));
        return (uint)alpha << 24 | (uint)c.X << 16 | (uint)c.Y << 8 | (uint)c.Z;
    }

    private Vector3 Read(Vector3[] pixels, Vector2 uv) => Read(pixels, uv, width, height);

    private static Vector3 Read(Vector3[] pixels, Vector2 uv, int width, int height)
    {
        float x = Math.Clamp(uv.X, 0, width - 1), y = Math.Clamp(uv.Y, 0, height - 1);
        int ix = Math.Min((int)x, width - 2), iy = Math.Min((int)y, height - 2);
        int k = iy * width + ix;
        return Vector3.Lerp(Vector3.Lerp(pixels[k], pixels[k + 1], x - ix),
            Vector3.Lerp(pixels[k + width], pixels[k + width + 1], x - ix), y - iy);
    }

    // Filter once per cover, before magnifying its small color field across
    // the window. The original cover and the glass lenses stay sharp.
    internal static Vector3[] SoftenCover(uint[] pixels)
    {
        if (pixels.Length != CoverSide * CoverSide) throw new ArgumentException("Invalid cover dimensions.");
        var colors = Array.ConvertAll(pixels, Rgb);
        Soften(colors, colors, CoverSide, CoverSide);
        return colors;
    }

    // Crystal can sample the original image even at the very edge of the
    // lens. Filter the whole page before either renderer sees it, so a
    // sharp heading never reappears beneath the dialog's own text.
    internal static LiquidGlass DialogBackdrop(int width, int height, uint[] pixels, uint tint,
        double ratio, CancellationToken stop = default)
    {
        stop.ThrowIfCancellationRequested();
        var page = new LiquidGlass(width, height, pixels);
        var panel = Rgb(tint);
        for (int i = 0; i < pixels.Length; i++)
        {
            // Snapshots contain premultiplied RGB. Fill missing opacity
            // with the panel color and limit contrast in both themes.
            float alpha = (pixels[i] >> 24) / 255f;
            page.sharp[i] = panel + .4f * (page.sharp[i] - panel * alpha);
        }
        // Keep the blur width in logical units when the capture is capped.
        int radius = Math.Clamp((int)Math.Round(26 * ratio), 1, 26);
        Soften(page.sharp, page.sharp, width, height, radius, stop);
        return page;
    }

    // Keep a dim, continuous wash behind the controls. A cover is optional.
    // The procedural light bands give the lenses detail even when offline.
    internal static uint[] Backdrop(int w, int h, uint background, uint accent, Vector3[]? art, float amount)
    {
        var ink = Rgb(background);
        var rose = Rgb(accent);
        var cool = new Vector3(rose.Z, rose.Y, rose.X);
        var field = new uint[checked(w * h)];
        var step = new Vector2((float)CoverSide / w, (float)CoverSide / h);
        for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            float u = (float)x / w, v = (float)y / h;
            float curve = .28f * MathF.Sin(u * 5.2f - v * 2.5f);
            float band = MathF.Abs(v - .77f - curve);
            float glow = MathF.Exp(-band * 12) + .42f * MathF.Exp(-30 * MathF.Abs(u - .16f + curve));
            var hue = Vector3.Lerp(rose, cool, .5f - .5f * MathF.Cos(7 * u + 3 * v));
            if (art != null)
            {
                var uv = new Vector2(x + .5f, y + .5f) * step - new Vector2(.5f);
                var cover = Read(art, uv, CoverSide, CoverSide);
                hue = Vector3.Lerp(hue, cover, .68f);
            }
            float edge = Math.Clamp(1.15f - 3 * u + .5f * v, 0, 1);
            field[y * w + x] = Pack(Vector3.Lerp(ink, hue, amount * (.04f + .16f * edge + .23f * glow)));
        }
        return field;
    }

    internal readonly record struct Surface(int Width, int Height, float Radius, Vector2 Origin,
        Vector2 Extent, uint Tint, float Strength, bool Light, GlassRole Role = GlassRole.Regular,
        GlassLook Look = GlassLook.Default, int Diffusion = 50, uint Accent = 0, float TintAmount = 0);

    // Tint the lens, then fade the whole effect back to the original panel.
    // Precompute the weights once per surface for both rendering paths.
    private readonly struct Coating
    {
        private readonly Vector3 wash;
        private readonly float transmission;

        internal Coating(Surface face)
        {
            float intensity = Math.Clamp(face.Strength, 0, 1);
            float accent = .24f * Math.Clamp(face.TintAmount, 0, 1);
            wash = Rgb(face.Tint) * (1 - intensity) + Rgb(face.Accent) * (intensity * accent);
            transmission = intensity * (1 - accent);
        }

        internal uint Apply(Vector3 color, byte alpha = 255) => Pack(wash + color * transmission, alpha);
    }

    private uint[] RenderPanel(GlassDevice device, Surface face, CancellationToken stop)
    {
        int w = face.Width, h = face.Height;
        var pixels = GC.AllocateUninitializedArray<uint>(w * h);
        var step = face.Extent / new Vector2(w, h);
        for (int y = 0; y < h; y++)
        {
            stop.ThrowIfCancellationRequested();
            for (int x = 0; x < w; x++)
                pixels[y * w + x] = Pack(Read(sharp, face.Origin + new Vector2(x + .5f, y + .5f) * step));
        }

        GlassPipeline.RenderInPlace(device, w, h, face.Radius, face.Role, face.Light, pixels, stop, face.Look, face.Diffusion);
        // Avalonia clips the brush to its border. At full intensity the
        // composed Rust-equivalent pixels reach the brush unchanged.
        if (face.Strength < 1 || face.TintAmount > 0)
        {
            var coating = new Coating(face);
            for (int i = 0; i < pixels.Length; i++)
                pixels[i] = coating.Apply(Rgb(pixels[i]));
        }
        return pixels;
    }

    internal uint[] Render(Surface face, CancellationToken stop = default, GlassDevice? device = null)
    {
        int w = face.Width, h = face.Height;
        if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || w * h > 1600000)
            throw new ArgumentOutOfRangeException(nameof(face));
        stop.ThrowIfCancellationRequested();
        if (device != null) return RenderPanel(device, face, stop);
        var frost = fallback ??= Frost();
        var pixels = new uint[w * h];
        var half = new Vector2(w, h) * .5f;
        float radius = Math.Clamp(face.Radius, 0, Math.Min(half.X, half.Y));
        float bevel = Math.Clamp(radius * .84f, 3, 26);
        // Reuse one blurred backdrop on software drivers. Each recipe mixes
        // it with the sharp image and adjusts how much light passes through.
        float diffusion = Math.Clamp(face.Diffusion / 100f, 0, 1);
        var (softness, transmission, bend) = face.Look switch
        {
            GlassLook.Clear => (.72f * diffusion, .65f, 1f),
            GlassLook.Frosted => (.80f + .20f * diffusion, .35f, 1f),
            GlassLook.Vivid => (.88f * diffusion, .55f, 1.35f),
            GlassLook.Crystal => (.03f + .52f * diffusion, .74f, 3.4f),
            _ when face.Role == GlassRole.Dock => (.82f * diffusion, .57f, 1f),
            _ => (.50f + .50f * diffusion, face.Role == GlassRole.Popover ? .39f : .43f, 1f)
        };
        transmission *= 1.2f - .4f * diffusion;
        bool crystal = face.Look == GlassLook.Crystal;
        float dispersion = crystal ? .32f : .09f;
        float refraction = Math.Min(bevel * 2.6f * bend, Math.Min(half.X, half.Y));
        var coating = new Coating(face);
        var step = face.Extent / (half * 2);
        var tint = Rgb(face.Tint);
        for (int y = 0; y < h; y++)
        {
            stop.ThrowIfCancellationRequested();
            for (int x = 0; x < w; x++)
            {
                var point = new Vector2(x + .5f, y + .5f);
                var p = point - half;
                var q = Vector2.Abs(p) - half + new Vector2(radius);
                var corner = Vector2.Max(q, Vector2.Zero);
                float arc = corner.Length();
                float d = radius - arc - Math.Min(Math.Max(q.X, q.Y), 0);
                if (d <= -.5f) continue;
                float curve = Math.Clamp(1 - d / bevel, 0, 1);
                var uv = face.Origin + point * step;
                var color = Read(frost, uv);
                if (softness < 1) color = Vector3.Lerp(Read(sharp, uv), color, softness);
                float specular = 0;
                if (curve > 0)
                {
                    var normal = arc > 1e-5f ? corner / arc : q.X > q.Y ? Vector2.UnitX : Vector2.UnitY;
                    normal *= new Vector2(MathF.CopySign(1, p.X), MathF.CopySign(1, p.Y));
                    float slope = curve * curve;
                    var move = step * normal * (slope * refraction);
                    var green = Read(sharp, uv - move);
                    var fringe = new Vector3(Read(sharp, uv - move * (1 + dispersion)).X, green.Y,
                        Read(sharp, uv - move * (1 - dispersion)).Z);
                    color = Vector3.Lerp(color, fringe, curve);
                    float light = Vector2.Dot(normal, new Vector2(-.51f, -.86f));
                    float edge = Math.Clamp(1.8f - d * 1.1f, 0, 1);
                    specular = (edge * (.33f + .67f * light * light) + slope * slope * .24f)
                               * (light > 0 ? 1 : .7f);
                }
                // Crystal uses the prismatic edge without a white specular rim.
                float shine = crystal ? 0 : .04f * (1 - point.Y / h) + .06f * curve + .68f * specular;
                var baseColor = Vector3.Lerp(tint, color, Math.Min(1, transmission + .28f * curve));
                var lit = Vector3.Lerp(baseColor, new Vector3(255), shine);
                if (face.Light) lit *= 1 - .13f * curve * (1 - specular);
                pixels[y * w + x] = coating.Apply(lit, (byte)(255 * Math.Clamp(d + .5f, 0, 1)));
            }
        }
        return pixels;
    }
}
