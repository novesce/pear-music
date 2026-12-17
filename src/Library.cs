// SPDX-License-Identifier: GPL-3.0-only
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

/// <summary>Local library. All positions are zero-based. Only recent counts a play.</summary>
internal sealed class Library
{
    private const int MaxQueue = 500, MaxFavorites = 500, MaxPlaylists = 64, MaxEntries = 2000;
    private const int MaxPerPlaylist = 1000, MaxEvents = 2000, MaxHistory = 150;
    private const long MaxBytes = 32 * 1024 * 1024;
    private readonly string path;
    private readonly object gate = new();

    public Library(string path)
    {
        this.path = Path.GetFullPath(path);
        var dir = Path.GetDirectoryName(this.path)!;
        if (OperatingSystem.IsWindows())
            Directory.CreateDirectory(dir);
        else
            Directory.CreateDirectory(dir, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
    }

    private static FileStream PrivateFile(string name, FileMode mode)
    {
        var options = new FileStreamOptions { Mode = mode, Access = FileAccess.Write, Share = FileShare.None };
        if (!OperatingSystem.IsWindows())
            options.UnixCreateMode = UnixFileMode.UserRead | UnixFileMode.UserWrite;
        return new FileStream(name, options);
    }

    public string Command(string action, JsonObject args)
    {
        lock (gate)
        {
            try
            {
                // Serialize separate application instances too. Always work on a fresh
                // snapshot, so a failure leaves neither pending changes nor stale IDs.
                using var lease = PrivateFile(path + ".lock", FileMode.OpenOrCreate);
                var db = Read();
                var next = action == "library" ? null : Change(db, action, args);
                var result = Snapshot(db, next).ToJsonString();
                if (action != "library")
                    Commit(db);
                return result;
            }
            catch (UnauthorizedAccessException e)
            {
                throw new IOException("Check permissions on the local music library.", e);
            }
            catch (IOException e)
            {
                throw new IOException("Cannot access the local music library. Check disk space and other open instances.", e);
            }
        }
    }

    private void Commit(JsonObject db)
    {
        // The temporary file and destination share a filesystem. Flush completely
        // before renaming so an interruption cannot publish a partial document.
        var temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            using (var file = PrivateFile(temp, FileMode.CreateNew))
            {
                using (var writer = new Utf8JsonWriter(file))
                    db.WriteTo(writer);
                if (file.Length > MaxBytes)
                    throw new InvalidOperationException("Library size limit reached. Clear old entries first.");
                file.Flush(flushToDisk: true);
            }
            File.Move(temp, path, overwrite: true);
        }
        finally
        {
            File.Delete(temp);
        }
    }

    // Store one validated document per track. Lists refer to its ID, and the
    // event log includes repeats. An invalid file must never be silently reset.
    private JsonObject Read()
    {
        if (!File.Exists(path))
            return new JsonObject
            {
                ["version"] = 1, ["nextId"] = 1, ["tracks"] = new JsonObject(),
                ["favorites"] = new JsonArray(), ["events"] = new JsonArray(),
                ["queue"] = new JsonArray(), ["playlists"] = new JsonArray()
            };
        try
        {
            using var file = File.OpenRead(path);
            if (file.Length > MaxBytes)
                throw new InvalidDataException("The local music library exceeds 32 MiB.");
            var options = new JsonDocumentOptions { MaxDepth = 12, AllowDuplicateProperties = false };
            var db = JsonNode.Parse(file, documentOptions: options) as JsonObject;
            if (db is null || Integer(db, "version") != 1 || db["tracks"] is not JsonObject tracks ||
                tracks.Count > MaxFavorites + MaxQueue + MaxEntries + MaxEvents)
                throw new InvalidDataException();
            foreach (var pair in tracks.ToArray())
            {
                var song = Track(pair.Value as JsonObject);
                if (Text(song, "id") != pair.Key)
                    throw new InvalidDataException();
                tracks[pair.Key] = song;
            }
            void CheckIds(JsonArray items, int limit)
            {
                if (items.Count > limit || items.Any(item => !tracks.ContainsKey(Id(item))))
                    throw new InvalidDataException();
            }
            CheckIds(List(db, "favorites"), MaxFavorites);
            CheckIds(List(db, "queue"), MaxQueue);
            var events = List(db, "events");
            if (events.Count > MaxEvents || events.Any(e => e is not JsonObject entry ||
                !tracks.ContainsKey(Id(entry["id"])) || entry["time"]?.GetValue<long>() is not > 0))
                throw new InvalidDataException();
            var playlists = List(db, "playlists");
            var nextId = Integer(db, "nextId");
            var ids = new HashSet<int>();
            var remaining = MaxEntries;
            if (playlists.Count > MaxPlaylists || nextId < 1)
                throw new InvalidDataException();
            foreach (var n in playlists)
            {
                if (n is not JsonObject list)
                    throw new InvalidDataException();
                var id = Integer(list, "id");
                if (id < 1 || id >= nextId || !ids.Add(id) || string.IsNullOrWhiteSpace(Text(list, "name", 128)))
                    throw new InvalidDataException();
                var entries = List(list, "tracks");
                CheckIds(entries, Math.Min(remaining, MaxPerPlaylist));
                remaining -= entries.Count;
            }
            return db;
        }
        catch (Exception e) when (e is JsonException or InvalidDataException or InvalidOperationException
            or ArgumentException or FormatException or OverflowException)
        {
            throw new InvalidDataException("The local music library is unreadable. The original file was left intact.", e);
        }
    }

