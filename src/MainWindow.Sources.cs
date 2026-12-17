// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Platform.Storage;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private CancellationTokenSource? sourceCts;
    private DownloadSources? sources;
    private string sourceError = "";
    private event Action? sourcesChanged;

    private string? SourceFor(JsonObject song) => sources?.Resolve(song);

    // XDG lets a disabled Music directory point to the home directory.
    // Never use the whole home tree, an ancestor of it or / as the default.
    private static bool SafeFolder(string path)
    {
        if (!Path.IsPathFullyQualified(path)) return false;
        var candidate = Path.TrimEndingDirectorySeparator(Path.GetFullPath(path));
        if (candidate == Path.GetPathRoot(candidate)) return false;
        var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        if (!Path.IsPathFullyQualified(home)) return false;
        home = Path.TrimEndingDirectorySeparator(home);
        return home != candidate && !home.StartsWith(candidate + Path.DirectorySeparatorChar, StringComparison.Ordinal);
    }

    private string ConfiguredFolder()
    {
        if (prefs.ContainsKey("folder")) return TextOf(prefs, "folder");
        if (!Uri.TryCreate(musicFolder, UriKind.Absolute, out var music) || !music.IsFile || music.Host.Length != 0)
            return "";
        return SafeFolder(music.LocalPath) && Directory.Exists(music.LocalPath) ? music.LocalPath : "";
    }

    private void ReloadSources() => ReadSources(ConfiguredFolder(), TextOf(prefs, "manifest"), false);

    private async void ReadSources(string folder, string manifest, bool save)
    {
        sourceCts?.Cancel();
        using var job = new CancellationTokenSource();
        sourceCts = job;
        sources = null;
        sourceError = "";
        sourcesChanged?.Invoke();
        try
        {
            if (folder.Length != 0 && !SafeFolder(folder))
                throw new InvalidDataException("Choose a music folder instead of your home directory or a system root.");
            var next = await DownloadSources.Load(folder, manifest, job.Token);
            if (closing || job.IsCancellationRequested) return;
            sources = next;
            if (save)
            {
                prefs["folder"] = folder;
                prefs["manifest"] = manifest;
                SaveSettings();
            }
        }
        catch (OperationCanceledException) when (job.IsCancellationRequested) { }
        catch (Exception e)
        {
            if (!job.IsCancellationRequested)
                sourceError = e is InvalidDataException ? e.Message : "Couldn’t read these sources. Check your files and permissions.";
        }
        finally
        {
            if (sourceCts == job)
            {
                sourceCts = null;
                if (!closing) sourcesChanged?.Invoke();
            }
        }
    }

    private void ManageSources()
    {
        string folder = ConfiguredFolder(), manifest = TextOf(prefs, "manifest");
        var folderName = Txt("", 13, "#cbc2d6");
        var fileName = Txt("", 13, "#cbc2d6");
        var status = PageNote("", size: 13);
        var refresh = Btn("Save and refresh", () => ReadSources(folder, manifest, true), "reload", true);
        var progress = new ProgressBar { Height = 5, Foreground = Ink(Accent) };

        void Show()
        {
            folderName.Text = folder == "" ? "No folder selected" : folder;
            fileName.Text = manifest == "" ? "No JSON file selected" : manifest;
            ToolTip.SetTip(folderName, folder == "" ? null : folder);
            ToolTip.SetTip(fileName, manifest == "" ? null : manifest);
            var busy = sourceCts != null;
            var dirty = folder != ConfiguredFolder() || manifest != TextOf(prefs, "manifest");
            var count = sources?.Count ?? 0;
            progress.IsVisible = progress.IsIndeterminate = busy;
            refresh.IsEnabled = !busy;
            status.Text = busy ? "Checking your sources…" : sourceError != "" ? sourceError :
                dirty ? "Save and refresh to apply your changes." :
                count == 0 ? "No matching sources yet." :
                count == 1 ? "1 source ready" : $"{count:N0} sources ready";
            status.Foreground = ContentInk(sourceError != "" ? "#ffb3b9" : !busy && !dirty && count > 0 ? "#92e6bf" : "#c4b7ce");
        }

        async void Browse(bool directory)
        {
            try
            {
                using IStorageItem? item = directory
                    ? (await StorageProvider.OpenFolderPickerAsync(new FolderPickerOpenOptions
                    { Title = "Choose a folder of audio files", AllowMultiple = false })).FirstOrDefault()
                    : (await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
                    {
                        Title = "Choose a JSON file of audio links",
                        AllowMultiple = false,
                        FileTypeFilter = [new FilePickerFileType("JSON") { Patterns = ["*.json"] }]
                    })).FirstOrDefault();
                if (closing || item == null) return;
                if (item.TryGetLocalPath() is not { } path)
                {
                    Toast("Choose a local file or folder.");
                    return;
                }
                if (directory) folder = path;
                else manifest = path;
                Show();
            }
            catch (Exception) { Toast("Couldn’t open the file picker. Check your desktop portal."); }
        }

        Border Choice(bool directory, string title, TextBlock label, string help)
        {
            var browse = Btn("Choose", () => Browse(directory), "open");
            AutomationProperties.SetName(browse, "Choose " + title.ToLowerInvariant());
            var clear = Btn("", () =>
            {
                if (directory) folder = "";
                else manifest = "";
                Show();
            }, "close", hint: "Remove " + title.ToLowerInvariant());
            var row = Line("*,Auto,Auto", Col(4, Txt(title, 16, bold: true), label), browse, clear);
            return Card(Col(10, row, PageNote(help, size: 13)), "#19151f", 15);
        }

        var content = Col(12,
            Line("*,Auto", Txt("Download sources", 23, bold: true), Btn("", CloseDialog, "close", hint: "Close")),
            PageNote("Click the arrow beside a song to save a matching copy as FLAC. Use unprotected audio you own or have permission to download."),
            Choice(true, "Music folder", folderName,
                "Name files Artist - Title.flac or 123456.flac using the Apple Music song ID. Album folders can use Artist/Album/01 - Title.wav."),
            Choice(false, "Audio links", fileName,
                "Map song IDs to direct HTTPS audio links in a JSON file. Links take priority over local matches. Apple Music page links won’t work."),
            page == "Preferences" ? new Border() : OptionRow("preferLossless", "Prefer lossless copies during playback", false),
            progress, status, Line("*,Auto,Auto", new Border(), Btn("Close", CloseDialog), refresh));
        content.AttachedToVisualTree += (_, _) => { sourcesChanged += Show; Show(); };
        content.DetachedFromVisualTree += (_, _) => sourcesChanged -= Show;
        Dialog(new ScrollViewer { Content = content }, 580);
    }
}
