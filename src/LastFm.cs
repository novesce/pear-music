// SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Xml;
using System.Xml.Linq;

namespace PearMusic;

internal sealed record LastFmAccount(string Key, string Secret, string Session, string Username,
    bool Scrobble = false, bool NowPlaying = false)
{
    internal static readonly DesktopSecret Store = new("lastfm", "Last.fm", "lastfm-keyring");
    public override string ToString() => "Last.fm account";

    internal static LastFmAccount Parse(string value)
    {
        if (value.Length <= 2048 && JsonSerializer.Deserialize<LastFmAccount>(value) is { } account &&
            LastFmApi.Valid(account.Key) && LastFmApi.Valid(account.Secret) && LastFmApi.Valid(account.Session) &&
            account.Username is { Length: > 0 and <= 128 } && !account.Username.Any(char.IsControl)) return account;
        throw new InvalidDataException();
    }
}

internal readonly record struct LastFmTrack(string Id, string Artist, string Title, string Album, double Duration)
{
    internal static LastFmTrack? Catalog(JsonObject song, double duration, bool local, bool preview)
    {
        if (local || preview || duration is <= 30 or > 86400 || !double.IsFinite(duration) ||
            song["pendingMetadata"] != null || !FavoriteSongs.Eligible(song)) return null;
        string Field(string key) => song[key]?.ToString().Trim() ?? "";
        var artist = Field("artist");
        var title = Field("title");
        if (artist.Length is 0 or > 512 || title.Length is 0 or > 512) return null;
        return new(Field("id"), artist, title, Field("album") is { Length: <= 512 } album ? album : "", duration);
    }
}

internal readonly record struct LastFmEvent(LastFmTrack Track, long? StartedAt);

// Measure forward progress, never position alone. The web player may report
// the same position on several consecutive UI ticks even during playback.
internal sealed class LastFmListen
{
    private string id = "";
    private double lastPosition, heard;
    private long lastTick, startedAt;
    private bool advancing, announced, submitted;

    internal LastFmEvent? Observe(LastFmTrack? song, bool active, double position, double speed,
        long tick, long unixTime, bool scrobble, bool nowPlaying)
    {
        if (song == null || song.Value.Id != id)
        {
            id = song?.Id ?? "";
            Reset();
        }
        if (song is not { } track || !active || !double.IsFinite(position) || position < 0 ||
            position > track.Duration || speed is <= 0 or > 4 || !double.IsFinite(speed))
        {
            advancing = false;
            return null;
        }

        if (startedAt != 0 && lastPosition >= track.Duration - 2 && position < 1.5) Reset();
        if (startedAt == 0) startedAt = unixTime;
        var elapsed = (tick - lastTick) / 1000.0;
        var progress = position - lastPosition;
        if (advancing && progress == 0) return null;
        lastTick = tick;
        lastPosition = position;
        bool continuous = advancing && elapsed is > 0 and <= 4 &&
            progress > 0 && progress <= elapsed * speed + 0.85;
        advancing = true;
        if (!continuous) return null;

        // Don't give a seek, long stall or a suspended laptop listening credit.
        if (scrobble) heard += Math.Min(progress, elapsed * speed + .1);
        if (nowPlaying && !announced)
        {
            announced = true;
            return new(track, null);
        }
        if (scrobble && !submitted && heard >= Math.Min(240, track.Duration / 2))
        {
            submitted = true;
            return new(track, startedAt);
        }
        return null;
    }

    // Consent changes restart measurement. Keep per-song send flags so
    // toggling a switch doesn't duplicate a listen already sent.
    internal void Suspend()
    {
        startedAt = 0;
        heard = lastPosition = 0;
        advancing = false;
    }

    private void Reset()
    {
        Suspend();
        announced = submitted = false;
    }
}

internal sealed class LastFmError(int code) : Exception(code switch
{
    9 => "Last.fm revoked this session. Disconnect and link your account again.",
    4 or 10 or 13 => "Last.fm rejected the credentials. Check your API key and shared secret.",
    14 => "Approve access in your browser, then choose Finish again.",
    15 => "Authorization expired. Start again to get a new link.",
    29 => "Last.fm is rate limiting requests. Try later.",
    _ => "Last.fm didn’t accept this request. Try again later."
})
{
    internal int Code { get; } = code;
}

