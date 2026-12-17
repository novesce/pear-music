// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal static class FavoriteSongs
{
    private static string Id(JsonObject song) =>
        song["id"] is JsonValue value && value.TryGetValue<string>(out var id) ? id : "";

    public static bool Eligible(JsonObject song)
    {
        string id = Id(song);
        if (id.Length is 0 or > 20 || id[0] == '0' || !id.All(char.IsAsciiDigit) ||
            song["stationId"] != null || song["kind"]?.ToString() is not (null or "" or "song")) return false;

        // Older local snapshots kept the Apple URL but dropped the media kind.
        string url = song["url"]?.ToString() ?? "";
        return !url.Contains("/music-video/", StringComparison.OrdinalIgnoreCase) &&
               !url.Contains("/station/", StringComparison.OrdinalIgnoreCase);
    }

    public static List<JsonObject> Merge(IEnumerable<JsonObject> cloud, IEnumerable<JsonObject> local)
    {
        var seen = new HashSet<string>(StringComparer.Ordinal);
        // Unmatched library items have no catalog ID. Keep each one visible.
        bool Include(JsonObject song) => Id(song) is not { Length: > 0 } id || seen.Add(id);
        var apple = cloud.Where(Include).ToList();
        var merged = local.Where(Include).ToList();
        merged.AddRange(apple);
        return merged;
    }
}
