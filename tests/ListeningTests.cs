// SPDX-License-Identifier: GPL-3.0-only
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using PearMusic;

internal static class ListeningTests
{
    private sealed class TestServer(Func<HttpRequestMessage, HttpResponseMessage> reply) : HttpMessageHandler
    {
        internal int Calls { get; private set; }
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            Calls++;
            return Task.FromResult(reply(request));
        }
    }

    internal static void Run()
    {
        LyricDraftTests.Run();
        static void Check(bool ok, string detail)
        {
            if (!ok) throw new Exception("Listening check failed: " + detail);
        }
        const string lrc = "\uFEFF[ar:Artist]\n[01:02.305][00:02.3]月\n[00:02.30]Moon\n[00:10]\n[offset:+100]";
        var lines = LyricLine.Parse(lrc);
        Check(lines.SequenceEqual([new(2200, "月  ·  Moon"), new(9900, ""), new(62205, "月")]), "repeated and translated lines");
        Check(LyricLine.Current(lines, 2.199) == -1 && LyricLine.Current(lines, 2.2) == 0 &&
            LyricLine.Current(lines, 200) == 2 && LyricLine.Current(lines, 10) == 1, "follow, boundary and backward seek");
        Check(LyricLine.Parse("[offset:-100]\n[00:00.04]start").Single().Milliseconds == 140, "negative offset");

        var root = Directory.CreateTempSubdirectory("pear-lyrics-");
        try
        {
            var store = new LyricStore(root.FullName);
            string key = LyricStore.Key(new JsonObject { ["id"] = "100" });
            Check(key == LyricStore.Key(new JsonObject { ["trackId"] = "100", ["kind"] = "download" }) &&
                LyricStore.Key(new JsonObject { ["stationId"] = "ra.123" }) == "", "linked downloads and radio");
            long revision = LyricStore.Revision;
            store.Import(key, new MemoryStream(Encoding.UTF8.GetBytes(lrc)));
            Check(LyricStore.Revision == revision + 1, "initial import invalidates cached cues");
            try { store.Import(key, new MemoryStream("[00:01]replacement"u8.ToArray())); throw new Exception("Lyrics overwritten."); }
            catch (IOException) { }
            foreach (var invalid in new[] { "[00:68]invalid"u8.ToArray(), new byte[262145], new byte[] { 0xff } })
            {
                try { store.Import(key, new MemoryStream(invalid)); throw new Exception("Invalid LRC accepted"); }
                catch (InvalidDataException) { }
            }
            Check(LyricStore.Revision == revision + 1, "unsuccessful imports preserve cached cues");
            Check(store.Load(key).SequenceEqual(lines) && store.Load("../private/song").Length == 0, "failed import preserves copy");
            store.Import(key, new MemoryStream("[00:01]replacement"u8.ToArray()), replace: true);
            Check(store.Load(key).Single().Text == "replacement", "confirmed replacement");
            Check(LyricStore.Revision == revision + 2, "replacement invalidates cached cues");
            store.Clear(key);
            Check(LyricStore.Revision == revision + 3, "clear invalidates cached cues");
            Check(store.Load(key).Length == 0 && !root.EnumerateFiles().Any(), "clear imported copy");
        }
        finally { root.Delete(true); }

        static JsonObject Song(string id, string artist, int plays = 0, long last = 0) => new()
        {
            ["id"] = id, ["title"] = "Song " + id, ["artist"] = artist, ["plays"] = plays, ["lastPlayed"] = last
        };
        var history = new[] { Song("3", "Solo", 1, 200), Song("2", "Band", 7, 100) };
        var favorites = new[] { Song("1", "Band"), Song("2", "Band"), Song("ra.1", "Radio") };
        var rule = new SmartPlaylist("On repeat", "", SmartSource.RecentAndFavorites, SmartOrder.Latest, 0, 25);
        Check(rule.Valid && JsonSerializer.Deserialize<SmartPlaylist>(JsonSerializer.Serialize(rule)) == rule, "saved rule round-trip");
        Check(rule.Match(history, favorites).SequenceEqual([history[0], history[1], favorites[0]]), "unique catalog IDs in recency order");
        var filter = rule with { Source = SmartSource.Favorites, Minimum = 5, Artist = "ban" };
        Check(filter.Match(history, favorites).Single() == favorites[1] && !filter.Match([], favorites).Any(),
            "favorites matched to current history without retaining counts");
        Check((rule with { Order = SmartOrder.MostPlayed }).Match(history, favorites)[0] == history[1], "play count ordering");
        Check((rule with { Limit = 10 }).Match(Enumerable.Range(1, 15).Select(i => Song(i.ToString(), "A")), []).Count == 10,
            "limit");
        CheckLookup().GetAwaiter().GetResult();
    }

    private static async Task CheckLookup()
    {
        var song = new JsonObject
        {
            ["id"] = "123", ["url"] = "https://music.apple.com/us/song/123?token=private",
            ["title"] = "月 & Sun", ["artist"] = "A+B", ["album"] = "Record", ["artwork"] = "file:///private/file.png"
        };
        var query = LyricQuery.Catalog(song, 201.2) ?? throw new Exception("Missing catalog query.");
        foreach (var (key, value) in new[] { ("kind", "download"), ("kind", "direct"), ("kind", "music-video"),
            ("url", "file:///private/file.flac"), ("stationId", "ra.1"), ("title", "/home/private/song"), ("artist", "") })
        {
            var invalid = song.DeepClone().AsObject();
            invalid[key] = value;
            if (LyricQuery.Catalog(invalid, 200) != null) throw new Exception("Private or incomplete lookup accepted.");
        }
        const string result = """
            {"trackName":"月 & Sun","artistName":"A+B","albumName":"Record","duration":199,
             "instrumental":false,"syncedLyrics":"[00:12]Test"}
            """;
        using var handler = new TestServer(request =>
        {
            if (request.Method != HttpMethod.Get || request.RequestUri?.AbsoluteUri !=
                "https://lrclib.net/api/get?track_name=%E6%9C%88%20%26%20Sun&artist_name=A%2BB&album_name=Record&duration=201" ||
                request.Headers.UserAgent.Count == 0 || request.Headers.Authorization != null || request.Content != null)
                throw new Exception("Unexpected lyrics request metadata.");
            return new(System.Net.HttpStatusCode.OK) { Content = new StringContent(result, Encoding.UTF8, "application/json") };
        });
        using var http = new HttpClient(handler);
        var lookup = new LyricLookup(http);
        if (handler.Calls != 0 || await lookup.Find(query, default) != "[00:12]Test" || handler.Calls != 1)
            throw new Exception("Expected one explicit synced-lyrics request.");
        foreach (var wrong in new[] { result.Replace("Sun", "Sun Live"), result.Replace("A+B", "Other"),
            result.Replace("Record", "Other"), result.Replace("199", "198"), result.Replace("false", "true"),
            result.Replace("syncedLyrics", "plainLyrics") })
        {
            using var doc = JsonDocument.Parse(wrong);
            if (query.SyncedLyrics(doc.RootElement) != null) throw new Exception("Mismatched lyrics accepted.");
        }
        using var limited = new TestServer(_ => new(System.Net.HttpStatusCode.TooManyRequests)
            { Headers = { RetryAfter = new(TimeSpan.FromMinutes(1)) } });
        using var throttled = new HttpClient(limited);
        var busy = new LyricLookup(throttled);
        for (int i = 0; i < 2; i++)
        {
            try { await busy.Find(query, default); throw new Exception("Should honor LRCLIB throttling."); }
            catch (InvalidDataException) { }
        }
        if (limited.Calls != 1) throw new Exception("Retried a throttled request.");
    }
}
