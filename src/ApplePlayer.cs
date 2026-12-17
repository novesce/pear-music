// SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

// A media event only wakes a read. Neither commands nor song metadata
// are accepted from the notification channel.
internal interface IMediaEvents
{
    event Action? MediaChanged;
}

internal interface ISuspendableMusicSurface
{
    Task SuspendAsync();
}

internal interface IMusicSurface : IAsyncDisposable
{
    bool IsOpen { get; }
    bool Interactive { get; }
    event Action? DocumentChanged;
    Task Navigate(string url, bool interactive);
    Task<JsonNode?> Evaluate(string script, bool isolated = false);
    Task Show();
}

// All state below belongs to the desktop UI thread. The guest player's sign-in
// form, session and protected audio stay inside Apple's page in MusicSurface.
internal sealed class ApplePlayer : IAsyncDisposable
{
    // Bind the route validator once per document. Library reads and writes
    // then send just the three arguments. No credentials leave MusicKit.
    internal static readonly string Kit = Script("MusicKit") +
        "\n&& ((globalThis.pearKit.request = (\n" + Script("Session") + "\n)), true)";
    private static readonly string Transport = Script("Transport");
    internal static string Script(string name)
    {
        var type = typeof(ApplePlayer);
        using var input = type.Assembly.GetManifestResourceStream($"{type.Namespace}.src.Apple.{name}.js")
            ?? throw new InvalidOperationException("Missing Apple Music player resource.");
        using var reader = new StreamReader(input);
        return reader.ReadToEnd();
    }

    private readonly IMusicSurface surface;
    private readonly CancellationTokenSource lifetime = new();
    private readonly SemaphoreSlim wake = new(0, 1);
    private readonly SemaphoreSlim navigation = new(1);
    private SynchronizationContext? ui;
    private Task? poller;
    private bool active, navigating, attached, checkedSession, requestedLogin, loginWindow;
    private bool pending, resumeAfterLogin, changedStore;
    private int document, serial, preparing;
    private long checkBy, loginBy, playBy, grace, lastRead;
    private readonly int idleMilliseconds;
    private long idleSince;
    private int libraryCalls;
    private bool suspended;
    private TaskCompletionSource<bool>? restoring;
    private double volume = 0.7, speed = 1;
    private bool speedWarning, endArmed;
    private static long Now => Environment.TickCount64;

    public string Market { get; set; } = "th";
    public bool AllowPreviews { get; set; }
    public bool Authorized { get; private set; }
    public bool SigningIn => !Authorized && (requestedLogin || AccountStatus == "dialog");
    public bool Checking => active && (!checkedSession || Now < grace) && !Authorized;
    public bool Loading => pending;
    public bool Playing { get; private set; }
    public bool Preview { get; private set; }
    public bool ProtectedAudio { get; private set; }
    public double Position { get; private set; }
    public double Duration { get; private set; }
    public string AccountStatus { get; private set; } = "unknown";
    public string SessionError { get; private set; } = "";
    public JsonObject Track { get; private set; } = new();
    // Track remains the live station for transport and queue operations.
    // Replace the song as a unit so an in-flight favorite keeps its target.
    public JsonObject? RadioSong { get; private set; }
    public bool IsStation => Track["stationId"] != null;
    public bool IsVideo => Text(Track["kind"]) == "music-video";
    public int VideoWidth { get; private set; }
    public int VideoHeight { get; private set; }
    internal bool CanChangeSpeed => Track.Count != 0 && !IsStation && !speedWarning;
    internal double EffectiveSpeed => CanChangeSpeed ? speed : 1;
    public double Speed
    {
        get => speed;
        set
        {
            if (!(value is >= 0.5 and <= 2) || speed == value) return;
            speed = value;
            speedWarning = false;
            if (!IsStation && Track.Count != 0) Wake();
        }
    }
    public double Volume
    {
        get => volume;
        set
        {
            double next = double.IsFinite(value) ? Math.Clamp(value, 0, 1) : 0;
            if (volume == next) return;
            volume = next;
            Wake();
        }
    }

    public event Action? Changed, Finished, LoginRequired;
    public event Action<string>? Issue;

