// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Text.Json.Nodes;

namespace PearMusic;

internal static class FlacEncoderTests
{
    private const string Ffmpeg = "/usr/bin/ffmpeg", Probe = "/usr/bin/ffprobe";

    private static void Check(bool value, string test)
    {
        if (!value) throw new Exception("FLAC check failed: " + test);
    }

    private static string Tool(string tool, params string[] args)
    {
        var info = new ProcessStartInfo(tool) { UseShellExecute = false, RedirectStandardOutput = true };
        info.Environment.Remove("FFREPORT");
        info.ArgumentList.Add("-v");
        info.ArgumentList.Add("error");
        foreach (var arg in args) info.ArgumentList.Add(arg);
        using var process = Process.Start(info) ?? throw new IOException("Could not start FFmpeg test tool.");
        var output = process.StandardOutput.ReadToEnd();
        process.WaitForExit();
        Check(process.ExitCode == 0, Path.GetFileName(tool) + " fixture");
        return output.Trim();
    }

    // Decode both sides to the same signed 32-bit PCM so every 24-bit sample
    // participates in the comparison, regardless of the codec's native layout.
    private static string Pcm(string path) => Tool(Ffmpeg, "-nostdin", "-i", path, "-map", "0:a:0",
        "-c:a", "pcm_s32le", "-f", "hash", "-hash", "sha256", "pipe:1");

    internal static void Run()
    {
        if (!File.Exists(Ffmpeg) || !File.Exists(Probe))
        {
            Console.WriteLine("Skipping FLAC tests. Install ffmpeg and ffprobe under /usr/bin.");
            return;
        }

        var dir = Directory.CreateTempSubdirectory("pear-flac-");
        string FileIn(string name) => Path.Combine(dir.FullName, name);
        string Encode(string input, string output, CancellationToken token = default) =>
            FlacEncoder.ConvertAsync(input, output, (_, _) => { }, token).GetAwaiter().GetResult();
        try
        {
            string wav = FileIn("A #1 & B.wav"), alac = FileIn("lossless.m4a"), aac = FileIn("lossy.m4a");
            Tool(Ffmpeg, "-nostdin", "-f", "lavfi", "-i",
                "aevalsrc=0.43*sin(2*PI*401*t)|0.2*sin(2*PI*709*t):s=48000:d=0.125",
                "-c:a", "pcm_s16le", wav,
                "-c:a", "alac", "-sample_fmt", "s32p", "-metadata", "title=Example",
                "-metadata", "artist=Pear test", alac, "-c:a", "aac", aac);

            foreach (var (source, bits) in new[] { (wav, 16), (alac, 24), (aac, 0) })
            {
                var output = FileIn(bits + ".flac");
                var stem = Encode(source, output);
                var info = JsonNode.Parse(Tool(Probe, "-show_entries",
                    "stream=codec_name,sample_rate,channels,bits_per_raw_sample:format_tags=artist,title",
                    "-of", "json", output))!;
                var audio = info["streams"]![0]!;
                Check((string?)audio["codec_name"] == "flac" && (int?)audio["channels"] == 2 &&
                      (string?)audio["sample_rate"] == "48000", "stereo FLAC at source rate");
                var digest = Pcm(output);
                Check(digest.StartsWith("SHA256=", StringComparison.Ordinal), "decodable FLAC");
                if (bits == 0) continue; // AAC is lossy. Conversion cannot restore discarded samples.
                Check((string?)audio["bits_per_raw_sample"] == bits.ToString(), bits + "-bit precision");
                Check(digest == Pcm(source), bits + "-bit PCM equality");
                if (bits != 24) continue;
                var tags = info["format"]!["tags"]!;
                Check(stem == "Pear test - Example" && (string?)tags["artist"] == "Pear test" &&
                      (string?)tags["title"] == "Example", "artist, title and filename");
                var copy = FileIn("copy.flac");
                Encode(output, copy);
                Check(File.ReadAllBytes(output).SequenceEqual(File.ReadAllBytes(copy)), "unchanged FLAC copy");

                // Keep the original STREAMINFO and complete frames, dropping only
                // the final packet. FFmpeg may exit successfully on this input.
                var positions = Tool(Probe, "-select_streams", "a:0", "-show_entries", "packet=pos",
                    "-of", "csv=p=0", output).Split('\n');
                Check(positions.Length >= 2, "multiple FLAC frames");
                using (var partial = File.OpenWrite(copy)) partial.SetLength(long.Parse(positions[^1]));
                try { Encode(copy, FileIn("incomplete.flac")); }
                catch (InvalidDataException) { continue; }
                throw new Exception("FLAC encoder accepted a missing final frame.");
            }

            foreach (var (name, content) in new[] {
                ("empty.wav", ""), ("page.flac", "<html>Not audio</html>"),
                ("playlist.txt", "ffconcat version 1.0\nfile 'lossless.m4a'\n"), ("broken.flac", "fLaCbad")
            })
            {
                var path = FileIn(name);
                File.WriteAllText(path, content);
                try { Encode(path, path + ".flac"); }
                catch (InvalidDataException) { continue; }
                throw new Exception("FLAC encoder accepted " + name);
            }

            var cancelled = FileIn("cancelled.flac");
            try { Encode(wav, cancelled, new CancellationToken(canceled: true)); }
            catch (OperationCanceledException)
            {
                Check(!File.Exists(cancelled), "cancelled before writing");
                return;
            }
            throw new Exception("FLAC encoder ignored cancellation.");
        }
        finally { dir.Delete(recursive: true); }
    }
}
