// SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;
using System.Net;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

internal sealed partial class AppleApi
{
    internal string CatalogMarket { get; set; } = "us";

    private static string CollectionString(JsonNode? node) =>
        node is JsonValue v && v.TryGetValue<string>(out var s) ? s : "";

    private static bool? CollectionFlag(JsonNode? node) =>
        node is JsonValue v && v.TryGetValue<bool>(out var flag) ? flag : null;

    private static string Label(JsonNode? value, JsonNode? fallback = null)
    {
        var text = CollectionString(value).Trim();
        if (text.Length == 0) text = CollectionString(fallback).Trim();
        return text.Length <= 512 ? text : text[..(char.IsHighSurrogate(text[511]) ? 511 : 512)];
    }

    private static bool IsSongNumber(string id) =>
        id is { Length: > 0 and <= 20 } && id[0] != '0' && id.All(char.IsAsciiDigit);

    private static string CollectionNumber(JsonNode? node)
    {
        var id = node?.GetValueKind() == JsonValueKind.Number ? node.ToString() : CollectionString(node);
        return IsSongNumber(id) ? id : "";
    }

    private static bool CollectionId(string category, string id)
    {
        if (category is "catalog-albums" or "catalog-artists") return IsSongNumber(id);
        var prefix = category switch
        {
            "playlists" => "p.", "albums" => "l.", "artists" => "r.", "catalog-playlists" => "pl.", _ => ""
        };
        return prefix.Length > 0 && id.Length > prefix.Length && id.Length <= 128 &&
            id.StartsWith(prefix, StringComparison.Ordinal) &&
            id.Skip(prefix.Length).All(c => char.IsAsciiLetterOrDigit(c) || c is '_' or '-');
    }

    private static string CollectionArt(JsonObject? attributes)
    {
        var raw = CollectionString((attributes?["artwork"] as JsonObject)?["url"]);
        if (raw.Length is 0 or > 2048 || raw.Any(c => char.IsControl(c) || c == '\\')) return "";
        var url = raw.Replace("{w}", "320").Replace("{h}", "320");
        if (!Uri.TryCreate(url, UriKind.Absolute, out var uri) || uri.Scheme != "https" ||
            !uri.IsDefaultPort || uri.UserInfo.Length > 0 ||
            !uri.Host.EndsWith(".mzstatic.com", StringComparison.OrdinalIgnoreCase) ||
            !uri.Host.Split('.').All(s => s.Length > 0 && s.All(c => char.IsAsciiLetterOrDigit(c) || c == '-')))
            return "";
        return uri.GetLeftPart(UriPartial.Path);
    }

    private static JsonObject? FirstRelated(JsonObject? item, string name) =>
        ((item?["relationships"] as JsonObject)?[name] as JsonObject)?["data"] is JsonArray { Count: > 0 } data
            ? data[0] as JsonObject : null;

    // Share the display projection with public charts and search. Do not keep
    // whole response objects, signed URLs, or account data in the song model.
    internal static JsonObject? MapCatalogSong(JsonObject item, string market)
    {
        if (market.Length != 2 || !market.All(char.IsAsciiLetterLower) ||
            CollectionString(item["type"]) != "songs" || !IsSongNumber(CollectionString(item["id"]))) return null;
        var a = item["attributes"] as JsonObject;
        if (a == null) return null;
        var song = CollectionCard(a, null);
        if (song == null) return null;
        AddSongFields(song, item, item);
        if (CollectionString(song["url"]) == "") song["url"] = $"https://music.apple.com/{market}/song/{song["id"]}";
        song["explicit"] = CollectionString(a["contentRating"]) == "explicit";
        return song;
    }

    private static JsonObject? CollectionCard(JsonObject? a, JsonObject? info)
    {
        var title = Label(a?["name"], info?["name"]);
        if (title == "") return null;
        var artwork = CollectionArt(a);
        return new JsonObject
        {
            ["title"] = title, ["artist"] = Label(a?["artistName"], info?["artistName"]),
            ["artwork"] = artwork.Length > 0 ? artwork : CollectionArt(info)
        };
    }

