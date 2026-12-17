// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;

namespace PearMusic;

// Two private sink monitors feed a standalone C# DSP worker. A playback
// stream lets WirePlumber follow the user's default or the selected effect.
// No microphone, desktop monitor or other application is linked here.
internal sealed class MixGraph : IDisposable
{
    private readonly string key = Guid.NewGuid().ToString("N");
    private readonly List<Process> children = [];
    private Process? worker;
    internal string Primary => "pear-" + key;
    internal string Secondary { get; } = "pear-" + Guid.NewGuid().ToString("N");
    private string Engine => "pear-engine-" + key;
    private string Bridge => Primary + "-bridge";
    internal int Deck { get; private set; }
    internal bool Scene { get; private set; }
    internal void SetScene(bool enabled)
    {
        if (worker == null || Scene == enabled) return;
        try
        {
            worker.StandardInput.WriteLine(enabled ? "scene on" : "scene off");
            worker.StandardInput.Flush();
            Scene = enabled;
        }
        catch (IOException) { /* The exit watcher restores the previous route. */ }
    }
    internal Task Exit { get; private set; } = Task.CompletedTask;
    internal bool Alive => worker != null && !Exit.IsCompleted;

    private Process Start(params string[] args)
    {
        var info = new ProcessStartInfo("setpriv")
        {
            UseShellExecute = false, RedirectStandardInput = true,
            RedirectStandardOutput = true, RedirectStandardError = true
        };
        foreach (var arg in new[] { "--pdeathsig", "TERM" }.Concat(args)) info.ArgumentList.Add(arg);
        var p = Process.Start(info) ?? throw new IOException();
        children.Add(p);
        _ = p.StandardError.BaseStream.CopyToAsync(Stream.Null);
        _ = p.StandardOutput.BaseStream.CopyToAsync(Stream.Null);
        return p;
    }

    private void Sink(string name, string label) => Start("pw-cli", "-m", "create-node", "adapter",
        "{ factory.name=support.null-audio-sink node.name=" + name + " node.description=\"Pear deck " + label +
        "\" media.class=Audio/Sink audio.channels=2 audio.position=[ FL FR ] node.virtual=true node.driver=false" +
        " monitor.channel-volumes=true object.linger=false priority.session=-100 }");

    internal static async Task<MixGraph> Open(string target)
    {
        if (target.Length > 255 || !target.All(c => char.IsAsciiLetterOrDigit(c) || c is '_' or '-' or '.' or ':'))
            throw new InvalidDataException();
        var graph = new MixGraph();
        try
        {
            await graph.Connect(target);
            return graph;
        }
        catch { graph.Dispose(); throw; }
    }

    private async Task Connect(string target)
    {
        Sink(Primary, "A");
        Sink(Secondary, "B");
        // The input is deliberately left unconnected until we explicitly
        // link our worker's two outputs. Never request a default source.
        Start("pw-loopback", "-c", "2", "-i", "node.name=" + Bridge +
            " node.autoconnect=false node.dont-fallback=true node.dont-reconnect=true stream.capture.sink=true",
            "-o", "node.name=" + Primary + "-output node.description=\"Pear Music\" node.passive=true" +
            (target.Length > 0 ? " target.object=" + target + " node.dont-fallback=true" : ""));
        var exe = Environment.ProcessPath ?? throw new IOException();
        var command = new List<string> { exe };
        if (Path.GetFileName(exe) == "dotnet") command.Add(typeof(MixGraph).Assembly.Location);
        command.AddRange(["--mix-worker", key]);
        worker = Start(command.ToArray());
        Exit = Task.WhenAny(children.Select(child => child.WaitForExitAsync()));
        using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(5));
        var links = new List<Task>();
        foreach (var side in new[] { "FL", "FR" })
        {
            links.Add(StudioMonitor.Link(Primary + ":monitor_" + side, Engine + ":a_" + side, deadline.Token));
            links.Add(StudioMonitor.Link(Secondary + ":monitor_" + side, Engine + ":b_" + side, deadline.Token));
            links.Add(StudioMonitor.Link(Engine + ":output_" + side, Bridge + ":input_" + side, deadline.Token));
        }
        await Task.WhenAll(links);
        if (!Alive) throw new IOException();
    }

    internal void Send(MixAction mode, int deck, int ms = 0, MixSettings? settings = null)
    {
        if (worker == null) return;
        try
        {
            settings ??= new();
            var command = new MixRequest(mode, deck & 1, ms, settings.Adaptive, settings.Tempo, settings.Loudness, settings.Energy);
            worker.StandardInput.WriteLine(System.Text.Json.JsonSerializer.Serialize(command));
            worker.StandardInput.Flush();
            Deck = deck & 1;
        }
        catch (IOException) { /* The child exit watcher restores the original route. */ }
    }

    public void Dispose()
    {
        worker = null;
        foreach (var child in children)
        {
            try { if (!child.HasExited) child.Kill(); }
            catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception) { }
            child.Dispose();
        }
        children.Clear();
    }
}
