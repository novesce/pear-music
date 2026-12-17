// SPDX-License-Identifier: GPL-3.0-only
using Avalonia.Controls;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private void OpenGecko()
    {
        var installed = GeckoInstaller.InstalledBuild;
        var details = PageNote("", size: 14);
        var progress = PageNote("", Accent, 14);
        var monthly = StyledToggle("Monthly Nightly updates", GeckoSchedule.Enabled);
        var schedule = Card(Col(4,
            Line("*,Auto", Txt("Monthly updates", 16, bold: true), monthly),
            PageNote("Check at midnight on the first of each month, even with Pear closed. Missed checks run at your next login.", size: 13)
        ), padding: 15);
        Button button = null!;
        var dismiss = Btn("Close", CloseDialog);
        var active = new CancellationTokenSource();
        var token = active.Token;
        button = Btn(installed == null ? "Install Nightly" : "Check for updates", () => Run(Install()), "download", true);
        monthly.Click += (_, _) => Run(ChangeSchedule());
        var panel = Col(12,
            Line("*,Auto", DisplayText("Private Gecko", 30), Btn("", CloseDialog, "close", hint: "Close")),
            Card(Col(9, Caption("Firefox Nightly", Accent), details), padding: 15),
            schedule,
            PageNote("Pear checks the build ID first and verifies Mozilla’s signature before installing an update. A new download is about 100 MB."),
            PageNote("The private player uses its own sign-in. Updates take effect next time the player starts. Requires Linux x86-64, GnuPG, tar and xz.", size: 13),
            progress, Line("*,Auto", dismiss, button));
        panel.DetachedFromVisualTree += (_, _) => { active.Cancel(); active.Dispose(); };
        Describe();
        Dialog(new ScrollViewer { Content = panel }, 540);

        void Describe()
        {
            schedule.IsVisible = installed != null || GeckoSchedule.Enabled;
            details.Text = installed == null ? "No private runtime installed. You can also use a system browser." : $"Installed build {installed}.";
            if (!string.IsNullOrEmpty(Environment.GetEnvironmentVariable("PEAR_FIREFOX")))
                details.Text += " PEAR_FIREFOX overrides automatic selection.";
            else if (installed != null)
                details.Text += " Pear uses this copy before any system browser.";
        }

        async Task ChangeSchedule()
        {
            if (!monthly.IsEnabled || token.IsCancellationRequested) return;
            bool enable = monthly.IsChecked == true;
            monthly.IsEnabled = button.IsEnabled = false;
            progress.Text = "Updating the schedule…";
            try
            {
                await GeckoSchedule.SetAsync(enable);
                progress.Text = enable ? "Monthly updates enabled." : "Monthly updates disabled.";
            }
            catch (IOException e) { progress.Text = e.Message; }
            catch (Exception) { progress.Text = "Couldn’t change the schedule. Check your systemd user session."; }
            finally
            {
                monthly.IsChecked = GeckoSchedule.Enabled;
                monthly.IsEnabled = button.IsEnabled = true;
            }
        }

        async Task Install()
        {
            if (!button.IsEnabled || token.IsCancellationRequested) return;
            monthly.IsEnabled = button.IsEnabled = false;
            dismiss.Content = Txt("Cancel", 14);
            progress.Text = "Checking Mozilla’s latest build…";
            var reporter = new Progress<string>(message =>
            {
                if (!token.IsCancellationRequested && !button.IsEnabled) progress.Text = message;
            });
            try
            {
                await GeckoInstaller.InstallAsync(reporter, token);
                if (token.IsCancellationRequested) return;
                var prior = installed;
                installed = GeckoInstaller.InstalledBuild;
                Describe();
                progress.Text = prior == installed ? "Your copy is up to date." :
                    "Nightly is ready. If the player is open, restart Pear when you’re done listening.";
                if (page == "Preferences") RefreshPage();
            }
            catch (OperationCanceledException) when (token.IsCancellationRequested) { }
            catch (IOException e) { progress.Text = e.Message; }
            catch (Exception) { progress.Text = "Couldn’t install Nightly. Check your connection and available space."; }
            finally
            {
                dismiss.Content = Txt("Close", 14);
                button.Content = Txt(installed == null ? "Install Nightly" : "Check for updates", 14, "#30172b", true);
                monthly.IsEnabled = button.IsEnabled = true;
            }
        }
    }
}