    internal ApplePlayer(IMusicSurface surface, int idleMilliseconds = 45000)
    {
        this.idleMilliseconds = Math.Max(1, idleMilliseconds);
        this.surface = surface;
        surface.DocumentChanged += DocumentChanged;
        if (surface is IMediaEvents events) events.MediaChanged += Wake;
    }
    private static bool Country(string value) => value.Length == 2 && value.All(char.IsAsciiLetterLower);
    private string Home => $"https://music.apple.com/{(Country(Market) ? Market : "us")}/home";
    private static string Text(JsonNode? node) => node is JsonValue v && v.TryGetValue<string>(out var s) ? s : "";
    private static string Number(double d) => d.ToString("R", CultureInfo.InvariantCulture);
    private static string Bool(bool b) => b ? "true" : "false";

    // Polling the browser must not re-render the deck, publish presence or
    // notify desktop media controls when the user has paused the player.
    private readonly record struct Snapshot(JsonObject Track, JsonObject? RadioSong, double Position, double Duration, bool Playing,
        bool Preview, bool Protected, bool Loading, bool Checking, bool Authorized, bool SigningIn,
        string AccountStatus, string SessionError, int VideoWidth, int VideoHeight, bool CanChangeSpeed, double EffectiveSpeed);
    private Snapshot previous;
    private void Publish()
    {
        if (!Authorized) librarySession = null;
        if (!Playing || !IsStation || !Authorized) RadioSong = null;
        var next = new Snapshot(Track, RadioSong, Position, Duration, Playing, Preview, ProtectedAudio, Loading,
            Checking, Authorized, SigningIn, AccountStatus, SessionError, VideoWidth, VideoHeight, CanChangeSpeed, EffectiveSpeed);
        if (next == previous || lifetime.IsCancellationRequested) return;
        previous = next;
        Changed?.Invoke();
    }

    private void Wake()
    {
        if (!active || lifetime.IsCancellationRequested || wake.CurrentCount != 0) return;
        try { wake.Release(); }
        catch (SemaphoreFullException) { /* Concurrent media signals share one read. */ }
    }

    private void DocumentChanged()
    {
        if (ui != null && ui != SynchronizationContext.Current)
            ui.Post(_ => ResetDocument(), null);
        else ResetDocument();
    }

    private void CompleteRestore(bool authorized)
    {
        var waiter = restoring;
        restoring = null;
        waiter?.TrySetResult(authorized);
    }

    private void ResetDocument()
    {
        if (!active || lifetime.IsCancellationRequested) return;
        document++;
        // Only our own first navigation after a deliberate sleep may keep
        // the cached library. A later reload or disconnect invalidates it.
        if (restoring != null && (!navigating && !surface.IsOpen || checkedSession))
            CompleteRestore(false);
        bool hadAccount = Authorized;
        if (restoring == null) Authorized = false;
        idleSince = 0;
        endArmed = attached = checkedSession = Playing = Preview = ProtectedAudio = false;
        RadioSong = null;
        VideoWidth = VideoHeight = 0;
        AccountStatus = "unknown";
        lastRead = Now;
        checkBy = lastRead + 30000;
        grace = 0;
        if (hadAccount) Publish();
        Wake();
    }

    private async Task Open(string url, bool ensure = false, bool? interactive = null)
    {
        ui ??= SynchronizationContext.Current;
        await navigation.WaitAsync();
        try
        {
            if (lifetime.IsCancellationRequested) return;
            if (ensure && active && surface.IsOpen &&
                (interactive == null || interactive == surface.Interactive)) return;
            navigating = active = true;
            CompleteRestore(false);
            if (suspended && ensure && Authorized && interactive != true)
                restoring = new(TaskCreationOptions.RunContinuationsAsynchronously);
            else Authorized = false;
            suspended = false;
            checkedSession = false;
            Duration = Position = 0;
            SessionError = "";
            ResetDocument();
            Publish();
            try
            {
                await surface.Navigate(url, interactive == true).WaitAsync(TimeSpan.FromSeconds(35), lifetime.Token);
                poller ??= Poll();
            }
            catch (Exception)
            {
                if (!lifetime.IsCancellationRequested)
                    Fail("Apple Music couldn’t open. Check your connection or open Preferences → Private Gecko.");
            }
        }
        finally
        {
            navigating = false;
            navigation.Release();
            Wake();
        }
    }

