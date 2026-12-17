// SPDX-License-Identifier: GPL-3.0-only
using System.Text.RegularExpressions;
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private readonly Dictionary<string, (string Sequence, KeyGesture Gesture)> gestures = [];

    private KeyGesture Shortcut(string id)
    {
        var key = KeyFor(id);
        if (gestures.TryGetValue(id, out var cached) && cached.Sequence == key) return cached.Gesture;
        // The earlier client stored digit and comma keys as Ctrl+1 and Ctrl+,.
        var sequence = Regex.Replace(key.Replace("+,", "+OemComma"), @"\+([0-9])$", "+D$1");
        KeyGesture gesture;
        try { gesture = KeyGesture.Parse(sequence); }
        catch (Exception e) when (e is ArgumentException or FormatException or OverflowException)
        {
            gesture = KeyGesture.Parse(Shortcuts[id].Key);
        }
        gestures[id] = (key, gesture);
        return gesture;
    }

    private void HandleKey(object? sender, KeyEventArgs e)
    {
        if (closing || CaptureShortcut(e)) return;
        if (overlay.IsVisible)
        {
            if (e.Key == Key.Escape) { e.Handled = true; CloseDialog(); }
            return;
        }
        var typing = e.Source is TextBox || FocusManager?.GetFocusedElement() is TextBox;
        if (typing && e.Key == Key.Escape && search.IsKeyboardFocusWithin)
        {
            e.Handled = true;
            search.Clear();
            if (page == "Search") Navigate("Discover");
            else if (page == "Videos") Navigate("Videos");
            else Focus();
            return;
        }
        foreach (var id in Shortcuts.Keys)
        {
            if (id.StartsWith("plugin:", StringComparison.Ordinal) && !PluginEnabled(CommandPlugin.Rehearsal)) continue;
            if (typing && id is not ("find" or "commands")) continue;
            if (!Shortcut(id).Matches(e)) continue;
            e.Handled = true;
            Command(id);
            return;
        }
    }

    private void Command(string id)
    {
        if (id.StartsWith("plugin:", StringComparison.Ordinal)) { RunPlugin(id); return; }
        if (id.StartsWith("cider:", StringComparison.Ordinal)) { RunCider(id); return; }
        switch (id)
        {
            case "find":
                if (mini) Mini();
                search.Focus();
                search.SelectAll();
                break;
            case "commands": Palette(); break;
            case "settings": Navigate("Preferences"); break;
            case "toggle": Toggle(); break;
            case "tools": OpenTools(); break;
            case "atmos": OpenAtmos(); break;
            case "mix": OpenMix(); break;
            case "studio": OpenStudio(); break;
            case "lyricEditor": OpenLyricEditor(); break;
            case "immersive": OpenImmersiveLyrics(); break;
            case "plugins": OpenPlugins(); break;
            case "cider": OpenCider(); break;
            case "lastFm": OpenLastFm(); break;
            case "lyrics": OpenListening(); break;
            case "outputs": OpenOutputs(); break;
            case "smart": ListeningTab(1); break;
            case "stats": ListeningTab(2); break;
            case "room": OpenRoom(); break;
            case "api": OpenApiSetup(); break;
            case "savePlaylist": OpenApplePlaylists(); break;
            case "details": AudioDetails(); break;
            case "next": Advance(); break;
            case "previous": Advance(true); break;
            case "forward": Seek(position + 10); break;
            case "rewind": Seek(position - 10); break;
            case "up": SetVolume(volume + 0.05); break;
            case "down": SetVolume(volume - 0.05); break;
            case "mute": SetVolume(volume > 0 ? 0 : lastVolume); break;
            case "heart":
                if (isStation && !FavoriteSongs.Eligible(nowPlaying))
                    Toast("Wait for Apple Music to identify a song on this station.");
                else ToggleFavorite(nowPlaying);
                break;
            case "queue": Navigate("Queue"); break;
            case "add": EditPlaylist(false); break;
            case "mini": Mini(); break;
            case "downloads": Navigate("Downloads"); break;
            case "local": Navigate("Downloads"); break;
            case "side": prefs["showSide"] = !Flag(prefs, "showSide", true); ApplySettings(); break;
            case "shuffle":
                shuffle = !shuffle;
                BuildDeck();
                UpdatePlayback();
                break;
            case "repeat":
                repeat = (repeat + 1) % 3;
                BuildDeck();
                UpdatePlayback();
                Toast(new[] { "Repeat off", "Repeat list", "Repeat song" }[repeat]);
                break;
            case "backPage": Travel(true); break;
            case "nextPage": Travel(false); break;
            case "albums": Navigate("Apple Music", new AppleView("albums")); break;
            case "artists": Navigate("Apple Music", new AppleView("artists")); break;
            case "appleLists": Navigate("Apple Music", new AppleView("playlists")); break;
            case "web": Navigate("Apple Music"); break;
            case "home": Navigate("Discover"); break;
            case "favorites":
            case "appleFavorites": Navigate("Pear favorites"); break;
            case "history": Navigate("History"); break;
            case "chart": Navigate("Top 50"); break;
            case "radio": Navigate("Radio"); break;
            case "videos": Navigate("Videos"); break;
        }
    }

    private void Palette()
    {
        var choices = Shortcuts.Where(p => p.Key != "commands" &&
            (!p.Key.StartsWith("plugin:", StringComparison.Ordinal) || PluginEnabled(CommandPlugin.Rehearsal))).Select(p =>
            (p.Key, p.Value.Name, Regex.Replace(KeyFor(p.Key).Replace("OemComma", ","), @"\bD([0-9])\b", "$1")));
        ChoiceDialog("Commands", "Find a command or shortcut", choices.Concat(PluginChoices()).Concat(CiderChoices()), Command);
    }

    private void ChooseMarket()
    {
        var choices = Markets.OrderByDescending(p => p.Key == Market).ThenBy(p => p.Value)
            .Select(p => (p.Key, p.Value, p.Key.ToUpperInvariant()));
        ChoiceDialog("Catalog region", "Find a country or region", choices, code =>
        {
            if (Market == code) return;
            prefs["market"] = code;
            SaveSettings();
            charts.Clear();
            results.Clear();
            FetchCharts();
            if (page is "Search" or "Videos") Search(query);
            else Navigate("Discover");
            Toolbar();
        }, Market);
    }

    private void ChoiceDialog(string title, string hint, IEnumerable<(string Id, string Name, string Detail)> items,
                              Action<string> choose, string? active = null)
    {
        var filter = Input(hint);
        AutomationProperties.SetName(filter, hint);
        var list = Col(3);
        var scroll = new ScrollViewer { MaxHeight = 320, Content = list };
        var choices = new List<(string Id, string Search, Button Row)>();
        var visible = new List<(string Id, Button Row)>();
        var empty = Txt("No matches", 14, "#c3b4ce");
        empty.Margin = new Thickness(12, 18);
        int cursor = -1;
        void RunChoice(string id) { CloseDialog(); choose(id); }
        foreach (var item in items)
        {
            var button = Btn("", () => RunChoice(item.Id));
            button.Content = Line("*,Auto", Txt(item.Name, 14, item.Id == active ? Accent : "#f6f3fa", true),
                Txt(item.Detail, 13, "#c8b9cf"));
            button.HorizontalAlignment = button.HorizontalContentAlignment = HorizontalAlignment.Stretch;
            button.CornerRadius = new CornerRadius(10);
            button.Padding = new Thickness(13, 4);
            AutomationProperties.SetName(button, item.Name + " " + item.Detail);
            choices.Add((item.Id, item.Name + " " + item.Detail, button));
            list.Children.Add(button);
        }
        list.Children.Add(empty);
        void Select(int target)
        {
            if (visible.Count == 0) return;
            if (cursor >= 0) visible[cursor].Row.Background = Brushes.Transparent;
            cursor = Math.Clamp(target, 0, visible.Count - 1);
            var row = visible[cursor].Row;
            row.Background = Ink(colors.Light ? "#18000000" : "#493044");
            row.BringIntoView();
        }
        void Filter()
        {
            var keyword = filter.Text?.Trim() ?? "";
            visible.Clear();
            foreach (var item in choices)
            {
                item.Row.Background = Brushes.Transparent;
                item.Row.IsVisible = item.Search.Contains(keyword, StringComparison.OrdinalIgnoreCase);
                if (item.Row.IsVisible) visible.Add((item.Id, item.Row));
            }
            cursor = -1;
            scroll.Offset = default;
            empty.IsVisible = visible.Count == 0;
            Select(0);
        }
        filter.TextChanged += (_, _) => Filter();
        filter.AddHandler(KeyDownEvent, (_, e) =>
        {
            if (cursor < 0) return;
            switch (e.Key)
            {
                case Key.Down: Select(cursor + 1); break;
                case Key.Up: Select(cursor - 1); break;
                case Key.Enter: RunChoice(visible[cursor].Id); break;
                default: return;
            }
            e.Handled = true;
        }, RoutingStrategies.Tunnel);
        Filter();
        Dialog(Col(12, Line("*,Auto", Txt(title, 21, bold: true), Btn("", CloseDialog, "close", hint: "Close")),
            filter, scroll), 510);
    }
}
