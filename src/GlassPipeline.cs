// SPDX-License-Identifier: GPL-3.0-only
using System.Runtime.InteropServices;

namespace PearMusic;

// The one-group SDR path in glass-core's Frame::render_groups. The same device
// draws every pane of a refresh, so programs are compiled once per batch.
internal static class GlassPipeline
{
    private static readonly string Distance = Shader(GlassPass.Distance);
    private static readonly string Blur = Shader(GlassPass.Blur);
    private static readonly string Material = Shader(GlassMaterial.Shader);
    private static readonly float[] Linear = Enumerable.Range(0, 256).Select(i => GlassPass.Decode(i / 255f)).ToArray();

    private static string Shader(string name)
    {
        using var stream = typeof(GlassPipeline).Assembly.GetManifestResourceStream("Pear.Glass." + name)
            ?? throw new InvalidOperationException($"Missing glass resource {name}.");
        using var reader = new StreamReader(stream);
        return reader.ReadToEnd();
    }

    private static void Floats(GlassDevice gl, int slot, ReadOnlySpan<float> data) =>
        gl.Uniform(slot, MemoryMarshal.AsBytes(data));

    private static void Downsample(GlassDevice gl, uint pyramid, int width, int height,
        int levels, CancellationToken token)
    {
        if (levels == 1) return;
        // Never read a texture attached to the draw framebuffer.
        uint scratch = gl.Texture(Math.Max(1, width / 2), Math.Max(1, height / 2), levels - 1);
        try
        {
            for (int level = 1; level < levels; level++)
            {
                token.ThrowIfCancellationRequested();
                width = Math.Max(1, width / 2);
                height = Math.Max(1, height / 2);
                gl.Bind(3, pyramid, level - 1, level - 1);
                Floats(gl, 1, [1f / width, 1f / height, 0, 0]);
                gl.Draw(Blur, scratch, level - 1);
                gl.Copy(scratch, level - 1, pyramid, level);
            }
        }
        finally { gl.Delete(scratch); }
    }

    // Opaque ARGB input and output. The full pane, including the pixels outside
    // the continuous corners, is composited onto the original backdrop.
    internal static uint[] Render(GlassDevice gl, int width, int height, float radius, GlassRole role,
        bool light, ReadOnlySpan<uint> backdrop, CancellationToken token = default,
        GlassLook look = GlassLook.Default, int diffusion = 50)
    {
        token.ThrowIfCancellationRequested();
        if (backdrop.Length > 1_600_000) throw new ArgumentException("Invalid glass panel size.", nameof(backdrop));
        var result = backdrop.ToArray();
        RenderInPlace(gl, width, height, radius, role, light, result, token, look, diffusion);
        return result;
    }

    // The desktop already owns a fresh panel raster. Keep that allocation
    // through presentation and use one bounded, synchronous staging area for
    // upload and readback. No per-thread pool retains a full-size idle frame.
    internal static unsafe void RenderInPlace(GlassDevice gl, int width, int height, float radius, GlassRole role,
        bool light, Span<uint> backdrop, CancellationToken token = default,
        GlassLook look = GlassLook.Default, int diffusion = 50)
    {
        token.ThrowIfCancellationRequested();
        var material = GlassMaterial.Create(width, height, light, role, look, diffusion);
        if (backdrop.Length != width * height || backdrop.Length > 1_600_000)
            throw new ArgumentException("Invalid glass panel size.", nameof(backdrop));
        if (!float.IsFinite(radius) || radius < 0 || radius > 4096)
            throw new ArgumentOutOfRangeException(nameof(radius));

        int count = checked(backdrop.Length * 4);
        void* staging = NativeMemory.Alloc((nuint)count, sizeof(float));
        try
        {
            Draw(gl, width, height, radius, material, backdrop, new Span<float>(staging, count), token);
        }
        finally { NativeMemory.Free(staging); }
    }

    private static void Draw(GlassDevice gl, int width, int height, float radius, GlassMaterial material,
        Span<uint> backdrop, Span<float> pixels, CancellationToken token)
    {
        for (int i = 0; i < backdrop.Length; i++)
        {
            if ((i & 8191) == 0) token.ThrowIfCancellationRequested();
            uint color = backdrop[i];
            pixels[4 * i] = Linear[(byte)(color >> 16)];
            pixels[4 * i + 1] = Linear[(byte)(color >> 8)];
            pixels[4 * i + 2] = Linear[(byte)color];
            pixels[4 * i + 3] = 1;
        }

        uint sdf = 0, pyramid = 0, output = 0;
        try
        {
            sdf = gl.Texture(width, height);
            Floats(gl, 1, GlassPass.Geometry(width, height, radius));
            Floats(gl, 10, GlassPass.Transform(width, height));
            gl.Draw(Distance, sdf, vertex: GlassPass.GeometryVertex);

            pyramid = gl.Texture(width, height, material.BlurLevels);
            gl.Upload(pyramid, pixels);
            Downsample(gl, pyramid, width, height, material.BlurLevels, token);

            output = gl.Texture(width, height);
            gl.Bind(3, pyramid);
            gl.Bind(4, sdf, nearest: true);
            gl.Uniform(1, material.Uniforms);
            Floats(gl, 6, [1, 0, 0, 0]); // SDR
            Span<byte> extension = stackalloc byte[32];
            extension.Clear();
            material.Extension.CopyTo(extension);
            gl.Uniform(9, extension);
            gl.Draw(Material, output);
            // Upload consumed the CPU data. The original colors are still
            // available, losslessly, in the caller's packed panel.
            gl.Read(output, pixels);
        }
        finally
        {
            gl.Delete(output);
            gl.Delete(pyramid);
            gl.Delete(sdf);
        }

        for (int i = 0; i < backdrop.Length; i++)
        {
            if ((i & 8191) == 0) token.ThrowIfCancellationRequested();
            int j = i * 4;
            float alpha = pixels[j + 3];
            uint color = backdrop[i];
            backdrop[i] = 0xff000000 | Channel(pixels[j], Linear[(byte)(color >> 16)], alpha) << 16
                | Channel(pixels[j + 1], Linear[(byte)(color >> 8)], alpha) << 8
                | Channel(pixels[j + 2], Linear[(byte)color], alpha);
        }
    }

    private static uint Channel(float front, float back, float alpha)
    {
        float encoded = GlassPass.Encode(GlassPass.Over(front, back, alpha));
        return (uint)MathF.Round(Math.Clamp(encoded, 0, 1) * 255, MidpointRounding.AwayFromZero);
    }
}
