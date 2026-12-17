// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Text.Json.Nodes;
using PearMusic;

internal static class VariantTests
{
    private const string Song = """
        {"data":[{"id":"441","type":"songs","attributes":{"audioVariants":
          ["lossless","dolby-atmos","untrusted","hi-res-lossless","lossless","dolby-audio","lossy-stereo"]}}]}
        """;

    private static void Check(bool ok, string message)
    {
        if (!ok) throw new Exception("Catalog variants: " + message);
    }

    private sealed class Catalog : HttpMessageHandler
    {
        internal readonly List<string> Paths = [];
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            var uri = request.RequestUri!;
            bool storefront = uri.PathAndQuery == "/v1/me/storefront";
            Check(uri.GetLeftPart(UriPartial.Authority) == "https://api.music.apple.com" &&
                  request.Method == HttpMethod.Get && request.Content == null &&
                  request.Headers.Authorization?.Parameter == "developer" &&
                  request.Headers.Contains("Music-User-Token") == storefront, "credentials or method");
            Paths.Add(uri.PathAndQuery);
            return Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK)
                { Content = new StringContent(storefront ? """{"data":[{"id":"th"}]}""" : Song) });
        }
    }

    internal static async Task Run()
    {
        var catalog = new Catalog();
        using var http = new HttpClient(catalog);
        var api = new AppleApi(http, "developer", "subscriber") { CatalogMarket = "jp" };
        var guest = new AppleApi(http, "developer", "") { CatalogMarket = "jp" };
        foreach (string bad in new[] { "", "0", "01", "1,2", "11&extra=1", "ra.1", "i.abc", "123456789012345678901" })
        {
            try { await api.AudioVariants(bad, default); throw new Exception("Invalid song reached catalog."); }
            catch (ArgumentException) { }
        }
        Check(catalog.Paths.Count == 0, "invalid requests must fail before storefront lookup");
        var personal = await api.AudioVariants("441", default);
        var direct = await guest.AudioVariants("441", default);
        Check(personal.Market == "th" && direct.Market == "jp" && catalog.Paths.SequenceEqual([
            "/v1/me/storefront", "/v1/catalog/th/songs?ids=441&extend=audioVariants",
            "/v1/catalog/jp/songs?ids=441&extend=audioVariants"]), "storefront or route");
        Check(personal.Labels.SequenceEqual(["Dolby Atmos", "Dolby Audio", "Hi-Res Lossless", "Lossless", "Lossy stereo"])
            && personal.Labels.SequenceEqual(direct.Labels), "format allowlist and deduplication");

        string reply = Song;
        using var lifetime = new CancellationTokenSource();
        bool cancel = false;
        var player = new AppleApi((method, path, body, token) =>
        {
            Check(method == HttpMethod.Get && body == null && token == lifetime.Token, "player must be read-only");
            if (path == "/v1/me/storefront") return Task.FromResult(JsonNode.Parse("""{"data":[{"id":"th"}]}""")!.AsObject());
            Check(path == "/v1/catalog/th/songs?ids=441&extend=audioVariants", "wrong player song");
            if (cancel) lifetime.Cancel();
            return Task.FromResult(JsonNode.Parse(reply)!.AsObject());
        });
        Check((await player.AudioVariants("441", lifetime.Token)).Labels.SequenceEqual(personal.Labels), "player variants");
        foreach (var invalid in new[] { Song.Replace("441", "442"), Song.Replace("songs", "albums"),
            """{"data":[{},{}]}""", """{"data":[],"next":"?offset=1"}""" })
        {
            reply = invalid;
            try { await player.AudioVariants("441", lifetime.Token); throw new Exception("Mismatched song accepted."); }
            catch (InvalidDataException) { }
        }
        reply = """{"data":[{"type":"songs","id":"441"}]}""";
        Check((await player.AudioVariants("441", lifetime.Token)).Labels.Length == 0, "missing metadata must stay unknown");
        reply = Song;
        cancel = true;
        try { await player.AudioVariants("441", lifetime.Token); throw new Exception("Stale player response accepted."); }
        catch (OperationCanceledException) when (lifetime.IsCancellationRequested) { }
    }
}
