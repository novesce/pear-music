// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia.Controls;
using Avalonia.Platform.Storage;
using Avalonia.Input.Platform;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private PhraseLoop? phrase;
    private List<CommandPlugin>? installed;
    private List<CommandPlugin> Plugins => installed ??= ReadPlugins();

    private List<CommandPlugin> ReadPlugins()
    {
        var list = CommandPlugin.Bundled.ToList();
        foreach (var node in Items(prefs["commandPlugins"]).Take(CommandPlugin.MaxImports))
        {
            try
            {
                var p = CommandPlugin.Parse(System.Text.Encoding.UTF8.GetBytes(node.ToJsonString()));
                if (!list.Any(old => old.Id == p.Id)) list.Add(p);
            }
            catch (InvalidDataException) { /* A damaged pack cannot hide the remaining tools. */ }
        }
        return list;
    }

    private bool PluginEnabled(CommandPlugin plugin) => Flag(prefs["pluginEnabled"] as JsonObject, plugin.Id, true);
    private void SavePlugins()
    {
        prefs["commandPlugins"] = new JsonArray(Plugins.Except(CommandPlugin.Bundled)
            .Select(p => JsonNode.Parse(p.Export())).ToArray());
        SaveSettings();
    }

    private IEnumerable<(string Id, string Name, string Detail)> PluginChoices() =>
        Plugins.Where(PluginEnabled).SelectMany(p => p.Commands.Select((c, i) => ($"plugin:{p.Id}:{i}", c.Title, p.Name)))
            .Where(item => !Shortcuts.ContainsKey(item.Item1));

    private void OpenPlugins()
    {
        var panel = Col(14,
            Line("*,Auto", DisplayText("plugins", 32), Btn("", CloseDialog, "close", hint: "Close")),
            PageNote($"Run commands here or press {KeyFor("commands")} to search. Add Pear command packs or open the Cider plugin manager."),
            Row(8, Btn("Cider plugins", OpenCider, "music", true), Btn("Import JSON", ImportPlugin, "open"), Btn("Save example", ExportExample)));
        foreach (var p in Plugins)
        {
            var toggle = StyledToggle("Enable " + p.Name, PluginEnabled(p));
            var run = Btn("Commands", () => PluginDetails(p), "right");
            toggle.IsCheckedChanged += (_, _) =>
            {
                if (prefs["pluginEnabled"] is not JsonObject) prefs["pluginEnabled"] = new JsonObject();
                prefs["pluginEnabled"]![p.Id] = toggle.IsChecked == true;
                if (!PluginEnabled(p) && phrase?.Plugin == p.Id) phrase = null;
                SaveSettings();
            };
            panel.Children.Add(PreferenceRule());
            panel.Children.Add(Line("*,Auto,Auto", Col(4, Txt(p.Name, 18, bold: true),
                PageNote(p.Description, size: 13)), run, toggle));
        }
        if (phrase != null) panel.Children.Add(Btn("Clear current loop", () => { phrase = null; OpenPlugins(); }));
        Dialog(new ScrollViewer { Content = panel }, 586);
    }

    private void PluginDetails(CommandPlugin p, bool preview = false)
    {
        var list = Col(12, Line("*,Auto", Txt(p.Name, 22, bold: true), Btn("Back", OpenPlugins)),
            PageNote(p.Description), Caption(preview ? "Review before installing" : "Commands", Accent));
        foreach (var (index, command) in p.Commands.Index())
        {
            var entry = Col(3, Txt(command.Title, 16, bold: true), PageNote(command.Summary, size: 13));
            if (preview) { list.Children.Add(entry); continue; }
            string id = $"plugin:{p.Id}:{index}";
            var run = Btn("Run", () => { CloseDialog(); RunPlugin(id); }, "play", hint: command.Title);
            run.IsEnabled = PluginEnabled(p);
            list.Children.Add(Line("*,Auto,Auto", entry, Txt(Shortcuts.ContainsKey(id) ? KeyFor(id) : "", 13, Accent), run));
        }
        if (preview)
        {
            list.Children.Add(PageNote("These commands run only when you choose them. They can change playback, search the catalog or copy text.", size: 13));
            list.Children.Add(Btn("Install and enable", () =>
            {
                Plugins.Add(p);
                (prefs["pluginEnabled"] as JsonObject)?.Remove(p.Id);
                SavePlugins();
                OpenPlugins();
            }, primary: true));
        }
        else
        {
            if (!PluginEnabled(p)) list.Children.Add(PageNote("Enable this plugin to run its commands.", Accent));
            if (!CommandPlugin.Bundled.Contains(p))
                list.Children.Add(Btn("Remove plugin", () => ConfirmPreference("Remove plugin?", p.Name, "Remove", () =>
                {
                    Plugins.Remove(p);
                    (prefs["pluginEnabled"] as JsonObject)?.Remove(p.Id);
                    if (phrase?.Plugin == p.Id) phrase = null;
                    SavePlugins();
                    OpenPlugins();
                })));
        }
        Dialog(new ScrollViewer { Content = list }, 540);
    }

    private static readonly FilePickerFileType PluginFile = new("Pear Music plugin") { Patterns = ["*.json"] };
    private async void ImportPlugin()
    {
        if (Plugins.Count >= CommandPlugin.Bundled.Length + CommandPlugin.MaxImports)
        { Toast("Remove a plugin before adding another."); return; }
        try
        {
            using var file = (await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
            { Title = "Import plugin", FileTypeFilter = [PluginFile] })).FirstOrDefault();
            if (closing || file == null) return;
            await using var input = await file.OpenReadAsync();
            var p = await CommandPlugin.Read(input);
            if (closing) return;
            if (Plugins.Any(old => old.Id == p.Id)) { Toast("That plugin ID is already installed."); return; }
            PluginDetails(p, true);
        }
        catch (InvalidDataException) { Toast("Choose a valid Pear plugin JSON file up to 16 KiB."); }
        catch (Exception) { Toast("Couldn’t open the plugin file."); }
    }

    private async void ExportExample()
    {
        try
        {
            using var file = await StorageProvider.SaveFilePickerAsync(new FilePickerSaveOptions
            { Title = "Save plugin example", SuggestedFileName = "my-practice.json", DefaultExtension = "json",
              FileTypeChoices = [PluginFile], ShowOverwritePrompt = true });
            if (closing || file == null) return;
            var example = CommandPlugin.Rehearsal with { Id = "my-practice", Name = "My practice" };
            await using var output = await file.OpenWriteAsync();
            if (output.CanSeek) output.SetLength(0);
            await output.WriteAsync(example.Export());
        }
        catch (Exception) { Toast("Couldn’t save the example plugin."); }
    }

    private void TickLoop(long now)
    {
        if (phrase == null) return;
        if (following != null || isStation || phrase.Track != LyricTarget()) { phrase = null; return; }
        if (!loading && !seeking && playing && phrase.Rewind(position, now)) Seek(phrase.Start);
    }

    private async void RunPlugin(string id)
    {
        var parts = id.Split(':');
        if (parts.Length != 3 || Plugins.Find(p => p.Id == parts[1]) is not { } p ||
            !int.TryParse(parts[2], out int i) || i < 0 || i >= p.Commands.Length) return;
        if (!PluginEnabled(p)) { Toast("Enable this plugin in Music tools first."); return; }
        var c = p.Commands[i];
        double n = c.Value ?? 0;
        if (c.Action == "clear") { phrase = null; Toast("Loop cleared"); return; }
        if (c.Action == "sleep") { sleepAt = Environment.TickCount64 + (long)n * 60000; Toast(c.Summary); return; }
        if (c.Action is "artist" or "album")
        {
            var query = TextOf(nowPlaying, c.Action).Trim();
            if (query.Length == 0) { Toast("No " + c.Action + " for this track."); return; }
            Navigate("Search", searchFor: query);
            return;
        }
        if (c.Action == "copy")
        {
            string title = TextOf(nowPlaying, "title");
            string song = TextOf(nowPlaying, "id");
            string url = !isLocal && !isVideo && FavoriteSongs.Eligible(nowPlaying) && song.All(char.IsAsciiDigit)
                ? $"https://music.apple.com/{Market}/song/{song}" : "";
            if (title == "" || url == "" && c.Text!.Contains("{url}"))
            { Toast("Select a song with the requested details."); return; }
            try
            {
                if (Clipboard == null) throw new IOException();
                await Clipboard.SetTextAsync(c.Render(title, TextOf(nowPlaying, "artist"), TextOf(nowPlaying, "album"), TimeText(position), url));
                Toast("Copied to clipboard");
            }
            catch (Exception) { Toast("Clipboard unavailable."); }
            return;
        }
        if (following != null || isStation) { Toast("Unavailable during radio or while following a room."); return; }
        if (c.Action == "speed") { prefs["playbackSpeed"] = n; SaveSettings(); Toast(c.Summary); return; }
        string key = LyricTarget();
        if (loading || duration <= 0 || key == "") { Toast("Select a seekable song first."); return; }
        if (c.Action == "seek") { Seek(position + n); return; }
        if (c.Action == "mark") { phrase = new(p.Id, key, position); Toast("Loop start at " + TimeText(position)); return; }
        if (phrase?.Track != key || phrase.Plugin != p.Id || !phrase.SetEnd(position))
        { Toast("Mark the start first, then wait at least two seconds."); return; }
        TickLoop(Environment.TickCount64);
        Toast($"Looping {TimeText(phrase.Start)} – {TimeText(phrase.End!.Value)}");
    }
}
