// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Numerics;

namespace PearMusic;

internal static class StudioMonitor
{
    internal static string Sink(string monitor)
    {
        const string prefix = "pear-", suffix = ".monitor";
        if (monitor.Length != prefix.Length + 32 + suffix.Length ||
            !monitor.StartsWith(prefix, StringComparison.Ordinal) || !monitor.EndsWith(suffix, StringComparison.Ordinal) ||
            !Guid.TryParseExact(monitor.AsSpan(prefix.Length, 32), "N", out _)) throw new InvalidDataException();
        return monitor[..^suffix.Length];
    }

    // Keep the capture node unlinked until explicit links to both ports of
    // Pear's private filter are made. Never ask for the default source.
    internal static ProcessStartInfo Capture(string name)
    {
        var options = new ProcessStartInfo("/usr/bin/setpriv")
        {
            UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true
        };
        foreach (string arg in new[] { "--pdeathsig", "TERM", "/usr/bin/pw-cat", "--record", "--raw",
            "--target=0", "--format=s16", "--rate=48000", "--channels=2", "--channel-map=FL,FR",
            "--properties={ node.name = " + name + " node.autoconnect = false node.dont-fallback = true " +
                "node.dont-move = true node.dont-reconnect = true stream.capture.sink = true }", "-" })
            options.ArgumentList.Add(arg);
        return options;
    }

    private static void Stop(Process process)
    {
        try { if (!process.HasExited) process.Kill(); }
        catch (Exception e) when (e is InvalidOperationException or System.ComponentModel.Win32Exception) { }
    }

    internal static async Task Link(string from, string to, CancellationToken token)
    {
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(token);
        timeout.CancelAfter(TimeSpan.FromSeconds(2));
        var info = new ProcessStartInfo("/usr/bin/pw-link")
        {
            UseShellExecute = false, RedirectStandardError = true, RedirectStandardOutput = true,
            ArgumentList = { from, to }
        };
        for (int attempt = 0; attempt < 25; attempt++)
        {
            timeout.Token.ThrowIfCancellationRequested();
            using var link = Process.Start(info) ?? throw new IOException();
            try
            {
                await link.WaitForExitAsync(timeout.Token).ConfigureAwait(false);
                if (link.ExitCode == 0) return;
            }
            finally { Stop(link); }
            await Task.Delay(60, timeout.Token).ConfigureAwait(false);
        }
        throw new IOException();
    }

    internal static async Task Listen(string monitor, Action<double[]> update, CancellationToken token)
    {
        string sink = Sink(monitor);
        string client = "pear-meter-" + Guid.NewGuid().ToString("N");
        using var reader = Process.Start(Capture(client)) ?? throw new IOException();
        using var release = token.Register(() => Stop(reader));
        try
        {
            _ = reader.StandardError.BaseStream.CopyToAsync(Stream.Null);
            foreach (var side in new[] { "FL", "FR" })
                await Link(sink + ":monitor_" + side, client + ":input_" + side, token).ConfigureAwait(false);
            var input = new byte[4096 * 4];
            var scratch = new Complex[4096];
            while (!token.IsCancellationRequested)
            {
                await reader.StandardOutput.BaseStream.ReadExactlyAsync(input, token).ConfigureAwait(false);
                var spectrum = new double[28];
                Studio.Spectrum(input, scratch, spectrum);
                update(spectrum);
            }
        }
        finally { Stop(reader); }
    }
}
