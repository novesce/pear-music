// SPDX-License-Identifier: GPL-3.0-only
using System.Collections.Concurrent;
using System.Text.Json.Nodes;
using PearMusic;

internal static class SignInTests
{
    private static void Check(bool condition, string message)
    {
        if (!condition) throw new Exception("Apple Music check failed: " + message);
    }

    public static void Run()
    {
        ProfileDefaults();
        Check(MusicSurface.IsMusic("https://music.apple.com/us/home"), "secure music origin");
        foreach (var url in new[] {
            "http://music.apple.com/us/home", "https://music.apple.com.example.org/",
            "https://music.apple.com@example.org/", "https://other@music.apple.com/",
            "https://music.apple.com:444/", "https://account.apple.com/", "file:///music.apple.com" })
            Check(!MusicSurface.IsMusic(url), "reject non-player origin");

        var assembly = typeof(ApplePlayer).Assembly;
        foreach (var name in new[] { "MusicKit", "Transport", "Session" })
        {
            using var stream = assembly.GetManifestResourceStream($"PearMusic.src.Apple.{name}.js");
            Check(stream is { Length: > 0 }, "embedded " + name);
        }
        PlayerFlow().GetAwaiter().GetResult();
        LibraryFlow().GetAwaiter().GetResult();
        IdleFlow().GetAwaiter().GetResult();
        VideoFlow().GetAwaiter().GetResult();
    }

    private static void ProfileDefaults()
    {
        var folder = Directory.CreateTempSubdirectory();
        try
        {
            var path = Path.Combine(folder.FullName, "user.js");
            MusicSurface.InitializeProfile(folder.FullName);
            string defaults = File.ReadAllText(path);
            int start = defaults.IndexOf("user_pref(\"dom.ipc.processPrelaunch.enabled\"", StringComparison.Ordinal);
            Check(start > 0 && defaults.Contains("media.eme.enabled"), "lean defaults preserve protected media");
            File.WriteAllText(path, defaults[..start].TrimEnd());
            MusicSurface.InitializeProfile(folder.FullName);
            Check(File.ReadAllText(path) == defaults, "update only an unmodified legacy player profile");
            File.WriteAllText(path, "// custom");
            MusicSurface.InitializeProfile(folder.FullName);
            Check(File.ReadAllText(path) == "// custom", "preserve a custom Firefox configuration");
        }
        finally { folder.Delete(true); }
    }

    // Test only the managed orchestration here. The Node tests run the actual
    // scripts against simulated page controls, media elements and MusicKit.
    private sealed class Page : IMusicSurface, ISuspendableMusicSurface
    {
        public bool IsOpen { get; private set; }
        public bool Interactive { get; private set; }
        public readonly List<bool> Modes = [];
        public bool Authorized, Dialog, Playing, Visible;
        public int StationStops;
        public JsonObject? RadioSong;
        public bool VideoLoaded, VideoPlaying;
        public double VideoPosition, VideoLevel;
        public double? AudioSpeed, VideoSpeed;
        public bool RejectSpeed;
        public int Starts, SignIns;
        public readonly List<string> Pages = [];
        public readonly ConcurrentQueue<string> Requests = new();
        public TaskCompletionSource<JsonNode?>? Delayed, Authorization;
        public bool CheckingAuthorization;
        public event Action? DocumentChanged;

        public void Disconnect()
        {
            Playing = VideoPlaying = VideoLoaded = IsOpen = Visible = false;
            DocumentChanged?.Invoke();
        }

        public Task SuspendAsync()
        {
            IsOpen = false;
            return Task.CompletedTask;
        }

        public Task Navigate(string url, bool interactive)
        {
            Pages.Add(url);
            Modes.Add(interactive);
            Interactive = interactive;
            Visible = Dialog = false;
            Playing = VideoLoaded = VideoPlaying = false;
            IsOpen = true;
            DocumentChanged?.Invoke();
            return Task.CompletedTask;
        }

