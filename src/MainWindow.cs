// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json;
using System.Text.Json.Nodes;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Threading;

namespace PearMusic;

internal sealed partial class MainWindow : Window
{
    private readonly Client client;
    private readonly DesktopMedia media;
    private readonly PlaybackEngine engine;
    private ApplePlayer apple => engine.Apple;
    private LocalPlayer local => engine.Local;
    private readonly JsonObject prefs = Settings.Read();
    private JsonObject db = new();
    private readonly Border frame = new(), body = new(), rail = new(), top = new(), content = new(), footer = new();
    private readonly LayoutTransformControl canvas = new();
    private readonly Bitmap logo;
    private Button account = null!;
    private TextBox search = null!;
    private string page = "Discover", query = "", libraryFilter = "", chartError = "", searchError = "";
    private int playlistId, sortMode;
    private bool closing, closed, mini, gettingCharts, searching, login;
    private List<JsonObject> charts = [], results = [];
    private readonly DispatcherTimer pulse = new() { Interval = TimeSpan.FromMilliseconds(500) };
    private long sleepAt;
    private double scale => mini ? 1 : Math.Clamp(Num(prefs, "scalePercent", 100) / 100, .85, 1.25);
    private string Market => TextOf(prefs, "market", "th");
    private string Accent { get; set; } = ThemeColors.Pear;
    private string KeyFor(string id) => TextOf(prefs["keys"], id, Shortcuts[id].Key);
    private static readonly Dictionary<string, string> Markets = new()
    {
        ["th"] = "Thailand",
        ["jp"] = "Japan",
        ["us"] = "United States",
        ["gb"] = "United Kingdom",
        ["kr"] = "South Korea",
        ["au"] = "Australia",
        ["de"] = "Germany",
        ["fr"] = "France",
        ["ca"] = "Canada",
        ["br"] = "Brazil",
        ["in"] = "India",
        ["tw"] = "Taiwan",
        ["sg"] = "Singapore",
        ["hk"] = "Hong Kong",
        ["id"] = "Indonesia",
        ["my"] = "Malaysia",
        ["ph"] = "Philippines",
        ["vn"] = "Vietnam",
        ["it"] = "Italy",
        ["es"] = "Spain",
        ["mx"] = "Mexico"
    };

