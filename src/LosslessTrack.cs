// SPDX-License-Identifier: GPL-3.0-only
namespace PearMusic;

// Only a user-supplied file or direct HTTPS link enters this path. The player
// gets a local file or a byte reader, never the link or an Apple session.
internal sealed class LosslessTrack : IDisposable
{
    private int references = 1;
    private readonly CancellationTokenSource lifetime = new(TimeSpan.FromMinutes(20));
    private Task transfer = Task.CompletedTask;
    internal ProgressiveAudio? Buffer { get; private set; }
    internal string Source { get; }
    internal string Demuxer { get; private set; } = "";
    internal string Codec { get; private set; } = "";
    internal int Bits { get; private set; }
    internal int Rate { get; private set; }
    internal string Name { get; private set; } = "";
    internal bool Complete => transfer.IsCompletedSuccessfully;
    internal bool Failed => transfer.IsFaulted || transfer.IsCanceled;

    private LosslessTrack(string source) => Source = source;

    public static async Task<LosslessTrack> Open(string source, CancellationToken token, HttpClient? http = null)
    {
        var item = new LosslessTrack(source);
        try
        {
            using var limit = CancellationTokenSource.CreateLinkedTokenSource(token, item.lifetime.Token);
            limit.CancelAfter(TimeSpan.FromSeconds(90));
            await item.Prepare(limit.Token, http).ConfigureAwait(false);
            token.ThrowIfCancellationRequested();
            return item;
        }
        catch
        {
            item.Dispose();
            token.ThrowIfCancellationRequested();
            // Never display server responses, local paths, signed links or tags on failure.
            throw new InvalidDataException("Couldn’t open a lossless copy. Check the source and use FLAC, ALAC or PCM WAV.");
        }
    }

    private async Task Prepare(CancellationToken token, HttpClient? http)
    {
        token.ThrowIfCancellationRequested();
        if (Source.Length > 16384 || !Uri.TryCreate(Source, UriKind.Absolute, out var uri))
            throw new InvalidDataException();
        string path;
        if (uri.IsFile)
        {
            path = Downloads.LocalPath(Source);
            var file = new FileInfo(path);
            if (!file.Exists || file.LinkTarget != null || file.Length is <= 0 or > Downloads.MaxInput)
                throw new InvalidDataException();
        }
        else
        {
            var (response, _) = await Downloads.OpenAudio(uri, token, http).ConfigureAwait(false);
            try
            {
                var body = await response.Content.ReadAsStreamAsync(token).ConfigureAwait(false);
                Buffer = new ProgressiveAudio();
                path = Buffer.Path;
                transfer = Receive(response, Buffer.Pump(body, response.Content.Headers.ContentLength, lifetime.Token));
            }
            catch { response.Dispose(); throw; }
            await Buffer.Ready(token).ConfigureAwait(false);
        }

        FlacEncoder.Track track;
        try { track = await FlacEncoder.Probe(path, token, singleAudio: true).ConfigureAwait(false); }
        catch (InvalidDataException) when (Buffer != null)
        {
            // Some M4A files put their movie header at the end.
            await transfer.WaitAsync(token).ConfigureAwait(false);
            track = await FlacEncoder.Probe(path, token, singleAudio: true).ConfigureAwait(false);
        }
        (Demuxer, Codec) = (track.Format.Split(',')[0], track.Codec) switch
        {
            ("flac", "flac") => ("flac", "FLAC"),
            ("mov", "alac") => ("mov", "ALAC"),
            ("wav", "pcm_s16le" or "pcm_s24le" or "pcm_s32le" or "pcm_f32le" or "pcm_f64le" or "pcm_u8") => ("wav", "PCM WAV"),
            _ => throw new InvalidDataException()
        };
        if (Buffer == null && Path.GetExtension(path).ToLowerInvariant() switch
            {
                ".flac" => Demuxer != "flac", ".wav" => Demuxer != "wav",
                ".m4a" or ".alac" => Demuxer != "mov", _ => true
            }) throw new InvalidDataException();
        Bits = track.Bits;
        Rate = track.Rate;
        Name = track.Name;
        if (transfer.IsCompleted) await transfer.ConfigureAwait(false);
    }

    private static async Task Receive(HttpResponseMessage response, Task pump)
    {
        using (response) await pump.ConfigureAwait(false);
    }

    public void Play(LocalPlayer player)
    {
        if (Buffer != null) player.Play(Buffer, Demuxer);
        else player.Play(Source, Demuxer);
    }

    // A save can outlive the current track. The transfer is cancelled only
    // when both the player and the download job have released their references.
    public LosslessTrack Retain()
    {
        int count;
        do
        {
            count = Volatile.Read(ref references);
            ObjectDisposedException.ThrowIf(count <= 0, this);
        } while (Interlocked.CompareExchange(ref references, count + 1, count) != count);
        return this;
    }

    public async Task<string> FileForSave(CancellationToken token)
    {
        if (Buffer == null) return Source;
        try { await transfer.WaitAsync(token).ConfigureAwait(false); }
        catch (Exception) when (!token.IsCancellationRequested)
        { throw new InvalidDataException("The audio transfer was incomplete. Try saving again."); }
        return new Uri(Buffer.Path).AbsoluteUri;
    }

    public void Dispose()
    {
        if (Interlocked.Decrement(ref references) != 0) return;
        lifetime.Cancel();
        Buffer?.Dispose();
        lifetime.Dispose();
        if (!transfer.IsCompletedSuccessfully)
            _ = transfer.ContinueWith(t => { _ = t.Exception; }, TaskContinuationOptions.OnlyOnFaulted);
    }
}
