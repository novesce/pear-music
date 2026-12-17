// SPDX-License-Identifier: GPL-3.0-only
using System.Runtime.InteropServices;

namespace PearMusic;

// This private child has no account or file IPC. It receives only mix
// settings and deck changes. Its six planar ports use PipeWire's DSP ABI.
internal sealed class MixWorker
{
    private const string Library = "libpipewire-0.3.so.0";
    [DllImport(Library)] private static extern void pw_init(nint argc, nint argv);
    [DllImport(Library)] private static extern nint pw_main_loop_new(nint props);
    [DllImport(Library)] private static extern nint pw_main_loop_get_loop(nint loop);
    [DllImport(Library)] private static extern int pw_main_loop_run(nint loop);
    [DllImport(Library)] private static extern void pw_main_loop_quit(nint loop);
    [DllImport(Library)] private static extern void pw_main_loop_destroy(nint loop);
    [DllImport(Library)] private static extern nint pw_properties_new_string(string props);
    [DllImport(Library)] private static extern nint pw_filter_new_simple(nint loop, string name, nint props, nint events, nint data);
    [DllImport(Library)] private static extern nint pw_filter_add_port(nint filter, int direction, int flags, nuint size, nint props, nint parameters, uint count);
    [DllImport(Library)] private static extern int pw_filter_connect(nint filter, int flags, nint parameters, uint count);
    [DllImport(Library)] private static extern void pw_filter_destroy(nint filter);
    [DllImport(Library)] private static extern nint pw_filter_get_dsp_buffer(nint port, uint frames);

    private delegate void Process(nint data, nint position);
    private readonly nint[] ports = new nint[6];
    private readonly AutoMix mixer = new();
    private readonly HeadphoneScene scene = new();
    private volatile bool virtualize;
    private readonly float[] zero = new float[32768];
    private unsafe void Render(nint data, nint position)
    {
        if (position == 0) return;
        // spa_io_position starts with spa_io_clock. Linux 64-bit ABI offsets
        // for its rate denominator and uint64 duration are 84 and 96.
        ulong frames = *(ulong*)(position + 96);
        if (frames is 0 or > 32768) return;
        int hz = *(int*)(position + 84);
        int n = (int)frames;
        Span<float> Port(int i)
        {
            var p = pw_filter_get_dsp_buffer(ports[i], (uint)n);
            return p == 0 ? default : new Span<float>((void*)p, n);
        }
        ReadOnlySpan<float> Input(int i) => Port(i) is { IsEmpty: false } span ? span : zero.AsSpan(0, n);
        var left = Port(4);
        var right = Port(5);
        if (left.IsEmpty || right.IsEmpty) { left.Clear(); right.Clear(); return; }
        mixer.Render(hz, Input(0), Input(1), Input(2), Input(3), left, right);
        scene.Process(left, right, hz, virtualize);
    }

    private void ReadControls(nint loop)
    {
        try
        {
            while (Console.ReadLine() is { } line)
            {
                if (line is "scene on" or "scene off") { virtualize = line == "scene on"; continue; }
                if (line.Length > 256) continue;
                try
                {
                    var command = System.Text.Json.JsonSerializer.Deserialize<MixRequest>(line);
                    if (command is { Deck: 0 or 1, Tempo: >= 0 and <= 100 } && Enum.IsDefined(command.Action))
                        mixer.Send(command);
                }
                catch (System.Text.Json.JsonException) { }
            }
        }
        catch (IOException) { }
        finally { pw_main_loop_quit(loop); }
    }

    internal static int Run(string key)
    {
        if (!Guid.TryParseExact(key, "N", out _) || IntPtr.Size != 8 || !OperatingSystem.IsLinux()) return 2;
        try { return new MixWorker().Start("pear-engine-" + key); }
        catch (Exception) { return 1; }
    }

    private int Start(string name)
    {
        pw_init(0, 0);
        var loop = pw_main_loop_new(0);
        if (loop == 0) return 1;
        // pw_filter_events v0 through command. The callback remains rooted
        // until destroy has stopped the data thread and released the ports.
        Process callback = Render;
        var events = Marshal.AllocHGlobal(80);
        for (int i = 0; i < 80; i += 8) Marshal.WriteInt64(events, i, 0);
        Marshal.WriteIntPtr(events, 56, Marshal.GetFunctionPointerForDelegate(callback));
        nint filter = 0;
        try
        {
            var props = pw_properties_new_string("node.name=" + name + " node.description=\"Pear Music mix\" " +
                "media.class=Audio/Filter media.type=Audio media.category=Filter media.role=DSP " +
                "node.autoconnect=false node.virtual=true audio.channels=2 audio.position=[ FL FR ]");
            filter = pw_filter_new_simple(pw_main_loop_get_loop(loop), name, props, events, 0);
            if (filter == 0) return 1;
            for (int i = 0; i < ports.Length; i++)
            {
                string channel = i % 2 == 0 ? "FL" : "FR";
                string port = (i < 2 ? "a_" : i < 4 ? "b_" : "output_") + channel;
                var p = pw_properties_new_string($"format.dsp=\"32 bit float mono audio\" audio.channel={channel} port.name={port}");
                ports[i] = pw_filter_add_port(filter, i < 4 ? 0 : 1, 1, 0, p, 0, 0);
                if (ports[i] == 0) return 1;
            }
            if (pw_filter_connect(filter, 4, 0, 0) < 0) return 1;
            new Thread(() => ReadControls(loop)) { IsBackground = true }.Start();
            return pw_main_loop_run(loop);
        }
        finally
        {
            if (filter != 0) pw_filter_destroy(filter);
            Marshal.FreeHGlobal(events);
            pw_main_loop_destroy(loop);
            GC.KeepAlive(callback);
        }
    }
}