    private static JsonArray List(JsonObject obj, string key) =>
        obj[key] as JsonArray ?? throw new InvalidDataException("Missing library list.");

    private static string Text(JsonObject obj, string key, int limit = 512)
    {
        if (obj[key] is null) return "";
        if (obj[key] is JsonValue node && node.TryGetValue<string>(out var s) && Encoding.UTF8.GetByteCount(s) <= limit)
            return s;
        throw new ArgumentException($"Invalid or overlong {key}.");
    }

    private static double Number(JsonNode? value)
    {
        if (value?.GetValueKind() == JsonValueKind.Number &&
            double.TryParse(value.ToJsonString(), NumberStyles.Float, CultureInfo.InvariantCulture, out var d) &&
            double.IsFinite(d))
            return d;
        throw new ArgumentException("A numeric value is required.");
    }

    private static int Integer(JsonObject obj, string key)
    {
        var number = Number(obj[key]);
        if (number < 0 || number > int.MaxValue || number != Math.Truncate(number))
            throw new ArgumentException($"Invalid {key}.");
        return (int)number;
    }

    private static string Id(JsonNode? node)
    {
        if (node?.GetValueKind() == JsonValueKind.Number)
        {
            var number = Number(node);
            if (number is > 0 and <= 9007199254740991 && Math.Truncate(number) == number)
                return ((long)number).ToString(CultureInfo.InvariantCulture);
        }
        if (node is JsonValue value && value.TryGetValue<string>(out var id) && id.Length is > 0 and <= 128 &&
            id.All(c => char.IsAsciiLetterOrDigit(c) || c is '-' or '_' or '.'))
            return id;
        throw new ArgumentException("This track needs a valid Apple Music ID.");
    }

    private static bool ValidLink(string value, bool artwork)
    {
        if (!value.StartsWith("https://", StringComparison.OrdinalIgnoreCase) ||
            value.Any(c => char.IsControl(c) || char.IsWhiteSpace(c) || c == '\\') ||
            !Uri.TryCreate(value, UriKind.Absolute, out var uri))
            return false;
        var authority = value.AsSpan(8);
        int end = authority.IndexOfAny('/', '?', '#');
        if (end >= 0) authority = authority[..end];
        // Match the raw authority too. No ports, credentials or escaped hostnames.
        if (!authority.Equals(uri.Host, StringComparison.OrdinalIgnoreCase))
            return false;
        return artwork
            ? uri.Host.EndsWith(".mzstatic.com", StringComparison.OrdinalIgnoreCase)
                && uri.Host.Split('.').All(label => label.Length > 0 &&
                    label.All(c => char.IsAsciiLetterOrDigit(c) || c == '-'))
            : uri.Host.Equals("music.apple.com", StringComparison.OrdinalIgnoreCase);
    }

