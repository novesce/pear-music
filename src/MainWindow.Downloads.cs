// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Controls.Templates;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Platform.Storage;
using Avalonia.Styling;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private readonly List<JsonObject> downloads = [];
    private readonly Dictionary<string, JsonObject> savedTracks = [];
    private readonly string musicFolder = MusicFolder();
    private string downloadsFolder = "", downloadStage = "", downloadId = "", downloadMessage = "";
    private bool downloading, cancellingDownload, downloadError;
    private double downloadProgress = -1;
    private event Action? transferChanged, downloadsChanged, playbackChanged;
    private (bool Playing, string Url) pagePlayback;

    private static string MusicFolder()
    {
        var directory = Environment.GetFolderPath(Environment.SpecialFolder.MyMusic,
            Environment.SpecialFolderOption.DoNotVerify);
        if (!Path.IsPathFullyQualified(directory))
            directory = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "Music");
        return new Uri(directory).AbsoluteUri;
    }

    private TextBlock PageNote(string text, string color = "#bcb8c2", double size = 14)
    {
        var note = Txt(text, size, color);
        note.TextWrapping = TextWrapping.Wrap;
        note.TextTrimming = TextTrimming.None;
        return note;
    }

    private static LinearGradientBrush PageGradient(string from, string to) => new()
    {
        StartPoint = new RelativePoint(0, 0, RelativeUnit.Relative),
        EndPoint = new RelativePoint(1, 0.7, RelativeUnit.Relative),
        GradientStops = [new GradientStop(Color.Parse(from), 0), new GradientStop(Color.Parse(to), 1)]
    };

    private async Task<string?> PickAudio()
    {
        try
        {
            var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
            {
                Title = "Choose a file to save as FLAC",
                AllowMultiple = false,
                FileTypeFilter = [new FilePickerFileType("Audio files")
                {
                    Patterns = ["*.flac", "*.wav", "*.aif", "*.aiff", "*.m4a", "*.alac", "*.mp3", "*.aac", "*.ogg", "*.oga", "*.opus"]
                }, FilePickerFileTypes.All]
            });
            if (files.Count == 0) return null;
            using var file = files[0];
            if (file.TryGetLocalPath() is { } path) return new Uri(path).AbsoluteUri;
            Toast("Choose a file on this computer.");
        }
        catch (Exception) { Toast("Couldn’t open the file picker. Check your desktop portal."); }
        return null;
    }

    private async void OpenDownloads()
    {
        try
        {
            if (Uri.TryCreate(downloadsFolder, UriKind.Absolute, out var folder) && folder.IsFile &&
                await StorageProvider.TryGetFolderFromPathAsync(folder) is { } item)
            {
                using (item)
                    if (await Launcher.LaunchFileAsync(item)) return;
            }
        }
        catch (Exception) { }
        RefreshDownloads();
        Toast("Couldn’t open the downloads folder. Try again.");
    }

    private void RefreshDownloads() => Send("downloads", new { music = musicFolder });
    private void UpdatePagePlayback()
    {
        var state = (playing, TextOf(localInfo, "url"));
        if (pagePlayback == state) return;
        pagePlayback = state;
        playbackChanged?.Invoke();
    }

    private void PlayDownload(int index, bool automatic = false, bool overlapOnly = false)
    {
        if (index < 0 || index >= downloads.Count) return;
        var song = downloads[index];
        if (offline && TextOf(localInfo, "url") == TextOf(song, "url")) { Toggle(); return; }
        var info = song.DeepClone().AsObject();
        info["kind"] = "download";
        info["artist"] = "Downloads";
        // An early cue must never truncate an excluded song. Natural EOF
        // will call Advance again if this overlap is declined.
        if (overlapOnly)
        {
            SwitchOutput(_ => { CrossLocal(info, true); return Task.CompletedTask; });
            return;
        }
        PlayLocal(info, automatic);
    }

    private string DownloadGlyph(JsonObject song)
    {
        var id = TextOf(song, "id");
        if (id.Length > 0 && downloading && downloadId == id) return "timer";
        return savedTracks.ContainsKey(id) ? "check" : "download";
    }

    private void RequestTrackDownload(JsonObject song)
    {
        var id = TextOf(song, "id");
        if (id.Length == 0 || TextOf(song, "kind") == "music-video") { Toast("Choose a song with a catalog match."); return; }
        if (downloading && id != downloadId && !savedTracks.ContainsKey(id))
        {
            Toast("A file is already being saved. Check Downloads for progress.");
            return;
        }
        if (!downloading && !savedTracks.ContainsKey(id))
        {
            var source = TextOf(current, "id") == id && lossless != null ? lossless.Source : SourceFor(song);
            if (string.IsNullOrEmpty(source))
            {
                if (sourceCts != null) Toast("Still checking your music sources. Try again in a moment.");
                else Toast("No downloadable copy found. Set up sources in Downloads.");
                return;
            }
            StartDownload(source, song);
            Toast($"Saving “{TextOf(song, "title")}” as FLAC…");
            return;
        }

        var status = Txt("", 11, Accent, true);
        status.LetterSpacing = 1.4;
        var details = Col(3, status, DisplayText(TextOf(song, "title"), 23), Txt(TextOf(song, "artist"), 14, "#bcb8c2"));
        var header = Line("Auto,*,Auto", Cover(TextOf(song, "artwork"), 68), details, Btn("", CloseDialog, "close", hint: "Close"));
        var percent = Txt("", 14, Accent, true);
        var progress = new ProgressBar { Height = 4, Maximum = 1, Foreground = Ink(Accent) };
        var cancel = Btn("Cancel", CancelDownload, "close");
        var busy = Line("*,Auto,Auto", progress, percent, cancel);
        var message = PageNote("");
        var actions = new ContentControl { HorizontalContentAlignment = HorizontalAlignment.Stretch };
        var dialog = Col(18, header, busy, message, actions);
        void Update()
        {
            var saved = savedTracks.GetValueOrDefault(id);
            busy.IsVisible = downloading && id == downloadId;
            status.Text = saved != null ? "SAVED OFFLINE" : busy.IsVisible ? downloadStage.ToUpperInvariant() : "DOWNLOADS";
            status.Foreground = ContentInk(saved == null ? Accent : "#92e6bf");
            actions.IsVisible = saved != null;
            message.IsVisible = saved == null && !busy.IsVisible;
            if (saved == null)
            {
                message.Text = downloadMessage.Length > 0 ? downloadMessage : "The saved file can’t be found.";
                progress.IsIndeterminate = busy.IsVisible && downloadProgress < 0;
                progress.Value = Math.Max(downloadProgress, 0);
                percent.Text = downloadProgress >= 0 ? $"{downloadProgress:P0}" : "";
                cancel.IsEnabled = !cancellingDownload;
                return;
            }
            bool pause = playing && offline && TextOf(localInfo, "url") == TextOf(saved, "url");
            actions.Content = Line("Auto,*,Auto", Btn("Open folder", OpenDownloads, "open"), new Border(),
                Btn(pause ? "Pause" : "Play offline", () => { CloseDialog(); PlayDownload(downloads.IndexOf(saved)); },
                    pause ? "pause" : "play", true));
        }
        dialog.AttachedToVisualTree += (_, _) => { downloadsChanged += Update; transferChanged += Update; playbackChanged += Update; Update(); };
        dialog.DetachedFromVisualTree += (_, _) => { downloadsChanged -= Update; transferChanged -= Update; playbackChanged -= Update; };
        Dialog(dialog, 540);
        RefreshDownloads();
    }

    private void SaveStream()
    {
        if (downloading) { Navigate("Downloads"); return; }
        if (!direct || lossless == null) return;
        StartDownload(lossless.Source);
        Toast("Saving this stream as FLAC…");
    }

    private void StartDownload(string source, JsonObject? song = null)
    {
        if (downloading) return;
        downloadId = TextOf(song, "id");
        var name = song == null ? "" : DownloadName.Render(TextOf(prefs, "downloadTemplate"), song);
        downloading = true;
        cancellingDownload = downloadError = false;
        downloadMessage = "";
        downloadStage = "Preparing";
        downloadProgress = -1;
        transferChanged?.Invoke();
        UpdateDownloadButtons();
        var reuse = lossless?.Source == source ? lossless : null;
        Send("download", new { source = reuse == null ? source : "", music = musicFolder, trackId = downloadId, trackName = name }, reuse);
    }

    private void CancelDownload()
    {
        if (!downloading || cancellingDownload) return;
        cancellingDownload = true;
        downloadStage = "Cancelling…";
        downloadProgress = -1;
        transferChanged?.Invoke();
        Send("cancelDownload");
    }

    private Control DownloadForm(Action submitted)
    {
        var link = Input("Paste a direct HTTPS audio link");
        link.MaxLength = 16384;
        AutomationProperties.SetName(link, "Direct HTTPS audio link");
        var note = PageNote("", size: 13);
        var progress = new ProgressBar { Maximum = 1, Height = 4, Foreground = Ink(Accent) };
        var header = DisplayText("", 26);
        var percent = Txt("", 14, Accent, true);
        void Save(string source, bool picked = false)
        {
            if (downloading || source.Length == 0) return;
            if (!picked && !source.StartsWith("https://", StringComparison.OrdinalIgnoreCase))
            {
                note.Text = "Paste a direct HTTPS link or choose a local audio file.";
                note.Foreground = ContentInk("#ffb3b9");
                return;
            }
            link.Clear();
            submitted();
            StartDownload(source);
        }

        void Submit() => Save(link.Text?.Trim() ?? "");
        var save = Btn("Save FLAC", Submit, primary: true);
        var stream = Btn("Stream", () =>
        {
            var url = link.Text?.Trim() ?? "";
            if (!url.StartsWith("https://", StringComparison.OrdinalIgnoreCase))
            {
                Toast("Use a direct HTTPS audio link.");
                return;
            }
            link.Clear();
            downloadMessage = "";
            transferChanged?.Invoke();
            StreamLink(url);
        }, "play", hint: "Stream FLAC, ALAC or PCM WAV");
        save.IsEnabled = stream.IsEnabled = false;
        link.TextChanged += (_, _) => save.IsEnabled = stream.IsEnabled = !string.IsNullOrWhiteSpace(link.Text);
        link.KeyDown += (_, e) =>
        {
            if (e.Key == Key.Enter) { e.Handled = true; Submit(); }
            else if (e.Key == Key.Escape && !string.IsNullOrEmpty(link.Text)) { e.Handled = true; link.Clear(); }
        };
        var choose = Btn("Choose file", async () =>
        {
            var url = await PickAudio();
            if (url != null) Save(url, true);
        }, "open");
        var cancel = Btn("Cancel", CancelDownload, "close");
        var source = Line("*,Auto,Auto", link, stream, save);
        var sourceButton = new Grid { Children = { choose, cancel } };
        var top = Line("Auto,*,Auto,Auto", Icon("download", 21, Accent), header, percent, sourceButton);
        var form = Card(Col(12, top, source, progress, note), padding: 20);
        form.CornerRadius = new CornerRadius(4);
        if (colors == ThemeColors.Default) form.Background = PageGradient("#12ffffff", "#0affffff");
        form.BorderBrush = OverlayInk(0x19);
        form.BorderThickness = new Thickness(1);
        void Update()
        {
            header.Text = downloading ? downloadStage : "add music";
            percent.Text = downloading && downloadProgress >= 0 ? $"{downloadProgress:P0}" : "";
            choose.IsVisible = source.IsVisible = !downloading;
            progress.IsVisible = cancel.IsVisible = downloading;
            cancel.IsEnabled = !cancellingDownload;
            progress.IsIndeterminate = downloading && downloadProgress < 0;
            progress.Value = Math.Max(0, downloadProgress);
            note.Text = downloadMessage.Length > 0 ? downloadMessage :
                "Stream FLAC, ALAC or WAV. Use Sources to match songs with files you can save.";
            note.Foreground = ContentInk(downloadMessage.Length == 0 ? "#c2bec7" : downloadError ? "#ffb3b9" : "#92e6bf");
        }
        form.AttachedToVisualTree += (_, _) => { transferChanged += Update; Update(); };
        form.DetachedFromVisualTree += (_, _) => transferChanged -= Update;
        return form;
    }

    private Control DownloadRow(JsonObject track)
    {
        var size = Num(track, "bytes");
        var sizeLabel = Txt(size < 1048576 ? $"{Math.Ceiling(size / 1024)} KB" : $"{size / 1048576:F1} MB", 13, "#bcb8c2");
        sizeLabel.HorizontalAlignment = HorizontalAlignment.Right;
        var title = Txt(TextOf(track, "title"), 16);
        var format = Txt("FLAC", 11, "#bcb8c2", true);
        format.LetterSpacing = 1.5;
        var mark = new Border { CornerRadius = new CornerRadius(17), Width = 34, Height = 34, BorderThickness = new Thickness(1.5) };
        var button = Btn("", () => PlayDownload(downloads.IndexOf(track)));
        button.Width = double.NaN;
        button.Height = Flag(prefs, "compact") ? 48 : 59;
        button.CornerRadius = new CornerRadius(3);
        button.Padding = new Thickness(10, 4);
        button.HorizontalAlignment = button.HorizontalContentAlignment = HorizontalAlignment.Stretch;
        button.Content = Line("Auto,*,Auto,88", mark, title, format, sizeLabel);
        void Update()
        {
            var current = offline && TextOf(track, "url") == TextOf(localInfo, "url");
            var pause = current && playing;
            button.Background = current ? OverlayInk(0x11) : Brushes.Transparent;
            mark.BorderBrush = Ink(current ? Accent : "#aaa7b0");
            mark.Child = Icon(pause ? "pause" : "play", 15, current ? Accent : "#f5f2f6");
            mark.Child.HorizontalAlignment = HorizontalAlignment.Center;
            title.Foreground = ContentInk(current ? Accent : "#f6f3fa");
            AutomationProperties.SetName(button, (pause ? "Pause " : "Play ") + title.Text);
        }
        button.AttachedToVisualTree += (_, _) => { playbackChanged += Update; Update(); };
        button.DetachedFromVisualTree += (_, _) => playbackChanged -= Update;
        return button;
    }

    private Control DownloadsPage()
    {
        var heading = Line("*,Auto,Auto,Auto", DisplayText("downloads", 44),
            Btn("", RefreshDownloads, "reload", hint: "Refresh downloads"), Btn("Sources", ManageSources, "link"),
            Btn("Open folder", OpenDownloads, "open"));
        var filter = Input("Filter downloads");
        filter.Width = 254;
        var count = Txt("", 16, Accent);
        var tracks = new ListBox
        {
            Background = Brushes.Transparent,
            BorderThickness = new Thickness(0),
            Padding = new Thickness(0),
            ItemTemplate = new FuncDataTemplate<JsonObject>((track, _) => track == null ? new Border() : DownloadRow(track)),
            Styles = { new Style(x => x.OfType<ListBoxItem>()) { Setters = {
                new Setter(PaddingProperty, new Thickness(0)), new Setter(MarginProperty, new Thickness(0,1)),
                new Setter(HorizontalContentAlignmentProperty, HorizontalAlignment.Stretch) } } }
        };
        var emptyTitle = DisplayText("", 23);
        var emptyText = Txt("", 14, "#bcb8c2");
        var empty = Col(9, Icon("music", 34, Accent), emptyTitle, emptyText);
        empty.HorizontalAlignment = HorizontalAlignment.Center;
        empty.VerticalAlignment = VerticalAlignment.Center;
        foreach (var child in empty.Children) child.HorizontalAlignment = HorizontalAlignment.Center;
        var panel = new Grid { RowDefinitions = new RowDefinitions("Auto,*"), RowSpacing = 5 };
        var section = Line("Auto,*,Auto", DisplayText("saved tracks", 26), count, filter);
        var head = Col(20, heading, DownloadForm(filter.Clear), Col(10, section, new Border { Height = 1, Background = OverlayInk(0x19) }));
        var content = new Grid { Children = { tracks, empty } };
        Grid.SetRow(content, 1);
        panel.Children.Add(head);
        panel.Children.Add(content);
        void Update()
        {
            string query = filter.Text?.Trim() ?? "";
            var rows = downloads.Where(t => TextOf(t, "title").Contains(query, StringComparison.OrdinalIgnoreCase)).ToList();
            tracks.ItemsSource = rows;
            count.Text = query == "" ? $"{rows.Count}" : $"{rows.Count} of {downloads.Count}";
            filter.IsVisible = downloads.Count > 0 || query.Length > 0;
            empty.IsVisible = rows.Count == 0;
            emptyTitle.Text = query == "" ? "No downloads yet" : "No matching tracks";
            emptyText.Text = query == "" ? "Saved files appear here for offline playback." : "Try another title or artist.";
        }
        filter.TextChanged += (_, _) => Update();
        filter.KeyDown += (_, e) =>
        {
            if (e.Key == Key.Escape) filter.Clear();
            else if (e.Key == Key.Enter && tracks.ItemsSource?.OfType<JsonObject>().FirstOrDefault() is { } song)
            {
                PlayDownload(downloads.IndexOf(song));
                e.Handled = true;
            }
        };
        panel.AttachedToVisualTree += (_, _) => { downloadsChanged += Update; Update(); };
        panel.DetachedFromVisualTree += (_, _) => downloadsChanged -= Update;
        return panel;
    }

    private bool PageReply(string topic, JsonObject data, string error)
    {
        switch (topic)
        {
            case "downloads":
                if (error.Length == 0)
                {
                    downloadsFolder = TextOf(data, "folder");
                    downloads.Clear();
                    savedTracks.Clear();
                    foreach (var song in data["tracks"]?.AsArray().OfType<JsonObject>() ?? [])
                    {
                        downloads.Add(song);
                        if (TextOf(song, "trackId") is { Length: > 0 } id) savedTracks[id] = song;
                    }
                    downloadsChanged?.Invoke();
                    UpdateDownloadButtons();
                }
                else { downloadMessage = error; downloadError = true; transferChanged?.Invoke(); }
                break;
            case "downloadProgress":
                if (downloading && !cancellingDownload)
                {
                    downloadStage = TextOf(data, "stage");
                    downloadProgress = Num(data, "fraction", -1);
                    transferChanged?.Invoke();
                }
                break;
            case "download":
            case "downloadCancelled":
                downloading = cancellingDownload = false;
                downloadId = "";
                downloadError = error != "" || TextOf(data, "warning") != "";
                downloadMessage = error.Length > 0 ? error : downloadError ? TextOf(data, "warning") :
                    topic == "downloadCancelled" ? "Cancelled" : $"Saved “{TextOf(data, "title")}” as FLAC";
                transferChanged?.Invoke();
                if (transferChanged == null) Toast(downloadMessage);
                UpdateDownloadButtons();
                if (error.Length == 0) RefreshDownloads();
                break;
            case "discordStatus":
                discordStatus = TextOf(data, "status", "Off");
                discordChanged?.Invoke();
                break;
            default: return false;
        }
        return true;
    }
}
