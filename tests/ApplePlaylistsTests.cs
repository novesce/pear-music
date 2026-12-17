// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Text;
using System.Text.Json.Nodes;
using PearMusic;

internal static class ApplePlaylistsTests
{
    private sealed class Handler : HttpMessageHandler
    {
        public readonly List<(HttpMethod Method, string Path, JsonObject? Body)> Calls = [];
        public readonly Queue<(HttpStatusCode Status, string Response)> Replies = new();

        protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            var uri = request.RequestUri!;
            Check(uri.GetLeftPart(UriPartial.Authority) == "https://api.music.apple.com" &&
                request.Headers.Contains("Music-User-Token"), "personal request");
            JsonObject? body = null;
            if (request.Content != null)
            {
                Check(request.Content.Headers.ContentType?.MediaType == "application/json", "JSON payload");
                body = JsonNode.Parse(await request.Content.ReadAsStringAsync(token))!.AsObject();
            }
            Calls.Add((request.Method, uri.PathAndQuery, body));
            var (status, response) = Replies.Dequeue();
            return new HttpResponseMessage(status) { Content = new StringContent(response, Encoding.UTF8, "application/json") };
        }
    }

    private static void Check(bool ok, string reason)
    {
        if (!ok) throw new Exception("Apple playlist check failed: " + reason);
    }

    private static async Task Rejected(Task action)
    {
        try { await action; }
        catch (Exception e) when (e is ArgumentException or IOException or OperationCanceledException) { return; }
        throw new Exception("Unexpected Apple playlist success");
    }

    internal static async Task Run()
    {
        var handler = new Handler();
        using var http = new HttpClient(handler);
        var api = new AppleApi(http, "developer", "user");
        var guest = new AppleApi(http, "developer", "");
        await Rejected(guest.CreatePlaylist("Test", [], default));
        await Rejected(guest.AddToPlaylist("p.ok", ["1"], default));
        await Rejected(api.CreatePlaylist(" ", [], default));
        await Rejected(api.CreatePlaylist("Test", ["1", "2/../3"], default));
        await Rejected(api.CreatePlaylist("Test", ["1"], new CancellationToken(true)));
        await Rejected(api.AddToPlaylist("p.ok", [], default));
        await Rejected(api.AddToPlaylist("p.ok", ["ra.12"], default));
        foreach (var id in new[] { "", "p.", "p.bad%2f", "p.bad?x", "p.bad/../songs", "pl.catalog", "l.album" })
            await Rejected(api.AddToPlaylist(id, ["1"], default));
        Check(handler.Calls.Count == 0, "reject unsafe or unauthenticated changes before sending");

        handler.Replies.Enqueue((HttpStatusCode.OK, """
            {"data":[
              {"type":"library-playlists","id":"p.good","attributes":{"name":" My playlist ","canEdit":true}},
              {"type":"library-playlists","id":"p.readonly","attributes":{"name":"Shared","canEdit":false}},
              {"type":"library-playlists","id":"p.bad/../","attributes":{"name":"Broken","canEdit":true}},
              {"type":"library-playlists","id":"p.unknown","attributes":{"name":"Unknown"}}],
             "next":"https://invalid.example/?offset=89&extra=remove"}
            """));
        var page = await api.EditablePlaylists(0, default);
        Check(page.Items.Count == 1 && page.Items[0] == ("p.good", "My playlist") && page.Next == 89, "editable picker");
        handler.Replies.Enqueue((HttpStatusCode.OK, """{"data":[]}"""));
        Check((await api.EditablePlaylists(page.Next!.Value, default)).Next == null &&
            handler.Calls[^1].Path == "/v1/me/library/playlists?limit=100&offset=89", "safe continuation");

        var sources = JsonNode.Parse("""
            [{"id":"42","url":"https://music.apple.com/song/42","private":"omit"},
             {"id":"12","kind":"music-video"},{"id":"19","stationId":"ra.1"},
             {"id":"i.abc"},{"id":"7"},{"id":"42"}]
            """)!.AsArray().OfType<JsonObject>();
        var songs = AppleApi.PlaylistSongIds(sources);
        Check(songs.SequenceEqual(["42", "7", "42"]), "song order, repeated entries, unsupported sources");
        const string created = """{"data":[{"id":"p.new","type":"library-playlists"}]}""";
        const string name = "Mix \"A\" · เพลง";
        handler.Replies.Enqueue((HttpStatusCode.Created, created));
        var target = await api.CreatePlaylist(name, songs, default);
        var create = handler.Calls[^1];
        Check(target == "p.new" && create.Method == HttpMethod.Post && create.Path == "/v1/me/library/playlists" &&
            (string?)create.Body?["attributes"]?["name"] == name &&
            (bool?)create.Body?["attributes"]?["isPublic"] == false, "private creation");
        var expected = JsonNode.Parse("""
            {"data":[{"id":"42","type":"songs"},{"id":"7","type":"songs"},{"id":"42","type":"songs"}]}
            """);
        Check(JsonNode.DeepEquals(create.Body?["relationships"]?["tracks"], expected), "initial tracks in one operation");
        handler.Replies.Enqueue((HttpStatusCode.NoContent, ""));
        await api.AddToPlaylist(target, songs, default);
        var append = handler.Calls[^1];
        Check(append.Method == HttpMethod.Post && append.Path == "/v1/me/library/playlists/p.new/tracks" &&
            JsonNode.DeepEquals(append.Body, expected), "append track IDs only");
        handler.Replies.Enqueue((HttpStatusCode.Created, created));
        await api.CreatePlaylist("Empty", [], default);
        Check(handler.Calls[^1].Body?["relationships"] == null, "empty playlist");

        int before = handler.Calls.Count;
        handler.Replies.Enqueue((HttpStatusCode.Created, """{"data":[]}"""));
        await Rejected(api.CreatePlaylist("Unconfirmed", songs, default));
        handler.Replies.Enqueue((HttpStatusCode.Forbidden, """{"errors":[{"detail":"private"}]}"""));
        await Rejected(api.AddToPlaylist(target, songs, default));
        Check(handler.Calls.Count == before + 2, "never retry a failed or unconfirmed write");
    }
}