        public Task<JsonNode?> Evaluate(string script, bool isolated)
        {
            if (!isolated && script.LastIndexOf("(...[", StringComparison.Ordinal) is var start && start >= 0)
            {
                Check(script.StartsWith("globalThis.pearKit?.request(") && script.Length < 1024,
                    "small library call without resending the session adapter");
                var args = JsonNode.Parse(script[(start + 4)..^1])!.AsArray();
                Requests.Enqueue((string)args[1]!);
                Check((string?)args[0] == "GET" && args[2] == null, "read-only player request");
                if (Delayed != null) return Delayed.Task;
                return Value(JsonNode.Parse("""{"ok":true,"data":{"data":[{"id":"th"}]}}"""));
            }
            if (script.StartsWith("// SPDX"))
            {
                return Value(true);
            }
            if (isolated && script.StartsWith("globalThis.pear?.read("))
            {
                var args = JsonNode.Parse("[" + script.Split('(')[1][..^1] + "]")!.AsArray();
                AudioSpeed = (double?)args[2];
                if ((bool?)args[1] == true) { SignIns++; Dialog = true; }
                return Value(new JsonObject
                {
                    ["status"] = Authorized ? "account" : Dialog ? "dialog" : "guest",
                    ["playing"] = Playing,
                    ["speedUnsupported"] = RejectSpeed,
                    ["title"] = Playing ? "Demo" : "",
                    ["duration"] = Playing ? 211d : 0d,
                    ["position"] = Playing ? 102d : 0d,
                    ["protectedAudio"] = Playing && Authorized
                });
            }
            if (!isolated && script.StartsWith("globalThis.pearKit?.read("))
            {
                if (Authorization is { } held)
                {
                    CheckingAuthorization = true;
                    return held.Task;
                }
                var args = JsonNode.Parse("[" + script.Split('(')[1][..^1] + "]")!.AsArray();
                var phase = "idle";
                if (args.Count == 7)
                {
                    Check((string?)args[1] == "" && (bool?)args[2] == false && (string?)args[3] == "",
                        "video requests exclude song, previews and station");
                    VideoLevel = (double)args[5]!;
                    VideoSpeed = (double)args[6]!;
                    if ((string?)args[4] == "456")
                    {
                        if (!Authorized) phase = "guest";
                        else if (!Pages.Last().EndsWith("/us/home")) phase = "storefront";
                        else
                        {
                            phase = "started";
                            VideoLoaded = VideoPlaying = Playing = true;
                        }
                    }
                }
                if (args.Count == 4 && (string?)args[3] is "ra.123" or "ra.456")
                {
                    phase = "started";
                    Playing = true;
                }
                if ((string?)args[1] == "123")
                {
                    if (!Authorized && (bool?)args[2] != true) phase = "guest";
                    else if (!Pages.Last().EndsWith("/us/home")) phase = "storefront";
                    else { phase = "started"; if (!Playing) Starts++; Playing = true; }
                }
                return Value(new JsonObject
                {
                    ["phase"] = phase,
                    ["serial"] = (int)args[0]!,
                    ["authorized"] = Authorized,
                    ["catalogId"] = VideoLoaded ? "456" : Playing ? "123" : "",
                    ["radioSong"] = Playing ? RadioSong?.DeepClone() : null,
                    ["video"] = VideoLoaded ? new JsonObject
                    {
                        ["playing"] = VideoPlaying, ["protectedAudio"] = Authorized,
                        ["title"] = "Film", ["duration"] = 273d, ["position"] = VideoPosition,
                        ["videoWidth"] = 1280, ["videoHeight"] = 720
                    } : null,
                    ["storefront"] = "us"
                });
            }
            if (!isolated && VideoLoaded && script.StartsWith("globalThis.pearKit?.videoControl("))
            {
                var args = JsonNode.Parse("[" + script.Split('(')[1][..^1].Replace('\'', '"') + "]")!.AsArray();
                switch ((string?)args[0])
                {
                    case "pause": VideoPlaying = false; break;
                    case "toggle": VideoPlaying = !VideoPlaying; break;
                    case "seek": VideoPosition = (double)args[1]!; break;
                    default: return Value(false);
                }
                return Value(true);
            }
            if (!isolated && script == "globalThis.pearKit?.stopStation()")
            {
                StationStops++;
                Playing = false;
                return Value(true);
            }
            if (isolated && script.StartsWith("globalThis.pear?.control('pause'"))
            {
                Playing = false;
                return Value(true);
            }
            return Value(null);
        }
        private static Task<JsonNode?> Value(JsonNode? result) => Task.FromResult(result);
        public Task Show() { Check(Interactive, "only bring explicit windows forward"); Visible = true; return Task.CompletedTask; }
        public ValueTask DisposeAsync() => default;
    }

