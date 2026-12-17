// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Text;

namespace PearMusic;

internal static class AppleApiTests
{
    private const string Developer = "synthetic.developer.fixture";
    private const string User = "synthetic-user+/==";
    private const string Detail = "private-fixture-detail";
    private const string Chart = "/v1/catalog/jp/charts?types=songs&chart=most-played&limit=50";

    private static void Check(bool ok, string description)
    {
        if (!ok) throw new Exception("Apple API check failed: " + description);
    }

    private static void NoSecrets(string value) =>
        Check(!value.Contains(Developer) && !value.Contains(User) && !value.Contains(Detail), "sensitive data escaped");

    private sealed class Transport : HttpMessageHandler
    {
        private readonly Queue<(string Route, bool Personal, HttpStatusCode Status, string Body)> replies = [];
        public void Expect(string route, string body, bool personal = false, HttpStatusCode status = HttpStatusCode.OK) =>
            replies.Enqueue((route, personal, status, body));
        public void Complete() => Check(replies.Count == 0, "missing request");
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            var (route, personal, status, body) = replies.Dequeue();
            Check(request.RequestUri?.AbsoluteUri == "https://api.music.apple.com" + route &&
                request.Method == HttpMethod.Get && request.Content == null, "origin, route or method");
            Check(request.Headers.Authorization is { Scheme: "Bearer", Parameter: Developer } &&
                request.Headers.Accept.Any(v => v.MediaType == "application/json"), "developer authentication");
            bool present = request.Headers.TryGetValues("Music-User-Token", out var values);
            Check(personal ? present && values!.SequenceEqual([User]) : !present, "personal token scope");
            if (body == "offline") throw new HttpRequestException(Detail);
            if (body == "timeout") throw new TaskCanceledException(Detail);
            return Task.FromResult(new HttpResponseMessage(status)
            {
                ReasonPhrase = Detail, Content = new StringContent(body, Encoding.UTF8, "application/json")
            });
        }
    }

    private static async Task Reject<T>(Func<Task> call, string hint = "") where T : Exception
    {
        try { await call(); }
        catch (T error)
        {
            NoSecrets(error.ToString());
            Check(error.Message.Contains(hint, StringComparison.OrdinalIgnoreCase), "missing recovery hint");
            return;
        }
        throw new Exception("Apple API accepted an invalid request or reply.");
    }

    internal static async Task Run()
    {
        var output = Console.Out;
        var errors = Console.Error;
        using var log = new StringWriter();
        try
        {
            Console.SetOut(log);
            Console.SetError(log);
            await VerifyOffline();
        }
        finally
        {
            Console.SetOut(output);
            Console.SetError(errors);
            NoSecrets(log.ToString());
        }
    }

    private static async Task VerifyOffline()
    {
        var transport = new Transport();
        using var client = new HttpClient(transport);
        var catalog = new AppleApi(client, Developer, "");
        var member = new AppleApi(client, Developer, User);
        Check(!catalog.Personal && member.Personal, "credential scopes");
        foreach (var (dev, user) in new[] { ("", User), (Developer + "\n", User), (Developer, User + " "),
            (Developer, new string('x', 16385)) })
        {
            try { _ = new AppleApi(client, dev, user); throw new Exception("Unsafe credential accepted."); }
            catch (IOException error) { NoSecrets(error.ToString()); }
        }
        await Reject<IOException>(() => catalog.ValidateAsync("../jp", default));
        await Reject<ArgumentException>(() => member.CatalogAsync("JP", "query", false, default));
        await Reject<ArgumentException>(() => member.CatalogAsync("jp", "", true, default));
        await Reject<ArgumentException>(() => member.CatalogAsync("jp", new string('q', 513), false, default));
        await Reject<OperationCanceledException>(() => member.CatalogAsync("jp", "", false, new(true)));

        const string storefront = "/v1/storefronts/jp";
        foreach (var reply in new[] { """{"data":[]}""", """{"data":[{"id":"th"}]}""",
            """{"data":[{"id":"jp"},{"id":"jp"}]}""" })
        {
            transport.Expect(storefront, reply);
            await Reject<IOException>(() => catalog.ValidateAsync("jp", default), "region");
        }
        transport.Expect(storefront, """{"data":[{"id":"jp"}]}""");
        await catalog.ValidateAsync("jp", default);
        transport.Expect("/v1/me/storefront", """{"data":[{"id":"../bad"}]}""", personal: true);
        await Reject<IOException>(() => member.ValidateAsync("jp", default), "region");
        transport.Expect("/v1/me/storefront", """{"data":[{"id":"th"}]}""", personal: true);
        await member.ValidateAsync("jp", default);
        await member.ValidateAsync("us", default); // Reuse the verified subscription region.

        // A personal account browsing another region never sends the user token on public catalog calls.
        transport.Expect(Chart, """
            {"results":{"songs":[{"data":[
              {"type":"songs","id":"11","attributes":{"name":" Tune ","artistName":"Band","albumName":"Record",
                "durationInMillis":201420,"contentRating":"explicit","url":"https://example.org/private-fixture-detail",
                "artwork":{"url":"https://a.mzstatic.com/art/{w}x{h}.jpg?private-fixture-detail"}}},
              {"type":"songs","id":"0","attributes":{"name":"Invalid"}},
              {"type":"music-videos","id":"18","attributes":{"name":"Wrong kind"}}]}]}}
            """);
        var chart = await member.CatalogAsync("jp", "", false, default);
        NoSecrets(chart.ToJsonString());
        Check(chart.Count == 1 && (string?)chart[0]?["title"] == "Tune" && (int?)chart[0]?["duration"] == 201 &&
            (bool?)chart[0]?["explicit"] == true && (string?)chart[0]?["url"] == "https://music.apple.com/jp/song/11" &&
            (string?)chart[0]?["artwork"] == "https://a.mzstatic.com/art/320x320.jpg", "chart projection");

        transport.Expect("/v1/catalog/us/search?types=songs&limit=25&term=A%2BB%20%26%20%23%3F%2F%E6%9B%B2",
            """{"results":{"songs":{"data":[{"id":"12","type":"songs","attributes":{"name":"A+B"}}]}}}""");
        var songs = await catalog.CatalogAsync("us", "A+B & #?/曲", false, default);
        Check(songs.Count == 1 && (string?)songs[0]?["id"] == "12", "escaped search");
        transport.Expect("/v1/catalog/th/search?types=music-videos&limit=25&term=x%26types%3Dsongs", """
            {"results":{"music-videos":{"data":[
              {"id":"1","type":"songs","attributes":{"name":"Song"}},
              {"id":"../bad","type":"music-videos","attributes":{"name":"Invalid"}},
              {"id":"22","type":"music-videos","attributes":{"name":"Video","durationInMillis":123400,
                "contentRating":"explicit","artwork":{"url":"https://example.org/private-fixture-detail"}}}]}}}
            """);
        var videos = await member.CatalogAsync("th", "x&types=songs", true, default);
        NoSecrets(videos.ToJsonString());
        Check(videos.Count == 1 && (string?)videos[0]?["kind"] == "music-video" &&
            (string?)videos[0]?["url"] == "https://music.apple.com/th/music-video/22" &&
            (long?)videos[0]?["duration"] == 123 && (bool?)videos[0]?["explicit"] == true, "video projection");
        transport.Expect("/v1/catalog/jp/search?types=songs&limit=25&term=none", """{"results":{}}""");
        Check((await catalog.CatalogAsync("jp", "none", false, default)).Count == 0, "empty search");

        foreach (var body in new[] { "", "[]", "{", "{}", """{"errors":[{"detail":"private-fixture-detail"}]}""",
            """{"results":{},"results":{}}""", """{"results":{"songs":[{"data":[]}]}}""", "offline", "timeout" })
        {
            transport.Expect(Chart, body);
            await Reject<IOException>(() => member.CatalogAsync("jp", "", false, default));
        }
        foreach (var (status, hint) in new[] { (401, "developer token"), (403, "developer token"),
            (429, "limit"), (503, "HTTP 503"), (302, "HTTP 302") })
        {
            transport.Expect(Chart, Detail, status: (HttpStatusCode)status);
            await Reject<IOException>(() => member.CatalogAsync("jp", "", false, default), hint);
        }
        transport.Expect("/v1/me/storefront", Detail, personal: true, status: HttpStatusCode.Forbidden);
        await Reject<IOException>(() => new AppleApi(client, Developer, User).ValidateAsync("jp", default), "Music User Token");
        transport.Complete();
    }
}
