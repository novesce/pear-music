// SPDX-License-Identifier: GPL-3.0-only
using Avalonia.Automation;
using Avalonia.Controls;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private async Task ReportCommunity(CommunityScrobbler service, LastFmEvent item, CancellationToken token)
    {
        if (service.Account is not { } account) return;
        try
        {
            await account.Submit(LastFmHttp, item, token);
            if (token.IsCancellationRequested) return;
            service.Status = item.StartedAt == null ? "Now Playing updated." : "Scrobble accepted.";
        }
        catch (Exception e)
        {
            if (token.IsCancellationRequested) return;
            if (e is LastFmError { Code: 9 } or HttpRequestException { StatusCode: System.Net.HttpStatusCode.Unauthorized or System.Net.HttpStatusCode.Forbidden })
            {
                service.Set(null);
                service.Status = $"{service.Service} rejected your credentials. Disconnect and link again.";
                Toast(service.Status);
            }
            else service.Status = $"Couldn’t submit to {service.Service}. This play won’t be retried.";
        }
        service.Changed?.Invoke();
    }

    private async Task ChangeCommunity(CommunityScrobbler service, Func<CancellationToken, Task> action)
    {
        if (service.Busy || closing) return;
        service.Busy = true;
        service.Status = "Working…";
        service.Changed?.Invoke();
        try { await action(lastFmLifetime.Token); }
        catch (LastFmError e) { service.Status = e.Message.Replace("Last.fm", "Libre.fm"); }
        catch (Exception e) when (e is HttpRequestException or System.Xml.XmlException or OperationCanceledException)
        { service.Status = "Couldn’t reach Libre.fm. Try again later."; }
        catch (Exception) { service.Status = "Couldn’t update this account. Check your desktop keyring and try again."; }
        finally
        {
            service.Busy = false;
            if (!closing) service.Changed?.Invoke();
        }
    }

    private Task LoadCommunity(CommunityScrobbler service, bool unlock) => ChangeCommunity(service, async token =>
    {
        var value = unlock ? await service.Store.UnlockAsync(token) : await service.Store.LoadAsync(token);
        token.ThrowIfCancellationRequested();
        service.Set(value == null ? null : CommunityAccount.Parse(service.Service, value));
        service.Status = value == null ? "Unlock to resume sharing with your saved settings." : "";
    });

    private Control CommunityPaneFor(CommunityScrobbler service)
    {
        bool libre = service.Service == CommunityAccount.Libre;
        var store = service.Store;
        var status = PageNote("", Accent, 13);
        var destination = PageNote("");
        var server = Input("https://music.example.org");
        var key = Input("Maloja API key");
        key.PasswordChar = '●';
        key.IsUndoEnabled = false;
        server.MaxLength = key.MaxLength = 512;
        AutomationProperties.SetName(server, "Maloja server URL");
        AutomationProperties.SetName(key, "Maloja API key");
        var history = StyledToggle($"Scrobble to {service.Service}", false);
        var live = StyledToggle("Share Now Playing on Libre.fm", false);
        Uri? approval = null;
        bool dismissed = false;
        var connect = Btn(libre ? "Authorize in browser" : "Save server", () => Run(ChangeCommunity(service, Connect)), primary: true);
        var finish = Btn("Finish", () => Run(ChangeCommunity(service, Connect)), primary: true);
        var restart = Btn("Start over", () => { approval = null; service.Status = ""; service.Changed?.Invoke(); });
        var setup = libre ? Col(10, PageNote("Approve Pear on Libre.fm, then come back here and choose Finish."), connect,
            Row(8, restart, finish)) : Col(10,
            PageNote("Enter your trusted Maloja server’s base URL and a dedicated API key. Use HTTPS or a local loopback address."),
            server, key, connect);
        var connected = Col(10, destination,
            Line("*,Auto", Txt("Scrobble songs", 16, bold: true), history),
            PageNote("Save a listen after half the song or four minutes, whichever comes first.", size: 13));
        if (libre) connected.Children.Add(Line("*,Auto", Txt("Share Now Playing", 16, bold: true), live));
        var unlock = Btn("Unlock", () => Run(LoadCommunity(service, true)), primary: true);
        var forget = Btn("Disconnect", () => Run(ChangeCommunity(service, async token =>
        {
            service.Set(null);
            store.PauseRestore();
            await store.ForgetAsync(token);
            service.Status = "Disconnected. Sharing is off.";
        })));
        var area = Col(10, setup, connected, Row(8, unlock, forget));
        var panel = Col(10, area, status);
        history.Click += (_, _) => SaveChoices();
        live.Click += (_, _) => SaveChoices();
        panel.AttachedToVisualTree += (_, _) => { service.Changed = Refresh; Refresh(); };
        panel.DetachedFromVisualTree += (_, _) =>
        {
            dismissed = true;
            service.Changed = null;
            key.Text = server.Text = "";
            approval = null;
        };
        Refresh();
        return panel;

        void Refresh()
        {
            var account = service.Account;
            area.IsEnabled = !service.Busy && DesktopSecret.Available;
            setup.IsVisible = !store.Saved && account == null;
            connected.IsVisible = account != null;
            connect.IsVisible = approval == null;
            restart.IsVisible = finish.IsVisible = approval != null;
            unlock.IsVisible = store.Saved && account == null;
            forget.IsVisible = store.Saved;
            destination.Text = account == null ? "" : (libre ? "Connected as " : "Saved server · ") + account.Destination;
            history.IsChecked = account?.Scrobble == true;
            live.IsChecked = account?.NowPlaying == true;
            status.Text = DesktopSecret.Available ? service.Status : "Install secret-tool and enable a desktop keyring.";
            status.IsVisible = !string.IsNullOrEmpty(status.Text);
        }

        async Task Connect(CancellationToken token)
        {
            CommunityAccount account;
            if (libre)
            {
                var api = LastFmApi.LibreFm(LastFmHttp);
                if (approval == null)
                {
                    var uri = await api.Authorize(token);
                    if (dismissed || token.IsCancellationRequested) return;
                    if (await Launcher.LaunchUriAsync(uri)) approval = uri;
                    service.Status = approval == null ? "Couldn’t open your browser." : "Approve access and choose Finish.";
                    return;
                }
                var session = await api.Finish(approval, token);
                account = new(service.Service, session.Username, session.Session);
            }
            else
            {
                account = new(service.Service, server.Text?.Trim() ?? "", key.Text?.Trim() ?? "");
                if (!account.Valid)
                {
                    service.Status = "Check the server URL and API key. Remove any query, fragment or user info.";
                    return;
                }
            }
            if (dismissed || token.IsCancellationRequested) return;
            await service.Save(account, token);
            key.Text = server.Text = "";
            approval = null;
            service.Status = libre ? "Connected. Choose what to share." : "Saved. Your key will be checked on the first scrobble.";
        }

        void SaveChoices()
        {
            if (service.Account is not { } account) return;
            var update = account with { Scrobble = history.IsChecked == true, NowPlaying = libre && live.IsChecked == true };
            Run(ChangeCommunity(service, async token =>
            {
                await service.Save(update, token);
                service.Status = "Sharing choices saved.";
            }));
        }
    }
}
