// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading.Channels;

namespace PearMusic;

internal sealed class CiderSession : IDisposable
{
    private readonly Process worker;
    private readonly Channel<string> outgoing = Channel.CreateBounded<string>(
        new BoundedChannelOptions(12) { SingleReader = true });
    private readonly CancellationTokenSource lifetime = new();
    private long lastResponse = Environment.TickCount64;
    private bool disposed;

    internal static string Bootstrap(CiderPackage package, JsonObject config, JsonObject state)
    {
        var files = new Dictionary<string, string>();
        foreach (var (path, data) in package.Files)
        {
            string mime = Path.GetExtension(path).ToLowerInvariant() switch
            {
                ".js" or ".mjs" => "text/javascript",
                ".png" => "image/png",
                ".webp" => "image/webp",
                ".jpg" or ".jpeg" => "image/jpeg",
                ".svg" => "image/svg+xml",
                ".css" => "text/css",
                ".woff2" => "font/woff2",
                ".json" => "application/json",
                _ => ""
            };
            // WAV impulses are validated and applied natively, never base64
            // encoded or decoded a second time inside the web process.
            files[path] = mime == "" ? "" : $"data:{mime};base64,{Convert.ToBase64String(data)}";
        }
        var modules = CiderPackageModules.Link(package, files);
        return JsonSerializer.Serialize(new { type = "init", pear = new
        {
            id = package.Id, name = package.Name, main = package.Main, config, state, files, modules
        }});
    }

    internal CiderSession()
    {
        var auth = Environment.GetEnvironmentVariable("XAUTHORITY") ??
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".Xauthority");
        var info = CiderWorker.StartInfo(Environment.GetEnvironmentVariable("DISPLAY") ?? "", auth);
        worker = Process.Start(info) ?? throw new IOException();
        _ = worker.StandardError.BaseStream.CopyToAsync(Stream.Null);
    }

    internal void Update(string serializedState) => Write(serializedState);
    internal void Send(object message) => Write(JsonSerializer.Serialize(message));
    internal void Show() => Write("show");
    internal void Window(string operation)
    {
        if (operation is "hide" or "maximize" or "minimize") Write(operation);
    }
    private void Write(string line)
    {
        if (!disposed && !outgoing.Writer.TryWrite(line)) Dispose();
    }

    private async Task Transmit(string init, CancellationToken token)
    {
        try
        {
            await worker.StandardInput.WriteLineAsync(init.AsMemory(), token).ConfigureAwait(false);
            await foreach (var line in outgoing.Reader.ReadAllAsync(token).ConfigureAwait(false))
                await worker.StandardInput.WriteLineAsync(line.AsMemory(), token).ConfigureAwait(false);
        }
        catch (Exception) { lifetime.Cancel(); }
    }

    private async Task Watch(CancellationToken token)
    {
        try
        {
            while (true)
            {
                await Task.Delay(3000, token).ConfigureAwait(false);
                if (Environment.TickCount64 - Interlocked.Read(ref lastResponse) > 18000) break;
                if (!outgoing.Writer.TryWrite("{\"type\":\"ping\"}")) break;
            }
            lifetime.Cancel();
        }
        catch (OperationCanceledException) { }
    }

    // Read one validated event at a time. Awaiting the consumer keeps the
    // native UI queue bounded even if a guest posts messages in a loop.
    internal async Task Listen(string init, Func<JsonObject, Task> receive)
    {
        var token = lifetime.Token;
        using var kill = token.Register(Stop);
        long start = Environment.TickCount64;
        int messages = 0;
        _ = Transmit(init, token);
        _ = Watch(token);
        try
        {
            while (await worker.StandardOutput.ReadLineAsync(token).ConfigureAwait(false) is { } line)
            {
                if (line.Length > 65536) throw new InvalidDataException();
                long now = Environment.TickCount64;
                if (now - start >= 1000) { messages = 0; start = now; }
                if (++messages > 100) throw new InvalidDataException();
                if (line == "pong") { Interlocked.Exchange(ref lastResponse, now); continue; }
                if (JsonNode.Parse(line, documentOptions: new JsonDocumentOptions { MaxDepth = 16, AllowDuplicateProperties = false })
                    is not JsonObject data) throw new InvalidDataException();
                await receive(data).ConfigureAwait(false);
            }
            if (!token.IsCancellationRequested) throw new IOException();
        }
        finally { Dispose(); }
    }

    private void Stop()
    {
        try { if (!worker.HasExited) worker.Kill(); }
        catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception) { }
    }

    public void Dispose()
    {
        lock (lifetime)
        {
            if (disposed) return;
            disposed = true;
            outgoing.Writer.TryComplete();
            lifetime.Cancel();
            Stop();
            worker.Dispose();
        }
    }
}

internal static class CiderProtocol
{
    internal static string Text(JsonNode? node, int limit)
    {
        if (node is not JsonValue v || !v.TryGetValue<string>(out var s) || s.Length > limit ||
            s.Any(c => char.IsControl(c) || char.GetUnicodeCategory(c) == System.Globalization.UnicodeCategory.Format)) return "";
        return s.Trim();
    }

    internal static string[] Commands(JsonNode? node)
    {
        if (node is not JsonArray { Count: <= 64 } list) throw new InvalidDataException();
        return list.Select(item => item is JsonObject o && Text(o["label"], 90) is { Length: > 0 } label ?
            label : throw new InvalidDataException()).ToArray();
    }

    internal static bool Action(string action, JsonNode? value)
    {
        static bool Between(JsonNode? node, double min, double max) =>
            node is JsonValue v && v.TryGetValue<double>(out var n) && double.IsFinite(n) && n >= min && n <= max;
        return action switch
        {
            "play" or "pause" or "toggle" or "next" or "previous" or "stop" => value == null,
            "queued" => Text(value, 32) is { Length: 32 } key && key.All(char.IsAsciiHexDigit),
            "song" or "save" => Text(value, 20) is { Length: > 0 } id && id[0] != '0' && id.All(char.IsAsciiDigit),
            "repeat" => Text(value, 4) is "all" or "one" or "none",
            "shuffle" => value is JsonValue flag && flag.TryGetValue<bool>(out _),
            "speed" => value is JsonValue speed && speed.TryGetValue<double>(out var n) && DesktopMedia.PlaybackRates.Contains(n),
            "seek" => Between(value, 0, 604800),
            "volume" => Between(value, 0, 1),
            "panel" => Text(value, 8) is "playlist" or "mini" or "studio" or "airplay",
            "copy" => Text(value, 4096) != "",
            "preset" => Text(value, 512).EndsWith(".wav", StringComparison.OrdinalIgnoreCase),
            _ => false
        };
    }
}
