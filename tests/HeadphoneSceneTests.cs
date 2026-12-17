// SPDX-License-Identifier: GPL-3.0-only
using PearMusic;

internal static class HeadphoneSceneTests
{
    private static void Check(bool ok, string detail)
    {
        if (!ok) throw new Exception("Headphone playback check failed: " + detail);
    }

    internal static void Run()
    {
        CheckBypass();
        CheckResponse();
        CheckPeaks();
        CheckContinuity();
        CheckInterruptedFade();
        CheckAllocations();
    }

    private static void CheckBypass()
    {
        var scene = new HeadphoneScene();
        float[] source = [0, -.1f, .2f, .8f, 1, -1];
        var left = source.ToArray();
        var right = new float[source.Length];
        scene.Process(left, right, 48000, false);
        Check(left.SequenceEqual(source) && right.All(x => x == 0), "off must be bit-exact");

        scene.Process(left, right, 48000, true);
        source.CopyTo(left, 0);
        Array.Clear(right);
        scene.Process(left, right, 32000, true);
        Check(left.SequenceEqual(source) && right.All(x => x == 0), "unsupported rate");
        var mono = Enumerable.Range(0, 4096).Select(i => MathF.Sin(i * .27f)).ToArray();
        left = mono.ToArray();
        right = mono.ToArray();
        scene.Process(left, right, 48000, true);
        Check(left.SequenceEqual(mono) && right.SequenceEqual(mono), "rate change must clear old taps and preserve mono");
    }

    private static void CheckResponse()
    {
        var scene = new HeadphoneScene();
        foreach (int rate in new[] { 44100, 48000, 88200, 96000, 176400, 192000 })
        {
            double Residual(int hz)
            {
                int n = rate / 10;
                var signal = Enumerable.Range(0, n).Select(i => .5f * (float)Math.Sin(Math.Tau * i * hz / rate)).ToArray();
                var left = signal.ToArray();
                var right = signal.Select(v => -v).ToArray();
                scene.Process(left, right, rate, true);
                double error = 0, power = 0;
                // Ignore initial fade and FIR startup, then measure full cycles.
                for (int i = n / 2; i < n; i++)
                {
                    Check(left[i] == -right[i], "left/right symmetry");
                    error += Math.Pow(left[i] - signal[i], 2);
                    power += signal[i] * signal[i];
                }
                return Math.Sqrt(error / power);
            }
            Check(Residual(40) < .001 && Residual(80) < .001, "deep bass changed");
            Check(Residual(2000) is > .09 and < .12, "side response or time scale");
        }
    }

    private static void CheckPeaks()
    {
        var scene = new HeadphoneScene();
        var random = new Random(29);
        var a = Enumerable.Range(0, 12000).Select(_ => 2 * random.NextSingle() - 1).ToArray();
        var b = Enumerable.Range(0, a.Length).Select(_ => 2 * random.NextSingle() - 1).ToArray();
        for (int i = 0; i < a.Length; i += 3) { a[i] = 1; b[i] = -1; }
        var left = a.ToArray();
        var right = b.ToArray();
        scene.Process(left, right, 48000, true);
        for (int i = 0; i < left.Length; i++)
        {
            Check(Math.Abs(left[i]) <= 1 && Math.Abs(right[i]) <= 1, "overload");
            Check(Math.Abs((left[i] + right[i]) - (a[i] + b[i])) <= 2e-7f, "changed mono sum");
        }
        left[0] = float.NaN;
        right[1] = float.PositiveInfinity;
        scene.Process(left, right, 48000, true);
        Check(left.All(float.IsFinite) && right.All(float.IsFinite), "non-finite history");
        Array.Fill(left, .21f);
        Array.Fill(right, .21f);
        scene.Process(left, right, 48000, true);
        Check(left.Skip(256).All(x => x == .21f) && right.Skip(256).All(x => x == .21f), "gain recovery after peaks");
    }

    private static void CheckContinuity()
    {
        var scene = new HeadphoneScene();
        var split = new HeadphoneScene();
        var dry = Enumerable.Range(0, 4096).Select(i => .5f * MathF.Sin(MathF.Tau * i / 24)).ToArray();
        foreach (bool enabled in new[] { true, false, true })
        {
            var left = dry.ToArray();
            var right = new float[left.Length];
            var a = dry.ToArray();
            var b = new float[a.Length];
            scene.Process(left, right, 48000, enabled);
            for (int start = 0; start < a.Length; start += 73)
            {
                int size = Math.Min(73, a.Length - start);
                split.Process(a.AsSpan(start, size), b.AsSpan(start, size), 48000, enabled);
            }
            Check(left.SequenceEqual(a) && right.SequenceEqual(b), "callback size changed the result");
            if (enabled)
            {
                Check(right.Take(80).All(x => Math.Abs(x) < .002f), "abrupt switch on");
                Check(right.Skip(960).Any(x => Math.Abs(x) > .02f), "missing crossfeed");
            }
            else
            {
                Check(right.Take(100).Any(x => Math.Abs(x) > .01f), "abrupt switch off");
                Check(right.Skip(960).All(x => x == 0) && left.Skip(960).SequenceEqual(dry.Skip(960)), "fade did not reach bypass");
            }
        }
    }

    private static void CheckInterruptedFade()
    {
        // A repeated click during either 20 ms fade should reverse from
        // its current level, even when the callback boundary moves.
        var reference = new HeadphoneScene();
        var scene = new HeadphoneScene();
        var left = new float[256];
        var right = new float[left.Length];
        var steady = new float[left.Length];
        var response = new float[left.Length];
        int samples = 0, phase = 0;
        foreach (bool enabled in new[] { true, true, true, true, false, false, true, false, false, false, false, false })
        {
            for (int i = 0; i < left.Length; i++)
            {
                left[i] = steady[i] = .4f * MathF.Sin(MathF.Tau * samples++ / 24);
                right[i] = response[i] = 0;
            }
            reference.Process(steady, response, 48000, true);
            scene.Process(left, right, 48000, enabled);
            for (int i = 0; i < right.Length; i++)
            {
                phase = Math.Clamp(phase + (enabled ? 1 : -1), 0, 960);
                if (samples <= 1024) continue;
                float t = phase / 960f;
                Check(Math.Abs(right[i] - response[i] * t * t * (3 - 2 * t)) < 1e-6f,
                    "toggle interrupted a fade");
            }
        }
        Array.Clear(left);
        Array.Clear(right);
        scene.Process(left, right, 48000, true);
        Check(left.All(x => x == 0) && right.All(x => x == 0), "stale history after bypass");
    }

    private static void CheckAllocations()
    {
        var scene = new HeadphoneScene();
        var left = new float[257];
        var right = new float[257];
        scene.Process(left, right, 48000, true);
        long before = GC.GetAllocatedBytesForCurrentThread();
        for (int i = 0; i < 80; i++)
        {
            left[0] = .2f;
            scene.Process(left, right, i < 40 ? 48000 : 44100, i % 10 < 5);
        }
        Check(GC.GetAllocatedBytesForCurrentThread() == before, "audio callback allocated managed memory");
    }
}
