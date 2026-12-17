// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using Tmds.DBus;

namespace PearMusic;

internal static class AirPlay
{
    internal const string Dependencies = "AirPlay needs PipeWire Pulse, pw-cli, pactl, setpriv and a running Avahi daemon. " +
        "On Arch install pipewire-zeroconf, avahi, libpulse and util-linux. " +
        "On Debian install libpipewire-0.3-modules, pipewire-bin, avahi-daemon, pulseaudio-utils and util-linux.";

    private const string Discover = "libpipewire-module-raop-discover";
    private const string Sink = "libpipewire-module-raop-sink";
    private const string ArchModules = "/usr/lib/pipewire-0.3";

    internal static bool Receiver(SpatialOutput.Destination? d) => d is { Network: true } &&
        (d.Name.StartsWith("raop_sink.", StringComparison.OrdinalIgnoreCase) ||
         d.Name.StartsWith("raop_output.", StringComparison.OrdinalIgnoreCase));

    // A manually provisioned per-app module pair is valid only for the
    // exact Arch package build (including epoch and release) it came from.
    internal static string? PrivateModules(string root, string versions)
    {
        var rows = versions.Split('\n', StringSplitOptions.RemoveEmptyEntries);
        if (rows.Length != 3 || !rows[0].StartsWith("pipewire ", StringComparison.Ordinal)) return null;
        var version = rows[0]["pipewire ".Length..];
        if (version.Length is < 1 or > 80 || !version.Any(char.IsAsciiDigit) ||
            version.Any(c => !char.IsAsciiLetterOrDigit(c) && c is not ('.' or ':' or '+' or '-' or '_')) ||
            rows[1] != "pipewire-audio " + version || rows[2] != "libpipewire " + version ||
            !Path.IsPathFullyQualified(root) || root.Contains(':')) return null;
        string directory = Path.Combine(root, version.Replace(':', '_'));
        if (!Directory.Exists(directory) || new DirectoryInfo(root).LinkTarget != null ||
            new DirectoryInfo(directory).LinkTarget != null) return null;
        foreach (string name in new[] { Discover, Sink })
        {
            var library = new FileInfo(Path.Combine(directory, name + ".so"));
            if (!library.Exists || library.LinkTarget != null || library.Length == 0) return null;
        }
        return directory;
    }

    private static async Task<string?> ModulePath()
    {
        if (!string.IsNullOrEmpty(Environment.GetEnvironmentVariable("PIPEWIRE_MODULE_DIR")) ||
            !File.Exists("/usr/bin/pacman") || File.Exists(Path.Combine(ArchModules, Discover + ".so")) ||
            File.Exists(Path.Combine(ArchModules, Sink + ".so"))) return null;
        var root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "pear-music", "pipewire");
        if (!Directory.Exists(root)) return null;
        var query = new ProcessStartInfo("/usr/bin/pacman")
        {
            UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true,
            ArgumentList = { "-Q", "pipewire", "pipewire-audio", "libpipewire" }
        };
        using var lookup = Process.Start(query) ?? throw new IOException();
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(3));
        try
        {
            var versions = await lookup.StandardOutput.ReadToEndAsync(timeout.Token);
            await lookup.WaitForExitAsync(timeout.Token);
            if (lookup.ExitCode != 0) return null;
            return PrivateModules(root, versions);
        }
        finally { if (!lookup.HasExited) lookup.Kill(); }
    }

    // -m keeps the local module alive until this child exits. No server
    // module, default-device change, or audio capture is involved.
    internal static ProcessStartInfo Command(string? modules)
    {
        const string rules = """{ stream.rules = [ { matches = [ { raop.ip = "~.*" } ] actions = { create-stream = { stream.props = { node.virtual = true priority.session = 0 } } } } ] }""";
        var command = new ProcessStartInfo("setpriv")
        {
            UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true,
            ArgumentList = { "--pdeathsig", "TERM", "pw-cli", "-m", "load-module", Discover, rules }
        };
        command.Environment["LC_ALL"] = "C";
        if (modules != null) command.Environment["PIPEWIRE_MODULE_DIR"] = ArchModules + ":" + modules;
        return command;
    }

    internal static async Task<ProcessStartInfo> Prepare()
    {
        if (!await Connection.System.IsServiceActiveAsync("org.freedesktop.Avahi").WaitAsync(TimeSpan.FromSeconds(3)))
            throw new InvalidOperationException("Start avahi-daemon before discovery. The package is avahi on Arch and avahi-daemon on Debian.");
        return Command(await ModulePath());
    }

    // pw-cli can stay alive after a failed command. Watch both the command
    // output and the PipeWire log without treating a single EOF as an exit.
    internal static async Task Monitor(TextReader output, TextReader errors)
    {
        using var stop = new CancellationTokenSource();
        async Task Read(TextReader reader)
        {
            try
            {
                while (await reader.ReadLineAsync(stop.Token).ConfigureAwait(false) is { } line)
                    if (LoadFailed(line)) { stop.Cancel(); return; }
            }
            catch (OperationCanceledException) when (stop.IsCancellationRequested) { }
            catch { stop.Cancel(); throw; }
        }
        await Task.WhenAll(Read(output), Read(errors)).ConfigureAwait(false);
    }

    internal static bool LoadFailed(string line) => line.AsSpan().TrimStart().StartsWith("Error:", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("Could not load module", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("can't make browser", StringComparison.OrdinalIgnoreCase) ||
        line.Contains("Can't load module", StringComparison.OrdinalIgnoreCase);
}
