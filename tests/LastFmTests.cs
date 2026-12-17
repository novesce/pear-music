// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

internal static class LastFmTests
{
    private static readonly LastFmTrack Song = new("100", "A & B", "歌 + 1", "Ⅲ", 120);
    private const long Start = 1_700_000_000;

    internal static void Run()
    {
        CheckSources();
        CheckListen();
        CheckApi().GetAwaiter().GetResult();
        CheckLibreFm().GetAwaiter().GetResult();
        CheckCommunity().GetAwaiter().GetResult();
    }

    private static void Check(bool ok, string reason)
    {
        if (!ok) throw new Exception(reason);
    }

    private static void CheckSources()
    {
        JsonObject song = new()
        {
            ["id"] = Song.Id, ["artist"] = Song.Artist, ["album"] = Song.Album, ["title"] = Song.Title
        };
        LastFmTrack? Source(double length = 120, bool local = false, bool preview = false) =>
            LastFmTrack.Catalog(song, length, local, preview);
        Check(Source() == Song, "Dropped catalog metadata.");
        Check(Source(local: true) == null && Source(preview: true) == null &&
              Source(30) == null && Source(double.NaN) == null, "Ineligible source.");
        foreach (var key in new[] { "stationId", "pendingMetadata", "kind" })
        {
            song[key] = "music-video";
            Check(Source() == null, "Ineligible media.");
            song.Remove(key);
        }
        song["id"] = "local-file";
        Check(Source() == null, "Local ID leaked.");
        song["id"] = "100";
        song["artist"] = " ";
        Check(Source() == null, "Blank artist.");
    }

    private static void CheckListen()
    {
        var clock = new LastFmListen();
        var events = new List<LastFmEvent>();
        void Tick(int t, double pos, bool play = true, bool history = true, bool live = true, LastFmTrack? song = null)
        {
            if (clock.Observe(song ?? Song, play, pos, 1, 1000L * t, Start + t, history, live) is { } item)
                events.Add(item);
        }
        Tick(0, 0);
        Tick(1, 0);
        Check(events.Count == 0, "Stall announced.");
        for (int i = 2; i <= 21; i++) Tick(i, i - 1);
        Tick(22, 20, false);
        Tick(180, 20);
        Tick(181, 78);
        for (int i = 182; i <= 220; i++) Tick(i, i - 103);
        Check(events is [{ StartedAt: null }], "Pause or seek credited.");
        Tick(221, 118);
        Tick(222, 119);
        Check(events is [{ StartedAt: null }, { StartedAt: Start }], "Missing or duplicate scrobble.");
        for (int i = 0; i <= 119; i++) Tick(223 + i, i);
        Check(events.Count == 4 && events[^1].StartedAt == Start + 223, "Replay was lost.");

        clock.Suspend();
        Tick(350, 40);
        for (int i = 1; i < 69; i++) Tick(350 + i, 40 + i);
        Check(events.Count == 4, "Consent toggle repeated a submission.");

        events.Clear();
        var other = Song with { Duration = 900, Id = "200" };
        for (int i = 0; i < 240; i++) Tick(500 + i, i, live: false, song: other);
        Check(events.Count == 0, "Early scrobble or Now Playing enabled without consent.");
        Tick(740, 240, live: false, song: other);
        Check(events is [{ StartedAt: Start + 500 }], "Missing four-minute scrobble.");

        events.Clear();
        for (int i = 0; i <= 100; i++) Tick(800 + i, i, history: false, live: false);
        Check(events.Count == 0, "Sharing without consent.");
        Tick(901, 101, history: false);
        Tick(902, 102);
        Check(events is [{ StartedAt: null }], "Retroactive scrobble.");
    }

    private const string LibreId = "6769726c69652d6d757369632d617070";

