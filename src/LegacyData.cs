// SPDX-License-Identifier: GPL-3.0-only
using System.Runtime.InteropServices;

namespace PearMusic;

// Keep persistent identifiers here. A renamed profile stays on the same
// filesystem, with its original permissions, Firefox locks and relative links.
internal static class LegacyData
{
    internal const string LegacyId = "girlie-music";
    internal const string LegacyName = "Girlie Music";
    internal const string LegacyIndex = ".girlie-tracks.json";
    internal const string CurrentId = "pear-music";
    internal const string CurrentName = "Pear Music";

    private static string PathOf(Environment.SpecialFolder folder) =>
        Environment.GetFolderPath(folder, Environment.SpecialFolderOption.DoNotVerify);

    // The command-line installer may run before the first desktop launch.
    internal static void PrepareRuntime() => Move(PathOf(Environment.SpecialFolder.LocalApplicationData), LegacyId, CurrentId);

    internal static void Prepare()
    {
        if (!OperatingSystem.IsLinux()) return;
        if (Environment.GetEnvironmentVariable("PEAR_FIREFOX") == null &&
            Environment.GetEnvironmentVariable("GIRLIE_FIREFOX") is { Length: > 0 } firefox)
            Environment.SetEnvironmentVariable("PEAR_FIREFOX", firefox);

        string music = PathOf(Environment.SpecialFolder.MyMusic);
        if (!Path.IsPathFullyQualified(music))
            music = Path.Combine(PathOf(Environment.SpecialFolder.UserProfile), "Music");
        Migrate(PathOf(Environment.SpecialFolder.ApplicationData),
            PathOf(Environment.SpecialFolder.LocalApplicationData),
            Path.GetDirectoryName(Catalog.CacheDirectory())!, music);
    }

    internal static void Migrate(string config, string data, string cache, string music)
    {
        bool known = Directory.Exists(Path.Combine(config, LegacyId)) || Directory.Exists(Path.Combine(data, LegacyId));
        Move(config, LegacyId, CurrentId);
        Move(data, LegacyId, CurrentId);
        Move(cache, LegacyId, CurrentId);
        Move(music, LegacyName, CurrentName, downloads: true, known);
    }

    // Directory.Move can replace an empty directory in a concurrent startup
    // race on Unix. Never replace the destination, even if it is an empty
    // folder, a dangling symlink or another copy starting for the first time.
    [DllImport("libc", SetLastError = true)]
    private static extern int renameat2(int oldDir, string oldPath, int newDir, string newPath, uint flags);

    private static void Move(string root, string from, string to, bool downloads = false, bool known = false)
    {
        const int cwd = -100; // AT_FDCWD
        const uint noReplace = 1; // RENAME_NOREPLACE
        if (!OperatingSystem.IsLinux() || !Path.IsPathFullyQualified(root)) return;
        var old = new DirectoryInfo(Path.Combine(root, from));
        var next = new DirectoryInfo(Path.Combine(root, to));
        try
        {
            if (!old.Exists || old.LinkTarget != null || next.Exists || next.LinkTarget != null ||
                File.Exists(next.FullName) || File.GetUnixFileMode(root).HasFlag(UnixFileMode.OtherWrite)) return;
            // A similarly named personal music folder may be unrelated.
            if (downloads && !old.EnumerateFiles().Any(f => f.LinkTarget == null &&
                (f.Name == LegacyIndex || (known && f.Extension.Equals(".flac", StringComparison.OrdinalIgnoreCase))))) return;
            if (renameat2(cwd, old.FullName, cwd, next.FullName, noReplace) != 0)
            {
                if (Marshal.GetLastPInvokeError() == 17) return; // EEXIST, competing startup won
                throw new IOException();
            }
            // A relative alias keeps previously stored absolute paths and
            // older launchers working. Never follow or replace an existing link.
            Directory.CreateSymbolicLink(old.FullName, to);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or EntryPointNotFoundException)
        {
            Console.Error.WriteLine($"Could not finish moving {from} to {to}. Check the two folders before saving changes.");
        }
    }
}
