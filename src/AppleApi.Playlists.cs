// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal sealed partial class AppleApi
{
    internal static bool LibraryPlaylistId(string id) => CollectionId("playlists", id);

    internal async Task<(List<(string Id, string Name)> Items, int? Next)> EditablePlaylists(
        int offset, CancellationToken token)
    {
        if (offset < 0) throw new ArgumentOutOfRangeException(nameof(offset));
        var (data, next) = await CollectionPage($"/v1/me/library/playlists?limit=100&offset={offset}", 100, token);
        var result = new List<(string, string)>();
        foreach (var item in data.OfType<JsonObject>())
        {
            var id = CollectionString(item["id"]);
            if (CollectionString(item["type"]) != "library-playlists" || !LibraryPlaylistId(id) ||
                item["attributes"] is not JsonObject a || CollectionFlag(a["canEdit"]) != true) continue;
            var name = Label(a["name"]);
            if (name.Length > 0) result.Add((id, name));
        }
        return (result, CollectionOffset(next, offset));
    }

    // The queue may deliberately repeat a track. Preserve its order, and
    // submit only catalog song identifiers, never local paths or metadata.
    internal static string[] PlaylistSongIds(IEnumerable<JsonObject> source) =>
        source.Where(FavoriteSongs.Eligible).Select(s => CollectionString(s["id"])).ToArray();

    private static JsonObject PlaylistTracks(string[] songs)
    {
        var data = new JsonArray();
        foreach (var id in songs)
        {
            if (!IsSongNumber(id)) throw new ArgumentException("Choose Apple Music catalog songs.");
            data.Add(new JsonObject { ["id"] = id, ["type"] = "songs" });
        }
        return new() { ["data"] = data };
    }

    // Include initial tracks in the create request. Neither mutation is
    // idempotent, so a timeout must never trigger an automatic second POST.
    internal async Task<string> CreatePlaylist(string name, string[] songs, CancellationToken token)
    {
        name = name.Trim();
        if (name.Length == 0 || name.Any(char.IsControl)) throw new ArgumentException("Enter a playlist name.");
        var request = new JsonObject { ["attributes"] = new JsonObject { ["name"] = name, ["isPublic"] = false } };
        if (songs.Length != 0) request["relationships"] = new JsonObject { ["tracks"] = PlaylistTracks(songs) };
        var result = await SendAsync(HttpMethod.Post, "/v1/me/library/playlists", true, token, request.ToJsonString());
        if (result["data"] is not JsonArray { Count: 1 } data || data[0] is not JsonObject playlist ||
            CollectionString(playlist["type"]) != "library-playlists" || !LibraryPlaylistId(CollectionString(playlist["id"])))
            throw new IOException("Apple didn’t confirm the playlist ID. Check your library before trying again.");
        return CollectionString(playlist["id"]);
    }

    internal async Task AddToPlaylist(string id, string[] songs, CancellationToken token)
    {
        if (!LibraryPlaylistId(id)) throw new ArgumentException("Choose a library playlist ID beginning with p.");
        if (songs.Length == 0) throw new ArgumentException("Choose at least one Apple Music song.");
        await SendAsync(HttpMethod.Post, $"/v1/me/library/playlists/{id}/tracks", true, token, PlaylistTracks(songs).ToJsonString());
    }
}
