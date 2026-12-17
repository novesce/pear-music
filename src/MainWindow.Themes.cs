// SPDX-License-Identifier: GPL-3.0-only
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Platform.Storage;
using Avalonia.Threading;
using Avalonia.Styling;

namespace PearMusic;

internal sealed partial class MainWindow
{
    // Adjust only the fill. Labels, icons and focus outlines stay fully opaque.
    private int SidebarOpacity => (int)Math.Clamp(Math.Round(Num(prefs, "sidebarOpacity", 50)), 0, 100);
    private ThemeColors colors = ThemeColors.Default;
    private bool Translucent => Flag(prefs, "translucent");
    private int WindowFill => (int)Math.Clamp(Math.Round(Num(prefs, "windowOpacity", ThemePreset.DefaultOpacity)),
        ThemePreset.MinimumOpacity, 100);
    private bool CanBlend => ActualTransparencyLevel != WindowTransparencyLevel.None;
    private event Action? BackdropChanged;

    private static IBrush Tint(string hex, int percent)
    {
        var c = Color.Parse(hex);
        return new SolidColorBrush(Color.FromArgb((byte)Math.Round(percent * 255d / 100), c.R, c.G, c.B));
    }

    private IBrush SidebarBrush() => Tint(colors.Sidebar, SidebarOpacity);

    private void ApplyWindowTheme()
    {
        colors = ThemeColors.Read(prefs).Readable();
        Accent = colors.ReadableAccent(TextOf(prefs, "accent"));
        RequestedThemeVariant = colors.Light ? ThemeVariant.Light : ThemeVariant.Dark;
        Foreground = Ink(colors.Text);
        // Fluent replaces the input fill when it gains focus or the pointer
        // moves over it. Keep those fills paired with the selected text ink.
        Resources["TextControlBackgroundFocused"] = Ink(colors.Panel);
        Resources["TextControlBackgroundPointerOver"] = Ink(colors == ThemeColors.Default ? "#202027" : colors.Panel);
        Resources["TextControlForegroundFocused"] = Foreground;
        Resources["TextControlBorderBrushFocused"] = Ink(Accent);
        Resources["ButtonBackgroundPointerOver"] = OverlayInk(0x22);
        Resources["ButtonBackgroundPressed"] = OverlayInk(0x36);
        banner.Background = Ink(colors == ThemeColors.Default ? "#f527252d" : colors.Panel);
        TransparencyBackgroundFallback = Ink(colors.Background);
        Background = Translucent ? Brushes.Transparent : Ink(colors.Background);
        if (TransparencyLevelHint.Count == 0 || TransparencyLevelHint[0] !=
            (Translucent ? WindowTransparencyLevel.Blur : WindowTransparencyLevel.None))
            TransparencyLevelHint = Translucent
                ? [WindowTransparencyLevel.Blur, WindowTransparencyLevel.Transparent]
                : [WindowTransparencyLevel.None];
        UpdateBackdrop();
    }

    private void UpdateBackdrop()
    {
        frame.Background = Tint(colors.Background, Translucent && CanBlend ? WindowFill : 100);
        BackdropChanged?.Invoke();
        RefreshGlass();
    }

