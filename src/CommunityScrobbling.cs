// SPDX-License-Identifier: GPL-3.0-only
using System.Net.Http.Json;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

internal sealed record CommunityAccount(string Service, string Destination, string Token,
    bool Scrobble = false, bool NowPlaying = false)
{
    internal const string Libre = "Libre.fm", Maloja = "Maloja";
    public override string ToString() => "Community scrobbling account";

    internal static Uri? MalojaEndpoint(string? server)
    {
        if (server is not { Length: > 0 and <= 512 } || server.Any(char.IsWhiteSpace) ||
            server.IndexOfAny(['?', '#', '@', '\\']) >= 0 || !Uri.TryCreate(server, UriKind.Absolute, out var url) ||
            url.Host.Length == 0 || url.Port == 0 || url.UserInfo != "" ||
            !(url.Scheme == "https" || url.Scheme == "http" && url.Host is "127.0.0.1" or "[::1]" or "localhost"))
            return null;
        return new Uri(url.AbsoluteUri.TrimEnd('/') + "/apis/mlj_1/newscrobble");
    }

    internal bool Valid => Destination is { Length: > 0 and <= 512 } && !Destination.Any(char.IsControl) && Service switch
    {
        Libre => Destination.Length <= 128 && LastFmApi.Valid(Token),
        Maloja => !NowPlaying && MalojaEndpoint(Destination) != null && Token is { Length: > 0 and <= 512 } &&
            !Token.Any(c => char.IsControl(c) || char.IsWhiteSpace(c)),
        _ => false
    };

    internal static CommunityAccount Parse(string service, string json)
    {
        if (json.Length <= 8192 && JsonSerializer.Deserialize<CommunityAccount>(json) is { Valid: true } account &&
            account.Service == service) return account;
        throw new InvalidDataException();
    }

    internal async Task Submit(HttpClient http, LastFmEvent item, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (!Valid || !(item.StartedAt == null ? NowPlaying : Scrobble)) throw new InvalidOperationException();
        if (Service == Libre)
        {
            await LastFmApi.LibreFm(http).Submit(Token, item, token).ConfigureAwait(false);
            return;
        }

        // Maloja's length is the full track length. Its optional duration is
        // time heard at playback end, which is not yet known at this point.
        var song = item.Track;
        var fields = new JsonObject
        {
            ["key"] = Token, ["artists"] = new JsonArray(song.Artist), ["title"] = song.Title,
            ["length"] = (int)Math.Round(song.Duration), ["time"] = item.StartedAt
        };
        if (song.Album != "") fields["album"] = song.Album;
        using var response = await http.PostAsJsonAsync(MalojaEndpoint(Destination), fields, token).ConfigureAwait(false);
        response.EnsureSuccessStatusCode();
        using var reply = JsonDocument.Parse(await response.Content.ReadAsStreamAsync(token).ConfigureAwait(false));
        if (reply.RootElement.GetProperty("status").GetString() is not ("ok" or "success"))
            throw new InvalidDataException();
    }
}

// Each account has its own marker, keyring item, delivery cancellation and
// playback clock. Enabling a second service never backfills previous listens.
internal sealed class CommunityScrobbler(string service, string scope) : IDisposable
{
    internal readonly string Service = service;
    internal readonly DesktopSecret Store = new(scope, service, scope + "-keyring");
    internal CommunityAccount? Account { get; private set; }
    internal bool Busy;
    internal string Status = "";
    internal Action? Changed;
    private LastFmListen listen = new();
    private CancellationTokenSource sending = new();
    internal CancellationToken Sending => sending.Token;

    internal void Set(CommunityAccount? account, bool preserveListen = false)
    {
        if (account != null && (!account.Valid || account.Service != Service)) throw new InvalidDataException();
        sending.Cancel();
        sending.Dispose();
        sending = new();
        if (preserveListen) listen.Suspend();
        else listen = new();
        Account = account;
    }

    internal LastFmEvent? Observe(LastFmTrack? track, bool active, double position, double speed, long tick, long start) =>
        Account is { } account && (account.Scrobble || account.NowPlaying)
            ? listen.Observe(track, active, position, speed, tick, start, account.Scrobble, account.NowPlaying)
            : null;

    internal async Task Save(CommunityAccount account, CancellationToken token)
    {
        if (!account.Valid || account.Service != Service) throw new InvalidDataException();
        bool preserve = Account is { } previous && account.Token == previous.Token && account.Destination == previous.Destination;
        if (Store.Saved)
        {
            sending.Cancel();
            listen.Suspend();
            Account = null;
            Store.PauseRestore();
        }
        await Store.SaveAsync(JsonSerializer.Serialize(account), token);
        token.ThrowIfCancellationRequested();
        Set(account, preserve);
    }

    public void Dispose()
    {
        sending.Cancel();
        sending.Dispose();
        Account = null;
    }
}
