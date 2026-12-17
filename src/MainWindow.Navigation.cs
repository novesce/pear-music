// SPDX-License-Identifier: GPL-3.0-only
using Avalonia;
using Avalonia.Animation;
using Avalonia.Animation.Easings;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Styling;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private const int RailWidth = 190;
    private Border pivots = null!;
    private string lastView = "";
    private static readonly (string Page, string Title)[] Sections =
        [("Discover", "discover"), ("Top 50", "top 50"), ("Apple Music", "library"), ("Radio", "radio")];

    private static int PivotIndex(string name) => Array.FindIndex(Sections, item => item.Page == name);

    private void Sweep(Control view, int direction)
    {
        if (Flag(prefs, "reduceMotion") || mini) return;
        var motion = new Animation
        {
            Duration = TimeSpan.FromMilliseconds(280),
            Easing = new CubicEaseOut(),
            Children =
            {
                new KeyFrame { Cue = new Cue(0), Setters =
                    { new Setter(TranslateTransform.XProperty, direction * 72d), new Setter(OpacityProperty, .25d) } },
                new KeyFrame { Cue = new Cue(1), Setters =
                    { new Setter(TranslateTransform.XProperty, 0d), new Setter(OpacityProperty, 1d) } }
            }
        };
        view.RenderTransform = new TranslateTransform();
        _ = motion.RunAsync(view);
    }

    private Control Wordmark()
    {
        var mark = new Image { Source = logo, Width = 36, Height = 36, VerticalAlignment = VerticalAlignment.Center };
        RenderOptions.SetBitmapInterpolationMode(mark, BitmapInterpolationMode.MediumQuality);
        var name = Txt("Pear Music", 21, bold: true);
        name.LetterSpacing = GlassEnabled ? 0 : -.65;
        var wordmark = Btn("", () => Navigate("Discover"), hint: "Pear Music · Discover");
        wordmark.Padding = new(0);
        wordmark.Content = Row(9, mark, name);
        wordmark.HorizontalAlignment = HorizontalAlignment.Left;
        wordmark.Margin = new(23, 0, 0, 0);
        return wordmark;
    }

    private void UpdatePivots()
    {
        if (GlassEnabled)
        {
            // Keep the pill group at a stable height while the page changes.
            var group = Row(2);
            foreach (var (name, title) in Sections)
            {
                bool selected = page == name || name == "Apple Music" && page == "Pear favorites";
                var button = Btn("", () => Navigate(name), hint: name == "Apple Music" ? "Apple Library" : name);
                button.Content = Txt(char.ToUpperInvariant(title[0]) + title[1..], 15,
                    selected ? colors.Text : colors.Muted, bold: selected);
                button.Height = 35;
                button.MinWidth = 86;
                button.Padding = new(17, 0);
                button.CornerRadius = new(18);
                button.Background = selected ? OverlayInk(colors.Light ? (byte)0x19 : (byte)0x30) : Brushes.Transparent;
                button.Resources["ButtonBackgroundPointerOver"] = OverlayInk(selected ? (byte)0x38 : (byte)0x15);
                group.Children.Add(button);
            }
            var glass = new Border
            {
                CornerRadius = new(23), Padding = new(4), BorderThickness = new(1),
                BorderBrush = OverlayInk(0x24), Background = OverlayInk(0x14), Child = group,
                BoxShadow = BoxShadows.Parse("0 3 12 0 #14000000")
            };
            pivots.Height = 58;
            pivots.Child = new Viewbox { Child = glass, StretchDirection = StretchDirection.DownOnly,
                HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = VerticalAlignment.Center };
            return;
        }
        var links = Row(27);
        foreach (var (name, title) in Sections)
        {
            bool active = page == name || name == "Apple Music" && page == "Pear favorites";
            var label = DisplayText(title, 37, active ? "#ffffff" : "#a39fa9");
            var current = new Border { Height = 3, Width = 30, Background = active ? Ink(Accent) : Brushes.Transparent,
                HorizontalAlignment = HorizontalAlignment.Left, Margin = new(2, 3, 0, 0) };
            var button = Btn("", () => Navigate(name));
            button.Height = 58;
            button.Padding = new(0);
            button.Resources["ButtonBackgroundPointerOver"] = Brushes.Transparent;
            button.Resources["ButtonBackgroundPressed"] = Brushes.Transparent;
            button.Content = Col(0, label, current);
            button.PointerEntered += (_, _) => label.Foreground = ContentInk(Accent);
            button.PointerExited += (_, _) => label.Foreground = ContentInk(active ? "#ffffff" : "#a39fa9");
            AutomationProperties.SetName(button, name == "Apple Music" ? "Apple Library" : name);
            links.Children.Add(button);
        }
        pivots.Child = new Viewbox { Child = links, StretchDirection = StretchDirection.DownOnly,
            HorizontalAlignment = HorizontalAlignment.Left, VerticalAlignment = VerticalAlignment.Center };
    }

    private void Toolbar()
    {
        pivots = new Border();
        UpdatePivots();
        search = Input("Search music");
        AutomationProperties.SetName(search, "Search music or paste an Apple Music link");
        search.Text = page is "Search" or "Videos" ? query : "";
        search.MaxLength = 4096;
        search.BorderThickness = new(0);
        search.Background = Brushes.Transparent;
        search.MinHeight = 34;
        search.MinWidth = 0;
        search.Padding = new(0, 5);
        search.KeyDown += (_, e) => { if (e.Key == Key.Enter) { Search(search.Text ?? ""); e.Handled = true; } };
        var key = Txt(KeyFor("find"), 11, "#a7a3ae");
        var field = Line("Auto,*,Auto", Icon("search", 17, "#bdbac5"), search, key);
        field.SizeChanged += (_, e) =>
        {
            key.IsVisible = e.NewSize.Width > 205;
            search.Watermark = e.NewSize.Width < 140 ? "Search" : page == "Videos" ? "Search videos" : "Search music";
        };
        field.ColumnSpacing = 9;
        var bar = Card(field, "#0fffffff", 0);
        bar.Padding = new(12, 0);
        if (GlassEnabled)
        {
            bar.CornerRadius = new(20);
            bar.Background = OverlayInk(0x14);
            bar.Padding = new(15, 0);
            bar.VerticalAlignment = VerticalAlignment.Center;
            search.CornerRadius = new(14);
        }
        bar.MaxWidth = 345;
        bar.HorizontalAlignment = HorizontalAlignment.Stretch;
        bar.BorderBrush = OverlayInk(0x23);
        bar.BorderThickness = new(1);
        var side = Btn("", () => Command("side"), "list", hint: "Show sidebar");
        side.IsVisible = !rail.IsVisible;
        account = Btn("", SignIn);
        UpdateAccount();
        var region = Btn(Market.ToUpperInvariant(), ChooseMarket, "globe", hint: Markets.GetValueOrDefault(Market, Market));
        region.Padding = new(8, 4);
        var tools = Row(2, side, region, account);
        if (!rail.IsVisible)
        {
            tools.Children.Add(Btn("", Palette, "command", hint: "Commands"));
            tools.Children.Add(Btn("", () => Navigate("Preferences"), "settings", hint: "Preferences"));
        }
        var searchPanel = Line("*,Auto", bar, tools);
        searchPanel.MaxWidth = 555;
        searchPanel.ColumnSpacing = 14;
        searchPanel.HorizontalAlignment = HorizontalAlignment.Stretch;
        var panel = Line(rail.IsVisible ? $"{RailWidth},53*,40*" : $"{RailWidth},44*,50*", Wordmark(), pivots, searchPanel);
        panel.ColumnSpacing = 27;
        top.Child = panel;
        top.Padding = new(0, 9, 23, 11);
    }

    private void UpdateAccount()
    {
        var label = apple.Authorized ? "Playback account" : apple.Checking ? "Connecting…" :
            apple.SigningIn ? "Signing in…" : "Sign in";
        var avatar = new Border { Width = 32, Height = 32, CornerRadius = new(16),
            BorderBrush = Ink(apple.Authorized ? Accent : "#7d7884"), BorderThickness = new(1),
            Child = Icon("user", 17, apple.Authorized ? Accent : "#e7e3eb") };
        account.Padding = new(4, 2);
        account.Content = label == "Sign in" && rail.IsVisible ? Row(8, avatar, Txt(label, 14)) : avatar;
        ToolTip.SetTip(account, label);
        AutomationProperties.SetName(account, label);
    }

    private void Sidebar()
    {
        rail.Width = RailWidth - (GlassEnabled ? 12 : 0);
        rail.Margin = GlassEnabled ? new Thickness(12, 0, 0, 0) : new Thickness(0);
        GlassFrame(rail, 23);
        if (GlassBrush(rail) is { } brush) brush.Opacity = SidebarOpacity / 100d;
        else rail.Background = SidebarBrush();
        rail.Padding = new(0, 15, GlassEnabled ? 5 : 11, 14);
        rail.IsVisible = Flag(prefs, "showSide", true);
        if (!rail.IsVisible) return;
        Button Link(string label, string glyph, Action select, bool active = false, int count = 0)
        {
            var b = Btn("", select);
            var color = active ? Accent : GlassEnabled ? colors.Text : "#d3d0d8";
            var row = Line("Auto,*,Auto", Icon(glyph, 18, color), Txt(label, 15, color, GlassEnabled && active),
                Txt(count > 0 ? count.ToString() : "", 12, active ? Accent : "#aaa5af"));
            row.ColumnSpacing = 10;
            b.Content = row;
            b.HorizontalAlignment = HorizontalAlignment.Stretch;
            b.HorizontalContentAlignment = HorizontalAlignment.Stretch;
            b.Padding = new(20, 0, 9, 0);
            b.Height = 42;
            b.BorderThickness = new(3, 0, 0, 0);
            b.BorderBrush = active ? Ink(Accent) : Brushes.Transparent;
            b.CornerRadius = new(0);
            if (active) b.Background = colors.Light ? Tint(Accent, 10) : OverlayInk(0x10);
            if (GlassEnabled)
            {
                b.Margin = new(8, 2, 3, 2);
                b.Height = 38;
                b.Padding = new(14, 0, 7, 0);
                b.BorderThickness = new(0);
                b.CornerRadius = new(19);
                b.Background = active ? OverlayInk(colors.Light ? (byte)0x1a : (byte)0x28) : Brushes.Transparent;
                b.Resources["ButtonBackgroundPointerOver"] = OverlayInk(active ? (byte)0x34 : (byte)0x18);
            }
            AutomationProperties.SetName(b, label);
            return b;
        }
        Button Nav(string name, string glyph, int count = 0) => Link(name, glyph, () => Navigate(name), page == name, count);
        var heading = Caption("my music");
        heading.Margin = new(23, 0, 0, 0);
        var back = Btn("", () => Travel(true), "left", hint: "Go back");
        var forward = Btn("", () => Travel(false), "right", hint: "Go forward");
        back.IsEnabled = past.Count > 0; forward.IsEnabled = future.Count > 0;
        back.Height = forward.Height = 30;
        foreach (var direction in new[] { back, forward })
        {
            direction.Resources["ButtonBackgroundDisabled"] = Brushes.Transparent;
            direction.Opacity = direction.IsEnabled ? 1 : .35;
        }
        var history = Line("*,Auto", heading, Row(0, back, forward));
        history.ColumnSpacing = 1;
        history.Margin = new(0, 0, 0, 5);
        var playlists = Caption("playlists");
        playlists.Margin = new(23, 0, 0, 0);
        var listHeader = Line("*,Auto", playlists, Btn("", () => EditPlaylist(false), "plus", hint: "New playlist"));
        listHeader.Margin = new(0, 20, 0, 4);
        var links = Col(1, history,
            Nav("Videos", "video"), Nav("Pear favorites", "heart"),
            Nav("History", "history"), Nav("Downloads", "download"),
            Nav("Queue", "queue", (db["queue"] as System.Text.Json.Nodes.JsonArray)?.Count ?? 0), listHeader);
        var lists = Items(db["playlists"]);
        foreach (var list in lists)
        {
            int id = (int)Num(list, "id");
            links.Children.Add(Link(TextOf(list, "name"), "list", () => Navigate("Playlist", localList: id),
                page == "Playlist" && playlistId == id));
        }
        if (lists.Count == 0)
        {
            var create = Link("New playlist", "list", () => EditPlaylist(false));
            links.Children.Add(create);
        }
        var lower = Col(1, Link("Music tools", "settings", OpenTools), Link("Commands", "command", Palette), Nav("Preferences", "settings"));
        rail.Child = Rows("*,Auto", new ScrollViewer { Content = links }, lower);
    }
}