    private sealed class Fixture(bool libre = false) : HttpMessageHandler
    {
        internal readonly Queue<(string Method, string Signature, string Response)> Requests = new();
        protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            var (method, signature, reply) = Requests.Dequeue();
            var uri = request.RequestUri!;
            bool read = method.StartsWith("auth.", StringComparison.Ordinal);
            Check(uri.GetLeftPart(UriPartial.Path) == (libre ? "https://libre.fm/2.0/" : "https://ws.audioscrobbler.com/2.0/") &&
                (read ? request.Method == HttpMethod.Get : request.Method == HttpMethod.Post && uri.Query == ""),
                "Wrong method or endpoint.");
            string body = read ? uri.Query : await request.Content!.ReadAsStringAsync(token);
            var parameters = System.Web.HttpUtility.ParseQueryString(body);
            Check(parameters["method"] == method && parameters["api_sig"] == signature &&
                !body.Contains(new string('b', 32)), "Wrong UTF-8 signature or leaked shared secret.");
            if (libre)
                Check(parameters["api_key"] == LibreId && request.Headers.Authorization == null &&
                    !"abcd".Any(c => body.Contains(new string(c, 32))), "Last.fm credentials sent to Libre.fm.");
            if (!read)
                Check(parameters["artist"] == Song.Artist && parameters["track"] == Song.Title &&
                    parameters["album"] == Song.Album && parameters["sk"] == new string(libre ? 'f' : 'd', 32) &&
                    parameters["timestamp"] == (method == "track.scrobble" ? "1700000000" : null),
                    "Wrong song or timestamp.");
            return new HttpResponseMessage(reply.Contains("<error") ? HttpStatusCode.Forbidden : HttpStatusCode.OK)
                { Content = new StringContent(reply) };
        }
    }

    private static async Task CheckApi()
    {
        // The fixture intercepts every request. No real keyring or network access.
        var handler = new Fixture();
        using var http = new HttpClient(handler);
        var key = new string('a', 32);
        var secret = new string('b', 32);
        var request = new string('c', 32);
        var session = new string('d', 32);
        var api = new LastFmApi(http, key, secret);
        handler.Requests.Enqueue(("auth.getToken", "516d3f44dbfc22e69ab4d473a32e56ea",
            $"<lfm status='ok'><token>{request}</token></lfm>"));
        var uri = await api.Authorize(default);
        Check(uri.AbsoluteUri == $"https://www.last.fm/api/auth/?api_key={key}&token={request}", "Invalid approval link.");
        handler.Requests.Enqueue(("auth.getSession", "b33bd3b34c3425aa73ac992c9ac15ea7",
            $"<lfm status='failed'><error code='14'>{secret}</error></lfm>"));
        try { await api.Finish(uri, default); throw new Exception("Pending authorization accepted."); }
        catch (LastFmError e) when (e.Code == 14 && !e.Message.Contains(secret)) { }
        handler.Requests.Enqueue(("auth.getSession", "b33bd3b34c3425aa73ac992c9ac15ea7",
            $"<lfm status='ok'><session><name>test</name><key>{session}</key></session></lfm>"));
        var account = await api.Finish(uri, default);
        Check(account.Session == session && !account.Scrobble && !account.NowPlaying &&
            !account.ToString().Contains(secret) && LastFmAccount.Parse(JsonSerializer.Serialize(account)) == account,
            "Session or consent defaults lost.");
        var cmd = LastFmAccount.Store.Command("store");
        Check(cmd.RedirectStandardInput && cmd.ArgumentList.TakeLast(4).ToArray() is
            ["application", LegacyData.CurrentId or LegacyData.LegacyId, "service", "lastfm"], "Keyring scopes mixed.");
        handler.Requests.Enqueue(("track.updateNowPlaying", "851195a32a0405e4cbf05f094444041f",
            "<lfm status='ok'><nowplaying><ignoredMessage code='0'/></nowplaying></lfm>"));
        await api.Submit(session, new(Song, null), default);
        handler.Requests.Enqueue(("track.scrobble", "55afdebc2af526e337702c1a040a4035",
            "<lfm status='ok'><scrobbles accepted='1' ignored='0'/></lfm>"));
        await api.Submit(session, new(Song, Start), default);
        handler.Requests.Enqueue(("track.scrobble", "55afdebc2af526e337702c1a040a4035",
            "<lfm status='ok'><scrobbles accepted='0' ignored='1'/></lfm>"));
        try { await api.Submit(session, new(Song, Start), default); throw new Exception("Ignored scrobble accepted."); }
        catch (LastFmError) { }
        Check(handler.Requests.Count == 0, "Missing request.");
    }

    private static async Task CheckLibreFm()
    {
        var handler = new Fixture(libre: true);
        using var http = new HttpClient(handler);
        var api = LastFmApi.LibreFm(http);
        string request = new('e', 32), session = new('f', 32);
        const string authorize = "8749e2a8fca7d73c215a56c74a4c0d5d";
        const string finish = "0c16fd6766c8eaffabe9af5b07a040ea";
        const string playing = "a469670c77e3baf1a1414d0448a89e2f";
        const string scrobble = "c2aa4bd27e81e3e47cd86ec2ffff45ed";
        handler.Requests.Enqueue(("auth.getToken", authorize, $"<lfm status='ok'><token>{request[..31]}</token></lfm>"));
        try { await api.Authorize(default); throw new Exception("Short Libre.fm token accepted."); }
        catch (LastFmError) { }
        handler.Requests.Enqueue(("auth.getToken", authorize, $"<lfm status='ok'><token>{request}</token></lfm>"));
        var approval = await api.Authorize(default);
        Check(approval.AbsoluteUri == $"https://libre.fm/api/auth/?api_key={LibreId}&token={request}",
            "Wrong Libre.fm browser authorization.");
        // No HTTP request is queued until the approval host and key match.
        foreach (var invalid in new[] { new UriBuilder(approval) { Host = "www.last.fm" }.Uri,
            new Uri(approval.AbsoluteUri.Replace(LibreId, new string('a', 32))) })
        {
            try { await api.Finish(invalid, default); throw new Exception("Mismatched Libre.fm approval accepted."); }
            catch (LastFmError) { }
        }
        handler.Requests.Enqueue(("auth.getSession", finish,
            $"<lfm status='ok'><session><name>libre</name><key>{session}</key></session></lfm>"));
        var account = await api.Finish(approval, default);
        Check(account.Key == LibreId && account.Session == session && account.Username == "libre" &&
            !account.NowPlaying && !account.Scrobble, "Libre.fm session or consent defaults lost.");
        handler.Requests.Enqueue(("track.updateNowPlaying", playing,
            "<lfm status='ok'><nowplaying><ignoredMessage code='0'/></nowplaying></lfm>"));
        await api.Submit(account.Session, new(Song, null), default);
        handler.Requests.Enqueue(("track.scrobble", scrobble,
            "<lfm status='ok'><scrobbles accepted='1' ignored='0'/></lfm>"));
        await api.Submit(account.Session, new(Song, Start), default);
        handler.Requests.Enqueue(("track.scrobble", scrobble,
            "<lfm status='ok'><scrobbles accepted='0' ignored='1'/></lfm>"));
        try { await api.Submit(account.Session, new(Song, Start), default); throw new Exception("Ignored Libre.fm play accepted."); }
        catch (LastFmError) { }
        Check(handler.Requests.Count == 0, "Missing Libre.fm request.");
    }

    private sealed class MalojaFixture : HttpMessageHandler
    {
        internal int Calls;
        protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            Check(request.Method == HttpMethod.Post &&
                request.RequestUri?.AbsoluteUri == "https://music.example.org/home/apis/mlj_1/newscrobble" &&
                request.Headers.Authorization == null, "Wrong Maloja destination.");
            var body = JsonNode.Parse(await request.Content!.ReadAsStringAsync(token))!.AsObject();
            Check(body.Count == 6 && (string?)body["key"] == "test-only" && (string?)body["artists"]![0] == Song.Artist &&
                (string?)body["title"] == Song.Title && (string?)body["album"] == Song.Album &&
                (long?)body["time"] == Start && (int?)body["length"] == 120, "Unexpected Maloja payload.");
            return new HttpResponseMessage(HttpStatusCode.OK)
            {
                Content = new StringContent(++Calls == 1 ? """{"status":"success"}""" : """{"status":"error"}""")
            };
        }
    }

    private static async Task CheckCommunity()
    {
        using var libre = new CommunityScrobbler(CommunityAccount.Libre, "librefm");
        using var maloja = new CommunityScrobbler(CommunityAccount.Maloja, "maloja");
        Check(libre.Store.Command("store").ArgumentList.Last() == "librefm" &&
            maloja.Store.Command("store").ArgumentList.Last() == "maloja", "Keyring scope mixed.");
        var account = new CommunityAccount(CommunityAccount.Maloja, "https://music.example.org/home/", "test-only");
        var json = JsonSerializer.Serialize(account);
        Check(!account.NowPlaying && !account.Scrobble && !account.ToString().Contains(account.Token) &&
            CommunityAccount.Parse(CommunityAccount.Maloja, json) == account, "Maloja consent or round-trip.");
        try { CommunityAccount.Parse(CommunityAccount.Libre, json); throw new Exception("Mixed community credentials."); }
        catch (InvalidDataException) { }
        foreach (string bad in new[] { "file:///tmp", "http://example.org", "https://someone@example.org",
            "https://example.org/?key=x", "https://example.org/#token", "http://localhost.example.org", "https://a\\b" })
            Check(CommunityAccount.MalojaEndpoint(bad) == null, "Invalid Maloja destination.");
        Check(CommunityAccount.MalojaEndpoint("http://127.0.0.1:42010") != null, "Loopback Maloja unavailable.");
        var fixture = new MalojaFixture();
        using var http = new HttpClient(fixture);
        try { await account.Submit(http, new(Song, Start), default); throw new Exception("Unapproved listen."); }
        catch (InvalidOperationException) { }
        var sharing = account with { Scrobble = true };
        try { await sharing.Submit(http, new(Song, null), default); throw new Exception("Unapproved live update."); }
        catch (InvalidOperationException) { }
        Check(fixture.Calls == 0, "Shared without consent.");

        maloja.Set(sharing);
        libre.Set(new(CommunityAccount.Libre, "test", new string('f', 32)));
        for (int i = 0; i <= 90; i++)
        {
            if (i == 30) libre.Set(libre.Account! with { Scrobble = true });
            var first = maloja.Observe(Song, true, i, 1, i * 1000, Start + i);
            var second = libre.Observe(Song, true, i, 1, i * 1000, Start + i);
            Check((first != null) == (i == 60) && (second != null) == (i == 90), "Unrelated consent affected a listen.");
            if (first is { } report) await sharing.Submit(http, report, default);
            if (second is { } other) Check(other.StartedAt == Start + 30, "Retroactive listen.");
        }
        try { await sharing.Submit(http, new(Song, Start), default); throw new Exception("Maloja rejection ignored."); }
        catch (InvalidDataException) { }
        var old = maloja.Sending;
        maloja.Set(null);
        Check(fixture.Calls == 2 && old.IsCancellationRequested && !libre.Sending.IsCancellationRequested,
            "A service cancelled another account.");
    }
}
