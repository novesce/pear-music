// SPDX-License-Identifier: GPL-3.0-only
using System.Security.Cryptography;
using System.Text;

namespace PearMusic;

internal enum ContributionKind { Version, Suggestion, Translation, Pronunciation }

// Each contribution is an ordinary LRC. Unknown tags (including source
// filenames and URLs) are never copied from a file into a new contribution.
internal sealed record CommunityLyrics(ContributionKind Kind, string Credit, string Language,
    string Note, string Basis, LyricLine[] Lines)
{
    internal bool Layer => Kind is ContributionKind.Translation or ContributionKind.Pronunciation;

    internal static LyricLine[] Cues(string draft) => LyricLine.Parse(Encoding.UTF8.GetString(LyricDraft.Encode(draft)));

    internal static LyricLine[] Lead(LyricLine[] lines) => lines.Where(l => l.Text != "")
        .Select(l => l with { Text = l.Text.Split(LyricLine.Separator)[0] }).ToArray();

    // A translation stays applicable after retiming or adding a second
    // layer. A suggested replacement depends on the entire original.
    private static string Digest(LyricLine[] lines, bool layer) => LyricStore.Fingerprint(
        layer ? string.Join('\n', Lead(lines).Select(l => l.Text)) : LyricDraft.FromLines(lines));

    internal static CommunityLyrics Create(ContributionKind kind, string credit, string language,
        string note, string draft, string saved, string[]? companions = null)
    {
        var lines = Cues(draft);
        string basis = "";
        if (kind == ContributionKind.Suggestion)
        {
            if (string.IsNullOrWhiteSpace(saved)) throw new InvalidDataException("Save the original before suggesting a change.");
            var original = Cues(saved);
            if (original.SequenceEqual(lines)) throw new InvalidDataException("Make a change to the draft before suggesting an edit.");
            basis = Digest(original, false);
        }
        if (kind is ContributionKind.Translation or ContributionKind.Pronunciation)
        {
            if (string.IsNullOrWhiteSpace(language)) throw new InvalidDataException("Enter the language of this layer.");
            basis = Digest(lines, true);
            var lead = Lead(lines);
            if (companions == null || companions.Length != lead.Length)
                throw new InvalidDataException("Check the number of lines in this layer.");
            lines = lead.Select((l, i) => l with { Text = companions[i].Trim() }).ToArray();
            if (lines.All(l => l.Text == "")) throw new InvalidDataException("Write at least one companion line.");
        }
        var result = new CommunityLyrics(kind, credit.Trim(), language.Trim(), note.Trim(), basis, lines);
        _ = result.Encode();
        return result;
    }

    private static void Field(string text, int limit)
    {
        if (text.Length > limit || text.IndexOfAny(['[', ']', '\u2028', '\u2029']) >= 0 || text.Any(char.IsControl))
            throw new InvalidDataException($"Use up to {limit} characters without brackets or line breaks in each credit field.");
    }

    internal byte[] Encode()
    {
        Field(Credit, 64);
        Field(Language, 48);
        Field(Note, 160);
        if (!Enum.IsDefined(Kind) || (Kind == ContributionKind.Version ? Basis != "" :
                Basis.Length != 64 || !Basis.All(char.IsAsciiHexDigit)))
            throw new InvalidDataException("Check the version type and original lyric reference.");
        if (Layer && (Language == "" || Lines.Any(l => l.Text.Contains(LyricLine.Separator))))
            throw new InvalidDataException("A layer needs a language and at most one companion per cue.");
        var text = new StringBuilder();
        if (Credit != "") text.Append("[by:").Append(Credit).Append("]\n");
        if (Language != "") text.Append("[lang:").Append(Language).Append("]\n");
        if (Note != "") text.Append("[note:").Append(Note).Append("]\n");
        text.Append("[pear-kind:").Append(Kind).Append("]\n");
        if (Basis != "") text.Append("[pear-base:").Append(Basis).Append("]\n");
        // Reject ambiguous separators and line breaks rather than silently
        // changing imported words or splitting one layer into several.
        var body = Encoding.UTF8.GetString(LyricDraft.Encode(LyricDraft.FromLines(Lines)));
        if (!LyricLine.Parse(body).SequenceEqual(Lines))
            throw new InvalidDataException("Check for extra line breaks or ‘ | ’ inside a lyric.");
        var bytes = Encoding.UTF8.GetBytes(text.Append(body).ToString());
        if (bytes.Length > LyricStore.MaxBytes) throw new InvalidDataException("Versions must fit in 256 KiB.");
        return bytes;
    }

    internal static CommunityLyrics Read(Stream input)
    {
        string text = LyricStore.ReadText(input).TrimStart('\uFEFF');
        var tags = new Dictionary<string, string>();
        using var reader = new StringReader(text);
        while (reader.ReadLine() is { } raw)
        {
            var line = raw.Trim();
            if (line == "" || LyricLine.Stamp.IsMatch(line)) continue;
            int colon = line.IndexOf(':');
            if (!line.StartsWith('[') || !line.EndsWith(']') || colon < 2 || char.IsAsciiDigit(line[1]))
                throw new InvalidDataException("Check the LRC file for untimed lines or invalid timestamps.");
            var key = line[1..colon].ToLowerInvariant();
            key = key switch { "girlie-kind" => "pear-kind", "girlie-base" => "pear-base", _ => key };
            if (key is "by" or "lang" or "note" or "pear-kind" or "pear-base" &&
                !tags.TryAdd(key, line[(colon + 1)..^1].Trim()))
                throw new InvalidDataException("This file contains duplicate version information.");
        }
        string Tag(string name) => tags.GetValueOrDefault(name, "");
        var type = tags.GetValueOrDefault("pear-kind", "Version");
        if (!Enum.TryParse<ContributionKind>(type, out var kind) || kind.ToString() != type)
            throw new InvalidDataException("Unknown lyric contribution type.");
        var result = new CommunityLyrics(kind, Tag("by"), Tag("lang"), Tag("note"),
            Tag("pear-base"), LyricLine.Parse(text));
        _ = result.Encode();
        return result;
    }

    internal string Apply(string draft)
    {
        if (Kind == ContributionKind.Version) return LyricDraft.FromLines(Lines);
        if (string.IsNullOrWhiteSpace(draft))
            throw new InvalidDataException("Load the original lyrics before applying this contribution.");
        var original = Cues(draft);
        if (Digest(original, Layer) != Basis)
            throw new InvalidDataException("The original lyrics have changed. Return to the matching draft before applying this contribution.");
        if (!Layer) return LyricDraft.FromLines(Lines);
        if (Lead(original).Length != Lines.Length) throw new InvalidDataException("This layer has the wrong number of cues.");
        int index = 0;
        var result = original.Select(line =>
        {
            if (line.Text == "") return line;
            string companion = Lines[index++].Text;
            return companion == "" || line.Text.Split(LyricLine.Separator).Contains(companion)
                ? line : line with { Text = line.Text + LyricLine.Separator + companion };
        }).ToArray();
        string merged = LyricDraft.FromLines(result);
        _ = LyricDraft.Encode(merged);
        return merged;
    }

    // Transfer by row, including to plain text. A version can supply
    // instrumental breaks, but must never discard ones the user entered.
    internal string CopyTimes(string draft)
    {
        if (Kind != ContributionKind.Version)
            throw new InvalidDataException("Choose a full version to copy its times.");
        var rows = draft.ReplaceLineEndings("\n").Split('\n',
            StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        var words = rows.Select(row => row[LyricLine.Stamp.Match(row).Length..].Trim()).ToArray();
        bool hasBreaks = words.Contains("");
        int index = 0;
        var result = new StringBuilder();
        foreach (var cue in Lines)
        {
            string text = cue.Text == "" && !hasBreaks ? "" : index < words.Length ? words[index++] :
                throw new InvalidDataException("The draft has fewer lines than this version.");
            if ((text == "") != (cue.Text == ""))
                throw new InvalidDataException("The instrumental breaks don’t line up with your draft.");
            result.Append('[').Append(LyricDraft.Clock(cue.Milliseconds)).Append("] ").Append(text).Append('\n');
        }
        if (index != words.Length) throw new InvalidDataException("The draft has more lines than this version.");
        string changed = result.ToString().TrimEnd('\n');
        _ = LyricDraft.Encode(changed);
        return changed;
    }

    internal bool SameAs(CommunityLyrics other) =>
        (Kind, Credit, Language, Note, Basis) == (other.Kind, other.Credit, other.Language, other.Note, other.Basis)
        && Lines.SequenceEqual(other.Lines);
}

// Store independent immutable snapshots. Content-addressed names make
// repeated imports idempotent and keep song keys out of paths and LRCs.
internal sealed class CommunityStore(string root)
{
    internal const int Limit = 32;

    private string Folder(string key)
    {
        string folder = Path.Combine(root, LyricStore.Fingerprint(key));
        if (key.Length == 0 || new DirectoryInfo(root).LinkTarget != null || new DirectoryInfo(folder).LinkTarget != null)
            throw new InvalidDataException("Invalid lyric version location.");
        return folder;
    }

    private static string Name(byte[] bytes) => Convert.ToHexStringLower(SHA256.HashData(bytes)) + ".lrc";

    internal (CommunityLyrics[] Versions, int Skipped) Load(string key)
    {
        var folder = new DirectoryInfo(Folder(key));
        if (!folder.Exists) return ([], 0);
        var versions = new List<CommunityLyrics>();
        int skipped = 0;
        foreach (var file in folder.EnumerateFiles("*.lrc").OrderByDescending(f => f.LastWriteTimeUtc).Take(Limit))
        {
            try
            {
                if (file.LinkTarget != null || file.Length > LyricStore.MaxBytes) { skipped++; continue; }
                using var input = file.OpenRead();
                var item = CommunityLyrics.Read(input);
                if (file.Name != Name(item.Encode())) { skipped++; continue; }
                versions.Add(item);
            }
            catch (Exception e) when (e is InvalidDataException or IOException or UnauthorizedAccessException) { skipped++; }
        }
        return (versions.ToArray(), skipped);
    }

    internal bool Save(string key, CommunityLyrics version)
    {
        byte[] bytes = version.Encode();
        string folder = Folder(key);
        var options = new FileStreamOptions { Mode = FileMode.CreateNew, Access = FileAccess.Write };
        if (OperatingSystem.IsLinux())
        {
            options.UnixCreateMode = UnixFileMode.UserRead | UnixFileMode.UserWrite;
            Directory.CreateDirectory(folder, options.UnixCreateMode.Value | UnixFileMode.UserExecute);
        }
        else Directory.CreateDirectory(folder);
        var path = Path.Combine(folder, Name(bytes));
        if (new FileInfo(path).LinkTarget != null) throw new InvalidDataException("Invalid lyric version location.");
        if (File.Exists(path))
        {
            if (new FileInfo(path).Length != bytes.Length || !File.ReadAllBytes(path).SequenceEqual(bytes))
                throw new InvalidDataException("The existing lyric version is damaged.");
            return false;
        }
        if (Directory.EnumerateFiles(folder, "*.lrc").Take(Limit).Count() == Limit)
            throw new InvalidDataException($"Remove a version first. Each song can hold {Limit} versions.");
        string temp = Path.Combine(folder, Guid.NewGuid().ToString("N"));
        try
        {
            using (var output = new FileStream(temp, options)) output.Write(bytes);
            File.Move(temp, path);
        }
        finally { File.Delete(temp); }
        return true;
    }

    internal void Remove(string key, CommunityLyrics version) =>
        File.Delete(Path.Combine(Folder(key), Name(version.Encode())));
}
