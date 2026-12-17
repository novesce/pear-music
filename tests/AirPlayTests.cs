// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using PearMusic;

internal static class AirPlayTests
{
    internal static void Run()
    {
        var devices = SpatialOutput.Outputs("""
            [{"index":1,"name":"raop_sink.studio.local.127.0.0.1.30003","description":"Studio"},
             {"index":2,"name":"raop_output.Room.local.7000","description":"Living room"},
             {"index":3,"name":"tunnel.external","description":"Laptop"},
             {"index":4,"name":"pearcast-8041c","description":"TV"},
             {"index":5,"name":"raop_sink.bad name","description":"Malformed"}]
            """);
        if (devices.Count != 4 || !devices.Where(AirPlay.Receiver).Select(d => d.Index).Order().SequenceEqual([1u, 2u]) ||
            AirPlay.Receiver(null)) throw new Exception("Receiver identification must respect the output picker.");
        var command = AirPlay.Command(null);
        if (command.UseShellExecute || command.FileName != "setpriv" ||
            !command.ArgumentList.Take(6).SequenceEqual(["--pdeathsig", "TERM", "pw-cli", "-m", "load-module", "libpipewire-module-raop-discover"]) ||
            command.ArgumentList.Count != 7 || !command.ArgumentList[6].Contains("priority.session = 0") ||
            !command.ArgumentList[6].Contains("node.virtual = true"))
            throw new Exception("Discover only through a session-bound child at low priority.");
        if (!AirPlay.LoadFailed("Error: \"Could not load module\"") || !AirPlay.LoadFailed("can't make browser for _raop._tcp") ||
            AirPlay.LoadFailed("sess.latency.msec should be an integer multiple of rtp.ptime"))
            throw new Exception("Distinguish module errors from harmless warnings.");
        // Simulate a stuck pw-cli with its other pipe still open.
        if (OperatingSystem.IsLinux())
        {
            foreach (bool onOutput in new[] { false, true })
            {
                var start = new ProcessStartInfo("/bin/sh")
                {
                    UseShellExecute = false, RedirectStandardInput = true, RedirectStandardError = true, RedirectStandardOutput = true,
                    ArgumentList = { "-c", onOutput ? "echo '  error: module unavailable'; read line" :
                        "echo '  error: module unavailable' >&2; read line" }
                };
                using var child = Process.Start(start) ?? throw new IOException();
                try
                {
                    AirPlay.Monitor(child.StandardOutput, child.StandardError)
                        .WaitAsync(TimeSpan.FromSeconds(2)).GetAwaiter().GetResult();
                    if (child.HasExited) throw new Exception("The simulated discovery process should still be running.");
                }
                finally { if (!child.HasExited) child.Kill(); }
            }
        }

        var root = Directory.CreateTempSubdirectory("pear-raop-");
        try
        {
            const string versions = "pipewire 1:1.6.12-1\npipewire-audio 1:1.6.12-1\nlibpipewire 1:1.6.12-1\n";
            string path = Directory.CreateDirectory(Path.Combine(root.FullName, "1_1.6.12-1")).FullName;
            var discover = Path.Combine(path, "libpipewire-module-raop-discover.so");
            var sink = Path.Combine(path, "libpipewire-module-raop-sink.so");
            File.WriteAllText(discover, "fake module");
            if (AirPlay.PrivateModules(root.FullName, versions) != null) throw new Exception("Missing sink module.");
            File.WriteAllText(sink, "fake module");
            var before = Environment.GetEnvironmentVariable("PIPEWIRE_MODULE_DIR");
            if (AirPlay.PrivateModules(root.FullName, versions) != path ||
                AirPlay.Command(path).Environment["PIPEWIRE_MODULE_DIR"] != "/usr/lib/pipewire-0.3:" + path ||
                Environment.GetEnvironmentVariable("PIPEWIRE_MODULE_DIR") != before)
                throw new Exception("Private modules must be scoped to the child process.");
            foreach (var invalid in new[] { "", versions.Replace("1.6.12-1", "1.6.12-2"), versions.Replace("libpipewire 1:", "libpipewire 2:"),
                versions.Replace("1:1.6.12-1", "../outside"), versions + "extra" })
                if (AirPlay.PrivateModules(root.FullName, invalid) != null)
                    throw new Exception("Mismatched or unsafe private module path.");
            if (OperatingSystem.IsLinux())
            {
                File.Delete(sink);
                File.CreateSymbolicLink(sink, discover);
                if (AirPlay.PrivateModules(root.FullName, versions) != null)
                    throw new Exception("A symlink must not substitute a library.");
            }
        }
        finally { root.Delete(true); }
    }
}
