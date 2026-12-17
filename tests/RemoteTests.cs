// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using PearMusic;

internal static class RemoteTests
{
    internal static void Run()
    {
        static void Check(bool ok) { if (!ok) throw new Exception("Remote permission or queue check failed."); }
        var folder = Directory.CreateTempSubdirectory("pear-remote-");
        try
        {
            var library = new Library(Path.Combine(folder.FullName, "store", "library.json"));
            JsonObject Run(string cmd, JsonObject? args = null) =>
                JsonNode.Parse(library.Command(cmd, args ?? new()))!.AsObject();
            RemoteQueue Snapshot() => new(Run("library")["queue"]!.AsArray());
            foreach (var id in new[] { "54", "67", "54" })
                Run("enqueue", new() { ["track"] = new JsonObject
                {
                    ["id"] = id, ["title"] = "Song " + id, ["artist"] = "Singer",
                    ["url"] = "https://music.apple.com/us/song/title/" + id + "?private",
                    ["artwork"] = "https://img.mzstatic.com/private"
                }});
            var q = Snapshot();
            Check(q.Count == 3 && q.Json.Contains("Singer") && !q.Json.Contains("private"));
            Check(!q.Json.Contains("url") && !q.Json.Contains("artwork") && !q.Json.Contains("\"id\""));
            string version = q.Version;
            Check(RemoteInput.Parse("remove", version + ":1", out var pick));
            foreach (var cmd in new[] { "remove", "play-queued", "up", "down" })
            {
                Check(pick.Allowed(cmd, true, false, q, "", 0));
                Check(!pick.Allowed(cmd, false, true, q, "", 0));
                Check(!pick.Allowed(cmd, true, true, null, "", 0));
                Check(!(pick with { Value = 3 }).Allowed(cmd, true, true, q, "", 0));
            }
            Check(!(pick with { Value = 0 }).Allowed("up", true, true, q, "", 0));
            Check(!(pick with { Value = 2 }).Allowed("down", true, true, q, "", 0));
            Check(RemoteInput.Parse("seek", "67:44", out var seek));
            Check(seek.Allowed("seek", true, true, null, "67", 50));
            Check(!seek.Allowed("seek", false, true, q, "67", 50));
            Check(!seek.Allowed("seek", true, false, q, "67", 50));
            Check(!seek.Allowed("seek", true, true, q, "68", 50));
            Check(!seek.Allowed("seek", true, true, q, "67", 44));
            Check(RemoteInput.Parse("volume", "0", out var volume));
            Check(volume.Allowed("volume", true, true, null, "", 0));
            Check(!volume.Allowed("volume", true, false, null, "", 0));

            // Direct selection must consume one occurrence and leave all others ordered.
            var pop = Run("nextInQueue", new() { ["position"] = 1, ["expectedQueue"] = version });
            Check(pop["next"]!["id"]!.ToString() == "67");
            var after = Snapshot();
            Check(after.Count == 2 && after.Version != version && !pick.Allowed("remove", true, true, after, "", 0));
            foreach (var cmd in new[] { "moveQueued", "removeQueued", "nextInQueue" })
            {
                try
                {
                    Run(cmd, new() { ["position"] = 0, ["to"] = 1, ["expectedQueue"] = version });
                    throw new Exception("Stale queue mutation accepted.");
                }
                catch (ArgumentException) { }
                Check(Snapshot().Version == after.Version);
            }
            Run("removeQueued", new() { ["position"] = 0, ["expectedQueue"] = after.Version });
            Check(Snapshot().Count == 1);
        }
        finally { folder.Delete(true); }
    }
}
