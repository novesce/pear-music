// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private string discordStatus = "Off";
    private event Action? discordChanged;
    private Action<KeyEventArgs?>? recordShortcut;

    private Control PreferencesPage()
    {
        var heading = Line("*,Auto,Auto", DisplayText("Preferences", 44),
            Btn("Profiles", ProfileDialog, "user"),
            Btn("Restore defaults", () => ConfirmPreference("Restore default preferences?",
                "This resets appearance, playback, privacy and shortcuts. Your saved profiles and music will stay on this computer.",
                "Reset all", ResetSettings), "reload"));
        var general = Col(16, Card(Col(10, Caption("Connections", Accent),
            Line("*,Auto", Txt(ConnectionLabel), Btn("Set up API", OpenApiSetup, "user")),
            Line("*,Auto", Txt("Subscription playback"), Btn(apple.Authorized ? "Player account" : "Player sign-in", SignIn, "play")),
            Line("*,Auto", Txt(MusicSurface.BrowserName),
                Btn("Private Gecko", OpenGecko, "settings")),
            Btn("Music tools", OpenTools, "settings"))), AppearanceSection(), PlaybackSection(), LosslessSection(), DiscordSection());
        var shortcuts = Col(16, SpatialSection(), ShortcutSection());
        var columns = new Grid { RowSpacing = 16, ColumnSpacing = 16, Children = { general, shortcuts } };
        void LayoutColumns(bool split)
        {
            columns.ColumnDefinitions = new ColumnDefinitions(split ? "55*,45*" : "*");
            columns.RowDefinitions = new RowDefinitions(split ? "Auto" : "Auto,Auto");
            Grid.SetColumn(shortcuts, split ? 1 : 0);
            Grid.SetRow(shortcuts, split ? 0 : 1);
        }
        LayoutColumns(false);
        columns.SizeChanged += (_, e) =>
        {
            if ((e.NewSize.Width >= 940) != (columns.ColumnDefinitions.Count > 1)) LayoutColumns(e.NewSize.Width >= 940);
        };
        return new ScrollViewer { Content = Col(20, heading, columns), Padding = new Thickness(0, 0, 12, 20) };
    }

    private Border PreferenceRule() => new() { Background = OverlayInk(colors.Light ? (byte)0x22 : (byte)0x12), Height = 1 };
    private Border PreferenceCard(string title, string glyph, params Control[] controls)
    {
        var heading = Row(11, Icon(glyph, 21, Accent), DisplayText(title, 26));
        heading.Margin = new Thickness(0, 0, 0, 6);
        var card = Card(Col(8, [heading, .. controls]), "#0effffff", 20);
        card.VerticalAlignment = VerticalAlignment.Top;
        card.CornerRadius = new(GlassEnabled ? 19 : 4);
        card.BorderThickness = new Thickness(1);
        card.BorderBrush = OverlayInk(0x19);
        return card;
    }

    private ToggleSwitch StyledToggle(string title, bool value)
    {
        var toggle = new ToggleSwitch
        {
            OnContent = null,
            OffContent = null,
            IsChecked = value,
            Width = 43,
            MinWidth = 0,
            HorizontalAlignment = HorizontalAlignment.Right
        };
        toggle.Resources["ToggleSwitchFillOn"] = Ink(Accent);
        toggle.Resources["ToggleSwitchFillOnPointerOver"] = Ink(Accent);
        toggle.Resources["ToggleSwitchKnobFillOn"] = Ink(ThemeColors.On(Accent));
        toggle.Resources["ToggleSwitchKnobFillOnPointerOver"] = Ink(ThemeColors.On(Accent));
        AutomationProperties.SetName(toggle, title);
        return toggle;
    }

    private ToggleSwitch PreferenceToggle(string key, string title, bool defaultValue, bool repaint = false)
    {
        var toggle = StyledToggle(title, Flag(prefs, key, defaultValue));
        toggle.IsCheckedChanged += (_, _) =>
        {
            prefs[key] = toggle.IsChecked == true;
            if (repaint) ApplySettings(); else SaveSettings();
        };
        return toggle;
    }

    private Control OptionRow(string key, string title, bool defaultValue, bool repaint = false) =>
        Line("*,Auto", Txt(title), PreferenceToggle(key, title, defaultValue, repaint));

    private Control AppearanceSection()
    {
        var hex = Input("#D9FA60");
        hex.Text = TextOf(prefs, "accent", ThemeColors.Pear).ToUpperInvariant();
        hex.Width = 105;
        hex.Padding = new Thickness(9, 6);
        hex.MaxLength = 7;
        AutomationProperties.SetName(hex, "Custom accent color, six hexadecimal digits");
        void Select(string value)
        {
            var code = value.Trim().TrimStart('#');
            if (code.Length != 6 || !code.All(char.IsAsciiHexDigit)) { Toast("Enter six hex digits, such as #D9FA60."); return; }
            prefs["accent"] = "#" + code.ToLowerInvariant();
            ApplySettings();
        }
        hex.KeyDown += (_, e) => { if (e.Key == Key.Enter) { e.Handled = true; Select(hex.Text ?? ""); } };
        var swatches = Row(6);
        foreach (var (name, color) in new[] { ("Pear", ThemeColors.Pear), ("Rose", ThemeColors.Rose), ("Peach", "#ffbe99"), ("Honey", "#f8d47f"),
                     ("Mint", "#86e1be"), ("Sky", "#8fceff"), ("Lilac", "#c1acff") })
        {
            var swatch = Btn("", () => Select(color), hint: name);
            swatch.Width = swatch.Height = 27;
            swatch.MinWidth = swatch.MinHeight = 0;
            swatch.Padding = new Thickness(0);
            swatch.HorizontalContentAlignment = HorizontalAlignment.Center;
            swatch.Background = Ink(color);
            swatch.CornerRadius = new CornerRadius(GlassEnabled ? 14 : 3);
            swatch.Content = string.Equals(hex.Text, color, StringComparison.OrdinalIgnoreCase) ? Icon("check", 16, ThemeColors.On(color), fixedColor: true) : null;
            swatch.Resources["ButtonBackgroundPointerOver"] = Ink(color);
            swatch.Resources["ButtonBorderBrushPointerOver"] = Brushes.White;
            swatch.BorderThickness = new Thickness(1);
            swatch.BorderBrush = Brushes.Transparent;
            swatches.Children.Add(swatch);
        }
        var scale = new ComboBox
        {
            ItemsSource = Enumerable.Range(0, 9).Select(i => $"{85 + i * 5}%").ToList(),
            SelectedIndex = Math.Clamp(((int)Num(prefs, "scalePercent", 100) - 85) / 5, 0, 8),
            Width = 122,
            CornerRadius = new CornerRadius(3)
        };
        AutomationProperties.SetName(scale, "Interface scale");
        scale.SelectionChanged += (_, _) =>
        {
            if (scale.SelectedIndex < 0) return;
            prefs["scalePercent"] = 85 + scale.SelectedIndex * 5;
            ApplySettings();
        };
        return PreferenceCard("Appearance", "sparkle",
            Line("*,Auto,Auto", Txt("Theme preset"), Btn("Import", ImportTheme, "open"),
                Btn("Export", ExportTheme, "download")),
            PreferenceRule(),
            Line("*,Auto,Auto", Txt("Accent color"), swatches, Row(5, hex,
                Btn("", () => Select(hex.Text ?? ""), "check", hint: "Apply custom color"))),
            Line("*,Auto", Txt("Window and text colors"), Btn("Customize", EditColors, "sparkle")),
            PreferenceRule(), GlassControls(),
            PreferenceRule(), TranslucencyControls(),
            PreferenceRule(), Line("*,Auto", Txt("Interface scale"), scale),
            PreferenceRule(), OptionRow("reduceMotion", "Reduce motion", false),
            PreferenceRule(), OptionRow("compact", "Compact song rows", false),
            PreferenceRule(), OptionRow("showHero", "Show featured banner on Discover", true),
            PreferenceRule(), OptionRow("showSide", "Show sidebar", true, true),
            PreferenceRule(), SidebarOpacityRow());
    }

    private Control LosslessSection()
    {
        var names = new ComboBox
        {
            ItemsSource = DownloadName.Templates,
            SelectedIndex = Math.Max(0, Array.IndexOf(DownloadName.Templates, TextOf(prefs, "downloadTemplate"))),
            HorizontalAlignment = HorizontalAlignment.Stretch
        };
        AutomationProperties.SetName(names, "Offline filename pattern");
        names.SelectionChanged += (_, _) =>
        {
            if (names.SelectedItem is string value) { prefs["downloadTemplate"] = value; SaveSettings(); }
        };
        return PreferenceCard("Lossless & Offline", "download",
            OptionRow("preferLossless", "Prefer lossless copies", false),
            PageNote("Play saved tracks or matching FLAC, ALAC and PCM WAV sources first. Pear uses Apple Music when no copy works."),
            Btn("Manage sources", ManageSources, "link"),
            PreferenceRule(), Txt("Offline filename pattern"), names,
            PageNote("Applies to new downloads from song rows. Existing files keep their names."));
    }

    private Control PlaybackSection()
    {
        return PreferenceCard("Playback", "sound",
            Btn("Auto Mix", OpenMix, "shuffle"),
            OptionRow("autoplay", "Autoplay the next song", true),
            PreferenceRule(), OptionRow("allowPreviews", "Allow Apple Music previews", false),
            PreferenceRule(), OptionRow("rememberVolume", "Remember volume on startup", true),
            PreferenceRule(), OptionRow("minimizeToTray", "Minimize to the system tray", false),
            PreferenceRule(), OptionRow("historyEnabled", "Save listening history on this device", true));
    }

    private Control DiscordSection()
    {
        var id = Input("17–20 digits");
        AutomationProperties.SetName(id, "Discord application ID");
        id.Text = TextOf(prefs, "discordId", "1582405750058254399");
        var share = PreferenceToggle("discordEnabled", "Share listening activity", false);
        var message = PageNote("", size: 13);
        var status = PageNote(discordStatus, Accent, 13);
        void Update() => status.Text = share.IsChecked == true ? discordStatus : "Off";
        void Validate()
        {
            var value = id.Text ?? "";
            var valid = value.Length is >= 17 and <= 20 && value.All(char.IsAsciiDigit);
            // Never persist an arbitrary paste or silently truncate a private key.
            if (value != TextOf(prefs, "discordId"))
            {
                share.IsChecked = false;
                prefs["discordId"] = valid ? value : "";
                SaveSettings();
            }
            share.IsEnabled = valid;
            message.Text = !valid && value != "" ? "Enter all 17–20 digits of the Application ID." :
                "Use the public ID only. Keep tokens and client secrets private.";
            message.Foreground = ContentInk(!valid && value != "" ? "#ffbcab" : "#bfb5c9");
        }
        Validate();
        id.TextChanged += (_, _) => Validate();
        share.IsCheckedChanged += (_, _) => Update();
        status.AttachedToVisualTree += (_, _) => { discordChanged += Update; Update(); };
        status.DetachedFromVisualTree += (_, _) => discordChanged -= Update;
        var portal = Btn("Developer Portal", async () =>
        {
            try { if (await Launcher.LaunchUriAsync(new Uri("https://discord.com/developers/applications"))) return; }
            catch (Exception) { }
            Toast("Couldn’t open the Discord Developer Portal.");
        }, "link");
        return PreferenceCard("Discord Rich Presence", "radio",
            PageNote("Discord can show others what you’re playing.", size: 13),
            Line("*,Auto", Txt("Application ID", bold: true), portal), id, message,
            Line("*,Auto", Txt("Share listening activity"), share), status,
            PreferenceRule(), OptionRow("discordArt", "Show Apple Music cover art", true),
            PreferenceRule(), OptionRow("discordLocal", "Share local track titles", false),
            PageNote("Local playback clears your music status unless title sharing is enabled. Local artwork stays private.", size: 13));
    }

    private void ConfirmPreference(string title, string detail, string ok, Action apply)
    {
        Dialog(Col(16, DisplayText(title, 25), PageNote(detail),
            Line("*,Auto,Auto", new Border(), Btn("Cancel", CloseDialog), Btn(ok, () => { CloseDialog(); apply(); }, primary: true))));
    }

    // A listening profile never changes account, Discord or preview settings.
    private static readonly string[] ProfileFields = ["accent", "themeColors", "translucent", "windowOpacity", "liquidGlass", "glassAmount", "scalePercent", "showHero", "showSide", "sidebarOpacity", "compact", "reduceMotion",
        "autoplay", "historyEnabled", "rememberVolume", "keys"];

    private void ProfileDialog()
    {
        if (prefs["profiles"] is not JsonArray) prefs["profiles"] = new JsonArray();
        var profiles = prefs["profiles"]!.AsArray();
        JsonObject Snapshot(string name)
        {
            var copy = new JsonObject { ["name"] = name };
            foreach (var key in ProfileFields) copy[key] = prefs[key]?.DeepClone();
            Settings.CopyGlassOptions(prefs, copy);
            return copy;
        }
        var name = Input("Profile name, e.g. Desk or Travel");
        name.MaxLength = 36;
        void Add()
        {
            var text = name.Text?.Trim() ?? "";
            if (text.Length == 0) { Toast("Choose a profile name."); return; }
            if (profiles.Any(p => string.Equals(TextOf(p, "name"), text, StringComparison.OrdinalIgnoreCase)))
            { Toast("That profile name is already in use."); return; }
            profiles.Add(Snapshot(text));
            SaveSettings();
            CloseDialog();
            Toast($"Saved profile “{text}”.");
        }
        name.KeyDown += (_, e) => { if (e.Key == Key.Enter) { e.Handled = true; Add(); } };
        var list = Col(8);
        foreach (var saved in profiles.OfType<JsonObject>())
        {
            var title = TextOf(saved, "name");
            var apply = Btn("Apply", () =>
            {
                foreach (var key in ProfileFields)
                {
                    if (saved[key] is not { } value)
                    {
                        // An older profile represents the original solid appearance.
                        if (key == "themeColors") ThemeColors.Default.Save(prefs);
                        if (key is "translucent" or "liquidGlass") prefs[key] = false;
                        if (key == "glassAmount") prefs[key] = 70;
                        if (key == "windowOpacity") prefs[key] = ThemePreset.DefaultOpacity;
                        continue;
                    }
                    if (key == "keys" && value is JsonValue legacy && legacy.TryGetValue<string>(out var json))
                    {
                        // Earlier releases encoded the shortcut table as a string.
                        try { if (JsonNode.Parse(json) is JsonObject map) prefs[key] = map; }
                        catch (System.Text.Json.JsonException) { }
                    }
                    else if (key != "keys" || value is JsonObject) prefs[key] = value.DeepClone();
                }
                Settings.CopyGlassOptions(saved, prefs);
                CloseDialog();
                ApplySettings();
                Toast($"Applied profile “{title}”.");
            });
            var overwrite = Btn("Update", () => ConfirmPreference("Replace this profile?", $"Save the current settings over “{title}”?", "Replace", () =>
            {
                profiles[profiles.IndexOf(saved)] = Snapshot(title);
                SaveSettings();
                Toast($"Updated profile “{title}”.");
            }));
            var remove = Btn("", () => ConfirmPreference("Delete profile?", $"Delete “{title}” from this device?", "Delete", () =>
            {
                profiles.Remove(saved);
                SaveSettings();
                Toast("Profile deleted.");
            }), "close", hint: "Delete profile");
            list.Children.Add(Line("*,Auto,Auto,Auto", Txt(title, bold: true), apply, overwrite, remove));
        }
        Dialog(Col(14, Line("*,Auto", DisplayText("Profiles", 29), Btn("", CloseDialog, "close", hint: "Close")),
            PageNote("Save appearance, playback settings and shortcuts. Account and Discord settings stay separate."),
            new ScrollViewer { MaxHeight = 240, Content = list, IsVisible = profiles.Count > 0 },
            Line("*,Auto", name, Btn("Save profile", Add, "plus", true))), 550);
    }

    private bool CaptureShortcut(KeyEventArgs e)
    {
        if (recordShortcut == null) return false;
        e.Handled = true;
        recordShortcut(e);
        return true;
    }

    private Control ShortcutSection()
    {
        var filter = Input("Filter commands or keys");
        var rows = Col(4);
        var labels = new List<(string Query, Control Row)>();
        var empty = PageNote("No matching shortcuts");
        static string Label(string key) => System.Text.RegularExpressions.Regex.Replace(key.Replace("OemComma", ","), @"\bD([0-9])\b", "$1");
        foreach (var (id, command) in Shortcuts)
        {
            Action? changeKey = null, restoreKey = null;
            var key = Btn(Label(KeyFor(id)), () => changeKey?.Invoke());
            key.Width = 142;
            key.Height = 34;
            key.Padding = new Thickness(6, 2);
            key.BorderThickness = new Thickness(1, 1, 1, 2);
            key.CornerRadius = new CornerRadius(3);
            key.HorizontalContentAlignment = HorizontalAlignment.Center;
            var reset = Btn("", () => restoreKey?.Invoke(), "reload", hint: "Restore " + Label(command.Key));
            var row = Line("*,Auto,Auto", Txt(command.Name), key, reset);
            var index = labels.Count;
            labels.Add(("", row));
            void Update()
            {
                key.Content = Label(KeyFor(id));
                key.Background = OverlayInk(0x10);
                key.BorderBrush = OverlayInk(0x21);
                key.Foreground = ContentInk("#eae6ed");
                reset.IsEnabled = KeyFor(id) != command.Key;
                labels[index] = (command.Name + " " + Label(KeyFor(id)), row);
            }
            void Assign(string sequence)
            {
                var gesture = KeyGesture.Parse(sequence);
                foreach (var other in Shortcuts.Keys)
                {
                    if (other == id || !Shortcut(other).Equals(gesture)) continue;
                    Toast($"Already assigned to {Shortcuts[other].Name}.");
                    return;
                }
                if (prefs["keys"] is not JsonObject) prefs["keys"] = new JsonObject();
                prefs["keys"]![id] = sequence;
                SaveSettings();
                recordShortcut = null;
                Update();
            }
            void Capture(KeyEventArgs? e)
            {
                if (e == null || e.Key == Key.Escape) { recordShortcut = null; Update(); return; }
                if (e.Key is Key.LeftShift or Key.RightShift or Key.LeftCtrl or Key.RightCtrl or Key.LeftAlt or
                    Key.RightAlt or Key.LWin or Key.RWin or Key.None) return;
                if ((e.KeyModifiers & (KeyModifiers.Control | KeyModifiers.Alt | KeyModifiers.Meta)) == 0 &&
                    e.Key is not (>= Key.F1 and <= Key.F24) and not (>= Key.MediaNextTrack and <= Key.MediaPlayPause))
                { Toast("Use Ctrl, Alt, Meta, a function key or a media key."); return; }
                Assign(new KeyGesture(e.Key, e.KeyModifiers).ToString());
            }
            Update();
            restoreKey = () => Assign(command.Key);
            ToolTip.SetTip(key, "Change " + command.Name);
            changeKey = () =>
            {
                if (recordShortcut == Capture) { Capture(null); return; }
                recordShortcut?.Invoke(null);
                key.Focus();
                recordShortcut = Capture;
                key.Content = "Press keys…";
                key.Background = OverlayInk(0x18);
                key.BorderBrush = key.Foreground = ContentInk(Accent);
            };
            key.LostFocus += (_, _) => { if (recordShortcut == Capture) Capture(null); };
            key.DetachedFromVisualTree += (_, _) => { if (recordShortcut == Capture) recordShortcut = null; };
            rows.Children.Add(row);
        }
        void Filter()
        {
            var query = (filter.Text ?? "").Trim();
            foreach (var item in labels) item.Row.IsVisible = item.Query.Contains(query, StringComparison.OrdinalIgnoreCase);
            empty.IsVisible = labels.All(item => !item.Row.IsVisible);
        }
        Filter();
        filter.TextChanged += (_, _) => Filter();
        return PreferenceCard("Keyboard Shortcuts", "command",
            PageNote("Click a shortcut and press the new keys. Esc cancels.", size: 13), filter, rows, empty);
    }
}