    private static async Task LibraryFlow()
    {
        var page = new Page { Authorized = true };
        await using var player = new ApplePlayer(page);
        var direct = new AppleApi("developer", "user");
        var catalog = new AppleApi("developer", "");
        Check(player.LibraryConnection(null) == null && player.LibraryConnection(catalog) == catalog &&
            player.LibraryConnection(direct) == direct && !page.IsOpen, "public catalog keeps Firefox asleep");
        var signedIn = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        player.Changed += () => { if (player.Authorized) signedIn.TrySetResult(); };
        await player.EnsurePlayer();
        await signedIn.Task.WaitAsync(TimeSpan.FromSeconds(5));
        var session = player.LibraryConnection(null)!;
        Check(session is { UsesPlayer: true, Personal: true } && player.LibraryConnection(catalog) == session &&
            player.LibraryConnection(direct) == direct, "Firefox supplies missing private access only");
        await session.ValidateAsync("th", CancellationToken.None);
        await player.EnsurePlayer();
        Check(page.Requests.SequenceEqual(["/v1/me/storefront"]) && page.Modes.SequenceEqual([false]) &&
            page.Starts == 0 && page.SignIns == 0 && !page.Visible, "reuse a hidden sign-in without playing");
        page.Delayed = new(TaskCreationOptions.RunContinuationsAsynchronously);
        var late = session.Library(0, false, "songs", "", CancellationToken.None);
        page.Disconnect();
        page.Delayed.SetResult(JsonNode.Parse("""{"ok":true,"data":{"data":[]}}"""));
        Check((await late)["error"] != null && player.LibraryConnection(null) == null, "ignore results after a disconnect");
        Check((await session.Library(0, false, "albums", "", CancellationToken.None))["error"] != null &&
            page.Requests.Count == 2, "no further requests from a previous session");
    }

