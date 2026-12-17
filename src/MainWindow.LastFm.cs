// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json;
using Avalonia.Automation;
using Avalonia.Controls;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private static readonly HttpClient LastFmHttp = new(new SocketsHttpHandler
    {
        AllowAutoRedirect = false, UseCookies = false, MaxConnectionsPerServer = 2
    }) { Timeout = TimeSpan.FromSeconds(12), MaxResponseContentBufferSize = 65536 };

    private readonly CancellationTokenSource lastFmLifetime = new();
    private readonly CommunityScrobbler[] communityServices =
        [new(CommunityAccount.Libre, "librefm"), new(CommunityAccount.Maloja, "maloja")];
    private CancellationTokenSource lastFmSending = new();
    private LastFmListen lastFmListen = new();
    private LastFmAccount? lastFmAccount;
    private Action? lastFmChanged;
    private bool lastFmStarted, lastFmBusy, lastFmRevoked;
    private string lastFmStatus = "";

    private void CloseLastFm()
    {
        foreach (var service in communityServices) service.Dispose();
        lastFmSending.Cancel();
        lastFmSending.Dispose();
        lastFmLifetime.Cancel();
        lastFmLifetime.Dispose();
        lastFmAccount = null;
    }

    private void TickLastFm()
    {
        if (!lastFmStarted) StartLastFm();
        var last = lastFmRevoked ? null : lastFmAccount;
        if (last is not ({ Scrobble: true } or { NowPlaying: true }) &&
            !communityServices.Any(s => s.Account is { Scrobble: true } or { NowPlaying: true })) return;
        var metadata = LastFmTrack.Catalog(current, duration, isLocal, apple.Preview);
        var active = playing && !loading && !seeking && volume > 0;
        long now = Environment.TickCount64, start = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        if (last != null && (last.Scrobble || last.NowPlaying) &&
            lastFmListen.Observe(metadata, active, position, apple.EffectiveSpeed, now, start, last.Scrobble,
                last.NowPlaying) is { } report) Run(ReportLastFm(last, report, lastFmSending.Token));
        foreach (var service in communityServices)
            if (service.Observe(metadata, active, position, apple.EffectiveSpeed, now, start) is { } item)
                Run(ReportCommunity(service, item, service.Sending));
    }

    private void StartLastFm()
    {
        lastFmStarted = true;
        foreach (var service in communityServices)
            if (service.Store.Saved && DesktopSecret.Available) Run(LoadCommunity(service, false));
        if (!LastFmAccount.Store.Saved || !DesktopSecret.Available) return;
        Run(ChangeLastFm("Checking the desktop keyring…", async token =>
        {
            var value = await LastFmAccount.Store.LoadAsync(token);
            token.ThrowIfCancellationRequested();
            lastFmAccount = value == null ? null : LastFmAccount.Parse(value);
            lastFmStatus = value == null ? "Unlock to resume sharing with your saved settings." : "";
        }));
    }

    private async Task ReportLastFm(LastFmAccount account, LastFmEvent report, CancellationToken token)
    {
        try
        {
            await new LastFmApi(LastFmHttp, account.Key, account.Secret).Submit(account.Session, report, token);
            if (token.IsCancellationRequested) return;
            lastFmStatus = report.StartedAt == null ? "Now Playing updated." : "Scrobble accepted.";
        }
        catch (Exception e)
        {
            if (token.IsCancellationRequested) return;
            lastFmStatus = e is LastFmError error ? error.Message : "Couldn’t reach Last.fm. This play won’t be retried.";
            if (e is LastFmError { Code: 9 })
            {
                lastFmRevoked = true;
                Toast(lastFmStatus);
            }
        }
        lastFmChanged?.Invoke();
    }

    private async Task ChangeLastFm(string message, Func<CancellationToken, Task> action)
    {
        if (lastFmBusy || closing) return;
        lastFmBusy = true;
        lastFmStatus = message;
        lastFmChanged?.Invoke();
        try { await action(lastFmLifetime.Token); }
        catch (LastFmError e) { lastFmStatus = e.Message; }
        catch (Exception e) when (e is HttpRequestException or System.Xml.XmlException)
        {
            lastFmStatus = "Couldn’t complete the request. Check your connection and try again.";
        }
        catch (Exception)
        {
            lastFmStatus = lastFmAccount == null && LastFmAccount.Store.Saved
                ? "Couldn’t update the keyring. Sharing is paused. Check your keyring and try again."
                : "Check that your desktop keyring is available and unlocked, then try again.";
        }
        finally
        {
            lastFmBusy = false;
            if (!closing) lastFmChanged?.Invoke();
        }
    }

    private void OpenLastFm()
    {
        if (!lastFmStarted) StartLastFm();
        var store = LastFmAccount.Store;
        var status = PageNote("", Accent, 13);
        var name = Txt("", 18, bold: true);
        var key = Input("API key");
        var secret = Input("Shared secret");
        secret.PasswordChar = '●';
        key.IsUndoEnabled = secret.IsUndoEnabled = false;
        key.MaxLength = secret.MaxLength = 64;
        AutomationProperties.SetName(key, "Last.fm API key");
        AutomationProperties.SetName(secret, "Last.fm shared secret");
        var history = StyledToggle("Scrobble songs", false);
        var live = StyledToggle("Share Now Playing", false);
        Uri? approval = null;
        bool dismissed = false;
        var create = Btn("Create an API account", () => Run(ChangeLastFm("Opening Last.fm…", _ =>
            Browse(new("https://www.last.fm/api/account/create")))));
        var authorize = Btn("Authorize in browser", () => Run(ChangeLastFm("Contacting Last.fm…", Authorize)), primary: true);
        var finish = Btn("Finish", () => Run(ChangeLastFm("Connecting…", Finish)), primary: true);
        var again = Btn("Start over", () => { approval = null; lastFmStatus = ""; lastFmChanged?.Invoke(); });
        var setup = Col(10,
            PageNote("Create a Last.fm API account for desktop use. Paste the API key and shared secret here, then approve Pear in your browser."),
            create, key, secret, authorize, Row(8, again, finish));
        var connected = Col(12, name,
            Card(Col(6,
                Line("*,Auto", Txt("Scrobble songs", 16, bold: true), history),
                PageNote("Save each listen to your Last.fm history after half the song or four minutes, whichever comes first.", size: 13)
            ), padding: 14),
            Card(Col(6,
                Line("*,Auto", Txt("Share Now Playing", 16, bold: true), live),
                PageNote("Show the current song on your Last.fm profile when playback starts.", size: 13)
            ), padding: 14));
        history.Click += (_, _) => SaveChoices();
        live.Click += (_, _) => SaveChoices();
        var unlock = Btn("Unlock", () => Run(ChangeLastFm("Unlocking…", async token =>
        {
            var account = LastFmAccount.Parse(await store.UnlockAsync(token));
            token.ThrowIfCancellationRequested();
            lastFmAccount = account;
            lastFmStatus = "";
        })), primary: true);
        var forget = Btn("Disconnect", () => Run(ChangeLastFm("Removing saved session…", async token =>
        {
            StopSharing();
            await store.ForgetAsync(token);
            lastFmRevoked = false;
            lastFmListen = new();
            lastFmStatus = "Disconnected. Sharing is off.";
        })));
        var area = Col(10, setup, connected, Row(8, unlock, forget));
        var pages = new Control[] { Col(10, area, status), CommunityPaneFor(communityServices[0]),
            CommunityPaneFor(communityServices[1]) };
        var selector = new ComboBox { ItemsSource = new[] { "Last.fm", "Libre.fm", "Maloja" },
            HorizontalAlignment = Avalonia.Layout.HorizontalAlignment.Stretch };
        AutomationProperties.SetName(selector, "Scrobbling service");
        selector.SelectionChanged += (_, _) =>
        {
            for (int i = 0; i < pages.Length; i++) pages[i].IsVisible = i == selector.SelectedIndex;
        };
        selector.SelectedIndex = 0;
        var panel = Col(14,
            Line("*,Auto", DisplayText("Scrobbling", 30), Btn("", CloseDialog, "close", hint: "Close")),
            PageNote("Choose a service to manage. You can use several at once.", size: 13),
            selector, Col(0, pages),
            PageNote("Sharing is optional. Pear sends song, artist, album and duration for Apple Music catalog songs over 30 seconds. Scrobbles also include the start time. Local files, radio, previews and videos stay private.", size: 13),
            PageNote("Credentials and sharing choices are saved in your desktop keyring.", size: 13));
        panel.DetachedFromVisualTree += (_, _) =>
        {
            dismissed = true;
            lastFmChanged = null;
            key.Text = secret.Text = "";
            approval = null;
        };
        Dialog(new ScrollViewer { Content = panel }, 540);
        lastFmChanged = Refresh;
        Refresh();

        void Refresh()
        {
            bool saved = store.Saved;
            var account = lastFmAccount;
            setup.IsVisible = account == null && !saved;
            area.IsEnabled = !lastFmBusy && DesktopSecret.Available;
            connected.IsVisible = account != null;
            connected.IsEnabled = !lastFmRevoked;
            unlock.IsVisible = saved && account == null;
            forget.IsVisible = saved;
            create.IsVisible = key.IsEnabled = secret.IsEnabled = authorize.IsVisible = approval == null;
            again.IsVisible = finish.IsVisible = approval != null;
            name.Text = account == null ? "" : $"Connected as {account.Username}";
            history.IsChecked = account?.Scrobble == true;
            live.IsChecked = account?.NowPlaying == true;
            status.Text = DesktopSecret.Available ? lastFmStatus : "Install secret-tool (libsecret) and enable a desktop keyring to connect.";
            status.IsVisible = !string.IsNullOrWhiteSpace(status.Text);
        }

        async Task Browse(Uri uri)
        {
            bool opened = await Launcher.LaunchUriAsync(uri);
            if (!opened) approval = null;
            lastFmStatus = !opened ? "Couldn’t open your default browser." :
                approval == null ? "" : "Approve access in your browser, then choose Finish.";
        }

        async Task Authorize(CancellationToken token)
        {
            key.Text = key.Text?.Trim();
            secret.Text = secret.Text?.Trim();
            if (!LastFmApi.Valid(key.Text) || !LastFmApi.Valid(secret.Text))
            {
                lastFmStatus = "Enter both 32-character values from your Last.fm API account.";
                return;
            }
            var api = new LastFmApi(LastFmHttp, key.Text!, secret.Text!);
            var uri = await api.Authorize(token);
            if (dismissed || token.IsCancellationRequested) return;
            approval = uri;
            await Browse(uri);
        }

        async Task Finish(CancellationToken token)
        {
            if (approval == null || key.Text == null || secret.Text == null) return;
            var api = new LastFmApi(LastFmHttp, key.Text, secret.Text);
            var account = await api.Finish(approval, token);
            if (dismissed || token.IsCancellationRequested) return;
            await store.SaveAsync(JsonSerializer.Serialize(account), token);
            token.ThrowIfCancellationRequested();
            lastFmAccount = account;
            lastFmRevoked = false;
            lastFmStatus = "Connected. Choose what to share above.";
            approval = null;
            key.Text = secret.Text = "";
        }

        void StopSharing()
        {
            lastFmSending.Cancel();
            lastFmSending.Dispose();
            lastFmSending = new();
            lastFmListen.Suspend();
            lastFmAccount = null;
            store.PauseRestore();
        }

        void SaveChoices()
        {
            if (lastFmBusy || lastFmAccount is not { } account) return;
            var updated = account with { Scrobble = history.IsChecked == true, NowPlaying = live.IsChecked == true };
            Run(ChangeLastFm("Saving choices…", async token =>
            {
                StopSharing();
                await store.SaveAsync(JsonSerializer.Serialize(updated), token);
                token.ThrowIfCancellationRequested();
                lastFmAccount = updated;
                lastFmStatus = "Sharing choices saved.";
            }));
        }
    }
}
