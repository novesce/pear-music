// SPDX-License-Identifier: GPL-3.0-only
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

namespace PearMusic;

// One decoded image per cover. A larger image also serves its smaller
// thumbnails. Keep active requests out of the eviction pool.
internal sealed class ArtworkCache<T>(HttpClient http, string root, Func<byte[], int, T> decode) where T : class
{
    private const int MaxBytes = 4 * 1024 * 1024;
    private static readonly Regex Size = new(@"/[0-9]+x[0-9]+bb\.", RegexOptions.CultureInvariant);
    private sealed record Entry(int Width, Task<T?> Image) { public long LastUse; }
    private readonly Dictionary<string, Entry> images = [];
    private readonly SemaphoreSlim slots = new(4);
    private readonly string folder = Path.Combine(root, "chart-artwork");
    private readonly object disk = new();
    private long clock, pixels;

    public async Task<T?> Get(string url, int width, bool chart = false)
    {
        if (!Uri.TryCreate(url, UriKind.Absolute, out var uri) || uri.Scheme != "https" ||
            !uri.IsDefaultPort || uri.UserInfo.Length > 0 || !uri.Host.EndsWith(".mzstatic.com", StringComparison.OrdinalIgnoreCase))
            return null;
        string key = Size.Replace(uri.GetLeftPart(UriPartial.Path), "/bb.") + uri.Query;
        Entry entry;
        lock (images)
        {
            if (images.TryGetValue(key, out var hit) && hit.Width >= width)
            {
                hit.LastUse = ++clock;
                entry = hit;
            }
            else
            {
                var request = Size.Replace(uri.GetLeftPart(UriPartial.Path), $"/{width}x{width}bb.") + uri.Query;
                bool persist = chart && uri.Query.Length == 0 && uri.Fragment.Length == 0;
                entry = new(width, Task.Run(() => Load(request, width, persist))) { LastUse = ++clock };
                if (hit != null) pixels -= hit.Width * hit.Width;
                images[key] = entry;
                pixels += width * width;
            }
        }
        var image = await entry.Image.ConfigureAwait(false);
        lock (images)
        {
            if (image == null && ReferenceEquals(images.GetValueOrDefault(key), entry))
            {
                images.Remove(key);
                pixels -= entry.Width * entry.Width;
            }
            // About 16 MiB of square RGBA pixels. Size matters more than
            // entry count when browsing a mix of thumbnails and large covers.
            while (images.Count > 96 || pixels > 4_000_000)
            {
                var oldest = images.Where(x => x.Value.Image.IsCompleted).DefaultIfEmpty().MinBy(x => x.Value?.LastUse);
                if (oldest.Key == null) break;
                images.Remove(oldest.Key);
                pixels -= oldest.Value.Width * oldest.Value.Width;
            }
        }
        return image;
    }

    // Filesystem calls and decoding run on workers, including cache hits.
    private async Task<T?> Load(string url, int width, bool persist)
    {
        await slots.WaitAsync().ConfigureAwait(false);
        try
        {
            string? file = persist ? Path.Combine(folder, Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(url))) + ".art") : null;
            if (file != null && FromDisk(file, width) is { } saved) return saved;
            using var response = await http.GetAsync(url).ConfigureAwait(false);
            response.EnsureSuccessStatusCode();
            var bytes = await response.Content.ReadAsByteArrayAsync().ConfigureAwait(false);
            if (bytes.Length is 0 or > MaxBytes) return null;
            var result = decode(bytes, width);
            if (file != null) Save(file, response, bytes);
            return result;
        }
        catch (Exception) { return null; }
        finally { slots.Release(); }
    }

    // Only the public Discover banner and chart shelf use the disk cache.
    private T? FromDisk(string file, int width)
    {
        try
        {
            if (new DirectoryInfo(folder).LinkTarget != null) return null;
            var info = new FileInfo(file);
            if (!info.Exists || info.LinkTarget != null || info.Length is <= 8 or > MaxBytes + 8) return null;
            using var reader = new BinaryReader(info.OpenRead());
            if (reader.ReadInt64() <= DateTime.UtcNow.Ticks) return null;
            return decode(reader.ReadBytes((int)info.Length - 8), width);
        }
        catch (Exception) { return null; } // An invalid entry gets a fresh download.
    }

    private void Save(string file, HttpResponseMessage response, byte[] bytes)
    {
        var policy = response.Headers.CacheControl;
        if (policy is { NoCache: true } or { NoStore: true } or { Private: true }) return;
        var temp = file + "." + Path.GetRandomFileName();
        try
        {
            var now = DateTimeOffset.UtcNow;
            var expires = now.AddHours(2);
            if (policy?.MaxAge is { } age)
            {
                var remaining = age - (response.Headers.Age ?? TimeSpan.Zero);
                if (remaining < TimeSpan.FromHours(2)) expires = now + remaining;
            }
            if (response.Content.Headers.Expires is { } limit && limit < expires) expires = limit;
            if (expires <= now) return;
            if (OperatingSystem.IsLinux())
                Directory.CreateDirectory(folder, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
            else Directory.CreateDirectory(folder);
            if (new DirectoryInfo(folder).LinkTarget != null) return;
            using (var writer = new BinaryWriter(new FileStream(temp, FileMode.CreateNew, FileAccess.Write)))
            {
                writer.Write(expires.UtcTicks);
                writer.Write(bytes);
            }
            lock (disk)
            {
                File.Move(temp, file, true);
                long total = 0;
                int count = 0;
                var files = new DirectoryInfo(folder).EnumerateFiles("*.art").Where(item =>
                    item.Name.Length == 68 && item.Name[..64].All(char.IsAsciiHexDigit) && item.LinkTarget == null);
                foreach (var item in files.OrderByDescending(x => x.LastWriteTimeUtc))
                    if ((total += item.Length) > 32 * 1024 * 1024 || ++count > 150) item.Delete();
            }
        }
        catch (Exception) { /* A read-only cache must not prevent rendering. */ }
        finally { try { File.Delete(temp); } catch (Exception) { } }
    }
}
