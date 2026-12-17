// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Net.Http.Headers;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

// Reuse the same mappings with either a direct REST connection or the
// signed-in player. A connection never retries requests through the other.
internal sealed partial class AppleApi
{
    private static readonly HttpClient Shared = new(new SocketsHttpHandler
    {
        AllowAutoRedirect = false, UseCookies = false,
        AutomaticDecompression = DecompressionMethods.All,
        ConnectTimeout = TimeSpan.FromSeconds(5), PooledConnectionLifetime = TimeSpan.FromMinutes(5)
    })
    {
        DefaultRequestVersion = HttpVersion.Version20, Timeout = TimeSpan.FromSeconds(15),
        MaxResponseContentBufferSize = 5 * 1024 * 1024
    };
    private readonly HttpClient http = Shared;
    private readonly string developer = "", user = "";
    private readonly Func<HttpMethod, string, string?, CancellationToken, Task<JsonObject>>? player;
    private string? storefront;
    private readonly SemaphoreSlim regionLock = new(1, 1);
    internal bool Expired => !UsesPlayer && AppleCredentials.Expiry(developer) is { } expiry && expiry <= DateTimeOffset.UtcNow;
    internal bool UsesPlayer => player != null;
    internal bool Personal => UsesPlayer || user.Length != 0;
    internal AppleApi(Func<HttpMethod, string, string?, CancellationToken, Task<JsonObject>> send)
    {
        player = send ?? throw new ArgumentNullException(nameof(send));
    }
    internal AppleApi(string developerToken, string userToken) : this(Shared, developerToken, userToken) { }
    internal AppleApi(HttpClient http, string developerToken, string userToken)
    {
        static bool Unsafe(string value) => value.Length > 16384 || value.Any(c => c is < '!' or > '~');
        if (developerToken.Length == 0 || Unsafe(developerToken) || Unsafe(userToken))
            throw new IOException("Enter the Apple developer token without spaces or line breaks.");
        this.http = http;
        developer = developerToken;
        user = userToken;
    }

    private async Task<JsonObject> SendAsync(HttpMethod method, string path, bool personal, CancellationToken token, string? body = null)
    {
        token.ThrowIfCancellationRequested();
        if (!path.StartsWith("/v1/", StringComparison.Ordinal) || path.Contains('\\') || path.Contains('#') ||
            path.Any(char.IsControl) || !Uri.TryCreate("https://api.music.apple.com" + path, UriKind.Absolute, out var uri)
            || uri.Host != "api.music.apple.com" || !uri.AbsolutePath.StartsWith("/v1/", StringComparison.Ordinal))
            throw new ArgumentException("Invalid music API route.");
        if (personal && !Personal) throw new IOException("A Music User Token is required for this request.");
        try
        {
            if (player != null)
            {
                // The player owns authorization. Discard late results if the
                // user signed out or switched connections during the call.
                var result = await player(method, path, body, token).WaitAsync(token);
                token.ThrowIfCancellationRequested();
                return CheckedResponse(result);
            }
            using var request = new HttpRequestMessage(method, uri) { Version = http.DefaultRequestVersion };
            request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", developer);
            if (personal) request.Headers.Add("Music-User-Token", user);
            request.Headers.Accept.ParseAdd("application/json");
            if (body != null) request.Content = new StringContent(body, System.Text.Encoding.UTF8, "application/json");
            using var response = await http.SendAsync(request, token).ConfigureAwait(false);
            if (!response.IsSuccessStatusCode)
                throw new IOException(response.StatusCode switch
                {
                    HttpStatusCode.Unauthorized => "Apple rejected authorization. Check the developer token and its expiry.",
                    HttpStatusCode.Forbidden => personal ? "Check the Music User Token and its authorization for this app." :
                        "Apple denied access. Check your MusicKit developer token.",
                    HttpStatusCode.TooManyRequests => "Apple's request limit was reached. Try again later.",
                    _ => $"Apple Music API returned HTTP {(int)response.StatusCode}. Try again later."
                });
            if (response.StatusCode is HttpStatusCode.NoContent or HttpStatusCode.Accepted &&
                response.Content.Headers.ContentLength is 0 or null) return new();
            var bytes = await response.Content.ReadAsByteArrayAsync(token).ConfigureAwait(false);
            if (bytes.Length == 0 && method != HttpMethod.Get) return new();
            var options = new JsonDocumentOptions { AllowDuplicateProperties = false, MaxDepth = 48 };
            return CheckedResponse(JsonNode.Parse(bytes, documentOptions: options) as JsonObject);
        }
        catch (OperationCanceledException) when (!token.IsCancellationRequested)
        { throw new IOException("Apple Music API timed out. Try again."); }
        catch (HttpRequestException) { throw new IOException("Could not reach Apple Music. Check your network."); }
        catch (JsonException) { throw new IOException("Apple returned an invalid music response."); }
    }

