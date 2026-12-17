// SPDX-License-Identifier: GPL-3.0-only
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

internal static class FlacEncoder
{
    private const long MaxBytes = 2L * 1024 * 1024 * 1024;
    private const string Invalid = "Choose a complete, unprotected audio file supported by FFmpeg.";
    private const string TooLarge = "The FLAC would exceed the 2 GiB limit.";
    // Restrict both probe and decoder. Never let a playlist or network protocol
    // open other resources on behalf of the downloaded file.
    private static readonly string[] InputOptions = [
        "-protocol_whitelist", "file", "-max_streams", "12", "-threads", "1",
        "-format_whitelist", "wav,aiff,mov,mp4,m4a,3gp,3g2,mj2,ogg,flac,mp3,aac"
    ];

    internal sealed record Track(string Format, string Name, int Cover, int Bits, double Seconds, string Codec, int Rate);

    private static async Task Run(string tool, string[] args, Action<string> line, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        var info = new ProcessStartInfo(tool)
        {
            WorkingDirectory = "/", UseShellExecute = false, RedirectStandardInput = true,
            RedirectStandardOutput = true, RedirectStandardError = true
        };
        info.Environment.Remove("FFREPORT");
        foreach (var arg in new[] { "-v", "error", "-max_alloc", "67108864" }.Concat(args))
            info.ArgumentList.Add(arg);
        using var process = Process.Start(info) ?? throw new InvalidDataException(Invalid);
        process.StandardInput.Close();
        // FFmpeg diagnostics may contain paths or untrusted tags. Drain and discard them.
        var errors = process.StandardError.BaseStream.CopyToAsync(Stream.Null);
        try
        {
            while (await process.StandardOutput.ReadLineAsync(token) is string text) line(text);
            await process.WaitForExitAsync(token);
            if (process.ExitCode != 0) throw new InvalidDataException(Invalid);
        }
        finally
        {
            if (!process.HasExited)
            {
                try { process.Kill(entireProcessTree: true); }
                catch (InvalidOperationException) { }
                await process.WaitForExitAsync();
            }
            await errors;
        }
    }

    internal static async Task<Track> Probe(string input, CancellationToken token, bool singleAudio = false)
    {
        var json = new StringBuilder();
        await Run("/usr/bin/ffprobe", [.. InputOptions, "-show_entries",
            "format=format_name,duration:stream=index,codec_type,codec_name,sample_rate,channels,bits_per_raw_sample,bits_per_sample,duration:" +
            "stream_disposition=attached_pic:format_tags=title,artist:stream_tags=title,artist",
            "-of", "json", "-i", input], text =>
            {
                if (json.Length + text.Length > 65536) throw new InvalidDataException(Invalid);
                json.AppendLine(text);
            }, token);

        var probe = JsonNode.Parse(json.ToString());
        if (probe?["streams"] is not JsonArray streams || probe["format"] is not JsonObject format)
            throw new InvalidDataException(Invalid);
        int cover = -1;
        JsonObject? audio = null;
        foreach (var stream in streams.OfType<JsonObject>())
        {
            if ((string?)stream["codec_type"] == "audio")
            {
                if (singleAudio && audio != null) throw new InvalidDataException(Invalid);
                audio ??= stream;
            }
            if ((string?)stream["codec_type"] != "video") continue;
            if ((int?)stream["disposition"]?["attached_pic"] != 1)
                throw new InvalidDataException("Choose a music file without a video track.");
            if (cover < 0 && (string?)stream["codec_name"] is "mjpeg" or "png")
                cover = (int?)stream["index"] ?? -1;
        }
        if (audio == null || ((int?)audio["channels"] ?? 0) is < 1 or > 8)
            throw new InvalidDataException(Invalid);

        string Tag(string key) => ((string?)format["tags"]?[key] ?? (string?)audio["tags"]?[key] ?? "").Trim();
        string title = Tag("title"), artist = Tag("artist");
        string name = title.Length > 0 && artist.Length > 0 ? $"{artist} - {title}" : title;
        int.TryParse(audio["bits_per_raw_sample"]?.ToString(), out int bits);
        bits = Math.Max(bits, (int?)audio["bits_per_sample"] ?? 0);
        double.TryParse((string?)audio["duration"] ?? (string?)format["duration"],
            NumberStyles.Float, CultureInfo.InvariantCulture, out double seconds);
        int.TryParse(audio["sample_rate"]?.ToString(), out int rate);
        return new Track((string?)format["format_name"] ?? "", name, cover, bits, seconds,
            (string?)audio["codec_name"] ?? "", rate);
    }

