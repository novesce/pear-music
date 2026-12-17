// SPDX-License-Identifier: GPL-3.0-only
using System.Numerics;

namespace PearMusic;

// One producer (the audio callback). A second of onset history would be
// ambiguous at slow tempos. Score eight seconds at 100 Hz instead.
internal sealed class BeatClock
{
    private readonly float[] onsets = new float[800];
    private int cursor, count, frames;
    private float energy, previous;
    public void Push(float power, int rate)
    {
        energy += power;
        if (++frames < rate / 100) return;
        float rms = MathF.Sqrt(energy / frames);
        onsets[cursor] = Math.Max(0, rms - previous);
        cursor = (cursor + 1) % onsets.Length;
        count = Math.Min(count + 1, onsets.Length);
        previous = rms;
        frames = 0;
        energy = 0;
    }

    public void Reset() { count = cursor = frames = 0; energy = previous = 0; }

    // The shortest convincing lag wins over half-tempo aliases. Ignore
    // silence and weak periodicity instead of assigning a tempo to speech.
    public int Period(int rate, int sensitivity = 70)
    {
        if (count < 220) return 0;
        float best = .84f - .006f * sensitivity;
        int winner = 0;
        for (int lag = 33; lag <= 86; lag++)
        {
            float dot = 0, a = 0, b = 0;
            for (int t = 0; t < count - lag; t++)
            {
                int k = cursor + onsets.Length - 1 - t;
                float x = onsets[k % onsets.Length], y = onsets[(k - lag) % onsets.Length];
                dot += x * y;
                a += x * x;
                b += y * y;
            }
            if (Math.Min(a, b) < 1e-6f) continue;
            float score = dot / MathF.Sqrt(a * b);
            if (score <= best) continue;
            best = score + .015f;
            winner = lag;
        }
        return winner * (rate / 100);
    }
}

internal enum MixAction { Direct, Overlap, Echo, Clear }
internal sealed record MixRequest(MixAction Action, int Deck, int Milliseconds, bool Adaptive,
    int Tempo = 70, int Loudness = 60, bool Energy = false);

// Real-time output for two independent local decks or a single authorized
// stream. Only the last two seconds of the private signal are held in RAM.
// All working storage is allocated before PipeWire activates the callback.
internal sealed class AutoMix
{
    internal const int MaxRate = 192000;
    private readonly Vector2[] history = new Vector2[2 * MaxRate];
    private readonly BeatClock beat = new();
    private int rate, cursor, available, active, from, length, elapsed, loop, waiting, silent;
    private Vector2 oldBass, newBass;
    private float coefficient, limiter = 1, release;
    private MixRequest? request;
    private MixAction action;
    private bool adaptive, incoming, boost;
    private float oldEnergy, newEnergy, sensitivity, averaging;
    private Vector2 last, seam;
    internal int LastBeat { get; private set; }
    internal int MixFrames => length;
    internal int ActiveDeck => active;
    internal void Send(MixRequest next) => Interlocked.Exchange(ref request, next);

    private void Reset()
    {
        action = MixAction.Direct;
        available = cursor = silent = length = 0;
        beat.Reset();
        limiter = 1;
        oldBass = newBass = last = default;
        oldEnergy = newEnergy = 0;
    }

    private void Configure(MixRequest next)
    {
        from = active;
        active = next.Deck & 1;
        if (next.Action is MixAction.Direct or MixAction.Clear)
        {
            Reset();
            action = next.Action;
            return;
        }
        adaptive = next.Adaptive;
        boost = next.Energy;
        sensitivity = Math.Clamp(next.Loudness, 0, 100) / 100f;
        newEnergy = 0;
        LastBeat = adaptive && next.Tempo > 0 ? beat.Period(rate, next.Tempo) : 0;
        int max = rate * Math.Clamp(next.Milliseconds, 500, 10000) / 1000;
        length = LastBeat > 0 && LastBeat < max ? max / LastBeat * LastBeat : max;
        elapsed = waiting = 0;
        incoming = false;
        newBass = default;
        action = next.Action;
        if (action == MixAction.Echo)
        {
            // Preserve the phase of the outgoing beat. For quiet or non-
            // rhythmic endings use a short diffuse tail, never a long loop.
            seam = last;
            loop = LastBeat > 0 ? LastBeat : rate / 4;
            if (available < loop || silent > rate / 2) { Reset(); return; }
            if (LastBeat == 0) length = Math.Min(length, rate / 2);
        }
        beat.Reset();
        available = 0;
    }

    private static float Smooth(float t)
    {
        t = Math.Clamp(t, 0, 1);
        return t * t * (3 - 2 * t);
    }

