// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

// A user-initiated file transfer. This client never shares the MusicKit session,
// and neither a source URL nor an authorization query is put in the library.
internal sealed class Downloads
{
    internal const long MaxInput = 1024L * 1024 * 1024;
    private static readonly HttpClient Shared = new(new SocketsHttpHandler
    {
        AllowAutoRedirect = false,
        UseCookies = false,
        ConnectTimeout = TimeSpan.FromSeconds(12),
        PooledConnectionLifetime = TimeSpan.FromMinutes(5)
    }) { Timeout = TimeSpan.FromSeconds(45) };

    private readonly HttpClient client;
    private readonly string folder;

    internal Downloads(string musicUrl, HttpClient? http = null)
    {
        var music = LocalPath(musicUrl);
        folder = Path.Combine(music, LegacyData.CurrentName);
        // Keep using an existing index so older launchers see new associations.
        var current = new FileInfo(Path.Combine(folder, ".pear-tracks.json"));
        var legacy = new FileInfo(Path.Combine(folder, LegacyData.LegacyIndex));
        IndexPath = !current.Exists && current.LinkTarget == null && (legacy.Exists || legacy.LinkTarget != null)
            ? legacy.FullName : current.FullName;
        client = http ?? Shared;
    }

    internal static string LocalPath(string url)
    {
        if (!url.StartsWith("file:///", StringComparison.OrdinalIgnoreCase) ||
            !Uri.TryCreate(url, UriKind.Absolute, out var uri) || !uri.IsFile || uri.Host.Length != 0 ||
            uri.Query.Length != 0 || uri.Fragment.Length != 0 || !Path.IsPathFullyQualified(uri.LocalPath))
            throw new InvalidDataException("Choose a local audio file.");
        return uri.LocalPath;
    }

