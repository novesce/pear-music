// SPDX-License-Identifier: GPL-3.0-only
using static System.Buffers.Binary.BinaryPrimitives;

namespace PearMusic;

internal sealed record ImpulseResponse(double Gain, int Frames, int Rate)
{
    public static ImpulseResponse Read(string path)
    {
        // Bound both the allocation and the duration of the convolution tail.
        using var file = File.OpenRead(path);
        if (file.Length is < 44 or > 4 * 192000 * 8 + 65536) throw new InvalidDataException();
        byte[] buffer = new byte[file.Length];
        try { file.ReadExactly(buffer); }
        catch (EndOfStreamException ex) { throw new InvalidDataException("Truncated impulse.", ex); }
        ReadOnlySpan<byte> riff = buffer;
        if (!riff[..4].SequenceEqual("RIFF"u8) || ReadUInt32LittleEndian(riff[4..]) != riff.Length - 8 ||
            !riff[8..12].SequenceEqual("WAVE"u8)) throw new InvalidDataException();

        ReadOnlySpan<byte> format = default, audio = default;
        for (riff = riff[12..]; !riff.IsEmpty;)
        {
            if (riff.Length < 8) throw new InvalidDataException();
            uint size = ReadUInt32LittleEndian(riff[4..]);
            if (size > riff.Length - 8 || size + (size & 1) > riff.Length - 8) throw new InvalidDataException();
            var body = riff.Slice(8, (int)size);
            if (riff[..4].SequenceEqual("fmt "u8))
            {
                if (!format.IsEmpty || size is not (16 or 18) ||
                    size == 18 && ReadUInt16LittleEndian(body[16..]) != 0) throw new InvalidDataException();
                format = body;
            }
            else if (riff[..4].SequenceEqual("data"u8))
            {
                if (format.IsEmpty || !audio.IsEmpty || body.IsEmpty) throw new InvalidDataException();
                audio = body;
            }
            riff = riff[(8 + body.Length + (body.Length & 1))..];
        }
        if (audio.IsEmpty) throw new InvalidDataException();
        int encoding = ReadUInt16LittleEndian(format), bits = ReadUInt16LittleEndian(format[14..]);
        int rate = ReadInt32LittleEndian(format[4..]), stride = 2 * (bits / 8);
        if ((encoding, bits) is not ((1, 16 or 24 or 32) or (3, 32)) ||
            ReadUInt16LittleEndian(format[2..]) != 2 || rate is < 44100 or > 192000 ||
            ReadInt32LittleEndian(format[8..]) != rate * stride || ReadUInt16LittleEndian(format[12..]) != stride ||
            audio.Length % stride != 0 || audio.Length / stride > 4 * rate) throw new InvalidDataException();

        var taps = new double[audio.Length / stride];
        double gain = 4;
        for (int channel = 0; channel < 2; ++channel)
        {
            for (int i = 0; i < taps.Length; ++i)
            {
                var s = audio[(i * stride + channel * stride / 2)..];
                taps[i] = bits switch
                {
                    16 => ReadInt16LittleEndian(s) / 32768d,
                    24 => ((s[0] << 8) | (s[1] << 16) | (s[2] << 24)) / 2147483648d,
                    _ when encoding == 1 => ReadInt32LittleEndian(s) / 2147483648d,
                    _ => ReadSingleLittleEndian(s)
                };
                if (!double.IsFinite(taps[i]) || Math.Abs(taps[i]) > 16) throw new InvalidDataException();
            }
            // A single scale factor preserves the original stereo balance.
            gain = Math.Min(gain, Calibrate(taps, rate));
        }
        return new(gain, taps.Length, rate);
    }

    private static double Calibrate(double[] taps, int rate)
    {
        double energy = 0, absolute = 0;
        foreach (double sample in taps) { energy += sample * sample; absolute += Math.Abs(sample); }
        if (energy < 1e-10) throw new InvalidDataException();

        // Estimate the pink-noise power ratio deterministically. Each octave
        // contributes one low-pass response normalized to unit impulse energy.
        // PipeWire already compensates for resampling an IR to the graph rate.
        double power = 0;
        for (int hz = 32; hz <= 16384; hz *= 2)
        {
            double pole = Math.Exp(-Math.Tau * hz / rate), y = 0, sum = 0;
            foreach (double sample in taps)
            {
                y = sample + pole * y;
                sum += y * y;
            }
            // Include the filter's infinite decay after the final tap.
            power += (1 - pole * pole) * sum + pole * pole * y * y;
        }
        // About 2 dB wet headroom. Also constrain bright and unusually
        // coherent responses. These estimates are not a peak limiter.
        return Math.Min(0.8 / Math.Sqrt(power / 10), Math.Min(0.95 / Math.Sqrt(energy), 24 / absolute));
    }
}
