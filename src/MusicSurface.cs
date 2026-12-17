// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json;
using System.Text.Json.Nodes;

namespace PearMusic;

internal sealed class MusicSurface(string? profileRoot = null) : IMusicSurface, IMediaEvents, ISuspendableMusicSurface
{
    private readonly SemaphoreSlim navigation = new(1);
    private FirefoxConnection? connection;
    private string? tab;
    private ScriptWorld? page, transport;

    // Each tab has two independent script worlds. Cache only their state
    // reads. Never cache a command containing a private library request.
    private sealed class ScriptWorld(string context, bool isolated)
    {
        internal object Target { get; } = isolated ? new { context, sandbox = "Pear.Transport" } : new { context };
        private string? lastRead;
        private object? lastCall;

        internal object Evaluation(string script)
        {
            if (lastCall != null && ReferenceEquals(script, lastRead)) return lastCall;
            var call = new
            {
                target = Target, awaitPromise = true, userActivation = true,
                expression = "(location.origin === 'https://music.apple.com' && window === window.top) ? Promise.resolve((\n" +
                             script + "\n)).then(value => JSON.stringify(value)) : null"
            };
            if (script.StartsWith(isolated ? "globalThis.pear?.read(" : "globalThis.pearKit?.read(", StringComparison.Ordinal))
            {
                lastRead = script;
                return lastCall = JsonSerializer.SerializeToElement(call);
            }
            return call;
        }
    }
    private bool musicPage, disposed;
    public bool Interactive { get; private set; }
    private int document;
    public event Action? DocumentChanged;
    public event Action? MediaChanged;
    private const string Channel = "Pear.Media";
    private string? observerRealm;
    private bool signals, observing;
    public bool IsOpen => connection?.Running == true && tab != null;

    internal static bool IsMusic(string url) => Uri.TryCreate(url, UriKind.Absolute, out var parsed)
        && parsed.Scheme == "https" && parsed.Host == "music.apple.com" && parsed.IsDefaultPort
        && parsed.UserInfo.Length == 0 && url.StartsWith("https://music.apple.com/", StringComparison.OrdinalIgnoreCase);

