// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Controls.Templates;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Styling;
using Avalonia.Threading;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private event Action? songChanged, downloadButtonsChanged;
    private void UpdateSongButtons() => songChanged?.Invoke();
    private void UpdateDownloadButtons() => downloadButtonsChanged?.Invoke();
    private JsonObject? Playlist => Items(db["playlists"]).FirstOrDefault(x => Num(x, "id") == playlistId);
    private List<JsonObject> Songs()
    {
        var songs = page switch
        {
            "Apple Music" or "Pear favorites" => (FavoritePage ? CombinedFavorites() : Collection.Songs).Where(x => new[] { "artist", "album", "title" }.Any(k =>
                TextOf(x, k).Contains(libraryFilter, StringComparison.OrdinalIgnoreCase))).ToList(),
            "History" => Items(db["history"]),
            "Queue" => Items(db["queue"]),
            "Playlist" => Items(Playlist?["tracks"]),
            "Search" or "Videos" => results,
            "Discover" or "Top 50" => charts,
            _ => []
        };
        return sortMode switch
        {
            1 or 2 => songs.OrderBy(s => TextOf(s, sortMode == 1 ? "title" : "artist"), StringComparer.CurrentCultureIgnoreCase).ToList(),
            3 => songs.OrderByDescending(s => Num(s, "plays")).ToList(),
            _ => songs
        };
    }
    private List<JsonObject> Playable() => IsCloudPage && appleView.Kind != "songs" ? [] : Songs().Where(s => TextOf(s, "id").Length > 0).ToList();
    private void Watch(Control c, Action update)
    {
        c.AttachedToVisualTree += (_, _) => { songChanged += update; update(); };
        c.DetachedFromVisualTree += (_, _) => songChanged -= update;
    }
    private Button DownloadButton(JsonObject song)
    {
        var b = Btn("", () => RequestTrackDownload(song), "download", hint: "Download FLAC");
        void Paint()
        {
            var glyph = DownloadGlyph(song);
            bool matched = glyph == "download" && sources?.HasMatch(song) == true;
            var hint = glyph == "check" ? "Saved offline · Play or open folder" : glyph == "timer" ? "Saving FLAC · Show progress" :
                matched ? "Download FLAC" : sourceCts != null ? "Checking your sources…" :
                "No matching source · Configure in Downloads";
            b.Content = Icon(glyph, 18, glyph == "check" ? "#92e6bf" : glyph == "timer" || matched ? Accent : "#afa4bf");
            ToolTip.SetTip(b, hint); AutomationProperties.SetName(b, hint + " · " + TextOf(song, "title"));
        }
        b.AttachedToVisualTree += (_, _) => { downloadButtonsChanged += Paint; sourcesChanged += Paint; Paint(); };
        b.DetachedFromVisualTree += (_, _) => { downloadButtonsChanged -= Paint; sourcesChanged -= Paint; };
        return b;
    }
    private Button More(JsonObject song) => Btn("", () => SongMenu(song), "more", hint: "Song options");
    private void SongMenu(JsonObject song)
    {
        var name = TextOf(song, "title");
        var url = TextOf(song, "url");
        var head = Line("Auto,*,Auto", Cover(TextOf(song, "artwork"), 52),
            Col(3, Txt(name, 17, bold: true), Txt(TextOf(song, "artist"), 13, "#c6bad1")), Btn("", CloseDialog, "close"));
        var menu = Col(5, head);
        void Add(string label, string glyph, Action action)
        {
            var b = Btn(label, () => { CloseDialog(); action(); }, glyph);
            b.HorizontalAlignment = HorizontalAlignment.Stretch; b.HorizontalContentAlignment = HorizontalAlignment.Left;
            b.CornerRadius = new(3); menu.Children.Add(b);
        }
        if (PlaybackSource(song) != null)
        {
            bool prefer = Flag(prefs, "preferLossless");
            Add(prefer ? "Play from Apple Music" : "Try lossless copy", "play", () => PlayCopy(song, !prefer));
        }
        if (FavoriteSongs.Eligible(song))
        {
            string id = TextOf(song, "id");
            Add("Add to Apple library", "plus", () => SaveToAppleLibrary("songs", id, name));
            Add("Add to Apple playlist", "list", () => OpenApplePlaylists(song));
            if (ApiPersonal && LocalHeart(id) && !favoriteFlags.GetValueOrDefault(id))
                Add("Sync this favorite to Apple Music", "reload", () => Run(SaveFavorite(song, true)));
            else
                Add(FavoriteLabel(id), "heart", () => ToggleFavorite(song));
            if (ApiPersonal && LocalHeart(id))
                Add("Remove only from this device", "close", () => Send("unstarLocal", new { track = song }));
        }
        Add("Play next", "next", () => Send("playNext", new { track = song }));
        Add("Add to queue", "queue", () => Send("enqueue", new { track = song }));
        Add("Add to playlist", "plus", () => PickPlaylist(song));
        Add(DownloadGlyph(song) == "check" ? "Play saved copy" : "Download FLAC", DownloadGlyph(song), () => RequestTrackDownload(song));
        if (AppleView.AlbumId(song) is { Length: > 0 } albumId)
            Add("View album", "music", () => Navigate("Apple Music", new AppleView("catalog-albums", albumId,
                TextOf(song, "album", "Album"), TextOf(song, "artwork"), TextOf(song, "artist"))));
        Add("Copy catalog ID", "link", () => Copy(TextOf(song, "id")));
        if (MusicSurface.IsMusic(url))
        {
            Add("Copy Apple Music link", "link", () => Copy(url));
        }
        Add("More by this artist", "search", () => { search.Text = TextOf(song, "artist"); Search(search.Text); });
        Dialog(new ScrollViewer { Content = menu }, 410);
    }
    private async void Copy(string text)
    {
        try { if (Clipboard != null) { await Clipboard.SetTextAsync(text); Toast("Copied"); } }
        catch (Exception) { Toast("Clipboard unavailable."); }
    }
    private void PickPlaylist(JsonObject song)
    {
        var options = Col(5, Btn("Create playlist", () => EditPlaylist(false, song), "plus"));
        foreach (var p in Items(db["playlists"]))
            options.Children.Add(Btn(TextOf(p, "name"), () =>
            {
                CloseDialog(); Send("addToPlaylist", new { playlist = (int)Num(p, "id"), track = song });
            }, "list"));
        Dialog(Col(10, Line("*,Auto", Txt("Add to playlist", 21, bold: true), Btn("", CloseDialog, "close")),
            new ScrollViewer { Content = options, MaxHeight = 340 }), 390);
    }
    private void EditPlaylist(bool rename, JsonObject? song = null)
    {
        var field = Input("Playlist name");
        if (rename) field.Text = TextOf(Playlist, "name");
        void Save()
        {
            if (string.IsNullOrWhiteSpace(field.Text)) return;
            Send(rename ? "renamePlaylist" : "newPlaylist", new { name = field.Text.Trim(), playlist = playlistId, track = song });
            CloseDialog();
        }
        field.KeyDown += (_, e) => { if (e.Key == Key.Enter) { e.Handled = true; Save(); } };
        Dialog(Col(16, Txt(rename ? "Rename playlist" : "New playlist", 22, bold: true), field,
            Line("*,Auto,Auto", new Border(), Btn("Cancel", CloseDialog), Btn("Save", Save, primary: true))), 410);
    }
    private void Confirm(string label, string topic)
    {
        Dialog(Col(18, Txt(label, 18, bold: true), Line("*,Auto,Auto", new Border(), Btn("Cancel", CloseDialog),
            Btn("Confirm", () =>
            {
                CloseDialog(); Send(topic, new { playlist = playlistId });
                if (topic == "deletePlaylist") Navigate("Discover");
            }, primary: true))), 430);
    }

    private Control SongRow(JsonObject song, int index, List<JsonObject> list)
    {
        bool queue = page == "Queue", playlist = page == "Playlist", compact = Flag(prefs, "compact");
        string id = TextOf(song, "id");
        var number = Txt($"{index + 1:D2}", 13, "#a798b3"); number.TextAlignment = TextAlignment.Center;
        var name = Txt(TextOf(song, "title"), 15, bold: true);
        var label = Col(2, name, Txt(TextOf(song, "artist"), 13, "#b3a9c0"));
        double secs = Num(song, "duration");
        var time = Txt(id == "" ? "Unavailable" : secs > 0 ? TimeText(secs) : "", 13, "#b9aec4");
        var actions = Row(1);
        if (queue)
        {
            var up = Btn("", () => Send("moveQueued", new { position = index, to = index - 1 }), "up", hint: "Move up"); up.IsEnabled = index > 0;
            var down = Btn("", () => Send("moveQueued", new { position = index, to = index + 1 }), "down", hint: "Move down"); down.IsEnabled = index + 1 < list.Count;
            actions.Children.Add(up); actions.Children.Add(down);
        }
        if (queue || playlist) actions.Children.Add(Btn("", () => Send(queue ? "removeQueued" : "removeFromPlaylist",
            new { position = index, playlist = playlistId, track = song }), "close", hint: "Remove"));
        if (FavoritePage && LocalHeart(id) && FavoriteSongs.Eligible(song))
        {
            var sync = Btn("Sync", () => Run(SaveFavorite(song, true)), "reload", hint: "Sync this song to Apple Music");
            Watch(sync, () =>
            {
                sync.IsVisible = ApiPersonal && !favoriteFlags.GetValueOrDefault(id);
                sync.IsEnabled = !savingFavorites.Contains(id);
            });
            actions.Children.Add(sync);
        }
        actions.Children.Add(Heart(song)); actions.Children.Add(DownloadButton(song)); actions.Children.Add(More(song));
        var art = Cover(TextOf(song, "artwork"), compact ? 34 : 45);
        var album = Txt(Num(song, "plays") > 0 ? $"{Num(song, "plays")} plays" : TextOf(song, "album"), 13, "#b2a8be");
        var line = queue ? Line("27,Auto,*,Auto,Auto", number, art, label, time, actions) :
            Line("27,Auto,5*,3*,Auto,Auto", number, art, label, album, time, actions);
        void Play()
        {
            if (queue) PlayQueued(index);
            else if (TextOf(current, "id") == id && !isLocal && duration > 0) Toggle();
            else if (IsCloudPage) { var matches = Playable(); PlayFrom(matches, matches.IndexOf(song)); }
            else PlayFrom(list, index);
        }
        var row = Btn("", Play);
        row.Content = line; row.Height = compact ? 50 : 64;
        row.HorizontalAlignment = row.HorizontalContentAlignment = HorizontalAlignment.Stretch;
        row.CornerRadius = new(3); row.Padding = new(8, 0);
        row.IsEnabled = id.Length > 0;
        AutomationProperties.SetName(row, TextOf(song, "title") + " · " + TextOf(song, "artist"));
        row.PointerReleased += (_, e) => { if (e.InitialPressMouseButton == MouseButton.Right) SongMenu(song); };
        Watch(row, () =>
        {
            bool active = id != "" && id == TextOf(current, "id");
            number.Text = active && playing ? "▮▮" : $"{index + 1:D2}";
            name.Foreground = ContentInk(active ? Accent : "#f9f4ff"); number.Foreground = ContentInk(active ? Accent : "#a798b3");
            row.Background = active ? OverlayInk(0x13) : Brushes.Transparent;
        });
        return row;
    }
    private Control TrackList(List<JsonObject> songs)
    {
        return new ListBox
        {
            Background = Brushes.Transparent,
            BorderThickness = new(0),
            Padding = new(0),
            ItemsSource = Enumerable.Range(0, songs.Count).ToArray(),
            ItemTemplate = new FuncDataTemplate<int>((index, _) => SongRow(songs[index], index, songs)),
            Styles ={new Style(s=>s.OfType<ListBoxItem>()) {Setters={
                new Setter(PaddingProperty,new Thickness(0)), new Setter(MarginProperty,new Thickness(0,1)),
                new Setter(HorizontalContentAlignmentProperty,HorizontalAlignment.Stretch) }}}
        };
    }
    private Control Empty(string title, string explanation, string label, Action action)
    {
        var detail = Txt(explanation, 14, "#c5b9ce");
        detail.TextWrapping = TextWrapping.Wrap; detail.TextAlignment = TextAlignment.Center;
        var box = Col(14, Icon("music", 39, Accent), DisplayText(title, 30), detail, Btn(label, action, primary: true));
        box.HorizontalAlignment = HorizontalAlignment.Center; box.VerticalAlignment = VerticalAlignment.Center; box.MaxWidth = 470;
        foreach (var item in box.Children) item.HorizontalAlignment = HorizontalAlignment.Center;
        return box;
    }
    private Control ExplorePage()
    {
        var songs = Songs();
        if (page == "Discover" && songs.Count > 0) return Discover(songs);
        var title = page switch { "Search" => "Results for “" + query + "”", "Playlist" => TextOf(Playlist, "name", "Playlist"), _ => page };
        var actions = Row(4);
        void Add(string text, Action action, string glyph = "", bool primary = false) => actions.Children.Add(Btn(text, action, glyph, primary));
        if (page == "Search") Add("Videos", () => Navigate("Videos", searchFor: query), "video");
        if (page == "Top 50") Add("", () => FetchCharts(true), "reload");
        if (page == "Playlist")
        {
            Add("Rename", () => EditPlaylist(true));
            Add("Delete", () => Confirm("Delete this playlist?", "deletePlaylist"));
        }
        if (songs.Count > 0)
        {
            if (page == "History") Add("Clear history", () => Confirm("Clear listening history and stats?", "clearHistory"));
            if (page == "Queue") Add("Clear queue", () => Confirm("Clear the queue?", "clearQueue"));
            if (page is "Search" or "History" or "Playlist")
                Add(new[] { "Original", "Title", "Artist", "Plays" }[sortMode], () => { sortMode = (sortMode + 1) % (page == "History" ? 4 : 3); RefreshPage(); }, "down");
            Add(page == "Queue" ? "Play next" : "Play all", () => { if (page == "Queue") PlayQueued(0); else PlayFrom(songs, 0); }, "play", true);
        }
        var head = Col(12, Line("*,Auto", DisplayText(page == "Playlist" || page == "Search" ? title : title.ToLowerInvariant(), 44), actions));
        if (page == "History" && songs.Count > 0) head.Children.Add(Txt($"{Num(db["stats"], "plays")} plays    ·    {Num(db["stats"], "uniqueTracks")} songs    ·    Top artist    {TextOf(db["stats"], "topArtist")}", 14, Accent));
        head.Margin = new(0, 0, 0, 16);
        if (songs.Count > 0) return Rows("Auto,*", head, TrackList(songs));
        bool chart = page is "Top 50" or "Discover", isSearch = page == "Search";
        var msg = page switch
        {
            "History" => "Songs you play will appear here.",
            "Queue" => "Choose Play next or Add to queue from a song menu.",
            "Playlist" => "Add songs using the song menu.",
            "Search" => searching ? "Searching…" : searchError != "" ? searchError : "Try a different artist or song.",
            _ => gettingCharts ? "Loading this chart…" : chartError != "" ? chartError : "No chart available."
        };
        return Rows("Auto,*", head, Empty(chart || isSearch ? "Apple Music" : "No songs yet", msg,
            chart || isSearch ? "Try again" : "Discover music", () => { if (chart) FetchCharts(true); else if (isSearch) Search(query); else Navigate("Discover"); }));
    }
}
