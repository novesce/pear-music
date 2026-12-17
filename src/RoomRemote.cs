// SPDX-License-Identifier: GPL-3.0-only
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

// The phone may name only a visible queue index, never a track URL, library
// key or playback source. A revision binds that index to an ordered snapshot.
internal sealed class RemoteQueue(JsonArray songs)
{
    internal static string Revision(IEnumerable<string> ids) =>
        Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(string.Join('\n', ids))))[..32];

    internal readonly string Version = Revision(songs.Select(s => s!["id"]!.ToString()));
    internal readonly int Count = songs.Count;
    private string? json;
    internal string Json => json ??= JsonSerializer.Serialize(new
    {
        version = Version,
        songs = songs.Select(s => new { title = s!["title"]?.ToString(), artist = s["artist"]?.ToString() })
    });
}

internal readonly record struct RemoteInput(int Value, string Target)
{
    internal static bool Parse(string command, string raw, out RemoteInput input)
    {
        input = default;
        if (raw.Length > 40) return false;
        int split = raw.IndexOf(':');
        var number = raw[(split + 1)..];
        if (number.Length is 0 or > 6 || !number.All(char.IsAsciiDigit) || !int.TryParse(number, out var value))
            return false;
        var target = split < 0 ? "" : raw[..split];
        input = new(value, target);
        return command switch
        {
            "volume" => split < 0 && value <= 100,
            "seek" => split is > 0 and <= 20 && target[0] != '0' && target.All(char.IsAsciiDigit) && value <= 604800,
            "play-queued" or "up" or "down" or "remove" =>
                split == 32 && target.All(char.IsAsciiHexDigit) && value < 500,
            _ => false
        };
    }

    internal bool Allowed(string command, bool controls, bool sliders, RemoteQueue? queue, string song, int duration)
    {
        if (!controls) return false;
        if (command == "volume") return sliders;
        if (command == "seek") return sliders && Target == song && Value < duration;
        if (queue == null || queue.Version != Target || Value >= queue.Count) return false;
        return command switch
        {
            "play-queued" or "remove" => true,
            "up" => Value > 0,
            "down" => Value + 1 < queue.Count,
            _ => false
        };
    }
}