    private static JsonObject CheckedResponse(JsonObject? result) =>
        result != null && result["errors"] is null or JsonArray { Count: 0 } ? result : throw new JsonException();

    private static bool MarketCode(string value) => value.Length == 2 && value.All(char.IsAsciiLetterLower);
    private async Task<string> Storefront(CancellationToken token)
    {
        // The player runs on the desktop synchronization context.
        await regionLock.WaitAsync(token).ConfigureAwait(UsesPlayer);
        try
        {
            if (storefront != null) return storefront;
            var response = await SendAsync(HttpMethod.Get, "/v1/me/storefront", true, token).ConfigureAwait(UsesPlayer);
            if (response["data"] is not JsonArray { Count: 1 } data || data[0] is not JsonObject item ||
                !MarketCode(CollectionString(item["id"]))) throw new IOException("Apple couldn't verify your subscription region.");
            return storefront = CollectionString(item["id"]);
        }
        finally { regionLock.Release(); }
    }

    internal async Task ValidateAsync(string market, CancellationToken token)
    {
        if (!MarketCode(market)) throw new IOException("Select a valid catalog region.");
        if (Personal) { await Storefront(token); return; }
        var result = await SendAsync(HttpMethod.Get, "/v1/storefronts/" + market, false, token);
        if (result["data"] is not JsonArray { Count: 1 } data || data[0] is not JsonObject item ||
            CollectionString(item["id"]) != market) throw new IOException("Apple couldn't verify this catalog region.");
    }

    internal async Task<JsonArray> CatalogAsync(string market, string query, bool videos, CancellationToken token)
    {
        if (!MarketCode(market) || query.Length > 512 || (videos && query.Length == 0))
            throw new ArgumentException("Choose a catalog region and valid search.");
        var type = videos ? "music-videos" : "songs";
        var route = query.Length == 0 ? "charts?types=songs&chart=most-played&limit=50" :
            $"search?types={type}&limit=25&term={Uri.EscapeDataString(query)}";
        var data = await SendAsync(HttpMethod.Get, $"/v1/catalog/{market}/" + route, false, token);
        if (data["results"] is not JsonObject results) throw new IOException("Apple did not return catalog data.");
        if (query.Length != 0 && results[type] == null) return new();
        JsonObject? page = query.Length == 0 ?
            (results[type] is JsonArray { Count: > 0 } charts ? charts[0] as JsonObject : null) : results[type] as JsonObject;
        if (page?["data"] is not JsonArray items) throw new IOException("Apple returned an incomplete catalog.");
        var tracks = new JsonArray();
        foreach (var item in items.Take(50).OfType<JsonObject>())
        {
            if (CollectionString(item["type"]) != type) continue;
            if (!videos)
            {
                if (MapCatalogSong(item, market) is { } song) tracks.Add(song);
                continue;
            }
            var id = CollectionString(item["id"]);
            var a = item["attributes"] as JsonObject;
            if (!IsSongNumber(id) || CollectionCard(a, null) is not { } video) continue;
            video["kind"] = "music-video"; video["id"] = id;
            video["url"] = $"https://music.apple.com/{market}/music-video/{id}";
            video["duration"] = a?["durationInMillis"] is JsonValue ms && ms.TryGetValue<long>(out long n) ? Math.Max(0, n / 1000) : 0L;
            video["explicit"] = CollectionString(a?["contentRating"]) == "explicit";
            tracks.Add(video);
        }
        if (query.Length == 0 && tracks.Count == 0) throw new IOException("Apple didn't return a chart for this region.");
        return tracks;
    }
}
