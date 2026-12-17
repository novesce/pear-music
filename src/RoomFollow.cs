// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Text.Json;

namespace PearMusic;

// Only a validated song ID and clock can reach the player's follow logic.
// A guest always streams via its own Apple session.
internal sealed class RoomFollow
{
    private static readonly HttpClient Shared = new(new SocketsHttpHandler
    {
        UseProxy = false, UseCookies = false, AllowAutoRedirect = false, ConnectTimeout = TimeSpan.FromSeconds(3)
    }) { Timeout = TimeSpan.FromSeconds(5), MaxResponseContentBufferSize = 16384 };
    private readonly Uri state;
    private readonly string key;
    internal string Address => state.Authority;

    internal RoomFollow(string invitation)
    {
        if (invitation.Length > 150 || !Uri.TryCreate(invitation, UriKind.Absolute, out var link) ||
            link.Scheme != "http" || link.Port < 1024 || !IPAddress.TryParse(link.Host, out var ip) ||
            !ListeningRoom.Private(ip) || link.Fragment.Length != 65 ||
            !link.Fragment.Skip(1).All(char.IsAsciiHexDigit) ||
            invitation != $"http://{ip}:{link.Port}/{link.Fragment}")
            throw new ArgumentException("Choose an invitation from a trusted local Pear room.");
        key = link.Fragment[1..];
        state = new Uri($"http://{ip}:{link.Port}/state");
    }

    internal readonly record struct Clock(string Id, bool Playing, double Position);
    internal async Task<Clock> Read(CancellationToken token)
    {
        using var request = new HttpRequestMessage(HttpMethod.Get, state);
        request.Headers.Add("X-Pear-Key", key);
        using var reply = await Shared.SendAsync(request, token).ConfigureAwait(false);
        reply.EnsureSuccessStatusCode();
        using var body = JsonDocument.Parse(await reply.Content.ReadAsByteArrayAsync(token).ConfigureAwait(false));
        var root = body.RootElement;
        var id = root.GetProperty("song").GetString() ?? "";
        var position = root.GetProperty("position").GetDouble();
        if (!double.IsFinite(position) || position is < 0 or > 604800 ||
            id.Length > 20 || id.StartsWith('0') || !id.All(char.IsAsciiDigit)) throw new InvalidDataException();
        return new(id, id.Length > 0 && root.GetProperty("playing").GetBoolean(), position);
    }

    internal enum Step { Wait, Start, Pause, Resume, Seek }
    internal static Step Decide(Clock host, string localId, bool playing, bool loading, double position)
    {
        if (!host.Playing) return playing || loading ? Step.Pause : Step.Wait;
        if (localId != host.Id) return Step.Start;
        if (loading) return Step.Wait;
        if (!playing) return Step.Resume;
        return Math.Abs(position - host.Position) > 2.0 ? Step.Seek : Step.Wait;
    }
}
