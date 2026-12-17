// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

// A session-scoped view of the explicit queue. Opaque selection keys
// distinguish repeats without exposing private positions or the revision
// hash (which includes even the tracks this plugin cannot see).
internal sealed class CiderQueue
{
    private readonly Dictionary<string, int> positions = [];
    private readonly JsonArray? source;
    internal readonly string Revision;
    internal readonly JsonArray Songs = [];

    internal CiderQueue(JsonArray? queue)
    {
        source = queue;
        Revision = RemoteQueue.Revision((queue ?? []).Select(song => song?["id"]?.ToString() ?? ""));
        if (queue == null) return;
        foreach (var (index, node) in queue.Index())
        {
            if (node is not JsonObject song || !FavoriteSongs.Eligible(song)) continue;
            var key = Guid.NewGuid().ToString("N");
            positions.Add(key, index);
            Songs.Add(new JsonObject
            {
                ["key"] = key, ["id"] = song["id"]!.ToString(), ["title"] = song["title"]?.ToString(),
                ["artist"] = song["artist"]?.ToString(), ["album"] = song["album"]?.ToString(),
                ["duration"] = song["duration"]?.DeepClone(), ["explicit"] = song["explicit"]?.DeepClone()
            });
            if (positions.Count == 100) break;
        }
    }

    // Library updates replace the whole snapshot. The library checks the
    // revision again under its lock to catch concurrent changes on disk.
    internal bool Current(JsonArray? queue) => ReferenceEquals(queue, source);
    internal int Select(JsonArray? queue, string key) => Current(queue) ? positions.GetValueOrDefault(key, -1) : -1;
}