    private static readonly string[] BrowserPaths =
        ["/usr/bin/firefox-nightly", "/opt/firefox-nightly/firefox", "/usr/bin/firefox", "/usr/bin/firefox-esr"];
    internal static string PrivateRuntimePath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "pear-music", "gecko", "current", "firefox");

    // Use only known install locations unless the user explicitly selected an
    // executable. A broken override must never silently open a different browser.
    internal static (string Executable, string Name, string Profile)? ResolveFirefox(
        string? configured, string privateRuntime, Func<string, bool> installed)
    {
        string? path;
        if (!string.IsNullOrEmpty(configured))
            path = Path.IsPathFullyQualified(configured) && installed(configured) ? configured : null;
        else if (Path.IsPathFullyQualified(privateRuntime) && installed(privateRuntime))
            path = privateRuntime;
        else path = BrowserPaths.FirstOrDefault(installed);
        if (path == null) return null;
        var binary = Path.GetFileName(path);
        var directory = Path.GetFileName(Path.GetDirectoryName(path));
        // Nightly may upgrade a profile beyond what stable can open.
        if (path == privateRuntime || binary == "firefox-nightly" || directory is "firefox-nightly" or "nightly")
            return (path, "Firefox Nightly", "firefox-nightly");
        return (path, binary == "firefox-esr" || directory == "firefox-esr" ? "Firefox ESR" : "Firefox", "firefox");
    }

    private static (string Executable, string Name, string Profile)? Firefox() =>
        ResolveFirefox(Environment.GetEnvironmentVariable("PEAR_FIREFOX"), PrivateRuntimePath, File.Exists);

    internal static string BrowserName => Firefox()?.Name ?? "Firefox";

    private string Profile(string channel)
    {
        var profile = Path.Combine(profileRoot ?? Path.Combine(Environment.GetFolderPath(
            Environment.SpecialFolder.LocalApplicationData), "pear-music"), channel);
        if (OperatingSystem.IsLinux()) Directory.CreateDirectory(profile, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
        InitializeProfile(profile);
        return profile;
    }

    internal static void InitializeProfile(string profile)
    {
        // Upgrade only Pear's exact defaults. Preserve custom preferences.
        var file = new FileInfo(Path.Combine(profile, "user.js"));
        if (file.LinkTarget != null) throw new IOException();
        const string original = """
                user_pref("browser.shell.checkDefaultBrowser", false);
                user_pref("browser.startup.page", 0);
                user_pref("browser.aboutwelcome.enabled", false);
                user_pref("browser.startup.homepage_override.mstone", "ignore");
                user_pref("browser.newtabpage.enabled", false);
                user_pref("browser.tabs.warnOnClose", false);
                user_pref("media.hardwaremediakeys.enabled", false);
                user_pref("media.eme.enabled", true);
                """;
        if (file.Exists && file.Length != 0 &&
            (file.Length > original.Length + 8 || File.ReadAllText(file.FullName).TrimEnd() != original)) return;
        // A dedicated, single-tab player doesn't need spare content processes
        // or a set of rendered history pages. Leave its HTTP disk cache intact.
        const string lean = """
                user_pref("dom.ipc.processPrelaunch.enabled", false);
                user_pref("browser.sessionhistory.max_total_viewers", 0);
                user_pref("browser.cache.memory.capacity", 8192);
                """;
        var temporary = Path.Combine(profile, ".user-" + Guid.NewGuid().ToString("N"));
        try
        {
            File.WriteAllText(temporary, original + "\n" + lean + "\n");
            File.Move(temporary, file.FullName, true);
        }
        finally { File.Delete(temporary); }
    }

    private async Task Start(bool interactive)
    {
        if (IsOpen && Interactive == interactive) return;
        // Finish closing the previous mode before reusing its profile.
        await Close();
        ObjectDisposedException.ThrowIf(disposed, this);
        Interactive = interactive;
        var ui = SynchronizationContext.Current;
        var browser = Firefox() ?? throw new FileNotFoundException("Install Firefox or check PEAR_FIREFOX.");
        var c = new FirefoxConnection(browser.Executable, Profile(browser.Profile), interactive);
        connection = c;
        void Handle(string method, JsonObject args)
        {
            if (disposed || c != connection) return;
            if (method == "script.message")
            {
                if (musicPage && tab != null && observerRealm != null &&
                    (string?)args["channel"] == Channel && (string?)args["source"]?["context"] == tab &&
                    (string?)args["source"]?["realm"] == observerRealm && (string?)args["data"]?["value"] == "")
                    MediaChanged?.Invoke();
                return;
            }
            if (method == "Disconnected") tab = null;
            else if (tab == null || (string?)args["context"] != tab) return;
            else if (method == "browsingContext.contextDestroyed") tab = null;
            else if (method != "browsingContext.navigationCommitted") return;
            observing = false;
            observerRealm = null;
            musicPage = tab != null && IsMusic((string?)args["url"] ?? "");
            document++;
            DocumentChanged?.Invoke();
            if (tab == null) _ = CloseDisconnected(c);
        }
        c.Message += (method, args) =>
        {
            if (ui != null) ui.Post(_ => Handle(method, args), null);
            else Handle(method, args);
        };
        await c.Connect();
        var tree = await c.Call("browsingContext.getTree", new { maxDepth = 0 });
        // Never select a popup, account page, existing tab or sign-in frame.
        var blank = tree["contexts"]!.AsArray().OfType<JsonObject>().FirstOrDefault(t =>
            (string?)t["url"] == "about:blank" && t["originalOpener"] == null && t["parent"] == null);
        tab = (string?)blank?["context"] ?? throw new IOException("Couldn’t open the Firefox player tab.");
        page = new(tab, false);
        transport = new(tab, true);
        if (!interactive)
        {
            // The headless screen also contains Firefox chrome. Size just
            // the content viewport while retaining usable control geometry.
            try
            {
                await c.Call("browsingContext.setViewport", new
                {
                    context = tab, viewport = new { width = 160, height = 120 }
                });
            }
            catch (IOException) when (c.Running) { /* Older Gecko keeps its default viewport. */ }
            // Install before navigation, including storefront redirects. Only
            // this private, audio-only tab receives the video guard.
            await c.Call("script.addPreloadScript", new
            {
                contexts = new[] { tab },
                functionDeclaration = ApplePlayer.Script("HiddenMedia")
            });
        }
        await c.Call("session.subscribe", new
        {
            events = new[] { "browsingContext.navigationCommitted", "browsingContext.contextDestroyed" },
            contexts = new[] { tab }
        });
        try
        {
            await c.Call("session.subscribe", new { events = new[] { "script.message" }, contexts = new[] { tab } });
            signals = true;
        }
        catch (IOException) { signals = false; } // Older Firefox builds can still use timer reads.
    }

    public async Task Navigate(string url, bool interactive)
    {
        if (!IsMusic(url)) throw new ArgumentException("Choose an Apple Music link.");
        await navigation.WaitAsync();
        try
        {
            ObjectDisposedException.ThrowIf(disposed, this);
            await Start(interactive);
            await connection!.Call("browsingContext.navigate", new { context = tab, url, wait = "interactive" });
        }
        catch { await Close(); throw; }
        finally { navigation.Release(); }
    }

    public async Task<JsonNode?> Evaluate(string script, bool isolated = false)
    {
        if (!IsOpen || !musicPage || disposed) return null;
        int before = document;
        var world = (isolated ? transport : page)!;
        if (isolated)
        {
            if (signals && !observing)
            {
                observing = true;
                try
                {
                    var result = await connection!.Call("script.callFunction", new
                    {
                        target = world.Target, awaitPromise = false,
                        functionDeclaration = "(notify) => { if (location.origin !== 'https://music.apple.com' || window !== window.top) return; " +
                            "globalThis.pearMediaChanged = notify;\n" + MediaObserver.Install + "\n}",
                        arguments = new[] { new { type = "channel", value = new { channel = Channel } } }
                    });
                    if (before != document || !musicPage || disposed) return null;
                    if ((string?)result["type"] == "success") observerRealm = (string?)result["realm"];
                }
                catch (IOException) { /* No events. State reads still work. */ }
            }
        }
        if (before != document || !IsOpen || disposed) return null;
        var response = await connection!.Call("script.evaluate", world.Evaluation(script));
        if (before != document || !musicPage || disposed || (string?)response["type"] != "success" ||
            (string?)response["result"]?["type"] != "string") return null;
        return JsonNode.Parse((string)response["result"]!["value"]!);
    }

    public async Task Show()
    {
        if (disposed || !IsOpen || !Interactive) return;
        await connection!.Call("browsingContext.activate", new { context = tab });
    }

    private async Task Close()
    {
        var old = connection;
        connection = null;
        tab = null;
        page = transport = null;
        observerRealm = null;
        observing = signals = musicPage = false;
        document++;
        if (old != null) await old.DisposeAsync();
    }

    private async Task CloseDisconnected(FirefoxConnection source)
    {
        // A popup can outlive the player tab. Never leave a hidden player
        // behind, or tear down a replacement launched during recovery.
        await Task.Yield();
        await navigation.WaitAsync();
        try { if (source == connection) await Close(); }
        finally { navigation.Release(); }
    }

    public async Task SuspendAsync()
    {
        await navigation.WaitAsync();
        try { if (!disposed && !Interactive) await Close(); }
        finally { navigation.Release(); }
    }

    public async ValueTask DisposeAsync()
    {
        if (disposed) return;
        disposed = true;
        await navigation.WaitAsync();
        try { await Close(); }
        finally { navigation.Release(); }
    }
}
