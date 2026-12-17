// SPDX-License-Identifier: GPL-3.0-only
using PearMusic;
using System.Net;
using System.Net.Http.Headers;

internal static class ArtworkCacheTests
{
    private sealed class Stub : HttpMessageHandler
    {
        public int Calls;
        public bool NoStore, Fail;
        public readonly TaskCompletionSource Ready = new(TaskCreationOptions.RunContinuationsAsynchronously);

        protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            Interlocked.Increment(ref Calls);
            await Ready.Task.WaitAsync(token);
            return new HttpResponseMessage(Fail ? HttpStatusCode.ServiceUnavailable : HttpStatusCode.OK)
            {
                Headers = { CacheControl = new CacheControlHeaderValue { NoStore = NoStore } },
                Content = new StringContent(request.RequestUri!.AbsolutePath)
            };
        }
    }

    internal static async Task Run()
    {
        static void Check(bool ok, string reason)
        {
            if (!ok) throw new Exception("Artwork cache check failed: " + reason);
        }

        const string cover = "https://is1-ssl.mzstatic.com/thumb/chart/100x100bb.jpg";
        string root = Directory.CreateTempSubdirectory().FullName;
        try
        {
            var stub = new Stub();
            using var client = new HttpClient(stub);
            int decodes = 0;
            ArtworkCache<string> Create() => new(client, root, (data, _) =>
            {
                Interlocked.Increment(ref decodes);
                return System.Text.Encoding.UTF8.GetString(data);
            });
            var cache = Create();
            Check(await cache.Get("https://badmzstatic.com/bad", 120) == null && stub.Calls == 0, "reject unknown hosts");
            var banner = cache.Get(cover, 1200, chart: true);
            var row = cache.Get(cover.Replace("100x100", "320x320"), 120);
            stub.Ready.SetResult();
            Check(await banner == "/thumb/chart/1200x1200bb.jpg" && await row == await banner &&
                stub.Calls == 1 && decodes == 1, "share requests and decodes across sizes");
            Check(await Create().Get(cover, 1200, chart: true) == await banner && stub.Calls == 1, "reuse charts on restart");
            var file = Directory.GetFiles(root, "*.art", SearchOption.AllDirectories).Single();
            File.WriteAllBytes(file, [1, 2, 3]);
            Check(await Create().Get(cover, 1200, chart: true) == await banner && stub.Calls == 2, "recover corrupt entry");
            await cache.Get(cover.Replace("chart", "library"), 320);
            await cache.Get(cover + "?query=xyz", 500, chart: true);
            stub.NoStore = true;
            await cache.Get(cover.Replace("chart", "nostore"), 500, chart: true);
            Check(Directory.GetFiles(root, "*", SearchOption.AllDirectories).Length == 1, "persist only eligible chart images");
            stub.Fail = true;
            var retry = cover.Replace("chart", "retry");
            Check(await cache.Get(retry, 120) == null, "ignore temporary failure");
            stub.Fail = false;
            Check(await cache.Get(retry, 120) != null, "retry after failure");
            var lru = Create();
            for (int i = 0; i < 96; i++) await lru.Get(cover.Replace("chart", "id" + i), 120);
            await lru.Get(cover.Replace("chart", "id0"), 120);
            await lru.Get(cover.Replace("chart", "id150"), 120);
            int before = stub.Calls;
            await lru.Get(cover.Replace("chart", "id0"), 120);
            Check(stub.Calls == before, "retain recently reused cover");
            await lru.Get(cover.Replace("chart", "id1"), 120);
            Check(stub.Calls == before + 1, "bound the decoded cache");
            var large = Create();
            for (int i = 0; i < 3; i++) await large.Get(cover.Replace("chart", "large" + i), 1200);
            before = stub.Calls;
            await large.Get(cover.Replace("chart", "large0"), 1200);
            Check(stub.Calls == before + 1, "evict large covers by pixel budget");
        }
        finally { Directory.Delete(root, true); }
    }
}
