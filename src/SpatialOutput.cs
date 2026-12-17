// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Text.Json;

namespace PearMusic;

// The filter lives in a client process. Closing it removes both nodes from
// PipeWire. We never set the desktop default or edit the user's audio graph.
internal sealed class SpatialOutput(Action<string> localDevice, Action failed, Func<string, bool>? needsMix = null) : IDisposable
{
    private static readonly string Session = Guid.NewGuid().ToString("N");
    internal static void TagPlayer(ProcessStartInfo start)
    {
        start.Environment.TryGetValue("PULSE_PROP", out var existing);
        start.Environment["PULSE_PROP"] = $"{existing} pear.session={Session}".TrimStart();
    }

    private Process? filter, events;
    private readonly SemaphoreSlim gate = new(1);
    private bool disposed;
    private string sink = "";
    internal MixGraph? Mix { get; private set; }
    internal string StudioMonitor => !disposed && filter is { HasExited: false } && sink.Length > 0
        ? sink + ".monitor" : Mix != null ? (Mix.Deck == 0 ? Mix.Primary : Mix.Secondary) + ".monitor" : "";
    public string Selected { get; private set; } = "";

    internal sealed record Destination(uint Index, string Name, string Label, bool Network);
    internal Destination? Output { get; private set; }
    internal event Action? OutputChanged;
    private string Target => Mix?.Primary ?? (sink != "" ? sink : Output?.Name ?? "");

    // Keep device descriptions for display only. PulseAudio accepts special
    // selectors and numeric indices where we need an exact, stable node name.
    private static bool ValidDevice(string name) => name.Length is > 0 and <= 255 &&
        name[0] != '-' && !name.All(char.IsAsciiDigit) &&
        name.All(c => char.IsAsciiLetterOrDigit(c) || c is '.' or '_' or '-' or ':') &&
        !name.StartsWith("pear-", StringComparison.OrdinalIgnoreCase) && !name.EndsWith(".monitor", StringComparison.Ordinal);

    internal static List<Destination> Outputs(string json)
    {
        static string Field(JsonElement node, string name) =>
            node.ValueKind == JsonValueKind.Object && node.TryGetProperty(name, out var value) &&
            value.ValueKind == JsonValueKind.String ? value.GetString()! : "";
        using var doc = JsonDocument.Parse(json);
        var devices = new List<Destination>();
        foreach (var node in doc.RootElement.EnumerateArray())
        {
            var name = Field(node, "name");
            if (!ValidDevice(name) || !node.TryGetProperty("index", out var index) ||
                index.ValueKind != JsonValueKind.Number || !index.TryGetUInt32(out uint id)) continue;
            var label = Field(node, "description").Trim();
            if (label.Length is 0 or > 180 || label.Any(char.IsControl)) label = name;
            node.TryGetProperty("properties", out var props);
            bool network = Field(props, "device.api") is "raop" or "rtp" or "snapcast" ||
                Field(props, "device.bus") == "network" || name.StartsWith("raop_", StringComparison.OrdinalIgnoreCase) ||
                name.StartsWith("tunnel.", StringComparison.OrdinalIgnoreCase);
            devices.Add(new(id, name, label, network));
        }
        return devices.GroupBy(d => d.Name).Where(g => g.Count() == 1).Select(g => g.Single())
            .OrderByDescending(d => d.Network).ThenBy(d => d.Label, StringComparer.CurrentCultureIgnoreCase).ToList();
    }

    internal static async Task<List<Destination>> ListOutputs() =>
        Outputs(await Pulse("-f", "json", "list", "sinks") ?? throw new IOException());

    internal static string Graph(string name, string path, double gain, string output = "")
    {
        if (output != "" && !ValidDevice(output)) throw new InvalidDataException();
        string target = output == "" ? "" : " target.object = " + JsonSerializer.Serialize(output);
        string file = JsonSerializer.Serialize(path);
        string level = JsonSerializer.Serialize(gain);
        return $$"""
            { node.description = "Pear Music spatial" filter.graph = {
              nodes = [
                { type = builtin name = left label = convolver config = { filename = {{file}} channel = 0 gain = {{level}} } }
                { type = builtin name = right label = convolver config = { filename = {{file}} channel = 1 gain = {{level}} } }
              ]
              inputs = [ "left:In" "right:In" ] outputs = [ "left:Out" "right:Out" ] }
              audio.channels = 2 audio.position = [ FL FR ]
              capture.props = { node.name = "{{name}}" media.class = Audio/Sink node.virtual = true priority.session = 0 }
              playback.props = { node.name = "{{name}}-out" node.passive = true{{target}} } }
            """.ReplaceLineEndings(" ");
    }

