// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal static class AppleSessionTests
{
    private static void Check(bool ok, string reason)
    {
        if (!ok) throw new Exception("Apple player session check failed: " + reason);
    }

    internal static async Task Run()
    {
        // Match the projected MusicKit responses without Firefox, HTTP or a keyring.
        var replies = new Queue<(string Verb, string Path, string Response)>();
        using var lifetime = new CancellationTokenSource();
        var token = lifetime.Token;
        JsonObject? sent = null;
        var api = new AppleApi((method, path, body, ct) =>
        {
            ct.ThrowIfCancellationRequested();
            var expected = replies.Dequeue();
            Check(ct == token && method.Method == expected.Verb && path == expected.Path, "route, method and cancellation");
            sent = body == null ? null : JsonNode.Parse(body)!.AsObject();
            Check(sent == null || method == HttpMethod.Post, "unexpected request body");
            return Task.FromResult(JsonNode.Parse(expected.Response)!.AsObject());
        }) { CatalogMarket = "jp" };
        Check(api.Personal && api.UsesPlayer && !new AppleApi("test", "user").UsesPlayer, "connection type");

        replies.Enqueue(("GET", "/v1/me/storefront", """{"data":[{"type":"storefronts","id":"th"}]}"""));
        await api.ValidateAsync("jp", token);
        replies.Enqueue(("GET", "/v1/me/library/songs?limit=50&offset=0&include=catalog", """
            {"data":[{"type":"library-songs","id":"i.one","attributes":{"name":"Tune","artistName":"Band",
              "durationInMillis":211340,"playParams":{"catalogId":"81"}},
              "relationships":{"catalog":{"data":[{"type":"songs","id":"81","attributes":{"albumName":"Debut"}}]}}}],
              "next":"?offset=50"}
            """));
        var page = await api.Library(0, false, "songs", "", token);
        var song = page["songs"]?[0];
        Check((int?)page["nextOffset"] == 50 && (int?)song?["duration"] == 211 &&
            (string?)song?["album"] == "Debut" && (string?)song?["url"] == "https://music.apple.com/th/song/81",
            "library metadata and subscription region");

        const string flags = "/v1/catalog/th/songs?ids=81&extend=inFavorites";
        const string off = """{"data":[{"type":"songs","id":"81","attributes":{"inFavorites":false}}]}""";
        const string on = """{"data":[{"type":"songs","id":"81","attributes":{"inFavorites":true}}]}""";
        foreach (bool desired in new[] { true, false })
        {
            replies.Enqueue(("GET", flags, desired ? off : on));
            replies.Enqueue((desired ? "POST" : "DELETE", "/v1/me/favorites?ids%5Bsongs%5D=81", "{}"));
            replies.Enqueue(("GET", flags, desired ? on : off));
            var result = await api.FavoriteFlags(["81"], desired, token);
            Check(result.TryGetValue("81", out bool favorite) && favorite == desired, "confirmed favorite");
        }

        replies.Enqueue(("POST", "/v1/me/library/playlists",
            """{"data":[{"type":"library-playlists","id":"p.sample"}]}"""));
        string id = await api.CreatePlaylist("雪 & Rain", ["81"], token);
        Check(id == "p.sample" && (string?)sent?["attributes"]?["name"] == "雪 & Rain" &&
            (bool?)sent?["attributes"]?["isPublic"] == false &&
            (string?)sent?["relationships"]?["tracks"]?["data"]?[0]?["id"] == "81", "playlist JSON");
        replies.Enqueue(("POST", "/v1/me/library/playlists/p.sample/tracks",
            """{"errors":[{"detail":"fixture-private-error"}]}"""));
        try { await api.AddToPlaylist(id, ["81"], token); throw new Exception("Accepted an Apple error."); }
        catch (IOException e) { Check(!e.ToString().Contains("fixture-private-error"), "private failure details"); }
        Check(replies.Count == 0, "expected all calls");
        await Cancellation(false);
        await Cancellation(true);
    }

    private static async Task Cancellation(bool write)
    {
        using var source = new CancellationTokenSource();
        int calls = 0;
        var reply = new TaskCompletionSource<JsonObject>(TaskCreationOptions.RunContinuationsAsynchronously);
        var api = new AppleApi((method, _, _, ct) =>
        {
            Check(ct == source.Token && method == (write ? HttpMethod.Post : HttpMethod.Get), "operation token");
            calls++;
            return reply.Task;
        });
        Task Start() => write ? api.AddToPlaylist("p.sample", ["81"], source.Token) :
            api.Library(0, false, "songs", "", source.Token);
        var pending = Start();
        source.Cancel();
        try
        {
            foreach (var task in new[] { pending, Start() })
            {
                try { await task.WaitAsync(TimeSpan.FromSeconds(2)); throw new Exception("Ignored cancellation."); }
                catch (OperationCanceledException) { }
            }
            Check(calls == 1, "do not retry or start a canceled operation");
        }
        finally { reply.TrySetResult(new JsonObject()); }
    }
}
