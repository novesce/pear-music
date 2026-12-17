// SPDX-License-Identifier: GPL-3.0-only
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Media;
using Avalonia.Styling;
using Avalonia.Themes.Fluent;

namespace PearMusic;

internal static class Program
{
    [STAThread]
    public static int Main(string[] args) => args switch
    {
        ["--mix-worker", var key] => MixWorker.Run(key),
        ["--cider-worker"] => CiderWorker.MainLoop(),
        ["--install-gecko"] => InstallGecko(),
        ["--scheduled-gecko"] => GeckoSchedule.Enabled && GeckoInstaller.InstalledBuild != null ? InstallGecko() : 0,
        ["--monthly-gecko", "on" or "off"] => SetSchedule(args[1] == "on"),
        ["--monthly-gecko", ..] => Usage(),
        _ => Desktop(args)
    };

    private static int Usage()
    {
        Console.Error.WriteLine("Usage: pear-music --monthly-gecko on|off");
        return 2;
    }

    private static int SetSchedule(bool enable)
    {
        try
        {
            if (enable) LegacyData.PrepareRuntime();
            GeckoSchedule.SetAsync(enable).GetAwaiter().GetResult();
            Console.WriteLine(enable ? "Monthly private Nightly updates enabled." : "Monthly private Nightly updates disabled.");
            return 0;
        }
        catch (IOException e) { Console.Error.WriteLine(e.Message); return 1; }
        catch (Exception) { Console.Error.WriteLine("Couldn't change the monthly update schedule."); return 1; }
    }

    private static int Desktop(string[] args)
    {
        LegacyData.Prepare();
        _ = GeckoSchedule.MigrateLegacyAsync();
        return AppBuilder.Configure<MusicApp>()
            .UsePlatformDetect()
            .With(new FontManagerOptions
            {
                DefaultFamilyName = "avares://pear-music/assets/fonts#Google Sans",
                FontFallbacks = [
                    new FontFallback { FontFamily = new FontFamily("Noto Sans Thai") },
                    new FontFallback { FontFamily = new FontFamily("Noto Sans CJK JP") }
                ]
            })
            .With(new X11PlatformOptions { WmClass = "pear-music" })
            .StartWithClassicDesktopLifetime(args);
    }

    private static int InstallGecko()
    {
        LegacyData.PrepareRuntime();
        using var stop = new CancellationTokenSource();
        ConsoleCancelEventHandler cancel = (_, e) => { e.Cancel = true; stop.Cancel(); };
        Console.CancelKeyPress += cancel;
        try
        {
            GeckoInstaller.InstallAsync(new Progress<string>(Console.WriteLine), stop.Token).GetAwaiter().GetResult();
            Console.WriteLine("Private Firefox Nightly build " + GeckoInstaller.InstalledBuild + " is ready.");
            return 0;
        }
        catch (OperationCanceledException) when (stop.IsCancellationRequested) { return 130; }
        catch (IOException e) { Console.Error.WriteLine(e.Message); return 1; }
        catch (Exception) { Console.Error.WriteLine("Unable to install the private runtime."); return 1; }
        finally { Console.CancelKeyPress -= cancel; }
    }
}

internal sealed class MusicApp : Application
{
    public override void Initialize()
    {
        Name = "Pear Music";
        RequestedThemeVariant = ThemeVariant.Dark;
        Styles.Add(new FluentTheme());
        Resources["ContentControlThemeFontFamily"] = FontManager.Current.DefaultFontFamily;
    }

    public override void OnFrameworkInitializationCompleted()
    {
        if (ApplicationLifetime is IClassicDesktopStyleApplicationLifetime desktop)
            desktop.MainWindow = new MainWindow(desktop.Args ?? []);
        base.OnFrameworkInitializationCompleted();
    }
}
