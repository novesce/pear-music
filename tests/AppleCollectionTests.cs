// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using PearMusic;

internal static class AppleCollectionTests
{
    public static void Run()
    {
        static void Check(bool ok, string reason)
        {
            if (!ok) throw new Exception("Apple collection check failed: " + reason);
        }
        var album = CatalogLink.Collection("https://music.apple.com/th/album/name/123?i=456");
        Check(album is { Category: "catalog-albums", Id: "123", Kind: "songs" }, "album parent of a song");
        Check(CatalogLink.Collection("https://music.apple.com/us/playlist/a/pl.123") is
            { Category: "catalog-playlists", Id: "pl.123" }, "playlist link");
        Check(CatalogLink.Collection("https://music.apple.com/artist/123")?.Kind == "albums", "artist opens albums");
        foreach (var invalid in new[] { "http://music.apple.com/album/123", "https://music.apple.com.example/album/123",
            "https://music.apple.com/album/000", "https://music.apple.com/playlist/pl.x%2f1", "https://music.apple.com/album/x/2/1" })
            Check(CatalogLink.Collection(invalid) == null, "invalid collection link");

        var list = new AppleCollection();
        list.Begin(false);
        list.Receive(new() { ["songs"] = new JsonArray(), ["more"] = true, ["nextOffset"] = 300 });
        Check(list.Loaded && list.NextOffset == 300, "an empty filtered page can have a continuation");
        list.Begin(true);
        list.Receive(new() { ["error"] = "offline" });
        Check(list.NextOffset == 300 && list.Error != "", "failed requests preserve the cursor");
        list.Begin(true);
        Check(list.RequestOffset == 300, "retry");
        var song = new JsonObject { ["id"] = "456", ["albumId"] = "123", ["artist"] = "One", ["album"] = "Example" };
        list.Receive(new() { ["songs"] = new JsonArray(song), ["more"] = true, ["nextOffset"] = 300 });
        Check(list.Songs.Count == 1 && list.NextOffset == null && list.Warning != "", "refuse non-advancing cursors");
        list.Begin(false);
        list.Receive(new() { ["error"] = "offline" });
        Check(list.Songs.Count == 1, "a failed refresh keeps loaded songs");
        var other = new JsonObject { ["id"] = "789", ["albumId"] = "123", ["artist"] = "Two", ["album"] = "Example" };
        Check(AppleView.Related([song, other], "albums").Count() == 1, "group by album ID");
        Check(AppleView.Related([song, other], "artists").Count() == 2, "separate artists");
        list.Clear();
        Check(!list.Loaded && list.Songs.Count == 0 && list.Error == "" && list.Warning == "", "sign-out clears data");
    }
}
