// SPDX-License-Identifier: GPL-3.0-only
using System.Text;

namespace PearMusic;

// One editable row per cue. Companion text, such as a translation or
// pronunciation, becomes another standard LRC line with the same timestamp.
internal static class LyricDraft
{
    internal const string Divider = " | ";
    private const int MaxTime = 10_000 * 60_000 - 1;

    internal static string Clock(int ms) =>
        FormattableString.Invariant($"{ms / 60000:00}:{ms / 1000 % 60:00}.{ms % 1000:000}");

    private static string Prefix(int ms) => $"[{Clock(ms)}] ";

    // Spread missing cues between the user's taps, using song boundaries
    // only for an untimed intro or tail. Never move an existing timestamp.
    internal static string FillTimes(string text, double duration)
    {
        CheckSize(text);
        var rows = text.ReplaceLineEndings("\n").Split('\n');
        var pending = new List<int>();
        int? anchor = null;
        bool changed = false;
        void Fill(int end)
        {
            if (pending.Count == 0) return;
            int start = anchor ?? 0;
            int intervals = pending.Count + (anchor.HasValue ? 1 : 0);
            if (end - start < intervals)
                throw new InvalidDataException("Leave more time between the surrounding cues.");
            for (int n = 0; n < pending.Count; n++)
            {
                int index = pending[n];
                int ms = start + (int)((long)(end - start) * (n + (anchor.HasValue ? 1 : 0)) / intervals);
                rows[index] = Prefix(ms) + rows[index].Trim();
            }
            pending.Clear();
            changed = true;
        }
        for (int i = 0; i < rows.Length; i++)
        {
            string line = rows[i].Trim();
            if (line == "") continue;
            if (LyricLine.Stamp.Match(line) is { Success: true } stamp)
            {
                int time = LyricLine.Time(stamp);
                Fill(time);
                anchor = time;
            }
            else if (line.StartsWith('[') && line.Length > 1 && char.IsAsciiDigit(line[1]))
                throw new InvalidDataException($"Check the timestamp on line {i + 1}.");
            else pending.Add(i);
        }
        if (pending.Count > 0)
        {
            if (!double.IsFinite(duration) || duration <= 0 || duration * 1000 > MaxTime)
                throw new InvalidDataException("Set the last cue or wait for the song length.");
            Fill((int)Math.Round(duration * 1000));
        }
        if (!changed) throw new InvalidDataException("Add at least one line without a time first.");
        string result = string.Join('\n', rows);
        _ = Encode(result);
        return result;
    }

    internal static string FromLines(LyricLine[] lines) =>
        string.Join('\n', lines.Select(l => Prefix(l.Milliseconds) + l.Text.Replace(LyricLine.Separator, Divider)));

    internal static string ReadPlain(Stream input)
    {
        var text = LyricStore.ReadText(input).TrimStart('\uFEFF').ReplaceLineEndings("\n");
        if (string.IsNullOrWhiteSpace(text) || text.Any(c => c != '\n' && char.IsControl(c)))
            throw new InvalidDataException("Choose a UTF-8 text file with one lyric per line.");
        return text;
    }

    // Retain untouched line endings so editor caret positions remain correct
    // for both Linux input and text pasted with CRLF from another system.
    internal static (string Text, int Caret) Tap(string text, int caret, double seconds)
    {
        if (!double.IsFinite(seconds) || seconds < 0 || seconds * 1000 > MaxTime)
            throw new InvalidDataException("Wait for playback to start.");
        int start = text.AsSpan(0, Math.Clamp(caret, 0, text.Length)).LastIndexOf('\n') + 1;
        while (start < text.Length)
        {
            int end = text.IndexOf('\n', start);
            if (end < 0) end = text.Length;
            string line = text[start..end].Trim();
            if (line.Length == 0) { start = end + 1; continue; }
            var stamp = LyricLine.Stamp.Match(line);
            string replacement = Prefix((int)Math.Round(seconds * 1000)) + line[stamp.Length..].TrimStart() + "\n";
            string updated = text[..start] + replacement + (end == text.Length ? "" : text[(end + 1)..]);
            CheckSize(updated);
            return (updated, start + replacement.Length);
        }
        throw new InvalidDataException("No more lines. Click a line to retime it or add more lyrics.");
    }

    // Editing is strict. The import reader tolerates metadata, but a save
    // must never silently discard mistyped lines or reorder the user's text.
    internal static byte[] Encode(string text, int shift = 0)
    {
        CheckSize(text);
        int previous = -1, number = 0;
        var lrc = new StringBuilder();
        using var reader = new StringReader(text.TrimStart('\uFEFF'));
        while (reader.ReadLine() is { } raw)
        {
            number++;
            var line = raw.Trim();
            if (line == "") continue;
            var stamp = LyricLine.Stamp.Match(line);
            if (!stamp.Success) throw new InvalidDataException($"Line {number} needs a time. Place the cursor there and press F8.");
            long time = LyricLine.Time(stamp) + (long)shift;
            if (time is < 0 or > MaxTime)
                throw new InvalidDataException($"Line {number} would fall outside the timeline. Use a smaller shift.");
            if (time < previous)
                throw new InvalidDataException($"Line {number} starts before the previous line. Check its time.");
            previous = (int)time;
            foreach (var part in line[stamp.Length..].Trim().Split(Divider))
            {
                var words = part.Trim();
                if (LyricLine.Stamp.IsMatch(words))
                    throw new InvalidDataException($"Line {number} has a second time. Put each cue on its own line.");
                if (words.Any(char.IsControl) || words.Length > 1024)
                    throw new InvalidDataException($"Check line {number} for control characters or more than 1024 characters.");
                lrc.Append('[').Append(Clock(previous)).Append(']').Append(words).Append('\n');
            }
        }
        string output = lrc.ToString();
        if (output.Length == 0) throw new InvalidDataException("Add some lyrics and set their times first.");
        CheckSize(output);
        _ = LyricLine.Parse(output);
        return Encoding.UTF8.GetBytes(output);
    }

    private static void CheckSize(string text)
    {
        if (Encoding.UTF8.GetByteCount(text) > LyricStore.MaxBytes)
            throw new InvalidDataException("Lyrics must fit in 256 KiB.");
    }
}