    private static void EnsureFolder(string directory)
    {
        if (OperatingSystem.IsLinux())
            Directory.CreateDirectory(directory, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
        else Directory.CreateDirectory(directory);
    }

    // Keep associations outside the audio. Only the catalog ID and a fingerprint
    // of the local filename, size and timestamp belong in the private index.
    private string IndexPath { get; }
    private const int MaxIndexBytes = 4 * 1024 * 1024;
    private static bool ValidId(string? id) =>
        id is { Length: > 0 and <= 24 } && id[0] != '0' && id.All(char.IsAsciiDigit);

    private static string Fingerprint(FileInfo file)
    {
        var key = FormattableString.Invariant($"{file.Name}\0{file.Length}\0{file.LastWriteTimeUtc.Ticks}");
        return Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(key)));
    }

    // Missing means a new library. An unreadable index must not prevent local
    // playback or be overwritten when the next track is saved.
    private Dictionary<string, string>? ReadIndex()
    {
        try
        {
            if (new FileInfo(IndexPath).LinkTarget != null) return null;
            using var file = File.OpenRead(IndexPath);
            if (file.Length is <= 0 or > MaxIndexBytes) return null;
            var entries = JsonSerializer.Deserialize<Dictionary<string, string>>(file);
            if (entries == null || entries.Any(p => p.Key.Length != 64 || !p.Key.All(char.IsAsciiHexDigit)
                                                   || !ValidId(p.Value))) return null;
            return entries;
        }
        catch (FileNotFoundException) { return []; }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException) { return null; }
    }

    private bool LinkTrack(string id, string path, string temp)
    {
        try
        {
            using var lease = File.Open(IndexPath + ".lock", FileMode.OpenOrCreate, FileAccess.Write, FileShare.None);
            var entries = ReadIndex();
            if (entries == null) return false;
            foreach (var prior in entries.Where(p => p.Value == id).ToArray()) entries.Remove(prior.Key);
            entries[Fingerprint(new FileInfo(path))] = id;
            var next = Path.Combine(temp, "tracks.json");
            using (var file = File.Create(next))
            {
                JsonSerializer.Serialize(file, entries);
                if (file.Length > MaxIndexBytes) return false;
                file.Flush(flushToDisk: true);
            }
            if (OperatingSystem.IsLinux())
                File.SetUnixFileMode(next, UnixFileMode.UserRead | UnixFileMode.UserWrite);
            File.Move(next, IndexPath, true);
            return true;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return false; }
    }

    internal string List()
    {
        EnsureFolder(folder);
        var tracks = new JsonArray();
        var entries = ReadIndex();
        foreach (var file in new DirectoryInfo(folder).EnumerateFiles()
                     .Where(f => f.Extension.Equals(".flac", StringComparison.OrdinalIgnoreCase)
                              && !f.Name.StartsWith('.') && f.LinkTarget == null && f.Exists)
                     .OrderByDescending(f => f.LastWriteTimeUtc).ThenBy(f => f.Name))
        {
            try
            {
                var track = new JsonObject
                {
                    ["url"] = new Uri(file.FullName).AbsoluteUri,
                    ["title"] = Path.GetFileNameWithoutExtension(file.Name),
                    ["bytes"] = file.Length
                };
                if (entries is { Count: > 0 } && entries.TryGetValue(Fingerprint(file), out var id))
                    track["trackId"] = id;
                tracks.Add(track);
            }
            catch (FileNotFoundException) { } // Removed in the file manager during refresh.
        }
        return new JsonObject { ["tracks"] = tracks, ["folder"] = new Uri(folder).AbsoluteUri }.ToJsonString();
    }

    private static string SafeStem(string text)
    {
        var result = new StringBuilder();
        int bytes = 0;
        foreach (var c in text.EnumerateRunes())
        {
            if (Rune.IsControl(c) || c.Value is '/' or '\\' || c.Value is >= 0x202a and <= 0x202e
                or >= 0x2066 and <= 0x2069)
                continue;
            if ((bytes += c.Utf8SequenceLength) > 210) break;
            result.Append(c.ToString());
        }
        var name = result.ToString().Trim(' ', '.');
        return string.IsNullOrWhiteSpace(name) ? "Track" : name;
    }

    private static void CheckLink(Uri link)
    {
        if (link.Scheme != Uri.UriSchemeHttps || link.UserInfo.Length != 0 || link.Host.Length == 0)
            throw new InvalidDataException("Paste a direct HTTPS link to an audio file.");
        var host = link.IdnHost.TrimEnd('.');
        if (host.Equals("music.apple.com", StringComparison.OrdinalIgnoreCase) ||
            host.EndsWith(".music.apple.com", StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("Apple Music links are for streaming. Use a direct audio download link.");
    }

    private static string SuggestedName(string fileName)
    {
        var leaf = Path.GetFileName(fileName);
        return Path.GetExtension(leaf).ToLowerInvariant() switch
        {
            ".flac" or ".mp3" or ".wav" or ".m4a" or ".aif" or ".aiff" or ".alac"
                or ".ogg" or ".oga" or ".opus" or ".aac" => Path.GetFileNameWithoutExtension(leaf),
            _ => "Track"
        };
    }

    internal static async Task<(HttpResponseMessage Response, Uri Destination)> OpenAudio(Uri link, CancellationToken token, HttpClient? http = null)
    {
        const string sizeError = "Choose a file no larger than 1 GiB.";
        for (int hops = 0; hops <= 5; hops++)
        {
            CheckLink(link);
            var response = await (http ?? Shared).GetAsync(link, HttpCompletionOption.ResponseHeadersRead, token);
            try
            {
                if ((int)response.StatusCode is 301 or 302 or 303 or 307 or 308 &&
                    response.Headers.Location is { } next)
                {
                    link = new Uri(link, next);
                    response.Dispose();
                    continue;
                }
                if (response.StatusCode != System.Net.HttpStatusCode.OK)
                    throw new InvalidDataException($"Download failed (HTTP {(int)response.StatusCode}). Check the link.");
                var headers = response.Content.Headers;
                if (headers.ContentLength is > MaxInput) throw new InvalidDataException(sizeError);
                if (headers.ContentType?.MediaType is "text/html" or "application/json" or "application/xhtml+xml")
                    throw new InvalidDataException("The link returned a web page. Use a direct link to an audio file.");

                return (response, link);
            }
            catch { response.Dispose(); throw; }
        }
        throw new InvalidDataException("Too many redirects. Try a direct audio link.");
    }

    private async Task<string> Fetch(Uri link, string destination, Action<string, double> progress,
                                    CancellationToken token)
    {
        var (result, url) = await OpenAudio(link, token, client);
        using var response = result;
        var headers = response.Content.Headers;
        await using var input = await response.Content.ReadAsStreamAsync(token);
        await using var file = new FileStream(destination, FileMode.CreateNew, FileAccess.Write,
                                              FileShare.None, 81920, FileOptions.Asynchronous);
        byte[] buffer = new byte[81920];
        var clock = Stopwatch.StartNew();
        long received = 0;
        int count;
        progress("Downloading", headers.ContentLength > 0 ? 0 : -1);
        while ((count = await input.ReadAsync(buffer, token)) > 0)
        {
            received += count;
            if (received > MaxInput) throw new InvalidDataException("Choose a file no larger than 1 GiB.");
            await file.WriteAsync(buffer.AsMemory(0, count), token);
            if (clock.ElapsedMilliseconds >= 150 && headers.ContentLength is > 0 and long total)
            {
                progress("Downloading", Math.Min(1, (double)received / total));
                clock.Restart();
            }
        }
        if (received == 0 || (headers.ContentLength is long expected && expected != received))
            throw new InvalidDataException("The download was incomplete. Try again.");
        var disposition = headers.ContentDisposition;
        return SuggestedName(disposition?.FileNameStar ?? disposition?.FileName?.Trim('"')
                             ?? Uri.UnescapeDataString(url.AbsolutePath));
    }

    internal async Task<string> Save(string source, Action<string, double> progress, CancellationToken token,
                                     string? trackId = null, string? trackName = null, bool buffered = false)
    {
        token.ThrowIfCancellationRequested();
        if (!string.IsNullOrEmpty(trackId) && !ValidId(trackId))
            throw new InvalidDataException("Choose a song with a valid catalog ID.");
        if (source.Length > 16384 || !Uri.TryCreate(source, UriKind.Absolute, out var uri))
            throw new InvalidDataException("Choose a file or paste a direct HTTPS audio link.");
        if (!uri.IsFile) CheckLink(uri);
        EnsureFolder(folder);
        var temp = Path.Combine(folder, ".saving-" + Guid.NewGuid().ToString("N"));
        EnsureFolder(temp);
        try
        {
            string input, fallback;
            if (uri.IsFile)
            {
                input = LocalPath(source);
                var file = new FileInfo(input);
                if (!file.Exists || file.Length is <= 0 or > MaxInput)
                    throw new InvalidDataException("Choose a nonempty audio file no larger than 1 GiB.");
                fallback = buffered ? "Audio stream" : Path.GetFileNameWithoutExtension(input);
            }
            else
            {
                input = Path.Combine(temp, "source");
                using var timeout = CancellationTokenSource.CreateLinkedTokenSource(token);
                timeout.CancelAfter(TimeSpan.FromMinutes(20));
                progress("Connecting", -1);
                try { fallback = await Fetch(uri, input, progress, timeout.Token); }
                catch (OperationCanceledException) when (!token.IsCancellationRequested)
                { throw new InvalidDataException("Download timed out. Check the link and try again."); }
                catch (HttpRequestException)
                { throw new InvalidDataException("Couldn’t download the audio. Check your connection and the link."); }
            }
            var output = Path.Combine(temp, "verified.flac");
            var tags = await FlacEncoder.ConvertAsync(input, output, progress, token);
            var name = string.IsNullOrWhiteSpace(tags) ? fallback : tags;
            if (!string.IsNullOrEmpty(trackId) && !string.IsNullOrWhiteSpace(trackName) &&
                trackName.Length <= 2048 && !trackName.Contains("://"))
                name = trackName;
            var stem = SafeStem(name);
            if (OperatingSystem.IsLinux())
                File.SetUnixFileMode(output, UnixFileMode.UserRead | UnixFileMode.UserWrite);
            // Publish only a verified file, on the same filesystem, without replacing another song.
            for (int n = 1; n <= 10000; n++)
            {
                token.ThrowIfCancellationRequested();
                var title = n == 1 ? stem : $"{stem} ({n})";
                var path = Path.Combine(folder, title + ".flac");
                try { File.Move(output, path, false); }
                catch (IOException) when (Path.Exists(path)) { continue; }
                var result = new JsonObject { ["title"] = title };
                if (!string.IsNullOrEmpty(trackId))
                {
                    if (LinkTrack(trackId, path, temp)) result["trackId"] = trackId;
                    else result["warning"] = "FLAC saved in Downloads, but the song couldn’t be linked.";
                }
                return result.ToJsonString();
            }
            throw new InvalidDataException("Too many songs have the same file name.");
        }
        finally
        {
            try { Directory.Delete(temp, true); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        }
    }
}
