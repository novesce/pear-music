// SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;
using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace PearMusic;

internal sealed record LyricLine(int Milliseconds, string Text)
{
    internal static readonly Regex Stamp = new(@"\G\[([0-9]{1,4}):([0-5][0-9])(?:\.([0-9]{1,3}))?\]");
    private static readonly Regex Offset = new(@"^\[offset:([+-]?[0-9]{1,7})\]$", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);

    internal const string Separator = "  ·  ";

    internal static int Time(Match stamp) =>
        int.Parse(stamp.Groups[1].Value, CultureInfo.InvariantCulture) * 60000 +
        int.Parse(stamp.Groups[2].Value, CultureInfo.InvariantCulture) * 1000 +
        int.Parse(stamp.Groups[3].Value.PadRight(3, '0'), CultureInfo.InvariantCulture);

    internal static LyricLine[] Parse(string text)
    {
        var lines = new List<LyricLine>();
        int offset = 0;
        using var reader = new StringReader(text.TrimStart('\uFEFF'));
        while (reader.ReadLine() is { } raw)
        {
            var line = raw.Trim();
            if (Offset.Match(line) is { Success: true } adjustment)
            {
                offset = int.Parse(adjustment.Groups[1].Value, CultureInfo.InvariantCulture);
                continue;
            }
            int start = lines.Count, pos = 0;
            while (Stamp.Match(line, pos) is { Success: true } stamp)
            {
                if (lines.Count >= 4096) throw new InvalidDataException("Too many lyric timestamps.");
                lines.Add(new(Time(stamp), ""));
                pos += stamp.Length;
            }
            if (pos == 0) continue;
            var words = line[pos..].Trim();
            if (words.Length > 1024 || words.Any(char.IsControl)) throw new InvalidDataException("Invalid lyric line.");
            for (int i = start; i < lines.Count; i++) lines[i] = lines[i] with { Text = words };
        }
        if (lines.All(l => l.Text.Length == 0))
            throw new InvalidDataException("Choose a UTF-8 LRC file with timed lyrics like [00:12.34] Words.");
        // Positive LRC offsets show lyrics earlier. Combine simultaneous
        // translations in file order and keep blank instrumental cues.
        return lines.GroupBy(l => Math.Max(0, l.Milliseconds - offset)).OrderBy(g => g.Key)
            .Select(g => new LyricLine(g.Key, string.Join(Separator, g.Select(l => l.Text).Where(t => t.Length > 0))))
            .ToArray();
    }

    internal static int Current(LyricLine[] lines, double seconds)
    {
        int low = 0, high = lines.Length;
        while (low < high)
        {
            int mid = (low + high) / 2;
            if (lines[mid].Milliseconds / 1000d <= seconds) low = mid + 1;
            else high = mid;
        }
        return low - 1;
    }
}

// Keep a private copy of each imported LRC. Never store source paths or
// signed stream links. A linked download shares its catalog song's lyrics.
internal sealed class LyricStore(string folder)
{
    private static long generation;
    internal static long Revision => Interlocked.Read(ref generation);

    internal static string Key(JsonObject song, string? direct = null)
    {
        if (song["stationId"] != null || song["kind"]?.ToString() == "music-video") return "";
        string id = (song["trackId"] ?? song["id"])?.ToString() ?? "";
        string source = direct ?? song["url"]?.ToString() ?? "";
        return id != "" ? "catalog/" + id : source == "" ? "" : "source/" + source;
    }

    internal static string Fingerprint(string key) => Convert.ToHexStringLower(SHA256.HashData(Encoding.UTF8.GetBytes(key)));

    private string FileFor(string key)
    {
        if (key == "" || new DirectoryInfo(folder).LinkTarget != null) throw new InvalidDataException("Invalid lyric location.");
        string path = Path.Combine(folder, Fingerprint(key) + ".lrc");
        if (new FileInfo(path).LinkTarget != null) throw new InvalidDataException("Invalid lyric location.");
        return path;
    }

    internal const int MaxBytes = 256 * 1024;

    internal static string ReadText(Stream input)
    {
        var bytes = new byte[MaxBytes + 1];
        int count = input.ReadAtLeast(bytes, bytes.Length, throwOnEndOfStream: false);
        if (count > MaxBytes) throw new InvalidDataException("Choose a lyric file up to 256 KiB.");
        try { return new UTF8Encoding(false, true).GetString(bytes, 0, count); }
        catch (DecoderFallbackException) { throw new InvalidDataException("Save your lyrics as UTF-8 and try again."); }
    }