    public Task EnsurePlayer() => Open(Home, ensure: true);

    // Keep the library view during a deliberate sleep. Its cached sign-in
    // alone cannot authorize a request or queue a song in a new document.
    private bool CanSleep => surface is ISuspendableMusicSurface && active && !navigating &&
        surface.IsOpen && !surface.Interactive && attached && checkedSession && !Checking &&
        !SigningIn && !loginWindow && !resumeAfterLogin && !pending && !Playing && Track.Count == 0 &&
        libraryCalls == 0 && restoring == null && !lifetime.IsCancellationRequested;

    private async Task SleepIfIdle()
    {
        if (!CanSleep) { idleSince = 0; return; }
        if (idleSince == 0) idleSince = Now;
        if (Now - idleSince < idleMilliseconds || !navigation.Wait(0)) return;
        try
        {
            if (!CanSleep) return;
            // Mark the document stale before releasing its process. The next
            // Open waits for the same navigation lock before reusing the profile.
            active = attached = false;
            suspended = true;
            document++;
            await ((ISuspendableMusicSurface)surface).SuspendAsync();
        }
        catch (Exception)
        {
            Fail("Couldn’t close the idle Apple Music player. Reconnect to try again.");
        }
        finally { navigation.Release(); }
    }

    private async Task<JsonObject> LibraryRequest(AppleApi session, HttpMethod method, string path,
        string? body, CancellationToken token)
    {
        bool SameAccount() => !lifetime.IsCancellationRequested && Authorized && librarySession == session;
        bool Ready() => SameAccount() && active && !navigating && surface.IsOpen && restoring == null;
        token.ThrowIfCancellationRequested();
        if (!SameAccount()) throw new IOException("Reconnect Apple Music to load your library.");
        Interlocked.Increment(ref libraryCalls);
        idleSince = 0;
        try
        {
            if (suspended) await EnsurePlayer().WaitAsync(token);
            if (restoring is { } restore && !await restore.Task.WaitAsync(TimeSpan.FromSeconds(32), token))
                throw new IOException("Reconnect Apple Music to load your library.");
            token.ThrowIfCancellationRequested();
            if (!Ready()) throw new IOException("Reconnect Apple Music to load your library.");
            int before = document;
            string args = JsonSerializer.Serialize(new[] { method.Method, path, body });
            var result = await surface.Evaluate("globalThis.pearKit?.request(..." + args + ")")
                .WaitAsync(TimeSpan.FromSeconds(16), token);
            token.ThrowIfCancellationRequested();
            if (before != document || !Ready() || result is not JsonObject reply || reply["ok"] is not JsonValue ok ||
                !ok.TryGetValue<bool>(out var accepted) || !accepted || reply["data"] is not JsonObject data)
                throw new IOException("Apple Music couldn’t complete the request. Check your player sign-in.");
            return data;
        }
        catch (Exception e) when (e is not IOException)
        {
            token.ThrowIfCancellationRequested();
            throw new IOException("The Apple Music player did not respond.");
        }
        finally
        {
            if (Interlocked.Decrement(ref libraryCalls) == 0 && Track.Count == 0) Wake();
        }
    }

    // A personal API connection takes priority over the player.
    private AppleApi? librarySession;
    internal AppleApi? LibraryConnection(AppleApi? direct)
    {
        if (direct?.Personal == true || !Authorized || lifetime.IsCancellationRequested) return direct;
        if (librarySession != null) return librarySession;
        AppleApi? session = null;
        session = new AppleApi((method, path, body, token) => LibraryRequest(session!, method, path, body, token));
        return librarySession = session;
    }
    public async Task Browse(string url)
    {
        if (!MusicSurface.IsMusic(url))
        {
            Issue?.Invoke("Choose a secure music.apple.com link.");
            return;
        }
        await Stop(closeVideo: false);
        loginWindow = requestedLogin = false;
        await Open(url, interactive: true);
        if (active) await FocusWindow();
    }

    public async Task SignIn()
    {
        if (Authorized) return;
        loginWindow = true;
        await Open(Home, ensure: true, interactive: true);
        if (!active || !loginWindow || !surface.Interactive) return;
        requestedLogin = true;
        loginBy = Now + 30000;
        Publish();
        await FocusWindow();
        Wake();
    }

