// SPDX-License-Identifier: GPL-3.0-only
using System.Collections.Concurrent;
using System.Diagnostics;
using System.Text.Json.Nodes;
using Tmds.DBus;

namespace PearMusic;

internal static class MediaTests
{
    private static void Check(bool ok, string condition)
    {
        if (!ok) throw new Exception("Media check failed: " + condition);
    }

    private static async Task Wait(Func<bool> condition, string description)
    {
        for (int i = 0; i < 200 && !condition(); i++) await Task.Delay(20);
        Check(condition(), description);
    }

    // PEAR_TEST_MEDIA=1 dbus-run-session -- dotnet run -c Release --project tests/Tests.csproj
    internal static async Task Run()
    {
        if (Environment.GetEnvironmentVariable("PEAR_TEST_MEDIA") != "1") return;
        var address = Environment.GetEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS");
        if (address == null || !address.StartsWith("unix:path=/tmp/dbus-", StringComparison.Ordinal) ||
            address.Contains(';'))
            throw new InvalidOperationException("Run the media checks inside dbus-run-session.");
        await Desktop(address);
        var folder = Directory.CreateTempSubdirectory("pear-player-");
        try { await Local(folder.FullName); }
        finally { folder.Delete(recursive: true); }
        Console.WriteLine("Private MPRIS and silent local playback checks passed.");
    }

    private static async Task Desktop(string address)
    {
        using var client = new Connection(address);
        await client.ConnectAsync();
        const string service = "org.mpris.MediaPlayer2.pear_music";
        const string path = "/org/mpris/MediaPlayer2";
        Check(!await client.IsServiceActiveAsync(service), "isolated D-Bus session");
        var commands = new ConcurrentQueue<(string, double)>();
        using var desktop = new DesktopMedia((name, value) => commands.Enqueue((name, value)));
        var state = new JsonObject
        {
            ["track"] = new JsonObject
            {
                ["title"] = "Fixture",
                ["artist"] = "Test",
                ["id"] = "123",
                ["url"] = "file:///private/file.flac",
                ["artwork"] = "https://invalid.example/art.jpg"
            },
            ["position"] = 10,
            ["duration"] = 200,
            ["volume"] = 0.75,
            ["playing"] = false
        };
        desktop.Update(state);
        for (int i = 0; i < 150 && !await client.IsServiceActiveAsync(service); i++) await Task.Delay(20);
        var root = client.CreateProxy<IMediaRoot>(service, path);
        var player = client.CreateProxy<IMediaTransport>(service, path);
        Check((await root.GetAllAsync()).DesktopEntry == "pear-music", "desktop identity");
        var initial = await player.GetAllAsync();
        Check(initial.PlaybackStatus == "Paused" && initial.Position == 10_000_000 &&
              (long)initial.Metadata["mpris:length"] == 200_000_000, "microseconds");
        Check(!initial.Metadata.ContainsKey("xesam:url") && !initial.Metadata.ContainsKey("mpris:artUrl"),
            "no private or external links");

        var seeked = new TaskCompletionSource<long>(TaskCreationOptions.RunContinuationsAsynchronously);
        using var watch = await player.WatchSeekedAsync(value => seeked.TrySetResult(value));
        await player.PlayAsync();
        await player.PauseAsync();
        await player.SetAsync("Volume", 2.0);
        await player.SeekAsync(long.MaxValue);
        await player.SeekAsync(long.MinValue);
        await player.SetPositionAsync("/stale", 2_000_000);
        await player.SetPositionAsync((ObjectPath)initial.Metadata["mpris:trackid"], 10_500_000);
        Check(commands.SequenceEqual([("play", 0d), ("pause", 0d), ("volume", 1d),
            ("next", 0d), ("seek", 0d), ("seek", 10.5)]), "controls, seek bounds and stale track IDs");
        Check(!seeked.Task.IsCompleted, "no seek notification before the player confirms");
        state["position"] = 10.5;
        desktop.Update(state);
        Check(await seeked.Task.WaitAsync(TimeSpan.FromSeconds(3)) == 10_500_000, "confirmed seek");
        await player.SetAsync("Shuffle", true);
        await player.SetAsync("LoopStatus", "Track");
        Check(commands.TakeLast(2).SequenceEqual([("setShuffle", 1d), ("setRepeat", 2d)]), "desktop shuffle and repeat");
        await player.SetAsync("Rate", 1.98);
        await player.SetAsync("Rate", 0d);
        Check(commands.TakeLast(2).SequenceEqual([("setRate", 2d), ("pause", 0d)]), "nearest speed and pause");
        state["rate"] = 2d;
        state["playing"] = true;
        var clock = Stopwatch.StartNew();
        desktop.Update(state);
        var afterUpdate = clock.Elapsed;
        await Task.Delay(100);
        var beforeRead = clock.Elapsed;
        var fast = await player.GetAllAsync();
        Check(fast.Rate == 2 && fast.MinimumRate == .5 && fast.MaximumRate == 2 &&
            fast.Position >= 10_500_000 + (beforeRead - afterUpdate).Ticks / 5 - 2 &&
            fast.Position <= 10_500_000 + clock.Elapsed.Ticks / 5 + 2, "scaled position in media microseconds");
        state["rate"] = .5;
        state["playing"] = false;
        desktop.Update(state);
        var slow = await player.GetAllAsync();
        Check(slow.Rate == .5 && slow.Position == 10_500_000 && (double)await player.GetAsync("Rate") == .5,
            "paused playback preserves rate");
        state["canRate"] = false;
        desktop.Update(state);
        var fixedSpeed = await player.GetAllAsync();
        Check(fixedSpeed.Rate == 1 && fixedSpeed.MinimumRate == 1 && fixedSpeed.MaximumRate == 1,
            "declined rate uses normal speed");
        state.Remove("canRate");
        state["shuffle"] = true;
        state["repeat"] = 2;
        state["track"] = new JsonObject { ["stationId"] = "ra.123", ["title"] = "Station" };
        state["duration"] = 0;
        desktop.Update(state);
        var live = await player.GetAllAsync();
        Check(live.Shuffle && live.LoopStatus == "Track" && !live.CanGoNext && !live.CanSeek && live.CanPause &&
            live.Rate == 1 && live.MinimumRate == 1 && live.MaximumRate == 1,
            "radio capabilities and saved playback modes");
        state["track"] = null;
        desktop.Update(state);
        var stopped = await player.GetAllAsync();
        Check(stopped.PlaybackStatus == "Stopped" && !stopped.CanSeek && stopped.Metadata.Count == 0, "clear metadata");
    }

