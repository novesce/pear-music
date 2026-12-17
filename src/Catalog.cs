// SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;
using System.Net;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

// Public metadata only. Prefer Apple Music REST when configured.
internal sealed class Catalog
{
    private const int MaxBytes = 3 * 1024 * 1024;
    private const string BadResponse = "Apple returned an unfamiliar catalog response.";
    private static readonly HttpClient SharedClient = CreateClient();
    private readonly HttpClient client;
    private readonly string cacheDir;
    private readonly TimeProvider clock;
    private readonly Queue<DateTimeOffset> searches = new();
    private readonly Dictionary<string, DateTimeOffset> retryAfter = new();
    private readonly List<(string Key, long Saved, string Payload)> recent = new(16);

    private readonly AppleApi? api;
    public Catalog(AppleApi? api = null) : this(SharedClient, CacheDirectory()) => this.api = api;

    internal static string CacheDirectory()
    {
        string? root = Environment.GetEnvironmentVariable("XDG_CACHE_HOME");
        if (string.IsNullOrEmpty(root) || !Path.IsPathFullyQualified(root))
            root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".cache");
        return Path.Combine(root, "pear-music");
    }

    internal Catalog(HttpClient client, string cacheDir, TimeProvider? clock = null, AppleApi? api = null)
    {
        this.api = api;
        this.client = client;
        this.cacheDir = cacheDir;
        this.clock = clock ?? TimeProvider.System;
    }

    private static HttpClient CreateClient()
    {
        var http = new HttpClient(new SocketsHttpHandler
        {
            AutomaticDecompression = DecompressionMethods.All,
            UseCookies = false,
            MaxAutomaticRedirections = 3,
            ConnectTimeout = TimeSpan.FromMilliseconds(4500),
            PooledConnectionLifetime = TimeSpan.FromMinutes(5)
        })
        {
            MaxResponseContentBufferSize = MaxBytes,
            Timeout = TimeSpan.FromSeconds(12)
        };
        http.DefaultRequestHeaders.UserAgent.ParseAdd("PearMusic/1.0 (Linux; Apple Music desktop client)");
        return http;
    }

    public async Task<string> Fetch(JsonObject args, CancellationToken token, Action<string>? showSaved = null)
    {
        token.ThrowIfCancellationRequested();
        string market = Field(args, "market");
        string query = Field(args, "query").Trim();
        if (market.Length != 2 || !market.All(char.IsAsciiLetterLower) || Encoding.UTF8.GetByteCount(query) > 512)
            throw new ArgumentException("Choose a storefront and enter a shorter search.");

        bool search = query.Length > 0;
        bool videos = args["videos"] is JsonValue option && option.TryGetValue<bool>(out var enabled) && enabled;
        if (videos && !search) throw new ArgumentException("Enter an artist or title to find music videos.");
        string entity = videos ? "musicVideo" : "song";
        var url = new Uri(search
            ? $"https://itunes.apple.com/search?media=music&entity={entity}&country={market}&limit=50&term={Uri.EscapeDataString(query)}"
            : $"https://rss.marketingtools.apple.com/api/v2/{market}/music/most-played/50/songs.json");
        bool refresh = args["refresh"] is JsonValue flag && flag.TryGetValue<bool>(out var value) && value;
        if (search && !refresh && FindSearch(url.AbsoluteUri) is { } hit) return hit;
        string file = Path.Combine(cacheDir, $"top-{market}.json");
        JsonArray? cached = null;
        bool shown = false;
        if (!search)
        {
            var (tracks, fresh) = await ReadCache(file, token);
            token.ThrowIfCancellationRequested();
            if (tracks != null && !refresh)
            {
                if (fresh && api == null) return JsonSerializer.Serialize(new { tracks, cached = true });
                // Let Discover paint while the existing network request runs.
                // Retain the parsed tracks for comparison and offline fallback.
                if (showSaved != null)
                {
                    showSaved(JsonSerializer.Serialize(new { tracks, cached = true, refreshing = true }));
                    shown = true;
                }
            }
            cached = tracks;
        }

        try
        {
            token.ThrowIfCancellationRequested();
            if (api != null)
            {
                try
                {
                    var items = await api.CatalogAsync(market, query, videos, token);
                    token.ThrowIfCancellationRequested();
                    if (!search)
                    {
                        // Cache only public display fields. The RSS parser
                        // revalidates artwork and song URLs during offline use.
                        var feed = new { results = items.OfType<JsonObject>().Select(item => new
                        {
                            id = item["id"], name = item["title"], artistName = item["artist"], url = item["url"],
                            collectionName = item["album"], artworkUrl100 = item["artwork"],
                            contentAdvisoryRating = (bool?)item["explicit"] == true ? "Explicit" : "",
                            trackTimeMillis = ((int?)item["duration"] ?? 0) * 1000L
                        }) };
                        await SaveCache(file, JsonSerializer.SerializeToUtf8Bytes(new { feed }), token);
                    }
                    var direct = JsonSerializer.Serialize(new { tracks = items, unchanged = shown && JsonNode.DeepEquals(items, cached) });
                    if (search) RememberSearch(url.AbsoluteUri, direct);
                    return direct;
                }
                catch (IOException)
                {
                    // An expired credential shouldn't disable public search.
                    // Only the public query reaches the unauthenticated client.
                    token.ThrowIfCancellationRequested();
                }
            }
            CheckLimit(url, search);
            using var response = await client.GetAsync(url, token);
            if (response.StatusCode == HttpStatusCode.TooManyRequests ||
                (response.StatusCode == HttpStatusCode.ServiceUnavailable && response.Headers.RetryAfter != null))
            {
                var retry = response.Headers.RetryAfter;
                var until = retry?.Date ?? DateTimeOffset.UtcNow + (retry?.Delta ?? TimeSpan.FromMinutes(1));
                lock (retryAfter) retryAfter[url.Host] = until;
                throw WaitMessage(until);
            }
            if (response.StatusCode != HttpStatusCode.OK)
                throw new HttpRequestException($"Apple catalog returned HTTP {(int)response.StatusCode}. Please retry later.",
                    null, response.StatusCode);
            byte[] body = await response.Content.ReadAsByteArrayAsync(token);
            var tracks = Parse(body, search, videos);
            token.ThrowIfCancellationRequested();
            if (!search)
            {
                await SaveCache(file, body, token);
                if (shown && JsonNode.DeepEquals(tracks, cached))
                    return JsonSerializer.Serialize(new { tracks, unchanged = true });
            }
            string payload = JsonSerializer.Serialize(new { tracks });
            if (search) RememberSearch(url.AbsoluteUri, payload);
            return payload;
        }
        catch (Exception e) when (e is HttpRequestException or OperationCanceledException or InvalidDataException or IOException)
        {
            token.ThrowIfCancellationRequested();
            if (cached != null)
                return JsonSerializer.Serialize(new { tracks = cached, stale = true, unchanged = shown });
            if (e is OperationCanceledException)
                throw new TimeoutException("Apple catalog timed out. Please try again.", e);
            if (e is HttpRequestException { StatusCode: null })
                throw new HttpRequestException("Could not reach Apple. Check your connection and try again.", e);
            throw;
        }
    }

    // Back/forward and switching between songs and videos frequently revisit
    // a query. Match the exact request, including storefront and media type.
    // Reuse successful responses from the last two minutes in memory only.
    private string? FindSearch(string key)
    {
        lock (recent)
        {
            foreach (var result in recent)
                if (result.Key == key && clock.GetElapsedTime(result.Saved) < TimeSpan.FromMinutes(2))
                    return result.Payload;
            return null;
        }
    }

    private void RememberSearch(string key, string payload)
    {
        lock (recent)
        {
            recent.RemoveAll(item => item.Key == key || clock.GetElapsedTime(item.Saved) >= TimeSpan.FromMinutes(2));
            if (payload.Length > 128 * 1024) return;
            if (recent.Count >= 16) recent.RemoveAt(0);
            recent.Add((key, clock.GetTimestamp(), payload));
        }
    }

    // Apple's Search API allows roughly 20 calls per minute. Keep only timestamps.
    private void CheckLimit(Uri url, bool search)
    {
        lock (retryAfter)
        {
            var now = DateTimeOffset.UtcNow;
            if (retryAfter.TryGetValue(url.Host, out var until) && until > now)
                throw WaitMessage(until);
            if (!search) return;
            while (searches.TryPeek(out var first) && first <= now.AddMinutes(-1)) searches.Dequeue();
            if (searches.Count >= 20) throw WaitMessage(searches.Peek().AddMinutes(1));
            searches.Enqueue(now);
        }
    }

    private static HttpRequestException WaitMessage(DateTimeOffset until)
    {
        double seconds = Math.Max(1, Math.Ceiling((until - DateTimeOffset.UtcNow).TotalSeconds));
        return new HttpRequestException($"Apple catalog is busy. Try again in {seconds} seconds.",
            null, HttpStatusCode.TooManyRequests);
    }

    private async Task<(JsonArray? Tracks, bool Fresh)> ReadCache(string file, CancellationToken token)
    {
        try
        {
            var info = new FileInfo(file);
            if (info.Exists && info.Length is > 0 and <= MaxBytes)
            {
                var age = DateTime.UtcNow - info.LastWriteTimeUtc;
                var tracks = Parse(await File.ReadAllBytesAsync(file, token), false);
                return (tracks, age >= TimeSpan.Zero && age < TimeSpan.FromHours(2));
            }
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidDataException) { }
        return (null, false);
    }

    // Cache raw charts so the same URL and metadata checks run on every read.
    private async Task SaveCache(string file, byte[] body, CancellationToken token)
    {
        string temp = file + "." + Path.GetRandomFileName();
        try
        {
            if (OperatingSystem.IsLinux())
                Directory.CreateDirectory(cacheDir, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
            else
                Directory.CreateDirectory(cacheDir);
            await File.WriteAllBytesAsync(temp, body, token);
            if (OperatingSystem.IsLinux()) File.SetUnixFileMode(temp, UnixFileMode.UserRead | UnixFileMode.UserWrite);
            File.Move(temp, file, true);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        finally
        {
            try { File.Delete(temp); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        }
    }

    private static string Field(JsonObject obj, string key) =>
        obj[key] is JsonValue v && v.TryGetValue<string>(out var text) ? text : "";

    private static long Number(JsonObject obj, string key) =>
        obj[key] is JsonValue v && v.TryGetValue<long>(out var number) ? number : 0;

    private static bool Allowed(string url, bool image)
    {
        if (!Uri.TryCreate(url, UriKind.Absolute, out var uri) || uri.Scheme != Uri.UriSchemeHttps ||
            uri.UserInfo.Length != 0 || !uri.IsDefaultPort || !url.StartsWith($"https://{uri.Host}/", StringComparison.OrdinalIgnoreCase))
            return false;
        return image ? uri.Host.EndsWith(".mzstatic.com", StringComparison.OrdinalIgnoreCase) : uri.Host == "music.apple.com";
    }

    private static JsonArray Parse(byte[] body, bool search, bool videos = false)
    {
        if (body.Length > MaxBytes) throw new InvalidDataException(BadResponse);
        try
        {
            var options = new JsonDocumentOptions { AllowDuplicateProperties = false };
            var source = JsonNode.Parse(body, documentOptions: options) as JsonObject;
            if (!search) source = source?["feed"] as JsonObject;
            if (source?["results"] is not JsonArray items) throw new InvalidDataException(BadResponse);
            var tracks = new JsonArray();
            foreach (var song in items.Take(100).OfType<JsonObject>())
            {
                string title = Field(song, search ? "trackName" : "name");
                string url = Field(song, search ? "trackViewUrl" : "url");
                string art = Field(song, "artworkUrl100");
                string id = search ? Number(song, "trackId").ToString(CultureInfo.InvariantCulture) : Field(song, "id");
                if (string.IsNullOrWhiteSpace(title) || !Allowed(url, false) ||
                    id.Length is 0 or > 24 || id[0] == '0' || !id.All(char.IsAsciiDigit)) continue;
                if (videos)
                {
                    if (Field(song, "kind") != "music-video" || CatalogLink.Parse(url, out var videoId) != CatalogTarget.Video ||
                        videoId != id) continue;
                    url = new Uri(url).GetLeftPart(UriPartial.Path);
                }
                else if (Field(song, "kind") == "music-video") continue;
                var track = new JsonObject
                {
                    ["id"] = id,
                    ["title"] = title,
                    ["artist"] = Field(song, "artistName"),
                    ["album"] = Field(song, "collectionName"),
                    ["artwork"] = Allowed(art, true) ? art : "",
                    ["url"] = url,
                    ["duration"] = Math.Max(0, Number(song, "trackTimeMillis") / 1000),
                    ["explicit"] = Field(song, "trackExplicitness") == "explicit" ||
                                   Field(song, "contentAdvisoryRating") == "Explicit"
                };
                if (videos) track["kind"] = "music-video";
                tracks.Add(track);
            }
            if (!search && tracks.Count == 0) throw new InvalidDataException(BadResponse);
            return tracks;
        }
        catch (Exception e) when (e is JsonException or InvalidOperationException)
        {
            throw new InvalidDataException(BadResponse, e);
        }
    }
}
