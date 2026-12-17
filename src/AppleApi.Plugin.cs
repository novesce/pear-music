// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal sealed partial class AppleApi
{
    private async Task<string> PluginMarket(CancellationToken token)
    {
        string market = Personal ? await Storefront(token) : CatalogMarket;
        if (!MarketCode(market)) throw new ArgumentException("Choose a catalog region.");
        return market;
    }

    internal async Task<JsonObject> PluginItem(string kind, string id, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (kind is not ("songs" or "albums" or "artists") || !IsSongNumber(id))
            throw new ArgumentException("Choose one catalog song, album or artist.");
        var market = await PluginMarket(token);
        var (rows, next) = await CollectionPage($"/v1/catalog/{market}/{kind}/{id}", 1, token, personal: false);
        if ((!Personal && CatalogMarket != market) || next != null || rows.Count != 1)
            throw new InvalidDataException("The catalog did not return the requested item.");
        return PluginRow(rows[0], kind, market, id);
    }

    internal async Task<JsonArray> PluginAlbums(string id, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (!IsSongNumber(id)) throw new ArgumentException("Choose a catalog artist.");
        var market = await PluginMarket(token);
        // Only the first page. The plugin cannot supply query options or follow next.
        const int limit = 25;
        var path = $"/v1/catalog/{market}/artists/{id}/albums?limit={limit}&offset=0";
        var (rows, _) = await CollectionPage(path, limit, token, personal: false);
        if (!Personal && CatalogMarket != market) throw new InvalidDataException("The catalog region changed.");
        var albums = new JsonArray();
        foreach (var row in rows) albums.Add(PluginRow(row, "albums", market));
        return albums;
    }

    // Project only public fields even when the player already filtered the row.
    private static JsonObject PluginRow(JsonNode? item, string kind, string market, string? expectedId = null)
    {
        if (item is not JsonObject row || CollectionString(row["type"]) != kind ||
            row["attributes"] is not JsonObject source)
            throw new InvalidDataException("The catalog did not return the requested item.");
        var id = CollectionString(row["id"]);
        if (!IsSongNumber(id) || expectedId != null && expectedId != id)
            throw new InvalidDataException("The catalog returned an invalid ID.");

        string Text(string key)
        {
            string value = CollectionString(source[key]);
            return value.Length <= 512 && !value.Any(c => char.IsControl(c) ||
                c is >= '\u2028' and <= '\u202e' or >= '\u2066' and <= '\u2069') ? value.Trim() : "";
        }
        string name = Text("name");
        if (name == "") throw new InvalidDataException("Missing catalog name.");
        var attributes = new JsonObject
        {
            ["name"] = name,
            // A canonical public link drops any opaque tracking parameters.
            ["url"] = $"https://music.apple.com/{market}/{kind[..^1]}/{id}"
        };
        if (kind != "artists" && Text("artistName") is { Length: > 0 } artist)
            attributes["artistName"] = artist;
        if (kind == "albums" && CollectionString(source["upc"]) is { Length: >= 8 and <= 14 } upc &&
            upc.All(char.IsAsciiDigit)) attributes["upc"] = upc;
        if (kind == "songs")
        {
            if (Text("albumName") is { Length: > 0 } album) attributes["albumName"] = album;
            if (source["durationInMillis"] is JsonValue ms && ms.TryGetValue<int>(out int duration) &&
                duration is > 0 and <= 86_400_000) attributes["durationInMillis"] = duration;
            var code = CollectionString(source["isrc"]);
            if (code.Length == 12 && code[..2].All(char.IsAsciiLetterUpper) &&
                code[2..5].All(c => char.IsAsciiLetterUpper(c) || char.IsAsciiDigit(c)) &&
                code[5..].All(char.IsAsciiDigit)) attributes["isrc"] = code;
        }
        return new JsonObject { ["type"] = kind, ["id"] = id, ["attributes"] = attributes };
    }
}