    internal LyricLine[] Load(string key)
    {
        var path = FileFor(key);
        if (!File.Exists(path)) return [];
        using var file = File.OpenRead(path);
        return LyricLine.Parse(ReadText(file));
    }

    internal LyricLine[] Import(string key, Stream source, bool replace = false)
    {
        var text = ReadText(source);
        var lines = LyricLine.Parse(text);
        var bytes = Encoding.UTF8.GetBytes(text);
        var path = FileFor(key);
        if (OperatingSystem.IsLinux())
            Directory.CreateDirectory(folder, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
        else Directory.CreateDirectory(folder);
        string temp = path + "." + Guid.NewGuid().ToString("N");
        try
        {
            var options = new FileStreamOptions { Mode = FileMode.CreateNew, Access = FileAccess.Write };
            if (OperatingSystem.IsLinux()) options.UnixCreateMode = UnixFileMode.UserRead | UnixFileMode.UserWrite;
            using (var output = new FileStream(temp, options)) output.Write(bytes);
            File.Move(temp, path, overwrite: replace);
            Interlocked.Increment(ref generation);
        }
        finally { File.Delete(temp); }
        return lines;
    }

    internal void Clear(string key)
    {
        File.Delete(FileFor(key));
        Interlocked.Increment(ref generation);
    }
}

// Freeze only the fields shown in the confirmation. Neither a track object
// nor a URL, sign-in session or local filename enters the lookup client.
internal sealed record LyricQuery(string Title, string Artist, string Album, int Seconds)
{
    internal static LyricQuery? Catalog(JsonObject song, double duration)
    {
        string Field(string key) => song[key] is JsonValue v && v.TryGetValue<string>(out var s) ? s.Trim() : "";
        if (!FavoriteSongs.Eligible(song) || !Field("url").StartsWith("https://music.apple.com/", StringComparison.OrdinalIgnoreCase) ||
            song["pendingMetadata"] != null || song["trackId"] != null) return null;
        string title = Field("title"), artist = Field("artist"), album = Field("album");
        if (title == "" || artist == "" || new[] { title, artist, album }.Any(s =>
            s.Length > 512 || s.Any(char.IsControl) || s.Contains("://") || s.Contains('\\') ||
            s.StartsWith('/') || s.StartsWith("~/", StringComparison.Ordinal) || s.StartsWith("file:", StringComparison.OrdinalIgnoreCase)))
            return null;
        return new(title, artist, album, duration is >= 1 and <= 3600 ? (int)Math.Round(duration) : 0);
    }

    internal Uri Endpoint => new("https://lrclib.net/api/get?track_name=" + Uri.EscapeDataString(Title) +
        "&artist_name=" + Uri.EscapeDataString(Artist) + (Album == "" ? "" : "&album_name=" + Uri.EscapeDataString(Album)) +
        (Seconds == 0 ? "" : "&duration=" + Seconds.ToString(CultureInfo.InvariantCulture)));

    internal string? SyncedLyrics(JsonElement item)
    {
        bool Matches(string key, string value) => item.TryGetProperty(key, out var field) && field.ValueKind == JsonValueKind.String &&
            string.Equals(field.GetString()!.Trim().Normalize(), value.Normalize(), StringComparison.OrdinalIgnoreCase);
        if (item.ValueKind != JsonValueKind.Object || !Matches("trackName", Title) || !Matches("artistName", Artist) ||
            Album != "" && !Matches("albumName", Album) || Seconds > 0 && (!item.TryGetProperty("duration", out var duration) ||
            duration.ValueKind != JsonValueKind.Number || !duration.TryGetDouble(out var d) || Math.Abs(d - Seconds) > 2) ||
            item.TryGetProperty("instrumental", out var instrumental) && instrumental.ValueKind != JsonValueKind.False ||
            !item.TryGetProperty("syncedLyrics", out var lyrics) || lyrics.ValueKind != JsonValueKind.String) return null;
        return lyrics.GetString();
    }
}

// https://lrclib.net/docs#get-lyrics-with-a-tracks-signature
internal sealed class LyricLookup(HttpClient client)
{
    internal static readonly LyricLookup Shared = new(new HttpClient(new SocketsHttpHandler
    {
        AllowAutoRedirect = false, UseCookies = false, AutomaticDecompression = DecompressionMethods.All
    }));
    private readonly SemaphoreSlim gate = new(1);
    private DateTimeOffset next;

