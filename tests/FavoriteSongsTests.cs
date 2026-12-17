// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal static class FavoriteSongsTests
{
    private static void Check(bool ok, string message)
    {
        if (!ok) throw new Exception("Favorite songs test failed: " + message);
    }

    private static JsonObject Song(string id) => new()
    {
        ["id"] = id, ["title"] = "Song " + id, ["url"] = "https://music.apple.com/th/song/" + id
    };

    public static void Run()
    {
        foreach (var id in new[] { "1", "12345678901234567890" })
            Check(FavoriteSongs.Eligible(Song(id)), "valid song ID");
        foreach (var id in new[] { "", "0", "01", " 42", "42\n", "12.3", "๔๒", "i.42", "ra.42", "123456789012345678901" })
            Check(!FavoriteSongs.Eligible(Song(id)), "invalid song ID");
        Check(!FavoriteSongs.Eligible(new() { ["libraryId"] = "42" }), "library-only ID");
        Check(!FavoriteSongs.Eligible(new() { ["id"] = 42 }), "malformed ID type");
        Check(!FavoriteSongs.Eligible(new() { ["id"] = "42", ["kind"] = "music-video" }), "video");
        Check(!FavoriteSongs.Eligible(new() { ["id"] = "42", ["stationId"] = "ra.42" }), "station");
        Check(!FavoriteSongs.Eligible(new() { ["id"] = "42", ["url"] = "https://music.apple.com/us/music-video/42" }),
            "legacy video without kind");

        var first = Song("1");
        var shared = Song("2");
        var second = Song("3");
        var unavailable = Song("");
        var missing = new JsonObject { ["title"] = "Unmatched" };
        var cloud = new[] { shared, unavailable, Song("2"), missing };
        var local = new[] { first, Song("2"), Song("1"), second };
        Check(FavoriteSongs.Merge(cloud, local).SequenceEqual([first, second, shared, unavailable, missing]),
            "deduplicate by ID, preserve cloud metadata and unplayable entries");
        Check(FavoriteSongs.Merge([], local).SequenceEqual([first, local[1], second]), "local-only favorites");

        var folder = Directory.CreateTempSubdirectory("pear-favorites-");
        try
        {
            var path = Path.Combine(folder.FullName, "library.json");
            var db = new Library(path);
            JsonObject Run(string command, string id) =>
                JsonNode.Parse(db.Command(command, new() { ["track"] = Song(id) }))!.AsObject();
            Run("star", "1");
            Run("star", "2");
            Run("enqueue", "2");
            var removed = Run("unstarLocal", "2");
            Check(removed["favorites"]!.AsArray().Count == 1 && (string?)removed["favorites"]![0]!["id"] == "1",
                "only the synced favorite was removed");
            Check((string?)removed["queue"]![0]!["id"] == "2", "preserve queue");
            db = new Library(path);
            Check(JsonNode.DeepEquals(removed, Run("unstarLocal", "2")), "retry after reopening");
            Check(JsonNode.DeepEquals(removed, Run("unstarLocal", "3")), "never add an absent song");
        }
        finally { folder.Delete(recursive: true); }
    }
}
