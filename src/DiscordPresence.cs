// SPDX-License-Identifier: GPL-3.0-only
using System.Buffers.Binary;
using System.Net.Sockets;
using System.Text;
using System.Text.Json.Nodes;
using System.Threading.Channels;

namespace PearMusic;

// Discord desktop RPC. Use the user's private runtime directory. Neither the
// embedded browser nor a remote service can initiate or configure this client.
internal sealed class DiscordPresence : IAsyncDisposable
{
    private sealed record Activity(string Id, string Details, string Artist, string Album,
        string Image, string Link, long Start, long End, double Rate);
    private readonly record struct Packet(int Opcode, byte[] Data);
    private readonly Action<string> notify;
    private readonly string? runtime;
    private readonly Channel<bool> wake = Channel.CreateBounded<bool>(new BoundedChannelOptions(1)
    { SingleReader = true, FullMode = BoundedChannelFullMode.DropOldest });
    private readonly CancellationTokenSource shutdown = new();
    private readonly Task worker;
    private volatile Activity? desired;
    private volatile string idle = "Off";
    private string lastStatus = "Off";

    public DiscordPresence(Action<string> status, string? runtimeDir = null)
    {
        notify = status;
        runtime = runtimeDir ?? Environment.GetEnvironmentVariable("XDG_RUNTIME_DIR");
        worker = Task.Run(Run);
    }

    private static string Text(JsonNode? node)
    {
        var value = ((string?)node ?? "").Trim();
        if (value.Length <= 128) return value;
        return value[..(char.IsHighSurrogate(value[127]) ? 127 : 128)];
    }

    private static string PublicUrl(JsonNode? field, bool art)
    {
        var url = (string?)field;
        return url is { Length: <= 512 } && Uri.TryCreate(url, UriKind.Absolute, out var uri)
            && uri.Scheme == "https" && uri.IsDefaultPort && uri.UserInfo == ""
            && (art ? uri.Host.EndsWith(".mzstatic.com", StringComparison.Ordinal) : uri.Host == "music.apple.com")
            ? uri.AbsoluteUri : "";
    }

    public void Update(JsonObject args)
    {
        var id = (string?)args["id"] ?? "";
        var local = (bool?)args["local"] == true;
        var song = args["track"] as JsonObject;
        Activity? next = null;
        string message;
        if ((bool?)args["enabled"] != true) message = "Off";
        else if (id.Length is < 17 or > 20 || !id.All(char.IsAsciiDigit)) message = "Enter a public Application ID.";
        else if (local && (bool?)args["shareLocal"] != true) message = "Local playback is private.";
        else if ((bool?)args["playing"] != true || song == null || Text(song["title"]) == "")
            message = "Waiting for playback.";
        else
        {
            message = "";
            // Discord interpolates in wall time. Preserve the current fraction
            // and the actual remaining time when the playback rate changes.
            double rate = DesktopMedia.RateFor(args);
            var start = DateTimeOffset.UtcNow.ToUnixTimeSeconds() -
                (long)Math.Round(Math.Max(0, (double?)args["position"] ?? 0) / rate);
            long length = (long)Math.Round(((double?)args["duration"] ?? 0) / rate);
            var title = Text(song["title"]);
            if (local) title = Path.GetFileName(title);
            var artist = Text(song["artist"]);
            next = new(id, title.Length < 2 ? "♫ " + title : title,
                artist.Length < 2 ? "Pear Music" : artist, local ? "" : Text(song["album"]),
                !local && (bool?)args["art"] == true ? PublicUrl(song["artwork"], true) : "",
                local ? "" : PublicUrl(song["url"], false), start, length > 0 ? start + length : 0, rate);
        }
        // The UI reports progress every second. Only a new song, meaningful
        // seek, preference change or playback transition needs another frame.
        var old = desired;
        if (old != null && next != null && Math.Abs(old.Start - next.Start) < 3 &&
            Math.Abs(old.End - next.End) < 3 && old == next with { Start = old.Start, End = old.End }) return;
        if (old == null && next == null && idle == message) return;
        idle = message;
        desired = next;
        wake.Writer.TryWrite(true);
    }

    private void Status(string value)
    {
        if (value == lastStatus) return;
        lastStatus = value;
        notify(value);
    }

    private async Task<NetworkStream> Connect(CancellationToken token)
    {
        if (runtime != null && Path.IsPathFullyQualified(runtime))
            foreach (string sub in new[] { "", "app/com.discordapp.Discord", "snap.discord" })
                for (int n = 0; n < 10; n++)
                {
                    var path = Path.Combine(runtime, sub, $"discord-ipc-{n}");
                    if (!File.Exists(path)) continue;
                    var socket = new Socket(AddressFamily.Unix, SocketType.Stream, ProtocolType.Unspecified);
                    try
                    {
                        await socket.ConnectAsync(new UnixDomainSocketEndPoint(path), token);
                        return new NetworkStream(socket, true);
                    }
                    catch (SocketException) { socket.Dispose(); }
                    catch { socket.Dispose(); throw; }
                }
        throw new IOException("Discord unavailable");
    }