    private static void AddSongFields(JsonObject song, JsonObject item, JsonObject? catalog)
    {
        var a = item["attributes"] as JsonObject;
        var info = catalog?["attributes"] as JsonObject;
        var id = ReferenceEquals(item, catalog) ? "" : CollectionNumber((a?["playParams"] as JsonObject)?["catalogId"]);
        if (id == "") id = CollectionNumber(catalog?["id"]);
        song["id"] = id;
        song["album"] = Label(a?["albumName"], info?["albumName"]);
        song["duration"] = (a?["durationInMillis"] ?? info?["durationInMillis"]) is JsonValue duration &&
            duration.TryGetValue<double>(out var ms) && ms is > 0 and <= 604800000 ? (int)(ms / 1000) : 0;

        var url = CollectionString(info?["url"]);
        var albumId = CollectionNumber(FirstRelated(catalog, "albums")?["id"]);
        song["url"] = "";
        if (id.Length > 0 && url.Length <= 2048 && CatalogLink.Parse(url, out var linked) == CatalogTarget.Song && linked == id)
        {
            var path = new Uri(url).GetLeftPart(UriPartial.Path);
            if (CatalogLink.Collection(path) is { Category: "catalog-albums" } album)
            {
                path += "?i=" + id;
                if (albumId.Length == 0) albumId = album.Id;
            }
            song["url"] = path;
        }
        if (albumId.Length > 0) song["albumId"] = albumId;
    }

    private static JsonObject? CollectionRow(JsonObject item, string rows, bool catalog, bool filter, ref bool incomplete)
    {
        string type = CollectionString(item["type"]);
        if (type != "" && type != (catalog ? rows : "library-" + rows) && !(rows == "songs" && type == "songs"))
            return null;
        var a = item["attributes"] as JsonObject;
        var related = type == "songs" ? item : FirstRelated(item, "catalog");
        var info = related?["attributes"] as JsonObject;
        if (filter)
        {
            var favorite = CollectionFlag(a?["inFavorites"] ?? info?["inFavorites"]);
            if (!favorite.HasValue) incomplete = true;
            if (favorite != true) return null;
        }
        var row = CollectionCard(a, info);
        if (row == null) return null;
        if (rows == "songs")
        {
            AddSongFields(row, item, related);
            row["libraryId"] = type == "songs" ? "" : Label(item["id"]);
        }
        else
        {
            var id = CollectionString(item["id"]);
            if (!CollectionId(catalog ? "catalog-" + rows : rows, id)) return null;
            row["id"] = id;
            if (CollectionString(row["artist"]) == "") row["artist"] = Label(a?["curatorName"], info?["curatorName"]);
        }
        return row;
    }

    // Never follow a server-provided URL. Rebuild the original request with
    // just its one strictly increasing, bounded offset.
    private static int? CollectionOffset(JsonNode? value, int start)
    {
        if (value == null) return null;
        var text = CollectionString(value);
        if (text.Length is 0 or > 4096 || !Uri.TryCreate(new Uri("https://music.apple.com"), text, out var uri))
            throw new InvalidDataException();
        int? next = null;
        foreach (var field in uri.Query.TrimStart('?').Split('&'))
        {
            var pair = field.Split('=', 2);
            if (WebUtility.UrlDecode(pair[0]) != "offset") continue;
            if (next.HasValue || pair.Length != 2) throw new InvalidDataException();
            var digits = WebUtility.UrlDecode(pair[1]);
            if (!digits.All(char.IsAsciiDigit) || !int.TryParse(digits, NumberStyles.None, CultureInfo.InvariantCulture, out var n) ||
                n <= start) throw new InvalidDataException();
            next = n;
        }
        return next ?? throw new InvalidDataException();
    }

    private async Task<(JsonArray Data, JsonNode? Next)> CollectionPage(string path, int limit, CancellationToken token,
        bool personal = true)
    {
        token.ThrowIfCancellationRequested();
        var result = await SendAsync(HttpMethod.Get, path, personal, token);
        token.ThrowIfCancellationRequested();
        if (result["errors"] is not (null or JsonArray { Count: 0 }) ||
            result["data"] is not JsonArray data || data.Count > limit) throw new InvalidDataException();
        return (data, result["next"]);
    }

