// SPDX-License-Identifier: GPL-3.0-only
using System.Text;
using PearMusic;

internal static class LyricDraftTests
{
    internal static void Run()
    {
        static void Check(bool ok, string detail)
        {
            if (!ok) throw new Exception("Lyric editor check failed: " + detail);
        }
        static void Reject(Action action, string detail)
        {
            try { action(); }
            catch (InvalidDataException) { return; }
            throw new Exception("Lyric editor should reject " + detail);
        }
        using var input = new MemoryStream(Encoding.UTF8.GetBytes("\uFEFF月 | tsuki | moon\r\n\r\n星"));
        string text = LyricDraft.ReadPlain(input);
        Check(text == "月 | tsuki | moon\n\n星", "UTF-8 BOM and line endings");
        var first = LyricDraft.Tap(text, 0, 1.253);
        Check(first.Text.StartsWith("[00:01.253] 月 | tsuki | moon\n", StringComparison.Ordinal), "first cue");
        Reject(() => LyricDraft.Encode(first.Text), "incomplete timing");
        var last = LyricDraft.Tap(first.Text, first.Caret, 62.09);
        Check(last.Text.EndsWith("\n\n[01:02.090] 星\n", StringComparison.Ordinal) &&
            last.Caret == last.Text.Length, "advance over blank lines, stop after last cue");
        Reject(() => LyricDraft.Tap(last.Text, last.Caret, 66), "restamping last cue by mistake");
        var retimed = LyricDraft.Tap(last.Text, 3, 0.504);
        Check(retimed.Text.StartsWith("[00:00.504] 月", StringComparison.Ordinal), "replace time at caret");
        var crlf = LyricDraft.Tap("one\r\ntwo\r\nthree", 6, 7);
        Check(crlf.Text[crlf.Caret..] == "three" && crlf.Text.StartsWith("one\r\n[00:07.000] two", StringComparison.Ordinal),
            "CRLF caret accounting");

        var export = Encoding.UTF8.GetString(LyricDraft.Encode(retimed.Text, shift: -500));
        Check(export == "[00:00.004]月\n[00:00.004]tsuki\n[00:00.004]moon\n[01:01.590]星\n",
            "earlier shift, translation and pronunciation produce conventional LRC");
        var original = LyricLine.Parse(export);
        var roundTrip = LyricLine.Parse(Encoding.UTF8.GetString(LyricDraft.Encode(LyricDraft.FromLines(original))));
        Check(roundTrip.SequenceEqual(original), "simultaneous lines survive editing");
        var withBreak = LyricLine.Parse("[00:02]Word\n[00:03]\n[00:10.20]Next\n[offset:100]");
        var delayed = LyricLine.Parse(Encoding.UTF8.GetString(LyricDraft.Encode(LyricDraft.FromLines(withBreak), 100)));
        Check(delayed.SequenceEqual([new(2000, "Word"), new(3000, ""), new(10200, "Next")]),
            "delayed cues include instrumental and account for prior offset once");
        Reject(() => LyricDraft.Encode("[00:01]first\n[00:00]second"), "out-of-order timestamps");
        Reject(() => LyricDraft.Encode("[00:70]bad"), "malformed timestamp");
        Reject(() => LyricDraft.Encode("[00:01][00:20]two"), "second timestamp in edited row");
        Reject(() => LyricDraft.Encode("[00:00]time", -1), "negative timestamp");
        Reject(() => LyricDraft.Encode("[00:01]time", int.MaxValue), "overflow");
        Reject(() => LyricDraft.Encode("[00:00]"), "empty lyrics");
        Reject(() => LyricDraft.Encode("[00:00]" + new string('x', 1025)), "excessive line length");
        Reject(() => LyricDraft.Tap("Words", 0, double.NaN), "invalid playback time");
        Reject(() => LyricDraft.ReadPlain(new MemoryStream([0xff])), "invalid UTF-8 text");
        Reject(() => LyricDraft.ReadPlain(new MemoryStream([65, 0, 66])), "binary input");
        Reject(() => LyricDraft.ReadPlain(new MemoryStream(new byte[LyricStore.MaxBytes + 1])), "oversize text file");
    }
}