    private static JsonObject Track(JsonObject? item)
    {
        if (item is null) throw new ArgumentException("Choose an Apple Music track.");
        var title = Text(item, "title");
        var url = Text(item, "url", 2048);
        var art = Text(item, "artwork", 2048);
        if (string.IsNullOrWhiteSpace(title) || !ValidLink(url, false) || (art.Length > 0 && !ValidLink(art, true)))
            throw new ArgumentException("The track needs a title and valid Apple Music links.");
        var duration = item["duration"] is null ? 0 : Number(item["duration"]);
        if (duration is < 0 or > 604800)
            throw new ArgumentException("Invalid track duration.");
        if (item["explicit"] is JsonNode flag && flag.GetValueKind() is not (JsonValueKind.True or JsonValueKind.False))
            throw new ArgumentException("Invalid explicit content flag.");
        return new JsonObject
        {
            ["id"] = Id(item["id"]), ["title"] = title, ["artist"] = Text(item, "artist"),
            ["album"] = Text(item, "album"), ["artwork"] = art, ["url"] = url,
            ["duration"] = duration, ["explicit"] = item["explicit"]?.GetValue<bool>() ?? false
        };
    }

    private static int Find(JsonArray songs, string id)
    {
        for (int i = 0; i < songs.Count; ++i)
            if (Id(songs[i]) == id) return i;
        return -1;
    }

    private static JsonNode? Change(JsonObject db, string action, JsonObject args)
    {
        var tracks = db["tracks"]!.AsObject();
        var favorites = List(db, "favorites");
        var events = List(db, "events");
        var queue = List(db, "queue");
        var playlists = List(db, "playlists");
        var item = args["track"] as JsonObject;
        // A host or another guest may have changed the queue after the
        // UI validated the tap. Recheck under the library write lease.
        if (args["expectedQueue"] is JsonNode expected && expected.ToString() != RemoteQueue.Revision(queue.Select(Id)))
            throw new ArgumentException("The queue changed. Try again.");

        JsonObject Playlist()
        {
            var requested = Integer(args, "playlist");
            return playlists.OfType<JsonObject>().FirstOrDefault(p => Integer(p, "id") == requested)
                ?? throw new ArgumentException("That playlist no longer exists.");
        }

        int Position(JsonArray items, string key = "position")
        {
            var position = Integer(args, key);
            if (position >= items.Count)
                throw new ArgumentException("That position is outside the list.");
            return position;
        }

        switch (action)
        {
            case "clearHistory": events.Clear(); return null;
            case "clearQueue": queue.Clear(); return null;
            case "nextInQueue":
                if (queue.Count == 0) return null;
                var indexToPlay = args["expectedQueue"] != null ? Position(queue) : 0;
                var next = tracks[Id(queue[indexToPlay])]!.DeepClone();
                queue.RemoveAt(indexToPlay);
                return next;
            case "removeQueued": queue.RemoveAt(Position(queue)); return null;
            case "moveQueued":
                var from = Position(queue);
                var to = Position(queue, "to");
                var occurrence = queue[from];
                queue.RemoveAt(from);
                queue.Insert(to, occurrence);
                return null;
            case "newPlaylist":
            case "renamePlaylist":
                var name = Text(args, "name", 128).Trim();
                if (name.Length == 0 || name.Any(char.IsControl))
                    throw new ArgumentException("Choose a playlist name.");
                var target = action == "renamePlaylist" ? Playlist() : null;
                if (playlists.Any(p => p != target && string.Equals(p!["name"]!.GetValue<string>(), name,
                        StringComparison.OrdinalIgnoreCase)))
                    throw new ArgumentException("A playlist already has that name.");
                if (target != null)
                    target["name"] = name;
                else
                {
                    if (playlists.Count >= MaxPlaylists)
                        throw new InvalidOperationException("Remove a playlist before creating another.");
                    int listId = Integer(db, "nextId");
                    db["nextId"] = checked(listId + 1);
                    playlists.Insert(0, new JsonObject { ["id"] = listId, ["name"] = name, ["tracks"] = new JsonArray() });
                    if (item != null)
                        Change(db, "addToPlaylist", new JsonObject { ["playlist"] = listId, ["track"] = item.DeepClone() });
                }
                return null;
            case "deletePlaylist": playlists.Remove(Playlist()); return null;
            case "removeFromPlaylist":
                var songs = List(Playlist(), "tracks");
                var index = args.ContainsKey("track") ? Find(songs, Id(item?["id"])) : Position(songs);
                if (index < 0) throw new ArgumentException("This track is not in that playlist.");
                songs.RemoveAt(index);
                return null;
            case "unstarLocal":
                // Retried sync completions must never toggle a song back on.
                var synced = Id(item?["id"]);
                for (int i = favorites.Count - 1; i >= 0; i--)
                    if (Id(favorites[i]) == synced) favorites.RemoveAt(i);
                return null;
            case "star":
                var favorite = Find(favorites, Id(item?["id"]));
                if (favorite >= 0)
                {
                    favorites.RemoveAt(favorite);
                    return null;
                }
                break;
            case "recent":
            case "enqueue":
            case "playNext":
            case "addToPlaylist":
                break;
            default:
                throw new ArgumentException("Unknown library command.");
        }

        var song = Track(item);
        var id = Id(song["id"]);
        tracks[id] = song;
        switch (action)
        {
            case "star":
                if (favorites.Count >= MaxFavorites)
                    throw new InvalidOperationException("Remove a favorite before adding another.");
                favorites.Insert(0, id);
                break;
            case "recent":
                events.Insert(0, new JsonObject { ["id"] = id, ["time"] = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() });
                if (events.Count > MaxEvents) events.RemoveAt(MaxEvents);
                break;
            case "addToPlaylist":
                var entries = List(Playlist(), "tracks");
                if (Find(entries, id) >= 0)
                    throw new ArgumentException("This track is already in that playlist.");
                if (entries.Count >= MaxPerPlaylist)
                    throw new InvalidOperationException("This playlist has reached 1,000 tracks.");
                if (playlists.OfType<JsonObject>().Sum(p => List(p, "tracks").Count) >= MaxEntries)
                    throw new InvalidOperationException("The playlists have reached 2,000 entries.");
                entries.Add(JsonValue.Create(id));
                break;
            default:
                if (queue.Count >= MaxQueue)
                    throw new InvalidOperationException("The queue is full. Remove a track first.");
                queue.Insert(action == "playNext" ? 0 : queue.Count, id);
                break;
        }
        return null;
    }

