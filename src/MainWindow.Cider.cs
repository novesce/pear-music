// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia.Controls;
using Avalonia.Platform.Storage;
using Entry = PearMusic.CiderStore.Entry;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private sealed class ActivePlugin(Entry entry, CiderSession host, bool playback, bool audio, bool queue, bool catalog)
    {
        internal readonly Entry Package = entry;
        internal readonly CiderSession Host = host;
        internal readonly bool Playback = playback, Audio = audio, ShareQueue = queue;
        internal readonly bool Catalog = catalog;
        internal long NextLookup;
        internal CancellationTokenSource? Lookup;
        internal CiderQueue? Queue;
        internal string Session = "";
        internal Task Saving = Task.CompletedTask;
        internal bool SaveWarning;
        internal bool Ready, Meter;
        internal long NextAction, NextNotice, NextPrompt, ShowUntil;
        internal string[] Commands = [];
        internal JsonObject? Settings;
        internal long Deadline = Environment.TickCount64 + 20000;
    }

    private readonly Dictionary<string, ActivePlugin> cider = [];
    private static readonly CiderStore packages = CiderStore.Default;
    private event Action? ciderChanged;
    private string ciderStatus = "";
    private string previousCiderState = "";

    private static string PackageLabel(Entry entry) => string.Join("  ·  ",
        new[] { entry.Version, entry.Author, entry.Id }.Where(s => s.Length > 0));

    private async void OpenCider()
    {
        var list = Col(12, PageNote("Checking installed plugins…"));
        var status = PageNote(ciderStatus, Accent, 13);
        var panel = Col(12,
            Line("Auto,*,Auto", Btn("", OpenPlugins, "left", hint: "Plugins"), DisplayText("Cider plugins", 30),
                Btn("", CloseDialog, "close", hint: "Close")),
            PageNote("Import a built PluginKit package. You can use bundled WAV effects directly. Plugins start only when you choose Run.", size: 14),
            Row(8, Btn("Import ZIP", () => ImportCider(false), "open", true),
                Btn("Open folder", () => ImportCider(true), "open"), Btn("Marketplace", BrowseCider, "link")),
            status, list);
        Entry[] entries = [];
        void Draw()
        {
            list.Children.Clear();
            status.Text = ciderStatus;
            status.IsVisible = !string.IsNullOrEmpty(ciderStatus);
            if (entries.Length == 0)
                list.Children.Add(PageNote("No plugins installed. Choose a ZIP from the marketplace or a folder containing plugin.yml and its compiled JavaScript."));
            foreach (var entry in entries)
            {
                var active = cider.GetValueOrDefault(entry.Generation);
                list.Children.Add(PreferenceRule());
                var info = active == null ? entry.Impulses.Length > 0 ? $"{entry.Impulses.Length} WAV files" : "Stopped" :
                    active.Ready ? $"Running  ·  {active.Commands.Length} commands" : "Starting…";
                list.Children.Add(Line("*,Auto", Col(4, Txt(entry.Name, 18, bold: true),
                    PageNote(info + "  ·  " + entry.Version, active == null ? colors.Muted : Accent, 13)),
                    Btn(active == null ? "Manage" : "Commands", () => CiderDetails(entry), "right")));
            }
        }
        bool detached = false;
        panel.DetachedFromVisualTree += (_, _) => { detached = true; ciderChanged -= Draw; };
        Dialog(new ScrollViewer { Content = panel }, 570);
        try { entries = await Task.Run(packages.List); }
        catch (Exception) { ciderStatus = "Couldn’t read the local plugin folder."; }
        if (closing || detached || !overlay.IsVisible) return;
        ciderChanged += Draw;
        Draw();
    }

    private async void BrowseCider()
    {
        try { if (!await Launcher.LaunchUriAsync(new("https://marketplace.cider.sh/plugins"))) throw new IOException(); }
        catch (Exception) { Toast("Open marketplace.cider.sh/plugins to find Cider plugins."); }
    }

    private async void ImportCider(bool folder)
    {
        try
        {
            CiderPackage plugin;
            if (folder)
            {
                using var dir = (await StorageProvider.OpenFolderPickerAsync(new()
                { Title = "Choose a built Cider plugin folder" })).FirstOrDefault();
                if (dir == null || closing) return;
                string path = dir.TryGetLocalPath() ?? throw new InvalidDataException("Choose a local folder.");
                plugin = await Task.Run(() => CiderPackage.FromFolder(path));
            }
            else
            {
                using var file = (await StorageProvider.OpenFilePickerAsync(new()
                {
                    Title = "Import a Cider plugin ZIP",
                    FileTypeFilter = [new FilePickerFileType("Cider plugin") { Patterns = ["*.zip", "*.ZIP", "*.ciderplugin"] }]
                })).FirstOrDefault();
                if (file == null || closing) return;
                await using var stream = await file.OpenReadAsync();
                plugin = await Task.Run(() => CiderPackage.Parse(stream));
            }
            if (closing) return;
            int impulses = plugin.Files.Keys.Count(p => p.EndsWith(".wav", StringComparison.OrdinalIgnoreCase));
            var review = Col(13, Caption("Review Cider plugin", Accent), Txt(plugin.Name, 22, bold: true),
                PageNote(string.Join("  ·  ", plugin.Author, plugin.Version, plugin.Id)),
                PageNote(plugin.Description), PageNote($"{plugin.Files.Count} files  ·  {impulses} WAV files"),
                PageNote("Names and authors come from the package. Only install plugins you trust. Installing saves a local copy and leaves the plugin stopped.", size: 14));
            var install = Btn("Install", () => InstallCider(plugin), primary: true);
            review.Children.Add(Line("*,Auto,Auto", new Border(), Btn("Cancel", OpenCider), install));
            Dialog(new ScrollViewer { Content = review }, 540);
        }
        catch (InvalidDataException e) { Toast(e.Message); }
        catch (Exception) { Toast("Couldn’t read this package. Choose a local Cider plugin ZIP or folder."); }
    }

    private async void InstallCider(CiderPackage plugin)
    {
        CloseDialog();
        try
        {
            var entry = await Task.Run(() => packages.Install(plugin));
            if (closing) return;
            ciderStatus = "";
            CiderDetails(entry);
        }
        catch (InvalidDataException e) { Toast(e.Message); }
        catch (Exception) { Toast("Couldn’t install this plugin. Check the plugin folder and remove any older copy first."); }
    }

    private void CiderDetails(Entry entry)
    {
        var body = Col(12);
        var panel = Col(12, Line("Auto,*,Auto", Btn("", OpenCider, "left", hint: "Cider plugins"),
            Txt(entry.Name, 21, bold: true), Btn("", CloseDialog, "close", hint: "Close")),
            PageNote(PackageLabel(entry), size: 13), PageNote(entry.Description, size: 14), body);
        void Draw()
        {
            body.Children.Clear();
            if (entry.Impulses.Length > 0)
                body.Children.Add(Btn($"Browse {entry.Impulses.Length} WAV effects", () => CiderEffects(entry), "sound"));
            if (ciderStatus.Length > 0) body.Children.Add(PageNote(ciderStatus, Accent, 13));
            body.Children.Add(PreferenceRule());
            if (cider.TryGetValue(entry.Generation, out var active))
            {
                body.Children.Add(Line("*,Auto,Auto", Caption(active.Ready ? "Running" : "Starting…", Accent),
                    Btn("Plugin window", active.Host.Show), Btn("Stop", () => EndCider(active), "stop")));
                if (active.Ready)
                {
                    body.Children.Add(PageNote($"Commands also appear in {KeyFor("commands")}. Closing this panel leaves the plugin running until you stop it or quit.", size: 13));
                    string session = active.Session;
                    foreach (var (index, label) in active.Commands.Index())
                        body.Children.Add(Btn(label, () => { CloseDialog(); RunCider($"cider:{session}:{index}"); }, "play"));
                }
            }
            else
            {
                var playback = new CheckBox { Content = "Allow playback control, including automatic actions" };
                var queue = new CheckBox { Content = "Share up to 100 catalog songs from the queue" };
                var catalog = new CheckBox { Content = "Allow song, album and artist lookups via Apple Music" };
                var audio = new CheckBox { Content = "Share spectrum levels from an active studio effect" };
                body.Children.Add(Col(8, Caption("Run for this session", Accent),
                    PageNote("This runs third-party code in a separate offline window. It receives the current catalog song, artwork, saved lyrics and player status. Never enter a password in a plugin.", size: 14),
                    PageNote("Some views need Cider’s own interface, online services or a different audio engine. Those features may be unavailable.", size: 13),
                    playback, queue, audio, catalog,
                    Line("Auto,*,Auto", Btn("Run plugin", () => StartCider(entry, playback.IsChecked == true, audio.IsChecked == true, queue.IsChecked == true, catalog.IsChecked == true), "play", true),
                        new Border(), Btn("Remove", () => ConfirmPreference("Remove plugin?",
                            "This removes the package and its settings. Imported WAV effects will stay in your library.",
                            "Remove", () => RemoveCider(entry))))));
            }
        }
        ciderChanged += Draw;
        panel.DetachedFromVisualTree += (_, _) => ciderChanged -= Draw;
        Draw();
        Dialog(new ScrollViewer { Content = panel }, 590);
    }

    private void CiderEffects(Entry entry)
    {
        ChoiceDialog("WAV effects", "Find an effect", entry.Impulses.Select(path =>
            (path, Path.GetFileNameWithoutExtension(path).Replace('_', ' '), "WAV")), path => ConfirmCiderEffect(entry, path));
    }

    private void ConfirmCiderEffect(Entry entry, string path)
    {
        if (!entry.Impulses.Contains(path, StringComparer.Ordinal)) return;
        ConfirmPreference("Import and apply effect?",
            Path.GetFileName(path) + " will replace the active Pear effect. Use Preferences → Spatial effects to switch back or bypass it.",
            "Apply", async () =>
            {
                try
                {
                    var file = await Task.Run(() => packages.ImportImpulse(entry, path));
                    if (!closing) SelectImpulse(file);
                }
                catch (Exception) { Toast("Couldn’t import this WAV. Choose a stereo impulse up to four seconds long."); }
            });
    }

    private async void RemoveCider(Entry entry)
    {
        try
        {
            await Task.Run(() => packages.Remove(entry));
            if (closing) return;
            ciderStatus = "";
            OpenCider();
        }
        catch (Exception) { Toast("Couldn’t remove that plugin."); }
    }
}
