// SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;
using System.Runtime.InteropServices;

namespace PearMusic;

// One audio-only libmpv client, created on first local playback. No user mpv
// profiles, input bindings, extra tracks, playlists or network demuxers.
internal sealed class LocalPlayer(Action ended, Action<string> error, bool silent = false) : IDisposable
{
    private const string Library = "libmpv.so.2";
    private const int Int64Format = 4, DoubleFormat = 5;
    private const int Shutdown = 1, StartFile = 6, EndFile = 7, FileLoaded = 8, PlaybackRestart = 21;
    private const int Eof = 0, FileError = 4;
    private const string Failed = "Couldn’t play this local track. Check the audio file and output device.";
    private readonly object gate = new();
    private nint handle;
    private Thread? events;
    private volatile bool disposed;
    private long entry = -1;
    private readonly MpvStream stream = new();
    private Action? replay;
    private bool paused, loaded, faulted;
    private double duration, volume = 0.7, speed = 1;
    private string device = "auto";

    public void SetSpatialSink(string sink)
    {
        lock (gate)
        {
            if (silent || disposed) return;
            string next = sink == "" ? "auto" : "pipewire/" + sink;
            if (next == device) return;
            if (handle != 0 && mpv_set_property_string(handle, "audio-device", next) < 0 && next != "auto")
                throw new IOException("Could not select spatial output.");
            device = next;
        }
    }
    private (int SampleRate, int Channels) format;
    public (int SampleRate, int Channels) Format { get { lock (gate) return format; } }

    [StructLayout(LayoutKind.Sequential)]
    private readonly struct Event
    {
        internal readonly int Kind, Error;
        internal readonly ulong Tag;
        internal readonly nint Data;
    }
    [StructLayout(LayoutKind.Sequential)]
    private readonly struct FileEnd
    {
        internal readonly int Reason, Error;
        internal readonly long Entry;
    }

    [DllImport(Library)] private static extern nint mpv_create();
    [DllImport(Library)] private static extern int mpv_initialize(nint ctx);
    [DllImport(Library)] private static extern void mpv_terminate_destroy(nint ctx);
    [DllImport(Library)] private static extern nint mpv_wait_event(nint ctx, double timeout);
    [DllImport(Library)] private static extern void mpv_wakeup(nint ctx);
    [DllImport(Library)] private static extern int mpv_command(nint ctx, string?[] args);
    [DllImport(Library)] private static extern int mpv_set_option_string(nint ctx, string name, string value);
    [DllImport(Library)] private static extern int mpv_set_property_string(nint ctx, string name, string value);
    [DllImport(Library)] private static extern int mpv_set_property(nint ctx, string name, int format, ref double value);
    [DllImport(Library)] private static extern int mpv_get_property(nint ctx, string name, int format, out double value);
    [DllImport(Library)] private static extern int mpv_get_property(nint ctx, string name, int format, out long value);

    private void Initialize()
    {
        if (handle != 0) return;
        handle = mpv_create();
        if (handle == 0) throw new InvalidOperationException();
        try
        {
            void Option(string name, string value)
            {
                if (mpv_set_option_string(handle, name, value) < 0) throw new InvalidOperationException();
            }
            foreach (var option in new[] { "config", "load-scripts", "ytdl", "vid", "audio-display",
                                          "autoload-files", "access-references", "terminal", "input-terminal" })
                Option(option, "no");
            Option("idle", "yes");
            Option("demuxer", "lavf");
            Option("demuxer-lavf-o", "protocol_whitelist=file");
            Option("audio-client-name", "Pear Music");
            Option("volume", (volume * 100).ToString(CultureInfo.InvariantCulture));
            if (speed != 1) Option("speed", speed.ToString(CultureInfo.InvariantCulture));
            if (silent)
            {
                Option("ao", "null");
                // The test sink's default 200 ms queue can leave time-pos
                // behind a paused seek until playback resumes.
                Option("ao-null-buffer", "0.02");
            }
            else if (device != "auto") Option("audio-device", device);
            if (mpv_initialize(handle) < 0) throw new InvalidOperationException();
            stream.Register(handle);
            events = new Thread(Receive) { IsBackground = true, Name = "Pear local audio" };
            events.Start();
        }
        catch
        {
            mpv_terminate_destroy(handle);
            handle = 0;
            throw;
        }
    }

    private void Receive()
    {
        long started = -1;
        while (!disposed)
        {
            var ev = Marshal.PtrToStructure<Event>(mpv_wait_event(handle, -1));
            if (ev.Kind == Shutdown) break;
            if (ev.Kind == StartFile) started = Marshal.ReadInt64(ev.Data);
            if (ev.Kind is FileLoaded or PlaybackRestart)
            {
                lock (gate)
                {
                    if (entry < 0 || started != entry || disposed) continue;
                    loaded = true;
                    duration = Read("duration");
                    // Decoder parameters describe the source, independent of PipeWire resampling.
                    format = ((int)Read("audio-params/samplerate"), (int)Read("audio-params/channel-count"));
                }
            }
            if (ev.Kind != EndFile) continue;
            var end = Marshal.PtrToStructure<FileEnd>(ev.Data);
            bool failed;
            lock (gate)
            {
                // stop and loadfile can return before the previous track's
                // end event. Only natural completion can advance the queue.
                if (disposed || entry != end.Entry) continue;
                entry = -1;
                loaded = false;
                failed = faulted = stream.Failed || end.Reason == FileError || end.Error < 0;
            }
            if (failed) error(Failed);
            else if (end.Reason == Eof) ended();
        }
    }