    private static JsonObject Snapshot(JsonObject db, JsonNode? next)
    {
        var tracks = db["tracks"]!.AsObject();
        var used = new HashSet<string>(StringComparer.Ordinal);
        JsonArray Expand(JsonArray ids)
        {
            var songs = new JsonArray();
            foreach (var item in ids)
            {
                var id = Id(item);
                used.Add(id);
                songs.Add(tracks[id]!.DeepClone());
            }
            return songs;
        }

        var favorites = Expand(List(db, "favorites"));
        var queue = Expand(List(db, "queue"));
        var playlists = new JsonArray();
        foreach (var list in List(db, "playlists").OfType<JsonObject>())
        {
            playlists.Add(new JsonObject
            {
                ["id"] = Integer(list, "id"), ["name"] = Text(list, "name"), ["tracks"] = Expand(List(list, "tracks"))
            });
        }
        // History is newest first with repeats folded into the first occurrence.
        // The stats window spans all retained events, even beyond the visible 150.
        var events = List(db, "events");
        var groups = events.GroupBy(e => Id(e!["id"])).ToArray();
        var history = new JsonArray();
        foreach (var group in groups)
        {
            used.Add(group.Key);
            if (history.Count >= MaxHistory) continue;
            var song = tracks[group.Key]!.DeepClone().AsObject();
            song["plays"] = group.Count();
            song["lastPlayed"] = group.First()!["time"]!.GetValue<long>();
            history.Add(song);
        }
        var top = events.Select(e => Text(tracks[Id(e!["id"])]!.AsObject(), "artist"))
            .Where(s => !string.IsNullOrWhiteSpace(s)).GroupBy(s => s).OrderByDescending(g => g.Count()).FirstOrDefault();
        foreach (var key in tracks.Select(t => t.Key).Where(k => !used.Contains(k)).ToArray())
            tracks.Remove(key);
        return new JsonObject
        {
            ["favorites"] = favorites, ["history"] = history, ["queue"] = queue, ["playlists"] = playlists,
            ["stats"] = new JsonObject
            {
                ["plays"] = events.Count, ["uniqueTracks"] = groups.Length,
                ["topArtist"] = top?.Key ?? "", ["topArtistPlays"] = top?.Count() ?? 0
            },
            ["next"] = next
        };
    }
}
