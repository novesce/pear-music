// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia.Automation;
using Avalonia.Controls;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private readonly Dictionary<string, bool> favoriteFlags = [];
    private readonly HashSet<string> requestedFlags = [], pendingFlags = [], savingFavorites = [];
    private int favoriteSession;
    private bool lookingUpFavorites;
    private bool FavoritePage => FavoritesOnly && appleView.Kind == "songs";
    private List<JsonObject> CombinedFavorites() => FavoriteSongs.Merge(appleFavorites.Songs, Items(db["favorites"]));
    private bool LocalHeart(string id) => db["favorites"] is JsonArray favs && favs.Any(x => TextOf(x, "id") == id);

    private void ClearFavoriteFlags()
    {
        favoriteSession++;
        favoriteFlags.Clear();
        requestedFlags.Clear();
        pendingFlags.Clear();
        savingFavorites.Clear();
        lookingUpFavorites = false;
    }

    // Visible rows and the player share one batched lookup. A track can be
    // favorited even when it isn't on the loaded page of Favorite Songs.
    private async void LookupFavorite(string id)
    {
        if (!ApiPersonal || closing || favoriteFlags.ContainsKey(id) || !requestedFlags.Add(id)) return;
        pendingFlags.Add(id);
        if (lookingUpFavorites) return;
        lookingUpFavorites = true;
        int session = favoriteSession;
        try
        {
            while (pendingFlags.Count > 0)
            {
                await Task.Delay(100);
                if (closing || session != favoriteSession) return;
                var ids = pendingFlags.Take(50).ToArray();
                pendingFlags.ExceptWith(ids);
                var result = await FavoriteFlags(ids);
                if (closing || session != favoriteSession) return;
                foreach (var (key, flag) in result)
                    if (!savingFavorites.Contains(key)) favoriteFlags.TryAdd(key, flag);
                UpdateSongButtons();
            }
        }
        finally { if (session == favoriteSession) lookingUpFavorites = false; }
    }

    private string FavoriteLabel(string id)
    {
        if (savingFavorites.Contains(id)) return "Updating Pear favorites…";
        if (favoriteFlags.GetValueOrDefault(id)) return "Remove from Pear favorites on Apple Music";
        if (LocalHeart(id)) return ApiPersonal ? "Sync this favorite to Apple Music" : "Remove from this device";
        return ApiPersonal ? "Add to Pear favorites on Apple Music" : "Add to Pear favorites";
    }

    private Button Heart(JsonObject song)
    {
        var id = TextOf(song, "id");
        var b = Btn("", () => ToggleFavorite(song), "heart");
        if (!FavoriteSongs.Eligible(song)) { b.IsVisible = false; return b; }
        Watch(b, () =>
        {
            LookupFavorite(id);
            bool busy = savingFavorites.Contains(id);
            bool saved = favoriteFlags.GetValueOrDefault(id) || LocalHeart(id);
            b.IsEnabled = !busy;
            b.Content = Icon(busy ? "timer" : "heart", 18, saved ? Accent : "#bcb0c8", filled: saved && !busy);
            ToolTip.SetTip(b, FavoriteLabel(id));
            AutomationProperties.SetName(b, FavoriteLabel(id) + " · " + TextOf(song, "title"));
        });
        return b;
    }

    private void ToggleFavorite(JsonObject song)
    {
        if (!FavoriteSongs.Eligible(song)) { Toast("Choose a catalog song first."); return; }
        var id = TextOf(song, "id");
        if (savingFavorites.Contains(id)) return;
        if (!ApiPersonal)
        {
            bool local = LocalHeart(id);
            Dialog(Col(12, Line("*,Auto", Txt("Pear favorites", 22), Btn("", CloseDialog, "close")),
                PageNote(local ? "This song is saved on this device. Sign in to sync your favorites." :
                    "Use your Apple Music sign-in to sync favorites, or save this song on this device."),
                Row(8, Btn("Open Apple Library", UsePlayerLibrary, "user", true),
                    Btn(local ? "Remove locally" : "Save on device", () =>
                    {
                        CloseDialog();
                        Send(local ? "unstarLocal" : "star", new { track = song });
                    }, local ? "close" : "heart"))), 460);
            return;
        }
        if (LocalHeart(id) && !favoriteFlags.GetValueOrDefault(id))
        {
            Dialog(Col(12, Line("*,Auto", Txt("Saved on this device", 22), Btn("", CloseDialog, "close")),
                PageNote(TextOf(song, "title") + " · " + TextOf(song, "artist")),
                Row(8, Btn("Sync to Apple Music", () => { CloseDialog(); Run(SaveFavorite(song, true)); }, "reload", true),
                    Btn("Remove locally", () => { CloseDialog(); Send("unstarLocal", new { track = song }); }, "close"))), 470);
            return;
        }
        // An unknown state is always an explicit add, never a blind toggle.
        Run(SaveFavorite(song, !favoriteFlags.GetValueOrDefault(id)));
    }

    private async Task SaveFavorite(JsonObject song, bool desired)
    {
        string id = TextOf(song, "id");
        if (!ApiPersonal || !FavoriteSongs.Eligible(song) || !savingFavorites.Add(id)) return;
        int session = favoriteSession;
        UpdateSongButtons();
        var result = await FavoriteFlags([id], desired);
        if (closing || session != favoriteSession) return;
        savingFavorites.Remove(id);
        if (!result.TryGetValue(id, out var confirmed) || confirmed != desired)
        {
            requestedFlags.Remove(id);
            favoriteFlags.Remove(id);
            UpdateSongButtons();
            Toast("Couldn’t confirm the change with Apple Music. Refresh Pear favorites to check.");
            return;
        }

        favoriteFlags[id] = desired;
        // A page started before this write must not overwrite its result.
        bool refresh = loadingCollection == appleFavorites || appleFavorites.NextOffset.HasValue;
        if (loadingCollection == appleFavorites) loadingCollection = null;
        appleFavorites.Songs.RemoveAll(x => TextOf(x, "id") == id);
        if (desired) appleFavorites.Songs.Insert(0, song.DeepClone().AsObject());
        if (LocalHeart(id)) Send("unstarLocal", new { track = song });
        UpdateSongButtons();
        if (refresh && (FavoritePage || ShowRelated))
            RequestCollection(appleFavorites, false, true, "songs", "");
        if (FavoritePage || ShowRelated) RefreshPage();
        Toast(desired ? "Added to Pear favorites on Apple Music" : "Removed from Pear favorites on Apple Music");
    }
}
