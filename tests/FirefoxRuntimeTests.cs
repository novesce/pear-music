// SPDX-License-Identifier: GPL-3.0-only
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
    }
}
