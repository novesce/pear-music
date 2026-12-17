// SPDX-License-Identifier: GPL-3.0-only
namespace PearMusic;

internal sealed partial class MainWindow
{
    private async void SaveToAppleLibrary(string type, string id, string title)
    {
        if (closing) return;
        if (api is not { Personal: true } account)
        {
            Dialog(Col(14,
                Line("*,Auto", DisplayText("Add to Apple Music", 26), Btn("", CloseDialog, "close", hint: "Close")),
                PageNote("Sign in with Apple Music first. Then choose Add to library again to save this item."),
                Btn("Open Apple Library", UsePlayerLibrary, "user", true)));
            return;
        }
        var lifetime = apiLifetime.Token;
        bool Active() => !closing && !lifetime.IsCancellationRequested && api == account;
        AppleApi.LibrarySave result;
        try { result = await account.AddToLibrary(type, id, lifetime); }
        catch (Exception)
        {
            if (Active()) Toast("Couldn’t confirm the change. Check your Apple Music library before trying again.");
            return;
        }
        if (!Active()) return;
        if (result == AppleApi.LibrarySave.Busy) { Toast("Already adding this item to Apple Music…"); return; }
        if (result == AppleApi.LibrarySave.AlreadySaved) { Toast("Already in your Apple Music library."); return; }

        // A newly added song can also create an album and artist. Invalidate
        // only library lists, leaving favorites and catalog browsing intact.
        bool Affected(string category) => category is "songs" or "artists" or "albums";
        if (loadingCollection == library || collections.Any(pair => pair.Value == loadingCollection &&
            !pair.Key.Favorites && Affected(pair.Key.Category)))
        {
            collectionRequest?.Cancel();
            loadingCollection = null;
        }
        library.Clear();
        preloadExpires = null;
        foreach (var key in collections.Keys.Where(k => !k.Favorites && Affected(k.Category)).ToArray())
            collections.Remove(key);
        if (IsCloudPage && !FavoritesOnly && Affected(appleView.Category)) FetchLibrary();
        if (result == AppleApi.LibrarySave.Pending)
            Toast("Apple accepted the request. Refresh your library in a moment to check whether it appeared.");
        else Toast(title == "" ? "Added to your Apple Music library." : $"Added “{title}” to your Apple Music library.");
    }
}
