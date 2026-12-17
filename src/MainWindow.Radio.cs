// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

namespace PearMusic;

internal sealed partial class MainWindow
{
    // Show a public directory before the account's regional lineup is available.
    // A successful regional response always takes precedence, even if empty.
    private static readonly (string Id, string Name)[] RadioDirectory =
    [
        ("ra.978194965", "Apple Music 1"),
        ("ra.1498155548", "Apple Music Hits"),
        ("ra.1498157166", "Apple Music Country"),
        ("ra.1740613859", "Apple Music Club"),
        ("ra.1740614260", "Apple Music Chill"),
        ("ra.1740613864", "Apple Música Uno")
    ];

    private Control RadioPage()
    {
        var lineup = stations.Loaded ? stations.Songs : RadioDirectory.Select(entry => new JsonObject
        {
            ["id"] = entry.Id,
            ["title"] = entry.Name,
            ["artist"] = "Apple Music Radio",
            ["url"] = $"https://music.apple.com/{Market}/station/{entry.Id}"
        }).ToList();
        bool busy = loadingCollection == stations;
        var title = Col(2, Caption("Apple Music", Accent), DisplayText("Live Radio", 42));
        var action = ApiConnected ? Btn("Refresh", () => FetchStations(), "reload") : Btn(LibraryAction, ConnectLibrary, "user", true);
        action.IsEnabled = !busy && (ApiConnected || (!restoringApi && !apple.Checking));
        var header = Col(8, Line("*,Auto", title, action));
        string message = busy ? "Checking your regional lineup…" : stations.Error != "" ? stations.Error :
            !ApiConnected ? LibraryHint : "";
        if (message != "") header.Children.Add(PageNote(message));
        header.Margin = new(0, 0, 0, 20);
        if (lineup.Count == 0)
            return Rows("Auto,*", header, Empty("No stations available", "Apple Music returned no live stations for this region.",
                "Try again", () => FetchStations()));

        var tiles = new Grid { ColumnSpacing = 16, RowSpacing = 18 };
        for (int i = 0; i < lineup.Count; i++) tiles.Children.Add(RadioTile(lineup[i], i));
        int columns = 0;
        void ArrangeStations(double width)
        {
            int n = Math.Min(lineup.Count, Math.Clamp((int)((width + 16) / 222), 2, 5));
            if (columns == n) return;
            columns = n;
            tiles.ColumnDefinitions = new ColumnDefinitions(string.Join(",", Enumerable.Repeat("*", n)));
            tiles.RowDefinitions = new RowDefinitions(string.Join(",", Enumerable.Repeat("Auto", (lineup.Count + n - 1) / n)));
            for (int i = 0; i < tiles.Children.Count; i++)
            {
                Grid.SetColumn(tiles.Children[i], i % n);
                Grid.SetRow(tiles.Children[i], i / n);
            }
        }
        ArrangeStations(Bounds.Width / scale - (rail.IsVisible ? RailWidth : 0) - 60);
        var scroll = new ScrollViewer { Content = tiles };
        scroll.SizeChanged += (_, e) => ArrangeStations(e.NewSize.Width);
        return Rows("Auto,*", header, scroll);
    }

    private Button RadioTile(JsonObject station, int index)
    {
        string title = TextOf(station, "title");
        string id = TextOf(station, "id");
        var (from, to) = (index % 6) switch
        {
            0 => ("#f24577", "#792148"),
            1 => ("#7454dd", "#371f6d"),
            2 => ("#c8763b", "#632548"),
            3 => ("#4e58dd", "#952587"),
            4 => ("#3289b9", "#164365"),
            _ => ("#d53a43", "#733058")
        };
        var art = Cover(TextOf(station, "artwork"), 240);
        art.Width = double.NaN; art.Height = 216;
        art.Background = PageGradient(from, to);
        string name = title.Replace("Apple Music ", "").Replace("Apple Música ", "");
        var label = DisplayText(name, 44);
        label.Foreground = Brushes.White;
        label.HorizontalAlignment = HorizontalAlignment.Center;
        art.Child = Col(4, Icon("radio", 27, "#ffffff", fixedColor: true), label);
        art.Child.VerticalAlignment = VerticalAlignment.Center;
        art.SizeChanged += (_, e) =>
        {
            if (e.NewSize.Width > 0 && Math.Abs(art.Height - e.NewSize.Width) > .5) art.Height = e.NewSize.Width;
        };
        var state = Caption("Live", Accent);
        var artist = Txt("", 13, "#cbc6d2");
        var transport = new Border { Width = 34, Height = 34, Background = OverlayInk(0x19), CornerRadius = new(17) };
        var byline = Txt(title, 16, bold: true);
        var button = Btn("", () => PlayStation(station));
        button.Content = Col(10, art, Line("*,Auto", Col(3, byline, Line("Auto,*", state, artist)), transport));
        button.HorizontalAlignment = button.HorizontalContentAlignment = HorizontalAlignment.Stretch;
        button.Padding = new(4);
        button.Height = double.NaN;
        Watch(button, () =>
        {
            bool active = TextOf(current, "stationId") == id;
            bool pause = active && (playing || apple.Loading);
            var song = active ? apple.RadioSong : null;
            byline.Text = TextOf(song, "title", title);
            artist.Text = TextOf(song, "artist");
            state.Text = active ? apple.Loading ? "TUNING IN…" : playing ? "ON AIR" : "PAUSED" : "LIVE";
            byline.Foreground = ContentInk(active ? Accent : "#f8f4fb");
            transport.Child = Icon(pause ? "pause" : "play", 17, active ? Accent : "#ffffff");
            string hint = (pause ? "Pause " : "Play ") + title;
            if (song != null) hint += $" · {byline.Text} · {artist.Text}";
            AutomationProperties.SetName(button, hint);
            ToolTip.SetTip(button, hint);
        });
        return button;
    }
}
