// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal enum CatalogTarget { Search, Browse, Song, Video, InvalidSong }

internal static class CatalogLink
{
    private static bool ValidId(string id) =>
        id.Length is > 0 and <= 20 && id[0] != '0' && id.All(char.IsAsciiDigit);

    // Handle explicit song links before opening album and playlist pages in
    // the library. The last path component of an album link is the album ID.
    public static CatalogTarget Parse(string input, out string songId)
    {
        songId = "";
        if (!MusicSurface.IsMusic(input)) return CatalogTarget.Search;
        if (input.Any(c => char.IsControl(c) || char.IsWhiteSpace(c) || c == '\\'))
            return CatalogTarget.InvalidSong;

        var uri = new Uri(input);
        var path = uri.AbsolutePath.TrimEnd('/').Split('/');
        int kind = path.Length > 1 && path[1].Length == 2 && path[1].All(char.IsAsciiLetter) ? 2 : 1;
        if (path.Length <= kind || path[kind] is not ("song" or "album" or "music-video")) return CatalogTarget.Browse;
        string? item = null;
        foreach (var field in uri.Query.TrimStart('?').Split('&'))
        {
            var parts = field.Split('=', 2);
            if (Uri.UnescapeDataString(parts[0]) != "i") continue;
            if (item != null || parts.Length != 2 || !ValidId(parts[1])) return CatalogTarget.InvalidSong;
            item = parts[1];
        }
        bool album = path[kind] == "album";
        if (album && item == null) return CatalogTarget.Browse;
        if (path.Length - kind is not (2 or 3) || path[kind + 1] == "" || !ValidId(path[^1]))
            return CatalogTarget.InvalidSong;
        if (!album && item != null && item != path[^1]) return CatalogTarget.InvalidSong;
        songId = item ?? path[^1];
        return path[kind] == "music-video" ? CatalogTarget.Video : CatalogTarget.Song;
    }

    public static AppleView? Collection(string input)
    {
        if (!MusicSurface.IsMusic(input) || input.Any(c => char.IsControl(c) || char.IsWhiteSpace(c) || c == '\\'))
            return null;
        var path = new Uri(input).AbsolutePath.TrimEnd('/').Split('/');
        int kind = path.Length > 1 && path[1].Length == 2 && path[1].All(char.IsAsciiLetter) ? 2 : 1;
        if (path.Length - kind is not (2 or 3) || path[kind + 1].Length == 0) return null;
        var id = path[^1];
        return path[kind] switch
        {
            "album" when ValidId(id) => new("catalog-albums", id, "Album"),
            "artist" when ValidId(id) => new("catalog-artists", id, "Artist"),
            "playlist" when id.Length is > 3 and <= 128 && id.StartsWith("pl.", StringComparison.Ordinal) &&
                id.Skip(3).All(c => char.IsAsciiLetterOrDigit(c) || c is '_' or '-') => new("catalog-playlists", id, "Playlist"),
            _ => null
        };
    }

    // Use the player's metadata for previously unseen songs. Keep tracking
    // parameters and fragments from a pasted URL out of history and presence.
    public static JsonObject Track(string id, IEnumerable<JsonObject> known)
    {
        if (!ValidId(id)) throw new ArgumentException("Choose an Apple Music song.");
        return known.FirstOrDefault(track => track["id"]?.ToString() == id && (string?)track["kind"] != "music-video") ?? new JsonObject
        {
            ["id"] = id, ["title"] = "Apple Music song", ["url"] = $"https://music.apple.com/song/{id}",
            ["pendingMetadata"] = true
        };
    }

    public static JsonObject Video(string id, string market, IEnumerable<JsonObject> known)
    {
        if (!ValidId(id) || market.Length != 2 || !market.All(char.IsAsciiLetterLower))
            throw new ArgumentException("Choose an Apple Music video and storefront.");
        return known.FirstOrDefault(track => track["id"]?.ToString() == id && (string?)track["kind"] == "music-video") ?? new JsonObject
        {
            ["id"] = id, ["kind"] = "music-video", ["title"] = "Apple Music video",
            ["url"] = $"https://music.apple.com/{market}/music-video/{id}", ["pendingMetadata"] = true
        };
    }
}
