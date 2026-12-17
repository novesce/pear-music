// SPDX-License-Identifier: GPL-3.0-only
using PearMusic;
using System.Text.Json.Nodes;

internal static class AutoMixTests
{
    private static void Check(bool ok, string message)
    {
        if (!ok) throw new Exception("Auto Mix · " + message);
    }

    // Map public Cider API shapes into the very same draft and decision
    // functions used by Pear. No Cider process or account required.
    internal static void Run()
    {
        var original = new MixSettings();
        var blend = original.Import("""
            {"data":{"enabled":true,"durationSec":8,"tempoSensitivity":0.6,"loudnessSensitivity":0.75,
            "skipEnabled":false,"exclusions":{"albums":true,"playlists":true}}}
            """);
        var auto = blend.Import("""
            {"enabled":true,"energyBoost":true,"normalizeDurationMs":5500,
             "exclusions":{"albums":false,"liveAlbums":true,"djMixes":true}}
            """);
        Check(!original.Enabled && !blend.Adaptive && blend.Seconds == 8 && blend.Tempo == 60 &&
            blend.Loudness == 75 && !blend.Skips && !blend.Playlists, "crossfade translation");
        Check(auto.Enabled && auto.Adaptive && auto.Seconds == 6 && auto.Energy && auto.Albums &&
            !auto.Live && !auto.Dj && !auto.Playlists, "partial AutoMix translation");
        var prefs = new JsonObject();
        auto.Save(prefs);
        Check(auto == MixSettings.From(JsonNode.Parse(prefs.ToJsonString())!.AsObject()), "round trip");
        Check(!auto.Allows(false, false, "", "") && !auto.Allows(true, true, "", "") &&
            !auto.Allows(true, false, "Title (Live)", "Other") && !auto.Allows(true, false, "Track", "DJ Mix") &&
            !blend.Allows(true, false, "Album", "Album") && auto.Allows(true, false, "Album", "Album"),
            "manual skip, playlist, album and live exclusions");
        foreach (string bad in new[] { "null", "{", "[]", "{}", new string(' ', 8193), """{"energyBoost":0}""",
            """{"data":{"tempoSensitivity":2}}""", """{"enabled":true,"binaural":true}""" })
        {
            try { original.Import(bad); throw new Exception("Accepted unrelated or invalid settings."); }
            catch (InvalidDataException) { }
        }
        Check(MixPlan.Window(6, 180, 178, 2) == 1000 && MixPlan.Window(10, 6, 2, 1) == 2000 &&
            !MixPlan.Due(6, 120, 60, 1) && MixPlan.Due(6, 120, 116, 1) && !MixPlan.Due(1, 0, 0, 1),
            "bounded cue time");
        foreach (var row in new (bool eligible, string id, string kind, int repeat, bool on, MixAction result)[]
        {
            (true, "2", "song", 0, true, MixAction.Echo), (false, "2", "song", 0, true, MixAction.Direct),
            (true, "1", "song", 0, true, MixAction.Direct), (true, "3", "music-video", 0, true, MixAction.Direct),
            (true, "2", "song", 2, true, MixAction.Direct), (true, "2", "song", 0, false, MixAction.Direct)
        })
            Check(MixPlan.Stream(row.eligible, "1", row.id, row.kind, row.repeat, row.on) == row.result, "stream cue");
        foreach (int rate in new[] { 44100, 48000, 96000 }) Render(rate);
        Console.WriteLine("Auto Mix settings, beat timing, spectral handoff, peak and cancellation checks passed.");
    }

    private static void Render(int rate)
    {
        var mixer = new AutoMix();
        float[] a = new float[4 * rate], b = new float[a.Length], output = new float[a.Length], right = new float[a.Length];
        void Process()
        {
            for (int i = 0; i < a.Length; i += 512)
            {
                int n = Math.Min(512, a.Length - i);
                mixer.Render(rate, a.AsSpan(i, n), a.AsSpan(i, n), b.AsSpan(i, n), b.AsSpan(i, n),
                    output.AsSpan(i, n), right.AsSpan(i, n));
            }
        }
        for (int i = 0; i < a.Length; i++)
        {
            float pulse = i % (rate / 2) < rate / 20 ? .5f : .05f;
            a[i] = pulse * MathF.Sin(MathF.Tau * 100 * i / rate);
            b[i] = .9f * MathF.Sin(MathF.Tau * 1300 * i / rate);
        }
        Process();
        Check(a.SequenceEqual(output), "dry passthrough");
        mixer.Send(new(MixAction.Overlap, 1, 2350, true, Energy: true));
        Process();
        Check(mixer.LastBeat == rate / 2 && mixer.MixFrames == 2 * rate, "120 BPM whole beats");
        Check(output.All(x => float.IsFinite(x) && Math.Abs(x) <= .961) && output.SequenceEqual(right),
            "stereo coherence and peaks");
        Check(output.AsSpan(3 * rate).SequenceEqual(b.AsSpan(3 * rate)), "destination at unity");
        Check(AutoMix.Curve(.5f, true) > AutoMix.Curve(.5f, false), "bass changes first");
        mixer.Send(new(MixAction.Direct, 0, 0, false));
        Process();
        mixer.Send(new(MixAction.Echo, 0, 2000, true));
        Array.Clear(a);
        mixer.Render(rate, a.AsSpan(0, 2048), a.AsSpan(0, 2048), b, b, output.AsSpan(0, 2048), right.AsSpan(0, 2048));
        Check(output.Take(2048).Any(x => Math.Abs(x) > .02), "short network gap covered");
        mixer.Send(new(MixAction.Direct, 0, 0, false));
        Process();
        Check(output.All(x => x == 0), "cancel cuts echo");
        mixer.Send(new(MixAction.Echo, 0, 2000, true));
        Process();
        Check(output.All(x => x == 0), "no stale beat after silence");
        Array.Fill(a, .18f);
        Process();
        mixer.Send(new(MixAction.Echo, 0, 1000, false));
        Array.Clear(a, 0, rate);
        Process();
        Check(output.AsSpan(rate).SequenceEqual(a.AsSpan(rate)), "late stream resumes at unity");
        Array.Fill(a, .93f); Array.Fill(b, .93f);
        Process();
        mixer.Send(new(MixAction.Overlap, 1, 1000, false, Energy: true));
        long start = GC.GetAllocatedBytesForCurrentThread();
        Process();
        long allocated = GC.GetAllocatedBytesForCurrentThread() - start;
        Check(allocated == 0, "allocated during DSP " + allocated);
        Check(output.All(x => x is >= .89f and <= .961f), "correlated overlap bounded");
    }
}
