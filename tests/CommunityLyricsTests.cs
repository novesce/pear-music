// SPDX-License-Identifier: GPL-3.0-only
using System.Text;
using PearMusic;

internal static class CommunityLyricsTests
{
    private static void Check(bool ok, string detail)
    {
        if (!ok) throw new Exception("Community lyric check failed: " + detail);
    }

    private static void Reject(Action action, string detail)
    {
        try { action(); }
        catch (InvalidDataException) { return; }
        throw new Exception("Community lyrics accepted " + detail);
    }

    internal static void Run()
    {
        const string original = "[00:01] 月\n[00:02]\n[00:04] 星";
        const string retimed = "[00:00] 月\n[00:03]\n[00:07] 星";
        const string edited = "[00:01] 月\n[00:02]\n[00:05] 太陽";
        var version = CommunityLyrics.Create(ContributionKind.Version, "  Ari ", "ja", "First draft", original, "");
        var suggestion = CommunityLyrics.Create(ContributionKind.Suggestion, "Lee", "ja", "Second line", edited, original);
        var translation = CommunityLyrics.Create(ContributionKind.Translation, "Dee", "English", "", original, "", ["Moon", "Star"]);
        var pronunciation = CommunityLyrics.Create(ContributionKind.Pronunciation, "Ari", "ja-Latn", "", original, "", ["tsuki", ""]);
        foreach (var item in new[] { version, suggestion, translation, pronunciation })
        {
            byte[] bytes = item.Encode();
            var copy = CommunityLyrics.Read(new MemoryStream(bytes));
            var old = Encoding.UTF8.GetString(bytes).Replace("[pear-", "[girlie-");
            Check(CommunityLyrics.Read(new MemoryStream(Encoding.UTF8.GetBytes(old))).Encode().SequenceEqual(bytes),
                $"preserve Girlie lyric metadata for {item.Kind}");
            Check(copy.Encode().SequenceEqual(bytes), $"round trip for {item.Kind}");
            Check(LyricLine.Parse(Encoding.UTF8.GetString(bytes)).SequenceEqual(item.Lines), $"standard LRC for {item.Kind}");
        }
        Check(version.Apply("") == "[00:01.000] 月\n[00:02.000] \n[00:04.000] 星" && version.Credit == "Ari",
            "full version from an empty draft");
        Check(version.CopyTimes("moon | lune\nstar") == "[00:01.000] moon | lune\n[00:02.000] \n[00:04.000] star",
            "copy times to plain words with companions and add instrumental breaks");
        Check(version.CopyTimes(retimed) == version.Apply(""), "retime an aligned draft");
        Reject(() => version.CopyTimes("one"), "too few words for copied timings");
        Reject(() => version.CopyTimes("one\ntwo\nthree"), "too many words for copied timings");
        Reject(() => version.CopyTimes("[00:01]\none\ntwo"), "mismatched instrumental breaks");
        Reject(() => suggestion.CopyTimes(retimed), "timing transfer from a stale suggestion");
        Check(CommunityLyrics.Cues(suggestion.Apply(version.Apply(""))).SequenceEqual(CommunityLyrics.Cues(edited)),
            "suggestion accepts equivalent time formats");
        Reject(() => suggestion.Apply(retimed), "stale timing edit");
        Reject(() => suggestion.Apply(edited), "stale word edit");
        Reject(() => suggestion.Apply(""), "missing original");
        Reject(() => CommunityLyrics.Create(ContributionKind.Suggestion, "", "", "", original, ""), "suggestion without a saved copy");
        Reject(() => CommunityLyrics.Create(ContributionKind.Suggestion, "", "", "", original, original), "empty suggestion");
        string merged = pronunciation.Apply(translation.Apply(retimed));
        Check(merged == "[00:00.000] 月 | Moon | tsuki\n[00:03.000] \n[00:07.000] 星 | Star",
            "layers follow retiming, preserve instrumental gaps and allow partial work");
        Check(translation.Apply(merged) == merged, "applying the same translation twice");
        Reject(() => pronunciation.Apply(edited), "layer for a different lead");
        Reject(() => CommunityLyrics.Create(ContributionKind.Translation, "", "", "", original, "", ["a", "b"]), "missing language");
        Reject(() => CommunityLyrics.Create(ContributionKind.Translation, "", "en", "", original, "", ["one"]), "missing cue");
        Reject(() => CommunityLyrics.Create(ContributionKind.Translation, "", "en", "", original, "", ["", ""]), "empty layer");
        Reject(() => CommunityLyrics.Create(ContributionKind.Pronunciation, "", "ja", "", original, "", ["a | b", ""]), "nested layer");
        Reject(() => (translation with { Lines = [translation.Lines[0]] }).Apply(original), "malformed layer length");
        Reject(() => (version with { Credit = "somebody]\n[offset:20" }).Encode(), "metadata injection");
        Reject(() => (version with { Note = new string('a', 161) }).Encode(), "excessive note");
        static CommunityLyrics Read(string lrc) => CommunityLyrics.Read(new MemoryStream(Encoding.UTF8.GetBytes(lrc)));
        var imported = Read("\uFEFF[ar:Artist]\r\n[ti:private]\r\n[by:Sam]\r\n[offset:100]\r\n[00:01][00:02]Hello");
        Check(imported.Credit == "Sam" && imported.Lines.SequenceEqual([new(900, "Hello"), new(1900, "Hello")]) &&
            !Encoding.UTF8.GetString(imported.Encode()).Contains("private"), "third-party LRC normalization");
        foreach (string bad in new[] { "[by:test]\n[BY:other]", "[pear-kind:Suggestion]", "[pear-kind:Unknown]",
            "[pear-kind:4]", "[pear-base:broken]", "text", "[00:77]bad timestamp" })
            Reject(() => Read(bad + "\n[00:00]words"), "invalid metadata or cue " + bad);
        Reject(() => CommunityLyrics.Read(new MemoryStream([0xff])), "malformed UTF-8");
        Reject(() => CommunityLyrics.Read(new MemoryStream(new byte[LyricStore.MaxBytes + 1])), "large file");
        CheckStore(version, translation);
        CheckTimes();
    }

