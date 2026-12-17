// SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace PearMusic;

// Only explicit user sources are indexed. The catalog supplies identifiers,
// never a preview URL. No source is fetched, decoded or logged during indexing.
internal sealed partial class DownloadSources
{
    private readonly Dictionary<string, string> links = [];
    private readonly Dictionary<string, string?> files = [];
    private const string InvalidManifest = "Choose a JSON object mapping unique numeric song IDs to direct HTTPS audio links.";
    private const string InvalidFolder = "Choose a readable music source folder outside Pear Music.";
    public int Count { get; private set; }

    public static Task<DownloadSources> Load(string folder, string manifest, CancellationToken token) =>
        Task.Run(() =>
        {
            var index = new DownloadSources();
            if (!string.IsNullOrWhiteSpace(manifest)) index.LoadLinks(manifest, token);
            if (!string.IsNullOrWhiteSpace(folder)) index.LoadFiles(folder, token);
            index.Count = index.links.Count + index.files.Count(p => p.Value != null && !index.links.ContainsKey(p.Key));
            return index;
        }, token);

    private static bool Id(string id) => id.Length is > 0 and <= 20 && id[0] != '0' && id.All(char.IsAsciiDigit);

    private static bool Direct(string url)
    {
        if (url.Length > 16384 || !url.StartsWith("https://", StringComparison.OrdinalIgnoreCase) ||
            url.Any(c => char.IsControl(c) || char.IsWhiteSpace(c) || c == '\\') ||
            !Uri.TryCreate(url, UriKind.Absolute, out var link) || link.UserInfo.Length != 0 ||
            link.Host.Length == 0 || link.Fragment.Length != 0) return false;
        var host = link.IdnHost.TrimEnd('.');
        return !host.Equals("music.apple.com", StringComparison.OrdinalIgnoreCase) &&
               !host.EndsWith(".music.apple.com", StringComparison.OrdinalIgnoreCase);
    }

    private static bool Linked(FileSystemInfo file)
    {
        if (file.LinkTarget != null) return true;
        var dir = file is FileInfo info ? info.Directory : ((DirectoryInfo)file).Parent;
        for (; dir != null; dir = dir.Parent)
            if (dir.LinkTarget != null) return true;
        return false;
    }

    private void LoadLinks(string path, CancellationToken token)
    {
        try
        {
            if (!Path.IsPathFullyQualified(path)) throw new InvalidDataException(InvalidManifest);
            var file = new FileInfo(path);
            if (!file.Exists || Linked(file) || file.Length is <= 0 or > 8 * 1024 * 1024)
                throw new InvalidDataException(InvalidManifest);
            using var stream = file.OpenRead();
            using var json = JsonDocument.Parse(stream, new JsonDocumentOptions { AllowDuplicateProperties = false, MaxDepth = 2 });
            if (json.RootElement.ValueKind != JsonValueKind.Object) throw new InvalidDataException(InvalidManifest);
            foreach (var item in json.RootElement.EnumerateObject())
            {
                token.ThrowIfCancellationRequested();
                if (!Id(item.Name) || item.Value.ValueKind != JsonValueKind.String ||
                    item.Value.GetString() is not string url || !Direct(url) || !links.TryAdd(item.Name, url))
                    throw new InvalidDataException(InvalidManifest);
            }
        }
        catch (Exception e) when (e is JsonException or IOException or UnauthorizedAccessException
                                     or ArgumentException or FormatException or InvalidOperationException)
        {
            // JSON errors may include an entire key or a signed URL.
            throw new InvalidDataException(InvalidManifest);
        }
    }

    private static bool Excluded(DirectoryInfo folder) =>
        folder.Name.StartsWith('.') || folder.Name.Equals("Pear Music", StringComparison.OrdinalIgnoreCase) ||
        folder.Name.Equals("Girlie Music", StringComparison.OrdinalIgnoreCase);

    private static bool Audio(FileInfo file) =>
        file.Extension.ToLowerInvariant() is (".flac" or ".wav" or ".aif" or ".aiff" or ".m4a" or ".alac"
            or ".mp3" or ".aac" or ".opus" or ".ogg" or ".oga") &&
        file.Length is > 0 and <= Downloads.MaxInput && file.LinkTarget == null &&
        (!OperatingSystem.IsLinux() || (file.UnixFileMode & (UnixFileMode.UserRead | UnixFileMode.GroupRead | UnixFileMode.OtherRead)) != 0);