    internal static float Curve(float t, bool bass) => Smooth(bass ? (t - .12f) / .48f : t);

    private Vector2 Blend(Vector2 old, Vector2 next, float t)
    {
        // A single linked low band changes hands before the upper band.
        // No EQ or peak processing touches steady-state playback.
        oldBass += (old - oldBass) * coefficient;
        newEnergy += (next.LengthSquared() - newEnergy) * averaging;
        // Bound short-term power matching and return to unity on both ends.
        // Loud introductions yield first. Never normalize a silent intro.
        float center = 4 * t * (1 - t);
        if (oldEnergy > 1e-7f && newEnergy > 1e-7f)
        {
            float balance = Math.Clamp((oldEnergy - newEnergy) / (oldEnergy + newEnergy), -.5f, .5f);
            next *= 1 + center * balance * sensitivity * .6f;
        }
        newBass += (next - newBass) * coefficient;
        float high = Curve(t, false);
        float low = Curve(t, adaptive);
        Vector2 mix = Vector2.Lerp(oldBass, newBass, low)
                    + (old - oldBass) * MathF.Sqrt(1 - high) + (next - newBass) * MathF.Sqrt(high);
        if (boost) mix *= 1 + .12f * center;
        float peak = MathF.Max(MathF.Abs(mix.X), MathF.Abs(mix.Y));
        limiter = MathF.Min(limiter + release * (1 - limiter), .96f / MathF.Max(.96f, peak));
        return mix * limiter;
    }

    internal void Render(int hz, ReadOnlySpan<float> al, ReadOnlySpan<float> ar, ReadOnlySpan<float> bl,
        ReadOnlySpan<float> br, Span<float> left, Span<float> right)
    {
        if (hz != rate)
        {
            rate = Math.Clamp(hz, 8000, MaxRate);
            coefficient = 1 - MathF.Exp(-MathF.Tau * 170 / rate);
            averaging = 1 - MathF.Exp(-1f / (.125f * rate));
            release = 1 - MathF.Exp(-1f / (.055f * rate));
            Reset();
        }
        if (Interlocked.Exchange(ref request, null) is { } next) Configure(next);
        for (int i = 0; i < left.Length; i++)
        {
            var a = new Vector2(al[i], ar[i]);
            var b = new Vector2(bl[i], br[i]);
            var sample = active == 0 ? a : b;
            if (!float.IsFinite(sample.X) || !float.IsFinite(sample.Y)) sample = default;
            float power = sample.LengthSquared();
            var output = sample;
            if (action is MixAction.Echo or MixAction.Overlap)
            {
                if (!incoming && power > 1e-9f) incoming = true;
                Vector2 old;
                if (action == MixAction.Overlap) old = from == 0 ? a : b;
                else
                {
                    old = history[(cursor - loop + history.Length) % history.Length];
                    // Feedback decays while the subscriber player changes item.
                    int age = waiting + elapsed;
                    int phase = age % loop;
                    if (phase == 0) seam = last;
                    if (phase < rate / 250) old = Vector2.Lerp(seam, old, Smooth(250f * phase / rate));
                    old *= MathF.Max(0, 1 - age / (float)length);
                }
                if (!float.IsFinite(old.X) || !float.IsFinite(old.Y)) old = default;
                // A delayed stream spends its fade budget while waiting.
                // A late first frame must play at unity once the tail expires.
                if (!incoming && ++waiting >= rate / 5 && action == MixAction.Overlap) incoming = true;
                int duration = action == MixAction.Echo ? length - waiting : length;
                output = duration > 0 ? Blend(old, sample, (float)elapsed / duration) : sample;
                history[cursor] = action == MixAction.Echo ? old : sample;
                if (duration <= 0 || incoming && ++elapsed >= duration)
                {
                    action = MixAction.Direct;
                    oldBass = newBass;
                    oldEnergy = newEnergy;
                    available = 0;
                }
            }
            else
            {
                if (limiter < .9999f)
                {
                    limiter += release * (1 - limiter);
                    output *= limiter;
                }
                if (action == MixAction.Clear)
                {
                    left[i] = output.X; right[i] = output.Y;
                    continue;
                }
                history[cursor] = sample;
                oldEnergy += (power - oldEnergy) * averaging;
                available = Math.Min(history.Length, available + 1);
                oldBass += (sample - oldBass) * coefficient;
            }
            last = output;
            cursor = (cursor + 1) % history.Length;
            silent = power > 1e-9f ? 0 : Math.Min(silent + 1, rate);
            beat.Push(power, rate);
            left[i] = output.X;
            right[i] = output.Y;
        }
    }
}
