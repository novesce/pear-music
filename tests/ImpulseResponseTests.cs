// SPDX-License-Identifier: GPL-3.0-only
using static System.Buffers.Binary.BinaryPrimitives;

namespace PearMusic;

internal static class ImpulseResponseTests
{
    public static void Run()
    {
        string path = Path.GetTempFileName();
        ImpulseResponse Read(byte[] bytes)
        {
            File.WriteAllBytes(path, bytes);
            return ImpulseResponse.Read(path);
        }
        void Reject(byte[] bytes)
        {
            try { Read(bytes); }
            catch (InvalidDataException) { return; }
            throw new Exception("Invalid impulse was accepted.");
        }
        try
        {
            foreach (var (bits, pcm, rate) in new[] { (16, true, 44100), (24, true, 48000),
                         (32, true, 192000), (32, false, 96000) })
            {
                var ir = Read(Wave(bits, pcm, rate));
                // The stronger channel has a single negative half-scale tap.
                if (ir.Rate != rate || ir.Frames != 2 || Math.Abs(ir.Gain - 1.6) > 1e-7)
                    throw new Exception("Incorrect stereo calibration.");
            }
            var wav = Wave();
            Reject(wav[..^1]);
            foreach (int offset in new[] { 0, 4, 8, 16, 20, 22, 24, 28, 32, 34, 36, 40 })
            {
                byte[] damaged = (byte[])wav.Clone();
                damaged[offset] ^= 0xff;
                Reject(damaged);
            }
            byte[] padded = [.. wav[..36], .. "JUNK"u8, 1, 0, 0, 0, 123, 0, .. wav[36..]];
            WriteInt32LittleEndian(padded.AsSpan(4), padded.Length - 8);
            if (Read(padded) != Read(wav)) throw new Exception("Ancillary chunk altered the impulse.");
            WriteUInt32LittleEndian(padded.AsSpan(40), uint.MaxValue);
            Reject(padded);
            Reject(Wave(frames: 4 * 96000 + 1));
            foreach (float invalid in new[] { float.NaN, float.PositiveInfinity, -17f, 0f })
            {
                WriteSingleLittleEndian(wav.AsSpan(56), invalid);
                Reject(wav);
            }
            WriteSingleLittleEndian(wav.AsSpan(56), 0.25f);
            double single = Read(wav).Gain;
            WriteSingleLittleEndian(wav.AsSpan(48), 0.25f);
            double aligned = Read(wav).Gain;
            WriteSingleLittleEndian(wav.AsSpan(48), -0.25f);
            if (aligned >= single / Math.Sqrt(2) || aligned >= Read(wav).Gain)
                throw new Exception("Low-frequency reinforcement needs more headroom.");
        }
        finally { File.Delete(path); }
    }

    private static byte[] Wave(int bits = 32, bool pcm = false, int rate = 96000, int frames = 2)
    {
        int stride = bits / 4, bytes = stride * frames;
        using var stream = new MemoryStream();
        using var writer = new BinaryWriter(stream);
        writer.Write("RIFF"u8); writer.Write(bytes + 36); writer.Write("WAVEfmt "u8); writer.Write(16);
        writer.Write((short)(pcm ? 1 : 3)); writer.Write((short)2); writer.Write(rate); writer.Write(rate * stride);
        writer.Write((short)stride); writer.Write((short)bits); writer.Write("data"u8); writer.Write(bytes);
        stream.SetLength(44 + bytes);
        stream.Position = stream.Length - stride;
        foreach (float value in new[] { 0.25f, -0.5f })
        {
            if (!pcm) writer.Write(value);
            else
            {
                writer.Write(new byte[bits / 8 - 1]);
                writer.Write((sbyte)(value * 128));
            }
        }
        return stream.ToArray();
    }
}
