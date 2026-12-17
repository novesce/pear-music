// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

// Translate documented GET envelopes or PATCH bodies, never executable
// plugin code. Only the supported fields can change the draft.
internal sealed record MixSettings(bool Enabled = false, int Seconds = 4, bool Adaptive = true,
    bool Apple = true, bool Skips = true, bool Albums = false, bool Playlists = true,
    bool Live = false, bool Dj = false, int Tempo = 70, int Loudness = 60, bool Energy = false)
{
    internal static MixSettings From(JsonObject prefs)
    {
        if (prefs["mix"] is not JsonObject values) return new();
        try
        {
            var settings = values.Deserialize<MixSettings>();
            return settings is { Seconds: >= 1 and <= 10, Tempo: >= 0 and <= 100, Loudness: >= 0 and <= 100 }
                ? settings : new();
        }
        catch (JsonException) { return new(); }
    }

    internal void Save(JsonObject prefs) => prefs["mix"] = JsonSerializer.SerializeToNode(this);

    internal MixSettings Import(string json)
    {
        if (json.Length is 0 or > 8192) throw new InvalidDataException();
        try
        {
            if (JsonNode.Parse(json, documentOptions: new() { MaxDepth = 6, AllowDuplicateProperties = false })
                is not JsonObject root) throw new InvalidDataException();
            var data = (root["data"] ?? root).AsObject();
            bool dj = data.ContainsKey("energyBoost") || data.ContainsKey("normalizeDurationMs");
            bool crossfade = data.ContainsKey("durationSec") || data.ContainsKey("skipEnabled") ||
                data.ContainsKey("tempoSensitivity") || data.ContainsKey("loudnessSensitivity");
            if (!dj && !crossfade && !data.ContainsKey("exclusions")) throw new InvalidDataException();
            int Percent(string key, int fallback) => data[key] == null ? fallback :
                data[key]!.GetValue<double>() is >= 0 and <= 1 and var value
                    ? (int)Math.Round(value * 100) : throw new InvalidDataException();
            double seconds = (double?)data["durationSec"] ?? (int?)data["normalizeDurationMs"] / 1000d ?? Seconds;
            var exclude = data["exclusions"]?.AsObject();
            bool Mix(string key, bool current) => exclude?[key] == null ? current : !exclude[key]!.GetValue<bool>();
            return this with
            {
                Enabled = (bool?)data["enabled"] ?? Enabled,
                Adaptive = dj || (!crossfade && Adaptive),
                Seconds = (int)Math.Clamp(Math.Round(seconds), 1, 10),
                Skips = (bool?)data["skipEnabled"] ?? Skips,
                Energy = (bool?)data["energyBoost"] ?? Energy,
                Tempo = Percent("tempoSensitivity", Tempo),
                Loudness = Percent("loudnessSensitivity", Loudness),
                Albums = Mix("albums", Albums), Playlists = Mix("playlists", Playlists),
                Live = Mix("liveAlbums", Live), Dj = Mix("djMixes", Dj)
            };
        }
        catch (Exception e) when (e is JsonException or FormatException or InvalidOperationException or
            ArgumentException or OverflowException)
        { throw new InvalidDataException("Invalid transition settings."); }
    }

    internal bool Allows(bool automatic, bool playlist, string album, string next)
    {
        if (!Enabled || (!automatic && !Skips) || (playlist && !Playlists) ||
            (!Albums && album.Length > 0 && album == next)) return false;
        bool Marked(string value, string tag) => value.Contains(tag, StringComparison.OrdinalIgnoreCase);
        bool Excluded(string title) => (!Dj && Marked(title, "DJ Mix")) ||
            (!Live && (Marked(title, "(Live") || Marked(title, "[Live") ||
                title.StartsWith("Live at ", StringComparison.OrdinalIgnoreCase)));
        return !Excluded(album) && !Excluded(next);
    }
}
