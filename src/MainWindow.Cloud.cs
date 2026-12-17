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
    private Control CloudHeading()
    {
        bool favorites = page == "Pear favorites";
        var actions = Row(5, Btn(favorites ? "Library" : "Pear favorites",
            () => Navigate(favorites ? "Apple Music" : "Pear favorites", new AppleView(appleView.Tab)),
            favorites ? "music" : "star"));
        if (directApi != null) actions.Children.Add(Btn("API", OpenApiSetup, "user"));
        Control title = Col(2, Caption("Apple Music", Accent), DisplayText(favorites ? "Pear Favorites" : "Your Library", 42));
        if (!appleView.Root && CanBrowse)
        {
            var label = appleView.Title;
            if (appleView.Catalog && appleView.Category == "catalog-albums" && Collection.Songs.FirstOrDefault() is { } first)
                label = TextOf(first, "album") is { Length: > 0 } album ? album : label;
            if (appleView.Category == "catalog-albums")
            {
                var albumId = appleView.Id;
                actions.Children.Add(Btn("", () => SaveToAppleLibrary("albums", albumId, label), "plus", hint: "Add album to Apple library"));
            }
            var back = Btn("", () => { if (past.Count > 0) Travel(true); else Navigate(page); }, "left", hint: "Back");
            var art = Cover(appleView.Artwork != "" ? appleView.Artwork : TextOf(Collection.Songs.FirstOrDefault(), "artwork"), 70);
            var text = DisplayText(label, 32);
            ToolTip.SetTip(text, label);
            var byline = appleView.Artist.Length > 0 ? appleView.Artist : appleView.Tab switch
            {
                "artists" => "Artist", "albums" => "Album", _ => "Playlist"
            };
            title = Line("Auto,Auto,*", back, art, Col(3, Caption(byline, Accent), text));
        }
        var header = Line("*,Auto", title, actions);
        var tabs = Row(4);
        foreach (var kind in new[] { "songs", "albums", "artists", "playlists" })
        {
            bool active = appleView.Root && appleView.Category == kind;
            var name = char.ToUpperInvariant(kind[0]) + kind[1..];
            var button = Btn(name, () => Navigate(page, new AppleView(kind)));
            button.Content = Txt(name, GlassEnabled ? 15 : 17, active ? Accent : "#c6c2cf", active);
            if (GlassEnabled)
            {
                button.Height = 34;
                button.CornerRadius = new(17);
                button.Background = active ? Tint(Accent, 13) : Brushes.Transparent;
            }
            else
            {
                button.BorderThickness = new(0, 0, 0, 2);
                button.BorderBrush = active ? Ink(Accent) : Brushes.Transparent;
                button.CornerRadius = new(0);
            }
            tabs.Children.Add(button);
        }
        return Col(7, header, tabs);
    }

    private Control CloudPage()
    {
        var heading = CloudHeading();
        if (!CanBrowse)
        {
            if (FavoritePage && Items(db["favorites"]) is { Count: > 0 } local)
            {
                var connect = Line("*,Auto", PageNote("Saved on this device. " + LibraryHint),
                    Btn(LibraryAction, ConnectLibrary, "user"));
                return Rows("Auto,Auto,*", heading, connect, TrackList(local));
            }
            return Rows("Auto,*", heading, Empty(CheckingLibrary ? "Connecting to Apple Music" : "Connect Apple Music",
                LibraryHint, LibraryAction, ConnectLibrary));
        }
        var source = Collection;
        var kind = appleView.Kind;
        bool fetching = loadingCollection == source;
        bool failed = source.Error != "";
        string message = fetching ? "Loading " + kind + "…" : failed ? source.Error : source.Warning;
        void Retry() => FetchLibrary(failed ? source.RequestOffset > 0 : source.NextOffset.HasValue);
        string next = failed ? "Retry" : source.NextOffset.HasValue ? "Load more " + kind : "Refresh";
        int total = FavoritePage ? CombinedFavorites().Count : source.Songs.Count;
        if (total == 0 && !ShowRelated)
        {
            var label = fetching ? "Loading " + kind + "…" : failed ? "Couldn’t load " + kind :
                source.NextOffset.HasValue ? "No matches on this page" : "No " + kind + " yet";
            var hint = FavoritesOnly ? "Favorite " + kind + " in Apple Music to see them here." :
                "Your Apple Music " + kind + " will appear here.";
            return Rows("Auto,*", heading, Empty(label, fetching ? "Checking your Apple Music library." :
                message != "" ? message : hint, next, Retry));
        }

        var filter = Input("Filter loaded " + kind);
        filter.Text = libraryFilter;
        var count = Txt("", 13, "#bfb2ca");
        var list = new Border();
        var playAll = Btn("Play all", () => PlayFrom(Playable(), 0), "play", true);
        playAll.IsVisible = kind == "songs";
        void Update()
        {
            if (!IsCloudPage || source != Collection) return;
            libraryFilter = filter.Text?.Trim() ?? "";
            var items = Songs();
            var unit = items.Count == 1 ? kind.TrimEnd('s') : kind;
            count.Text = ShowRelated ? $"{items.Count} starred" : libraryFilter != "" ?
                $"{items.Count} of {total}" : $"{items.Count} {unit}" + (source.NextOffset.HasValue ? " loaded" : "");
            playAll.IsEnabled = items.Any(s => TextOf(s, "id") != "");
            list.Child = kind != "songs" ? CollectionTiles(items) : items.Count > 0 ? TrackList(items) :
                Empty("No matches", "Try a different title, artist or album.", "Clear filter", filter.Clear);
        }
        filter.TextChanged += (_, _) => Update();
        Update();
        filter.KeyDown += (_, e) =>
        {
            if (e.Key != Avalonia.Input.Key.Enter) return;
            e.Handled = true;
            if (kind == "songs") PlayFrom(Playable(), 0);
            else if (Songs().FirstOrDefault() is { } first) OpenItem(first);
        };
        var sort = Btn(new[] { "Original", "Title", "Artist" }[sortMode], () =>
        {
            sortMode = (sortMode + 1) % (kind == "artists" ? 2 : 3);
            RefreshPage();
        }, "down");
        var actions = Line("*,Auto,Auto,Auto,Auto", filter, count, sort,
            Btn("", () => FetchLibrary(), "reload", hint: "Refresh " + kind), playAll);
        var load = Btn(next, Retry, "down");
        load.IsVisible = !fetching && (failed || source.NextOffset.HasValue);
        var more = Line("*,Auto", PageNote(message, Accent, 13), load);
        more.IsVisible = message != "" || load.IsVisible;
        var result = Rows("Auto,Auto,*,Auto", heading, actions, list, more);
        result.RowSpacing = 12;
        return result;
    }

    private void OpenItem(JsonObject entry)
    {
        string category = appleView.Catalog ? "catalog-" + appleView.Kind : appleView.Kind;
        Navigate(page, AppleView.Open(category, entry));
    }

    private Control CollectionTiles(List<JsonObject> items)
    {
        var kind = appleView.Kind;
        var body = Col(12);
        if (items.Count > 0)
        {
            if (ShowRelated) body.Children.Add(Caption("Starred " + kind, Accent));
            body.Children.Add(TileGrid(items, OpenItem));
        }
        else if (loadingCollection != Collection && Collection.Error == "")
        {
            var hint = libraryFilter != "" ? "No matches in loaded " + kind + "." :
                Collection.NextOffset.HasValue ? "No matches on this page." : "No starred " + kind + " in your Apple Music library yet.";
            body.Children.Add(PageNote(hint));
        }
        if (ShowRelated)
        {
            var related = AppleView.Related(appleFavorites.Songs, kind)
                .Where(entry => new[] { "title", "artist" }.Any(k => TextOf(entry, k).Contains(libraryFilter, StringComparison.OrdinalIgnoreCase)))
                .ToList();
            if (related.Count > 0)
            {
                if (sortMode != 0) related = related.OrderBy(entry => TextOf(entry, sortMode == 1 ? "title" : "artist"),
                    StringComparer.CurrentCultureIgnoreCase).ToList();
                body.Children.Add(Caption("From favorite songs", Accent));
                body.Children.Add(TileGrid(related, entry =>
                {
                    if (kind == "albums" && TextOf(entry, "id") != "")
                        Navigate(page, AppleView.Open("catalog-albums", entry));
                    else
                    {
                        Navigate(page);
                        libraryFilter = TextOf(entry, "title");
                        RefreshPage();
                    }
                }));
            }
            if (loadingCollection == appleFavorites) body.Children.Add(PageNote("Loading favorite songs…"));
            else if (appleFavorites.Error != "" || appleFavorites.NextOffset.HasValue)
                body.Children.Add(Btn("Show favorite songs", () => Navigate("Pear favorites"), "star"));
        }
        return new ScrollViewer { Content = body };
    }

    private Control TileGrid(List<JsonObject> entries, Action<JsonObject> select)
    {
        bool artists = appleView.Kind == "artists";
        var tiles = new WrapPanel();
        foreach (var entry in entries)
        {
            string name = TextOf(entry, "title"), artist = TextOf(entry, "artist");
            var art = Cover(TextOf(entry, "artwork"), 163);
            if (artists) art.CornerRadius = new(82);
            var text = Txt(name, 15, bold: true);
            var card = Col(6, art, text);
            card.Width = 163;
            if (artists) text.TextAlignment = TextAlignment.Center;
            else if (artist != "") card.Children.Add(Txt(artist, 13, "#c1bbc9"));
            var button = Btn("", () => select(entry));
            button.Content = card;
            button.Height = double.NaN;
            button.Padding = new(7);
            button.Margin = new(0, 0, 4, 8);
            var hint = artist == "" || artists ? name : name + " · " + artist;
            ToolTip.SetTip(button, hint);
            AutomationProperties.SetName(button, hint);
            tiles.Children.Add(button);
        }
        return tiles;
    }
}
