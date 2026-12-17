// SPDX-License-Identifier: GPL-3.0-only
using System.Buffers;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.Net.WebSockets;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

// One short-lived WebDriver BiDi session per Firefox child. Only use the
// random loopback port reported by this child. Never discover user browsers.
internal sealed class FirefoxConnection : IAsyncDisposable
{
    private readonly Process child;
    private readonly bool headless;
    private bool verified;
    private readonly ClientWebSocket socket = new();
    private readonly SemaphoreSlim writer = new(1);
    private readonly CommandBuffer command = new();
    private readonly ConcurrentDictionary<int, TaskCompletionSource<JsonObject>> pending = new();
    private int sequence;
    private Task? reader;
    public bool Running => socket.State == WebSocketState.Open && !child.HasExited;
    public event Action<string, JsonObject>? Message;

    internal static Uri? Endpoint(string line)
    {
        const string prefix = "WebDriver BiDi listening on ws://";
        if (!line.StartsWith(prefix, StringComparison.Ordinal)) return null;
        string value = line[prefix.Length..];
        foreach (var host in new[] { "127.0.0.1:", "[::1]:" })
        {
            if (!value.StartsWith(host, StringComparison.Ordinal)) continue;
            var port = value[host.Length..];
            if (port.All(char.IsAsciiDigit) && ushort.TryParse(port, out var n) && n > 0)
                return new Uri($"ws://{host}{n}/session");
        }
        return null;
    }

    internal FirefoxConnection(string executable, string profile, bool interactive)
    {
        headless = !interactive;
        var info = new ProcessStartInfo("setpriv")
        {
            UseShellExecute = false, RedirectStandardError = true, RedirectStandardOutput = true,
            WorkingDirectory = "/"
        };
        foreach (var arg in new[] { "--pdeathsig", "TERM", executable, "--no-remote", "--new-instance", "--profile", profile,
                                     "--remote-debugging-port", "0" }) info.ArgumentList.Add(arg);
        if (!interactive)
        {
            // Audio needs a live document, but no desktop-sized render surface.
            // Keep sign-in, browsing and video at the user's normal resolution.
            info.ArgumentList.Add("--headless");
            info.Environment["MOZ_HEADLESS_WIDTH"] = "640";
            info.Environment["MOZ_HEADLESS_HEIGHT"] = "480";
        }
        info.ArgumentList.Add("about:blank");
        SpatialOutput.TagPlayer(info);
        child = Process.Start(info) ?? throw new IOException("Couldn’t start Firefox.");
        _ = child.StandardOutput.BaseStream.CopyToAsync(Stream.Null);
    }

    internal async Task Connect()
    {
        using var limit = new CancellationTokenSource(TimeSpan.FromSeconds(12));
        // Complete the handshake independently of the first desktop render.
        // MusicSurface dispatches browser events and tab changes to the UI.
        while (await child.StandardError.ReadLineAsync(limit.Token).ConfigureAwait(false) is { } line)
        {
            if (Endpoint(line) is not { } uri) continue;
            _ = child.StandardError.BaseStream.CopyToAsync(Stream.Null);
            using var direct = new HttpMessageInvoker(new SocketsHttpHandler
            {
                UseProxy = false, AllowAutoRedirect = false, UseCookies = false
            });
            await socket.ConnectAsync(uri, direct, limit.Token).ConfigureAwait(false);
            reader = Read();
            var session = await Call("session.new", new { capabilities = new { } }).ConfigureAwait(false);
            if (session["capabilities"] is not JsonObject caps ||
                (string?)caps["browserName"] != "firefox" || (int?)caps["moz:processID"] != child.Id ||
                (bool?)caps["moz:headless"] != headless)
                throw new IOException("Unexpected Firefox player process.");
            verified = true;
            return;
        }
        throw new IOException("Close any other Pear Firefox windows and retry.");
    }

    private const int InitialSize = 8192, MaxRetained = 65536, MaxMessage = 8 * 1024 * 1024;

    // The send semaphore owns the encoded bytes through completion of SendAsync.
    // Never share a writable buffer with another command or with the receiver.
    internal sealed class CommandBuffer
    {
        private ArrayBufferWriter<byte> bytes = new(InitialSize);
        private readonly Utf8JsonWriter json;
        private static readonly object Empty = new { };

        internal CommandBuffer() => json = new(bytes);

        internal ReadOnlyMemory<byte> Encode(int id, string method, object? args)
        {
            json.WriteStartObject();
            json.WriteNumber("id"u8, id);
            json.WriteString("method"u8, method);
            json.WritePropertyName("params"u8);
            JsonSerializer.Serialize(json, args ?? Empty);
            json.WriteEndObject();
            json.Flush();
            return bytes.WrittenMemory;
        }

