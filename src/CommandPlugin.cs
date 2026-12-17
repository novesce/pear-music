// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;

namespace PearMusic;

// User-initiated actions only. Packs have no code, HTML, file or URL handlers.
internal sealed record CommandPlugin(int Format, string Id, string Name, string Description, CommandPlugin.Item[] Commands)
{
    internal sealed record Item(string Title, string Action, double? Value = null, string? Text = null)
    {
        internal string Summary => Action switch
        {
            "copy" => "Copy “" + Text + "”",
            "sleep" => $"Pause in {Value} min",
            "speed" => $"Set speed to {Value}×",
            "seek" => $"Seek {Value:+0;-0} s",
            "artist" or "album" => $"Search for this {Action}",
            "mark" => "Mark the current position",
            "loop" => "Loop from marked position",
            _ => "Clear loop"
        };

        internal string Render(string title, string artist, string album, string time, string url) =>
            Regex.Replace(Text ?? "", @"\{(title|artist|album|time|url)\}", match => match.Groups[1].Value switch
            {
                "title" => title, "artist" => artist, "album" => album, "time" => time, _ => url
            });
    }

    internal const int MaxBytes = 16384, MaxImports = 12;
    private static readonly JsonSerializerOptions Options = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase, UnmappedMemberHandling = JsonUnmappedMemberHandling.Disallow,
        MaxDepth = 6, AllowDuplicateProperties = false, DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull,
        WriteIndented = true
    };
    internal byte[] Export() => JsonSerializer.SerializeToUtf8Bytes(this, Options);
    internal static CommandPlugin Parse(ReadOnlySpan<byte> bytes)
    {
        static bool Plain(string? s, int max) => !string.IsNullOrWhiteSpace(s) && s.Length <= max &&
            s == s.Trim() && !s.Any(c => char.IsControl(c) || char.GetUnicodeCategory(c) == System.Globalization.UnicodeCategory.Format);
        if (bytes.Length > MaxBytes) throw new InvalidDataException();
        if (bytes.StartsWith("\uFEFF"u8)) bytes = bytes[3..];
        CommandPlugin? p;
        try { p = JsonSerializer.Deserialize<CommandPlugin>(bytes, Options); }
        catch (JsonException e) { throw new InvalidDataException("Invalid plugin JSON", e); }
        if (p is not { Format: 1, Commands.Length: >= 1 and <= 12 } || !Plain(p.Id, 40) ||
            !Regex.IsMatch(p.Id, "^[a-z][a-z0-9-]*$") || !Plain(p.Name, 36) || !Plain(p.Description, 150))
            throw new InvalidDataException();
        HashSet<string> seen = new(StringComparer.OrdinalIgnoreCase);
        foreach (var c in p.Commands)
        {
            if (c == null || !Plain(c.Title, 48) || !seen.Add(c.Title) || c.Action != "copy" && c.Text != null)
                throw new InvalidDataException();
            bool valid = c.Action switch
            {
                "seek" => c.Value is >= -120 and <= 120 and not 0 && c.Value % 1 == 0,
                "speed" => c.Value is double rate && DesktopMedia.PlaybackRates.Contains(rate),
                "sleep" => c.Value is >= 1 and <= 180 && c.Value % 1 == 0,
                "artist" or "album" or "mark" or "loop" or "clear" => c.Value == null,
                "copy" => c.Value == null && Plain(c.Text, 180) &&
                    !c.Render("", "", "", "", "").Any(ch => ch is '{' or '}'),
                _ => false
            };
            if (!valid) throw new InvalidDataException();
        }
        return p;
    }

    internal static async Task<CommandPlugin> Read(Stream input)
    {
        byte[] buffer = new byte[MaxBytes + 1];
        int size = await input.ReadAtLeastAsync(buffer, buffer.Length, throwOnEndOfStream: false);
        return Parse(buffer.AsSpan(0, size));
    }

    internal static readonly CommandPlugin[] Bundled = Load();
    internal static readonly CommandPlugin Rehearsal = Bundled.Single(p => p.Id == "rehearsal");
    private static CommandPlugin[] Load()
    {
        var assembly = typeof(CommandPlugin).Assembly;
        return assembly.GetManifestResourceNames().Where(n => n.Contains(".assets.plugins.") && n.EndsWith(".json"))
            .OrderDescending(StringComparer.Ordinal).Select(n =>
            {
                using var input = assembly.GetManifestResourceStream(n)!;
                using var data = new MemoryStream();
                input.CopyTo(data);
                return Parse(data.ToArray());
            }).ToArray();
    }
}

internal sealed class PhraseLoop(string plugin, string track, double start)
{
    internal string Plugin => plugin;
    internal string Track => track;
    internal double Start => start;
    internal double? End { get; private set; }
    private long next;
    internal bool SetEnd(double end)
    {
        if (!double.IsFinite(end) || end < start + 2) return false;
        End = end;
        return true;
    }
    internal bool Rewind(double seconds, long now)
    {
        if (!(seconds >= End) || now < next) return false;
        next = now + 1500;
        return true;
    }
}
