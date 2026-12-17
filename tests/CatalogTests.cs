// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Net.Http.Headers;
using System.Text.Json.Nodes;
using System.Threading.Channels;

namespace PearMusic;

internal static class CatalogTests
{
    private const string Chart = """
        {"feed":{"results":[
          {"id":"123","name":"ใจ","artistName":"Artist","contentAdvisoryRating":"Explicit",
           "artworkUrl100":"https://is1-ssl.mzstatic.com/art.jpg","url":"https://music.apple.com/th/album/a/22?i=123"},
          {"id":"546","name":"Bad host","url":"https://music.apple.com.example.org/"},
          {"id":"456","name":"Bad user","url":"https://name@music.apple.com/"},
          {"id":"678","name":"Bad port","url":"https://music.apple.com:8080/"},
          {"id":"0","name":"Bad ID","url":"https://music.apple.com/"},
          null
        ]}}
        """;
    private const string Search = """
        {"results":[
          {"trackId":6816859318,"trackName":"Song","collectionName":"Album","artistName":"Artist",
           "trackTimeMillis":203478,"trackExplicitness":"explicit","artworkUrl100":"https://badmzstatic.com/",
           "trackViewUrl":"https://music.apple.com/th/song/example/6816859318"}
        ]}
        """;
    private const string VideoSearch = """
        {"results":[
          {"kind":"music-video","trackId":6816859318,"trackName":"Music video","artistName":"Artist",
           "trackTimeMillis":204070,"artworkUrl100":"https://is1-ssl.mzstatic.com/cover.jpg",
           "trackViewUrl":"https://music.apple.com/th/music-video/example/6816859318?uo=4",
           "previewUrl":"https://example.org/preview.m4v"},
          {"kind":"song","trackId":123,"trackName":"Song","trackViewUrl":"https://music.apple.com/th/song/example/123"},
          {"kind":"music-video","trackId":456,"trackName":"Mismatch","trackViewUrl":"https://music.apple.com/th/music-video/457"},
          {"kind":"music-video","trackId":777,"trackName":"Untrusted","trackViewUrl":"https://example.org/th/music-video/777"}
        ]}
        """;

