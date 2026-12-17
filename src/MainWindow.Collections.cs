// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private AppleView appleView = new();
    private readonly AppleCollection library = new(), appleFavorites = new(), stations = new();
    private readonly Dictionary<(string Category, string Id, bool Favorites), AppleCollection> collections = [];
    private AppleCollection? loadingCollection;
    private long? preloadExpires;
    private bool IsCloudPage => page is "Apple Music" or "Pear favorites";
    private bool FavoritesOnly => page == "Pear favorites" && appleView.Root;
    private bool ShowRelated => FavoritesOnly && appleView.Kind is "albums" or "artists";
    private AppleCollection Collection
    {
        get
        {
            if (appleView.Category == "songs") return FavoritesOnly ? appleFavorites : library;
            var key = (appleView.Category, appleView.Id, FavoritesOnly);
            if (collections.TryGetValue(key, out var cached)) return cached;
            if (collections.Count >= 24) collections.Remove(collections.Keys.First());
            return collections[key] = new();
        }
    }
    private void ClearCollections()
    {
        collectionRequest?.Cancel();
        loadingCollection = null;
        preloadExpires = null;
        ClearFavoriteFlags();
        library.Clear(); appleFavorites.Clear(); stations.Clear();
        collections.Clear();
        past.RemoveAll(v => v.View is { Root: false });
        future.RemoveAll(v => v.View is { Root: false });
        if (!appleView.Root && !appleView.Catalog) appleView = new();
        libraryFilter = "";
    }
    private void ReceiveCollection(JsonObject result)
    {
        var list = loadingCollection;
        loadingCollection = null;
        if (api == null || list == null || closing) return;
        list.Receive(result);
        if (list == appleFavorites && list.Error == "")
        {
            if (list.RequestOffset == 0)
            {
                // Dropping off the first page does not prove a song was
                // removed. Recheck visible rows using their catalog IDs.
                favoriteFlags.Clear();
                requestedFlags.Clear();
            }
            foreach (var track in list.Songs)
                if (FavoriteSongs.Eligible(track)) favoriteFlags[TextOf(track, "id")] = true;
            UpdateSongButtons();
        }
        if (page == "Radio" && list == stations) RefreshPage();
        if (!IsCloudPage) return;
        if (ShowRelated && list == Collection && !appleFavorites.Loaded && appleFavorites.Error == "")
            RequestCollection(appleFavorites, false, true, "songs", "");
        if (list == Collection || (ShowRelated && list == appleFavorites)) RefreshPage();
    }
    private void RequestCollection(AppleCollection list, bool more, bool favorites, string category, string id)
    {
        if (api == null || (!ApiPersonal && category != "stations" && !category.StartsWith("catalog-", StringComparison.Ordinal)) ||
            loadingCollection == list || (more && !list.NextOffset.HasValue)) return;
        // Cancel superseded requests. Keep the destination paired
        // with the latest one, even if the user changes pages mid-request.
        loadingCollection = list;
        list.Begin(more);
        Run(LoadCollection(api, list, favorites, category, id));
    }
    private void PreloadLibrary()
    {
        // Only warm the first Songs page in this authorized session. A
        // foreground request can take over immediately via RequestCollection.
        if (loadingCollection != null || library.Loaded) return;
        preloadExpires = Environment.TickCount64 + 60_000;
        RequestCollection(library, false, false, "songs", "");
    }
    private void OpenCollection(bool replay)
    {
        var list = Collection;
        if (list == library && preloadExpires is long until)
        {
            // A long stay in Discover should not leave the first Library
            // visit showing an old snapshot. Subsequent pages cache normally.
            if (Environment.TickCount64 >= until) library.Clear();
            preloadExpires = null;
        }
        if (!list.Loaded || (!replay && FavoritesOnly)) FetchLibrary(repaint: false);
    }
    private void FetchLibrary(bool more = false, bool repaint = true)
    {
        if (!IsCloudPage) return;
        RequestCollection(Collection, more, FavoritesOnly, appleView.Category, appleView.Id);
        if (repaint) RefreshPage();
    }
    private void FetchStations(bool more = false, bool repaint = true)
    {
        if (!ApiConnected) return;
        RequestCollection(stations, more, false, "stations", "");
        if (repaint && page == "Radio") RefreshPage();
    }
    private void PlayStation(JsonObject station)
    {
        if (TextOf(apple.Track, "stationId") == TextOf(station, "id") && isStation) { Toggle(); return; }
        SwitchOutput(async token =>
        {
            engine.ReleaseLocal(); hasSession = false; recorded = "";
            Send("reset");
            await apple.PlayStation(station, token);
        });
    }
}