    private void Fail(string reason)
    {
        faulted = true;
        error(reason);
    }

    public void Play(string fileUrl, string? verifiedFormat = null)
    {
        lock (gate)
        {
            if (disposed) return;
            Stop();
            if (!fileUrl.StartsWith("file:///", StringComparison.OrdinalIgnoreCase) ||
                !Uri.TryCreate(fileUrl, UriKind.Absolute, out var uri) || !uri.IsFile || uri.Host != "" ||
                uri.Query != "" || uri.Fragment != "" || !Path.IsPathFullyQualified(uri.LocalPath) ||
                !File.Exists(uri.LocalPath) || new FileInfo(uri.LocalPath).LinkTarget != null)
            {
                Fail("Choose an existing local audio file.");
                return;
            }
            var format = Path.GetExtension(uri.LocalPath).ToLowerInvariant() switch
            {
                ".flac" => "flac",
                ".wav" => "wav",
                ".alac" or ".m4a" when verifiedFormat == "mov" => "mov",
                _ => null
            };
            if (format == null || verifiedFormat != null && format != verifiedFormat)
            {
                Fail("Choose a FLAC, WAV or verified ALAC file.");
                return;
            }
            Load(uri.LocalPath, format, () => Play(fileUrl, verifiedFormat));
        }
    }

    public void Play(ProgressiveAudio audio, string format)
    {
        lock (gate)
        {
            if (disposed) return;
            Stop();
            if (format is not ("flac" or "mov" or "wav")) { Fail(Failed); return; }
            Load(stream.Select(audio), format, () => Play(audio, format));
        }
    }

    private void Load(string path, string inputFormat, Action again)
    {
        try { Initialize(); }
        catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException or InvalidOperationException)
        {
            Stop();
            Fail("Couldn’t start local playback. Install mpv with libmpv.so.2.");
            return;
        }
        // Pass a literal argument array, never an input.conf command string.
        var options = $"demuxer-lavf-format={inputFormat}";
        if (path.StartsWith("pear://", StringComparison.Ordinal)) options += ",demuxer-seekable-cache=yes";
        if (mpv_set_property_string(handle, "pause", "no") < 0 ||
            mpv_command(handle, ["loadfile", path, "replace", "-1", options, null]) < 0 ||
            mpv_get_property(handle, "playlist/0/id", Int64Format, out entry) < 0)
        {
            Stop();
            Fail(Failed);
            return;
        }
        replay = again;
    }

    private double Read(string key) =>
        mpv_get_property(handle, key, DoubleFormat, out double n) >= 0 && double.IsFinite(n) ? Math.Max(0, n) : 0;

    public bool Loading { get { lock (gate) return entry >= 0 && !loaded; } }
    public bool Faulted { get { lock (gate) return faulted; } }
    public bool Playing { get { lock (gate) return loaded && !paused; } }
    public double Duration { get { lock (gate) return duration; } }
    public double Position { get { lock (gate) return loaded ? Read("time-pos") : entry == -1 ? duration : 0; } }

    public double Speed { get { lock (gate) return speed; } }

    public bool SetSpeed(double value)
    {
        if (!(value is >= 0.5 and <= 2)) return false;
        lock (gate)
        {
            if (disposed) return false;
            if (speed == value) return true;
            // Changing a preference must not initialize libmpv or start a file.
            if (handle != 0 && mpv_set_property(handle, "speed", DoubleFormat, ref value) < 0) return false;
            speed = value;
            return true;
        }
    }

    public double Volume
    {
        get { lock (gate) return volume; }
        set
        {
            if (!double.IsFinite(value)) return;
            lock (gate)
            {
                volume = Math.Clamp(value, 0, 1);
                double level = volume * 100;
                if (!disposed && handle != 0) mpv_set_property(handle, "volume", DoubleFormat, ref level);
            }
        }
    }

    private void SetPaused(bool pause)
    {
        if (entry >= 0 && mpv_set_property_string(handle, "pause", pause ? "yes" : "no") >= 0)
            paused = pause;
    }

    public void Pause() { lock (gate) SetPaused(true); }
    public void Toggle()
    {
        lock (gate)
        {
            if (entry < 0 && replay != null) replay();
            else SetPaused(!paused);
        }
    }

    public void Seek(double seconds)
    {
        lock (gate)
        {
            if (!loaded || !double.IsFinite(seconds) || duration <= 0) return;
            var time = Math.Clamp(seconds, 0, duration).ToString("R", CultureInfo.InvariantCulture);
            mpv_command(handle, ["seek", time, "absolute+exact", null]);
        }
    }

    public void Stop()
    {
        lock (gate)
        {
            stream.Stop();
            replay = null;
            entry = -1;
            faulted = loaded = paused = false;
            duration = 0;
            format = default;
            if (!disposed && handle != 0) mpv_command(handle, ["stop", null]);
        }
    }

    public void Dispose()
    {
        lock (gate)
        {
            if (disposed) return;
            Stop();
            disposed = true;
            if (handle == 0) return;
            mpv_wakeup(handle);
        }
        if (events != Thread.CurrentThread) events?.Join();
        mpv_terminate_destroy(handle);
        GC.KeepAlive(stream);
    }
}
