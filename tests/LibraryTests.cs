// SPDX-License-Identifier: GPL-3.0-only
using System;
using System.IO;
using System.Linq;
using System.Text.Json.Nodes;

namespace PearMusic;

internal static class LibraryTests
{
    private static void Check(bool ok, string reason)
    {
        if (!ok) throw new Exception("Library test failed: " + reason);
    }

    private static JsonObject Song(string id) => new()
    {
        ["id"] = id == "123" ? JsonValue.Create(123) : JsonValue.Create(id),
        ["title"] = "Track " + id, ["artist"] = "Artist " + id,
        ["url"] = "https://music.apple.com/th/song/test/" + id,
        ["artwork"] = "https://is1-ssl.mzstatic.com/art.jpg",
        ["duration"] = 122.5, ["explicit"] = true, ["ignored"] = "private"
    };

    private static void Order(JsonNode snapshot, string property, string expected)
    {
        var ids = snapshot[property]!.AsArray().Select(n => n!["id"]!.GetValue<string>());
        Check(string.Join(" ", ids) == expected, property + " order");
    }

    public static void Run()
    {
        var folder = Directory.CreateTempSubdirectory("pear-music-tests-");
        try
        {
            string path = Path.Combine(folder.FullName, "data", "library.json");
            var lib = new Library(path);
            JsonObject Run(string action, JsonObject? args = null) =>
                JsonNode.Parse(lib.Command(action, args ?? new JsonObject()))!.AsObject();
            JsonObject Put(string action, string id, int list = 1) =>
                Run(action, new JsonObject { ["track"] = Song(id), ["playlist"] = list });
            void Reject(string action, JsonObject args)
            {
                string before = Run("library").ToJsonString();
                try
                {
                    Run(action, args);
                    throw new Exception("Should reject " + action);
                }
                catch (Exception ex) when (ex is ArgumentException or InvalidOperationException) { }
                Check(Run("library").ToJsonString() == before, "rollback on " + action);
            }

            var made = Run("newPlaylist", new() { ["name"] = "Desk mix", ["track"] = Song("123") });
            Order(made["playlists"]![0]!, "tracks", "123");
            Run("deletePlaylist", new() { ["playlist"] = 1 });
            File.Delete(path);
            var empty = Run("library");
            Check(empty["next"] == null && empty["stats"]!["plays"]!.GetValue<int>() == 0, "empty snapshot");
            Put("enqueue", "123");
            Put("enqueue", "i.Track-2");
            Put("enqueue", "123");
            Order(Put("playNext", "C"), "queue", "C 123 i.Track-2 123");
            Order(Run("moveQueued", new() { ["position"] = 2, ["to"] = 0 }), "queue", "i.Track-2 C 123 123");
            Run("moveQueued", new() { ["position"] = 1, ["to"] = 3 });
            Reject("moveQueued", new() { ["position"] = 0, ["to"] = 4 });
            Reject("moveQueued", new() { ["position"] = 0.5, ["to"] = 1 });
            Reject("removeQueued", new() { ["position"] = -1 });
            Run("removeQueued", new() { ["position"] = 2 });
            var popped = Run("nextInQueue");
            Check(popped["next"]!["id"]!.GetValue<string>() == "i.Track-2", "pop returns old head");
            Order(popped, "queue", "123 C");
            Order(popped, "history", "");
            Run("clearQueue");
            Check(Run("nextInQueue")["next"] is null, "empty pop");

            Put("star", "123");
            Put("star", "i.Track-2");
            Put("recent", "123");
            Put("recent", "i.Track-2");
            Put("recent", "123");
            lib = new Library(path);
            var loaded = Run("library");
            Order(loaded, "favorites", "i.Track-2 123");
            Order(loaded, "history", "123 i.Track-2");
            var song = loaded["history"]![0]!.AsObject();
            Check(song["plays"]!.GetValue<int>() == 2 && song["lastPlayed"]!.GetValue<long>() > 0, "play counts");
            Check(song["duration"]!.GetValue<double>() == 122.5 && song["explicit"]!.GetValue<bool>() &&
                !song.ContainsKey("ignored"), "persist only track fields");
            var stats = loaded["stats"]!;
            Check(stats["topArtist"]!.GetValue<string>() == "Artist 123" && stats["plays"]!.GetValue<int>() == 3 &&
                stats["uniqueTracks"]!.GetValue<int>() == 2 && stats["topArtistPlays"]!.GetValue<int>() == 2, "stats");
            Run("star", new() { ["track"] = new JsonObject { ["id"] = "123" } });
            var cleared = Run("clearHistory");
            Order(cleared, "favorites", "i.Track-2");
            Order(cleared, "history", "");
            Check(cleared["stats"]!["plays"]!.GetValue<int>() == 0, "clear stats");

            var created = Run("newPlaylist", new() { ["name"] = "  雪  " });
            Check(created["playlists"]![0]!["name"]!.GetValue<string>() == "雪", "trim playlist");
            Run("newPlaylist", new() { ["name"] = "Rock 'n' roll" });
            Reject("newPlaylist", new() { ["name"] = " " });
            Reject("renamePlaylist", new() { ["name"] = "ROCK 'n' ROLL", ["playlist"] = 1 });
            Run("renamePlaylist", new() { ["name"] = "Relax", ["playlist"] = 1 });
            Put("addToPlaylist", "123");
            Put("addToPlaylist", "i.Track-2");
            Put("addToPlaylist", "123", 2);
            var duplicate = Song("123");
            duplicate["title"] = "Wrong";
            Reject("addToPlaylist", new() { ["playlist"] = 1, ["track"] = duplicate });
            Reject("addToPlaylist", new() { ["playlist"] = 99, ["track"] = Song("C") });
            Reject("removeFromPlaylist", new() { ["playlist"] = 1, ["track"] = "bad", ["position"] = 0 });
            Order(Run("library")["playlists"]![1]!, "tracks", "123 i.Track-2");
            Run("removeFromPlaylist", new() { ["playlist"] = 1, ["position"] = 0 });
            var removed = Run("removeFromPlaylist", new() { ["playlist"] = 1, ["track"] = Song("i.Track-2") });
            Order(removed["playlists"]![1]!, "tracks", "");
            Order(removed["playlists"]![0]!, "tracks", "123");
            Run("deletePlaylist", new() { ["playlist"] = 2 });
            Reject("deletePlaylist", new() { ["playlist"] = 2 });
            Check(Run("newPlaylist", new() { ["name"] = "Next" })["playlists"]![0]!["id"]!.GetValue<int>() == 3,
                "stable playlist IDs");

            foreach (var url in new[] { "http://music.apple.com/", "https://music.apple.com.evil.invalid/",
                "https://music.apple.com@evil.invalid", "file:///tmp/song", "https://music.apple.com:443/x" })
            {
                var bad = Song("A");
                bad["url"] = url;
                Reject("recent", new() { ["track"] = bad });
            }
            var badArt = Song("A");
            badArt["artwork"] = "https://badmzstatic.com/x";
            Reject("enqueue", new() { ["track"] = badArt });
            Reject("star", new() { ["track"] = Song("../../") });
            Reject("unknown", new());
            if (!OperatingSystem.IsWindows())
                Check(File.GetUnixFileMode(path) == (UnixFileMode.UserRead | UnixFileMode.UserWrite), "private file");
            Check(!Directory.EnumerateFiles(Path.GetDirectoryName(path)!, "*.tmp").Any(), "no leftover temp files");

            // Seed full lists directly to avoid thousands of disk flushes.
            var db = JsonNode.Parse(File.ReadAllText(path))!;
            var queue = db["queue"]!.AsArray();
            var events = db["events"]!.AsArray();
            for (int i = 0; i < 500; ++i)
                queue.Add(JsonValue.Create("i.Track-2"));
            for (int i = 0; i < 2000; ++i)
                events.Add(new JsonObject { ["id"] = "i.Track-2", ["time"] = 2000 - i });
            File.WriteAllText(path, db.ToJsonString());
            Reject("playNext", new() { ["track"] = Song("C") });
            var full = Put("recent", "C");
            Order(full, "history", "C i.Track-2");
            Check(full["stats"]!["plays"]!.GetValue<int>() == 2000 &&
                full["history"]![1]!["plays"]!.GetValue<int>() == 1999, "rolling history window");
            Run("clearHistory");
            Check(!JsonNode.Parse(File.ReadAllText(path))!["tracks"]!.AsObject().ContainsKey("C"),
                "prune orphaned metadata");

            File.WriteAllText(path, "{broken");
            try
            {
                Put("recent", "C");
                throw new Exception("Damaged library was accepted");
            }
            catch (InvalidDataException) { }
            Check(File.ReadAllText(path) == "{broken", "corrupt file preserved");
        }
        finally
        {
            folder.Delete(recursive: true);
        }
    }
}
