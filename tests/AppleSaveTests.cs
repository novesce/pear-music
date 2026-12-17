// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Text;
using PearMusic;

internal static class AppleSaveTests
{
    private static void Check(bool condition, string message)
    {
        if (!condition) throw new Exception("Save to Apple Music: " + message);
    }

    private sealed class Handler : HttpMessageHandler
    {
        internal readonly List<string> Calls = [];
        internal readonly Queue<string> Data = [];
        internal TaskCompletionSource? Wait;
        internal Action? Reading;
        internal int Posts => Calls.Count(s => s.StartsWith("POST "));

        protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            var uri = request.RequestUri!;
            Check(uri.GetLeftPart(UriPartial.Authority) == "https://api.music.apple.com" &&
                request.Headers.Contains("Music-User-Token") && request.Content == null, "account-only API requests");
            Calls.Add(request.Method + " " + Uri.UnescapeDataString(uri.PathAndQuery));
            if (request.Method == HttpMethod.Post) return new HttpResponseMessage(HttpStatusCode.Accepted);
            Check(request.Method == HttpMethod.Get, "read or add only");
            string body;
            if (uri.AbsolutePath == "/v1/me/storefront") body = """{"data":[{"id":"th"}]}""";
            else
            {
                Reading?.Invoke();
                if (Wait != null) await Wait.Task.WaitAsync(token);
                body = Data.Dequeue();
            }
            return new HttpResponseMessage(HttpStatusCode.OK)
                { Content = new StringContent(body, Encoding.UTF8, "application/json") };
        }
    }

    private static async Task Rejected(Task action)
    {
        try { await action; }
        catch (Exception e) when (e is IOException or InvalidDataException or ArgumentException) { return; }
        throw new Exception("Unsafe library save was accepted");
    }

    internal static async Task Run()
    {
        const string missing = """{"data":[]}""";
        const string present = """{"data":[{"type":"library-songs","id":"i.abc"}]}""";
        var handler = new Handler();
        using var http = new HttpClient(handler);
        var api = new AppleApi(http, "test", "user") { CatalogMarket = "jp" };
        var guest = new AppleApi(http, "test", "");
        await Rejected(guest.AddToLibrary("songs", "42", default));
        foreach (var type in new[] { "artists", "playlists", "song", "songs&other=1", "stations", "library-songs" })
            await Rejected(api.AddToLibrary(type, "42", default));
        foreach (var id in new[] { "01", "0", "", "i.abc", "ra.1", "1,2", "1/../2", "1&ids=2", "123456789012345678901" })
            await Rejected(api.AddToLibrary("albums", id, default));
        Check(handler.Calls.Count == 0, "invalid or unauthorized request reached transport");

        handler.Data.Enqueue(present);
        Check(await api.AddToLibrary("songs", "12", default) == AppleApi.LibrarySave.AlreadySaved &&
            handler.Posts == 0, "existing membership prevents a duplicate");
        handler.Data.Enqueue("""{"data":[{"type":"library-albums","id":"l.1"}]}""");
        await Rejected(api.AddToLibrary("songs", "13", default));
        Check(handler.Posts == 0, "ambiguous relationship prevents a write");
        foreach (string type in new[] { "songs", "albums", "music-videos" })
        {
            handler.Data.Enqueue(missing);
            handler.Data.Enqueue("""{"data":[{"type":"library-""" + type + "\",\"id\":\"test\"}]}");
            int before = handler.Calls.Count;
            Check(await api.AddToLibrary(type, "42", default) == AppleApi.LibrarySave.Added, "confirmed " + type);
            string read = $"GET /v1/catalog/th/{type}/42/library";
            Check(handler.Calls.Skip(before).SequenceEqual([read, $"POST /v1/me/library?ids[{type}]=42", read]),
                "one typed save, verified on the account storefront");
        }

        int posts = handler.Posts;
        handler.Wait = new(TaskCreationOptions.RunContinuationsAsynchronously);
        handler.Data.Enqueue(missing);
        handler.Data.Enqueue(missing);
        handler.Data.Enqueue(present);
        var pending = api.AddToLibrary("songs", "99", default);
        Check(await api.AddToLibrary("songs", "99", default) == AppleApi.LibrarySave.Busy, "coalesce repeated commands");
        handler.Wait.SetResult();
        Check(await pending == AppleApi.LibrarySave.Added && handler.Posts == posts + 1, "retry the read only");
        handler.Wait = null;
        handler.Data.Enqueue(missing);
        handler.Data.Enqueue("""{"errors":[{"detail":"private"}]}""");
        Check(await api.AddToLibrary("songs", "55", default) == AppleApi.LibrarySave.Pending, "202 alone never confirms an add");
        handler.Data.Enqueue(missing);
        Check(await api.AddToLibrary("songs", "55", default) == AppleApi.LibrarySave.Pending &&
            handler.Posts == posts + 2, "avoid reposting during propagation");

        using var lifetime = new CancellationTokenSource();
        handler.Reading = lifetime.Cancel;
        handler.Data.Enqueue(missing);
        try { await api.AddToLibrary("songs", "77", lifetime.Token); throw new Exception("Stale save completed"); }
        catch (OperationCanceledException) when (lifetime.IsCancellationRequested) { }
        Check(handler.Posts == posts + 2, "session reset cancels the pending save");
    }
}