    internal async Task<string?> Find(LyricQuery query, CancellationToken token)
    {
        await gate.WaitAsync(token).ConfigureAwait(false);
        try
        {
            if (DateTimeOffset.UtcNow < next) throw new InvalidDataException("Please wait before searching LRCLIB again.");
            using var timeout = CancellationTokenSource.CreateLinkedTokenSource(token);
            timeout.CancelAfter(TimeSpan.FromSeconds(10));
            var ct = timeout.Token;
            using var request = new HttpRequestMessage(HttpMethod.Get, query.Endpoint);
            var version = typeof(LyricLookup).Assembly.GetName().Version;
            request.Headers.UserAgent.ParseAdd($"PearMusic/{version} (https://github.com/novesce/pear-music)");
            using var response = await client.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, ct).ConfigureAwait(false);
            next = DateTimeOffset.UtcNow.AddMilliseconds(250);
            if (response.StatusCode == HttpStatusCode.NotFound) return null;
            if (response.StatusCode is HttpStatusCode.TooManyRequests or HttpStatusCode.ServiceUnavailable)
            {
                var retry = response.Headers.RetryAfter;
                var delay = retry?.Delta ?? retry?.Date - DateTimeOffset.UtcNow ?? TimeSpan.FromSeconds(30);
                next = DateTimeOffset.UtcNow.AddSeconds(Math.Max(1, delay.TotalSeconds) * (1 + Random.Shared.NextDouble() * .2));
                throw new InvalidDataException("LRCLIB is busy. Wait a moment and try again.");
            }
            if (response.StatusCode != HttpStatusCode.OK ||
                !string.Equals(response.Content.Headers.ContentType?.MediaType, "application/json", StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("LRCLIB couldn’t return lyrics for this song.");
            await response.Content.LoadIntoBufferAsync(1024 * 1024, ct).ConfigureAwait(false);
            using var json = JsonDocument.Parse(await response.Content.ReadAsByteArrayAsync(ct).ConfigureAwait(false),
                new JsonDocumentOptions { AllowDuplicateProperties = false });
            return query.SyncedLyrics(json.RootElement);
        }
        finally { gate.Release(); }
    }
}

internal enum SmartSource { RecentAndFavorites, Recent, Favorites }
internal enum SmartOrder { Latest, MostPlayed, Title }
internal sealed record SmartPlaylist(string Name, string Artist, SmartSource Source, SmartOrder Order, int Minimum, int Limit)
{
    internal bool Valid => Name is { Length: > 0 and <= 60 } && !string.IsNullOrWhiteSpace(Name) &&
        Artist is { Length: <= 120 } && Enum.IsDefined(Source) && Enum.IsDefined(Order) &&
        Minimum is 0 or 1 or 2 or 5 or 10 && Limit is 10 or 25 or 50 or 100 or 250;

    // Never attach play counts to the original catalog objects or retain
    // song lists in preferences. Re-evaluate the rule against each snapshot.
    internal List<JsonObject> Match(IEnumerable<JsonObject> history, IEnumerable<JsonObject> favorites)
    {
        var recent = history.Where(FavoriteSongs.Eligible).DistinctBy(Id).ToDictionary(Id);
        var rows = Source switch
        {
            SmartSource.Recent => recent.Values,
            SmartSource.Favorites => favorites,
            _ => recent.Values.Concat(favorites)
        };
        var matches = rows.Where(FavoriteSongs.Eligible).DistinctBy(Id)
            .Where(s => (s["artist"]?.ToString() ?? "").Contains(Artist.Trim(), StringComparison.OrdinalIgnoreCase))
            .Select(s => (Track: s, Stats: recent.GetValueOrDefault(Id(s))))
            .Where(r => Number(r.Stats, "plays") >= Minimum);
        return (Order switch
        {
            SmartOrder.MostPlayed => matches.OrderByDescending(r => Number(r.Stats, "plays"))
                .ThenByDescending(r => Number(r.Stats, "lastPlayed")),
            SmartOrder.Title => matches.OrderBy(r => r.Track["title"]?.ToString(), StringComparer.CurrentCultureIgnoreCase),
            _ => matches.OrderByDescending(r => Number(r.Stats, "lastPlayed"))
        }).Take(Limit).Select(r => r.Track).ToList();
    }

    private static string Id(JsonObject song) => song["id"]!.ToString();
    private static long Number(JsonObject? song, string name) =>
        long.TryParse(song?[name]?.ToString(), out var n) ? n : 0;
}
