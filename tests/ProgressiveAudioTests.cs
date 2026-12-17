// SPDX-License-Identifier: GPL-3.0-only
namespace PearMusic;

internal static class ProgressiveAudioTests
{
    private const int First = 256 * 1024;

    // A network response with the tail held back until the test releases it.
    private sealed class Partial(byte[] contents) : MemoryStream(contents)
    {
        public readonly TaskCompletionSource Release = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public override async ValueTask<int> ReadAsync(Memory<byte> buffer, CancellationToken token = default)
        {
            if (Position >= First) await Release.Task.WaitAsync(token);
            return await base.ReadAsync(buffer, token);
        }
    }

    private static void Check(bool condition, string name)
    {
        if (!condition) throw new Exception("Progressive audio check failed: " + name);
    }

    private static async Task Expect<T>(Task task) where T : Exception
    {
        try { await task.WaitAsync(TimeSpan.FromSeconds(5)); }
        catch (T) { return; }
        throw new Exception("Expected " + typeof(T).Name);
    }

    public static async Task Run()
    {
        byte[] bytes = new byte[First + 9000];
        new Random(134).NextBytes(bytes);
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(10));
        var token = timeout.Token;
        byte[] tail = new byte[40], head = new byte[32];
        string path;
        using (var body = new Partial(bytes))
        using (var audio = new ProgressiveAudio())
        {
            path = audio.Path;
            if (OperatingSystem.IsLinux()) Check(File.GetUnixFileMode(path) ==
                (UnixFileMode.UserRead | UnixFileMode.UserWrite), "private staging file");
            var pump = audio.Pump(body, null, token);
            await audio.Ready(token);
            Check(!pump.IsCompleted && audio.Length == -1 && new FileInfo(path).Length == First,
                "probe before end of an unknown-length body");
            Check(audio.Read(First - 9, head, head.Length, token) == 9 &&
                head.AsSpan(0, 9).SequenceEqual(bytes.AsSpan(First - 9, 9)), "return an available prefix");
            var future = Task.Run(() => audio.Read(First + 2, tail, tail.Length, token));
            using var cancel = CancellationTokenSource.CreateLinkedTokenSource(token);
            var blocked = Task.Run(() => audio.Read(First, head, 1, cancel.Token));
            await Task.Delay(30, token);
            Check(!future.IsCompleted && !blocked.IsCompleted, "wait at the frontier and after seeking ahead");
            cancel.Cancel();
            await Expect<OperationCanceledException>(blocked);
            Check(!future.IsCompleted && audio.Read(0, head, head.Length, token) == head.Length &&
                head.AsSpan().SequenceEqual(bytes.AsSpan(0, head.Length)), "cancel only one reader");
            body.Release.SetResult();
            Check(await future.WaitAsync(token) == tail.Length &&
                tail.AsSpan().SequenceEqual(bytes.AsSpan(First + 2, tail.Length)), "forward seek resumes");
            await pump.WaitAsync(token);
            Check(audio.Length == bytes.Length && audio.Read(bytes.Length, head, 1, token) == 0, "final size and EOF");
        }
        Check(!File.Exists(path), "remove temporary audio");
        using (var shortBody = new MemoryStream(head))
        using (var audio = new ProgressiveAudio())
        {
            await audio.Pump(shortBody, head.Length, token);
            await audio.Ready(token);
            Check(audio.Length == head.Length && audio.Read(0, tail, tail.Length, token) == head.Length,
                "short body ready on completion");
        }
        foreach (long size in new long[] { 0, head.Length - 1, head.Length + 1, Downloads.MaxInput + 1 })
        {
            using var body = new MemoryStream(head);
            using var audio = new ProgressiveAudio();
            await Expect<InvalidDataException>(audio.Pump(body, size, token));
            await Expect<InvalidDataException>(audio.Ready(token));
        }
        using (var body = new Partial(bytes))
        using (var audio = new ProgressiveAudio())
        {
            var pump = audio.Pump(body, bytes.Length + 1, token);
            await audio.Ready(token);
            Check(audio.Length == bytes.Length + 1, "advertised size during playback");
            var read = Task.Run(() => audio.Read(bytes.Length, head, 1, token));
            body.Release.SetResult();
            await Expect<InvalidDataException>(pump);
            await Expect<InvalidDataException>(read);
        }
        using (var body = new Partial(bytes))
        using (var audio = new ProgressiveAudio())
        using (var cancel = CancellationTokenSource.CreateLinkedTokenSource(token))
        {
            var pump = audio.Pump(body, bytes.Length, cancel.Token);
            await audio.Ready(token);
            var blocked = Task.Run(() => audio.Read(First, head, 1, token));
            cancel.Cancel();
            await Expect<OperationCanceledException>(pump);
            await Expect<OperationCanceledException>(blocked);
            Check(audio.Completed.IsCanceled, "abort transfer and signal its readers");
        }
        using (var body = new Partial(bytes))
        using (var audio = new ProgressiveAudio())
        {
            var pump = audio.Pump(body, bytes.Length, token);
            await audio.Ready(token);
            var blocked = Task.Run(() => audio.Read(First, head, 1, token));
            audio.Dispose();
            await Expect<ObjectDisposedException>(blocked);
            await Expect<OperationCanceledException>(pump);
            Check(!File.Exists(audio.Path), "abort removes temporary audio");
        }
    }
}
