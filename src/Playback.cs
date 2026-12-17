// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

// A listening session is a snapshot. Reordering or filtering a view never
// changes which song comes next. Explicit queue entries take priority.
internal sealed class Playback
{
    private JsonObject[] tracks = [];
    private int cursor;
    private readonly Stack<JsonObject> previous = new();
    private readonly Stack<JsonObject> forward = new();
    private JsonObject? current;
    private readonly List<int> bag = [];
    private bool shuffled;

    public JsonObject Select(JsonObject args)
    {
        var songs = args["tracks"]?.AsArray() ?? throw new ArgumentException("Select a song.");
        int start = (int?)args["index"] ?? 0;
        if (songs.Count is < 1 or > 1000 || start < 0 || start >= songs.Count)
            throw new ArgumentException("Select a song in this list.");
        tracks = songs.Select(n => n!.AsObject()).ToArray();
        cursor = start;
        previous.Clear();
        forward.Clear();
        bag.Clear();
        shuffled = false;
        return current = tracks[cursor];
    }

    public void Reset()
    {
        current = null;
        tracks = [];
        previous.Clear();
        forward.Clear();
        bag.Clear();
    }

    public JsonObject? Advance(JsonObject args, Func<JsonObject?> dequeue)
    {
        var reverse = (bool?)args["back"] == true;
        var repeat = (int?)args["repeat"] ?? 0;
        bool automatic = (bool?)args["ended"] == true;
        bool shuffle = (bool?)args["shuffle"] == true;
        if (reverse)
        {
            if (!previous.TryPop(out var prev)) return current;
            if (current != null) forward.Push(current);
            return current = prev;
        }
        if (automatic && repeat == 2 && current != null) return current;
        if ((bool?)args["explicit"] == true) forward.Clear();
        JsonObject? next = forward.TryPop(out var restored) ? restored : dequeue();
        if (next == null)
        {
            if (tracks.Length == 0) return null;
            if (shuffle != shuffled)
            {
                shuffled = shuffle;
                bag.Clear();
                if (shuffle) Refill();
            }
            if (shuffle)
            {
                if (bag.Count == 0 && repeat == 0 && automatic) return null;
                if (bag.Count == 0) Refill();
                if (bag.Count > 0)
                {
                    cursor = bag[^1];
                    bag.RemoveAt(bag.Count - 1);
                }
            }
            else
            {
                if (automatic && cursor == tracks.Length - 1 && repeat == 0) return null;
                cursor = (cursor + 1) % tracks.Length;
            }
            next = tracks[cursor];
        }
        if (current != null)
        {
            if (previous.Count >= 500) previous.Clear();
            previous.Push(current);
        }
        return current = next;
    }

    private void Refill()
    {
        for (int i = 0; i < tracks.Length; i++)
            if (i != cursor) bag.Add(i);
        Random.Shared.Shuffle(System.Runtime.InteropServices.CollectionsMarshal.AsSpan(bag));
    }
}