    // Launch persistent children from the UI thread. A crash of Pear must
    // not leave a virtual sink or subscription running after the app is gone.
    private static Process Start(bool persistent, params string[] args)
    {
        var start = new ProcessStartInfo(persistent ? "setpriv" : "pactl")
        {
            UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true
        };
        start.Environment["LC_ALL"] = "C";
        if (persistent) { start.ArgumentList.Add("--pdeathsig"); start.ArgumentList.Add("TERM"); }
        foreach (string arg in args) start.ArgumentList.Add(arg);
        var child = Process.Start(start) ?? throw new IOException();
        _ = child.StandardError.BaseStream.CopyToAsync(Stream.Null);
        return child;
    }

    private static void Stop(Process? process)
    {
        if (process == null) return;
        try { if (!process.HasExited) process.Kill(); }
        catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception) { }
        process.Dispose();
    }

    private static async Task<string?> Pulse(params string[] args)
    {
        var p = Start(false, args);
        try
        {
            using var limit = new CancellationTokenSource(TimeSpan.FromSeconds(3));
            var output = await p.StandardOutput.ReadToEndAsync(limit.Token);
            await p.WaitForExitAsync(limit.Token);
            return p.ExitCode == 0 ? output : null;
        }
        finally { Stop(p); }
    }

    internal static IEnumerable<uint> Inputs(string json, string session)
    {
        using var document = JsonDocument.Parse(json);
        foreach (var input in document.RootElement.EnumerateArray())
            if (input.ValueKind == JsonValueKind.Object && input.TryGetProperty("properties", out var props) && props.ValueKind == JsonValueKind.Object &&
                props.TryGetProperty("pear.session", out var tag) && tag.ValueKind == JsonValueKind.String &&
                session != "" && tag.GetString() == session && input.TryGetProperty("index", out var id) &&
                id.ValueKind == JsonValueKind.Number && id.TryGetUInt32(out uint n))
                yield return n;
    }

    internal static uint? NewInput(string line)
    {
        const string prefix = "Event 'new' on sink-input #";
        return line.StartsWith(prefix, StringComparison.Ordinal) &&
               uint.TryParse(line.AsSpan(prefix.Length), out uint id) ? id : null;
    }

    internal static uint? RemovedSink(string line)
    {
        const string prefix = "Event 'remove' on sink #";
        return line.StartsWith(prefix, StringComparison.Ordinal) &&
               uint.TryParse(line.AsSpan(prefix.Length), out uint id) ? id : null;
    }

    private static async Task Route(string target, uint? created = null)
    {
        if (target == "") target = "@DEFAULT_SINK@";
        var json = await Pulse("-f", "json", "list", "sink-inputs") ?? throw new IOException();
        foreach (uint id in Inputs(json, Session))
        {
            if (created.HasValue && id != created.Value) continue;
            if (await Pulse("move-sink-input", id.ToString(), target) != null) continue;
            // An audio element can disappear between listing and moving.
            var current = await Pulse("-f", "json", "list", "sink-inputs") ?? throw new IOException();
            if (Inputs(current, Session).Contains(id)) throw new IOException();
        }
    }

    internal async Task SetMix(bool enabled)
    {
        await gate.WaitAsync();
        try
        {
            if (!disposed && (Mix != null) != enabled)
                await Apply(Selected, Output, enabled);
        }
        finally { gate.Release(); }
    }

    public async Task Select(string filename)
    {
        await gate.WaitAsync();
        try { if (!disposed && filename != Selected) await Apply(filename, Output); }
        finally { gate.Release(); }
    }

    internal async Task SelectOutput(Destination? device)
    {
        await gate.WaitAsync();
        try { if (!disposed && Output != device) await Apply(Selected, device); }
        finally { gate.Release(); }
    }

    // Serialize device and effect changes. When an effect is active, replace
    // only our filter and direct its playback node to the new destination.
    // Both players continue to feed the private sink, including its monitor.
    private async Task Apply(string filename, Destination? device, bool? enableMix = null)
    {
        Process? next = null;
        MixGraph? mix = null;
        bool mixing = enableMix ?? needsMix?.Invoke(device?.Name ?? "default") ?? (Mix != null);
        bool routing = false;
        try
        {
            if (events == null && (mixing || filename != "" || device != null))
            {
                events = Start(true, "pactl", "subscribe");
                _ = Watch(events);
            }
            // Subscribe first so removal during setup is handled after commit.
            if (device != null && !(await ListOutputs()).Any(d => d.Name == device.Name && d.Index == device.Index))
                throw new IOException("This output is no longer available.");
            string name = "";
            if (filename != "")
            {
                string path = ImpulseLibrary.Resolve(filename);
                var ir = await Task.Run(() => ImpulseResponse.Read(path));
                if (disposed) return;
                name = "pear-" + Guid.NewGuid().ToString("N");
                next = Start(true, "pw-cli", "-m", "load-module", "libpipewire-module-filter-chain",
                    Graph(name, path, ir.Gain, device?.Name ?? ""));
                _ = next.StandardOutput.BaseStream.CopyToAsync(Stream.Null);
                for (int i = 0; await Pulse("get-sink-volume", name) == null; i++)
                {
                    if (disposed) return;
                    if (i >= 15 || next.HasExited) throw new IOException();
                    await Task.Delay(70);
                }
            }
            if (disposed) return;
            string target = name != "" ? name : device?.Name ?? "";
            if (mixing)
            {
                mix = await MixGraph.Open(target);
                if (disposed) return;
                target = mix.Primary;
            }
            routing = true;
            await Route(target);
            if (disposed) return;
            if (next is { HasExited: true } || events is { HasExited: true }) throw new IOException();
            localDevice(target);
            var oldMix = Mix;
            Mix = mix;
            mix = null;
            oldMix?.Dispose();
            if (Mix != null) _ = CheckMix(Mix);
            var old = filter;
            filter = next;
            next = null;
            Selected = filename;
            Output = device;
            sink = name;
            Stop(old);
            if (filter != null) _ = CheckFilter(filter);
            if (target == "") StopEvents();
        }
        catch
        {
            // Keep the previous graph alive until both players have moved.
            if (!disposed && routing)
            {
                try { await Route(Target); }
                catch (Exception) { await Fallback(); }
            }
            if (Target == "") StopEvents();
            throw;
        }
        finally { mix?.Dispose(); Stop(next); }
    }

    // Firefox creates fresh streams for songs, video and radio. Only inspect
    // the routing table on creation, never on a playback timer.
    private async Task Watch(Process source)
    {
        try
        {
            while (await source.StandardOutput.ReadLineAsync() is { } line)
            {
                var input = NewInput(line);
                var removed = RemovedSink(line);
                if (input == null && removed == null) continue;
                await gate.WaitAsync();
                try
                {
                    if (events != source || disposed) return;
                    if (removed != null && removed == Output?.Index)
                    {
                        await Apply(Selected, null);
                        if (!disposed) OutputChanged?.Invoke();
                    }
                    else if (input != null && Target != "") await Route(Target, input);
                }
                finally { gate.Release(); }
            }
        }
        catch (Exception) { /* A stopped subscription closes its pipe. */ }
        await Lost(source);
    }

    private async Task CheckMix(MixGraph graph)
    {
        await graph.Exit;
        await gate.WaitAsync();
        try
        {
            if (disposed || Mix != graph) return;
            await Fallback();
        }
        finally { gate.Release(); }
    }

    private async Task CheckFilter(Process source)
    {
        try { await source.WaitForExitAsync(); }
        catch (InvalidOperationException) { }
        await Lost(source);
    }

    private async Task Lost(Process source)
    {
        await gate.WaitAsync();
        try
        {
            if (disposed || (source != events && source != filter)) return;
            await Fallback();
        }
        finally { gate.Release(); }
    }

    private async Task Fallback()
    {
        try { await Route(""); }
        catch (Exception) { /* PipeWire may be restarting. Drop persistent routing. */ }
        if (disposed) return;
        bool effect = Selected != "" || Mix != null;
        Reset();
        if (effect) failed();
        else OutputChanged?.Invoke();
    }

    private void StopEvents()
    {
        var watch = events;
        events = null;
        Stop(watch);
    }

    private void Reset()
    {
        var old = filter;
        filter = null;
        sink = Selected = "";
        Output = null;
        localDevice("");
        Mix?.Dispose();
        Mix = null;
        StopEvents();
        Stop(old);
    }

    public void Dispose() { disposed = true; Reset(); }
}