    public async Task Show()
    {
        if (!surface.Interactive) await Stop();
        await Open(Home, ensure: true, interactive: true);
        if (active) await FocusWindow();
    }
    private async Task FocusWindow()
    {
        try { await surface.Show(); }
        catch (Exception) { Fail("Couldn’t show the Apple Music window. Try again."); }
    }

    private static bool CatalogNumber(string id) =>
        id.Length is >= 1 and <= 20 && id[0] != '0' && id.All(char.IsAsciiDigit);

    public Task PlayTrack(JsonObject song, CancellationToken token = default)
    {
        if (!CatalogNumber(song["id"]?.ToString() ?? "") || song["stationId"] != null)
        {
            Issue?.Invoke("Choose a song from Apple Music with a catalog ID.");
            return Task.CompletedTask;
        }
        return Play(song, token);
    }

    public Task PlayStation(JsonObject station, CancellationToken token = default)
    {
        var id = Text(station["id"]);
        if (!id.StartsWith("ra.", StringComparison.Ordinal) || !CatalogNumber(id[3..]))
        {
            Issue?.Invoke("Choose a live station from Apple Music Radio.");
            return Task.CompletedTask;
        }
        // Keep the station distinct from the catalog songs airing on it.
        return Play(new()
        {
            ["stationId"] = id,
            ["title"] = Text(station["title"]),
            ["artist"] = Text(station["artist"]),
            ["artwork"] = Text(station["artwork"]),
            ["url"] = Text(station["url"])
        }, token);
    }

    private async Task Play(JsonObject selection, CancellationToken token = default)
    {
        token.ThrowIfCancellationRequested();
        // Opening a cold player can take seconds. A selection superseded
        // during navigation must never reach the signed-in queue.
        int request = preparing = ++serial;
        loginWindow = requestedLogin = false;
        endArmed = changedStore = resumeAfterLogin = Playing = Preview = ProtectedAudio = false;
        Position = Duration = 0;
        VideoWidth = VideoHeight = 0;
        Track = selection;
        pending = true;
        playBy = Now + 30000;
        Publish();
        await Open(Home, ensure: true, interactive: IsVideo);
        if (request != serial || lifetime.IsCancellationRequested) return;
        if (active && IsVideo && surface.Interactive) await FocusWindow();
        if (request != serial || lifetime.IsCancellationRequested) return;
        preparing = 0;
        if (token.IsCancellationRequested)
        {
            pending = false;
            Publish();
            return;
        }
        playBy = Now + 30000;
        Wake();
    }

    private async Task Control(string command, double value = 0)
    {
        if (!attached || lifetime.IsCancellationRequested) return;
        try
        {
            var ok = IsVideo
                ? await surface.Evaluate($"globalThis.pearKit?.videoControl('{command}',{Number(value)})")
                : await surface.Evaluate($"globalThis.pear?.control('{command}',{Number(value)},{Number(Duration)})", true);
            if ((bool?)ok != true && command != "pause") Issue?.Invoke("Apple Music is not ready. Choose a song first.");
        }
        catch (Exception) { if (command != "pause") Issue?.Invoke("Apple Music is unavailable. Try again."); }
        Wake();
    }

    public Task Pause() => Pause(++serial);

    private async Task Pause(int selection)
    {
        bool cancel = pending;
        endArmed = pending = resumeAfterLogin = false;
        if (cancel && attached)
        {
            try { await surface.Evaluate("globalThis.pearKit?.cancel()"); }
            catch (Exception) { }
        }
        bool stopped = false;
        if (selection == serial && IsStation && attached)
        {
            try { stopped = (bool?)await surface.Evaluate("globalThis.pearKit?.stopStation()") == true; }
            catch (Exception) { /* Fall back to the media element. */ }
        }
        if (!stopped && selection == serial) await Control("pause");
        if (selection != serial) return;
        Playing = false;
        Publish();
    }
    public Task Stop() => Stop(closeVideo: true);

