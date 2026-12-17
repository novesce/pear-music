// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json;
using System.Text.Json.Nodes;
using PearMusic;

internal static class FirefoxRuntimeTests
{
    internal static void Run()
    {
        const string runtime = "/data/pear-music/gecko/current/firefox";
        const string nightly = "/usr/bin/firefox-nightly", opt = "/opt/firefox-nightly/firefox";
        const string stable = "/usr/bin/firefox", esr = "/usr/bin/firefox-esr";
        var installed = new HashSet<string> { stable, esr, nightly, opt, runtime, "/custom/firefox" };
        (string Executable, string Name, string Profile)? Resolve(string? path = null) =>
            MusicSurface.ResolveFirefox(path, runtime, installed.Contains);

        if (Resolve() != (runtime, "Firefox Nightly", "firefox-nightly") || Resolve("") != Resolve())
            throw new Exception("Prefer the private Gecko runtime before system installations.");
        if (Resolve(stable) != (stable, "Firefox", "firefox") || Resolve(opt)?.Profile != "firefox-nightly" ||
            Resolve("/custom/firefox")?.Executable != "/custom/firefox")
            throw new Exception("An explicit browser must override the private runtime.");
        if (Resolve("firefox") != null || Resolve("/missing/firefox") != null)
            throw new Exception("A bad override must fail without using a different browser.");

        installed.Remove(runtime);
        if (Resolve() != (nightly, "Firefox Nightly", "firefox-nightly"))
            throw new Exception("Prefer installed Nightly when the private runtime is absent.");
        installed.Remove(nightly);
        if (Resolve() != (opt, "Firefox Nightly", "firefox-nightly"))
            throw new Exception("Detect Mozilla's optional Nightly directory.");
        installed.Remove(opt);
        if (Resolve() != (stable, "Firefox", "firefox"))
            throw new Exception("Stable Firefox keeps its original profile.");
        installed.Remove(stable);
        if (Resolve() != (esr, "Firefox ESR", "firefox"))
            throw new Exception("Support a system with only Firefox ESR.");
        installed.Remove(esr);
        if (Resolve() != null)
            throw new Exception("Do not discover browsers outside known install locations.");

        ProtocolBuffers();
        CommandAllocations();
    }

    private static void ProtocolBuffers()
    {
        var command = new FirefoxConnection.CommandBuffer();
        var receive = new FirefoxConnection.MessageBuffer();
        int initial = receive.Remaining.Length;
        var args = new { expression = "เพลง \"🎵\"\n" + new string('x', 100_000), awaitPromise = true };
        var encoded = command.Encode(42, "script.evaluate", args);
        var expected = JsonSerializer.SerializeToUtf8Bytes(new { id = 42, method = "script.evaluate", @params = args });
        if (!encoded.Span.SequenceEqual(expected)) throw new Exception("Changed WebDriver encoding.");
        var next = encoded;
        while (!next.IsEmpty)
        {
            int count = Math.Min(next.Length, receive.Remaining.Length);
            next[..count].CopyTo(receive.Remaining);
            if (receive.Append(count, false) != null) throw new Exception("Parsed a partial WebDriver message.");
            next = next[count..];
        }
        var reply = receive.Append(0, true)!.Value;
        command.Clear();
        if (encoded.Span.ContainsAnyExcept((byte)0) || receive.Remaining.Length != initial)
            throw new Exception("Retained WebDriver output or oversized input buffer.");

        var small = command.Encode(43, "browser.close", null);
        small.CopyTo(receive.Remaining);
        var latest = receive.Append(small.Length, true)!.Value;
        command.Clear();
        if (latest.GetProperty("id").GetInt32() != 43 || latest.GetProperty("params").GetRawText() != "{}" ||
            receive.Remaining.Span[..small.Length].ContainsAnyExcept((byte)0) ||
            (string?)JsonObject.Create(reply.GetProperty("params"))!["expression"] != args.expression)
            throw new Exception("WebDriver replies must survive buffer reuse.");
    }

    private static void CommandAllocations()
    {
        // Compare just the WebDriver envelope with the same cached poll input.
        const string method = "script.evaluate";
        object args = new
        {
            target = new { context = "50938110-9c2a-46cd-82a5-fc14061dd592", sandbox = "Pear.Transport" },
            awaitPromise = true, userActivation = true,
            expression = "(location.origin === 'https://music.apple.com' && window === window.top) ? Promise.resolve((\n" +
                         "globalThis.pear?.read(0.75,false,1)\n)).then(value => JSON.stringify(value)) : null"
        };
        var command = new FirefoxConnection.CommandBuffer();
        object cached = JsonSerializer.SerializeToElement(args);
        var expected = JsonSerializer.SerializeToUtf8Bytes(new { id = 1, method, @params = args });
        if (!command.Encode(1, method, cached).Span.SequenceEqual(expected))
            throw new Exception("Caching a read changed the WebDriver command.");
        command.Clear();
        long Measure(bool reuse, int count)
        {
            long start = GC.GetAllocatedBytesForCurrentThread();
            for (int id = 1; id <= count; id++)
            {
                if (reuse)
                {
                    command.Encode(id, method, cached);
                    command.Clear();
                }
                else _ = JsonSerializer.SerializeToUtf8Bytes(new { id, method, @params = args });
            }
            return GC.GetAllocatedBytesForCurrentThread() - start;
        }
        Measure(false, 100);
        Measure(true, 100);
        long original = Measure(false, 1000), reused = Measure(true, 1000);
        Console.WriteLine($"Encoding 1000 WebDriver commands allocated {original} bytes originally and {reused} with reuse.");
        if (reused >= original) throw new Exception("WebDriver command buffers no longer reduce allocations.");
    }
}
