// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

// A collection ID is meaningful only for its resource type. Never hand an
// album, playlist or artist ID to the song queue, even if it is numeric.
internal sealed record AppleView(string Category = "songs", string Id = "", string Title = "",
    string Artwork = "", string Artist = "")
{
    public bool Root => Id.Length == 0;
    public string Kind => Root ? Category : Category is "artists" or "catalog-artists" ? "albums" : "songs";
    public bool Catalog => Category.StartsWith("catalog-", StringComparison.Ordinal);
    public string Tab => Category.Replace("catalog-", "");
    public static AppleView Open(string category, JsonObject entry) => new(category,
        (string?)entry["id"] ?? "", (string?)entry["title"] ?? "",
        (string?)entry["artwork"] ?? "", (string?)entry["artist"] ?? "");

    public static string AlbumId(JsonObject song)
    {
        var id = (string?)song["albumId"] ?? "";
        if (id.Length is > 0 and <= 20 && id[0] != '0' && id.All(char.IsAsciiDigit)) return id;
        return CatalogLink.Collection((string?)song["url"] ?? "") is { Category: "catalog-albums" } album ? album.Id : "";
    }

    public static IEnumerable<JsonObject> Related(IEnumerable<JsonObject> songs, string kind)
    {
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var song in songs)
        {
            string artist = (string?)song["artist"] ?? "";
            string name = kind == "albums" ? (string?)song["album"] ?? "" : artist;
            string id = kind == "albums" ? AlbumId(song) : "";
            if (name.Length == 0 || !seen.Add(id.Length > 0 ? id : name + "\n" + artist)) continue;
            yield return new JsonObject { ["title"] = name, ["artist"] = artist, ["id"] = id, ["artwork"] = (string?)song["artwork"] };
        }
    }
}
