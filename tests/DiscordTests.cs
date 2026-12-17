// SPDX-License-Identifier: GPL-3.0-only
using System;
using System.Buffers.Binary;
using System.IO;
using System.Net.Sockets;
using System.Text;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;

namespace PearMusic;

internal static class DiscordTests
{
    private const string ClientId = "123456789012345678";
    private const string Cover = "https://is1-ssl.mzstatic.com/image/thumb/Music/test/512x512bb.jpg";

    private static void Check(bool condition, string message)
    {
        if (!condition) throw new Exception("Discord IPC test failed: " + message);
    }

    private static JsonObject Song() => new()
    {
        ["enabled"] = true,
        ["id"] = ClientId,
        ["art"] = true,
        ["local"] = false,
        ["shareLocal"] = false,
        ["playing"] = true,
        ["position"] = 28.0,
        ["duration"] = 244.0,
        ["track"] = new JsonObject
        {
            ["title"] = "A Song",
            ["artist"] = "An Artist",
            ["album"] = "An Album",
            ["artwork"] = Cover,
            ["url"] = "https://music.apple.com/th/song/test/12345678"
        }
    };

    private static async Task<JsonObject> Read(NetworkStream stream, int opcode, CancellationToken token)
    {
        var header = new byte[8];
        await stream.ReadExactlyAsync(header, token);
        Check(BinaryPrimitives.ReadInt32LittleEndian(header) == opcode, $"expected opcode {opcode}");
        int length = BinaryPrimitives.ReadInt32LittleEndian(header.AsSpan(4));
        Check(length is > 0 and <= 65536, "invalid payload size");
        var payload = new byte[length];
        await stream.ReadExactlyAsync(payload, token);
        return JsonNode.Parse(payload)!.AsObject();
    }

    private static async Task Write(NetworkStream stream, int opcode, JsonObject obj, CancellationToken token)
    {
        byte[] body = Encoding.UTF8.GetBytes(obj.ToJsonString());
        byte[] header = new byte[8];
        BinaryPrimitives.WriteInt32LittleEndian(header, opcode);
        BinaryPrimitives.WriteInt32LittleEndian(header.AsSpan(4), body.Length);
        await stream.WriteAsync(header, token);
        await stream.WriteAsync(body, token);
    }

    private static async Task<JsonObject> Activity(NetworkStream stream, CancellationToken token)
    {
        var payload = await Read(stream, 1, token);
        Check((string?)payload["cmd"] == "SET_ACTIVITY", "expected SET_ACTIVITY");
        string? nonce = (string?)payload["nonce"];
        Check(!string.IsNullOrEmpty(nonce), "missing command nonce");
        var args = payload["args"]!.AsObject();
        Check((int?)args["pid"] == Environment.ProcessId && args.ContainsKey("activity"), "command arguments");
        await Write(stream, 1, new()
        {
            ["cmd"] = "SET_ACTIVITY",
            ["nonce"] = nonce,
            ["evt"] = null,
            ["data"] = new JsonObject()
        }, token);
        return args;
    }

    private static async Task Session(Socket listener, string dir, string transition)
    {
        using var limit = new CancellationTokenSource(TimeSpan.FromSeconds(8));
        var token = limit.Token;
        await using var client = new DiscordPresence(_ => { }, dir);
        var song = Song();
        bool withArtwork = transition != "disable";
        song["art"] = withArtwork;
        long before = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        client.Update(song);
        using var peer = await listener.AcceptAsync(token);
        using var stream = new NetworkStream(peer);
        var hello = await Read(stream, 0, token);
        Check((int?)hello["v"] == 1 && (string?)hello["client_id"] == ClientId, "handshake");
        await Write(stream, 1, new()
        {
            ["cmd"] = "DISPATCH",
            ["evt"] = "READY",
            ["data"] = new JsonObject()
        }, token);

        var published = (await Activity(stream, token))["activity"]!.AsObject();
        Check((int?)published["type"] == 2, "expected a Listening activity");
        Check((string?)published["details"] == "A Song" &&
              ((string?)published["state"])?.Contains("An Artist", StringComparison.Ordinal) == true, "song metadata");
        var times = published["timestamps"]!;
        long start = (long)times["start"]!;
        long end = (long)times["end"]!;
        long after = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        Check(before - 29 <= start && start <= after - 27 && end - start == 244, "playback times in epoch seconds");
        if (withArtwork)
            Check(((string?)published["assets"]?["large_image"])?.StartsWith(
                "https://is1-ssl.mzstatic.com/", StringComparison.Ordinal) == true, "Apple cover art");
        else
            Check(!published.ToJsonString().Contains("mzstatic.com", StringComparison.Ordinal), "disabled artwork");

        var ping = new JsonObject { ["nonce"] = "test-ping" };
        await Write(stream, 3, ping, token);
        Check(JsonNode.DeepEquals(ping, await Read(stream, 4, token)), "pong payload");

        if (transition == "pause")
        {
            foreach (double rate in new[] { 2, 0.5, 1 })
            {
                song["rate"] = rate == 1 ? 2 : rate;
                if (rate == 1) song["track"]!["stationId"] = "ra.321";
                before = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
                client.Update(song);
                var timestamps = (await Activity(stream, token))["activity"]!["timestamps"]!;
                after = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
                start = (long)timestamps["start"]!;
                end = (long)timestamps["end"]!;
                Check(start >= before - 28 / rate && start <= after - 28 / rate && end - start == 244 / rate,
                    "wall-clock timestamps for fast, slow and live playback");
            }
        }

        var update = Song();
        switch (transition)
        {
            case "pause": update["playing"] = false; break;
            case "disable": update["enabled"] = false; break;
            case "private":
                update["local"] = true;
                update["track"]!["title"] = "Private title";
                update["track"]!["url"] = "file:///private/example.thd";
                break;
            default: throw new ArgumentException(transition);
        }
        client.Update(update);
        var cleared = await Activity(stream, token);
        Check(cleared["activity"] == null && !cleared.ToJsonString().Contains("private", StringComparison.OrdinalIgnoreCase),
              $"clear presence on {transition}");
        Check(await stream.ReadAsync(new byte[1], token) == 0, $"disconnect on {transition}");
    }

    private static async Task Test()
    {
        // Every client, including the invalid-ID cases, uses the private mock endpoint.
        var dir = Directory.CreateTempSubdirectory("gm-rpc-");
        try
        {
            using var listener = new Socket(AddressFamily.Unix, SocketType.Stream, ProtocolType.Unspecified);
            listener.Bind(new UnixDomainSocketEndPoint(Path.Combine(dir.FullName, "discord-ipc-0")));
            listener.Listen(4);
            foreach (var id in new[] { "", "1234567890123456", "123456789012345678901", "12345678901234567x" })
            {
                await using var client = new DiscordPresence(_ => { }, dir.FullName);
                var invalid = Song();
                invalid["id"] = id;
                client.Update(invalid);
                Check(!listener.Poll(TimeSpan.FromMilliseconds(150), SelectMode.SelectRead), "invalid ID connected");
            }
            foreach (var transition in new[] { "pause", "disable", "private" })
                await Session(listener, dir.FullName, transition);
            Check(!listener.Poll(TimeSpan.Zero, SelectMode.SelectRead), "unexpected reconnect");
        }
        finally { dir.Delete(recursive: true); }
    }

    public static void Run()
    {
        if (OperatingSystem.IsLinux()) Test().GetAwaiter().GetResult();
    }
}