        internal void Clear()
        {
            // Commit any partial output from a failed serializer before wiping it.
            if (json.BytesPending != 0) json.Flush();
            bytes.Clear();
            if (bytes.Capacity > MaxRetained) bytes = new(InitialSize);
            json.Reset(bytes);
        }
    }

    internal async Task<JsonObject> Call(string method, object? args = null)
    {
        if (!Running) throw new IOException("Firefox player closed.");
        int id = Interlocked.Increment(ref sequence);
        var response = new TaskCompletionSource<JsonObject>(TaskCreationOptions.RunContinuationsAsynchronously);
        pending[id] = response;
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(15));
        try
        {
            await writer.WaitAsync(timeout.Token).ConfigureAwait(false);
            try
            {
                var data = command.Encode(id, method, args);
                await socket.SendAsync(data, WebSocketMessageType.Text, true, timeout.Token).ConfigureAwait(false);
            }
            finally
            {
                command.Clear();
                writer.Release();
            }
            return await response.Task.WaitAsync(timeout.Token).ConfigureAwait(false);
        }
        finally { pending.TryRemove(id, out _); }
    }

    internal sealed class MessageBuffer
    {
        private byte[] bytes = new byte[InitialSize];
        private int used;
        internal Memory<byte> Remaining => bytes.AsMemory(used);

        internal JsonElement? Append(int count, bool complete)
        {
            used += count;
            if (used > MaxMessage) throw new IOException("Firefox player message too large.");
            if (complete)
            {
                // Parse owns a copy. Replies and posted UI events can outlive
                // both the next ReceiveAsync and the entire connection.
                var result = JsonElement.Parse(bytes.AsSpan(0, used));
                Clear();
                return result;
            }
            if (used == bytes.Length)
            {
                // Leave room to distinguish an empty final frame at exactly
                // the limit from an oversized continuation.
                var larger = new byte[used >= MaxMessage / 2 ? MaxMessage + 1 : used * 2];
                bytes.CopyTo(larger, 0);
                bytes.AsSpan().Clear();
                bytes = larger;
            }
            return null;
        }

        internal void Clear()
        {
            bytes.AsSpan(0, used).Clear();
            used = 0;
            if (bytes.Length > MaxRetained) bytes = new byte[InitialSize];
        }
    }

    private async Task Read()
    {
        var message = new MessageBuffer();
        try
        {
            while (socket.State == WebSocketState.Open)
            {
                var part = await socket.ReceiveAsync(message.Remaining, CancellationToken.None).ConfigureAwait(false);
                if (part.MessageType != WebSocketMessageType.Text) break;
                if (message.Append(part.Count, part.EndOfMessage) is not { } json) continue;
                if (json.TryGetProperty("id"u8, out var id) && id.ValueKind == JsonValueKind.Number &&
                    id.TryGetInt32(out var key) && pending.TryGetValue(key, out var reply))
                {
                    if (json.TryGetProperty("type"u8, out var type) && type.ValueEquals("success"u8) &&
                        json.TryGetProperty("result"u8, out var result) && result.ValueKind == JsonValueKind.Object)
                        reply.TrySetResult(JsonObject.Create(result)!);
                    else reply.TrySetException(new IOException("Firefox could not complete the player operation."));
                }
                else if (json.TryGetProperty("method"u8, out var method) && method.ValueKind == JsonValueKind.String &&
                         json.TryGetProperty("params"u8, out var args) && args.ValueKind == JsonValueKind.Object)
                    Message?.Invoke(method.GetString()!, JsonObject.Create(args)!);
            }
        }
        catch (Exception e) when (e is WebSocketException or IOException or OperationCanceledException
            or InvalidOperationException or JsonException) { }
        finally
        {
            message.Clear();
            socket.Abort();
            foreach (var call in pending.Values) call.TrySetException(new IOException("Firefox player closed."));
            Message?.Invoke("Disconnected", new());
        }
    }

    public async ValueTask DisposeAsync()
    {
        try
        {
            if (verified && Running) await Call("browser.close").WaitAsync(TimeSpan.FromSeconds(2));
        }
        catch (Exception e) when (e is TimeoutException or OperationCanceledException or WebSocketException
            or IOException or InvalidOperationException) { }
        socket.Abort();
        if (reader != null) await reader;
        socket.Dispose();
        try { await child.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(3)); }
        catch (TimeoutException)
        {
            try { child.Kill(entireProcessTree: true); } catch (InvalidOperationException) { }
            await child.WaitForExitAsync();
        }
        child.Dispose();
    }
}
