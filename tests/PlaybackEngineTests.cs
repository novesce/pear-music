// SPDX-License-Identifier: GPL-3.0-only
using System.Collections.Concurrent;
using System.Text.Json.Nodes;

namespace PearMusic;

internal static class PlaybackEngineTests
{
    private static void Check(bool ok, string message)
    {
        if (!ok) throw new Exception("Playback engine check failed: " + message);
    }

    // A synthetic Apple session. A media event only wakes up the normal read
    // path. The selected ID and the ended flag still come from that read.
    private sealed class Surface : IMusicSurface, IMediaEvents
    {
        public bool IsOpen { get; private set; }
        public bool Interactive => false;
        public event Action? DocumentChanged;
        public event Action? MediaChanged;
        public bool Playing, Ended;
        public int Starts;
        public TaskCompletionSource? Navigation;
        public void Signal() => MediaChanged?.Invoke();

        public Task Navigate(string url, bool interactive)
        {
            IsOpen = true;
            DocumentChanged?.Invoke();
            return Navigation?.Task ?? Task.CompletedTask;
        }

        public Task Show() => Task.CompletedTask;
        public ValueTask DisposeAsync() { IsOpen = false; return default; }
        public Task<JsonNode?> Evaluate(string script, bool isolated)
        {
            if (script.StartsWith("globalThis.pear?.read("))
                return Task.FromResult<JsonNode?>(new JsonObject
                {
                    ["playing"] = Playing, ["ended"] = Ended, ["duration"] = 202d,
                    ["position"] = 5d, ["protectedAudio"] = true, ["status"] = "account"
                });
            if (script.StartsWith("globalThis.pearKit?.read("))
            {
                var args = JsonNode.Parse("[" + script.Split('(')[1][..^1] + "]")!.AsArray();
                if ((string?)args[1] == "123" && !Playing && !Ended) { Playing = true; Starts++; }
                return Task.FromResult<JsonNode?>(new JsonObject
                {
                    ["phase"] = "started", ["serial"] = (int)args[0]!, ["authorized"] = true, ["catalogId"] = "123"
                });
            }
            if (script.StartsWith("globalThis.pear?.control('pause'")) Playing = false;
            return Task.FromResult<JsonNode?>(JsonValue.Create(true));
        }
    }

    private static async Task Until(Func<bool> done)
    {
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(4));
        while (!done()) await Task.Delay(10, timeout.Token);
    }

    internal static async Task Run()
    {
        var page = new Surface();
        await using var engine = new PlaybackEngine(page, action => action(), silent: true);
        var blocked = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var calls = new List<int>();
        var slow = engine.Switch(async token =>
        {
            await blocked.Task;
            token.ThrowIfCancellationRequested();
            calls.Add(1);
        });
        var stale = engine.Switch(_ => { calls.Add(2); return Task.CompletedTask; });
        var latest = engine.Switch(_ => { calls.Add(3); return Task.CompletedTask; });
        Check(engine.Switching && !page.IsOpen, "pending selection stays silent");
        blocked.SetResult();
        await Task.WhenAll(slow, stale, latest);
        Check(calls.SequenceEqual([3]) && !engine.Switching, "a superseded request cannot play");

        page.Navigation = new(TaskCreationOptions.RunContinuationsAsynchronously);
        var cold = engine.Switch(token => engine.Apple.PlayTrack(new() { ["id"] = "123" }, token));
        var stop = engine.Switch(_ => engine.Apple.Stop());
        page.Navigation.SetResult();
        await Task.WhenAll(cold, stop);
        await Until(() => engine.Apple.Authorized);
        Check(!engine.Loading && !engine.Playing && page.Starts == 0, "stop during cold startup cancels submission");

        int ended = 0;
        engine.Finished += () => Interlocked.Increment(ref ended);
        await engine.Switch(token => engine.Apple.PlayTrack(new() { ["id"] = "123" }, token));
        await Until(() => engine.Playing);
        Check(engine.Apple.ProtectedAudio && !engine.IsLocal && engine.Duration == 202, "active subscription timeline");
        page.Ended = true;
        page.Signal();
        await Task.Delay(70);
        Check(ended == 0, "ignore a stale end while a song is playing");
        page.Playing = false;
        page.Signal();
        await Until(() => ended == 1);
        page.Signal();
        await Task.Delay(100);
        Check(ended == 1 && page.Starts == 1, "repeated signals cannot advance twice");
    }

    internal static async Task Decks(string flac, string wav)
    {
        var page = new Surface();
        var callbacks = new ConcurrentQueue<Action>();
        await using var engine = new PlaybackEngine(page, callbacks.Enqueue, silent: true);
        JsonObject Song(string url) => new() { ["kind"] = "download", ["url"] = url };
        int finished = 0;
        engine.Finished += () => finished++;
        engine.SetVolume(.38);
        engine.Local.SetSpeed(1.25);
        await engine.Switch(token => engine.PlayFile(Song(flac), token));
        await Until(() => engine.Playing && engine.Position > .05);
        var first = engine.Local;
        Check(!page.IsOpen && engine.Overlap(Song(wav), "", 1200), "overlap without starting a browser");
        await Until(() => engine.Playing);
        Check(engine.Outgoing == first && first.Playing && engine.Local.Speed == 1.25 &&
            engine.Local.Volume == .38, "incoming audio inherits volume and speed");
        engine.SetVolume(.17);
        Check(first.Volume == .17 && engine.Local.Volume == .17, "volume follows both decks");
        engine.Tick(long.MaxValue);
        Check(engine.Outgoing == null && engine.Playing, "retire just the old deck");
        await engine.Pause();
        await engine.Seek(1.2);
        await Until(() => Math.Abs(engine.Position - 1.2) < .08);
        Check(!engine.Playing && !page.IsOpen, "seek while paused");
        await engine.Toggle();
        await Until(() => engine.Playing);
        await engine.Seek(2.8);
        await Until(() => !callbacks.IsEmpty);
        while (callbacks.TryDequeue(out var notify)) notify();
        Check(finished == 1, "one completion from the active deck");
        engine.ReleaseLocal();
        Check(!engine.IsLocal && !engine.Playing && !page.IsOpen, "local teardown");
    }
}