    private async Task Stop(bool closeVideo)
    {
        bool hide = closeVideo && IsVideo && (navigating || (surface.Interactive && surface.IsOpen));
        int stopping = ++serial;
        await Pause(stopping);
        if (pending || stopping != serial) return;
        Track = new();
        Duration = Position = 0;
        VideoWidth = VideoHeight = 0;
        Preview = ProtectedAudio = false;
        Publish();
        // A switch to a local or external player should not leave a video
        // window behind. Explicit browsing reuses the visible window instead.
        if (hide && stopping == serial)
        {
            loginWindow = requestedLogin = false;
            await Open(Home, ensure: true, interactive: false);
        }
    }
    public Task Toggle() => pending || (Playing && surface.IsOpen) ? Pause() :
        IsStation ? Play(Track) :
        attached && surface.IsOpen && Duration > 0 && (!Preview || (AllowPreviews && !IsVideo))
            ? Control("toggle") : PlayTrack(Track);
    public Task Next() => IsStation || IsVideo ? Task.CompletedTask : Control("next");
    public Task Previous() => IsStation || IsVideo ? Task.CompletedTask : Control("previous");
    public Task Seek(double seconds) => !IsStation && double.IsFinite(seconds) ? Control("seek", Math.Max(0, seconds)) : Task.CompletedTask;

    private void Fail(string message)
    {
        if (lifetime.IsCancellationRequested) return;
        serial++;
        document++;
        suspended = false;
        CompleteRestore(false);
        active = attached = loginWindow = requestedLogin = pending = resumeAfterLogin = Playing = Authorized = false;
        Position = Duration = 0;
        VideoWidth = VideoHeight = 0;
        ProtectedAudio = Preview = false;
        AccountStatus = "unknown";
        SessionError = message;
        Publish();
        Issue?.Invoke(message);
    }

