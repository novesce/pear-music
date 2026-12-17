// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

// The owner thread serializes source changes. A decoder thread may only
// enqueue a notification. It's the active deck at delivery time that matters.
internal sealed class PlaybackEngine : IAsyncDisposable
{
    private readonly Action<Action> dispatch;
    private readonly bool silent;
    private readonly SemaphoreSlim gate = new(1, 1);
    private CancellationTokenSource? selecting;
    private long retireAt;
    private bool disposed, appleWasPlaying;

    internal ApplePlayer Apple { get; }
    internal LocalPlayer Local { get; private set; }
    internal LocalPlayer? Outgoing { get; private set; }
    internal LosslessTrack? Lossless { get; private set; }
    internal AtmosTrack? Atmos { get; private set; }
    internal JsonObject LocalInfo { get; private set; } = new();
    internal bool IsLocal => LocalInfo.Count != 0;
    internal bool Switching => selecting != null;
    internal bool Opening { get; private set; }
    internal bool Loading => IsLocal ? Opening || Local.Loading : Apple.Loading;
    internal bool Playing => IsLocal ? Local.Playing : Apple.Playing;
    internal double Position => IsLocal ? Local.Position : Apple.Position;
    internal double Duration => IsLocal ? Local.Duration : Apple.Duration;
    internal JsonObject Track => IsLocal ? LocalInfo : Apple.Track;
    internal event Action? Finished, Changed, ResetMixer;
    internal event Action<string>? Issue;

    internal PlaybackEngine(IMusicSurface surface, Action<Action> dispatch, bool silent = false)
    {
        this.dispatch = dispatch;
        this.silent = silent;
        Apple = new ApplePlayer(surface);
        Apple.Changed += AppleChanged;
        Apple.Finished += () => { if (!disposed && !IsLocal && !Switching) Finished?.Invoke(); };
        Local = CreateDeck();
    }

    private void AppleChanged()
    {
        // Pressing Play in the visible Apple window takes over. A stale
        // "playing" sample from before the handoff cannot steal it back.
        if (IsLocal && Apple.Playing && !appleWasPlaying)
        {
            CancelSelection();
            if (!Opening) ReleaseLocal();
        }
        appleWasPlaying = Apple.Playing;
    }

    private LocalPlayer CreateDeck()
    {
        LocalPlayer? deck = null;
        deck = new LocalPlayer(() => dispatch(() =>
        {
            if (!disposed && deck == Local && IsLocal && !Loading && !Playing && !Switching &&
                Lossless?.Failed != true) Finished?.Invoke();
        }), message => dispatch(() =>
        {
            if (disposed || deck != Local || !IsLocal || !Local.Faulted) return;
            ReleaseLocal();
            Changed?.Invoke();
            Issue?.Invoke(message);
        }), silent);
        return deck;
    }

    internal void CancelSelection() => selecting?.Cancel();

    internal async Task Switch(Func<CancellationToken, Task> start)
    {
        if (disposed) return;
        using var next = new CancellationTokenSource();
        var prior = selecting;
        selecting = next;
        prior?.Cancel();
        try
        {
            await gate.WaitAsync(next.Token);
            try
            {
                next.Token.ThrowIfCancellationRequested();
                await start(next.Token);
            }
            finally { gate.Release(); }
        }
        catch (OperationCanceledException) when (next.IsCancellationRequested) { }
        finally { if (selecting == next) selecting = null; }
    }

    internal void SetVolume(double value)
    {
        Local.Volume = Apple.Volume = value;
        if (Outgoing != null) Outgoing.Volume = value;
    }

    internal Task Pause()
    {
        if (!IsLocal) return Apple.Pause();
        Local.Pause();
        return Task.CompletedTask;
    }

    internal Task Toggle()
    {
        if (!IsLocal) return Apple.Toggle();
        Local.Toggle();
        return Task.CompletedTask;
    }

