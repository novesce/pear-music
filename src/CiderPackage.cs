// SPDX-License-Identifier: GPL-3.0-only
using System.Buffers.Binary;
using System.Globalization;
using System.IO.Compression;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

// Cider Marketplace packages are ES modules plus a small manifest. Never
// extract a supplied path or evaluate JavaScript while inspecting a package.
internal sealed record CiderPackage(string Id, string Name, string Version, string Author, string Description,
    string Main, IReadOnlyDictionary<string, byte[]> Files)
{
    private const int MaxEntries = 512, MaxManifest = 64 * 1024;
    private const int MiB = 1024 * 1024, MaxMain = 4 * MiB, MaxAssets = 32 * MiB;
    internal const int MaxArchive = 40 * MiB;
    private static readonly UTF8Encoding Utf8 = new(false, true);
    private static readonly string[] Manifests = ["plugin.yml", "plugin.yaml", "plugin.json"];
    private static readonly StringComparer Paths = StringComparer.OrdinalIgnoreCase;

    private static InvalidDataException Error(string reason) => new(reason);
    private static bool Unsafe(char c) => char.IsControl(c) || c == '\uFFFD' ||
        char.GetUnicodeCategory(c) == UnicodeCategory.Format;

    private static void ValidatePath(string path)
    {
        if (path.Length is 0 or > 512 || !path.IsNormalized() || path.Any(Unsafe) ||
            path.IndexOfAny(['\\', ':', '?', '#', '%']) >= 0)
            throw Error("Invalid Cider plugin file name.");
        var parts = path.Split('/');
        if (parts.Length > 16 || parts.Any(p => p.Length is 0 or > 240 || p is "." or ".." ||
            p.Trim() != p || p.EndsWith('.')))
            throw Error("Unsafe Cider plugin path.");
    }

    // Check the end record before asking ZipArchive to allocate its entry
    // list. No split archives or ZIP64 are needed for these small packages.
    private static int CheckZip(Stream input)
    {
        if (input.Length is < 22 or > MaxArchive) throw Error("Choose a Cider ZIP up to 40 MiB.");
        byte[] tail = new byte[Math.Min(input.Length, 65535 + 22)];
        input.Position = input.Length - tail.Length;
        input.ReadExactly(tail);
        input.Position = 0;
        for (int n = tail.Length - 22; n >= 0; --n)
        {
            var end = tail.AsSpan(n);
            if (BinaryPrimitives.ReadUInt32LittleEndian(end) != 0x06054b50 ||
                BinaryPrimitives.ReadUInt16LittleEndian(end[20..]) != end.Length - 22) continue;
            int count = BinaryPrimitives.ReadUInt16LittleEndian(end[10..]);
            uint size = BinaryPrimitives.ReadUInt32LittleEndian(end[12..]);
            if (count is 0 or > MaxEntries || BinaryPrimitives.ReadUInt32LittleEndian(end[4..]) != 0 ||
                BinaryPrimitives.ReadUInt16LittleEndian(end[8..]) != count || size > MiB ||
                BinaryPrimitives.ReadUInt32LittleEndian(end[16..]) + (long)size != input.Length - end.Length)
                break;
            return count;
        }
        throw Error("Choose an ordinary Cider ZIP with up to 512 entries.");
    }

    internal static CiderPackage Parse(Stream input)
    {
        if (!input.CanSeek)
        {
            using var copy = new MemoryStream();
            var buffer = new byte[65536];
            int size;
            while ((size = input.Read(buffer)) > 0)
            {
                if (copy.Length + size > MaxArchive) throw Error("Choose a Cider ZIP up to 40 MiB.");
                copy.Write(buffer, 0, size);
            }
            return Parse(copy);
        }
        try
        {
            int count = CheckZip(input);
            using var zip = new ZipArchive(input, ZipArchiveMode.Read, leaveOpen: true, entryNameEncoding: Utf8);
            if (zip.Entries.Count != count) throw Error("Incorrect ZIP entry count.");
            var reader = new PackageReader();
            // Some archive tools include a single ./ root. Require the same
            // spelling on every entry so aliases cannot defeat duplicate checks.
            bool relative = zip.Entries.All(f => f.FullName.StartsWith("./", StringComparison.Ordinal));
            foreach (var item in zip.Entries)
            {
                bool directory = item.FullName.EndsWith('/');
                var kind = (item.ExternalAttributes >> 16) & 0xf000;
                if (item.IsEncrypted || kind != 0 && kind != (directory ? 0x4000 : 0x8000) ||
                    (item.ExternalAttributes & (int)FileAttributes.ReparsePoint) != 0 ||
                    directory && item.Length != 0 || item.CompressedLength > MaxArchive)
                    throw Error("Cider ZIPs must contain only regular, unencrypted files and folders.");
                string path = relative ? item.FullName[2..] : item.FullName;
                if (directory && path == "") continue;
                reader.Add(directory ? path[..^1] : path, directory, item.Length, item.Open);
            }
            return reader.Finish();
        }
        catch (Exception e) when (e is ArgumentException or EndOfStreamException or NotSupportedException)
        {
            throw new InvalidDataException("Invalid or unsupported Cider ZIP.", e);
        }
    }

    internal static CiderPackage FromFolder(string path)
    {
        var root = new DirectoryInfo(path);
        for (var dir = root; dir != null; dir = dir.Parent)
            if (dir.LinkTarget != null) throw Error("Select a Cider plugin folder without symbolic links.");
        static bool HasManifest(DirectoryInfo folder) =>
            Manifests.Any(file => File.Exists(Path.Combine(folder.FullName, file)));
        if (!HasManifest(root))
        {
            // Vite templates build to dist/ or dist/<identifier>/. Never
            // read a project's source tree, private keys or dependencies.
            var build = new DirectoryInfo(Path.Combine(root.FullName, "dist"));
            if (build.Exists && build.LinkTarget == null) root = build;
            if (!HasManifest(root) && root.Name == "dist")
            {
                var children = root.EnumerateDirectories().Take(2).ToArray();
                if (children.Length == 1 && children[0].LinkTarget == null && !children[0].Name.StartsWith('.'))
                    root = children[0];
            }
            if (!HasManifest(root)) throw Error("Select a built plugin folder containing plugin.yml or a dist build.");
        }

        var reader = new PackageReader();
        Visit(root, "");
        return reader.Finish();

        void Visit(DirectoryInfo dir, string prefix)
        {
            foreach (var item in dir.EnumerateFileSystemInfos())
            {
                if (item.LinkTarget != null || item.Attributes.HasFlag(FileAttributes.ReparsePoint))
                    throw Error("Symbolic links are unsupported inside Cider plugins.");
                // A development checkout may include private .env or .git data.
                if (item.Name.StartsWith('.')) continue;
                var key = prefix + item.Name;
                if (item is DirectoryInfo child)
                {
                    reader.Add(key, true, 0, null);
                    Visit(child, key + "/");
                }
                else if (item is FileInfo file)
                    reader.Add(key, false, file.Length, file.OpenRead);
            }
        }
    }

    // Only write the bounded, normalized file set, discarding archive
    // comments, permissions, symlink attributes and optional wrapper folder.
    internal void Write(Stream output)
    {
        using var archive = new ZipArchive(output, ZipArchiveMode.Create, leaveOpen: true, entryNameEncoding: Utf8);
        foreach (var (name, bytes) in Files.OrderBy(p => p.Key, StringComparer.Ordinal))
        {
            ValidatePath(name);
            using var file = archive.CreateEntry(name, CompressionLevel.Fastest).Open();
            file.Write(bytes);
        }
    }

    private sealed class PackageReader
    {
        private readonly HashSet<string> seen = new(Paths);
        private readonly Dictionary<string, byte[]> files = new(StringComparer.Ordinal);
        private int remaining = MaxMain + MaxAssets;

        internal void Add(string path, bool directory, long size, Func<Stream>? read)
        {
            ValidatePath(path);
            if (!seen.Add(path) || seen.Count > MaxEntries)
                throw Error("Duplicate files or more than 512 entries in this plugin.");
            if (directory) return;
            if (size < 0 || size > remaining || Manifests.Contains(Path.GetFileName(path)) && size > MaxManifest)
                throw Error("Cider plugin files exceed the size limit.");
            remaining -= (int)size;
            // Match folder imports and discard Finder's ZIP sidecar files.
            // Validate and count them first so they cannot bypass limits.
            if (path.Split('/').Any(p => p.StartsWith('.') || p == "__MACOSX")) return;
            byte[] bytes = new byte[size];
            // A named pipe can present as a zero-length file. Don't open it.
            if (size != 0)
            {
                using var input = read!();
                input.ReadExactly(bytes);
                if (input.ReadByte() != -1) throw Error("A plugin file has an inconsistent size.");
            }
            files.Add(path, bytes);
        }

        internal CiderPackage Finish()
        {
            var taken = files.Keys.ToHashSet(Paths);
            foreach (var path in files.Keys)
                for (int i = path.IndexOf('/'); i >= 0; i = path.IndexOf('/', i + 1))
                    if (taken.Contains(path[..i])) throw Error("A plugin path is both a file and a folder.");
            var manifests = files.Keys.Where(path => Manifests.Contains(Path.GetFileName(path))).ToArray();
            // A project ZIP can include the template's src/assets/plugin.yml
            // alongside its compiled dist build. Import only that build.
            var builds = manifests.Where(path => path.Split('/') is ["dist", _] or ["dist", _, _]
                or [_, "dist", _] or [_, "dist", _, _]).ToArray();
            if (builds.Length > 1 || builds.Length == 0 && manifests.Length != 1)
                throw Error("Choose a built Cider plugin with exactly one main manifest.");
            string manifest = builds.Length == 1 ? builds[0] : manifests[0];
            string prefix = manifest[..(manifest.LastIndexOf('/') + 1)];
            if (builds.Length == 1)
            {
                string project = prefix.StartsWith("dist/", StringComparison.Ordinal) ? "" : prefix[..(prefix.IndexOf('/') + 1)];
                if (files.Keys.Any(p => !p.StartsWith(project, StringComparison.Ordinal)) ||
                    manifests.Any(p => p != manifest && !p.StartsWith(project + "src/assets/", StringComparison.Ordinal)))
                    throw Error("Choose a single Cider plugin build.");
            }
            else if (files.Keys.Any(p => !p.StartsWith(prefix, StringComparison.Ordinal)))
                throw Error("Choose a ZIP containing one enclosing plugin folder.");
            var relative = files.Where(p => p.Key.StartsWith(prefix, StringComparison.Ordinal))
                .ToDictionary(p => p.Key[prefix.Length..], p => p.Value, StringComparer.Ordinal);
            return ReadManifest(relative, manifest[prefix.Length..]);
        }
    }

    private static CiderPackage ReadManifest(Dictionary<string, byte[]> files, string filename)
    {
        try
        {
            string text = Utf8.GetString(files[filename]).TrimStart('\uFEFF');
            var root = filename.EndsWith(".json", StringComparison.Ordinal) || text.TrimStart().StartsWith('{')
                ? JsonNode.Parse(text, documentOptions: new() { MaxDepth = 8, AllowDuplicateProperties = false }) as JsonObject
                : Yaml(text);
            if (root == null) throw Error("Invalid Cider plugin manifest.");
            string Field(string name, int limit, bool required = false)
            {
                string value = root[name] switch
                {
                    JsonValue v when v.TryGetValue<string>(out var s) => s.Trim(),
                    JsonValue v when name == "version" && v.GetValueKind() == JsonValueKind.Number => v.ToString(),
                    null => "",
                    _ => throw Error($"Invalid {name} in plugin manifest.")
                };
                if (value.Length > limit || value.Any(Unsafe) || required && value == "")
                    throw Error($"Invalid or missing plugin {name}.");
                return value;
            }
            var id = Field("identifier", 128, true);
            if (!id.All(c => char.IsAsciiLetterOrDigit(c) || c is '.' or '-' or '_') ||
                id.Split('.').Any(s => s == "")) throw Error("Invalid Cider plugin identifier.");
            string main = "plugin.js";
            if (root.ContainsKey("entry"))
            {
                if (root.ContainsKey("main")) throw Error("Choose one main JavaScript entry.");
                if (root["entry"] is JsonValue) main = Field("entry", 512, true);
                else if (root["entry"] is JsonObject { Count: 1 } entries &&
                    entries.First().Value is JsonObject item && item["type"]?.ToString() == "main")
                    main = entries.First().Key;
                else
                    throw Error("Choose a plugin with one main JavaScript entry.");
            }
            else if (root.ContainsKey("main")) main = Field("main", 512, true);
            if (main.StartsWith("./", StringComparison.Ordinal)) main = main[2..];
            ValidatePath(main);
            if (!(main.EndsWith(".js", StringComparison.Ordinal) || main.EndsWith(".mjs", StringComparison.Ordinal)) ||
                !files.TryGetValue(main, out byte[]? code) || code.Length is 0 or > MaxMain)
                throw Error("Missing or oversized Cider main script. The limit is 4 MiB.");
            if (files.Values.Sum(f => f.Length) - code.Length > MaxAssets)
                throw Error("Cider plugin assets exceed 32 MiB.");
            Utf8.GetCharCount(code);
            if (code.Contains((byte)0)) throw Error("The main script must be UTF-8 JavaScript.");
            return new(id, Field("name", 120, true), Field("version", 64), Field("author", 150),
                Field("description", 2048), main, files);
        }
        catch (Exception e) when (e is JsonException or DecoderFallbackException or InvalidOperationException or ArgumentException)
        {
            throw new InvalidDataException("Invalid Cider manifest or UTF-8 text.", e);
        }
    }

    // The official template emits a shallow YAML mapping. Parse its plain,
    // quoted and wrapped strings and entry map only. No tags or aliases.
    private static JsonObject Yaml(string text)
    {
        var root = new JsonObject();
        var lines = text.ReplaceLineEndings("\n").Split('\n');
        for (int i = 0; i < lines.Length; i++)
        {
            string line = lines[i].TrimEnd();
            if (line is "" or "---" or "..." || line.TrimStart().StartsWith('#')) continue;
            if (char.IsWhiteSpace(line[0])) throw Error("Invalid manifest indentation.");
            var (key, value) = Pair(line);
            if (root.ContainsKey(key)) throw Error("Duplicate Cider manifest field.");
            int start = i + 1;
            while (i + 1 < lines.Length && (lines[i + 1].Length == 0 || char.IsWhiteSpace(lines[i + 1][0]) ||
                lines[i + 1].StartsWith('#'))) i++;
            var children = lines[start..(i + 1)].Select(s => s.Trim()).Where(s => s != "" && !s.StartsWith('#')).ToArray();
            if (key == "entry")
            {
                if (children.Length == 0 && value != "")
                {
                    if (value.StartsWith('{') && value.EndsWith('}'))
                    {
                        children = [value[1..^1].Trim()];
                        value = "";
                    }
                    else
                    {
                        root[key] = Scalar(value);
                        continue;
                    }
                }
                if (value != "" || children.Length is < 1 or > 2) throw Error("Unsupported Cider entry map.");
                var (file, inline) = Pair(children[0]);
                string detail = inline == "" && children.Length == 2 ? children[1] :
                    children.Length == 1 && inline.StartsWith('{') && inline.EndsWith('}') ? inline[1..^1].Trim() :
                    throw Error("Invalid Cider entry map.");
                var (property, type) = Pair(detail);
                if (property != "type" || Scalar(type) != "main") throw Error("Invalid Cider entry type.");
                root[key] = new JsonObject { [file] = new JsonObject { ["type"] = "main" } };
            }
            else
            {
                if (value is "|" or "|-" or "|+" or ">" or ">-" or ">+") value = "";
                if (children.Length > 0) value = (value + " " + string.Join(" ", children)).Trim();
                root[key] = Scalar(value);
            }
        }
        return root;
    }

    private static (string Key, string Value) Pair(string line)
    {
        int split = line.IndexOf(':');
        if (split <= 0) throw Error("Invalid Cider manifest field.");
        var key = Scalar(line[..split].Trim());
        var value = line[(split + 1)..].Trim();
        if (value.StartsWith('"') || value.StartsWith('\''))
        {
            // A # inside the quoted scalar is data, while a comment after
            // the closing quote is not. Preserve doubled YAML apostrophes.
            for (int i = 1; i < value.Length; ++i)
            {
                if (value[0] == '"' && value[i] == '\\') { ++i; continue; }
                if (value[i] != value[0]) continue;
                if (value[0] == '\'' && i + 1 < value.Length && value[i + 1] == '\'') { ++i; continue; }
                if (i + 1 < value.Length && char.IsWhiteSpace(value[i + 1]) &&
                    value[(i + 1)..].TrimStart().StartsWith('#')) value = value[..(i + 1)];
                break;
            }
        }
        else
        {
            if (value.StartsWith('#')) value = "";
            int comment = value.IndexOf(" #", StringComparison.Ordinal);
            if (comment >= 0) value = value[..comment].TrimEnd();
        }
        return (key, value);
    }

    private static string Scalar(string value)
    {
        if (value.StartsWith('"')) return JsonSerializer.Deserialize<string>(value) ?? "";
        if (value.StartsWith('\'') && value.Length >= 2 && value.EndsWith('\''))
            return value[1..^1].Replace("''", "'");
        if (value.Length != 0 && value[0] is '!' or '&' or '*' or '[' or '{' or '\'')
            throw Error("Unsupported Cider manifest syntax.");
        return value;
    }
}
