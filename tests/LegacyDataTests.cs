// SPDX-License-Identifier: GPL-3.0-only
namespace PearMusic;

internal static class LegacyDataTests
{
    private static void Check(bool ok, string detail)
    {
        if (!ok) throw new Exception("Profile migration failed. " + detail);
    }

    internal static void Run()
    {
        if (!OperatingSystem.IsLinux()) return;
        var temp = Directory.CreateTempSubdirectory("pear-migration-");
        try
        {
            string PathIn(params string[] names) => Path.Combine([temp.FullName, .. names]);
            string Make(params string[] names) => Directory.CreateDirectory(PathIn(names)).FullName;
            string old = LegacyData.LegacyId, current = LegacyData.CurrentId;
            string config = Make("config"), data = Make("data"), cache = Make("cache"), music = Make("music");
            void RunMigration() => LegacyData.Migrate(config, data, cache, music);

            RunMigration();
            Check(!Directory.EnumerateFileSystemEntries(data).Any(), "Fresh installs should create no aliases.");
            var legacy = Make("config", old);
            File.WriteAllText(Path.Combine(legacy, "preferences.json"), """{"market":"th"}""");
            File.WriteAllText(Path.Combine(legacy, "api-keyring"), "");
            File.WriteAllText(Path.Combine(legacy, "lastfm-keyring"), "paused");
            var profile = Make("data", old, "firefox-nightly");
            const UnixFileMode owner = UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute;
            File.SetUnixFileMode(profile, owner);
            File.WriteAllText(Path.Combine(profile, "user.js"), "// keep");
            File.WriteAllText(Path.Combine(Make("data", old, "cider-plugins"), "settings"), "offline");
            File.WriteAllText(Path.Combine(Make("data", old, "gecko", "releases", "123"), "firefox"), "stub");
            Directory.CreateSymbolicLink(PathIn("data", old, "gecko", "current"), "releases/123");
            File.WriteAllText(Path.Combine(Make("cache", old), "chart"), "public");
            File.WriteAllText(Path.Combine(Make("music", LegacyData.LegacyName), "song.flac"), "fixture");
            RunMigration();
            RunMigration();
            foreach (var area in new[] {config, data, cache})
                Check(new DirectoryInfo(Path.Combine(area, old)).LinkTarget == current &&
                    new DirectoryInfo(Path.Combine(area, current)).LinkTarget == null,
                    "Expected a relative alias to the real upgraded directory.");
            Check(File.ReadAllText(PathIn("data", current, "firefox-nightly", "user.js")) == "// keep" &&
                File.GetUnixFileMode(PathIn("data", current, "firefox-nightly")) == owner &&
                File.ReadAllText(PathIn("data", current, "gecko", "current", "firefox")) == "stub" &&
                File.ReadAllText(PathIn("data", current, "cider-plugins", "settings")) == "offline",
                "Private runtime, profile permissions and plugins should survive.");
            Check(File.Exists(PathIn("music", LegacyData.CurrentName, "song.flac")) &&
                File.Exists(PathIn("music", LegacyData.LegacyName, "song.flac")), "Old download paths should resolve.");
            File.WriteAllText(PathIn("config", current, "preferences.json"), "changed");
            Check(File.ReadAllText(PathIn("config", old, "preferences.json")) == "changed", "Aliases must share data.");

            // Inspect command arguments only. No keyring or actual profile is accessed.
            var dir = PathIn("config", current);
            foreach (var marker in new[] { "api-keyring", "lastfm-keyring" })
            {
                var store = new DesktopSecret("fixture", "Fixture", marker, dir);
                Check(store.Saved, "Legacy marker missing.");
                foreach (var action in new[] { "store", "lookup", "clear" })
                    Check(store.Command(action).ArgumentList[^3] == old, "Legacy keyring scope changed.");
            }
            var fresh = new DesktopSecret("fixture", "Fixture", "new-keyring", dir);
            Check(!fresh.Saved && fresh.Command("store").ArgumentList[^3] == current, "Unexpected legacy scope.");
            File.CreateSymbolicLink(Path.Combine(dir, "unsafe-keyring"), "api-keyring");
            Check(!new DesktopSecret("fixture", "Fixture", "unsafe-keyring", dir).Saved,
                "A linked marker cannot opt into credential restore.");

            config = Make("conflicting");
            data = Make("linked");
            cache = Make("occupied");
            music = Make("unrelated");
            Make("conflicting", current);
            File.WriteAllText(Path.Combine(Make("conflicting", old), "keep"), "old");
            Directory.CreateSymbolicLink(Path.Combine(data, old), legacy);
            Directory.CreateSymbolicLink(Path.Combine(cache, current), "missing");
            Make("occupied", old);
            File.WriteAllText(Path.Combine(Make("unrelated", LegacyData.LegacyName), "notes.txt"), "personal");
            RunMigration();
            Check(!Directory.EnumerateFileSystemEntries(Path.Combine(config, current)).Any() &&
                File.ReadAllText(Path.Combine(config, old, "keep")) == "old", "Existing directories must stay separate.");
            Check(!Directory.Exists(Path.Combine(data, current)) && new DirectoryInfo(Path.Combine(data, old)).LinkTarget == legacy,
                "A linked source must stay untouched.");
            Check(new DirectoryInfo(Path.Combine(cache, current)).LinkTarget == "missing" &&
                new DirectoryInfo(Path.Combine(cache, old)).LinkTarget == null, "Do not replace a dangling destination.");
            Check(!Directory.Exists(Path.Combine(music, LegacyData.CurrentName)), "Unrelated personal folder moved.");
        }
        finally { temp.Delete(true); }
    }
}
