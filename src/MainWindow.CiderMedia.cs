// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json;
using System.Text.Json.Nodes;
using Avalonia;
using Avalonia.Threading;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private long ciderGeneration, ciderLyricRevision;
    private string ciderSong = "", ciderCoverSource = "", ciderArt = "";
    private JsonArray ciderLyrics = [];
    private bool ciderMeterEnabled;
    private string ciderMonitor = "";
    private CancellationTokenSource? ciderCapture;

    // Construct a new, bounded view. Never pass through a track object, source
    // URL, file name, user library ID, station, preview or Apple session.
    private JsonObject CiderState()
    {
        var song = current;
        string id = !isLocal && !isVideo && !isStation && !apple.Preview && FavoriteSongs.Eligible(song)
            ? TextOf(song, "id") : "";
        string cover = id.Length > 0 ? TextOf(song, "artwork") : "";
        long revision = LyricStore.Revision;
        if (ciderSong != id || ciderCoverSource != cover || id.Length > 0 && ciderLyricRevision != revision)
        {
            ciderSong = id;
            ciderCoverSource = cover;
            ciderLyricRevision = revision;
            ciderLyrics = [];
            ciderArt = "";
            ++ciderGeneration;
            if (id.Length > 0) _ = LoadCiderMedia("catalog/" + id, cover, ciderGeneration);
        }

        string Label(string key)
        {
            string value = id.Length > 0 ? TextOf(song, key) : "";
            if (value.Length <= 256) return value;
            return value[..(char.IsHighSurrogate(value[255]) ? 255 : 256)];
        }

        static double Seconds(double time) => double.IsFinite(time) ? Math.Max(0, time) : 0;
        return new JsonObject
        {
            ["market"] = Market, ["albumId"] = id.Length == 0 ? "" : AppleView.AlbumId(song),
            ["id"] = id, ["title"] = Label("title"), ["artist"] = Label("artist"), ["album"] = Label("album"),
            ["duration"] = Seconds(duration), ["position"] = Seconds(position),
            ["live"] = isStation, ["playing"] = playing, ["shuffle"] = shuffle, ["mini"] = mini,
            ["explicit"] = id.Length > 0 && Flag(song, "explicit"),
            ["repeat"] = repeat switch { 2 => "one", 1 => "all", _ => "none" },
            ["speed"] = isLocal ? local.Speed : apple.EffectiveSpeed, ["volume"] = volume,
            ["lyrics"] = ciderLyrics.DeepClone(), ["artwork"] = ciderArt
        };
    }

    // Keep the array lazily backed by JSON. Pulses can clone it without
    // re-reading files or rebuilding hundreds of objects on the UI thread.
    private static JsonArray CiderCues(IEnumerable<LyricLine> lines)
    {
        using var data = new MemoryStream();
        using var writer = new Utf8JsonWriter(data);
        writer.WriteStartArray();
        foreach (var line in lines.Take(512))
        {
            if (line.Text.Length > 1024 ||
                writer.BytesCommitted + writer.BytesPending + JsonEncodedText.Encode(line.Text).EncodedUtf8Bytes.Length + 48 > 22000)
                break;
            writer.WriteStartObject();
            writer.WriteNumber("time", line.Milliseconds / 1000d);
            writer.WriteString("text", line.Text);
            writer.WriteEndObject();
        }
        writer.WriteEndArray();
        writer.Flush();
        return JsonNode.Parse(data.ToArray())!.AsArray();
    }

    private async Task LoadCiderMedia(string key, string cover, long generation)
    {
        try
        {
            var lines = await Task.Run(() => CiderCues(LyricStorage().Load(key)));
            if (generation != ciderGeneration || closing) return;
            ciderLyrics = lines;
        }
        catch (Exception) { /* Saved timed lyrics are optional. */ }
        if (generation != ciderGeneration || closing || cover.Length == 0) return;
        try
        {
            var bitmap = await covers.Get(cover, 128);
            if (generation != ciderGeneration || closing || bitmap == null) return;
            using var thumb = bitmap.CreateScaledBitmap(new PixelSize(72, 72));
            using var png = new MemoryStream();
            thumb.Save(png);
            if (png.Length <= 22528) ciderArt = "data:image/png;base64," + Convert.ToBase64String(png.ToArray());
        }
        catch (Exception) { /* A missing or unreadable cover leaves artwork blank. */ }
    }

    private void CiderSpectrum(bool enabled)
    {
        if (ciderMeterEnabled == enabled) return;
        ciderMeterEnabled = enabled;
        if (enabled) spatialChanged += RefreshCiderSpectrum;
        else spatialChanged -= RefreshCiderSpectrum;
        RefreshCiderSpectrum();
    }

    private void RefreshCiderSpectrum()
    {
        string monitor = ciderMeterEnabled && !closing && !spatialBusy ? spatial.StudioMonitor : "";
        if (ciderMonitor == monitor) return;
        ciderMonitor = monitor;
        ciderCapture?.Cancel();
        ciderCapture = null;
        if (monitor.Length != 0) _ = ListenCiderSpectrum(monitor);
        else if (ciderMeterEnabled && !closing) SendCiderSpectrum(new int[28]);
    }

    private async Task ListenCiderSpectrum(string monitor)
    {
        using var session = ciderCapture = new CancellationTokenSource();
        long last = 0;
        int pending = 0;
        try
        {
            // StudioMonitor only links the private filter sink. Deliver 28
            // log-frequency magnitudes and keep at most one frame queued.
            await StudioMonitor.Listen(monitor, levels =>
            {
                if (Interlocked.Exchange(ref pending, 1) != 0) return;
                Dispatcher.UIThread.Post(() =>
                {
                    Interlocked.Exchange(ref pending, 0);
                    long tick = Environment.TickCount64;
                    if (closing || ciderCapture != session || tick - last < 100) return;
                    last = tick;
                    SendCiderSpectrum(Array.ConvertAll(levels, v => (int)Math.Round(v * 255)));
                });
            }, session.Token);
        }
        catch (Exception)
        {
            if (!closing && ciderCapture == session)
            {
                SendCiderSpectrum(new int[28]);
                Toast("Plugin spectrum unavailable. Check the active Pear effect and PipeWire tools.");
            }
        }
        finally { if (ciderCapture == session) ciderCapture = null; }
    }

    private void StopCiderMedia()
    {
        CiderSpectrum(false);
        ++ciderGeneration;
        ciderLyrics = [];
        ciderSong = ciderCoverSource = ciderArt = "";
    }
}
