// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal sealed partial class AppleApi
{
    internal enum LibrarySave { AlreadySaved, Added, Pending, Busy }

    // Scoped to this account. Keep a short guard for accepted writes that
    // have not yet propagated to the catalog's library relationship.
    private readonly Dictionary<(string Type, string Id), long> librarySaves = [];

    internal async Task<LibrarySave> AddToLibrary(string type, string id, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (type is not ("songs" or "albums" or "music-videos") || !IsSongNumber(id))
            throw new ArgumentException("Choose an Apple Music song, album or music video.");
        var key = (type, id);
        const long busy = long.MaxValue;
        long guard;
        lock (librarySaves)
        {
            long now = Environment.TickCount64;
            foreach (var expired in librarySaves.Where(e => e.Value <= now).Select(e => e.Key).ToArray())
                librarySaves.Remove(expired);
            if (librarySaves.TryGetValue(key, out guard) && guard == busy) return LibrarySave.Busy;
            librarySaves[key] = busy;
        }
        try
        {
            var market = await Storefront(token);
            async Task<bool> Saved()
            {
                var result = await SendAsync(HttpMethod.Get, $"/v1/catalog/{market}/{type}/{id}/library", true, token);
                token.ThrowIfCancellationRequested();
                if (result["data"] is not JsonArray items) throw new InvalidDataException();
                if (items.Count == 0 && result["next"] == null) return false;
                if (items.OfType<JsonObject>().Any(item => CollectionString(item["type"]) == "library-" + type &&
                    CollectionString(item["id"]).Length > 0)) return true;
                throw new InvalidDataException();
            }
            if (await Saved()) return LibrarySave.AlreadySaved;
            if (guard != 0) return LibrarySave.Pending;
            token.ThrowIfCancellationRequested();
            await SendAsync(HttpMethod.Post, $"/v1/me/library?ids%5B{type}%5D={id}", true, token);
            guard = Environment.TickCount64 + 30_000;
            // HTTP 202 can also mean Apple ignored an unavailable ID.
            // Verify with bounded reads only. Never resend a mutation.
            try
            {
                foreach (var delay in new[] { 0, 400, 1200 })
                {
                    if (delay != 0) await Task.Delay(delay, token);
                    if (await Saved()) return LibrarySave.Added;
                }
            }
            catch (Exception e) when (e is IOException or InvalidDataException) { token.ThrowIfCancellationRequested(); }
            return LibrarySave.Pending;
        }
        finally
        {
            lock (librarySaves)
            {
                if (guard != 0) librarySaves[key] = guard;
                else librarySaves.Remove(key);
            }
        }
    }
}
