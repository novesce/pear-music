// SPDX-License-Identifier: GPL-3.0-only
using System.Numerics;
using static System.Buffers.Binary.BinaryPrimitives;

namespace PearMusic;

// Stereo headphones only. The difference signal excites a mirrored pair
// of virtual side speakers. The direct signal keeps its original timing.
internal sealed class HeadphoneScene
{
    private const int Native = 48000, Taps = 256, MaxTaps = 4 * Taps;
    private readonly float[][] filters;
    private readonly float[] history = new float[2 * MaxTaps];
    private int cursor, fade, lastRate;

    // Build every supported response before activating the audio callback.
    internal HeadphoneScene()
    {
        using var stream = typeof(HeadphoneScene).Assembly.GetManifestResourceStream("PearMusic.Kemar")
            ?? throw new InvalidDataException("Missing headphone responses.");
        var bank = new byte[11 * Taps * 2 * sizeof(float)];
        stream.ReadExactly(bank);
        float Ear(int speaker, int frame, int ear) =>
            ReadSingleLittleEndian(bank.AsSpan(((speaker * Taps + frame) * 2 + ear) * sizeof(float)));

        // KEMAR 7.1.4 order without LFE: FL FR C BL BR SL SR TFL TFR TBL TBR.
        // Average near-minus-far across the two measured directions. Apply
        // two 250 Hz high-pass stages to the impulse, keeping deep bass dry.
        var response = new double[Taps];
        double low1 = 0, low2 = 0, a = 1 - Math.Exp(-Math.Tau * 250 / Native);
        for (int i = 0; i < Taps; i++)
        {
            double side = .5 * (Ear(5, i, 0) - Ear(5, i, 1) + Ear(6, i, 1) - Ear(6, i, 0));
            low1 += a * (side - low1);
            low2 += a * (side - low1 - low2);
            double taper = i < Taps - 32 ? 1 : .5 + .5 * Math.Cos(Math.PI * (i - Taps + 32) / 31);
            response[i] = (side - low1 - low2) * taper;
        }
        filters = [Design(response, 44100), Design(response, 48000), Design(response, 88200),
            Design(response, 96000), Design(response, 176400), Design(response, 192000)];
    }

    private static double Sinc(double x) => x == 0 ? 1 : Math.Sin(Math.PI * x) / (Math.PI * x);

    // Windowed sinc interpolation preserves interaural delays in seconds.
    // Pad with silence so every dot product is a whole number of vectors.
    private static float[] Design(double[] source, int rate)
    {
        double step = (double)Native / rate, cutoff = Math.Min(1, 1 / step);
        int count = (int)Math.Ceiling(Taps / step), width = Vector<float>.Count;
        var taps = new float[(count + width - 1) / width * width];
        double sum = 0;
        for (int i = 0; i < count; i++)
        {
            double x = i * step;
            int first = (int)x - 7;
            double sample = 0;
            for (int j = Math.Max(0, first); j < Math.Min(Taps, first + 16); j++)
                sample += source[j] * Sinc((x - j) * cutoff) * Sinc((x - j) / 8);
            sum += taps[i] = (float)sample;
        }
        // Remove any residual DC and bound the correction for any bounded
        // input by limiting the sum of absolute tap weights.
        double norm = 0;
        for (int i = 0; i < count; i++)
        {
            taps[i] -= (float)(sum / count);
            norm += Math.Abs(taps[i]);
        }
        if (!(norm > 0) || !double.IsFinite(norm)) throw new InvalidDataException("Invalid headphone responses.");
        for (int i = 0; i < count; i++) taps[i] *= (float)(.31 / norm);
        return taps;
    }

    private float Convolve(float[] taps, float side)
    {
        // Mirrored history keeps the entire FIR window contiguous.
        if (--cursor < 0) cursor = taps.Length - 1;
        history[cursor] = history[cursor + taps.Length] = side;
        if (!Vector.IsHardwareAccelerated)
        {
            float scalar = 0;
            for (int j = 0; j < taps.Length; j++) scalar += taps[j] * history[cursor + j];
            return scalar;
        }
        var sum = Vector<float>.Zero;
        for (int j = 0; j < taps.Length; j += Vector<float>.Count)
            sum += new Vector<float>(taps, j) * new Vector<float>(history, cursor + j);
        return Vector.Sum(sum);
    }

    internal void Process(Span<float> left, Span<float> right, int rate, bool enabled)
    {
        if (rate != lastRate)
        {
            lastRate = rate;
            if (fade != 0) Array.Clear(history);
            cursor = fade = 0;
        }
        if (!enabled && fade == 0) return;
        int index = rate switch { 44100 => 0, 48000 => 1, 88200 => 2, 96000 => 3, 176400 => 4, 192000 => 5, _ => -1 };
        if (index < 0) return;
        var taps = filters[index];
        int ramp = rate / 50;
        for (int i = 0, n = Math.Min(left.Length, right.Length); i < n; i++)
        {
            if (enabled) fade = Math.Min(ramp, fade + 1);
            else if (--fade == 0)
            {
                Array.Clear(history);
                cursor = 0;
                return;
            }

            float l = float.IsFinite(left[i]) ? left[i] : 0;
            float r = float.IsFinite(right[i]) ? right[i] : 0;
            float peak = Math.Max(Math.Abs(l), Math.Abs(r));
            if (peak > 1) { l /= peak; r /= peak; }
            float t = (float)fade / ramp;
            float change = Convolve(taps, .5f * (l - r)) * (t * t * (3 - 2 * t));

            // Only soften the added response near full scale. This smooth
            // knee has no gain history, so a transient cannot duck the music.
            float room = 1 - (change > 0 ? Math.Max(l, -r) : Math.Max(-l, r));
            float amount = Math.Abs(change);
            if (2 * amount > room)
                change = MathF.CopySign(room * (1 - .25f * room / amount), change);
            left[i] = l + change;
            right[i] = r - change;
        }
    }
}