    private static void CheckTimes()
    {
        Check(LyricDraft.FillTimes("intro\r\n[00:02] one\r\n\r\nsecond\n[00:06] third\ntail", 10) ==
            "[00:00.000] intro\n[00:02] one\n\n[00:04.000] second\n[00:06] third\n[00:08.000] tail",
            "estimate only missing times and respect manual anchors");
        Check(LyricDraft.FillTimes("a\nb\nc", 6) == "[00:00.000] a\n[00:02.000] b\n[00:04.000] c",
            "estimate using whole duration");
        Check(LyricDraft.FillTimes("[00:10] a\nb\n[00:20] c", double.NaN).Contains("[00:15.000] b"),
            "anchored gaps work without duration");
        Reject(() => LyricDraft.FillTimes("a\nb", double.NaN), "missing duration");
        Reject(() => LyricDraft.FillTimes("a\n[00:00]b", 10), "overlapping intro");
        Reject(() => LyricDraft.FillTimes("[00:02]a\nb\n[00:01]c", 10), "out-of-order anchors");
        Reject(() => LyricDraft.FillTimes("[00:75]a\nb", 10), "malformed anchor");
        Reject(() => LyricDraft.FillTimes("[00:01]a", 10), "no missing timestamps");
    }

    private static void CheckStore(CommunityLyrics first, CommunityLyrics second)
    {
        var root = Directory.CreateTempSubdirectory("pear-community-");
        const string key = "source/https://example.invalid/track?token=private";
        try
        {
            var store = new CommunityStore(root.FullName);
            Check(store.Load(key).Versions.Length == 0 && !root.EnumerateDirectories().Any(), "read has no side effects");
            Check(store.Save(key, first) && !store.Save(key, first), "duplicate detection");
            Check(store.Save(key, second) && store.Load(key).Versions.Length == 2, "independent versions");
            Check(store.Load("other").Versions.Length == 0, "isolation between songs");
            string folder = root.EnumerateDirectories().Single().FullName;
            Check(!folder.Contains("private") && Directory.EnumerateFiles(folder).All(path =>
                !path.Contains("private") && !File.ReadAllText(path).Contains("private")), "private source key");
            store.Remove(key, first);
            var remaining = store.Load(key).Versions.Single();
            Check(remaining.Encode().SequenceEqual(second.Encode()), "remove only selected version");
            File.WriteAllText(Path.Combine(folder, "invalid.lrc"), "[00:00]damaged");
            var result = store.Load(key);
            Check(result.Skipped == 1 && result.Versions.Length == 1, "isolate corrupt snapshots");
            Reject(() => store.Save("", first), "empty song key");
            if (OperatingSystem.IsLinux())
            {
                var link = Path.Combine(root.FullName, LyricStore.Fingerprint("linked"));
                Directory.CreateSymbolicLink(link, folder);
                Reject(() => store.Save("linked", first), "linked directory");
                Reject(() => store.Remove("linked", second), "linked removal");
                Directory.Delete(link);
                Check((File.GetUnixFileMode(folder) & (UnixFileMode.OtherRead | UnixFileMode.GroupRead)) == 0,
                    "version folder permissions");
            }
            for (int i = 2; i < CommunityStore.Limit; i++) store.Save(key, first with { Note = i.ToString() });
            Reject(() => store.Save(key, first), "more than the song limit");
            Check(!store.Save(key, second), "duplicate does not need a spare slot");
        }
        finally { root.Delete(true); }
    }
}