    internal MainWindow(string[] args)
    {
        using var image = typeof(MainWindow).Assembly.GetManifestResourceStream("PearMusic.assets.pear-music.png")!;
        logo = new Bitmap(image);
        base.Icon = new WindowIcon(logo);
        Title = "Pear Music"; Width = 1240; Height = 860;
        PropertyChanged += (_, e) =>
        {
            if (e.Property == ActualTransparencyLevelProperty) UpdateBackdrop();
        };
        ApplyWindowTheme();
        WindowStartupLocation = WindowStartupLocation.CenterScreen;
        var shell = Line("Auto,*", rail, content);
        shell.ColumnSpacing = 0;
        foreach (var item in shell.Children) item.VerticalAlignment = VerticalAlignment.Stretch;
        body.Child = Rows("Auto,*", top, shell);
        content.ClipToBounds = true;
        frame.Child = new Grid { Children = { glassScene, Rows("*,Auto", body, footer) } };
        InitGlass();
        canvas.Child = new Grid { Children = { frame, overlay, banner } };
        Content = canvas;
        overlay.PointerPressed += (_, e) => { if (e.Source == overlay) CloseDialog(); };
        banner.PointerPressed += (_, _) => banner.IsVisible = false;
        fade.Tick += (_, _) => { fade.Stop(); banner.IsVisible = false; };
        client = new Client((topic, json, error, token) => Dispatcher.UIThread.Post(() =>
        {
            if (!closing && !token.IsCancellationRequested) Reply(topic, JsonNode.Parse(json) as JsonObject ?? new(), error);
        }));
        engine = new PlaybackEngine(new MusicSurface(), action => Dispatcher.UIThread.Post(action));
        engine.Changed += () => { if (!closing) UpdatePlayback(); };
        engine.Issue += message => { if (!closing) Toast(message); };
        engine.ResetMixer += () => { if (!closing) CancelMix(true); };
        spatial = new SpatialOutput(RouteLocal, SpatialLost, NeedsGraph);
        spatialChanged += RefreshScene;
        media = new DesktopMedia((action, value) => Dispatcher.UIThread.Post(() => MediaCommand(action, value)));
        apple.Changed += PlayerChanged;
        apple.Issue += Toast;
        apple.LoginRequired += () =>
        {
            if (closing) return;
            Toast("Sign in to Apple Music to continue listening.");
        };
        engine.Finished += () => { if (!closing) Advance(false, true); };
        pulse.Tick += (_, _) =>
        {
            if (closing) return;
            long now = Environment.TickCount64;
            if (room is { Active: false }) { StopRoom(); Toast("Listening room closed"); }
            if (sleepAt > 0 && now >= sleepAt) { sleepAt = 0; Pause(); Toast("Sleep timer finished"); }
            if (lossless?.Failed == true)
            {
                engine.ReleaseLocal();
                Toast("The audio transfer stopped early. Check the connection and try again.");
                UpdatePlayback();
            }
            else if (isLocal) UpdatePlayback();
            TickLastFm();
            TickCider();
            TickLoop(now);
            TickMix(now);
        };
        volume = Flag(prefs, "rememberVolume", true) ? Math.Clamp(Num(prefs, "level", 0.7), 0, 1) : .7;
        if (volume > 0) lastVolume = volume;
        ConfigurePlayer();
        bool offlineStart = args.Contains("--downloads") || args.Contains("--atmos"), signIn = args.Contains("--sign-in");
        bool favoritesStart = args.Contains("--favorites");
        page = offlineStart ? "Downloads" : signIn || args.Contains("--library") ? "Apple Music" :
            favoritesStart ? "Pear favorites" : args.Contains("--videos") ? "Videos" : "Discover";
        if (offlineStart || signIn || args.Contains("--maximized")) WindowState = WindowState.Maximized;
        AddHandler(KeyDownEvent, HandleKey, RoutingStrategies.Tunnel);
        Opened += (_, _) =>
        {
            // Public catalog browsing never launches the playback engine.
            if (!offlineStart)
            {
                FetchCharts(repaint: false);
                if (signIn) SignIn();
            }
            InitializeTray();
            Repaint();
            Run(RestoreApi());
            if (args.Contains("--atmos")) Dispatcher.UIThread.Post(() => OpenAtmos(args is ["--atmos", var path] && Path.IsPathFullyQualified(path) ? path : null));
            else if (args.Contains("--mix")) Dispatcher.UIThread.Post(OpenMix);
            else if (args.Contains("--gecko")) Dispatcher.UIThread.Post(OpenGecko);
            else if (args.Contains("--api-setup")) Dispatcher.UIThread.Post(OpenApiSetup);
            else if (args.Contains("--tools")) Dispatcher.UIThread.Post(OpenTools);
            Send("library"); RefreshDownloads();
            ReloadSources();
            pulse.Start();
            if (TextOf(prefs, "impulse") is { Length: > 0 } ir) SelectImpulse(ir);
            if (NeedsGraph(RenderOutput)) Run(ChangeMix(true));
        };
        Closing += Shutdown;
    }