    private static async Task Encode(string path, Track track, string? target,
        Action<string, double> progress, CancellationToken token)
    {
        bool verify = target == null;
        string stage = verify ? "Verifying" : "Converting to FLAC";
        progress(stage, -1);
        List<string> args = ["-nostdin", "-n", "-xerror", "-abort_on", "empty_output", "-nostats"];
        if (!verify) args.AddRange(["-progress", "pipe:1"]);
        args.AddRange([.. InputOptions, "-err_detect", "explode", "-i", path, "-map", "0:a:0"]);
        // Some FFmpeg versions report the start of the last packet as out_time_us.
        // The fourth framecrc column gives the actual decoded PCM sample count.
        if (verify) args.AddRange(["-c:a", "pcm_s16le", "-f", "framecrc", "pipe:1"]);
        else
        {
            if (track.Cover >= 0)
                args.AddRange(["-map", $"0:{track.Cover}", "-c:v", "copy", "-disposition:v", "attached_pic"]);
            // Vorbis and Opus carry tags on the audio stream. The other
            // supported containers generally store them at the file level.
            args.AddRange(["-map_metadata", track.Format == "ogg" ? "0:s:a:0" : "0",
                "-c:a", "flac", "-sample_fmt", track.Bits is > 0 and <= 16 ? "s16" : "s32",
                "-compression_level", "5", "-threads", "1", "-fs", MaxBytes.ToString(CultureInfo.InvariantCulture),
                "-f", "flac", target!]);
        }
        long samples = 0, lastReport = 0;
        await Run("/usr/bin/ffmpeg", [.. args], line =>
        {
            if (verify)
            {
                if (line.StartsWith('#')) return;
                Span<Range> fields = stackalloc Range[5];
                var row = line.AsSpan();
                if (row.Split(fields, ',') < 5 || !int.TryParse(row[fields[3]], out int count) || count <= 0)
                    throw new InvalidDataException(Invalid);
                samples += count;
                if (track.Rate > 0 && track.Seconds > 0 && Environment.TickCount64 - lastReport >= 250)
                {
                    progress(stage, Math.Min(samples / (track.Seconds * track.Rate), 1));
                    lastReport = Environment.TickCount64;
                }
                return;
            }
            if (line.StartsWith("total_size=", StringComparison.Ordinal) &&
                long.TryParse(line.AsSpan(11), out long size) && size >= MaxBytes)
                throw new InvalidDataException(TooLarge);
            if (line.StartsWith("out_time_us=", StringComparison.Ordinal) &&
                long.TryParse(line.AsSpan(12), out long micros))
            {
                double elapsed = micros / 1_000_000d;
                if (track.Seconds > 0) progress(stage, Math.Clamp(elapsed / track.Seconds, 0, 1));
            }
        }, token);
        // A truncated FLAC ending exactly at a frame boundary can decode
        // without error despite missing samples promised by STREAMINFO.
        if (verify && (samples == 0 || (track.Format == "flac" && samples < Math.Round(track.Seconds * track.Rate))))
            throw new InvalidDataException(Invalid);
        if (verify) progress(stage, 1);
    }

    internal static async Task<string> ConvertAsync(string input, string output,
        Action<string, double> progress, CancellationToken token)
    {
        using var limit = CancellationTokenSource.CreateLinkedTokenSource(token);
        limit.CancelAfter(TimeSpan.FromMinutes(10));
        try
        {
            progress("Checking audio", -1);
            var track = await Probe(input, limit.Token);
            if (track.Format == "flac")
            {
                // Preserve the original frames, artwork and tags byte for byte.
                await using var source = File.OpenRead(input);
                if (source.Length >= MaxBytes) throw new InvalidDataException(TooLarge);
                await using var target = new FileStream(output, FileMode.CreateNew, FileAccess.Write, FileShare.None);
                await source.CopyToAsync(target, limit.Token);
            }
            else await Encode(input, track, output, progress, limit.Token);
            if (new FileInfo(output).Length >= MaxBytes) throw new InvalidDataException(TooLarge);
            await Encode(output, track, null, progress, limit.Token);
            return track.Name;
        }
        catch (OperationCanceledException) when (!token.IsCancellationRequested)
        {
            throw new InvalidDataException("Audio conversion timed out.");
        }
        catch (Win32Exception) { throw new InvalidDataException("Install FFmpeg and ffprobe to save FLAC files."); }
        catch (JsonException) { throw new InvalidDataException(Invalid); }
    }
}
