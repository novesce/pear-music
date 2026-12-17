// SPDX-License-Identifier: GPL-3.0-only
using System.Collections.Concurrent;
using System.Diagnostics;

namespace PearMusic;

internal static class StreamPlayerTests
{
    // Simulate an HTTPS transfer that stalls before the last chunk.
    private sealed class Stalled(byte[] data) : MemoryStream(data)
    {
        public readonly TaskCompletionSource Resume = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public override async ValueTask<int> ReadAsync(Memory<byte> buffer, CancellationToken token = default)
        {
            if (Position >= 1024 * 1024) await Resume.Task.WaitAsync(token);
            return await base.ReadAsync(buffer, token);
        }
    }

    private static void Check(bool ok, string message)
    {
        if (!ok) throw new Exception("Stream playback check failed: " + message);
    }

    private static async Task Wait(Func<bool> done, string description)
    {
        for (int i = 0; i < 250 && !done(); i++) await Task.Delay(20);
        Check(done(), description);
    }

    internal static async Task Run()
    {
        if (Environment.GetEnvironmentVariable("PEAR_TEST_MEDIA") != "1") return;
        var folder = Directory.CreateTempSubdirectory("pear-stream-");
        try
        {
            var start = new ProcessStartInfo("/usr/bin/ffmpeg") { UseShellExecute = false, WorkingDirectory = folder.FullName };
            start.Environment.Remove("FFREPORT");
            foreach (var arg in new[] { "-v", "error", "-nostdin", "-f", "lavfi", "-i",
                "anoisesrc=duration=18:sample_rate=48000:seed=42", "-c:a", "flac", "music.flac",
                "-c:a", "alac", "-movflags", "+faststart", "music.m4a" })
                start.ArgumentList.Add(arg);
            using var gen = Process.Start(start)!;
            await gen.WaitForExitAsync();
            Check(gen.ExitCode == 0, "generate fixtures");
            var errors = new ConcurrentQueue<string>();
            int ended = 0;
            using var player = new LocalPlayer(() => Interlocked.Increment(ref ended), errors.Enqueue, silent: true);
            foreach (string format in new[] { "flac", "mov" })
            {
                var path = Path.Combine(folder.FullName, format == "mov" ? "music.m4a" : "music.flac");
                var data = await File.ReadAllBytesAsync(path);
                Check(data.Length > 1024 * 1024, "fixture larger than first chunk");
                using var audio = new ProgressiveAudio();
                using var input = new Stalled(data);
                var pump = audio.Pump(input, data.Length, default);
                await audio.Ready(default);
                player.Play(audio, format);
                await Wait(() => player.Position > .1 && player.Playing, format + " starts before transfer completes");
                Check(!pump.IsCompleted && !player.Loading && player.Format == (48000, 1), "progressive source format");
                player.Pause();
                player.Seek(.75);
                await Wait(() => Math.Abs(player.Position - .75) < .25, "seek within initial chunk");
                input.Resume.SetResult();
                await pump;
                int before = ended;
                player.Seek(17.7);
                player.Toggle();
                await Wait(() => ended == before + 1, "one natural end");
                player.Toggle();
                await Wait(() => player.Playing, "stream replay");
                player.Stop();

                using var partial = new ProgressiveAudio();
                using var blocked = new Stalled(data);
                _ = partial.Pump(blocked, null, default);
                await partial.Ready(default);
                player.Play(partial, format);
                await Wait(() => player.Playing, "start with unknown content length");
                await Task.Run(() => { player.Seek(14); player.Stop(); }).WaitAsync(TimeSpan.FromSeconds(2));
                Check(!player.Loading && !player.Playing && errors.IsEmpty, "interrupt blocked read and seek");
                player.Play(new Uri(path).AbsoluteUri, format);
                await Wait(() => player.Playing, "verified file playback");
                player.Seek(17.7);
                await Wait(() => ended == before + 2, "verified file natural end");
                player.Toggle();
                await Wait(() => player.Playing, "verified file replay");
                player.Stop();
            }
            using var empty = new ProgressiveAudio();
            player.Play(empty, "flac");
            await Task.Delay(100);
            Check(player.Loading, "waiting for first byte");
            await Task.Run(player.Stop).WaitAsync(TimeSpan.FromSeconds(2));
            Check(!player.Loading && errors.IsEmpty, "stop unblocks a stalled read");
            using var invalid = new ProgressiveAudio();
            player.Play(invalid, "hls");
            Check(player.Faulted && errors.Count == 1, "reject other demuxers");
            Console.WriteLine("Silent progressive FLAC and ALAC playback checks passed.");
        }
        finally { folder.Delete(recursive: true); }
    }
}
