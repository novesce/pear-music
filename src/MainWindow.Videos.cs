// SPDX-License-Identifier: GPL-3.0-only
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Layout;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private Control VideosPage()
    {
        var buttons = Row(6);
        if (query.Length > 0)
            buttons.Children.Add(Btn("Songs", () => Navigate("Search", searchFor: query), "music"));
        if (results.Count > 0 && query.Length > 0)
        {
            var selection = results;
            buttons.Children.Add(Btn("Play all", () => PlayFrom(selection, 0), "play", true));
        }
        var heading = Line("*,Auto", DisplayText("music videos", 44), buttons);
        var grid = new WrapPanel();
        var body = Col(16, heading);
        if (query == "")
        {
            body.Children.Add(Line("*,Auto", PageNote("Search for a title or artist, or paste an Apple Music video link."),
                Btn("Find videos", () => Command("find"), "search", true)));
            var artists = charts.Where(t => TextOf(t, "artist") != "").DistinctBy(t => TextOf(t, "artist")).Take(12);
            if (charts.Count > 0) body.Children.Add(Caption("Explore artists from the Top 50", Accent));
            foreach (var song in artists)
            {
                var artist = TextOf(song, "artist");
                var tile = Btn("", () => Navigate("Videos", searchFor: artist));
                var text = Txt(artist, 15, bold: true);
                text.Width = 138;
                tile.Content = Row(10, Cover(TextOf(song, "artwork"), 56), text);
                tile.Height = double.NaN;
                tile.Padding = new(7);
                tile.Margin = new(0, 0, 6, 8);
                ToolTip.SetTip(tile, artist);
                AutomationProperties.SetName(tile, "Find videos by " + artist);
                grid.Children.Add(tile);
            }
        }
        else if (searching) body.Children.Add(PageNote("Searching Apple Music…"));
        else if (results.Count == 0)
            body.Children.Add(Empty("No videos", searchError != "" ? searchError : "Try a different artist or title.",
                searchError != "" ? "Retry" : "Search again", () => { if (searchError != "") Search(query); else Command("find"); }));
        else
        {
            var list = results;
            body.Children.Add(Caption($"{list.Count} results for “{query}”", Accent));
            for (int i = 0; i < list.Count; i++)
            {
                int index = i;
                var item = list[index];
                var title = TextOf(item, "title");
                var artist = TextOf(item, "artist");
                var image = Cover(TextOf(item, "artwork"), 211);
                image.Height = 119;
                var length = Num(item, "duration");
                var time = Row(4, Icon("play", 11, "#ffffff"));
                if (length > 0) time.Children.Add(Txt(TimeText(length), 12));
                var badge = Card(time, "#cf100e14", 4);
                badge.HorizontalAlignment = HorizontalAlignment.Right;
                badge.VerticalAlignment = VerticalAlignment.Bottom;
                badge.Margin = new(7);
                var card = Col(5, new Grid { Children = { image, badge } }, Txt(title, 15, bold: true), Txt(artist, 13, "#c1bbc9"));
                card.Width = image.Width;
                var button = Btn("", () => PlayFrom(list, index));
                button.Content = card;
                button.Height = double.NaN;
                button.Padding = new(7);
                button.Margin = new(0, 0, 6, 10);
                ToolTip.SetTip(button, title + " · " + artist);
                AutomationProperties.SetName(button, "Watch " + title + " by " + artist);
                var save = Btn("", () => SaveToAppleLibrary("music-videos", TextOf(item, "id"), title),
                    "plus", hint: "Add " + title + " to Apple library");
                save.HorizontalAlignment = HorizontalAlignment.Right;
                save.VerticalAlignment = VerticalAlignment.Top;
                save.Background = Ink(colors == ThemeColors.Default ? "#df15151b" : colors.Panel);
                save.Margin = new(0, 12, 18, 0);
                grid.Children.Add(new Grid { Children = { button, save } });
            }
        }
        body.Children.Add(grid);
        return new ScrollViewer { Content = body };
    }
}