    private async Task Poll()
    {
        var token = lifetime.Token;
        try
        {
            while (!token.IsCancellationRequested)
            {
                if (active && !navigating)
                {
                    if (!surface.IsOpen) Fail(IsVideo ? "The video window closed. Press Play to reopen it."
                        : "The Apple Music player closed. Press Play to reconnect.");
                    else if ((!checkedSession && Now >= checkBy) || Now - lastRead > 30000)
                        Fail("Apple Music took too long to respond. Check the connection and retry.");
                    else
                    {
                        if (requestedLogin && Now >= loginBy)
                        {
                            requestedLogin = false;
                            Issue?.Invoke("Use Sign In on Apple’s page or retry sign-in.");
                        }
                        if (pending && Now >= playBy)
                        {
                            await Pause();
                            Issue?.Invoke("Apple Music didn’t start. Check your connection or sign in again.");
                        }
                        try { await ReadPlayer(); }
                        // Navigating or refreshing a player replaces the document and
                        // both script contexts. Wait for the next document to settle.
                        catch (Exception) { attached = false; }
                        await SleepIfIdle();
                    }
                }
                // React promptly at a song boundary. Keep idle and normal
                // playback inexpensive, including long network stalls.
                var delay = !active ? Timeout.Infinite :
                    pending && Authorized && Now < playBy - 28500 ? 60 :
                    Playing && !IsStation && Duration > 0 && Duration - Position is >= 0 and < 1.2 ? 80 :
                    Checking || pending || requestedLogin || restoring != null ? 300 :
                    Playing || SigningIn ? 500 : surface.Interactive ? 1500 : 5000;
                if (active && idleSince != 0)
                    delay = (int)Math.Clamp(idleMilliseconds - (Now - idleSince), 1, delay);
                await wake.WaitAsync(delay, token);
            }
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { }
    }

    // Most polls have identical inputs. Keep one command per script world,
    // including the serial so a repeated song still starts a new selection.
    private readonly record struct TransportRead(double Volume, double? Rate, bool Click);
    private readonly record struct KitRead(int Serial, string Id, string Station, bool Previews,
        bool Video, double Volume, double Rate);
    private TransportRead previousTransport;
    private KitRead previousKit;
    private string? transportRead, kitRead;

    private string TransportCommand(TransportRead input)
    {
        if (transportRead != null && previousTransport == input) return transportRead;
        previousTransport = input;
        var rate = input.Rate is { } speed ? Number(speed) : "null";
        return transportRead = $"globalThis.pear?.read({Number(input.Volume)},{Bool(input.Click)},{rate})";
    }

    private string KitCommand(KitRead input)
    {
        if (kitRead != null && previousKit == input) return kitRead;
        previousKit = input;
        var id = JsonSerializer.Serialize(input.Id);
        var args = input.Video
            ? $"\"\",false,\"\",{id},{Number(input.Volume)},{Number(input.Rate)}"
            : $"{id},{Bool(input.Previews)}" +
                (input.Station.Length > 0 ? "," + JsonSerializer.Serialize(input.Station) : "");
        return kitRead = $"globalThis.pearKit?.read({input.Serial},{args})";
    }

    private async Task ReadPlayer()
    {
        int doc = document, selection = serial;
        bool Stale() => doc != document || selection != serial || lifetime.IsCancellationRequested;
        if (!attached)
        {
            // These adapters live in independent script contexts.
            var setup = await Task.WhenAll(surface.Evaluate(Kit), surface.Evaluate(Transport, true));
            if (Stale() || (bool?)setup[0] != true || (bool?)setup[1] != true) return;
            attached = true;
        }

        bool click = requestedLogin && !Authorized && !Checking;
        double requestedSpeed = speed;
        double? rate = !IsStation && !IsVideo && Track.Count != 0 ? requestedSpeed : null;
        var info = await surface.Evaluate(TransportCommand(new(volume, rate, click)), true);
        if (Stale()) return;
        if (info is not JsonObject media) { attached = false; return; }
        AccountStatus = Text(media["status"]);
        if (AccountStatus == "dialog") requestedLogin = false;
        bool previews = AllowPreviews && !IsStation && !IsVideo;
        bool ready = Authorized || previews || (!Checking && AccountStatus == "guest");
        bool queue = pending && restoring == null && preparing != selection && !SigningIn && ready;
        var id = queue ? Track["id"]?.ToString() ?? "" : "";
        var station = queue && IsStation ? Text(Track["stationId"]) : "";
        var kit = await surface.Evaluate(KitCommand(new(selection, id, station, previews, IsVideo, volume, requestedSpeed)));
        if (Stale() || kit is not JsonObject status) return;
        lastRead = Now;
        bool authorized = (bool?)status["authorized"] == true;
        // A restored player can briefly report guest status. Avoid opening
        // a second sign-in sheet or trying a sample during that interval.
        if (!checkedSession && !authorized) grace = Now + 1800;
        checkedSession = true;
        if (restoring != null && !authorized && Now < grace) return;
        Authorized = authorized;
        CompleteRestore(authorized);
        if (Authorized)
        {
            requestedLogin = false;
            grace = 0;
            // An explicit video request keeps the visible player after sign-in.
            // Library access and audio-only playback return to the background.
            if (loginWindow && surface.Interactive)
            {
                loginWindow = false;
                if (!IsVideo || !resumeAfterLogin)
                {
                    await Open(Home, interactive: false);
                    return;
                }
            }
            if (resumeAfterLogin)
            {
                resumeAfterLogin = false;
                pending = true;
                serial++;
                playBy = Now + 30000;
                Wake();
            }
        }
        // If this read first established authorization, the pending song
        // couldn't have been queued yet. Submit it without a timer round trip.
        if (pending && preparing != selection && !queue && Authorized) Wake();

        // Ignore unrelated audio and animation elements on the Apple page.
        if (IsVideo) media = status["video"] as JsonObject ?? new();
        else if (!IsStation && Authorized && (bool?)media["protectedAudio"] == true &&
                 (double?)media["duration"] == 0 && (double?)status["songDuration"] is > 0 and var length)
            media["duration"] = length;
        if (pending)
        {
            Publish();
            if (Stale()) return;
            var phase = (int?)status["serial"] == selection ? Text(status["phase"]) : "";
            if (!Authorized && (phase == "guest" || SigningIn))
            {
                pending = false;
                resumeAfterLogin = true;
                Publish();
                LoginRequired?.Invoke();
                return;
            }
            if (phase == "storefront")
            {
                var store = Text(status["storefront"]);
                if (changedStore || !Country(store))
                {
                    pending = false;
                    Publish();
                    Issue?.Invoke("Couldn’t open your subscription’s storefront. Try again.");
                    return;
                }
                changedStore = true;
                playBy = Now + 30000;
                await Open($"https://music.apple.com/{store}/home", interactive: IsVideo);
                if (active && IsVideo && surface.Interactive) await FocusWindow();
                return;
            }
            if (phase is "failed" or "storeError")
            {
                pending = false;
                Publish();
                Issue?.Invoke(phase == "storeError" ? "Couldn’t check your Apple Music storefront. Try again."
                    : IsStation ? "Apple Music couldn’t start this station. Try another station or check your region."
                    : IsVideo ? "Apple Music couldn’t start this video. Check your subscription and storefront."
                    : "Apple Music couldn’t start this song. Check your subscription and storefront.");
                return;
            }
            if (phase != "started" || (bool?)media["playing"] != true) return;
            pending = false;
            media["ended"] = false;
        }
        if (resumeAfterLogin) { Publish(); return; }
        if (!IsStation && requestedSpeed == speed && (bool?)media["playing"] == true)
        {
            var rejected = (bool?)media["speedUnsupported"] == true;
            if (rejected && !speedWarning) Issue?.Invoke("Apple Music couldn’t apply this playback speed.");
            speedWarning = rejected;
        }
        var song = IsStation && (int?)status["serial"] == selection ? status["radioSong"] as JsonObject : null;
        await ApplyMedia(media, Text(status["catalogId"]), song);
    }

    private async Task ApplyMedia(JsonObject media, string catalogId, JsonObject? radioSong)
    {
        if (Track.Count == 0 && !Playing && (bool?)media["playing"] != true)
        {
            Publish();
            return;
        }
        ProtectedAudio = (bool?)media["protectedAudio"] == true;
        Playing = (bool?)media["playing"] == true;
        // Live audio may expose a sequence of finite media elements. Their
        // durations, titles and end events never advance the desktop queue.
        if (IsStation)
        {
            if (!JsonNode.DeepEquals(RadioSong, radioSong)) RadioSong = radioSong;
            Publish();
            if ((bool?)media["blocked"] == true) Issue?.Invoke("Press Play again to continue.");
            return;
        }
        Preview = !ProtectedAudio && (bool?)media["preview"] == true;
        Position = (double?)media["position"] ?? 0;
        Duration = (double?)media["duration"] ?? 0;
        VideoWidth = IsVideo ? (int?)media["videoWidth"] ?? 0 : 0;
        VideoHeight = IsVideo ? (int?)media["videoHeight"] ?? 0 : 0;
        if (Playing && Preview && (IsVideo || !AllowPreviews) && Track["id"] != null)
        {
            await Pause();
            Issue?.Invoke("Apple Music is offering a preview. Check your subscription or choose another track.");
            return;
        }
        var title = Text(media["title"]);
        bool selected = IsVideo || (catalogId.Length > 0 && catalogId == Track["id"]?.ToString());
        bool fill = (bool?)Track["pendingMetadata"] == true && (selected || catalogId.Length == 0);
        if (title.Length > 0 && (fill || (!selected && title != Text(Track["title"]))))
        {
            var art = Text(media["artwork"]);
            if (!Uri.TryCreate(art, UriKind.Absolute, out var uri) || uri.Scheme != "https" ||
                !uri.IsDefaultPort || uri.UserInfo.Length != 0 ||
                !uri.Host.EndsWith(".mzstatic.com", StringComparison.OrdinalIgnoreCase)) art = "";
            bool video = IsVideo;
            Track = new()
            {
                ["id"] = fill ? Text(Track["id"]) : "",
                ["title"] = title,
                ["artist"] = Text(media["artist"]),
                ["album"] = Text(media["album"]),
                ["artwork"] = art,
                ["url"] = fill ? Text(Track["url"]) : Home,
                ["duration"] = Duration
            };
            if (video) Track["kind"] = "music-video";
        }
        Publish();
        if ((bool?)media["blocked"] == true) Issue?.Invoke("Press Play again to continue.");
        if (Playing) endArmed = true;
        else if (endArmed && !SigningIn && (bool?)media["ended"] == true)
        {
            endArmed = false;
            Finished?.Invoke();
        }
    }

    public async ValueTask DisposeAsync()
    {
        surface.DocumentChanged -= DocumentChanged;
        if (surface is IMediaEvents events) events.MediaChanged -= Wake;
        lifetime.Cancel();
        CompleteRestore(false);
        await surface.DisposeAsync();
        if (poller != null) await poller;
        lifetime.Dispose();
    }
}