    private Control TranslucencyControls()
    {
        var toggle = StyledToggle("Window translucency", Translucent);
        var value = Txt($"{WindowFill}%", 14, Accent);
        value.Width = 48;
        value.TextAlignment = TextAlignment.Right;
        var slider = DeckSlider("Window opacity");
        slider.Maximum = 100;
        slider.Minimum = ThemePreset.MinimumOpacity;
        slider.TickFrequency = slider.SmallChange = 1;
        slider.IsSnapToTickEnabled = true;
        slider.Value = WindowFill;
        slider.Margin = new Thickness(0);
        var row = Line("*,1.3*,Auto", Txt("Window opacity"), slider, value);
        var note = PageNote("", size: 13);
        void Refresh()
        {
            note.IsVisible = row.IsVisible = Translucent;
            slider.IsEnabled = CanBlend;
            note.Text = CanBlend ? "Only the background fades. Text and artwork stay opaque."
                : "This desktop is using a solid background. Enable compositing to see translucency.";
        }
        var section = Col(4, Line("*,Auto", Txt("Window translucency"), toggle), row, note);
        section.Loaded += (_, _) => { BackdropChanged += Refresh; Refresh(); };
        section.Unloaded += (_, _) => BackdropChanged -= Refresh;
        Refresh();
        toggle.IsCheckedChanged += (_, _) =>
        {
            prefs["translucent"] = toggle.IsChecked == true;
            ApplyWindowTheme();
            SaveSettings();
        };
        var save = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(250) };
        save.Tick += (_, _) =>
        {
            save.Stop();
            if (!closing) SaveSettings();
        };
        slider.ValueChanged += (_, _) =>
        {
            prefs["windowOpacity"] = (int)Math.Round(slider.Value);
            value.Text = $"{WindowFill}%";
            UpdateBackdrop();
            save.Stop();
            save.Start();
        };
        return section;
    }

    private Control SidebarOpacityRow()
    {
        var value = Txt($"{SidebarOpacity}%", 14, Accent);
        value.Width = 48;
        value.TextAlignment = TextAlignment.Right;
        var slider = DeckSlider("Sidebar opacity");
        slider.Maximum = 100;
        slider.TickFrequency = slider.SmallChange = 1;
        slider.LargeChange = 10;
        slider.IsSnapToTickEnabled = true;
        slider.Value = SidebarOpacity;
        slider.MaxWidth = 220;
        slider.Margin = new Thickness(0);
        slider.HorizontalAlignment = HorizontalAlignment.Stretch;
        slider.IsEnabled = Flag(prefs, "showSide", true);
        var save = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(250) };
        save.Tick += (_, _) =>
        {
            save.Stop();
            if (!closing) SaveSettings();
        };
        slider.ValueChanged += (_, _) =>
        {
            prefs["sidebarOpacity"] = (int)Math.Round(slider.Value);
            value.Text = $"{SidebarOpacity}%";
            if (GlassBrush(rail) is { } brush) brush.Opacity = SidebarOpacity / 100d;
            else rail.Background = SidebarBrush();
            save.Stop();
            save.Start();
        };
        return Line("*,1.3*,Auto", Txt("Sidebar opacity"), slider, value);
    }

    private static readonly FilePickerFileType ThemeFile = new("Pear Music theme")
    {
        Patterns = ["*.json"], MimeTypes = ["application/json"]
    };

    private async void ImportTheme()
    {
        try
        {
            using var file = (await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
            {
                Title = "Import a Pear Music theme", FileTypeFilter = [ThemeFile], AllowMultiple = false
            })).FirstOrDefault();
            if (closing || file == null) return;
            await using var input = await file.OpenReadAsync();
            var theme = await ThemePreset.Read(input);
            if (closing) return;
            theme.Apply(prefs);
            ApplySettings();
            Toast("Theme applied.");
        }
        catch (InvalidDataException) { Toast("Choose a valid Pear Music theme JSON file."); }
        catch (Exception) { Toast("Couldn’t open the theme. Check the file and your desktop portal."); }
    }

    private async void ExportTheme()
    {
        try
        {
            var data = ThemePreset.Export(prefs);
            using var file = await StorageProvider.SaveFilePickerAsync(new FilePickerSaveOptions
            {
                Title = "Export this Pear Music theme", SuggestedFileName = "pear-theme.json",
                DefaultExtension = "json", FileTypeChoices = [ThemeFile], ShowOverwritePrompt = true
            });
            if (closing || file == null) return;
            await using (var output = await file.OpenWriteAsync())
            {
                if (output.CanSeek) output.SetLength(0);
                await output.WriteAsync(data);
            }
            Toast("Theme exported.");
        }
        catch (Exception) { Toast("Couldn’t save the theme. Check the destination and your desktop portal."); }
    }
}
