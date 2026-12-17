// SPDX-License-Identifier: GPL-3.0-only
using System.Numerics;
using static System.Buffers.Binary.BinaryPrimitives;

namespace PearMusic;

internal static class StudioTests
{
    public static void Run()
    {
        int[] gains = [6, 5, 3, 0, -1, 0, 1, 0, 0, 0];
        if (!Studio.Settings(Studio.Name(gains)).SequenceEqual(gains)) throw new Exception("EQ restore failed.");
        try { Studio.Wave([100]); throw new Exception("Invalid gains accepted."); }
        catch (ArgumentException) { }
        var wave = Studio.Wave(gains);
        var path = Path.GetTempFileName();
        try
        {
            File.WriteAllBytes(path, wave);
            var ir = ImpulseResponse.Read(path);
            if (ir.Frames != Studio.Size || ir.Rate != Studio.Rate) throw new Exception("Invalid EQ format.");
            for (int i = 0; i < gains.Length; i++)
            {
                var step = Complex.FromPolarCoordinates(1, Math.Tau * Studio.Frequency(i) / ir.Rate);
                Complex response = 0, phase = 1;
                for (int offset = 44; offset < wave.Length; offset += 8)
                {
                    var sample = ReadSingleLittleEndian(wave.AsSpan(offset));
                    if (sample != ReadSingleLittleEndian(wave.AsSpan(offset + 4))) throw new Exception("Stereo mismatch.");
                    response += sample * phase;
                    phase *= step;
                }
                double actual = 20 * Math.Log10(response.Magnitude * ir.Gain / .8);
                if (Math.Abs(actual - (gains[i] - gains.Max())) > .25) throw new Exception("Unexpected EQ response.");
            }
        }
        finally { File.Delete(path); }

        // Opposite polarity on the two channels must not cancel the display.
        var pcm = new byte[4096 * 4];
        for (int i = 0; i < 4096; i++)
        {
            short sample = (short)(16000 * Math.Sin(Math.Tau * i * 1000 / Studio.Rate));
            WriteInt16LittleEndian(pcm.AsSpan(4 * i), sample);
            WriteInt16LittleEndian(pcm.AsSpan(4 * i + 2), (short)-sample);
        }
        var levels = new double[28];
        Complex[] temp = new Complex[4096];
        Studio.Spectrum(pcm, temp, levels);
        if (levels.Max() != levels[15] || levels[15] < .85) throw new Exception("Wrong spectrum peak.");
        Array.Clear(pcm);
        Studio.Spectrum(pcm, temp, levels);
        if (levels.Any(x => x != 0)) throw new Exception("Nonzero silent spectrum.");
        string sink = "pear-" + Guid.NewGuid().ToString("N");
        if (StudioMonitor.Sink(sink + ".monitor") != sink) throw new Exception("Invalid private monitor.");
        foreach (var device in new[] { "", "default", "@DEFAULT_SOURCE@", "alsa_input.0", "pear-x.monitor", sink })
        {
            try { StudioMonitor.Sink(device); throw new Exception("Unsafe monitor accepted."); }
            catch (InvalidDataException) { }
        }
        var cmd = StudioMonitor.Capture("sample");
        if (!cmd.ArgumentList.Contains("--target=0") || !cmd.ArgumentList.Any(arg =>
            arg.Contains("node.autoconnect = false") && arg.Contains("node.dont-fallback = true") &&
            arg.Contains("node.dont-reconnect = true"))) throw new Exception("Capture fallback allowed.");
    }
}