    private sealed class Stub : HttpMessageHandler
    {
        public List<Uri> Requests { get; } = [];
        public string Body = Chart;
        public HttpStatusCode Status = HttpStatusCode.OK;

        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            Requests.Add(request.RequestUri!);
            var response = new HttpResponseMessage(Status) { Content = new StringContent(Body) };
            if (Status == HttpStatusCode.TooManyRequests)
                response.Headers.RetryAfter = new RetryConditionHeaderValue(TimeSpan.FromSeconds(15));
            return Task.FromResult(response);
        }
    }

    private sealed class Clock : TimeProvider
    {
        public long Seconds;
        public override long TimestampFrequency => 1;
        public override long GetTimestamp() => Seconds;
    }

    private sealed class DelayedChart : HttpMessageHandler
    {
        public readonly TaskCompletionSource Requested = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public readonly TaskCompletionSource Release = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public int Calls;

        protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            Interlocked.Increment(ref Calls);
            Requested.TrySetResult();
            await Release.Task.WaitAsync(token);
            return new HttpResponseMessage(HttpStatusCode.OK) { Content = new StringContent(Chart) };
        }
    }

    private static async Task ExpiredChart(string folder, string file)
    {
        File.SetLastWriteTimeUtc(file, DateTime.UtcNow.AddHours(-3));
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(5));
        var handler = new DelayedChart();
        using var http = new HttpClient(handler);
        var replies = Channel.CreateUnbounded<(JsonObject Data, CancellationToken Token)>();
        var posted = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var client = new Client((_, json, _, token) =>
        {
            var data = JsonNode.Parse(json)!.AsObject();
            replies.Writer.TryWrite((data, token));
            // Keep the worker inside the final post while the UI revisits.
            if ((bool?)data["unchanged"] == true) posted.Task.Wait(timeout.Token);
        }, new Catalog(http, folder));
        try
        {
            const string args = """{"market":"th","refresh":false}""";
            client.Dispatch("charts", args);
            await handler.Requested.Task.WaitAsync(timeout.Token);
            var saved = await replies.Reader.ReadAsync(timeout.Token);
            Check((bool?)saved.Data["refreshing"] == true && (bool?)saved.Data["cached"] == true &&
                  (string?)saved.Data["tracks"]![0]!["id"] == "123", "expired chart appears before Apple responds");
            client.Dispatch("charts", args);
            Check(!saved.Token.IsCancellationRequested, "duplicate navigation reuses the request");
            handler.Release.SetResult();
            var final = await replies.Reader.ReadAsync(timeout.Token);
            Check(handler.Calls == 1 && final.Data["refreshing"] == null && (bool?)final.Data["unchanged"] == true,
                "identical update avoids a second redraw");
            client.Dispatch("charts", args);
            Check(final.Token.IsCancellationRequested, "a posted result is no longer pending");
            posted.SetResult();
            var revisit = await replies.Reader.ReadAsync(timeout.Token);
            Check((bool?)revisit.Data["cached"] == true && handler.Calls == 1, "revisit gets its own cached reply");
        }
        finally
        {
            posted.TrySetResult();
            await client.Close();
        }
    }

    private static void Check(bool ok, string reason)
    {
        if (!ok) throw new Exception("Catalog test failed: " + reason);
    }

    private static void Reject<T>(Action action) where T : Exception
    {
        try { action(); }
        catch (T) { return; }
        throw new Exception("Expected catalog error " + typeof(T).Name);
    }

    public static void Run()
    {
        var folder = Directory.CreateTempSubdirectory("pear-catalog-");
        try
        {
            using (var apiClient = new HttpClient(new Stub { Status = HttpStatusCode.Unauthorized }))
            {
                var publicSearch = new Stub { Body = Search };
                using var web = new HttpClient(publicSearch);
                var fallback = new Catalog(web, folder.FullName, api: new AppleApi(apiClient, "expired", "private"));
                var args = new JsonObject { ["market"] = "us", ["query"] = "song" };
                string result = fallback.Fetch(args, default).GetAwaiter().GetResult();
                Check(result.Contains("6816859318") && publicSearch.Requests.Single().Host == "itunes.apple.com",
                    "public search works when saved authorization expires");
            }
            var apiChart = new Stub
            {
                Body = """{"results":{"songs":[{"data":[{"type":"songs","id":"987","attributes":{"name":"Chart topper","durationInMillis":211500}}]}]}}"""
            };
            using (var http = new HttpClient(apiChart))
            {
                var direct = new Catalog(http, Path.Combine(folder.FullName, "direct"), api: new AppleApi(http, "signed", "personal"));
                var args = new JsonObject { ["market"] = "jp" };
                var tracksJson = direct.Fetch(args, default).GetAwaiter().GetResult();
                Check(tracksJson.Contains("Chart topper") && apiChart.Requests.Count == 1, "configured direct chart");
                var warm = new Catalog(http, Path.Combine(folder.FullName, "direct")).Fetch(args, default).GetAwaiter().GetResult();
                Check(warm.Contains("Chart topper") && warm.Contains("211") && apiChart.Requests.Count == 1,
                    "public chart cache reused without credentials");
            }
            var stub = new Stub();
            using var client = new HttpClient(stub);
            var catalog = new Catalog(client, folder.FullName);
            JsonObject Fetch(string query = "", bool refresh = false, string market = "th", CancellationToken token = default,
                             bool videos = false)
            {
                var args = new JsonObject { ["market"] = market, ["query"] = query, ["refresh"] = refresh, ["videos"] = videos };
                return JsonNode.Parse(catalog.Fetch(args, token).GetAwaiter().GetResult())!.AsObject();
            }

            Reject<ArgumentException>(() => Fetch(market: "../"));
            Reject<ArgumentException>(() => Fetch("  ", videos: true));
            Reject<ArgumentException>(() => Fetch(new string('ก', 171)));
            Reject<OperationCanceledException>(() => Fetch(token: new CancellationToken(true)));
            Check(stub.Requests.Count == 0, "invalid or cancelled requests do not hit the network");

            var tracks = Fetch()["tracks"]!.AsArray();
            Check(stub.Requests.Single().AbsoluteUri == "https://rss.marketingtools.apple.com/api/v2/th/music/most-played/50/songs.json",
                "storefront chart URL");
            Check(tracks.Count == 1 && tracks[0]!["title"]!.GetValue<string>() == "ใจ" &&
                tracks[0]!["explicit"]!.GetValue<bool>() && tracks[0]!["artwork"]!.GetValue<string>().EndsWith("/art.jpg"),
                "chart validation");
            Check(Fetch()["cached"]!.GetValue<bool>() && stub.Requests.Count == 1, "fresh cache");
            stub.Body = """{"feed":{"results":[]}}""";
            Check(Fetch(refresh: true)["stale"]!.GetValue<bool>() && stub.Requests.Count == 2,
                "bad refresh keeps last good chart");
            string cacheFile = folder.GetFiles().Single().FullName;
            ExpiredChart(folder.FullName, cacheFile).GetAwaiter().GetResult();
            File.SetLastWriteTimeUtc(cacheFile, DateTime.UtcNow.AddHours(-3));
            stub.Status = HttpStatusCode.BadGateway;
            Check(Fetch()["stale"]!.GetValue<bool>() && stub.Requests.Count == 3, "expired chart when offline");
            Reject<HttpRequestException>(() => Fetch(market: "us"));
            stub.Status = HttpStatusCode.OK;
            stub.Body = Chart.Replace("ใจ", "New chart");
            string? intermediate = null;
            JsonObject Update(bool refresh) => JsonNode.Parse(catalog.Fetch(
                new() { ["market"] = "th", ["refresh"] = refresh }, default,
                json => intermediate = json).GetAwaiter().GetResult())!.AsObject();
            var changed = Update(false);
            Check(intermediate != null && changed["unchanged"] == null &&
                  (string?)changed["tracks"]![0]!["title"] == "New chart", "changed chart replaces cached rows");
            intermediate = null;
            Update(true);
            Check(intermediate == null, "explicit refresh skips the early reply");
            stub.Status = HttpStatusCode.BadGateway;
            File.WriteAllText(cacheFile, "{");
            Reject<HttpRequestException>(() => Fetch());
            Reject<HttpRequestException>(() => Update(false));
            Check(intermediate == null, "damaged cache never publishes a chart");

            stub.Status = HttpStatusCode.OK;
            stub.Body = Search;
            var item = Fetch("ABC & ก")["tracks"]![0]!;
            Check(stub.Requests.Last().AbsoluteUri == "https://itunes.apple.com/search?media=music&entity=song&country=th&limit=50&term=ABC%20%26%20%E0%B8%81",
                "UTF-8 search URL");
            Check(item["id"]!.GetValue<string>() == "6816859318" && item["album"]!.GetValue<string>() == "Album" &&
                item["duration"]!.GetValue<int>() == 203 && item["explicit"]!.GetValue<bool>() &&
                item["artwork"]!.GetValue<string>() == "", "search schema and artwork host validation");
            stub.Body = VideoSearch;
            var videos = Fetch("ABC & ก", videos: true)["tracks"]!.AsArray();
            Check(stub.Requests.Last().AbsoluteUri == "https://itunes.apple.com/search?media=music&entity=musicVideo&country=th&limit=50&term=ABC%20%26%20%E0%B8%81",
                "music-video search URL");
            var video = videos.Single()!;
            Check((string?)video["kind"] == "music-video" && (string?)video["id"] == "6816859318" &&
                  (string?)video["url"] == "https://music.apple.com/th/music-video/example/6816859318" &&
                  (string?)video["artwork"] == "https://is1-ssl.mzstatic.com/cover.jpg" &&
                  (int?)video["duration"] == 204 && video["previewUrl"] == null, "video metadata without previews");
            int existing = stub.Requests.Count;
            Check((string?)Fetch("ABC & ก")["tracks"]![0]!["title"] == "Song" &&
                  (string?)Fetch("ABC & ก", videos: true)["tracks"]![0]!["kind"] == "music-video" &&
                  stub.Requests.Count == existing, "history reuses songs and videos separately");
            Fetch("ABC & ก", market: "us");
            Check(stub.Requests.Count == existing + 1, "search cache separates storefronts");
            Check((string?)Fetch("songs")["tracks"]!.AsArray().Single()!["id"] == "123", "video results cannot enter a song list");
            Check(folder.GetFiles().Length == 1 && File.ReadAllText(cacheFile) == "{", "search does not write to disk");
            stub.Body = """{"results":[]}""";
            Check(Fetch("empty")["tracks"]!.AsArray().Count == 0, "empty search");
            stub.Body = """{"results":"oops"}""";
            Reject<InvalidDataException>(() => Fetch("malformed"));
            stub.Status = HttpStatusCode.TooManyRequests;
            Reject<HttpRequestException>(() => Fetch("busy"));
            int attempts = stub.Requests.Count;
            Reject<HttpRequestException>(() => Fetch("retry"));
            Check(stub.Requests.Count == attempts, "Retry-After cooldown");
            stub.Status = HttpStatusCode.OK;
            stub.Body = Chart;
            Check(Fetch()["tracks"]!.AsArray().Count == 1, "search cooldown does not block charts");

            var clock = new Clock();
            catalog = new Catalog(client, folder.FullName, clock);
            stub.Body = Search;
            attempts = stub.Requests.Count;
            Fetch("example");
            clock.Seconds = 119;
            Fetch("example");
            Check(stub.Requests.Count == attempts + 1, "cached searches consume no quota");
            clock.Seconds = 120;
            Fetch("example");
            Check(stub.Requests.Count == attempts + 2, "search expires after two minutes");
            Fetch("example", refresh: true);
            Check(stub.Requests.Count == attempts + 3, "explicit refresh bypasses search cache");
            for (int i = 0; i < 16; i++) Fetch($"example {i}");
            Fetch("example");
            Check(stub.Requests.Count == attempts + 20, "search cache evicts its oldest entry");
            Reject<HttpRequestException>(() => Fetch("over budget"));
            Reject<HttpRequestException>(() => Fetch("over budget", videos: true));
            Check(stub.Requests.Count == attempts + 20, "local search limit");
        }
        finally { folder.Delete(true); }
    }
}
