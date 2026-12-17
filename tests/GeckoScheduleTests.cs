// SPDX-License-Identifier: GPL-3.0-only
using PearMusic;

internal static class GeckoScheduleTests
{
    internal static void Run()
    {
        static void Check(bool ok, string why)
        {
            if (!ok) throw new Exception("Monthly Gecko schedule: " + why);
        }
        var timer = GeckoSchedule.TimerContents;
        Check(timer.Contains("OnCalendar=*-*-01 00:00:00\n") && timer.Contains("Persistent=true\n") &&
            timer.Contains("WantedBy=timers.target"), "monthly calendar and missed logins");
        foreach (bool local in new[] { true, false })
        {
            string launcher = local ? "%h/.local/bin/pear-music" : "/usr/bin/pear-music";
            var service = GeckoSchedule.ServiceContents(local);
            Check(service.Contains($"ExecStart=\"{launcher}\" --scheduled-gecko\n") &&
                service.Contains("Type=oneshot") && service.Contains("Restart=on-failure") &&
                service.Contains("StartLimitBurst=4"), "stable executable and bounded retries");
        }

        var temp = Directory.CreateTempSubdirectory();
        try
        {
            string path = Path.Combine(temp.FullName, "timer");
            Check(GeckoSchedule.IsManaged(path), "first opt-in");
            File.WriteAllText(path, timer);
            Check(GeckoSchedule.IsManaged(path), "idempotent opt-in");
            File.WriteAllText(path, "[Timer]\nOnCalendar=daily\n");
            Check(!GeckoSchedule.IsManaged(path), "respect custom units");
            if (OperatingSystem.IsLinux())
            {
                string dir = temp.FullName;
                const string old = "girlie-music-gecko-update";
                string Old(string text) => text.Replace("Pear Music", "Girlie Music").Replace("pear-music", "girlie-music");
                File.WriteAllText(Path.Combine(dir, old + ".timer"), Old(timer));
                File.WriteAllText(Path.Combine(dir, old + ".service"), Old(GeckoSchedule.ServiceContents(true)));
                Check(!GeckoSchedule.CanMigrate(dir), "preserve old opt-out");
                string wants = Directory.CreateDirectory(Path.Combine(dir, "timers.target.wants")).FullName;
                File.CreateSymbolicLink(Path.Combine(wants, old + ".timer"), "../" + old + ".timer");
                Check(GeckoSchedule.CanMigrate(dir), "inherit enabled monthly updates");
                File.AppendAllText(Path.Combine(dir, old + ".service"), "# changed by user");
                Check(!GeckoSchedule.CanMigrate(dir), "leave customized services in place");

                string link = path + "-link";
                File.CreateSymbolicLink(link, path + "-missing");
                Check(!GeckoSchedule.IsManaged(link), "reject dangling unit links");
            }
        }
        finally { temp.Delete(true); }
    }
}
