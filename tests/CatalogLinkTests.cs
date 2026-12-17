// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal static class CatalogLinkTests
{
    public static void Run()
    {
        const string root = "https://music.apple.com/";
        static void Check(string input, CatalogTarget expected, string expectedId = "")
        {
            if (CatalogLink.Parse(input, out var id) != expected || id != expectedId)
                throw new Exception($"Incorrect catalog link handling for {input}");
        }

        Check(root + "song/123456", CatalogTarget.Song, "123456");
        Check(root + "th/song/123456?l=th", CatalogTarget.Song, "123456");
        Check(root + "jp/song/%E6%9B%B2/123456/?l=en#time", CatalogTarget.Song, "123456");
        Check(root + "album/track-name/999?i=123456", CatalogTarget.Song, "123456");
        Check(root + "us/album/999?l=en&i=123456&app=music", CatalogTarget.Song, "123456");
        Check(root + "th/album/" + new string('a', 350) + "/999?i=123456", CatalogTarget.Song, "123456");
        Check(root + "music-video/123456", CatalogTarget.Video, "123456");
        Check(root + "th/music-video/example/123456?uo=4", CatalogTarget.Video, "123456");
        Check(root + "jp/music-video/%E6%9B%B2/123456/?l=ja", CatalogTarget.Video, "123456");

        foreach (var path in new[] {
            "song/", "us/song/none", "song/0", "song/000123", "song/123tail", "song/123?i=222",
            "song/123456789012345678901", "song//123", "us/song/title/123/other/777", "th/song/๑๒๓",
            "album/999?i=", "album/999?i", "album/999?i=0", "album/999?i=123%264", "album/x?i=123",
            "album/999?i=123&i=234", "album/999?i=123&%69=123", "us/music-video/0",
            "music-video/123?i=456", "th/music-video/name/100/200", "music-video/12%2F3"
        }) Check(root + path, CatalogTarget.InvalidSong);

        foreach (var path in new[] { "us/radio", "th/album/a/999", "album/999?l=en", "playlist/name/pl.123?i=456" })
            Check(root + path, CatalogTarget.Browse);
        foreach (var input in new[] { "song title", "http://music.apple.com/song/123",
            "https://music.apple.com.invalid/song/123", "https://music.apple.com@invalid.com/song/123" })
            Check(input, CatalogTarget.Search);

        var existing = new JsonObject { ["id"] = "123", ["title"] = "Known", ["artist"] = "Artist" };
        if (CatalogLink.Track("123", [existing]) != existing)
            throw new Exception("Lost metadata for a known song.");
        var video = CatalogLink.Video("123", "th", [existing]);
        if ((string?)video["kind"] != "music-video" || (string?)video["url"] != root + "th/music-video/123" ||
            (bool?)video["pendingMetadata"] != true || CatalogLink.Video("123", "th", [video]) != video ||
            CatalogLink.Track("123", [video, existing]) != existing)
            throw new Exception("Music video and song metadata must stay separate.");
        var link = CatalogLink.Track("456", [existing]);
        if ((string?)link["url"] != root + "song/456" || (bool?)link["pendingMetadata"] != true)
            throw new Exception("Missing canonical song URL or metadata request.");

        var playback = new Playback();
        playback.Select(new() { ["tracks"] = new JsonArray(link) });
        if (playback.Advance(new() { ["ended"] = true }, () => existing) != existing)
            throw new Exception("The explicit queue must follow a pasted song.");
    }
}
