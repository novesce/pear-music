// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Net;

namespace PearMusic;

internal static class LosslessTrackTests
{
    private const string Link = "https://test.invalid/direct?token=private";
    private static void Check(bool ok, string test)
    {
        if (!ok) throw new Exception("Lossless source check failed: " + test);
    }

    // Gate the response without relying on network speed or wall-clock sleeps.
    private sealed class Body(byte[] bytes, int pauseAt) : MemoryStream(bytes)
    {
        internal readonly TaskCompletionSource Waiting = new(TaskCreationOptions.RunContinuationsAsynchronously);
        internal readonly TaskCompletionSource Resume = new(TaskCreationOptions.RunContinuationsAsynchronously);

        public override async ValueTask<int> ReadAsync(Memory<byte> target, CancellationToken token = default)
        {
            if (Position >= pauseAt)
            {
                Waiting.TrySetResult();
                await Resume.Task.WaitAsync(token);
            }
            return await base.ReadAsync(target, token);
        }
    }

    private sealed class Server(Body body) : HttpMessageHandler
    {
        internal int Requests;
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            Requests++;
            Check(request.RequestUri!.Scheme == "https" && request.Headers.Authorization == null &&
                !request.Headers.Contains("Cookie"), "independent HTTPS request");
            if (request.RequestUri.AbsolutePath == "/fail") throw new HttpRequestException(request.RequestUri.ToString());
            return Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK) { Content = new StreamContent(body) });
        }
    }

    private static async Task Reject(string address, HttpClient http)
    {
        try { using var unexpected = await LosslessTrack.Open(address, default, http); }
        catch (InvalidDataException e)
        {
            Check(!e.ToString().Contains("private") && !e.ToString().Contains("test.invalid"), "redacted source errors");
            return;
        }
        throw new Exception("Expected lossless source rejection.");
    }

    private static async Task Cancelled(Task operation)
    {
        try { await operation.WaitAsync(TimeSpan.FromSeconds(5)); }
        catch (OperationCanceledException) { return; }
        throw new Exception("Expected cancellation.");
    }

    private static async Task StreamAndSave(string folder, byte[] bytes)
    {
        using var body = new Body(bytes, 256 * 1024);
        var server = new Server(body);
        using var http = new HttpClient(server);
        var downloads = new Downloads(new Uri(folder).AbsoluteUri, http);
        using var limit = new CancellationTokenSource(TimeSpan.FromSeconds(15));
        var player = await LosslessTrack.Open(Link, limit.Token, http);
        var save = player.Retain();
        string source;
        using (save)
        {
            using (player)
            {
                await body.Waiting.Task.WaitAsync(limit.Token);
                Check(!player.Complete && !player.Failed && player.Buffer != null, "opened before transfer finished");
                Check(player.Codec == "FLAC" && player.Demuxer == "flac" && player.Rate == 96000 && player.Bits == 24,
                    "metadata from partial FLAC");
                using var cancel = new CancellationTokenSource();
                var cancelledSave = player.FileForSave(cancel.Token);
                cancel.Cancel();
                await Cancelled(cancelledSave);
                Check(!player.Failed, "cancelling a save leaves playback intact");
            }

            // The player moved on while a second save kept the same response alive.
            var pending = save.FileForSave(limit.Token);
            Check(!pending.IsCompleted, "save waits for all bytes");
            body.Resume.SetResult();
            source = await pending;
            Check(save.Complete && !save.Failed, "shared transfer completed");
            await downloads.Save(source, (_, _) => { }, limit.Token, "123", "Sample");
            var result = Path.Combine(folder, "Pear Music", "Sample.flac");
            Check(server.Requests == 1 && File.ReadAllBytes(result).SequenceEqual(bytes), "one fetch, byte-identical FLAC");
            Check(!downloads.List().Contains("private"), "offline index excludes signed URL");
        }
        Check(!File.Exists(new Uri(source).LocalPath), "last reference releases the temporary stream");
        for (int i = 0; i < 2; i++)
        {
            try { save.Retain(); throw new Exception("Retained a released stream."); }
            catch (ObjectDisposedException) { }
        }
    }

    internal static async Task Run()
    {
        using var body = new Body([1, 2, 3], 0);
        var server = new Server(body);
        using var http = new HttpClient(server);
        await Reject("http://test.invalid/private", http);
        await Reject("https://music.apple.com/th/song/private/12", http);
        Check(server.Requests == 0, "reject invalid URLs before network");
        await Reject("https://test.invalid/fail?token=private", http);
        using var cancel = new CancellationTokenSource();
        var open = LosslessTrack.Open(Link, cancel.Token, http);
        await body.Waiting.Task.WaitAsync(TimeSpan.FromSeconds(5));
        cancel.Cancel();
        await Cancelled(open);

        if (!File.Exists("/usr/bin/ffmpeg") || !File.Exists("/usr/bin/ffprobe"))
        {
            Console.WriteLine("Skipping lossless fixtures. Install ffmpeg and ffprobe under /usr/bin.");
            return;
        }
        var dir = Directory.CreateTempSubdirectory("pear-lossless-");
        try
        {
            string PathOf(string name) => Path.Combine(dir.FullName, name);
            string Url(string name) => new Uri(PathOf(name)).AbsoluteUri;
            var info = new ProcessStartInfo("/usr/bin/ffmpeg") { WorkingDirectory = dir.FullName, UseShellExecute = false };
            info.Environment.Remove("FFREPORT");
            foreach (var arg in new[] {
                "-nostdin", "-v", "error", "-f", "lavfi", "-i", "anoisesrc=r=96000:d=4:seed=1",
                "-c:a", "flac", "-sample_fmt", "s32", "source.flac",
                "-t", "0.2", "-c:a", "pcm_s16le", "source.wav",
                "-t", "0.2", "-c:a", "alac", "-sample_fmt", "s32p", "-metadata", "title=Example", "source.m4a",
                "-t", "0.2", "-c:a", "aac", "private.m4a"
            }) info.ArgumentList.Add(arg);
            using var tool = Process.Start(info)!;
            await tool.WaitForExitAsync();
            Check(tool.ExitCode == 0, "synthetic audio fixtures");

            using var alac = await LosslessTrack.Open(Url("source.m4a"), default);
            Check(alac.Codec == "ALAC" && alac.Demuxer == "mov" && alac.Bits == 24 && alac.Name == "Example",
                "Apple Lossless in M4A");
            using var wav = await LosslessTrack.Open(Url("source.wav"), default);
            Check(wav.Codec == "PCM WAV" && wav.Bits == 16 && await wav.FileForSave(default) == Url("source.wav"),
                "local PCM needs no transfer");
            await Reject(Url("private.m4a"), http);
            File.Copy(PathOf("source.wav"), PathOf("private.flac"));
            await Reject(Url("private.flac"), http);
            await StreamAndSave(dir.FullName, File.ReadAllBytes(PathOf("source.flac")));
        }
        finally { dir.Delete(true); }
    }
}
