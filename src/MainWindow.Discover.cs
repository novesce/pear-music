// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using PathShape = Avalonia.Controls.Shapes.Path;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private int rank;

    private Control Discover(List<JsonObject> songs)
    {
        var hero = new Border
        {
            IsVisible = Flag(prefs, "showHero", true), ClipToBounds = true,
            CornerRadius = new(GlassEnabled ? 24 : 0),
            Margin = GlassEnabled ? new(28, 0, 30, 0) : new(0)
        };
        int featured = Math.Min(5, songs.Count);
        TextBlock? headline = null;
        void Feature(int at, int direction = 0)
        {
            rank = (at + featured) % featured;
            var view = Spotlight(songs, rank, featured, offset => Feature(rank + offset, offset), out headline);
            hero.Child = view;
            ScaleTitle();
            if (direction != 0) Sweep(view, direction);
        }
        void ScaleTitle()
        {
            if (headline == null) return;
            double width = hero.Bounds.Width > 0 ? hero.Bounds.Width : 1000;
            headline.FontSize = Math.Clamp(Math.Min(width * .05, hero.Height * .18), 34, 66);
            headline.LetterSpacing = GlassEnabled ? 0 : -headline.FontSize * .018;
            headline.MaxWidth = headline.FontSize * 8.7;
            headline.HorizontalAlignment = HorizontalAlignment.Left;
        }

        var strip = new Border();
        var below = new Border();
        var rotation = DisplayText("Heavy Rotation", 32);
        var open = Btn("Top 50", () => Navigate("Top 50"), "chart");
        open.Content = Row(7, Txt("View top 50", 14, Accent), Icon("right", 16, Accent));
        open.Padding = new(6, 0);
        var heading = Line("*,Auto", rotation, open);
        heading.Margin = new(0, 17, 0, 12);
        var shelf = Col(0, heading, strip, below);
        shelf.Margin = new(28, 0, 30, 18);
        shelf.IsVisible = songs.Count > 1;
        var view = new ScrollViewer { Content = Col(0, hero, shelf) };
        int lastCount = 0;
        void ArrangeShelf(double width, double height)
        {
            if (width <= 0 || height <= 0) return;
            hero.Height = Math.Clamp(height * .49, 244, 464);
            ScaleTitle();
            if (!shelf.IsVisible) return;
            double target = Math.Clamp(height * .302, 145, 229);
            int count = Math.Min(songs.Count - 1, Math.Clamp((int)Math.Round((width - 46) / target), 4, 10));
            if (count == lastCount) return;
            lastCount = count;
            var cards = new Grid { ColumnSpacing = 12 };
            cards.ColumnDefinitions = new ColumnDefinitions(string.Join(",", Enumerable.Repeat("*", count)));
            for (int i = 0; i < count; i++)
            {
                int index = i + 1;
                var card = AlbumTile(songs, index);
                Grid.SetColumn(card, i);
                cards.Children.Add(card);
            }
            strip.Child = cards;
            below.Child = null;
            if (songs.Count > count + 1)
            {
                var label = DisplayText("More to Explore", 32);
                label.Margin = new(0, 25, 0, 12);
                var rows = Col(2, label);
                for (int i = count + 1; i < Math.Min(16, songs.Count); i++)
                    rows.Children.Add(SongRow(songs[i], i, songs));
                below.Child = rows;
            }
        }
        ArrangeShelf(Bounds.Width / scale - (rail.IsVisible ? RailWidth : 0), Bounds.Height / scale - 169);
        if (hero.IsVisible) Feature(rank);
        view.SizeChanged += (_, e) => ArrangeShelf(e.NewSize.Width, e.NewSize.Height);
        hero.SizeChanged += (_, _) => ScaleTitle();
        return view;
    }

    private Control AlbumTile(List<JsonObject> songs, int index)
    {
        var song = songs[index];
        var title = TextOf(song, "title");
        var artist = TextOf(song, "artist");
        var art = Cover(TextOf(song, "artwork"), 200, chart: true);
        art.Width = double.NaN;
        art.SizeChanged += (_, e) =>
        {
            if (e.NewSize.Width > 0 && Math.Abs(art.Height - e.NewSize.Width) >= .5)
                art.Height = e.NewSize.Width;
        };
        var shade = new Border { CornerRadius = art.CornerRadius, Background = Ink("#65000000"), IsVisible = false, Child = Icon("play", 34, "#ffffff", fixedColor: true) };
        var button = Btn("", () => PlayFrom(songs, index));
        button.Height = double.NaN;
        button.HorizontalAlignment = button.HorizontalContentAlignment = HorizontalAlignment.Stretch;
        button.Padding = new(0);
        button.CornerRadius = art.CornerRadius;
        button.Content = new Grid { Children = { art, shade } };
        button.PointerEntered += (_, _) => shade.IsVisible = true;
        button.PointerExited += (_, _) => shade.IsVisible = false;
        button.GotFocus += (_, e) => { if (e.NavigationMethod == NavigationMethod.Tab) shade.IsVisible = true; };
        button.LostFocus += (_, _) => shade.IsVisible = false;
        AutomationProperties.SetName(button, $"Play {title} by {artist}");
        var info = Col(2, Txt(title, 14, bold: true), Txt(artist, 13, "#b4afb9"));
        info.Cursor = Hand;
        info.PointerPressed += (_, e) => { if (e.GetCurrentPoint(info).Properties.IsLeftButtonPressed) PlayFrom(songs, index); };
        var details = Line("*,Auto", info, DownloadButton(song));
        details.ColumnSpacing = 2;
        var tile = Col(9, button, details);
        ToolTip.SetTip(button, $"{title} · {artist}");
        tile.ContextRequested += (_, e) => { e.Handled = true; SongMenu(song); };
        return tile;
    }

    private Control Spotlight(List<JsonObject> songs, int index, int count, Action<int> change, out TextBlock headline)
    {
        var track = songs[index];
        string title = TextOf(track, "title");
        var art = Cover(TextOf(track, "artwork"), 720, panorama: true, chart: true);
        art.Width = art.Height = double.NaN;
        art.CornerRadius = new(0);
        var background = new Grid { ColumnDefinitions = new("37*,63*") };
        Grid.SetColumn(art, 1);
        background.Children.Add(art);

        // Fade the left edge into the type area, keeping the angled bands
        // proportional at any size.
        Color Veil(string original, string alpha) => Color.Parse(colors == ThemeColors.Default
            ? original : "#" + alpha + colors.Panel[1..]);
        var veil = new Border
        {
            Background = new LinearGradientBrush
            {
                StartPoint = RelativePoint.TopLeft, EndPoint = new RelativePoint(1, 0, RelativeUnit.Relative),
                GradientStops = [
                    new GradientStop(Veil("#17121c", "ff"), 0),
                    new GradientStop(Veil("#20241c", "ff"), .37),
                    new GradientStop(Veil("#e11d2119", "ef"), .46),
                    new GradientStop(Veil("#6811150f", "68"), .62),
                    new GradientStop(Veil("#00100818", "00"), .83)
                ]
            }
        };
        var lines = new Canvas { Width = 1200, Height = 320 };
        string BandColor(byte opacity) => $"#{opacity:x2}{Accent[1..]}";
        void Band(string data, byte from, byte to) => lines.Children.Add(
            new PathShape { Data = Geometry.Parse(data), Fill = PageGradient(BandColor(from), BandColor(to)) });
        Band("M300 320L462 0H643L481 320Z", 0x03, 0x20);
        Band("M483 320L645 0H690L528 320Z", 0x1a, 0x48);
        Band("M540 320L702 0H714L552 320Z", 0x31, 0xa3);
        Band("M569 320L731 0H950L788 320Z", 0x18, 0x00);
        var motif = new Viewbox { Child = lines, Stretch = Stretch.Fill, IsHitTestVisible = false };
        var feature = new Grid { Background = Ink("#19131c"), ClipToBounds = true };
        feature.Children.Add(background);
        feature.Children.Add(veil);
        feature.Children.Add(motif);

        string market = Markets.GetValueOrDefault(Market, Market);
        var status = Row(10, Icon("chart", 16, Accent), Caption($"{market}   /   No. {index + 1:D2}", Accent));
        var display = System.Text.RegularExpressions.Regex.Replace(title, @"\([^()]{1,14}\)", m => m.Value.Replace(' ', '\u00a0'));
        headline = DisplayText(display, 50, "#ffffff");
        headline.FontWeight = FontWeight.Normal;
        headline.TextWrapping = TextWrapping.Wrap;
        headline.MaxLines = 2;
        ToolTip.SetTip(headline, title);
        var artist = DisplayText(TextOf(track, "artist"), 24, "#e2d6e3");
        artist.LetterSpacing = -.4;
        var playNow = Btn("", () => PlayFrom(songs, index), "play", true, "Play " + title);
        playNow.Height = playNow.Width = 46;
        playNow.CornerRadius = new(23);
        var actions = Row(10, playNow, Heart(track), DownloadButton(track), More(track));
        actions.Margin = new(0, 12, 0, 0);
        status.Margin = new(0, 0, 0, 6);
        var details = Col(4, status, headline, artist, actions);
        details.Margin = new(30, 0, 0, 0);
        var textArea = new Grid { ColumnDefinitions = new("48*,52*") };
        textArea.Children.Add(details);
        details.VerticalAlignment = VerticalAlignment.Center;
        feature.Children.Add(textArea);

        if (count > 1)
        {
            var cycle = Row(4, Btn("", () => change(-1), "left", hint: "Previous feature"),
                Txt($"{index + 1:D2}  /  {count:D2}", 12, "#ffffff", true),
                Btn("", () => change(1), "right", hint: "Next feature"));
            var glass = Card(cycle, "#b5110e17", 1);
            glass.BorderBrush = OverlayInk(0x47); glass.BorderThickness = new(1);
            glass.VerticalAlignment = VerticalAlignment.Bottom;
            glass.HorizontalAlignment = HorizontalAlignment.Right;
            glass.Margin = new(0, 0, 29, 20);
            feature.Children.Add(glass);
        }
        return feature;
    }
}
