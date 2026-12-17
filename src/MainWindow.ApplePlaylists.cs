// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Layout;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private bool savingApplePlaylist;

    private void OpenApplePlaylists(JsonObject? song = null)
    {
        if (savingApplePlaylist) { Toast("Saving your Apple Music playlist…"); return; }
        if (!ApiPersonal || api is not { Personal: true } account)
        {
            Dialog(Col(14,
                Line("*,Auto", DisplayText("Apple Music playlists", 27), Btn("", CloseDialog, "close", hint: "Close")),
                PageNote("Sign in with Apple Music to create and edit your playlists. Then open Apple playlists again."),
                Btn("Open Apple Library", UsePlayerLibrary, "user", true)));
            return;
        }

        var lifetime = apiLifetime.Token;
        var reads = CancellationTokenSource.CreateLinkedTokenSource(lifetime);
        var token = reads.Token;
        // Snapshot what the user sees. Playback can advance while the
        // destination list is loading or the user is entering a name.
        var sources = new List<(string Name, string[] Songs, int Skipped)> { ("Empty playlist", [], 0) };
        int selected = 0;
        void AddSource(string label, List<JsonObject> items, bool choose)
        {
            if (items.Count == 0) return;
            var ids = AppleApi.PlaylistSongIds(items);
            if (choose) selected = sources.Count;
            sources.Add((label, ids, items.Count - ids.Length));
        }
        var track = song ?? nowPlaying;
        if (TextOf(track, "title") != "")
            AddSource((song == null ? "Now playing" : "Selected song") + " · " + TextOf(track, "title"), [track],
                song != null || (page is not ("Queue" or "Playlist") && FavoriteSongs.Eligible(track)));
        AddSource("Queue", Items(db["queue"]), song == null && page == "Queue");
        foreach (var list in Items(db["playlists"]))
            AddSource("Pear playlist · " + TextOf(list, "name"), Items(list["tracks"]),
                song == null && page == "Playlist" && Num(list, "id") == playlistId);

        static ComboBox Picker(string label)
        {
            var box = new ComboBox { HorizontalAlignment = HorizontalAlignment.Stretch, MaxDropDownHeight = 280 };
            AutomationProperties.SetName(box, label);
            return box;
        }
        var source = Picker("Songs to add");
        source.ItemsSource = sources.Select(s => s.Name).ToArray();
        source.SelectedIndex = selected;
        var summary = PageNote("", size: 13);
        var mode = Picker("Destination");
        mode.ItemsSource = new[] { "Create a private playlist", "Add to an existing playlist" };
        mode.SelectedIndex = song == null ? 0 : 1;
        var name = Input("New playlist name");
        AutomationProperties.SetName(name, "New playlist name");
        var choices = Picker("Editable Apple Music playlists");
        choices.PlaceholderText = "Choose an editable playlist";
        var id = Input("Or paste a library playlist ID (p.…)");
        AutomationProperties.SetName(id, "Apple Music library playlist ID");
        var hint = PageNote("", size: 13);
        var status = PageNote("", Accent, 13);
        var targets = new List<(string Id, string Name)>();
        bool fetching = false;
        int? offset = 0;
        Button more = null!, save = null!;
        var form = Col(12);
        more = Btn("Load more", Load, "down");
        var existing = Col(8, choices, id, Line("*,Auto", hint, more));
        save = Btn("Create playlist", Save, "plus", true);
        form.Children.AddRange([Caption("Songs to add", Accent), source, summary, Caption("Destination", Accent),
            mode, name, existing, save]);
        var content = Col(14,
            Line("*,Auto", DisplayText("Apple Music playlists", 27), Btn("", CloseDialog, "close", hint: "Close")),
            form, status);
        content.DetachedFromVisualTree += (_, _) => { reads.Cancel(); reads.Dispose(); };
        choices.SelectionChanged += (_, _) =>
        {
            if (choices.SelectedIndex >= 0) id.Text = targets[choices.SelectedIndex].Id;
        };
        id.TextChanged += (_, _) =>
        {
            if (choices.SelectedIndex >= 0 && targets[choices.SelectedIndex].Id != id.Text?.Trim())
                choices.SelectedIndex = -1;
            Update();
        };
        name.TextChanged += (_, _) => Update();
        source.SelectionChanged += (_, _) => Update();
        mode.SelectionChanged += (_, _) => Update();
        Dialog(new ScrollViewer { Content = content }, 540);
        Update();

        void Update()
        {
            if (token.IsCancellationRequested || source.SelectedIndex < 0) return;
            bool create = mode.SelectedIndex == 0;
            var selection = sources[source.SelectedIndex];
            int count = selection.Songs.Length;
            name.IsVisible = create;
            existing.IsVisible = !create;
            string label = count == 1 ? "1 song" : $"{count} songs";
            summary.Text = source.SelectedIndex == 0
                ? create ? "Create an empty playlist in Apple Music." : "Choose songs to add to this playlist."
                : $"{label} in their original order." + (selection.Skipped == 0 ? "" :
                    $" Skipping {selection.Skipped} without an Apple Music song ID.");
            save.Content = create ? "Create private playlist" : "Add " + label;
            save.IsEnabled = (source.SelectedIndex == 0 || count > 0) && (create
                ? !string.IsNullOrWhiteSpace(name.Text)
                : count > 0 && AppleApi.LibraryPlaylistId(id.Text?.Trim() ?? ""));
            if (!create && offset == 0 && !fetching && hint.Text == "") Load();
        }

        async void Load()
        {
            if (fetching || offset == null || token.IsCancellationRequested) return;
            fetching = true;
            more.IsEnabled = false;
            hint.Text = "Loading playlists…";
            try
            {
                var result = await account.EditablePlaylists(offset.Value, token);
                if (token.IsCancellationRequested || api != account) return;
                offset = result.Next;
                foreach (var item in result.Items)
                {
                    targets.Add(item);
                    choices.Items.Add(item.Name + " · " + item.Id);
                }
                hint.Text = targets.Count > 0 ? "Only playlists you can edit are listed." :
                    offset.HasValue ? "No editable playlists on this page." : "No editable playlists found.";
                more.IsVisible = offset.HasValue;
                more.Content = "Load more";
            }
            catch (Exception)
            {
                hint.Text = "Couldn’t load playlists. You can still paste a playlist ID.";
                more.Content = "Retry";
            }
            finally { fetching = false; more.IsEnabled = true; }
        }

        async void Save()
        {
            if (savingApplePlaylist || !save.IsEnabled || token.IsCancellationRequested || api != account) return;
            var songs = sources[source.SelectedIndex].Songs;
            bool create = mode.SelectedIndex == 0;
            string destination = id.Text?.Trim() ?? "";
            savingApplePlaylist = true;
            form.IsEnabled = false;
            status.Text = "Saving to Apple Music…";
            try
            {
                // Dismissing the dialog cancels menu reads. An explicit save
                // stays tied to the account lifetime until Apple confirms it.
                if (create) destination = await account.CreatePlaylist(name.Text ?? "", songs, lifetime);
                else await account.AddToPlaylist(destination, songs, lifetime);
            }
            catch (Exception)
            {
                if (closing || lifetime.IsCancellationRequested || api != account) return;
                const string message = "Apple Music didn’t confirm the change. Check your library before trying again.";
                if (token.IsCancellationRequested) Toast(message);
                else status.Text = message;
                return;
            }
            finally { savingApplePlaylist = false; form.IsEnabled = true; }
            if (closing || lifetime.IsCancellationRequested || api != account) return;
            if (!token.IsCancellationRequested) CloseDialog();
            foreach (var key in collections.Keys.Where(k => k.Category == "playlists" &&
                (k.Id == "" || k.Id == destination)).ToArray()) collections.Remove(key);
            if (IsCloudPage && appleView.Category == "playlists" && (appleView.Root || appleView.Id == destination))
                FetchLibrary();
            var confirmation = create ? "Created your private Apple Music playlist." : "Added to your Apple Music playlist.";
            Toast(confirmation + " Changes may take a moment to appear.");
        }
    }
}
