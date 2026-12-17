// SPDX-License-Identifier: GPL-3.0-only
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

// Store normalized packages as data. Only hashes become filenames. The
// archive digest also binds an open plugin's config and actions to that build.
internal sealed class CiderStore(string root)
{
    internal static readonly CiderStore Default = new(Path.Combine(Environment.GetFolderPath(
        Environment.SpecialFolder.LocalApplicationData), "pear-music", "cider-plugins"));
    internal sealed record Entry(string Id, string Name, string Version, string Author, string Description,
        string[] Impulses, string Generation);
    private readonly string folder = Path.GetFullPath(root);
    private readonly object gate = new();
    private const int Limit = 12, ConfigBytes = 32768;
    private const UnixFileMode Private = UnixFileMode.UserRead | UnixFileMode.UserWrite;

    private static void CheckFolder(string path)
    {
        for (var dir = new DirectoryInfo(path); dir != null; dir = dir.Parent)
            if (dir.LinkTarget != null) throw new InvalidDataException("Symbolic links cannot hold Cider plugin data.");
    }

    private static void CheckFile(string path)
    {
        if (new FileInfo(path).LinkTarget != null)
            throw new InvalidDataException("Symbolic links cannot hold Cider plugin files.");
    }

    private static string Prefix(string id) =>
        Convert.ToHexStringLower(SHA256.HashData(Encoding.UTF8.GetBytes(id.ToLowerInvariant()))) + "-";

    private static FileStream Writer(string path, FileMode mode)
    {
        CheckFile(path);
        var options = new FileStreamOptions { Mode = mode, Access = FileAccess.Write, Share = FileShare.None };
        if (OperatingSystem.IsLinux()) options.UnixCreateMode = Private;
        return new FileStream(path, options);
    }

    private FileStream Lease()
    {
        CheckFolder(folder);
        if (OperatingSystem.IsLinux()) Directory.CreateDirectory(folder, Private | UnixFileMode.UserExecute);
        else Directory.CreateDirectory(folder);
        return Writer(Path.Combine(folder, ".lock"), FileMode.OpenOrCreate);
    }

    private string Current(Entry entry)
    {
        CheckFolder(folder);
        if (entry.Generation.Length != 64 || !entry.Generation.All(char.IsAsciiHexDigit))
            throw new InvalidDataException("Invalid Cider plugin reference.");
        string path = Path.Combine(folder, Prefix(entry.Id) + entry.Generation + ".zip");
        CheckFile(path);
        if (!File.Exists(path)) throw new FileNotFoundException("The Cider plugin was removed or replaced.");
        return path;
    }

    private static (Entry Entry, CiderPackage Package) Inspect(string path)
    {
        CheckFile(path);
        using var zip = File.OpenRead(path);
        var package = CiderPackage.Parse(zip);
        zip.Position = 0;
        var hash = Convert.ToHexStringLower(SHA256.HashData(zip));
        var impulses = package.Files.Keys.Where(p => p.EndsWith(".wav", StringComparison.OrdinalIgnoreCase))
            .Order(StringComparer.OrdinalIgnoreCase).ToArray();
        return (new Entry(package.Id, package.Name, package.Version, package.Author,
            package.Description, impulses, hash), package);
    }

    internal Entry[] List()
    {
        lock (gate)
        {
            CheckFolder(folder);
            if (!Directory.Exists(folder)) return [];
            var entries = new List<Entry>();
            foreach (var path in Directory.EnumerateFiles(folder, "*.zip").Take(Limit))
            {
                try
                {
                    var item = Inspect(path).Entry;
                    if (path == Current(item)) entries.Add(item);
                }
                catch (Exception e) when (e is IOException or InvalidDataException or UnauthorizedAccessException)
                { /* A broken package should not disable other plugins. */ }
            }
            return entries.OrderBy(e => e.Name, StringComparer.CurrentCultureIgnoreCase).ToArray();
        }
    }

