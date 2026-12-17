// SPDX-License-Identifier: GPL-3.0-only
namespace PearMusic;

internal sealed partial class MainWindow
{
    private sealed record Visit(string Name, AppleView? View = null, int LocalList = 0, string SearchFor = "");
    private readonly List<Visit> past = [], future = [];
    private Visit CurrentVisit => new(page, IsCloudPage ? appleView : null, page == "Playlist" ? playlistId : 0,
        page is "Search" or "Videos" ? query : "");

    private void Travel(bool backwards)
    {
        var from = backwards ? past : future;
        if (from.Count == 0) return;
        var visit = from[^1];
        from.RemoveAt(from.Count - 1);
        (backwards ? future : past).Add(CurrentVisit);
        Navigate(visit.Name, visit.View, visit.LocalList, visit.SearchFor, replay: true);
    }

    private void Navigate(string name, AppleView? view = null, int localList = 0, string searchFor = "", bool replay = false)
    {
        if (mini) Mini();
        CloseDialog();
        var previous = CurrentVisit;
        page = name;
        playlistId = localList;
        appleView = view ?? new();
        if (page is "Search" or "Videos") query = searchFor;
        if (previous != CurrentVisit)
        {
            sortMode = 0;
            libraryFilter = "";
            if (!replay)
            {
                if (past.Count >= 50) past.RemoveAt(0);
                past.Add(previous);
                future.Clear();
            }
        }
        if (ShowsCharts && !gettingCharts && charts.Count == 0) FetchCharts(repaint: false);
        if (page == "Downloads") RefreshDownloads();
        if (page is "Search" or "Videos")
        {
            search.Text = query;
            searchError = ""; results = []; searching = query.Length > 0;
            if (searching) Send("search", new { market = Market, query, videos = page == "Videos" });
        }
        else if (previous.Name is "Search" or "Videos") search.Clear();
        search.Watermark = page == "Videos" ? "Search videos" : "Search music";
        if (IsCloudPage || page == "Radio")
        {
            EnsureLibraryPlayer();
            if (page == "Radio") { if (!stations.Loaded && ApiConnected) FetchStations(repaint: false); }
            else if (CanBrowse) OpenCollection(replay);
        }
        Sidebar(); UpdatePivots(); RefreshPage();
        if (search.IsKeyboardFocusWithin) FocusManager?.ClearFocus();
    }
}
