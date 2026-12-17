// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal static class DownloadSourcesTests
{
    private static void Check(bool valid, string label)
    {
        if (!valid) throw new Exception("Source lookup check failed: " + label);
    }

    internal static void Run()
    {
        var root = Directory.CreateTempSubdirectory("pear-sources-");
        try
        {
            string In(string file) => Path.Combine(root.FullName, file);
            string Add(string file)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(In(file))!);
                // The index looks only at names. Media verification belongs to the download pipeline.
                File.WriteAllText(In(file), "fixture");
                return new Uri(In(file)).AbsoluteUri;
            }
            DownloadSources Load(string folder = "", string json = "", CancellationToken token = default) =>
                DownloadSources.Load(folder, json, token).GetAwaiter().GetResult();
            static JsonObject Song(string id, string artist = "", string title = "", string album = "") =>
                new() { ["id"] = id, ["artist"] = artist, ["title"] = title, ["album"] = album };
            var manifest = In("links.json");
            void Reject(string invalid)
            {
                File.WriteAllText(manifest, invalid);
                try { Load("", manifest); }
                catch (InvalidDataException e)
                {
                    Check(!e.ToString().Contains("private"), "no source details in manifest errors");
                    return;
                }
                throw new Exception("Unexpected manifest accepted.");
            }

            Check(Load().Count == 0, "empty settings");
            var flat = Add("Collection/Beyoncé – Don’t Go #1.flac");
            var numbered = Add("Band/First Album/03 - Track Name.wav");
            var japanese = Add("テスト - バンド.flac");
            var exact = Add("12345678901234567890.M4A");
            Add("123.flac");
            Add("Hidden/.555.flac");
            Add(".hidden/555.flac");
            Add("Pear Music/555.flac");
            Add("Girlie Music/555.flac");
            Add("555.txt");
            Add("555.m3u");
            Add("Unknown.flac");
            Add("654.mp3");
            Add("654.oga");
            Add("Test - Title.flac");
            Add("test - title.opus");
            File.CreateSymbolicLink(In("555.flac"), In("123.flac"));
            Directory.CreateSymbolicLink(In("loop"), root.FullName);
            if (OperatingSystem.IsLinux())
            {
                Add("777.flac");
                File.SetUnixFileMode(In("777.flac"), UnixFileMode.None);
            }
            var index = Load(root.FullName);
            Check(index.Count == 5, "matchable files only");
            Check(index.Resolve(Song("99", "BEYONCE", "Don't Go 1")) == flat, "case, accents and punctuation");
            Check(index.Resolve(Song("99", "Band", "Track Name", "First Album")) == numbered, "album subfolder");
            Check(index.Resolve(Song("99", "テスト", "バンド")) == japanese &&
                  index.Resolve(Song("99", "テスト", "ハント")) == null, "distinct Japanese voicing");
            Check(index.Resolve(Song("99", "Band", "Track Name", "Other Album")) == null, "wrong album");
            Check(index.Resolve(Song("12345678901234567890")) == exact, "catalog ID precision");
            Check(index.Resolve(Song("555")) == null && index.Resolve(Song("777")) == null, "excluded files");
            Check(index.Resolve(Song("654")) == null && index.Resolve(Song("99", "Test", "Title")) == null, "duplicates");
            Check(index.Resolve(Song("99", "Beyonce", "Go")) == null, "no partial matches");
            Check(index.Resolve(Song("99", "", "Unknown")) == null, "no title-only matches");
            File.Delete(In("123.flac"));
            Check(index.HasMatch(Song("123")) && !index.HasMatch(Song("555")), "row matches use the indexed snapshot");
            Check(index.Resolve(Song("123")) == null, "source removed after scan");
            Add("123.flac");
            Add("Band - Track Name.aac");
            Check(Load(root.FullName).Resolve(Song("99", "Band", "Track Name", "First Album")) == null,
                "ambiguous album and flat copies");

            const string url = "https://audio.example/file?token=private";
            File.WriteAllText(manifest, """{"123":"https://audio.example/file?token=private"}""");
            Check(Load("", manifest).Resolve(Song("123")) == url, "manifest only");
            Check(Load(root.FullName, manifest).Resolve(Song("123")) == url, "explicit mapping takes precedence");
            Reject("""{"123":"http://audio.example/private"}""");
            Reject("""{"123":"https://user:private@audio.example/file"}""");
            Reject("""{"123":"https://music.apple.com/private"}""");
            Reject("""{"123":"file:///private/audio.flac"}""");
            Reject("""{"123":"https://audio.example/a","123":"https://audio.example/b"}""");
            Reject("""{"private":123}""");
            Reject("invalid private");
            try { Load(root.FullName, "", new CancellationToken(canceled: true)); }
            catch (OperationCanceledException) { return; }
            throw new Exception("Source lookup ignored cancellation.");
        }
        finally { root.Delete(recursive: true); }
    }
}