    private async void Shutdown(object? sender, WindowClosingEventArgs e)
    {
        if (closed) return;
        e.Cancel = true;
        if (closing) return;
        closing = true;
        RefreshGlass();
        CloseLastFm();
        var pluginWrites = StopCider();
        StopAirPlay();
        CloseCast();
        apiLifetime.Cancel();
        apiLifetime.Dispose();
        StopRoom();
        LeaveRoom();
        engine.CancelSelection();
        DisposeTray();
        pulse.Stop(); fade.Stop(); sourceCts?.Cancel(); Hide();
        Settings.Write(prefs);
        media.Dispose();
        spatial.Dispose();
        try { await Task.WhenAll(engine.DisposeAsync().AsTask(), client.Close(), pluginWrites).WaitAsync(TimeSpan.FromSeconds(7)); }
        catch (Exception) { /* Exit even if an external process has stopped responding. */ }
        // RefreshGlass cancels pending work, but the renderer may already
        // be inside a native GL call. Keep the dispatcher alive until its
        // worker releases the context. No new refresh can start while closing.
        await glassWorker.WaitAsync();
        glassWorker.Release();
        closed = true;
        Dispatcher.UIThread.Post(Close);
    }
    private async void Run(Task operation)
    {
        try { await operation; }
        catch (Exception) { if (!closing) Toast("Apple Music couldn’t complete that action. Try again."); }
    }
    private void ConfigurePlayer()
    {
        if (api != null && api.CatalogMarket != Market)
        {
            api.CatalogMarket = Market;
            ClearCollections();
        }
        apple.Market = Market; apple.AllowPreviews = Flag(prefs, "allowPreviews");
        engine.SetVolume(volume);
        ConfigureSpeed();
    }
    private void SaveSettings()
    {
        if (!Settings.Write(prefs)) Toast("Couldn’t save preferences. Check your configuration folder.");
        ConfigurePlayer(); Report();
    }
    private void ApplySettings() { SaveSettings(); Repaint(); }
    private void ResetSettings()
    {
        var profiles = prefs["profiles"]?.DeepClone();
        var market = Market;
        var packs = prefs["commandPlugins"]?.DeepClone();
        var enabled = prefs["pluginEnabled"]?.DeepClone();
        phrase = null;
        var smart = prefs["smartPlaylists"]?.DeepClone();
        var folder = (string?)prefs["folder"]; var manifest = TextOf(prefs, "manifest");
        prefs.Clear();
        foreach (var kv in Settings.Defaults()) prefs[kv.Key] = kv.Value?.DeepClone();
        prefs["profiles"] = profiles ?? new JsonArray(); prefs["market"] = market;
        if (packs != null) prefs["commandPlugins"] = packs;
        if (enabled != null) prefs["pluginEnabled"] = enabled;
        if (smart != null) prefs["smartPlaylists"] = smart;
        if (folder != null) prefs["folder"] = folder;
        prefs["manifest"] = manifest;
        if (spatial.Mix != null) Run(ChangeMix(false));
        SelectImpulse("");
        volume = .7; shuffle = false; repeat = 0; ApplySettings();
    }
    private void Send(string topic, object? data = null, LosslessTrack? reuse = null)
    {
        if (!closing) client.Dispatch(topic, data == null ? "{}" : JsonSerializer.Serialize(data), reuse);
    }
    private void Reply(string topic, JsonObject data, string error)
    {
        if (PageReply(topic, data, error)) return;
        switch (topic)
        {
            case "charts":
                gettingCharts = Flag(data, "refreshing"); chartError = error;
                if (Flag(data, "stale")) Toast("Offline · showing saved charts");
                // Keep the cached view, scroll position and artwork when
                // the background refresh confirms the same chart.
                if (Flag(data, "unchanged") && charts.Count > 0) return;
                if (error == "") charts = Items(data["tracks"]);
                if (ShowsCharts) RefreshPage();
                return;
            case "search":
                if (page is not ("Search" or "Videos") || query == "") return;
                searching = false; searchError = error; results = Items(data["tracks"]);
                RefreshPage();
                return;
        }
        if (error != "") { Toast(error); return; }
        if (topic == "library")
        {
            db = data; Sidebar(); UpdateSongButtons();
            if (FavoritePage || page is "Playlist" or "History" or "Queue") RefreshPage();
        }
        if (topic is "playTrack" or "playNext")
        {
            SelectTrack(data, topic == "playNext");
        }
    }
    private bool ShowsCharts => page is "Discover" or "Top 50" || page == "Videos" && query == "";
    private void FetchCharts(bool refresh = false, bool repaint = true)
    {
        chartError = ""; gettingCharts = true;
        Send("charts", new { market = Market, refresh });
        if (repaint && ShowsCharts && charts.Count == 0) RefreshPage();
    }
    private void Search(string text)
    {
        var input = text.Trim();
        var target = CatalogLink.Parse(input, out var id);
        switch (target)
        {
            case CatalogTarget.Video:
            case CatalogTarget.Song:
                // A single-track selection leaves the explicit queue intact.
                PlayFrom([target == CatalogTarget.Video ? CatalogLink.Video(id, Market, KnownSongs()) : CatalogLink.Track(id, KnownSongs())], 0);
                search.Text = page is "Search" or "Videos" ? query : "";
                Focus();
                return;
            case CatalogTarget.InvalidSong:
                Toast("Check the Apple Music link and try again.");
                return;
            case CatalogTarget.Browse:
                if (CatalogLink.Collection(input) is { } item)
                {
                    search.Clear();
                    Navigate("Apple Music", item);
                }
                else Toast("Paste a song, video, artist, album or playlist link.");
                return;
        }
        if (page == "Videos") { Navigate("Videos", searchFor: input); return; }
        if (input.Length == 0) { Navigate("Discover"); return; }
        Navigate("Search", searchFor: input);
    }
    private IEnumerable<JsonObject> KnownSongs()
    {
        yield return apple.Track;
        foreach (var song in library.Songs.Concat(appleFavorites.Songs).Concat(results).Concat(charts)) yield return song;
        foreach (var key in new[] { "favorites", "queue", "history" })
            if (db[key] is JsonArray songs)
                foreach (var song in songs.OfType<JsonObject>()) yield return song;
        foreach (var playlist in Items(db["playlists"]))
            if (playlist["tracks"] is JsonArray tracks)
                foreach (var song in tracks.OfType<JsonObject>()) yield return song;
    }
    private void SignIn()
    {
        LeaveRoom();
        if (apple.Authorized) { Run(apple.Show()); return; }
        login = true;
        Run(apple.SignIn());
        AccountUI();
    }
    private string accountState = "";
    private void PlayerChanged()
    {
        if (closing) return;
        if (login && apple.Authorized) { login = false; Activate(); }
        if (apple.SessionError != "" || (!apple.Checking && !apple.SigningIn && apple.AccountStatus == "guest")) login = false;
        SyncLibraryConnection();
        AccountUI();
        UpdatePlayback();
    }
    private void AccountUI()
    {
        string state = $"{apple.Authorized}/{apple.SigningIn}/{apple.Checking}/{apple.SessionError}/{login}";
        if (accountState == state) return;
        accountState = state;
        // Opening the player may publish Checking synchronously. Toolbar
        // and Repaint will use that state on the first layout.
        if (account == null) return;
        UpdateAccount();
        if (IsCloudPage || page == "Radio") RefreshPage();
    }

    private void RefreshPage()
    {
        string view = IsCloudPage ? $"{page}/{appleView.Category}/{appleView.Id}" : page;
        bool changed = lastView != "" && lastView != view;
        bool backwards = PivotIndex(page) < PivotIndex(lastView.Split('/')[0]);
        lastView = view;
        bool panorama = page == "Discover" && charts.Count > 0;
        content.Padding = panorama ? new Thickness(0) : new Thickness(30, 11, 30, 12);
        content.Child = page switch
        {
            "Downloads" => DownloadsPage(),
            "Preferences" => PreferencesPage(),
            "Apple Music" or "Pear favorites" => CloudPage(),
            "Radio" => RadioPage(),
            "Videos" => VideosPage(),
            _ => ExplorePage()
        };
        if (changed) Sweep(content.Child, backwards ? -1 : 1);
    }
    private void Repaint()
    {
        ApplyWindowTheme();
        MinWidth = mini ? 530 : Math.Round(980 * scale);
        MinHeight = mini ? 100 : Math.Round(698 * scale);
        canvas.LayoutTransform = new ScaleTransform(scale, scale);
        body.IsVisible = !mini;
        Sidebar(); Toolbar(); RefreshPage(); BuildDeck(); UpdatePlayback();
    }
}