    private static async Task Write(Stream stream, int opcode, byte[] payload, CancellationToken token)
    {
        byte[] frame = new byte[8 + payload.Length];
        BinaryPrimitives.WriteInt32LittleEndian(frame, opcode);
        BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(4), payload.Length);
        payload.CopyTo(frame, 8);
        await stream.WriteAsync(frame, token);
    }
    private static async Task<Packet> Read(Stream stream, CancellationToken token)
    {
        byte[] header = new byte[8];
        await stream.ReadExactlyAsync(header, token);
        int size = BinaryPrimitives.ReadInt32LittleEndian(header.AsSpan(4));
        if (size is < 0 or > 65536) throw new InvalidDataException();
        byte[] body = new byte[size];
        await stream.ReadExactlyAsync(body, token);
        return new(BinaryPrimitives.ReadInt32LittleEndian(header), body);
    }

    private static async Task<string> Set(Stream stream, Activity? track, CancellationToken token)
    {
        JsonObject? activity = null;
        if (track != null)
        {
            var times = new JsonObject { ["start"] = track.Start };
            if (track.End > track.Start) times["end"] = track.End;
            activity = new JsonObject { ["type"] = 2, ["details"] = track.Details, ["state"] = track.Artist, ["timestamps"] = times };
            if (track.Image != "")
                activity["assets"] = new JsonObject
                {
                    ["large_image"] = track.Image,
                    ["large_text"] = track.Album.Length >= 2 ? track.Album : track.Details
                };
            if (track.Link != "") activity["details_url"] = track.Link;
        }
        var nonce = Guid.NewGuid().ToString("N");
        var request = new JsonObject
        {
            ["cmd"] = "SET_ACTIVITY",
            ["nonce"] = nonce,
            ["args"] = new JsonObject { ["pid"] = Environment.ProcessId, ["activity"] = activity }
        };
        await Write(stream, 1, Encoding.UTF8.GetBytes(request.ToJsonString()), token);
        return nonce;
    }

    private async Task Session(string id, CancellationToken token)
    {
        using var deadline = CancellationTokenSource.CreateLinkedTokenSource(token);
        deadline.CancelAfter(5000);
        using var stream = await Connect(deadline.Token);
        await Write(stream, 0, Encoding.UTF8.GetBytes(new JsonObject { ["v"] = 1, ["client_id"] = id }.ToJsonString()), deadline.Token);
        bool ready = false;
        string pending = "";
        Task<Packet> packet = Read(stream, deadline.Token);
        Task<bool> update = wake.Reader.WaitToReadAsync(deadline.Token).AsTask();
        try
        {
            while (!token.IsCancellationRequested)
            {
                if (await Task.WhenAny(packet, update) == update)
                {
                    if (!await update) return;
                    wake.Reader.TryRead(out _);
                    var song = desired;
                    if (song?.Id != id)
                    {
                        if (ready)
                        {
                            var clear = await Set(stream, null, token);
                            deadline.CancelAfter(300);
                            // Give Discord a bounded chance to confirm the clear before closing.
                            try
                            {
                                while (true)
                                {
                                    var reply = await packet;
                                    if (reply.Opcode == 2 || (reply.Opcode == 1 &&
                                        (string?)JsonNode.Parse(reply.Data)?["nonce"] == clear)) break;
                                    packet = Read(stream, deadline.Token);
                                }
                            }
                            catch (Exception e) when (e is IOException or OperationCanceledException) { }
                        }
                        return;
                    }
                    if (ready) pending = await Set(stream, song, token);
                    update = wake.Reader.WaitToReadAsync(deadline.Token).AsTask();
                    continue;
                }
                var frame = await packet;
                if (frame.Opcode == 3) await Write(stream, 4, frame.Data, token);
                else if (frame.Opcode == 1)
                {
                    var message = JsonNode.Parse(frame.Data);
                    if ((string?)message?["evt"] == "ERROR") throw new InvalidDataException();
                    if (!ready && (string?)message?["evt"] == "READY")
                    {
                        var song = desired;
                        if (song?.Id != id) return;
                        ready = true;
                        deadline.CancelAfter(Timeout.Infinite);
                        pending = await Set(stream, song, token);
                    }
                    else if (ready && (string?)message?["cmd"] == "SET_ACTIVITY" && (string?)message?["nonce"] == pending)
                        Status("Sharing now playing with Discord.");
                }
                else if (frame.Opcode == 2) throw new InvalidDataException();
                packet = Read(stream, deadline.Token);
            }
        }
        finally { deadline.Cancel(); }
    }

    private async Task Run()
    {
        var token = shutdown.Token;
        while (!token.IsCancellationRequested)
        {
            if (desired == null)
            {
                Status(idle);
                if (!await wake.Reader.WaitToReadAsync(token)) return;
            }
            wake.Reader.TryRead(out _);
            if (desired is not { } next) continue;
            try
            {
                Status("Connecting to Discord…");
                await Session(next.Id, token);
                if (wake.Reader.Completion.IsCompleted) return;
            }
            catch (Exception e) when (!token.IsCancellationRequested)
            {
                Status(e is InvalidDataException ? "Discord declined the activity. Check your Application ID." :
                    "Discord unavailable. Retrying automatically.");
                using var wait = CancellationTokenSource.CreateLinkedTokenSource(token);
                wait.CancelAfter(15000);
                try { if (!await wake.Reader.WaitToReadAsync(wait.Token)) return; }
                catch (OperationCanceledException) when (!token.IsCancellationRequested) { }
            }
        }
    }

    public async ValueTask DisposeAsync()
    {
        desired = null;
        wake.Writer.TryWrite(true);
        wake.Writer.TryComplete();
        shutdown.CancelAfter(450);
        try { await worker; }
        catch (Exception e) when (e is OperationCanceledException or IOException or SocketException) { }
        shutdown.Dispose();
    }
}