    // The automatic playlist also contains favorites absent from Library Songs.
    private async Task<string> FavoritePlaylist(CancellationToken token)
    {
        int? offset = 0;
        for (int page = 0; page < 8 && offset.HasValue; page++)
        {
            var (items, next) = await CollectionPage($"/v1/me/library/playlists?limit=100&offset={offset}&l=en-US", 100, token);
            foreach (var item in items.OfType<JsonObject>())
            {
                var a = item["attributes"] as JsonObject;
                if (CollectionFlag(a?["canEdit"]) != false || CollectionString(item["type"]) is not ("" or "library-playlists") ||
                    Label(a?["name"]).ToLowerInvariant() is not ("favorite songs" or "favourite songs" or "เพลงโปรด" or
                        "เพลงที่ชื่นชอบ" or "お気に入りの曲")) continue;
                var id = CollectionString(item["id"]);
                if (CollectionId("playlists", id)) return id;
            }
            offset = CollectionOffset(next, offset.Value);
        }
        return "";
    }

    private async Task<JsonObject> LiveStations(string market, CancellationToken token)
    {
        var (items, _) = await CollectionPage($"/v1/catalog/{market}/stations?filter%5Bfeatured%5D=apple-music-live-radio",
            100, token, personal: false);
        var songs = new JsonArray();
        foreach (var item in items.OfType<JsonObject>())
        {
            var id = CollectionString(item["id"]);
            var a = item["attributes"] as JsonObject;
            if (CollectionString(item["type"]) != "stations" || !id.StartsWith("ra.", StringComparison.Ordinal) ||
                !IsSongNumber(id[3..]) || a == null || CollectionFlag(a["isLive"]) == false) continue;
            var title = Label(a["name"]);
            if (title == "") continue;
            var artist = Label(a["stationProviderName"], (a["editorialNotes"] as JsonObject)?["tagline"]);
            var url = CollectionString(a["url"]);
            var link = $"https://music.apple.com/{market}/station/{id}";
            if (url.Length <= 2048 && MusicSurface.IsMusic(url) && !url.Any(c => char.IsControl(c) || c == '\\'))
            {
                var uri = new Uri(url);
                var parts = uri.AbsolutePath.Split('/');
                if (parts.Length >= 4 && parts[1].Length == 2 && parts[1].All(char.IsAsciiLetterLower) &&
                    parts[2] == "station" && parts[^1] == id) link = uri.GetLeftPart(UriPartial.Path);
            }
            songs.Add(new JsonObject { ["id"] = id, ["title"] = title, ["url"] = link,
                ["artist"] = artist == "" ? "Apple Music Radio" : artist, ["artwork"] = CollectionArt(a) });
        }
        return new() { ["songs"] = songs, ["more"] = false };
    }

