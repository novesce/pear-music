// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;

namespace PearMusic;

// Opt-in user units. Use the stable launcher path, never the executable in
// a versioned release directory or a shell command assembled from user input.
internal static class GeckoSchedule
{
    private const string Name = "pear-music-gecko-update";
    private const string Header = "# Managed by Pear Music. Private Firefox Nightly updates.";
    private const string Timer = Name + ".timer";
    private const string Service = Name + ".service";
    private static string DirectoryPath => Path.Combine(Environment.GetFolderPath(
        Environment.SpecialFolder.ApplicationData, Environment.SpecialFolderOption.DoNotVerify), "systemd", "user");
    private static string UserLauncher => Path.Combine(Environment.GetFolderPath(
        Environment.SpecialFolder.UserProfile), ".local", "bin", "pear-music");
    internal static bool Enabled => File.Exists(Path.Combine(DirectoryPath, "timers.target.wants", Timer));

    internal const string TimerContents = $"""
        {Header}
        [Unit]
        Description=Check Pear Music's private Firefox Nightly on the first of each month

        [Timer]
        OnCalendar=*-*-01 00:00:00
        AccuracySec=1min
        Persistent=true
        Unit={Service}

        [Install]
        WantedBy=timers.target

        """;

    internal static string ServiceContents(bool userInstall)
    {
        var launcher = userInstall ? "%h/.local/bin/pear-music" : "/usr/bin/pear-music";
        return $"""
            {Header}
            [Unit]
            Description=Update the private Firefox Nightly runtime for Pear Music
            ConditionFileIsExecutable={launcher}
            StartLimitIntervalSec=12h
            StartLimitBurst=4

            [Service]
            Type=oneshot
            ExecStart="{launcher}" --scheduled-gecko
            TimeoutStartSec=12min
            Restart=on-failure
            RestartSec=30min
            UMask=0077
            Nice=10
            IOSchedulingClass=idle
            NoNewPrivileges=yes

            """;
    }

    internal static bool IsManaged(string path)
    {
        var file = new FileInfo(path);
        if (file.LinkTarget != null || Directory.Exists(path)) return false;
        return !file.Exists || (file.Length < 8192 && File.ReadLines(path).FirstOrDefault() == Header);
    }

    private const string OldName = "girlie-music-gecko-update";

    internal static bool CanMigrate(string dir)
    {
        // Only inherit an enabled pair of unmodified, app-generated units.
        // Never take over a custom timer or undo a Pear user's opt-out.
        string Old(string text) => text.Replace("Pear Music", "Girlie Music").Replace("pear-music", "girlie-music");
        bool Matches(string unit, string text)
        {
            var file = new FileInfo(Path.Combine(dir, unit));
            return file.LinkTarget == null && file.Exists && file.Length < 8192 &&
                File.ReadAllText(file.FullName) == Old(text);
        }

        var enabled = new FileInfo(Path.Combine(dir, "timers.target.wants", OldName + ".timer"));
        if (enabled.LinkTarget == null || enabled.ResolveLinkTarget(true)?.FullName != Path.Combine(dir, OldName + ".timer"))
            return false;
        return !Path.Exists(Path.Combine(dir, Timer)) && !Path.Exists(Path.Combine(dir, Service)) &&
            Matches(OldName + ".timer", TimerContents) &&
            (Matches(OldName + ".service", ServiceContents(true)) || Matches(OldName + ".service", ServiceContents(false)));
    }

    internal static async Task MigrateLegacyAsync()
    {
        try
        {
            if (!OperatingSystem.IsLinux() || !CanMigrate(DirectoryPath)) return;
            await SetAsync(true);
            // Keep the old files for rollback. Stop its timer only after
            // checking that the replacement is active.
            await Systemctl("disable", "--now", OldName + ".timer");
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or
            System.ComponentModel.Win32Exception or OperationCanceledException)
        {
            Console.Error.WriteLine("Couldn't transfer monthly Firefox updates. Check Private Gecko in Preferences.");
        }
    }

    private static void Publish(string path, string value)
    {
        var temp = path + "." + Guid.NewGuid().ToString("N");
        try
        {
            File.WriteAllText(temp, value);
            File.Move(temp, path, overwrite: true);
        }
        finally { File.Delete(temp); }
    }

    internal static async Task SetAsync(bool enable)
    {
        string dir = DirectoryPath;
        if (!OperatingSystem.IsLinux() || !File.Exists("/usr/bin/systemctl") || !Path.IsPathFullyQualified(dir))
            throw new IOException("Monthly updates require a Linux desktop with a systemd user session.");
        string timer = Path.Combine(dir, Timer), service = Path.Combine(dir, Service);
        if (!IsManaged(timer) || !IsManaged(service))
            throw new IOException("A custom update unit already exists. Manage it with systemctl --user.");
        if (enable)
        {
            if (GeckoInstaller.InstalledBuild == null) throw new IOException("Install the private runtime first.");
            bool local = File.Exists(UserLauncher);
            if (!local && !File.Exists("/usr/bin/pear-music"))
                throw new IOException("Install Pear Music before scheduling updates.");
            Directory.CreateDirectory(dir);
            Publish(service, ServiceContents(local));
            Publish(timer, TimerContents);
            await Systemctl("daemon-reload");
            await Systemctl("enable", "--now", Timer);
            await Systemctl("is-active", "--quiet", Timer);
        }
        else if (File.Exists(timer))
        {
            await Systemctl("disable", "--now", Timer);
        }
        if (Enabled != enable) throw new IOException("Couldn't confirm the monthly schedule. Check your user services.");
    }

    private static async Task Systemctl(params string[] args)
    {
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(15));
        var info = new ProcessStartInfo("/usr/bin/systemctl") { UseShellExecute = false };
        info.ArgumentList.Add("--user");
        info.ArgumentList.Add("--no-ask-password");
        foreach (string argument in args) info.ArgumentList.Add(argument);
        using var command = Process.Start(info) ?? throw new IOException("Couldn’t open systemctl.");
        try { await command.WaitForExitAsync(timeout.Token); }
        finally { if (!command.HasExited) command.Kill(); }
        if (command.ExitCode != 0) throw new IOException("Check that your systemd user session is running and retry.");
    }
}
