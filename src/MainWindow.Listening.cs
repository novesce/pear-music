// SPDX-License-Identifier: GPL-3.0-only
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Controls.Templates;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Platform.Storage;
using Avalonia.Threading;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private void OpenListening() => ListeningTab(0);

    private void ListeningTab(int index)
    {
        var heading = Line("Auto,Auto,Auto,*,Auto",
            Btn("Synced lyrics", OpenListening, primary: index == 0),
            Btn("Smart playlists", () => ListeningTab(1), primary: index == 1),
            Btn("Listening stats", () => ListeningTab(2), primary: index == 2),
            new Border(), Btn("", CloseDialog, "close", hint: "Close"));
        Control body = index switch { 1 => SmartLists(), 2 => ListeningStats(), _ => Lyrics() };
        body.Margin = new Thickness(0, 18, 0, 0);
        Dialog(Rows("Auto,*", heading, body), 690);
    }

    private Control Lyrics()
    {
        var store = LyricStorage();
        string Target() => LyricTarget();
        LyricQuery? Catalog()
        {
            if (isLocal) return null;
            double seconds = Num(current, "duration");
            return LyricQuery.Catalog(current, seconds > 0 || apple.Preview ? seconds : duration);
        }
        string key = Target();
        var title = Txt(TextOf(current, "title"), 21, bold: true);
        var note = PageNote("", size: 13);
        var confirmation = Col(8);
        confirmation.IsVisible = false;
        CancellationTokenSource? request = null;
        LyricLine[] lines = [];
        var list = new ListBox
        {
            Background = Brushes.Transparent, BorderThickness = new Thickness(0), MaxHeight = 420,
            ItemTemplate = new FuncDataTemplate<LyricLine>((line, _) =>
            {
                if (line == null) return new Border();
                var button = Btn("", () =>
                {
                    if (key != Target() || duration <= 0 || line.Milliseconds / 1000d > duration)
                    { Toast("Wait until this song is ready to seek."); return; }
                    Seek(line.Milliseconds / 1000d);
                }, hint: "Seek to " + TimeText(line.Milliseconds / 1000d));
                var text = Txt(line.Text.Length == 0 ? "♪" : line.Text, 18);
                text.TextWrapping = TextWrapping.Wrap;
                button.HorizontalAlignment = button.HorizontalContentAlignment = HorizontalAlignment.Stretch;
                button.Height = double.NaN;
                button.Content = Line("55,*", Txt(TimeText(line.Milliseconds / 1000d), 13, Accent), text);
                return button;
            })
        };
        Button browse = null!, clear = null!, find = null!;
        Grid body = null!;
        bool busy = false;
        int previous = -1;
        var pause = Btn("", Toggle, "play");
        var immersive = Btn("Immersive lyrics", OpenImmersiveLyrics, "sparkle");
        var edit = Btn("Edit & sync", OpenLyricEditor, "history");
        var tools = Row(6, immersive, edit);
        tools.IsEnabled = false;
        browse = Btn("Import LRC", () => Prompt(false), "open", true);
        find = Btn("Find lyrics", () => Prompt(true), "search");
        clear = Btn("Clear", () => Load(clearCopy: true), "close", hint: "Remove Pear’s copy of these lyrics");
        body = Rows("Auto,*", Col(8, Line("*,Auto,Auto,Auto,Auto", title, pause, find, browse, clear),
            tools, note, confirmation), list);
        var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(200) };
        void Follow()
        {
            if (closing || !body.IsLoaded) return;
            if (key != Target() || title.Text != TextOf(current, "title")) { OpenListening(); return; }
            var action = playing ? "Pause" : "Play";
            if (AutomationProperties.GetName(pause) != action)
            {
                pause.Content = Icon(playing ? "pause" : "play");
                AutomationProperties.SetName(pause, action);
                ToolTip.SetTip(pause, action);
            }
            int i = LyricLine.Current(lines, position);
            if (previous == i) return;
            previous = list.SelectedIndex = i;
            if (i >= 0) list.ScrollIntoView(i);
        }
        void Ready()
        {
            busy = false;
            confirmation.IsVisible = false;
            confirmation.Children.Clear();
            browse.IsEnabled = tools.IsEnabled = key != "";
            immersive.IsEnabled = lines.Length > 0;
            find.IsVisible = Catalog() != null;
            find.IsEnabled = true;
            clear.IsEnabled = lines.Length > 0;
            list.ItemsSource = lines;
            previous = -1;
            note.Text = key == "" ? "Choose a song to import lyrics. Live radio and videos are unavailable." :
                lines.Length == 0 ? "Import an LRC file or use Edit & sync to time plain text as you listen." :
                "Select a line to seek. Clear removes only Pear’s copy.";
            Follow();
        }
        async void Load(bool clearCopy)
        {
            if (busy || key == "") return;
            busy = true;
            tools.IsEnabled = browse.IsEnabled = clear.IsEnabled = find.IsEnabled = false;
            try
            {
                if (clearCopy) { await Task.Run(() => store.Clear(key)); lines = []; }
                else lines = await Task.Run(() => store.Load(key));
            }
            catch (Exception) { Toast("Couldn’t access saved lyrics for this track."); }
            finally { Ready(); }
        }
        void Prompt(bool online)
        {
            if (busy || key == "" || key != Target()) return;
            var query = online ? Catalog() : null;
            if (online && query == null) { Ready(); return; }
            busy = true;
            tools.IsEnabled = browse.IsEnabled = clear.IsEnabled = find.IsEnabled = false;
            bool replace = lines.Length > 0;
            if (query == null && !replace) { Import(false); return; }
            note.Text = query == null ? "Replace the saved lyrics for this song with another LRC file?" :
                "Search LRCLIB? Pear sends the following catalog details to lrclib.net once and saves matching timed lyrics on this device.";
            if (query != null)
            {
                var details = query.Title + " · " + query.Artist + (query.Album == "" ? "" : " · " + query.Album) +
                    (query.Seconds > 0 ? $" · {query.Seconds} s" : "");
                confirmation.Children.Add(new ScrollViewer { Content = PageNote(details, Accent), MaxHeight = 86 });
                if (replace) confirmation.Children.Add(PageNote("A match will replace the saved lyrics for this song."));
            }
            string action = query == null ? "Choose replacement" : replace ? "Search and replace" : "Search LRCLIB";
            confirmation.Children.Add(Row(6, Btn("Cancel", Ready), Btn(action, () =>
            {
                confirmation.IsVisible = false;
                if (query == null) Import(replace);
                else SearchLyrics(query, replace);
            }, primary: true)));
            confirmation.IsVisible = true;
        }
        async void SearchLyrics(LyricQuery query, bool replace)
        {
            using var stop = new CancellationTokenSource();
            request = stop;
            try
            {
                if (closing || !body.IsLoaded || key != Target()) return;
                if (query != Catalog()) { Toast("Song details changed. Select Find lyrics again."); return; }
                note.Text = "Searching LRCLIB…";
                string? result = await LyricLookup.Shared.Find(query, stop.Token);
                if (closing || !body.IsLoaded || key != Target() || isLocal) return;
                if (string.IsNullOrWhiteSpace(result)) { Toast("No matching synced lyrics on LRCLIB. You can import an LRC file."); return; }
                lines = await Task.Run(() =>
                {
                    using var input = new MemoryStream(Encoding.UTF8.GetBytes(result));
                    return store.Import(key, input, replace);
                }, stop.Token);
                Toast("Synced lyrics saved from LRCLIB.");
            }
            catch (OperationCanceledException) when (stop.IsCancellationRequested) { }
            catch (InvalidDataException e) { Toast(e.Message); }
            catch (Exception) { Toast("Couldn’t retrieve or save lyrics from LRCLIB. Try again later."); }
            finally { request = null; Ready(); }
        }
        async void Import(bool replace)
        {
            try
            {
                if (closing || !body.IsLoaded || key != Target()) return;
                var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
                {
                    Title = "Import synced lyrics",
                    FileTypeFilter = [new FilePickerFileType("Timed lyrics") { Patterns = ["*.lrc", "*.LRC"] }]
                });
                if (files.Count == 0) return;
                using var file = files[0];
                if (closing || !body.IsLoaded || key != Target()) return;
                await using var input = await file.OpenReadAsync();
                lines = await Task.Run(() => store.Import(key, input, replace));
            }
            catch (InvalidDataException e) { Toast(e.Message); }
            catch (Exception) { Toast("Couldn’t import the lyric file. Check the folder permissions."); }
            finally { Ready(); }
        }
        timer.Tick += (_, _) => Follow();
        body.Loaded += (_, _) =>
        {
            timer.Start();
            pause.IsEnabled = key != "";
            if (key != "") Load(false); else Ready();
        };
        body.Unloaded += (_, _) => { timer.Stop(); request?.Cancel(); };
        return body;
    }

    private Control SmartLists()
    {
        List<SmartPlaylist> rules;
        try { rules = prefs["smartPlaylists"]?.Deserialize<List<SmartPlaylist>>()?.Where(r => r is { Valid: true }).Take(50).ToList() ?? []; }
        catch (JsonException) { rules = []; }
        static ComboBox Pick(string label, params string[] options)
        {
            var box = new ComboBox { ItemsSource = options, SelectedIndex = 0, HorizontalAlignment = HorizontalAlignment.Stretch };
            AutomationProperties.SetName(box, label);
            return box;
        }
        var saved = Pick("Saved playlist", "New playlist");
        var name = Input("Playlist name");
        name.MaxLength = 60;
        var artist = Input("Artist contains…");
        artist.MaxLength = 120;
        var from = Pick("Source", "History + favorites", "History", "Favorites");
        var order = Pick("Sort", "Recently played", "Most played", "Song title");
        int[] counts = [0, 1, 2, 5, 10], limits = [10, 25, 50, 100, 250];
        var minimum = Pick("Minimum plays", counts.Select(n => n == 0 ? "Any plays" : $"{n}+ plays").ToArray());
        var limit = Pick("Song limit", limits.Select(n => $"Up to {n}").ToArray());
        limit.SelectedIndex = 2;
        var tally = Txt("", 15, Accent);
        List<JsonObject> matches = [];
        var playList = Btn("Play list", () => Start(0), "play", true);
        var preview = new ListBox
        {
            MaxHeight = 240, BorderThickness = new Thickness(0), Background = Brushes.Transparent,
            ItemTemplate = new FuncDataTemplate<JsonObject>((song, _) =>
            {
                if (song == null) return new Border();
                var row = Btn("", () => Start(matches.IndexOf(song)), hint: "Play " + TextOf(song, "title"));
                row.HorizontalAlignment = row.HorizontalContentAlignment = HorizontalAlignment.Stretch;
                row.Content = Line("Auto,*,*", Icon("play", 14, Accent), Txt(TextOf(song, "title")), Txt(TextOf(song, "artist"), 14, "#bab6c3"));
                return row;
            })
        };
        Button remove = null!;
        remove = Btn("Delete", Delete, "close");
        SmartPlaylist Rule() => new(name.Text?.Trim() ?? "", artist.Text?.Trim() ?? "",
            (SmartSource)from.SelectedIndex, (SmartOrder)order.SelectedIndex,
            counts[Math.Max(0, minimum.SelectedIndex)], limits[Math.Max(0, limit.SelectedIndex)]);
        void Refresh()
        {
            matches = Rule().Match(Items(db["history"]), CombinedFavorites());
            preview.ItemsSource = matches;
            playList.IsEnabled = matches.Count > 0;
            tally.Text = matches.Count == 0 ? "No songs match these rules" : $"{matches.Count} matching songs";
        }
        void Start(int i)
        {
            if (i < 0 || i >= matches.Count) return;
            CloseDialog();
            PlayFrom(matches, i);
        }
        void Select()
        {
            int i = saved.SelectedIndex - 1;
            if (i >= rules.Count) return;
            remove.IsEnabled = i >= 0;
            var rule = i < 0 ? new SmartPlaylist("", "", 0, 0, 0, 50) : rules[i];
            name.Text = rule.Name;
            artist.Text = rule.Artist;
            from.SelectedIndex = (int)rule.Source;
            order.SelectedIndex = (int)rule.Order;
            minimum.SelectedIndex = Array.IndexOf(counts, rule.Minimum);
            limit.SelectedIndex = Array.IndexOf(limits, rule.Limit);
            Refresh();
        }
        void Rebuild(int index)
        {
            saved.ItemsSource = rules.Select(r => r.Name).Prepend("New playlist").ToArray();
            saved.SelectedIndex = index;
            Select();
        }
        void Save()
        {
            var rule = Rule();
            if (!rule.Valid) { Toast("Enter a playlist name and choose your rules."); return; }
            int i = saved.SelectedIndex - 1;
            int duplicate = rules.FindIndex(r => r.Name.Equals(rule.Name, StringComparison.OrdinalIgnoreCase));
            if (duplicate >= 0 && duplicate != i) { Toast("Choose a different playlist name."); return; }
            if (i >= 0) rules[i] = rule;
            else if (rules.Count == 50) { Toast("Remove a smart playlist to save another."); return; }
            else { i = rules.Count; rules.Add(rule); }
            prefs["smartPlaylists"] = JsonSerializer.SerializeToNode(rules);
            SaveSettings();
            Rebuild(i + 1);
        }
        void Delete()
        {
            if (saved.SelectedIndex <= 0) return;
            rules.RemoveAt(saved.SelectedIndex - 1);
            prefs["smartPlaylists"] = JsonSerializer.SerializeToNode(rules);
            SaveSettings();
            Rebuild(0);
        }
        Rebuild(0);
        saved.SelectionChanged += (_, _) => Select();
        foreach (var box in new[] { from, order, minimum, limit }) box.SelectionChanged += (_, _) => Refresh();
        artist.TextChanged += (_, _) => Refresh();
        return new ScrollViewer { Content = Col(12,
            Line("*,*,Auto,Auto", saved, name, Btn("Save", Save, "check"), remove),
            Line("*,*", from, artist), Line("*,*,*", order, minimum, limit),
            PageNote("Rules use up to 150 recent songs and currently loaded Pear favorites. Play counts come from recent history.", size: 13),
            Line("*,Auto", tally, playList), preview) };
    }

    private Control ListeningStats()
    {
        var stats = db["stats"];
        var history = Items(db["history"]);
        var top = history.OrderByDescending(s => Num(s, "plays")).Take(8).ToList();
        var rows = Col(12, Caption("Listening history on this device", Accent),
            Line("*,*,*", Col(4, DisplayText($"{Num(stats, "plays"):N0}", 32), Txt("Song starts")),
                Col(4, DisplayText($"{Num(stats, "uniqueTracks"):N0}", 32), Txt("Unique songs")),
                Col(4, DisplayText($"{CombinedFavorites().Count:N0}", 32), Txt("Loaded favorites"))),
            PageNote("Totals cover up to 2,000 saved song starts. History counts a play when a song starts.", size: 13));
        if (!Flag(prefs, "historyEnabled", true)) rows.Children.Add(PageNote("History is paused in Preferences."));
        if (top.Count == 0) rows.Children.Add(PageNote("Play a song with history enabled to see your top tracks."));
        else
        {
            if (TextOf(stats, "topArtist") != "")
                rows.Children.Add(Card(Line("Auto,*,Auto", Caption("Top artist"), Txt(TextOf(stats, "topArtist"), 18, Accent),
                    Txt($"{Num(stats, "topArtistPlays"):N0} plays"))));
            rows.Children.Add(Caption("Most played among your 150 most recent songs", Accent));
            foreach (var song in top)
                rows.Children.Add(Line("*,*,Auto", Txt(TextOf(song, "title"), 15, bold: true),
                    Txt(TextOf(song, "artist"), 14, "#bab6c3"), Txt($"{Num(song, "plays"):N0} plays", 14, Accent)));
        }
        return new ScrollViewer { Content = rows };
    }
}