internal sealed class LastFmApi(HttpClient client, string key, string secret)
{
    // GNU FM accepts an application identifier without a registered API
    // secret. This factory never receives the user's Last.fm credentials.
    private const string LibreId = "6769726c69652d6d757369632d617070";
    private bool libre;
    internal static LastFmApi LibreFm(HttpClient http) => new(http, LibreId, LibreId) { libre = true };
    private string Approval => libre ? "https://libre.fm/api/auth/" : "https://www.last.fm/api/auth/";

    internal static bool Valid(string? value) => value is { Length: 32 } && value.All(char.IsAsciiLetterOrDigit);

    // https://www.last.fm/api/desktopauth requires this exact UTF-8 MD5 signature.
    private async Task<XElement> Call(string method, Dictionary<string, string> fields, CancellationToken token)
    {
        if (!Valid(key) || !Valid(secret)) throw new LastFmError(10);
        fields["method"] = method;
        fields["api_key"] = key;
        var data = string.Concat(fields.OrderBy(p => p.Key, StringComparer.Ordinal).Select(p => p.Key + p.Value));
        fields["api_sig"] = Convert.ToHexStringLower(MD5.HashData(Encoding.UTF8.GetBytes(data + secret)));
        var endpoint = libre ? "https://libre.fm/2.0/" : "https://ws.audioscrobbler.com/2.0/";
        using var form = new FormUrlEncodedContent(fields);
        using var request = method.StartsWith("auth.", StringComparison.Ordinal)
            ? new HttpRequestMessage(HttpMethod.Get, endpoint + "?" + await form.ReadAsStringAsync(token))
            : new HttpRequestMessage(HttpMethod.Post, endpoint) { Content = form };
        request.Headers.UserAgent.ParseAdd("PearMusic/1.0");
        using var response = await client.SendAsync(request, token).ConfigureAwait(false);
        using var stream = await response.Content.ReadAsStreamAsync(token).ConfigureAwait(false);
        using var reader = XmlReader.Create(stream, new XmlReaderSettings { DtdProcessing = DtdProcessing.Prohibit });
        var root = XElement.Load(reader);
        if (!response.IsSuccessStatusCode || root.Name != "lfm" || (string?)root.Attribute("status") != "ok")
            throw new LastFmError(int.TryParse((string?)root.Element("error")?.Attribute("code"), out var code) ? code : 0);
        return root;
    }

    internal async Task<Uri> Authorize(CancellationToken token)
    {
        var xml = await Call("auth.getToken", new(), token);
        var request = (string?)xml.Element("token");
        if (!Valid(request)) throw new LastFmError(0);
        return new($"{Approval}?api_key={key}&token={request}");
    }

    internal async Task<LastFmAccount> Finish(Uri approval, CancellationToken token)
    {
        if (!approval.IsAbsoluteUri || approval.GetLeftPart(UriPartial.Path) != Approval ||
            System.Web.HttpUtility.ParseQueryString(approval.Query)["api_key"] != key) throw new LastFmError(15);
        var request = System.Web.HttpUtility.ParseQueryString(approval.Query)["token"];
        if (!Valid(request)) throw new LastFmError(15);
        var xml = await Call("auth.getSession", new() { ["token"] = request! }, token);
        var session = (string?)xml.Element("session")?.Element("key");
        if (!Valid(session)) throw new LastFmError(0);
        var username = (string?)xml.Element("session")?.Element("name");
        if (username is not { Length: > 0 and <= 128 } || username.Any(char.IsControl)) throw new LastFmError(0);
        return new(key, secret, session!, username);
    }

    internal async Task Submit(string session, LastFmEvent item, CancellationToken token)
    {
        if (!Valid(session)) throw new LastFmError(9);
        var song = item.Track;
        Dictionary<string, string> fields = new()
        {
            ["sk"] = session, ["track"] = song.Title, ["artist"] = song.Artist,
            ["duration"] = Math.Round(song.Duration).ToString(CultureInfo.InvariantCulture)
        };
        if (song.Album.Length > 0) fields["album"] = song.Album;
        if (item.StartedAt is long start)
        {
            fields["timestamp"] = start.ToString(CultureInfo.InvariantCulture);
            var xml = await Call("track.scrobble", fields, token);
            if ((string?)xml.Element("scrobbles")?.Attribute("accepted") != "1") throw new LastFmError(0);
        }
        else
        {
            var xml = await Call("track.updateNowPlaying", fields, token);
            if ((string?)xml.Element("nowplaying")?.Element("ignoredMessage")?.Attribute("code") != "0")
                throw new LastFmError(0);
        }
    }
}
