// SPDX-License-Identifier: GPL-3.0-only
using Avalonia.Automation;
using Avalonia.Controls;
using static PearMusic.DesktopMedia;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private void ConfigureSpeed()
    {
        var speed = Num(prefs, "playbackSpeed", 1);
        if (!PlaybackRates.Contains(speed)) speed = 1;
        apple.Speed = speed;
        if (!local.SetSpeed(speed)) Toast("The local player couldn’t apply this playback speed.");
    }

    private Control SpeedControls()
    {
        var speed = new ComboBox
        {
            ItemsSource = PlaybackRates.Select(rate => rate == 1 ? "1× · Normal" : $"{rate:0.##}×").ToArray(),
            SelectedIndex = Array.IndexOf(PlaybackRates, apple.Speed),
            Width = 144, CornerRadius = new(3)
        };
        AutomationProperties.SetName(speed, "Playback speed");
        speed.SelectionChanged += (_, _) =>
        {
            if (speed.SelectedIndex < 0) return;
            prefs["playbackSpeed"] = PlaybackRates[speed.SelectedIndex];
            SaveSettings();
        };
        return Line("*,Auto", Col(3, Txt("Playback speed"),
            PageNote("Songs and videos where supported. Live radio stays at 1×.", size: 13)), speed);
    }
}