    private static async Task Until(Func<bool> ready)
    {
        using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(7));
        while (!ready()) await Task.Delay(20, cts.Token);
    }

    private static async Task IdleFlow()
    {
        const int idle = 200;
        var page = new Page { Authorized = true };
        await using var player = new ApplePlayer(page, idleMilliseconds: idle) { Market = "us" };
        await player.EnsurePlayer();
        await Until(() => player.Authorized);
        var session = player.LibraryConnection(null) ?? throw new Exception("Missing library connection");
        await Until(() => !page.IsOpen);
        Check(player.Authorized && player.LibraryConnection(null) == session,
            "sleep retains the library without a running browser");

        // Hold the first authorization check so a canceled mutation cannot
        // slip through during a wake shared by two collection requests.
        using var cancel = new CancellationTokenSource();
        page.Authorization = new(TaskCreationOptions.RunContinuationsAsynchronously);
        page.Delayed = new(TaskCreationOptions.RunContinuationsAsynchronously);
        var songs = session.Library(0, false, "songs", "", default);
        var albums = session.Library(0, false, "albums", "", default);
        var write = session.AddToPlaylist("p.test", ["123"], cancel.Token);
        await Until(() => page.CheckingAuthorization);
        cancel.Cancel();
        bool sentEarly = !page.Requests.IsEmpty;
        page.Authorization.SetResult(new JsonObject { ["authorized"] = true });
        page.Authorization = null;
        try { await write.WaitAsync(TimeSpan.FromSeconds(5)); }
        catch (OperationCanceledException) { }
        await Until(() => page.Requests.Count >= 2);
        await Task.Delay(3 * idle);
        Check(!sentEarly && write.IsCanceled && page.Requests.Count == 2 &&
            page.IsOpen && page.Modes.SequenceEqual([false, false]), "one wake, no early dispatch or sleep during requests");
        page.Delayed.SetResult(JsonNode.Parse("""{"ok":true,"data":{"data":[]}}"""));
        var replies = await Task.WhenAll(songs, albums).WaitAsync(TimeSpan.FromSeconds(5));
        Check(replies.All(r => r["error"] == null) && player.LibraryConnection(null) == session,
            "concurrent reads resume on the original library connection");
        await Until(() => !page.IsOpen);

        await player.PlayTrack(CatalogLink.Track("123", []));
        await Until(() => player.Playing);
        await player.Pause();
        await Task.Delay(3 * idle);
        Check(page.IsOpen && !page.Interactive && !player.Playing && page.Starts == 1 && player.Track.Count != 0,
            "a track wakes the hidden player and pause keeps the selection ready");
        await player.Stop();
        await Until(() => !page.IsOpen);

        page.Authorized = false;
        var expired = await session.Library(0, false, "songs", "", default).WaitAsync(TimeSpan.FromSeconds(7));
        Check(expired["error"] != null && page.Requests.Count == 2 && player.LibraryConnection(null) == null,
            "expired authorization on wake invalidates the cached library before dispatch");
        await Until(() => !page.IsOpen);
        Check(!player.Authorized && page.SignIns == 0, "a guest can sleep without opening sign-in");
        await player.Browse("https://music.apple.com/us/radio");
        await Until(() => !player.Checking);
        await Task.Delay(3 * idle);
        Check(page.IsOpen && page.Visible && page.Interactive, "explicitly opened windows stay open");
    }

    private static async Task PlayerFlow()
    {
        var page = new Page();
        await using var player = new ApplePlayer(page) { Market = "th" };
        player.Speed = 1.25;
        player.Speed = double.NaN;
        player.Speed = 3;
        Check(player.Speed == 1.25 && !page.IsOpen, "speed does not start a player or accept unsafe values");
        var issues = new List<string>();
        player.Issue += issues.Add;
        await player.Browse("https://account.apple.com/");
        await player.PlayTrack(new() { ["id"] = "123;invalid" });
        Check(!page.IsOpen && issues.Count == 2, "invalid input rejected before launching the player");
        issues.Clear();

        var login = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var dialog = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var started = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        player.LoginRequired += () => login.TrySetResult();
        player.Changed += () =>
        {
            if (player.AccountStatus == "dialog") dialog.TrySetResult();
            if (player.Playing) started.TrySetResult();
        };
        var timeout = TimeSpan.FromSeconds(6);
        await player.PlayTrack(CatalogLink.Track("123", []));
        await login.Task.WaitAsync(timeout);
        Check(page.Starts == 0 && !page.Visible && !player.Playing, "guest cannot fall back to a preview");
        await player.SignIn();
        await dialog.Task.WaitAsync(timeout);
        Check(page.SignIns == 1 && page.Visible && page.Modes.SequenceEqual([false, true]),
            "request sign-in once from the player");
        page.Authorized = true;
        await started.Task.WaitAsync(timeout);
        Check(player.Authorized && player.ProtectedAudio && player.Duration == 211 && page.Starts == 1 &&
              page.AudioSpeed == 1.25 && player.CanChangeSpeed && player.EffectiveSpeed == 1.25 &&
              page.Modes.SequenceEqual([false, true, false, false]) &&
              page.Pages.Last() == "https://music.apple.com/us/home" && player.Market == "th",
            "resume the original song on the subscription storefront and preserve chart region");
        Check((string?)player.Track["title"] == "Demo" && (string?)player.Track["id"] == "123" &&
              (string?)player.Track["url"] == "https://music.apple.com/song/123", "metadata after playing a song link");
        var declined = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        player.Changed += () => { if (player.Playing && !player.CanChangeSpeed) declined.TrySetResult(); };
        page.RejectSpeed = true;
        player.Speed = 1.5;
        await declined.Task.WaitAsync(timeout);
        Check(player.EffectiveSpeed == 1, "report normal playback when the player declines a speed change");
        page.RejectSpeed = false;
        player.Speed = 1.25;
        await player.Pause();
        Check(!player.Playing && !page.Visible && !page.Playing, "pause and hide");
        var disconnected = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var restarted = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        player.Issue += _ => disconnected.TrySetResult();
        player.Changed += () => { if (player.Playing && page.Starts == 2) restarted.TrySetResult(); };
        page.Disconnect();
        await disconnected.Task.WaitAsync(timeout);
        Check(!player.Authorized && player.Duration == 0 && !player.ProtectedAudio, "discard lost player state");
        await player.Toggle();
        await restarted.Task.WaitAsync(timeout);
        Check(player.Authorized && player.Duration == 211, "reopen the player on the same song");
        Check(!page.Interactive && !page.Visible, "reconnect without raising a window");
        await player.Browse("https://music.apple.com/th/radio");
        Check(page.Interactive && page.Visible, "explicit radio window");
        await player.PlayTrack(new() { ["id"] = "123" });
        Check(!page.Interactive && !page.Visible, "return to background for a catalog song");
        await player.Pause();
        var live = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        player.Changed += () => { if (player.Playing && player.IsStation) live.TrySetResult(); };
        page.RadioSong = new() { ["id"] = "321", ["title"] = "Opening", ["artist"] = "First artist" };
        await player.PlayStation(new() { ["id"] = "ra.123", ["title"] = "Station" });
        await live.Task.WaitAsync(timeout);
        Check(!page.Interactive && player.Duration == 0 && player.Track["id"] == null && page.AudioSpeed == null &&
            player.EffectiveSpeed == 1 && !player.CanChangeSpeed &&
            (string?)player.Track["title"] == "Station", "radio remains live across a song update");
        var first = player.RadioSong!;
        Check(FavoriteSongs.Eligible(first) && !FavoriteSongs.Eligible(player.Track),
            "the song alone can be saved to favorites");
        live = new(TaskCreationOptions.RunContinuationsAsynchronously);
        page.RadioSong = new() { ["title"] = "Interlude", ["artist"] = "Radio host" };
        await live.Task.WaitAsync(timeout);
        Check((string?)player.RadioSong?["title"] == "Interlude" && !FavoriteSongs.Eligible(player.RadioSong!) &&
            (string?)first["id"] == "321", "an unidentified segment cannot reuse the previous heart");
        live = new(TaskCreationOptions.RunContinuationsAsynchronously);
        page.RadioSong = new() { ["id"] = "654", ["title"] = "Next", ["artist"] = "Second artist" };
        await live.Task.WaitAsync(timeout);
        Check((string?)player.RadioSong?["id"] == "654" && player.Duration == 0 && player.Position == 0,
            "a new song updates without changing the live timeline");
        await player.Pause();
        Check(!player.Playing && player.IsStation && !page.Playing && page.StationStops == 1 && player.RadioSong == null,
            "radio pause stops the live stream and keeps the station selected");
        live = new(TaskCreationOptions.RunContinuationsAsynchronously);
        await player.Toggle();
        await live.Task.WaitAsync(timeout);
        Check((string?)player.Track["stationId"] == "ra.123" && player.Duration == 0,
            "resuming retunes the same station");
        live = new(TaskCreationOptions.RunContinuationsAsynchronously);
        page.RadioSong = null;
        await player.PlayStation(new() { ["id"] = "ra.456", ["title"] = "Another station" });
        await live.Task.WaitAsync(timeout);
        Check((string?)player.Track["stationId"] == "ra.456" && !page.Interactive && player.RadioSong == null,
            "switch live stations without opening a window");
        await player.Stop();
        Check(!player.IsStation && !page.Playing && page.StationStops == 2, "radio stop");
    }

    private static async Task VideoFlow()
    {
        var page = new Page();
        await using var player = new ApplePlayer(page) { Market = "th", AllowPreviews = true, Volume = 0 };
        var login = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        player.LoginRequired += () => login.TrySetResult();
        var timeout = TimeSpan.FromSeconds(7);
        await player.PlayTrack(CatalogLink.Video("456", "th", []));
        await login.Task.WaitAsync(timeout);
        Check(page.Visible && !page.VideoLoaded && !player.Preview, "no guest video previews");
        await player.SignIn();
        await Until(() => page.Dialog);
        page.Authorized = true;
        await Until(() => player.Playing);
        Check(player.IsVideo && player.ProtectedAudio && player.Duration == 273 && page.VideoLevel == 0 &&
            page.Visible && page.Modes.SequenceEqual([true, true]) && page.Pages.Last().EndsWith("/us/home"),
            "video remains visible across sign-in and storefront switch");
        Check(player.VideoWidth == 1280 && player.VideoHeight == 720 && (string?)player.Track["title"] == "Film" &&
            (string?)player.Track["id"] == "456" && (string?)player.Track["url"] == "https://music.apple.com/th/music-video/456",
            "video link metadata, dimensions and identity survive decoy audio");
        await player.Pause();
        Check(!page.VideoPlaying && page.Playing, "pause affects video only");
        player.Volume = 0.25;
        player.Speed = 0.75;
        await player.Seek(88);
        await Until(() => player.Position == 88 && page.VideoLevel == 0.25 && page.VideoSpeed == 0.75);
        Check(!page.VideoPlaying && page.AudioSpeed == null && player.EffectiveSpeed == 0.75,
            "speed does not resume video or affect other audio");
        await player.Toggle();
        await Until(() => player.Playing);
        Check(page.VideoPlaying, "toggle resumes video");
        page.Disconnect();
        await Until(() => player.SessionError.Length != 0);
        Check(player.IsVideo && !player.Playing && player.Duration == 0 && player.VideoWidth == 0,
            "closing the video window preserves the selection only");
        await player.Toggle();
        await Until(() => player.Playing);
        Check(page.Visible && page.VideoPlaying && player.IsVideo && player.Duration == 273 &&
            (string?)player.Track["id"] == "456", "Play reopens the same video after closing the window");
        await player.PlayTrack(CatalogLink.Track("123", []));
        await Until(() => player.Playing);
        Check(!player.IsVideo && !page.Visible && !page.Interactive && player.Duration == 211 &&
            player.VideoWidth == 0 && player.VideoHeight == 0, "a song returns to the windowless player");
        player.Market = "us";
        await player.PlayTrack(CatalogLink.Video("456", "us", []));
        await Until(() => player.Playing);
        await player.Stop();
        Check(!player.IsVideo && !page.Visible && !page.Interactive && !player.Playing &&
            player.Track.Count == 0, "stopping to use a separate player closes the video window");
        await player.PlayTrack(CatalogLink.Video("456", "us", []));
        await Until(() => player.Playing);
        int navigations = page.Modes.Count;
        await player.Browse("https://music.apple.com/us/radio");
        Check(page.Visible && page.Interactive && !player.IsVideo && page.Modes.Count == navigations + 1,
            "explicit browsing reuses the video window without a background restart");
    }
}