    private void LoadFiles(string path, CancellationToken token)
    {
        if (!Path.IsPathFullyQualified(path)) throw new InvalidDataException(InvalidFolder);
        var root = new DirectoryInfo(path);
        if (!root.Exists || Linked(root)) throw new InvalidDataException(InvalidFolder);
        for (var dir = root; dir != null; dir = dir.Parent)
            if (Excluded(dir)) throw new InvalidDataException(InvalidFolder);

        var pending = new Stack<(DirectoryInfo Folder, int Depth)>();
        pending.Push((root, 0));
        while (pending.TryPop(out var current))
        {
            token.ThrowIfCancellationRequested();
            try
            {
                if (current.Folder.LinkTarget != null) continue;
                foreach (var item in current.Folder.EnumerateFileSystemInfos())
                {
                    token.ThrowIfCancellationRequested();
                    if ((item.Attributes & (FileAttributes.Hidden | FileAttributes.ReparsePoint)) != 0 || item.Name.StartsWith('.')) continue;
                    if (item is DirectoryInfo child)
                    {
                        if (!Excluded(child)) pending.Push((child, current.Depth + 1));
                        continue;
                    }
                    if (item is not FileInfo file || !Audio(file)) continue;
                    var key = Key(file, current.Depth);
                    if (key == null) continue;
                    // A duplicate is a permanent ambiguity for this snapshot.
                    if (!files.TryAdd(key, file.FullName)) files[key] = null;
                }
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                if (current.Depth == 0) throw new InvalidDataException(InvalidFolder);
            }
        }
    }

    // Treat punctuation as word boundaries, but keep the artist, title and
    // album distinct. A substring or a title alone is never enough.
    private static string Normal(string value)
    {
        var result = new StringBuilder();
        bool gap = false;
        foreach (var rune in value.Normalize(NormalizationForm.FormD).EnumerateRunes())
        {
            // Fold Latin accents while retaining Japanese voicing marks,
            // Thai vowels and tone marks, which can change the actual word.
            if (rune.Value is >= 0x0300 and <= 0x036F or '\'' or '’') continue;
            if (Rune.IsLetterOrDigit(rune) || Rune.GetUnicodeCategory(rune) is
                UnicodeCategory.NonSpacingMark or UnicodeCategory.SpacingCombiningMark)
            {
                if (gap) result.Append(' ');
                result.Append(Rune.ToUpperInvariant(rune).ToString());
                gap = false;
            }
            else gap = result.Length > 0;
        }
        return result.ToString();
    }

    [GeneratedRegex(@"^\s*[0-9]{1,3}(?:\s*[-–—._]\s*|\s+)(.+)$")]
    private static partial Regex TrackNumber();
    [GeneratedRegex(@"\s+[-–—]\s+")]
    private static partial Regex Separator();

    private static string? Key(FileInfo file, int depth)
    {
        var stem = Path.GetFileNameWithoutExtension(file.Name);
        if (Id(stem)) return stem;
        var numbered = TrackNumber().Match(stem);
        if (numbered.Success && depth >= 2)
        {
            string artist = Normal(file.Directory!.Parent!.Name), album = Normal(file.Directory.Name);
            string title = Normal(numbered.Groups[1].Value);
            if (artist != "" && album != "" && title != "") return $"{artist}\0{title}\0{album}";
            return null;
        }
        var parts = Separator().Split(stem, 2);
        if (parts.Length != 2) return null;
        var who = Normal(parts[0]);
        var what = Normal(parts[1]);
        return who == "" || what == "" ? null : $"{who}\0{what}";
    }

    // Scrolling the catalog only consults the in-memory index. Recheck
    // permissions, file type and links when the listener actually clicks.
    public bool HasMatch(JsonObject song) => Lookup(song) != null;

    private string? Lookup(JsonObject song)
    {
        var id = song["id"]?.ToString() ?? "";
        if (!Id(id)) return null;
        if (links.TryGetValue(id, out var link)) return link;
        if (!files.TryGetValue(id, out var path))
        {
            var artist = Normal(song["artist"]?.ToString() ?? "");
            var title = Normal(song["title"]?.ToString() ?? "");
            var album = Normal(song["album"]?.ToString() ?? "");
            if (artist == "" || title == "") return null;
            var key = $"{artist}\0{title}";
            bool flat = files.TryGetValue(key, out path);
            if (album != "" && files.TryGetValue($"{key}\0{album}", out var inAlbum))
            {
                if (flat) return null;
                path = inAlbum;
            }
        }
        return path;
    }

    public string? Resolve(JsonObject song) => Validate(Lookup(song));

    private static string? Validate(string? path)
    {
        if (path == null || path.StartsWith("https://", StringComparison.OrdinalIgnoreCase)) return path;
        try
        {
            var file = new FileInfo(path);
            if (!file.Exists || Linked(file) || !Audio(file)) return null;
            return new Uri(path).AbsoluteUri;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return null; }
    }
}