    internal Entry Install(CiderPackage package)
    {
        lock (gate)
        {
            using var lease = Lease();
            if (Directory.EnumerateFiles(folder, "*.zip").Take(Limit).Count() >= Limit)
                throw new InvalidDataException("Remove a Cider plugin before adding another. The limit is 12.");
            string temp = Path.Combine(folder, Guid.NewGuid().ToString("N") + ".tmp");
            try
            {
                using (var file = Writer(temp, FileMode.CreateNew))
                {
                    package.Write(file);
                    file.Flush(true);
                }
                var (item, normalized) = Inspect(temp);
                string prefix = Prefix(item.Id);
                if (item.Id != package.Id || normalized.Main != package.Main || item.Name != package.Name)
                    throw new InvalidDataException("The Cider plugin changed during installation.");
                if (Directory.EnumerateFiles(folder, prefix + "*.zip").Any())
                    throw new InvalidDataException("This plugin ID is already installed. Remove it before installing a new version.");
                string target = Path.Combine(folder, prefix + item.Generation + ".zip");
                CheckFile(target);
                File.Move(temp, target, overwrite: false);
                return item;
            }
            finally { File.Delete(temp); }
        }
    }

    internal CiderPackage Read(Entry entry)
    {
        var (item, package) = Inspect(Current(entry));
        if (item.Generation != entry.Generation || item.Id != entry.Id)
            throw new InvalidDataException("The Cider plugin changed on disk. Install it again.");
        return package;
    }

    internal void Remove(Entry entry)
    {
        lock (gate)
        {
            using var lease = Lease();
            string path = Current(entry), settings = Path.ChangeExtension(path, ".json");
            CheckFile(settings);
            File.Delete(settings);
            File.Delete(path);
        }
    }

    private static JsonObject Settings(byte[] bytes)
    {
        if (bytes.Length > ConfigBytes) throw new InvalidDataException("Plugin settings exceed 32 KiB.");
        try
        {
            return JsonNode.Parse(bytes, documentOptions: new() { MaxDepth = 16, AllowDuplicateProperties = false })
                as JsonObject ?? throw new InvalidDataException("Invalid plugin settings.");
        }
        catch (JsonException e) { throw new InvalidDataException("Invalid plugin settings.", e); }
    }

    internal JsonObject Config(Entry entry)
    {
        string path = Path.ChangeExtension(Current(entry), ".json");
        CheckFile(path);
        if (!File.Exists(path)) return new JsonObject();
        using var input = File.OpenRead(path);
        if (input.Length > ConfigBytes) throw new InvalidDataException("Plugin settings exceed 32 KiB.");
        var bytes = new byte[input.Length];
        input.ReadExactly(bytes);
        return Settings(bytes);
    }

    internal void SaveConfig(Entry entry, JsonObject config)
    {
        var bytes = JsonSerializer.SerializeToUtf8Bytes(config);
        Settings(bytes);
        lock (gate)
        {
            using var lease = Lease();
            string path = Path.ChangeExtension(Current(entry), ".json");
            CheckFile(path);
            string temp = Path.Combine(folder, Guid.NewGuid().ToString("N") + ".tmp");
            try
            {
                using (var file = Writer(temp, FileMode.CreateNew))
                {
                    file.Write(bytes);
                    file.Flush(true);
                }
                File.Move(temp, path, overwrite: true);
            }
            finally { File.Delete(temp); }
        }
    }

    internal async Task<string> ImportImpulse(Entry entry, string path)
    {
        if (!entry.Impulses.Contains(path, StringComparer.Ordinal) || !path.EndsWith(".wav", StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("Select a bundled WAV.");
        var package = await Task.Run(() => Read(entry)).ConfigureAwait(false);
        if (!package.Files.TryGetValue(path, out var bytes) || bytes.Length is < 44 or > 7 * 1024 * 1024)
            throw new InvalidDataException("Invalid bundled impulse.");
        string stem = new(Path.GetFileNameWithoutExtension(path).Take(60)
            .Select(c => char.IsLetterOrDigit(c) || c is '-' or '+' ? c : '_').ToArray());
        string digest = Convert.ToHexStringLower(SHA256.HashData(bytes))[..16];
        string name = $"Cider_{stem}_{digest}.wav";
        CheckFolder(ImpulseLibrary.Root);
        string target = ImpulseLibrary.Resolve(name);
        if (File.Exists(target))
        {
            if (new FileInfo(target).Length != bytes.Length ||
                !(await File.ReadAllBytesAsync(target).ConfigureAwait(false)).SequenceEqual(bytes))
                throw new IOException("A different impulse already exists with this name.");
            await Task.Run(() => ImpulseResponse.Read(target)).ConfigureAwait(false);
        }
        else await ImpulseLibrary.Import(name, new MemoryStream(bytes, writable: false)).ConfigureAwait(false);
        return name;
    }
}
