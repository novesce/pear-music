// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Text.Json;
using PearMusic;
using Sharpcaster.Models;

internal static class GoogleCastTests
{
    public static void Run()
    {
        static void Check(bool ok) { if (!ok) throw new Exception("Google Cast check failed."); }
        static ChromecastReceiver Receiver(string ip, string name = "TV", int port = 8009) =>
            new() { Name = name, DeviceUri = new Uri("https://" + ip), Port = port };

        var devices = GoogleCast.Devices([
            Receiver("192.168.1.12", "  Living\n \u202eroom\0  "), Receiver("192.168.1.12", "Again"),
            Receiver("192.168.1.12", new string('B', 80), 32210),
            Receiver("10.0.0.3", "  \u2067 "), Receiver("10.0.0.3", "Bedroom 🎵"),
            Receiver("172.17.0.4", port: 80), Receiver("172.17.0.4", port: 65536), Receiver("172.32.0.1"),
            Receiver("127.0.0.1"), Receiver("8.8.8.8"), Receiver("[::1]"), Receiver("0.0.0.0"),
            Receiver("host.example"), Receiver("user@10.1.2.3"), Receiver("10.1.2.3/foo")
        ]);
        Check(devices.Count == 3);
        Check(devices.Single(d => d.Port == 32210).Name.Length == 64);
        Check(devices.Any(d => d.Name == "Living room" && d.Address.Equals(IPAddress.Parse("192.168.1.12"))));
        Check(devices.Any(d => d.Name == "Bedroom 🎵"));

        const string path = "/AABBCCDD00112233445566778899FF00.mp3";
        var url = new Uri("http://192.168.1.3:50001" + path);
        var media = JsonSerializer.SerializeToElement(GoogleCast.Relay(url));
        Check(media.GetProperty("contentType").GetString() == "audio/mpeg");
        Check(media.GetProperty("streamType").GetString() == "LIVE");
        Check(media.GetProperty("contentUrl").GetString() == url.AbsoluteUri);
        Check(media.GetProperty("contentId").GetString() == url.AbsoluteUri);
        Check(!media.TryGetProperty("metadata", out _) && !media.TryGetProperty("duration", out _));

        foreach (string bad in new[] { "file:///track.mp3", "http://192.168.1.4:50001/private.mp3",
            "http://localhost:50001" + path, "https://music.apple.com" + path, "http://10.1.1.1" + path,
            "http://user@10.0.0.1:3001" + path, "http://8.8.8.8:4000" + path, url + "?token=1", url + "#private" })
        {
            try { GoogleCast.Relay(new Uri(bad)); throw new Exception("Accepted a non-relay URL."); }
            catch (ArgumentException) { }
        }

        // No discovery or connections. Exercise the cancellation and lifetime gates.
        using var cast = new GoogleCast();
        var cancelled = new CancellationToken(true);
        try { GoogleCast.Discover(cancelled).GetAwaiter().GetResult(); throw new Exception("Discovery not cancelled."); }
        catch (OperationCanceledException) { }
        try { cast.Play(devices[0], url, cancelled).GetAwaiter().GetResult(); throw new Exception("Cast not cancelled."); }
        catch (OperationCanceledException) { }
        cast.WaitForStream(Task.CompletedTask, default).GetAwaiter().GetResult();
        var pending = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var startup = cast.WaitForStream(pending.Task, default);
        Check(!cast.Disconnected.IsCompleted && !startup.IsCompleted);
        cast.Dispose();
        try { startup.WaitAsync(TimeSpan.FromSeconds(2)).GetAwaiter().GetResult(); throw new Exception("Cast proceeded after disconnect."); }
        catch (IOException) { }
        Check(cast.Disconnected.IsCompletedSuccessfully && !pending.Task.IsCompleted);
        try { cast.Play(devices[0], url, default).GetAwaiter().GetResult(); throw new Exception("Reused Cast connection."); }
        catch (ObjectDisposedException) { }
    }
}
