// SPDX-License-Identifier: GPL-3.0-only
using System.Numerics;
using System.Runtime.InteropServices;
using System.Text;
using static PearMusic.GlassGL;

namespace PearMusic;

// One offscreen context per render worker. The GL names, attachment and
// shader programs all belong to this unshared context, never to Avalonia.
internal sealed unsafe class GlassDevice : IDisposable
{
    // Lifecycle queries and GL 4.3 texture views supplement glass-core's ABI.
    [DllImport("libEGL.so.1")] private static extern nint eglGetCurrentContext();
    [DllImport("libEGL.so.1")] private static extern uint eglQueryAPI();
    [DllImport("libEGL.so.1")] private static extern nint eglQueryString(nint display, int name);
    [DllImport("libEGL.so.1")] private static extern uint eglTerminate(nint display);
    [DllImport("libGL.so.1")] private static extern void glTexStorage2D(uint target, int levels, uint format, int width, int height);
    [DllImport("libGL.so.1")] private static extern void glTextureView(uint texture, uint target, uint original, uint format,
        uint first, uint levels, uint minLayer, uint layers);

    private const uint Texture0 = 0x84C0, UniformBuffer = 0x8A11;
    private const int Linear = 0x2601, Nearest = 0x2600;
    private const uint Rgba32F = 0x8814;
    private const int MaxTextureBytes = 256 << 20;
    private static readonly object DisplayGate = new();
    private static nint display;
    private static bool owned;
    private static int users;

    private readonly int thread = Environment.CurrentManagedThreadId;
    private readonly uint previousApi;
    private nint context;
    private bool disposed;
    private readonly Dictionary<uint, Image> textures = [];
    private readonly (uint Name, int Capacity)[] buffers = new (uint, int)[16];
    private readonly List<(string Vertex, string Fragment, uint Name)> programs = [];
    private int allocated;
    internal string Renderer { get; }

    private sealed record Image(int Width, int Height, int Levels)
    {
        internal int Bytes;
        internal Dictionary<(int First, int Last), uint>? Views;

        internal (int Width, int Height) Size(int level)
        {
            if ((uint)level >= Levels) throw new ArgumentOutOfRangeException(nameof(level));
            return (Math.Max(1, Width >> level), Math.Max(1, Height >> level));
        }
    }

    private static void AcquireDisplay()
    {
        lock (DisplayGate)
        {
            if (users == 0)
            {
                // EGL_PLATFORM_SURFACELESS_MESA is independent of X11 and Wayland.
                display = eglGetPlatformDisplay(0x31DD, 0, null);
                if (display == 0) throw new InvalidOperationException("Surfaceless EGL unavailable.");
                // A display initialized by another component belongs to that component.
                owned = eglQueryString(display, 0x3054 /* EGL_VERSION */) == 0;
                if (owned && eglInitialize(display, null, null) == 0)
                    throw new InvalidOperationException("EGL initialization failed.");
            }
            users++;
        }
    }

    internal GlassDevice()
    {
        if (!OperatingSystem.IsLinux()) throw new PlatformNotSupportedException("Glass requires Linux EGL.");
        if (eglGetCurrentContext() != 0) throw new InvalidOperationException("Glass requires a separate render thread.");
        previousApi = eglQueryAPI();
        AcquireDisplay();
        try
        {
            if (eglBindAPI(0x30A2) == 0) throw new InvalidOperationException("EGL OpenGL API unavailable.");
            int* configAttrs = stackalloc int[] { 0x3033, 1, 0x3040, 8, 0x3024, 8, 0x3038 };
            nint config;
            int found;
            if (eglChooseConfig(display, configAttrs, &config, 1, &found) == 0 || found != 1)
                throw new InvalidOperationException("No matching EGL config.");
            int* attrs = stackalloc int[] { 0x3098, 4, 0x30FB, 5, 0x30FD, 1, 0x3038 };
            context = eglCreateContext(display, config, 0, attrs);
            if (context == 0 || eglMakeCurrent(display, 0, 0, context) == 0)
                throw new InvalidOperationException("Offscreen OpenGL 4.5 core unavailable.");
            Renderer = Marshal.PtrToStringUTF8((nint)glGetString(0x1F01))
                ?? throw new InvalidOperationException("Unknown OpenGL renderer.");
            uint vao, fbo;
            glGenVertexArrays(1, &vao);
            glBindVertexArray(vao);
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            Check();
        }
        catch { Dispose(); throw; }
    }

