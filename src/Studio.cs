// SPDX-License-Identifier: GPL-3.0-only
using System.Numerics;
using static System.Buffers.Binary.BinaryPrimitives;

namespace PearMusic;

internal static class Studio
{
    public const int Bands = 10, Rate = 48000, Size = 8192;
    private const string Prefix = "Studio EQ ";
    public static double Frequency(int band) => 31.25 * (1 << band);
    public static string Name(int[] gains)
    {
        if (gains.Length != Bands || gains.Any(x => x is < -9 or > 9)) throw new ArgumentException();
        return Prefix + string.Join('_', gains) + ".wav";
    }

    public static int[] Settings(string filename)
    {
        var values = new int[Bands];
        if (filename.StartsWith(Prefix, StringComparison.Ordinal) && filename.EndsWith(".wav", StringComparison.Ordinal))
        {
            var parts = filename[Prefix.Length..^4].Split('_');
            if (parts.Length == Bands)
                for (int i = 0; i < Bands; i++)
                    if (!int.TryParse(parts[i], out values[i]) || values[i] is < -9 or > 9) return new int[Bands];
        }
        return values;
    }

    public static double Curve(int[] gains, double octave)
    {
        octave = Math.Clamp(octave, 0, Bands - 1);
        int i = Math.Min((int)octave, Bands - 2);
        double blend = .5 - .5 * Math.Cos(Math.PI * (octave - i));
        return gains[i] + blend * (gains[i + 1] - gains[i]);
    }

    // Minimum-phase FIR via the real cepstrum. Keep both stereo channels
    // identical and avoid adding half a filter's length to playback latency.
    public static byte[] Wave(int[] gains)
    {
        _ = Name(gains);
        var data = new Complex[Size];
        for (int i = 0; i < Size; i++)
        {
            double hz = Math.Min(i, Size - i) * (double)Rate / Size;
            data[i] = Curve(gains, Math.Log2(hz / Frequency(0))) * Math.Log(10) / 20;
        }
        Transform(data, true);
        for (int i = 1; i < Size / 2; ++i) data[i] *= 2;
        Array.Clear(data, Size / 2 + 1, Size / 2 - 1);
        Transform(data, false);
        for (int i = 0; i < Size; ++i) data[i] = Complex.Exp(data[i]);
        Transform(data, true);
        // The existing impulse loader applies at most 4x calibration gain.
        // Reserve headroom for the highest band without a dynamic compressor.
        double scale = .2 / Math.Pow(10, gains.Max() / 20d);
        using var stream = new MemoryStream(44 + Size * 8);
        using var writer = new BinaryWriter(stream);
        writer.Write("RIFF"u8); writer.Write(Size * 8 + 36); writer.Write("WAVEfmt "u8); writer.Write(16);
        writer.Write((short)3); writer.Write((short)2); writer.Write(Rate); writer.Write(Rate * 8);
        writer.Write((short)8); writer.Write((short)32); writer.Write("data"u8); writer.Write(Size * 8);
        for (int i = 0; i < Size; ++i)
        {
            double window = i < Size / 2 ? 1 : .5 - .5 * Math.Cos(Math.Tau * i / Size);
            float tap = (float)(scale * window * data[i].Real);
            writer.Write(tap); writer.Write(tap);
        }
        return stream.ToArray();
    }

    public static async Task<string> Import(int[] gains)
    {
        string name = Name(gains);
        string path = ImpulseLibrary.Resolve(name);
        var wave = await Task.Run(() => Wave(gains));
        if (File.Exists(path))
        {
            if (new FileInfo(path).Length != wave.Length || !(await File.ReadAllBytesAsync(path)).SequenceEqual(wave))
                throw new InvalidDataException();
        }
        else await ImpulseLibrary.Import(name, new MemoryStream(wave, writable: false));
        return name;
    }

    // Pack the two real channels into one FFT. Sum power across both so
    // music panned hard left/right or out of phase still registers.
    public static void Spectrum(byte[] stereo, Complex[] data, double[] levels)
    {
        int n = data.Length;
        for (int i = 0; i < n; ++i)
        {
            double weight = (.5 - .5 * Math.Cos(Math.Tau * i / n)) / 32768;
            data[i] = new Complex(ReadInt16LittleEndian(stereo.AsSpan(4 * i)),
                ReadInt16LittleEndian(stereo.AsSpan(4 * i + 2))) * weight;
        }
        Transform(data, false);
        Array.Clear(levels);
        for (int i = 1; i <= n / 2; i++)
        {
            var octave = Math.Log2(i * (double)Rate / n / Frequency(0));
            int index = Math.Clamp((int)Math.Round(octave * (levels.Length - 1) / (Bands - 1)), 0, levels.Length - 1);
            levels[index] += Complex.Abs(data[i]) * Complex.Abs(data[i]) + Complex.Abs(data[n - i]) * Complex.Abs(data[n - i]);
        }
        for (int i = 0; i < levels.Length; i++)
            levels[i] = Math.Clamp(1 + 10 * Math.Log10(levels[i] * 4 / (n * n)) / 72, 0, 1);
    }

    private static void Transform(Complex[] data, bool inverse)
    {
        int n = data.Length;
        for (int i = 1, j = 0; i < n; ++i)
        {
            int bit = n >> 1;
            while ((j & bit) != 0) { j ^= bit; bit >>= 1; }
            j ^= bit;
            if (i < j) (data[i], data[j]) = (data[j], data[i]);
        }
        for (int length = 2; length <= n; length *= 2)
        {
            Complex root = Complex.FromPolarCoordinates(1, (inverse ? Math.Tau : -Math.Tau) / length);
            for (int start = 0; start < n; start += length)
            {
                Complex factor = 1;
                for (int k = start; k < start + length / 2; ++k)
                {
                    var a = data[k];
                    var b = data[k + length / 2] * factor;
                    data[k] = a + b;
                    data[k + length / 2] = a - b;
                    factor *= root;
                }
            }
        }
        if (inverse) for (int i = 0; i < n; i++) data[i] /= n;
    }
}
