// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Text;
using System.Text.Json.Nodes;
using PearMusic;

internal static class AppleApiCollectionsTests
{
    private sealed class Handler : HttpMessageHandler
    {
        internal readonly List<(string Method, string Path, bool Personal)> Requests = [];
        internal readonly Queue<string> Pages = new();
        internal Action? OnRequest;

        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            var uri = request.RequestUri!;
            var path = Uri.UnescapeDataString(uri.PathAndQuery);
            Requests.Add((request.Method.Method, path, request.Headers.Contains("Music-User-Token")));
            OnRequest?.Invoke();
            if (uri.GetLeftPart(UriPartial.Authority) != "https://api.music.apple.com") throw new IOException("Wrong origin");
            var page = uri.AbsolutePath == "/v1/me/storefront" ? """{"data":[{"id":"th"}]}""" : Pages.Dequeue();
            return Task.FromResult(page == "" ? new HttpResponseMessage(HttpStatusCode.Accepted) :
                new HttpResponseMessage(HttpStatusCode.OK) { Content = new StringContent(page, Encoding.UTF8, "application/json") });
        }
    }

    private static void Check(bool condition, string message)
    {
        if (!condition) throw new Exception("Apple Music collections: " + message);
    }

    internal static async Task Run()
    {
        var handler = new Handler();
        using var http = new HttpClient(handler);
        var api = new AppleApi(http, "test-developer", "test-user");
        Task<JsonObject> Page(string category = "songs", string id = "", bool favorites = false, int offset = 0) =>
            api.Library(offset, favorites, category, id, default);

        foreach (var (category, id) in new[] { ("songs", "1"), ("albums", "p.foo"), ("playlists", "p.x/../songs"),
            ("artists", "r.a%2Fb"), ("catalog-artists", ""), ("catalog-albums", "00"), ("catalog-playlists", "pl.a?b"),
            ("../library", ""), ("stations", "ra.123") })
            Check((await Page(category, id))["error"] != null, "invalid selector");
        await Page("stations", offset: 1);
        await Page("albums", "l.123", true);
        await Page(offset: -1);
        foreach (var ids in new string[][] { [], ["0"], ["01"], ["1","2"], ["1&ids[songs]=2"], ["i.123"] })
            await api.FavoriteFlags(ids, true, default);
        api.CatalogMarket = "../";
        await Page("stations");
        await Page("catalog-albums", "12");
        Check(handler.Requests.Count == 0, "reject unsafe requests before any account access");

        api.CatalogMarket = "jp";
        handler.Pages.Enqueue("""
            {"data":[{"type":"music-videos"}],"next":"https://invalid.example/other?offset=21&extra=private"}
            """);
        handler.Pages.Enqueue("""
            {"data":[{"type":"songs","id":"345","attributes":{"name":" Track ","artistName":"Singer",
              "albumName":"Album","durationInMillis":204999,"url":"https://music.apple.com/jp/album/a/123?i=345&extra=private",
              "artwork":{"url":"https://is1.mzstatic.com/art/{w}x{h}.jpg?private=1"}}}],"next":"?offset=44"}
            """);
        handler.OnRequest = () => api.CatalogMarket = "us";
        var result = await Page("catalog-playlists", "pl.list");
        handler.OnRequest = null;
        var track = result["songs"]?[0];
        Check((int?)result["nextOffset"] == 44 && (string?)track?["title"] == "Track" &&
            (int?)track?["duration"] == 204 && (string?)track?["albumId"] == "123" &&
            (string?)track?["url"] == "https://music.apple.com/jp/album/a/123?i=345" &&
            (string?)track?["artwork"] == "https://is1.mzstatic.com/art/320x320.jpg", "display projection");
        Check(handler.Requests.Count == 2 && handler.Requests.All(r => !r.Personal &&
            r.Path.StartsWith("/v1/catalog/jp/playlists/pl.list/tracks?") && !r.Path.Contains("private")) &&
            handler.Requests[1].Path.Contains("offset=21"), "pin market and rebuild next request");

        var guest = new AppleApi(http, "test-developer", "") { CatalogMarket = "gb" };
        handler.Pages.Enqueue("""
            {"data":[{"type":"stations","id":"ra.123","attributes":{"name":"Live","url":"https://wrong.example/"}},
                     {"type":"stations","id":"ra.345","attributes":{"name":"Other","isLive":false}}]}
            """);
        var stations = await guest.Library(0, false, "stations", "", default);
        Check(stations["songs"] is JsonArray { Count: 1 } &&
            (string?)stations["songs"]?[0]?["url"] == "https://music.apple.com/gb/station/ra.123" &&
            handler.Requests[^1] == ("GET", "/v1/catalog/gb/stations?filter[featured]=apple-music-live-radio", false),
            "public live radio");

        handler.Requests.Clear();
        handler.Pages.Enqueue("""
            {"data":[{"id":"p.edit","attributes":{"name":"Favorite Songs","canEdit":true}},
                {"id":"p.bad/../","attributes":{"name":"Favorite Songs","canEdit":false}}],"next":"?offset=92"}
            """);
        handler.Pages.Enqueue("""{"data":[{"id":"p.auto","attributes":{"name":"เพลงโปรด","canEdit":false}}]}""");
        handler.Pages.Enqueue("""
            {"data":[{"id":"i.library","type":"library-songs","attributes":{"name":"Library","playParams":{"catalogId":42}}},
                     {"id":"i.upload","attributes":{"name":"Upload"}}]}
            """);
        var favorites = await Page(favorites: true);
        Check(handler.Requests.All(r => r.Personal) && handler.Requests[1].Path.Contains("offset=92") &&
            handler.Requests[2].Path.StartsWith("/v1/me/library/playlists/p.auto/tracks?") &&
            (string?)favorites["songs"]?[0]?["url"] == "https://music.apple.com/th/song/42" &&
            (string?)favorites["songs"]?[1]?["url"] == "", "system playlist, account region and unmatched uploads");

        handler.Pages.Enqueue("""{"data":[]}""");
        handler.Pages.Enqueue("""{"data":[{"attributes":{"name":"Unknown"}}],"next":"?offset=3"}""");
        handler.Pages.Enqueue("""
            {"data":[{"id":"i.f","relationships":{"catalog":{"data":[{"id":"7","attributes":{"inFavorites":true,
              "name":"Favorite","artwork":{"url":"https://notmzstatic.com/image.png"}}}]}}}]}
            """);
        var fallback = await Page(favorites: true);
        Check(fallback["songs"] is JsonArray { Count: 1 } && fallback["warning"] != null &&
            (string?)fallback["songs"]?[0]?["id"] == "7" && (string?)fallback["songs"]?[0]?["artwork"] == "",
            "sparse favorites pages and omitted statuses");
        handler.Pages.Enqueue("""{"data":[{"type":"albums","id":"456","attributes":{"name":"Album"}}]}""");
        var albums = await Page("catalog-artists", "123");
        Check((string?)albums["songs"]?[0]?["id"] == "456" &&
            handler.Requests[^1].Path.StartsWith("/v1/catalog/us/artists/123/albums?"), "artist albums");
        foreach (var offset in new[] { "0", "-3", "4&offset=8", "5&%6fffset=7", "1.0", "99999999999" })
        {
            int before = handler.Requests.Count;
            handler.Pages.Enqueue("""{"data":[],"next":"?offset=""" + offset + "\"}");
            Check((await Page())["error"] != null && handler.Requests.Count == before + 1, "reject invalid cursors");
        }
        handler.Pages.Enqueue("""{"errors":[{"detail":"private"}],"data":[]}""");
        var failed = await Page();
        Check(failed["error"] != null && !failed.ToString().Contains("private"), "errors omit response details");

        handler.Requests.Clear();
        const string off = """{"data":[{"type":"songs","id":"42","attributes":{"inFavorites":false}}]}""";
        const string on = """{"data":[{"type":"songs","id":"42","attributes":{"inFavorites":true}}]}""";
        handler.Pages.Enqueue(on);
        Check((await api.FavoriteFlags(["42", "7"], null, default)).Count == 1, "missing status stays unknown");
        handler.Pages.Enqueue(on);
        Check((await api.FavoriteFlags(["42"], true, default))["42"], "already favorite");
        handler.Pages.Enqueue("""{"data":[]}""");
        Check((await api.FavoriteFlags(["42"], false, default)).Count == 0, "no blind write");
        handler.Pages.Enqueue(off);
        handler.Pages.Enqueue("");
        handler.Pages.Enqueue(off);
        handler.Pages.Enqueue(on);
        Check((await api.FavoriteFlags(["42"], true, default))["42"], "read back delayed acceptance");
        handler.Pages.Enqueue(on);
        handler.Pages.Enqueue("");
        handler.Pages.Enqueue(off);
        Check(!(await api.FavoriteFlags(["42"], false, default))["42"], "confirm removal");
        using var stop = new CancellationTokenSource();
        handler.Pages.Enqueue(off);
        handler.OnRequest = () => { if (handler.Requests[^1].Path.Contains("/songs?")) stop.Cancel(); };
        try { await api.FavoriteFlags(["42"], true, stop.Token); throw new Exception("Cancellation lost"); }
        catch (OperationCanceledException) when (stop.IsCancellationRequested) { }
        var writes = handler.Requests.Where(r => r.Method != "GET").ToArray();
        Check(writes.Length == 2 && writes[0].Method == "POST" && writes[1].Method == "DELETE" &&
            writes.All(r => r.Path == "/v1/me/favorites?ids[songs]=42") && handler.Requests.All(r => r.Personal),
            "explicit single-song writes only, no repeats or post-cancellation writes");
    }
}
