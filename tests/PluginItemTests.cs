// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Text.Json.Nodes;
using PearMusic;

internal static class PluginItemTests
{
    private static void Check(bool ok, string detail)
    {
        if (!ok) throw new Exception("Plugin catalog check failed: " + detail);
    }

    private static JsonObject Reply(string type = "songs")
    {
        var page = JsonNode.Parse("""
            {"data":[{"id":"123","attributes":{
                "name":"  月  ","artistName":"Singer","albumName":"Sky","durationInMillis":124501,
                "upc":"012345678905","isrc":"USAB12300001","url":"https://music.apple.com/th/song/123?token=secret",
                "inFavorites":true,"playParams":{"id":"private"},"artwork":{"url":"private"}},
                "relationships":{"library":{"data":[{"id":"secret"}]}},"href":"private"}],"meta":{"account":"secret"}}
            """)!.AsObject();
        page["data"]![0]!["type"] = type;
        return page;
    }

    private sealed class Catalog : HttpMessageHandler
    {
        internal readonly List<string> Paths = [];
        internal Action? OnRequest { get; set; }
        internal JsonObject Result = Reply();
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            var uri = request.RequestUri!;
            string path = uri.PathAndQuery;
            Paths.Add(path);
            bool personal = path == "/v1/me/storefront";
            Check(uri.GetLeftPart(UriPartial.Authority) == "https://api.music.apple.com" &&
                request.Method == HttpMethod.Get && request.Content == null &&
                request.Headers.Authorization?.Parameter == "dev" && request.Headers.Contains("Music-User-Token") == personal,
                "method, host and user token scope");
            OnRequest?.Invoke();
            return Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK)
            {
                Content = new StringContent(personal ? """{"data":[{"id":"th"}]}""" : Result.ToJsonString())
            });
        }
    }

    internal static async Task Run()
    {
        var catalog = new Catalog();
        using var http = new HttpClient(catalog);
        var personal = new AppleApi(http, "dev", "user") { CatalogMarket = "jp" };
        var guest = new AppleApi(http, "dev", "") { CatalogMarket = "jp" };
        foreach (var (type, id) in new[] { ("songs", ""), ("songs", "0"), ("artists", "03"),
            ("albums", "1?include=tracks"), ("artists", "1/related"), ("albums", "1,2"),
            ("songs", "123456789012345678901"), ("songs", "١٢٣"), ("library-songs", "123"),
            ("playlists", "123"), ("songs/../artists", "123"), ("songs", "i.abc") })
        {
            try { await personal.PluginItem(type, id, default); throw new Exception("Invalid route accepted."); }
            catch (ArgumentException) { }
        }
        Check(catalog.Paths.Count == 0, "invalid plugin input reached a storefront");
        var expected = JsonNode.Parse("""
            {"type":"songs","id":"123","attributes":{"name":"月","artistName":"Singer","albumName":"Sky",
             "durationInMillis":124501,"isrc":"USAB12300001","url":"https://music.apple.com/th/song/123"}}
            """);
        Check(JsonNode.DeepEquals(await personal.PluginItem("songs", "123", default), expected), "direct song projection");
        var other = await guest.PluginItem("songs", "123", default);
        Check((string?)other["attributes"]?["url"] == "https://music.apple.com/jp/song/123" &&
            catalog.Paths.SequenceEqual(["/v1/me/storefront", "/v1/catalog/th/songs/123", "/v1/catalog/jp/songs/123"]),
            "selected market versus subscription storefront");
        catalog.OnRequest = () => guest.CatalogMarket = "us";
        try { await guest.PluginItem("songs", "123", default); throw new Exception("Old storefront accepted."); }
        catch (InvalidDataException) { }
        guest.CatalogMarket = "US/..";
        try { await guest.PluginItem("songs", "123", default); throw new Exception("Invalid market accepted."); }
        catch (ArgumentException) { }
        Check(catalog.Paths.Count == 4, "invalid storefront reached the API");

        using var lifetime = new CancellationTokenSource();
        string kind = "songs";
        var reply = Reply();
        bool cancel = false;
        var player = new AppleApi((method, path, body, token) =>
        {
            Check(method == HttpMethod.Get && body == null && token == lifetime.Token, "player method and cancellation");
            if (path == "/v1/me/storefront") return Task.FromResult(JsonNode.Parse("""{"data":[{"id":"th"}]}""")!.AsObject());
            Check(path == $"/v1/catalog/th/{kind}/123", "player route");
            if (cancel) lifetime.Cancel();
            return Task.FromResult(reply);
        });
        Task<JsonObject> Read() => player.PluginItem(kind, "123", lifetime.Token);
        Check(JsonNode.DeepEquals(await Read(), expected), "player song projection");
        kind = "albums";
        reply = Reply(kind);
        Check(JsonNode.DeepEquals(await Read(), JsonNode.Parse("""
            {"type":"albums","id":"123","attributes":{"name":"月","artistName":"Singer",
             "upc":"012345678905","url":"https://music.apple.com/th/album/123"}}
            """)), "album credit and UPC");
        reply["data"]![0]!["attributes"]!["upc"] = "01234567890x";
        Check((await Read())["attributes"]!["upc"] == null, "invalid UPC discarded");
        kind = "artists";
        reply = Reply(kind);
        Check(JsonNode.DeepEquals(await Read(), JsonNode.Parse("""
            {"type":"artists","id":"123","attributes":{"name":"月","url":"https://music.apple.com/th/artist/123"}}
            """)), "artist projection");
        kind = "songs";
        reply = Reply();
        var attrs = reply["data"]![0]!["attributes"]!.AsObject();
        attrs["durationInMillis"] = -1;
        attrs["artistName"] = new string('a', 513);
        attrs["albumName"] = "hidden\u202E";
        attrs["isrc"] = "bad";
        Check((await Read())["attributes"]!.AsObject().Count == 2, "bad optional fields discarded");
        foreach (var invalid in new[] { """{"data":[]}""", """{"data":[{},{}]}""",
            """{"data":[{"id":"123","type":"songs","attributes":{"name":"invalid\nname"}}]}""",
            """{"data":[{"id":"123","type":"songs","attributes":{}}]}""",
            Reply("artists").ToJsonString(), Reply().ToJsonString().Replace("123", "124"),
            Reply().ToJsonString().Insert(1, "\"next\":\"?offset=1\",") })
        {
            reply = JsonNode.Parse(invalid)!.AsObject();
            try { await Read(); throw new Exception("Invalid player item accepted."); }
            catch (InvalidDataException) { }
        }
        cancel = true;
        reply = Reply();
        try { await Read(); throw new Exception("Canceled lookup returned an item."); }
        catch (OperationCanceledException) when (lifetime.IsCancellationRequested) { }
        await ArtistAlbums();
    }

    private static async Task ArtistAlbums()
    {
        const string artist = "1244878938";
        const string route = "/v1/catalog/th/artists/1244878938/albums?limit=25&offset=0";
        var catalog = new Catalog { Result = Reply("albums") };
        using var http = new HttpClient(catalog);
        var api = new AppleApi(http, "dev", "user");
        foreach (var invalid in new[] { "", "0", "023", "1/related", "1?extend=editorialNotes", "١", "r.abc" })
        {
            try { await api.PluginAlbums(invalid, default); throw new Exception("Invalid artist accepted."); }
            catch (ArgumentException) { }
        }
        Check(catalog.Paths.Count == 0, "bad artist triggered a request");
        var data = catalog.Result["data"]!.AsArray();
        data.Add(JsonNode.Parse("""
            {"type":"albums","id":"456","attributes":{"name":"B","upc":"invalid",
             "editorialNotes":{"standard":"secret"},"inFavorites":true}}
            """));
        catalog.Result["next"] = "https://invalid.example/secret?offset=25";
        var expected = JsonNode.Parse("""
            [{"type":"albums","id":"123","attributes":{"name":"月","artistName":"Singer",
              "upc":"012345678905","url":"https://music.apple.com/th/album/123"}},
             {"type":"albums","id":"456","attributes":{"name":"B","url":"https://music.apple.com/th/album/456"}}]
            """);
        Check(JsonNode.DeepEquals(await api.PluginAlbums(artist, default), expected) &&
            catalog.Paths.SequenceEqual(["/v1/me/storefront", route]), "public albums, fixed first page");

        var player = new AppleApi((method, path, body, _) =>
        {
            if (path == "/v1/me/storefront") return Task.FromResult(JsonNode.Parse("""{"data":[{"id":"th"}]}""")!.AsObject());
            Check(method == HttpMethod.Get && path == route && body == null, "player album route");
            return Task.FromResult(catalog.Result);
        });
        Task<JsonArray> Read() => player.PluginAlbums(artist, default);
        Check(JsonNode.DeepEquals(await Read(), expected), "player filters album fields");
        foreach (var bad in new[] { """{"type":"albums","id":"l.1","attributes":{"name":"B"}}""",
            """{"type":"library-albums","id":"123","attributes":{"name":"B"}}""",
            """{"type":"albums","id":"1","attributes":{}}""" })
        {
            data[1] = JsonNode.Parse(bad);
            try { await Read(); throw new Exception("Malformed album list accepted."); }
            catch (InvalidDataException) { }
        }
        data.Clear();
        Check((await Read()).Count == 0, "empty album list");
        for (int i = 1; i <= 25; i++) data.Add(expected![0]!.DeepClone());
        Check((await Read()).Count == 25, "full album list");
        data.Add(expected![0]!.DeepClone());
        try { await Read(); throw new Exception("Oversized album list accepted."); }
        catch (InvalidDataException) { }
    }
}