    internal async Task<JsonObject> Library(int offset, bool favorites, string category, string id, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (offset < 0 || id == null || (id == ""
            ? category is not ("songs" or "playlists" or "albums" or "artists" or "stations")
            : favorites || !CollectionId(category, id)) || (category == "stations" && (favorites || offset != 0)))
            return new() { ["error"] = "Choose an Apple Music collection." };

        var view = new AppleView(category, id);
        string rows = view.Kind;
        // Capture the selected storefront for the entire request, including
        // any sparse pages. Public catalog requests do not need an account.
        var market = view.Catalog || category == "stations" ? CatalogMarket : "";
        if ((view.Catalog || category == "stations") && (market.Length != 2 || !market.All(char.IsAsciiLetterLower)))
            return new() { ["error"] = "Choose an Apple Music storefront." };
        try
        {
            if (category == "stations") return await LiveStations(market, token);
            string playlist = favorites && category == "songs" ? await FavoritePlaylist(token) : "";
            bool filter = favorites && playlist == "";
            string path = view.Catalog ? $"/v1/catalog/{market}/{view.Tab}" : "/v1/me/library/" + category;
            if (playlist != "") path = $"/v1/me/library/playlists/{playlist}/tracks";
            else if (!view.Root) path += "/" + id + (rows == "albums" ? "/albums" : "/tracks");
            var options = view.Catalog ? "" : "&include=catalog";
            if (filter) options += "&extend=inFavorites";
            bool incomplete = false;
            var songs = new JsonArray();
            int? cursor = offset;
            for (int page = 0; page < 6 && cursor.HasValue && songs.Count == 0; page++)
            {
                var (items, next) = await CollectionPage($"{path}?limit=50&offset={cursor}{options}", 50, token,
                    personal: !view.Catalog);
                foreach (var item in items.OfType<JsonObject>())
                    if (CollectionRow(item, rows, view.Catalog, filter, ref incomplete) is { } row) songs.Add(row);
                cursor = CollectionOffset(next, cursor.Value);
            }
            // Most library songs already have a canonical Apple link. Resolve
            // the account region only when a missing link needs constructing.
            if (rows == "songs")
                foreach (var song in songs.OfType<JsonObject>())
                    if (CollectionString(song["url"]) == "" && CollectionString(song["id"]) != "")
                    {
                        if (market == "") market = await Storefront(token);
                        song["url"] = $"https://music.apple.com/{market}/song/{song["id"]}";
                    }
            token.ThrowIfCancellationRequested();
            var result = new JsonObject { ["songs"] = songs, ["more"] = cursor.HasValue };
            if (cursor.HasValue) result["nextOffset"] = cursor.Value;
            if (incomplete) result["warning"] = "Apple did not return all favorite statuses. Some favorites may be missing.";
            else if (filter && category == "songs")
                result["warning"] = "Favorite Songs playlist unavailable. Only favorites in your Apple library are shown.";
            return result;
        }
        catch (Exception)
        {
            token.ThrowIfCancellationRequested();
            var target = favorites ? "favorite " + rows : category == "stations" ? "live radio" :
                view.Root ? "the library" : "the " + rows;
            return new() { ["error"] = $"Apple Music could not load {target}. Try again." };
        }
    }

    internal async Task<Dictionary<string, bool>> FavoriteFlags(string[] ids, bool? desired, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (ids.Length is 0 or > 50 || (desired.HasValue && ids.Length != 1)) return [];
        // Snapshot validated IDs before awaiting. A changed selection must not
        // redirect an in-flight mutation to a different song.
        var requested = new HashSet<string>(ids, StringComparer.Ordinal);
        if (!requested.All(IsSongNumber)) return [];
        try
        {
            var market = await Storefront(token);
            string path = $"/v1/catalog/{market}/songs?ids={string.Join(',', requested)}&extend=inFavorites";
            async Task<Dictionary<string, bool>> Read()
            {
                var (data, _) = await CollectionPage(path, 50, token);
                var result = new Dictionary<string, bool>(StringComparer.Ordinal);
                foreach (var item in data.OfType<JsonObject>())
                {
                    var id = CollectionString(item["id"]);
                    if (CollectionString(item["type"]) == "songs" && requested.Contains(id) &&
                        CollectionFlag((item["attributes"] as JsonObject)?["inFavorites"]) is bool flag)
                        result[id] = flag;
                }
                return result;
            }
            var flags = await Read();
            if (!desired.HasValue) return flags;
            string song = requested.Single();
            if (!flags.TryGetValue(song, out var current)) return [];
            if (current == desired.Value) return flags;
            token.ThrowIfCancellationRequested();
            var response = await SendAsync(desired.Value ? HttpMethod.Post : HttpMethod.Delete,
                "/v1/me/favorites?ids%5Bsongs%5D=" + song, true, token);
            if (response["errors"] is not (null or JsonArray { Count: 0 })) return [];
            // An accepted change can take time to appear. Retry reads only.
            foreach (int delay in new[] { 0, 350, 900, 1800 })
            {
                if (delay != 0) await Task.Delay(delay, token);
                flags = await Read();
                if (flags.TryGetValue(song, out var confirmed) && confirmed == desired.Value) return flags;
            }
        }
        catch (Exception) { token.ThrowIfCancellationRequested(); }
        return [];
    }
}
