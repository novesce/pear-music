// SPDX-License-Identifier: GPL-3.0-only
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private void EditColors()
    {
        // Keep a private draft so Cancel and Escape leave the running theme intact.
        string[] roles = ["Accent", "Window", "Sidebar", "Panels", "Player", "Text", "Muted"];
        static string[] Palette(string accent, ThemeColors c) =>
            [accent, c.Background, c.Sidebar, c.Panel, c.Player, c.Text, c.Muted];
        var draft = Palette(TextOf(prefs, "accent", ThemeColors.Pink), ThemeColors.Read(prefs));
        if (!ThemeColors.Hex(draft[0])) draft[0] = ThemeColors.Pink;
        ThemeColors DraftColors() => new(draft[1], draft[2], draft[3], draft[4], draft[5], draft[6]);
        var preview = new Border { CornerRadius = new(5), ClipToBounds = true };
        var note = PageNote("", size: 13);
        var hex = Input("#RRGGBB");
        hex.MaxLength = 7;
        AutomationProperties.SetName(hex, "Color in six hexadecimal digits");
        var selected = Txt("", 16, bold: true);
        var apply = Btn("Apply colors", () =>
        {
            DraftColors().Save(prefs);
            prefs["accent"] = draft[0];
            CloseDialog();
            ApplySettings();
        }, "check", true);

        var chips = new Border[roles.Length];
        var buttons = new Button[roles.Length];
        var sliders = new Slider[3];
        var values = new TextBlock[3];
        int active = 0;
        bool updating = false;
        void Refresh(bool updateHex = true)
        {
            updating = true;
            apply.IsEnabled = true;
            var raw = DraftColors();
            var shown = raw.Readable();
            var accent = shown.ReadableAccent(draft[0]);
            preview.Child = PalettePreview(shown, accent);
            note.Text = shown != raw || accent != draft[0]
                ? "Preview adjusted for contrast. Your exact picks will be saved."
                : "Pick a color above to edit its hex value or RGB levels.";
            selected.Text = roles[active];
            if (updateHex) hex.Text = draft[active].ToUpperInvariant();
            for (int i = 0; i < chips.Length; i++)
            {
                chips[i].Background = Ink(draft[i]);
                buttons[i].BorderBrush = i == active ? Ink(Accent) : Brushes.Transparent;
            }
            var color = Color.Parse(draft[active]);
            int[] components = [color.R, color.G, color.B];
            for (int i = 0; i < components.Length; i++)
            {
                sliders[i].Value = components[i];
                values[i].Text = components[i].ToString();
            }
            updating = false;
        }
        hex.TextChanged += (_, _) =>
        {
            if (updating) return;
            var candidate = (hex.Text ?? "").Trim().ToLowerInvariant();
            if (!candidate.StartsWith('#')) candidate = "#" + candidate;
            if (!ThemeColors.Hex(candidate))
            {
                note.Text = "Use six hexadecimal digits, such as #FFADD3.";
                apply.IsEnabled = false;
                return;
            }
            if (candidate == draft[active] && apply.IsEnabled) return;
            draft[active] = candidate;
            Refresh(false);
        };

        var picks = Line("*,*,*,*,*,*,*");
        picks.ColumnSpacing = 5;
        for (int i = 0; i < roles.Length; i++)
        {
            var index = i;
            var button = buttons[i] = Btn("", () => { active = index; Refresh(); }, hint: roles[i]);
            var chip = chips[i] = new Border { Height = 25, CornerRadius = new(3),
                BorderBrush = Ink(colors.Light ? "#22000000" : "#24ffffff"), BorderThickness = new(1) };
            var label = Txt(roles[i], 12);
            label.HorizontalAlignment = HorizontalAlignment.Center;
            button.Content = Col(4, chip, label);
            button.Height = 63;
            button.Padding = new(6);
            button.BorderThickness = new(1);
            button.HorizontalAlignment = button.HorizontalContentAlignment = HorizontalAlignment.Stretch;
            Grid.SetColumn(button, i);
            picks.Children.Add(button);
        }

        var mix = Col(8);
        string[] channels = ["Red", "Green", "Blue"];
        for (int i = 0; i < sliders.Length; i++)
        {
            var slider = sliders[i] = DeckSlider(channels[i]);
            slider.Maximum = 255;
            slider.IsSnapToTickEnabled = true;
            slider.TickFrequency = slider.SmallChange = 1;
            slider.ValueChanged += (_, _) =>
            {
                if (updating) return;
                draft[active] = "#" + string.Concat(sliders.Select(c => ((int)Math.Round(c.Value)).ToString("x2")));
                Refresh();
            };
            values[i] = Txt("", 13);
            values[i].TextAlignment = TextAlignment.Right;
            mix.Children.Add(Line("48,*,30", Txt(channels[i], 13), slider, values[i]));
        }

        var palettes = Row(4);
        void Add(string name, string accent, ThemeColors palette)
        {
            var btn = Btn("", () => { draft = Palette(accent, palette); Refresh(); }, hint: name);
            btn.Content = Row(7, new Border { Background = Ink(accent), CornerRadius = new(8),
                Width = 16, Height = 16 }, Txt(name, 13, bold: true));
            palettes.Children.Add(btn);
        }
        Add("Default", ThemeColors.Pink, ThemeColors.Default);
        Add("Midnight", "#beb3ff", new("#0e1024", "#262444", "#1f1e3a", "#15162f", "#f7f6ff", "#c3c0e6"));
        Add("Ocean", "#66d3fa", new("#021621", "#124257", "#0e2c3b", "#0a2330", "#ddf7ff", "#a3cbd8"));
        Add("Forest", "#a5eb9c", new("#111c19", "#314638", "#20312a", "#1b2822", "#f3ffe6", "#b3ceb7"));
        Add("Paper", "#a0275d", new("#f5f1ef", "#e2d5d4", "#ffffff", "#efe7e4", "#332a35", "#695962"));

        Add("Retro", "#932a59", new("#acb5c6", "#9aa6bd", "#e2e6ef", "#b3bccd", "#191926", "#35364c"));

        Refresh();
        var panel = Col(14,
            Line("*,Auto", DisplayText("colors", 30), Btn("", CloseDialog, "close", hint: "Close")),
            palettes, preview, picks, note,
            Line("135,*", Col(10, selected, hex), mix),
            PreferenceRule(), Line("*,Auto", Btn("Cancel", CloseDialog), apply));
        Dialog(new ScrollViewer { Content = panel }, 640);
    }

    private Control PalettePreview(ThemeColors c, string accent)
    {
        TextBlock Sample(string title, string color, int size, bool bold = false)
        {
            var text = Txt(title, size, bold: bold);
            text.Foreground = Ink(color);
            return text;
        }
        static Border Block(IBrush fill, Control child) => new() { Background = fill, Padding = new(13), Child = child };
        var rail = Block(Tint(c.Sidebar, SidebarOpacity),
            Col(7, Sample("Pear Music", c.Text, 15, true), Sample("Favorites", accent, 13)));
        var song = Block(Ink(c.Panel), Line("*,Auto", Sample("Now playing", c.Text, 14, true), Sample("3:20", c.Muted, 13)));
        var content = Block(Ink(c.Background), song);
        var playback = Block(Ink(c.Player), Line("Auto,*", Sample("▶", accent, 15), Sample("Current track", c.Text, 13)));
        return new Border { Background = Ink(c.Background), Child = Rows("Auto,Auto", Line("155,*", rail, content), playback) };
    }
}
