// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal static class DownloadNameTests
{
    internal static void Run()
    {
        var song = new JsonObject
        {
            ["artist"] = " AC/DC ", ["album"] = "雨", ["title"] = "Mr. Brightside", ["id"] = "123"
        };
        void Expect(string template, string expected)
        {
            string name = DownloadName.Render(template, song);
            if (name != expected || Path.GetFileName(name) != name)
                throw new Exception($"Unexpected download name for {template}");
        }
        var templates = DownloadName.Templates;
        Expect(templates[0], "AC⁄DC - Mr. Brightside");
        Expect(templates[1], "Mr. Brightside - AC⁄DC");
        Expect(templates[2], "AC⁄DC - 雨 - Mr. Brightside");
        Expect(templates[3], "123 - Mr. Brightside");
        Expect("../{title}", "AC⁄DC - Mr. Brightside");
        song["album"] = "  ";
        song["id"] = "123/4";
        Expect(templates[2], "AC⁄DC - Mr. Brightside");
        Expect(templates[3], "AC⁄DC - Mr. Brightside");
        song["artist"] = new JsonArray();
        song["title"] = "{artist}: <a>\\b?*|\"\n\u202e";
        Expect(templates[1], "{artist}꞉ ＜a＞⧵b？＊｜＂");
        song["title"] = "Mr. Brightside.FLAC";
        Expect("", "Mr. Brightside");
        song["title"] = "..";
        Expect("", "．．");
        song["title"] = "https://example.invalid/private";
        Expect("", "");
        song.Remove("title");
        Expect(templates[0], "");
    }
}