    private void Current()
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        if (Environment.CurrentManagedThreadId != thread || eglGetCurrentContext() != context)
            throw new InvalidOperationException("The glass context must be current on its render thread.");
    }

    private static void Check()
    {
        var error = glGetError();
        if (error != 0) throw new InvalidOperationException($"OpenGL error 0x{error:X}.");
    }

    private Image Describe(uint tex)
    {
        Current();
        return textures.TryGetValue(tex, out var image) ? image : throw new ArgumentException("Unknown texture.", nameof(tex));
    }

    internal uint Texture(int width, int height, int levels = 1)
    {
        Current();
        if (width is < 1 or > 4096 || height is < 1 or > 4096)
            throw new ArgumentOutOfRangeException(nameof(width), "Glass dimensions must be 1 to 4096.");
        if (levels < 1 || levels > 1 + BitOperations.Log2((uint)Math.Max(width, height)))
            throw new ArgumentOutOfRangeException(nameof(levels));
        var image = new Image(width, height, levels);
        for (int i = 0; i < levels; i++)
        {
            var (w, h) = image.Size(i);
            image.Bytes += w * h * 4 * sizeof(float);
        }
        if (image.Bytes > MaxTextureBytes - allocated)
            throw new InvalidOperationException("Glass texture budget exceeded.");

        uint name;
        glGenTextures(1, &name);
        try
        {
            // Slot 16 is reserved for uploads, independent of pass inputs 0..15.
            glActiveTexture(Texture0 + 16);
            glBindTexture(GL_TEXTURE_2D, name);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, Linear);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, Linear);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
            // Immutable storage permits sampling views without copying pixels.
            glTexStorage2D(GL_TEXTURE_2D, levels, Rgba32F, width, height);
            Check();
            textures.Add(name, image);
            allocated += image.Bytes;
            return name;
        }
        catch { glDeleteTextures(1, &name); throw; }
    }

    internal void Delete(uint tex)
    {
        Current();
        if (!textures.Remove(tex, out var image)) return;
        allocated -= image.Bytes;
        if (image.Views != null)
            foreach (var id in image.Views.Values)
            {
                uint view = id;
                glDeleteTextures(1, &view);
            }
        glDeleteTextures(1, &tex);
        Check();
    }

    internal void Upload(uint tex, ReadOnlySpan<float> rgba, int level = 0)
    {
        var (w, h) = Describe(tex).Size(level);
        if (rgba.Length != w * h * 4) throw new ArgumentException("RGBA dimensions differ.", nameof(rgba));
        foreach (float value in rgba)
            if (!float.IsFinite(value)) throw new ArgumentException("Non-finite glass input.", nameof(rgba));
        glActiveTexture(Texture0 + 16);
        glBindTexture(GL_TEXTURE_2D, tex);
        fixed (float* pixels = rgba)
            glTexSubImage2D(GL_TEXTURE_2D, level, 0, 0, w, h, GL_RGBA, GL_FLOAT, pixels);
        Check();
    }

    internal void Copy(uint source, int sourceLevel, uint target, int targetLevel)
    {
        var (w, h) = Describe(source).Size(sourceLevel);
        if ((w, h) != Describe(target).Size(targetLevel))
            throw new ArgumentException("Glass copy requires equal mip dimensions.");
        if (source == target && sourceLevel == targetLevel) return;
        glCopyImageSubData(source, GL_TEXTURE_2D, sourceLevel, 0, 0, 0,
            target, GL_TEXTURE_2D, targetLevel, 0, 0, 0, w, h, 1);
        Check();
    }

    // Keep the attachment's mip range intact. NVIDIA can return zeros for a
    // framebuffer read or copy outside a texture's active sampler range.
    private static uint View(Image image, uint tex, int first, int last)
    {
        if (first == 0 && last == image.Levels - 1) return tex;
        image.Views ??= [];
        if (image.Views.TryGetValue((first, last), out var cached)) return cached;
        uint view;
        glGenTextures(1, &view);
        try
        {
            glTextureView(view, GL_TEXTURE_2D, tex, Rgba32F, (uint)first, (uint)(last - first + 1), 0, 1);
            Check();
            image.Views.Add((first, last), view);
            return view;
        }
        catch { glDeleteTextures(1, &view); throw; }
    }

    // Use the binding numbers in the GLSL (3 source, 4 distance field, 5 noise).
    internal void Bind(int slot, uint tex, int first = 0, int last = -1, bool repeat = false, bool nearest = false)
    {
        Current();
        if ((uint)slot >= 16) throw new ArgumentOutOfRangeException(nameof(slot));
        if (tex != 0)
        {
            var image = Describe(tex);
            if (last == -1) last = image.Levels - 1;
            if (first < 0 || first > last || last >= image.Levels)
                throw new ArgumentOutOfRangeException(nameof(first), "Invalid mip range.");
            tex = View(image, tex, first, last);
        }
        glActiveTexture(Texture0 + (uint)slot);
        glBindTexture(GL_TEXTURE_2D, tex);
        if (tex != 0)
        {
            int wrap = repeat ? 0x2901 : 0x812F;
            int filter = nearest ? Nearest : Linear;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, first == last ? filter : nearest ? 0x2700 : 0x2703);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, last - first);
        }
        Check();
    }

    internal void Uniform(int binding, ReadOnlySpan<byte> bytes)
    {
        Current();
        if ((uint)binding >= buffers.Length) throw new ArgumentOutOfRangeException(nameof(binding));
        if (bytes.Length is 0 or > 65536) throw new ArgumentOutOfRangeException(nameof(bytes));
        ref var buffer = ref buffers[binding];
        if (buffer.Name == 0)
        {
            uint id;
            glGenBuffers(1, &id);
            buffer.Name = id;
        }
        glBindBuffer(UniformBuffer, buffer.Name);
        fixed (byte* data = bytes)
        {
            if (bytes.Length > buffer.Capacity)
                glBufferData(UniformBuffer, bytes.Length, data, 0x88E4);
            else glBufferSubData(UniformBuffer, 0, bytes.Length, data);
        }
        glBindBufferRange(UniformBuffer, (uint)binding, buffer.Name, 0, bytes.Length);
        Check();
        buffer.Capacity = Math.Max(bytes.Length, buffer.Capacity);
    }

    private static Exception ShaderError(uint name, bool link)
    {
        const int limit = 16384;
        int length = 0;
        byte* log = stackalloc byte[limit];
        if (link) glGetProgramInfoLog(name, limit, &length, log);
        else glGetShaderInfoLog(name, limit, &length, log);
        return new InvalidOperationException("Glass shader failed. " + Encoding.UTF8.GetString(log, length));
    }

    private static void Attach(uint program, uint kind, string text)
    {
        if (text.Length is 0 or > 1_048_576 || text.Contains('\0'))
            throw new ArgumentException("Invalid glass shader.", nameof(text));
        uint shader = glCreateShader(kind);
        try
        {
            var utf8 = Encoding.UTF8.GetBytes(text);
            fixed (byte* data = utf8)
            {
                byte* source = data;
                int length = utf8.Length;
                glShaderSource(shader, 1, &source, &length);
            }
            glCompileShader(shader);
            int ok;
            glGetShaderiv(shader, 0x8B81, &ok);
            if (ok == 0) throw ShaderError(shader, false);
            glAttachShader(program, shader);
        }
        finally { glDeleteShader(shader); }
    }

    private uint ProgramFor(string vertex, string fragment)
    {
        for (int i = programs.Count - 1; i >= 0; i--)
        {
            var entry = programs[i];
            if (entry.Vertex != vertex || entry.Fragment != fragment) continue;
            if (i != programs.Count - 1)
            {
                programs.RemoveAt(i);
                programs.Add(entry);
            }
            return entry.Name;
        }
        uint name = glCreateProgram();
        try
        {
            Attach(name, 0x8B31, vertex);
            Attach(name, 0x8B30, fragment);
            glLinkProgram(name);
            int ok;
            glGetProgramiv(name, 0x8B82, &ok);
            if (ok == 0) throw ShaderError(name, true);
            Check();
            if (programs.Count == 64)
            {
                glDeleteProgram(programs[0].Name);
                programs.RemoveAt(0);
            }
            programs.Add((vertex, fragment, name));
            return name;
        }
        catch { glDeleteProgram(name); throw; }
    }

    private (int Width, int Height) Target(uint tex, int level)
    {
        var size = Describe(tex).Size(level);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, level);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != 0x8CD5)
            throw new InvalidOperationException("Incomplete glass framebuffer.");
        return size;
    }

    internal void Draw(string fragment, uint target, int level = 0, string? vertex = null, int count = 3)
    {
        if (count != 3 && count != 6) throw new ArgumentOutOfRangeException(nameof(count));
        var (w, h) = Target(target, level);
        glViewport(0, 0, w, h);
        glUseProgram(ProgramFor(vertex ?? DEFAULT_VERTEX, fragment));
        glClearColor(0, 0, 0, 0);
        glClear(0x4000);
        glDrawArrays(4, 0, count);
        Check();
    }

    internal float[] Read(uint target, int level = 0)
    {
        var (w, h) = Describe(target).Size(level);
        float[] rgba = GC.AllocateUninitializedArray<float>(w * h * 4);
        Read(target, rgba, level);
        return rgba;
    }

    internal void Read(uint target, Span<float> rgba, int level = 0)
    {
        var (w, h) = Target(target, level);
        if (rgba.Length != w * h * 4) throw new ArgumentException("RGBA dimensions differ.", nameof(rgba));
        fixed (float* data = rgba)
            glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, data);
        Check();
    }

    public void Dispose()
    {
        if (disposed) return;
        if (thread != Environment.CurrentManagedThreadId)
            throw new InvalidOperationException("Dispose glass on its render thread.");
        disposed = true;
        try
        {
            // The last unshared context owns every texture, program, buffer,
            // VAO and FBO. Destroy it even on partial initialization failure.
            if (context != 0)
            {
                if (eglGetCurrentContext() == context) eglMakeCurrent(display, 0, 0, 0);
                eglDestroyContext(display, context);
            }
            eglBindAPI(previousApi);
        }
        finally
        {
            lock (DisplayGate)
            {
                if (--users == 0 && owned) eglTerminate(display);
            }
        }
    }
}