    internal Task Seek(double seconds)
    {
        if (!double.IsFinite(seconds)) return Task.CompletedTask;
        double target = Math.Clamp(seconds, 0, Duration);
        if (!IsLocal) return Apple.Seek(target);
        Local.Seek(target);
        return Task.CompletedTask;
    }

    internal void ReleaseLocal()
    {
        RetireDeck();
        ResetMixer?.Invoke();
        if (IsLocal) Local.Stop();
        Atmos?.Dispose();
        Atmos = null;
        Lossless?.Dispose();
        Lossless = null;
        LocalInfo = new();
    }

    private async Task TakeLocal(JsonObject info, CancellationToken token)
    {
        await Apple.Stop();
        token.ThrowIfCancellationRequested();
        ReleaseLocal();
        LocalInfo = info;
    }

    internal async Task PlayFile(JsonObject song, CancellationToken token)
    {
        await TakeLocal(song, token);
        Local.Play((string?)song["url"] ?? "");
        Changed?.Invoke();
    }

    internal async Task<bool> PlaySource(string source, JsonObject song, CancellationToken token)
    {
        await TakeLocal(song.DeepClone().AsObject(), token);
        Opening = true;
        Changed?.Invoke();
        try
        {
            Lossless = await LosslessTrack.Open(source, token);
            token.ThrowIfCancellationRequested();
            if ((string?)LocalInfo["kind"] == "direct" && Lossless.Name.Length > 0 && !Lossless.Name.Contains("://"))
                LocalInfo["title"] = Lossless.Name;
            Lossless.Play(Local);
            return true;
        }
        catch (InvalidDataException) { ReleaseLocal(); return false; }
        catch { ReleaseLocal(); throw; }
        finally { Opening = false; Changed?.Invoke(); }
    }

    internal async Task PlayAtmos(string path, bool binaural, CancellationToken token)
    {
        await TakeLocal(new JsonObject { ["kind"] = "atmos", ["title"] = Path.GetFileName(path),
            ["artist"] = "Rendering spatial audio…" }, token);
        Opening = true;
        Changed?.Invoke();
        try
        {
            Atmos = await AtmosTrack.Open(path, binaural, token);
            token.ThrowIfCancellationRequested();
            LocalInfo["title"] = Atmos.Name;
            LocalInfo["artist"] = Atmos.Codec;
            Local.Play(Atmos.FileUrl);
        }
        catch (InvalidDataException e) { ReleaseLocal(); Issue?.Invoke(e.Message); }
        catch { ReleaseLocal(); throw; }
        finally { Opening = false; Changed?.Invoke(); }
    }

    internal void RetireDeck()
    {
        Outgoing?.Dispose();
        Outgoing = null;
    }

    internal void Tick(long now)
    {
        if (Outgoing != null && (now >= retireAt || !Outgoing.Playing)) RetireDeck();
    }

    // Don't promote a failed incoming deck. It must inherit speed and
    // volume before the first sample goes to the other mixer input.
    internal bool Overlap(JsonObject song, string sink, int milliseconds)
    {
        if (milliseconds <= 0 || !IsLocal || !Local.Playing || Lossless != null || Atmos != null) return false;
        var next = CreateDeck();
        try
        {
            next.Volume = Local.Volume;
            next.SetSpeed(Local.Speed);
            next.SetSpatialSink(sink);
            next.Play((string?)song["url"] ?? "");
            if (next.Faulted) { next.Dispose(); return false; }
        }
        catch { next.Dispose(); throw; }
        RetireDeck();
        Outgoing = Local;
        Local = next;
        LocalInfo = song;
        retireAt = Environment.TickCount64 + milliseconds + 500;
        return true;
    }

    public async ValueTask DisposeAsync()
    {
        if (disposed) return;
        disposed = true;
        Apple.Changed -= AppleChanged;
        CancelSelection();
        ReleaseLocal();
        Local.Dispose();
        await Apple.DisposeAsync();
    }
}
