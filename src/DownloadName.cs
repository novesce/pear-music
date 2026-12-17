// SPDX-License-Identifier: MIT
// C# port of renderTemplate and sanitizePathComponent from Kapple Music
// v1.3.0, engine/core/export/template.go. See third_party/Kapple-Music/LICENSE.
// Copyright (c) 2026 Kapy2003. Portions Copyright (c) 2026 SilentOne.
using System.Text;
using System.Text.Json.Nodes;

namespace PearMusic;

internal static class DownloadName
{
    internal static readonly string[] Templates =
    [
        "{artist} - {title}", "{title} - {artist}",
        "{artist} - {album} - {title}", "{id} - {title}"
    ];

    // Keep Pear's offline library flat. Only the built-in templates may
    // supply placeholders, and a metadata value is never expanded twice.
    internal static string Render(string template, JsonObject song)
    {
        string Field(string key) => song[key] is JsonValue v && v.TryGetValue<string>(out var s)
            ? Component(s) : "";

        string title = Field("title");
        // Downloads appends the extension. Keep other dots in song titles.
        if (title.EndsWith(".flac", StringComparison.OrdinalIgnoreCase)) title = Component(title[..^5]);
        if (title.Length == 0) return ""; // Let Downloads use the file's tags.
        string artist = Field("artist"), album = Field("album"), id = Field("id");
        if (id.Length is 0 or > 20 || id[0] == '0' || !id.All(char.IsAsciiDigit)) id = "";
        string Value(string token) => token switch
        {
            "{artist}" => artist, "{title}" => title, "{album}" => album, "{id}" => id, _ => ""
        };
        if (Templates.Contains(template))
        {
            var parts = template.Split(" - ").Select(Value).ToArray();
            if (parts.All(part => part.Length > 0)) return string.Join(" - ", parts);
        }
        return artist.Length > 0 ? $"{artist} - {title}" : title;
    }

    private static string Component(string text)
    {
        if (text.Contains("://")) return "";
        var value = new StringBuilder();
        foreach (char c in text)
        {
            if (char.IsControl(c) || c is >= '\u202a' and <= '\u202e' or >= '\u2066' and <= '\u2069') continue;
            value.Append(c switch
            {
                ':' => '꞉', '/' => '⁄', '\\' => '⧵', '?' => '？', '*' => '＊',
                '"' => '＂', '<' => '＜', '>' => '＞', '|' => '｜', _ => c
            });
        }
        string name = value.ToString().Trim();
        return name.Trim('.').Length == 0 ? name.Replace('.', '．') : name;
    }
}