    private static async Task Local(string folder)
    {
        var start = new ProcessStartInfo("/usr/bin/ffmpeg") { UseShellExecute = false, WorkingDirectory = folder };
        start.Environment.Remove("FFREPORT");
        foreach (var arg in new[] { "-v", "error", "-nostdin", "-f", "lavfi", "-i",
            "sine=duration=3:frequency=400:sample_rate=48000", "Song #1 ふ.flac", "-c:a", "pcm_f32le", "track.wav" })
            start.ArgumentList.Add(arg);
        using var gen = Process.Start(start)!;
        await gen.WaitForExitAsync();
        Check(gen.ExitCode == 0, "generate FLAC and float WAV fixtures");
        string Url(string file) => new Uri(Path.Combine(folder, file)).AbsoluteUri;
        string flac = Url("Song #1 ふ.flac"), wav = Url("track.wav");
        await PlaybackEngineTests.Decks(flac, wav);
        int ended = 0;
        var errors = new ConcurrentQueue<string>();
        using var player = new LocalPlayer(() => Interlocked.Increment(ref ended), errors.Enqueue, silent: true);
        Check(player.SetSpeed(1.25) && !player.SetSpeed(double.NaN) && !player.SetSpeed(0) &&
            player.Speed == 1.25 && !player.Playing && !player.Loading, "speed before first playback");
        player.Volume = 0.42;
        player.Play(flac);
        await Wait(() => player.Playing && player.Position > 0.1, "FLAC playback");
        Check(player.Format == (48000, 1), "source sample rate and channels");
        player.Pause();
        Check(player.SetSpeed(0.75) && player.Speed == 0.75 && !player.Playing && player.SetSpeed(1), "speed while paused");
        Check(!player.Playing && Math.Abs(player.Duration - 3) < 0.01 && player.Volume == 0.42, "pause and duration");
        player.Seek(1.2);
        await Wait(() => Math.Abs(player.Position - 1.2) < 0.06, "seek while paused");
        player.Toggle();
        await Wait(() => player.Playing && player.Position > 1.3, "resume");
        for (int i = 0; i < 8; i++) player.Play(i % 2 == 0 ? flac : wav);
        await Wait(() => player.Playing && player.Position > 0.1, "replace with WAV");
        Check(ended == 0 && errors.IsEmpty, "no stale end or error on replacement");
        player.Seek(2.75);
        await Wait(() => ended == 1, "natural end");
        player.Toggle();
        await Wait(() => player.Playing, "replay");
        player.Stop();
        player.Play("https://invalid.example/track.wav");
        player.Play("file://remote/music.flac");
        File.WriteAllText(Path.Combine(folder, "bad.wav"), "invalid");
        player.Play(Url("bad.wav"));
        await Wait(() => errors.Count == 3, "reject URLs and corrupt media");
        player.Play(flac);
        await Wait(() => player.Playing, "recover from a bad file");
        player.Stop();
        Check(!player.Playing && player.Duration == 0 && ended == 1, "stop without advancing");
    }
}
