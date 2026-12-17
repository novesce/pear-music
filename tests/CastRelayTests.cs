// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Net;
using System.Text.Json;
using PearMusic;

internal static class CastRelayTests
{
    internal static async Task Run()
    {
        var local = IPAddress.Loopback;
        using var client = new HttpClient(new HttpClientHandler { UseProxy = false }) { Timeout = TimeSpan.FromSeconds(5) };
        var requested = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var send = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        using var test = new CastRelay(local, local, async (output, started, ct) =>
        {
            requested.SetResult();
            await send.Task.WaitAsync(ct);
            await output.WriteAsync("sample"u8.ToArray(), ct);
            started();
        });
        if (test.Allowed(IPAddress.Parse("192.168.2.1"), test.Url.Authority, test.Url.AbsolutePath) ||
            test.Allowed(local, "example.org", test.Url.AbsolutePath) ||
            test.Allowed(local, test.Url.Authority, test.Url.AbsolutePath + "?x") ||
            (await client.GetAsync(new Uri(test.Url, "wrong"))).StatusCode != HttpStatusCode.Forbidden)
            throw new Exception("Cast relay exposed a stream to the wrong recipient");
        using var head = await client.SendAsync(new HttpRequestMessage(HttpMethod.Head, test.Url));
        if (!head.IsSuccessStatusCode || test.Connected.IsCompleted || head.Content.Headers.ContentType?.MediaType != "audio/mpeg")
            throw new Exception("Cast relay HEAD");
        using var options = await client.SendAsync(new HttpRequestMessage(HttpMethod.Options, test.Url));
        if (!options.IsSuccessStatusCode || test.Connected.IsCompleted ||
            !options.Headers.GetValues("Access-Control-Allow-Origin").Contains("*"))
            throw new Exception("Cast relay preflight");
        var audio = client.GetStringAsync(test.Url);
        await requested.Task.WaitAsync(TimeSpan.FromSeconds(2));
        if (test.Connected.IsCompleted) throw new Exception("Switched output before audio arrived");
        send.SetResult();
        if (await audio != "sample") throw new Exception("Cast did not stream");
        await test.Connected;
        await test.Completion.WaitAsync(TimeSpan.FromSeconds(2));
        using var cancelled = new CastRelay(local, local, (_, _, _) => Task.CompletedTask);
        if (test.Url.AbsolutePath == cancelled.Url.AbsolutePath) throw new Exception("Reused cast URL");
        cancelled.Dispose();
        await cancelled.Completion.WaitAsync(TimeSpan.FromSeconds(2));
        if (!cancelled.Connected.IsCanceled) throw new Exception("A stopped relay must release setup");

        if (File.Exists("/usr/bin/ffmpeg") && File.Exists("/usr/bin/ffprobe") && File.Exists("/usr/bin/setpriv"))
            await EncodedAudio(client);
        else Console.WriteLine("Skipping Cast audio fixture. Install FFmpeg, ffprobe and setpriv.");
    }

    // Feed the production encoder PCM from a generated tone instead of pw-record.
    // Probe the bytes a receiver actually reads from the temporary HTTP listener.
    private static async Task EncodedAudio(HttpClient client)
    {
        static Process Tone(bool live)
        {
            var tone = new ProcessStartInfo("/usr/bin/ffmpeg")
            {
                UseShellExecute = false, RedirectStandardOutput = true
            };
            tone.Environment.Remove("FFREPORT");
            if (live) tone.ArgumentList.Add("-re");
            foreach (var arg in new[] { "-v", "error", "-nostdin", "-f", "lavfi", "-i",
                "sine=frequency=440:sample_rate=48000:duration=" + (live ? "30" : "0.5"),
                "-ac", "2", "-f", "s16le", "pipe:1" }) tone.ArgumentList.Add(arg);
            return Process.Start(tone) ?? throw new IOException();
        }
        using var relay = new CastRelay(IPAddress.Loopback, IPAddress.Loopback, async (output, started, ct) =>
        {
            using var source = Tone(false);
            await CastAudio.Encode(source, output, started, ct);
        });
        byte[] mp3 = await client.GetByteArrayAsync(relay.Url);
        await relay.Completion.WaitAsync(TimeSpan.FromSeconds(2));
        if (!relay.Connected.IsCompletedSuccessfully || mp3.Length is < 20000 or > 23000)
            throw new Exception("Incomplete 320 kbps Cast stream");
        var info = new ProcessStartInfo("/usr/bin/ffprobe")
        {
            UseShellExecute = false, RedirectStandardInput = true, RedirectStandardOutput = true,
            ArgumentList = { "-v", "error", "-show_entries", "stream=codec_name,channels,sample_rate,bit_rate",
                "-of", "json", "pipe:0" }
        };
        info.Environment.Remove("FFREPORT");
        using var probe = Process.Start(info) ?? throw new IOException();
        await probe.StandardInput.BaseStream.WriteAsync(mp3);
        probe.StandardInput.Close();
        await probe.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(5));
        using var json = JsonDocument.Parse(await probe.StandardOutput.ReadToEndAsync());
        var track = json.RootElement.GetProperty("streams")[0];
        if (probe.ExitCode != 0 || track.GetProperty("codec_name").GetString() != "mp3" ||
            track.GetProperty("sample_rate").GetString() != "48000" || track.GetProperty("channels").GetInt32() != 2 ||
            track.GetProperty("bit_rate").GetString() != "320000")
            throw new Exception("Unexpected Cast encoding");

        // Stop a live encoder while the HTTP client is still reading it.
        using var live = Tone(true);
        try
        {
            using var active = new CastRelay(IPAddress.Loopback, IPAddress.Loopback,
                (output, started, ct) => CastAudio.Encode(live, output, started, ct));
            using var receiver = await client.GetAsync(active.Url, HttpCompletionOption.ResponseHeadersRead);
            receiver.EnsureSuccessStatusCode();
            await active.Connected.WaitAsync(TimeSpan.FromSeconds(2));
            if (active.Completion.IsCompleted || live.HasExited) throw new Exception("Cast stopped before cancellation");
            active.Dispose();
            await Task.WhenAll(active.Completion, live.WaitForExitAsync()).WaitAsync(TimeSpan.FromSeconds(3));
        }
        finally { if (!live.HasExited) live.Kill(); }
    }
}
