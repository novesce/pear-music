// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Text.Json.Nodes;
namespace PearMusic;

internal static class DownloadsTests
{
    private static void Check(bool value, string test)
    {
        if (!value) throw new Exception("Download check failed: " + test);
    }

    private sealed class Server(byte[] audio) : HttpMessageHandler
    {
        public int Requests { get; private set; }
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            Requests++;
            Check(request.RequestUri!.Scheme == "https" && request.Headers.Authorization == null &&
                !request.Headers.Contains("Cookie"), "standalone HTTPS request");
            var result = new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(audio) };
            switch (request.RequestUri.AbsolutePath)
            {
                case "/link":
                case "/loop":
                case "/downgrade":
                    result.StatusCode = HttpStatusCode.Found;
                    var to = request.RequestUri.AbsolutePath switch
                    {
                        "/link" => "/A%20%231.wav?access=private",
                        "/loop" => "/loop",
                        _ => "http://test.invalid/plain"
                    };
                    result.Headers.Location = new Uri(to, UriKind.RelativeOrAbsolute);
                    break;
                case "/huge": result.Content.Headers.ContentLength = Downloads.MaxInput + 1; break;
                case "/short": result.Content.Headers.ContentLength = audio.Length + 1; break;
                case "/site": result.Content.Headers.ContentType = new("text/html"); break;
                case "/missing": result.StatusCode = HttpStatusCode.NotFound; break;
            }
            return Task.FromResult(result);
        }
    }

    private static byte[] Wave()
    {
        using var data = new MemoryStream();
        using var wav = new BinaryWriter(data);
        wav.Write("RIFF"u8); wav.Write(36 + 16000); wav.Write("WAVEfmt "u8); wav.Write(16);
        wav.Write((short)1); wav.Write((short)1); wav.Write(8000); wav.Write(16000);
        wav.Write((short)2); wav.Write((short)16); wav.Write("data"u8);
        wav.Write(16000); wav.Write(new byte[16000]);
        return data.ToArray();
    }

    internal static async Task Run()
    {
        var root = Directory.CreateTempSubdirectory("pear-downloads-");
        try
        {
            var url = new Uri(root.FullName).AbsoluteUri;
            var server = new Server(Wave());
            using var client = new HttpClient(server);
            var downloads = new Downloads(url, client);
            var library = Path.Combine(root.FullName, "Pear Music");
            var tracks = JsonNode.Parse(downloads.List())!["tracks"]!.AsArray();
            Check(tracks.Count == 0, "empty library");

            async Task Reject(string address, string? id = null)
            {
                try { await downloads.Save(address, (_, _) => { }, default, id); }
                catch (InvalidDataException ex)
                {
                    Check(!ex.Message.Contains("private"), "signed links stay private");
                    return;
                }
                throw new Exception("Unexpected download accepted.");
            }
            await Reject("https://music.apple.com/th/song/test/123");
            await Reject("http://test.invalid/plain");
            await Reject("file://otherhost/private/music");
            await Reject("https://example:private@test.invalid/file");
            await Reject("https://test.invalid/link", "../42");
            await Reject("https://test.invalid/link", "0");
            Check(server.Requests == 0, "invalid URL rejected before network");
            foreach (var path in new[] { "site", "short", "huge", "missing", "downgrade", "loop" })
                await Reject("https://test.invalid/" + path + "?key=private");
            using var cts = new CancellationTokenSource();
            try
            {
                await downloads.Save("https://test.invalid/cancel",
                    (stage, _) => { if (stage == "Downloading") cts.Cancel(); }, cts.Token);
                throw new Exception("Expected transfer cancellation.");
            }
            catch (OperationCanceledException) when (cts.IsCancellationRequested) { }
            Check(!Directory.EnumerateFileSystemEntries(library).Any(), "no cancelled or partial downloads published");
            if (!File.Exists("/usr/bin/ffmpeg") || !File.Exists("/usr/bin/ffprobe")) return;

            var stages = new HashSet<string>();
            void Update(string stage, double fraction)
            {
                Check(fraction is -1 or >= 0 and <= 1, "progress range");
                stages.Add(stage);
            }
            var saved = await downloads.Save("https://test.invalid/link", Update, default);
            Check((string?)JsonNode.Parse(saved)!["title"] == "A #1", "name after redirect");
            Check(stages.Contains("Downloading") && stages.Contains("Verifying"), "transfer and verification");
            var song = Path.Combine(library, "A #1.flac");
            var original = await File.ReadAllBytesAsync(song);
            Check(original.AsSpan().StartsWith("fLaC"u8), "published FLAC");
            if (OperatingSystem.IsLinux())
                Check(File.GetUnixFileMode(song) == (UnixFileMode.UserRead | UnixFileMode.UserWrite), "file permissions");
            var other = Path.Combine(root.FullName, "A #1.wav");
            await File.WriteAllBytesAsync(other, Wave());
            await downloads.Save(new Uri(other).AbsoluteUri, Update, default);
            Check(File.ReadAllBytes(other).SequenceEqual(Wave()), "source WAV stays unchanged after saving FLAC");
            Check(File.Exists(Path.Combine(library, "A #1 (2).flac")) &&
                File.ReadAllBytes(song).SequenceEqual(original), "original not overwritten");
            var list = new Downloads(url, client).List();
            Check(!list.Contains("private") && !list.Contains("test.invalid"), "no source links retained");
            tracks = JsonNode.Parse(list)!["tracks"]!.AsArray();
            Check(tracks.Count == 2 && tracks.All(t => File.Exists(new Uri((string)t!["url"]!).LocalPath)),
                "offline list rebuilt from playable file URIs after restart");

            JsonArray Reopen() => JsonNode.Parse(new Downloads(url, client).List())!["tracks"]!.AsArray();
            const string first = "12345678901234567890";
            var linked = JsonNode.Parse(await downloads.Save("https://test.invalid/link?token=private",
                Update, default, first, "../Artist - Track"))!;
            Check((string?)linked["title"] == "Artist - Track" && (string?)linked["trackId"] == first,
                "track name sanitized and linked with full precision");
            await downloads.Save(new Uri(song).AbsoluteUri, Update, default, "42", "Artist - Track");
            tracks = Reopen();
            Check(tracks.Count == 4 && tracks.Count(t => t!["trackId"] != null) == 2 &&
                tracks.Any(t => (string?)t!["title"] == "Artist - Track" && (string?)t!["trackId"] == first) &&
                tracks.Any(t => (string?)t!["title"] == "Artist - Track (2)" && (string?)t!["trackId"] == "42"),
                "duplicate titles associated by file after restart");
            var index = Path.Combine(library, ".pear-tracks.json");
            var contents = File.ReadAllText(index);
            Check(!contents.Contains("private") && !contents.Contains("test.invalid") && !contents.Contains("Artist"),
                "index excludes source links and names");
            if (OperatingSystem.IsLinux())
                Check(File.GetUnixFileMode(index) == (UnixFileMode.UserRead | UnixFileMode.UserWrite), "private index");
            var legacyIndex = Path.Combine(library, LegacyData.LegacyIndex);
            File.Move(index, legacyIndex);
            Check(Reopen().Count(t => t!["trackId"] != null) == 2, "existing download associations survive the upgrade");
            File.Move(legacyIndex, index);
            var duplicate = Path.Combine(library, "Artist - Track (2).flac");
            Check(File.ReadAllBytes(duplicate).SequenceEqual(original), "link leaves FLAC unchanged");
            File.Delete(Path.Combine(library, "Artist - Track.flac"));
            File.SetLastWriteTimeUtc(duplicate, DateTime.UtcNow.AddDays(-1));
            Check(Reopen().All(t => t!["trackId"] == null), "deleted and changed files lose their checkmarks");
            File.WriteAllText(index, "{broken");
            var unlinked = JsonNode.Parse(await downloads.Save(new Uri(song).AbsoluteUri,
                Update, default, "99", "Still playable"))!;
            Check(unlinked["warning"] != null && unlinked["trackId"] == null &&
                File.ReadAllText(index) == "{broken" && Reopen().Any(t => (string?)t!["title"] == "Still playable"),
                "an unreadable index leaves saves playable and reports a warning");
        }
        finally { root.Delete(true); }
    }
}
