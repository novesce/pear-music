// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal sealed partial class MainWindow
{
    // Only a direct developer connection goes to the background catalog client.
    // Library requests may instead use the signed-in desktop player.
    private AppleApi? directApi, api;
    private bool restoringApi;
    private bool ApiPersonal => api?.Personal == true;
    private bool ApiConnected => api != null;
    private bool CanBrowse => ApiPersonal || (appleView.Catalog && ApiConnected);
    private bool CheckingLibrary => restoringApi || apple.Checking || apple.SigningIn || login;
    private string ConnectionLabel => directApi?.Personal == true ? "Library via Apple Music API" :
        api?.UsesPlayer == true ? "Library via Firefox" : directApi != null ? "Catalog API · Firefox library" :
        "Apple Music via Firefox";
    private CancellationTokenSource apiLifetime = new();
    private CancellationTokenSource? collectionRequest;

    private async Task RestoreApi()
    {
        var token = apiLifetime.Token;
        restoringApi = true;
        AppleApi? saved = null;
        if (!Flag(prefs, "preferFirefoxLibrary"))
        {
            try
            {
                saved = await AppleCredentials.LoadAsync(token);
                if (saved?.Expired == true) saved = null;
            }
            catch (Exception) { /* A missing or locked keyring never blocks player access. */ }
        }
        if (restoringApi && !token.IsCancellationRequested && !closing) ApplyApi(saved);
    }

    private void UsePlayerLibrary() => Navigate("Apple Music");

    private void UseFirefox()
    {
        CloseDialog();
        // Keep any saved credentials available for an explicit Load saved.
        prefs["preferFirefoxLibrary"] = true;
        SaveSettings();
        ApplyApi(null);
        if (!IsCloudPage) Navigate("Apple Music");
    }

    private void ApplyApi(AppleApi? next)
    {
        restoringApi = false;
        bool changed = directApi != next;
        directApi = next;
        if (changed)
        {
            client.SetApi(next);
            gettingCharts = false;
            if (ShowsCharts) FetchCharts(repaint: false);
            else if (page is "Search" or "Videos" && query.Length != 0)
            {
                searching = true;
                Send("search", new { market = Market, query, videos = page == "Videos" });
            }
        }
        SyncLibraryConnection();
        EnsureLibraryPlayer();
        if (IsCloudPage || page is "Radio" or "Preferences") RefreshPage();
    }

    private void SyncLibraryConnection()
    {
        if (restoringApi || closing) return;
        var next = apple.LibraryConnection(directApi);
        if (next == api) return;
        apiLifetime.Cancel();
        apiLifetime.Dispose();
        apiLifetime = new();
        ClearCollections();
        api = next;
        if (api != null) api.CatalogMarket = Market;
        if (IsCloudPage && CanBrowse) FetchLibrary(repaint: false);
        else if (page == "Radio" && ApiConnected) FetchStations(repaint: false);
        else if (page == "Discover" && directApi?.Personal == true) PreloadLibrary();
        if (page == "Preferences") RefreshPage();
        UpdateSongButtons();
    }

    private void EnsureLibraryPlayer()
    {
        if (closing || CheckingLibrary || apple.Authorized) return;
        if ((IsCloudPage && !CanBrowse) || (page == "Radio" && !ApiConnected))
            Run(apple.EnsurePlayer());
    }

    private string LibraryHint => restoringApi ? "Checking your saved connection…" :
        apple.Checking ? "Checking your Apple Music sign-in in Firefox…" :
        apple.SigningIn || login ? "Complete sign-in in the Apple Music window." :
        apple.SessionError != "" ? apple.SessionError :
        "Sign in with your Apple Music subscription. Pear uses the same Firefox session as playback.";
    private string LibraryAction => restoringApi || apple.Checking ? "Connecting…" :
        apple.SessionError != "" ? "Retry" : apple.SigningIn || login ? "Show sign-in" : "Sign in to Apple Music";

    private void ConnectLibrary()
    {
        if (restoringApi || apple.Checking) return;
        CloseDialog();
        if (apple.Authorized) { SyncLibraryConnection(); return; }
        if (apple.SessionError != "") Run(apple.EnsurePlayer());
        else SignIn();
    }

    private async Task LoadCollection(AppleApi current, AppleCollection list, bool favorites, string category, string id)
    {
        collectionRequest?.Cancel();
        using var request = CancellationTokenSource.CreateLinkedTokenSource(apiLifetime.Token);
        collectionRequest = request;
        try
        {
            var result = await current.Library(list.RequestOffset, favorites, category, id, request.Token);
            if (!request.IsCancellationRequested && loadingCollection == list) ReceiveCollection(result);
        }
        catch (OperationCanceledException) when (request.IsCancellationRequested) { }
        finally { if (collectionRequest == request) collectionRequest = null; }
    }

    private async Task<Dictionary<string, bool>> FavoriteFlags(string[] ids, bool? desired = null)
    {
        if (api == null) return [];
        var token = apiLifetime.Token;
        try { return await api.FavoriteFlags(ids, desired, token); }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { return []; }
    }
}
