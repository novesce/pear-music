// SPDX-License-Identifier: GPL-3.0-only
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Platform.Storage;
using Avalonia.Threading;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private static LyricStore LyricStorage() => new(Path.Combine(Environment.GetFolderPath(
        Environment.SpecialFolder.LocalApplicationData), "pear-music", "lyrics"));

    private string LyricTarget() => LyricStore.Key(current, direct ? lossless?.Source : null);

    private void LyricClock(Control pane, Button toggle, Action refresh)
    {
        var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(100) };
        bool? previous = null;
        void Tick()
        {
            if (closing || !pane.IsLoaded) return;
            if (previous != playing)
            {
                previous = playing;
                string action = playing ? "Pause" : "Play";
                toggle.Content = Icon(playing ? "pause" : "play");
                AutomationProperties.SetName(toggle, action);
                ToolTip.SetTip(toggle, action);
            }
            refresh();
        }
        timer.Tick += (_, _) => Tick();
        pane.Loaded += (_, _) => { timer.Start(); Tick(); };
        pane.Unloaded += (_, _) => timer.Stop();
    }

    private void OpenImmersiveLyrics()
    {
        string key = LyricTarget();
        if (key == "") { OpenListening(); return; }
        var toggle = Btn("", Toggle, "play", hint: "Play");
        var clock = Txt("", 14, Accent, true);
        clock.TextAlignment = TextAlignment.Center;
        var progress = new ProgressBar { Height = 4, Foreground = Ink(Accent), Background = OverlayInk(0x38) };
        AutomationProperties.SetName(progress, "Song progress");
        var translations = StyledToggle("Show companion lines", true);
        var options = Line("*,Auto", Txt("Companion lines", 14), translations);
        options.IsVisible = false;
        var cover = Cover(TextOf(current, "artwork"), 206);
        cover.HorizontalAlignment = HorizontalAlignment.Left;
        var controls = Line("*,Auto,Auto,Auto,*", new Border(),
            Btn("", () => Advance(true), "previous", hint: "Previous track or restart song"),
            toggle, Btn("", () => Advance(), "next", hint: "Next track"), new Border());
        var album = Col(10, cover, Txt(TextOf(current, "title"), 22, bold: true),
            Txt(TextOf(current, "artist"), 16, "#c4bfcc"), progress, clock, controls, options);
        album.VerticalAlignment = VerticalAlignment.Center;
        var lyrics = new Grid { RowDefinitions = new("*,*,2.25*,*,*"), ClipToBounds = true };
        var display = Card(lyrics, padding: 12);
        if (colors == ThemeColors.Default) display.Background = PageGradient("#302b38", "#211e27");
        var stage = Line("220,*", album, display);
        stage.ColumnSpacing = 30;
        display.VerticalAlignment = VerticalAlignment.Stretch;
        stage.Height = Math.Clamp(Bounds.Height / scale - 175, 470, 605);
        stage.Margin = new(0, 16, 0, 0);
        var pane = Rows("Auto,*", Line("Auto,*,Auto,Auto",
            Btn("Lyrics", OpenListening, "left"), Caption("Now playing", Accent),
            Btn("Edit & sync", OpenLyricEditor, "history"), Btn("", CloseDialog, "close", hint: "Close")), stage);
        LyricLine[] lines = [];
        int shown = int.MinValue;
        void Render(int active)
        {
            shown = active;
            lyrics.Children.Clear();
            for (int row = 0; row < 5; row++)
            {
                int i = active + row - 2;
                if (i < 0 || i >= lines.Length) continue;
                var line = lines[i];
                bool selected = i == active;
                string[] parts = line.Text.Split(LyricLine.Separator);
                string words = parts[0] == "" ? "♪" : parts[0];
                var lead = Txt(words, selected ? 30 : 20,
                    selected ? Accent : Math.Abs(i - active) == 1 ? "#e1dce8" : "#a9a2b5", selected);
                lead.TextWrapping = TextWrapping.Wrap;
                lead.MaxLines = selected ? 3 : 2;
                var content = Col(5, lead);
                string label = words;
                if (selected && translations.IsChecked == true && parts.Length > 1)
                {
                    string companions = string.Join("  ·  ", parts.Skip(1));
                    var companion = Txt(companions, 17, "#e1dce8");
                    companion.TextWrapping = TextWrapping.Wrap;
                    companion.MaxLines = 2;
                    content.Children.Add(companion);
                    label += " · " + companions;
                }
                var cue = Btn("", () =>
                {
                    double at = line.Milliseconds / 1000d;
                    if (key == LyricTarget() && duration > 0 && at <= duration) Seek(at);
                    else Toast("Wait until this song is ready to seek.");
                }, hint: $"Seek to {TimeText(line.Milliseconds / 1000d)} · {label}");
                cue.Height = double.NaN;
                cue.Padding = new(12, 6);
                cue.HorizontalAlignment = cue.HorizontalContentAlignment = HorizontalAlignment.Stretch;
                cue.Content = content;
                if (selected) cue.Background = OverlayInk(0x0f);
                Grid.SetRow(cue, row);
                lyrics.Children.Add(cue);
            }
        }
        translations.IsCheckedChanged += (_, _) => shown = int.MinValue;
        pane.Loaded += async (_, _) =>
        {
            try { lines = await Task.Run(() => LyricStorage().Load(key)); }
            catch (Exception) { Toast("Couldn’t load the saved lyrics."); }
            if (closing || !pane.IsLoaded || key != LyricTarget()) return;
            if (lines.Length == 0) { OpenListening(); return; }
            options.IsVisible = lines.Any(l => l.Text.Contains(LyricLine.Separator, StringComparison.Ordinal));
        };
        LyricClock(pane, toggle, () =>
        {
            if (key != LyricTarget()) { OpenImmersiveLyrics(); return; }
            progress.Maximum = Math.Max(1, duration);
            progress.Value = position;
            clock.Text = TimeText(position) + "   /   " + TimeText(duration);
            if (lines.Length == 0) return;
            int active = LyricLine.Current(lines, position);
            if (shown != active) Render(active);
        });
        Dialog(pane, 914);
    }

    // Keep a single unsaved edit in memory so closing the overlay with Esc
    // or a click outside the card doesn't immediately lose work.
    private (string Key, string Saved, string Draft)? lastLyricDraft;

    private void OpenLyricEditor()
    {
        string key = LyricTarget();
        if (key == "") { OpenListening(); return; }
        var store = LyricStorage();
        string fingerprint = LyricStore.Fingerprint(key);
        string original = "";
        bool ready = false, busy = false;
        var title = Txt(TextOf(current, "title"), 20, bold: true);
        var clock = Txt("", 17, Accent, true);
        var status = PageNote("Loading saved lyrics…", size: 13);
        AutomationProperties.SetLiveSetting(status, AutomationLiveSetting.Polite);
        var editor = Input("Paste lyrics or open a text file. Give each line its own row.");
        editor.AcceptsReturn = true;
        editor.TextWrapping = TextWrapping.Wrap;
        editor.FontSize = 17;
        editor.VerticalContentAlignment = VerticalAlignment.Top;
        editor.Height = Math.Clamp(Bounds.Height / scale - 378, 210, 360);
        editor.IsEnabled = false;
        ScrollViewer.SetVerticalScrollBarVisibility(editor, Avalonia.Controls.Primitives.ScrollBarVisibility.Auto);
        AutomationProperties.SetName(editor, "Timed lyrics, one line per cue");
        var toggle = Btn("", Toggle, "play", hint: "Play");
        var stamp = Btn("Set time  ·  F8", Tap, "check", primary: true, hint: "Set this line to the current song time and advance to the next line (F8)");
        var rewind = Btn("−3 s", () => Seek(position - 3), hint: "Go back three seconds");
        var offset = Input("ms");
        offset.Text = "0";
        offset.Width = 86;
        AutomationProperties.SetName(offset, "Shift all cues in milliseconds. Positive values delay the lyrics.");
        Grid fields = null!, row = null!, pane = null!, actions = null!;
        var open = Btn("Open text", Import, "open");
        var export = Btn("Export LRC", () => Save(true), "download");
        var save = Btn("Save lyrics", () => Save(false), "check", true);
        var reset = Btn("Revert", () =>
        {
            if (lastLyricDraft?.Key == fingerprint) lastLyricDraft = null;
            SetDraft(original);
            status.Text = "Restored the saved copy.";
        });
        fields = Line("Auto,Auto,*,Auto,Auto", open, reset, new Border(), export, save);
        row = Line("Auto,Auto,Auto,*,Auto,Auto", toggle, rewind, stamp,
            Txt("Shift all by (ms)", 13), offset, Btn("Apply", Shift));
        var community = new Border { IsVisible = false };
        Grid editing = null!;
        (string Before, string After)? change = null;
        var undo = Btn("Undo", () =>
        {
            if (change is not { } recent || recent.After != editor.Text) return;
            change = null;
            SetDraft(recent.Before);
            status.Text = "Restored the previous draft.";
        }, "history", hint: "Undo the last timing estimate or community edit");
        undo.IsEnabled = false;
        editor.TextChanged += (_, _) => undo.IsEnabled = change is { } recent && recent.After == editor.Text;
        void Replace(string text, string message)
        {
            change = (editor.Text ?? "", text);
            SetDraft(text);
            status.Text = message;
        }
        void Estimate()
        {
            if (!ready || busy) return;
            try
            {
                Replace(LyricDraft.FillTimes(editor.Text ?? "", key == LyricTarget() ? duration : 0),
                    "Estimated missing times. Use F8 to refine them before saving.");
            }
            catch (InvalidDataException e) { status.Text = e.Message; }
        }
        void ShowCommunity()
        {
            if (!ready || busy) return;
            void Back()
            {
                community.IsVisible = false;
                community.Child = null;
                editing.IsVisible = true;
                editor.Focus();
            }
            community.Child = CommunityPane(key, title.Text ?? "", editor.Text ?? "", original, Back,
                text => { Back(); Replace(text, "Updated the draft. Review it before choosing Save lyrics."); });
            editing.IsVisible = false;
            community.IsVisible = true;
        }
        actions = Line("*,Auto,Auto,Auto", Caption("Lyric editor", Accent), undo,
            Btn("Fill times", Estimate, "timer", hint: "Space untimed lines evenly between timed cues or song boundaries"),
            Btn("Community lyrics", ShowCommunity, "user"));
        actions.IsEnabled = false;
        var heading = Col(7, Line("Auto,*,Auto,Auto", Btn("Lyrics", OpenListening, "left"),
            title, clock, Btn("", CloseDialog, "close", hint: "Close editor")),
            actions,
            PageNote("Start on the first line and tap F8 as each line begins. Add a translation or pronunciation after “ | ”. Positive shifts delay all cues."),
            row);
        heading.Margin = new(0, 0, 0, 10);
        var footer = Col(9, status, fields);
        footer.Margin = new(0, 10, 0, 0);
        editing = Rows("Auto,*,Auto", heading, editor, footer);
        pane = new Grid { Children = { editing, community } };
        row.IsEnabled = fields.IsEnabled = false;
        void SetDraft(string text, int caret = 0)
        {
            editor.Text = text;
            editor.Focus();
            editor.SelectionStart = editor.SelectionEnd = editor.CaretIndex = caret;
        }
        void SetBusy(bool value)
        {
            busy = value;
            actions.IsEnabled = fields.IsEnabled = row.IsEnabled = editor.IsEnabled = ready && !busy;
        }
        void Tap()
        {
            if (busy || !ready || key != LyricTarget() || loading) return;
            try
            {
                var result = LyricDraft.Tap(editor.Text ?? "", editor.CaretIndex, position);
                SetDraft(result.Text, result.Caret);
                status.Text = result.Caret == result.Text.Length ? "Last cue set. Save or export when ready." :
                    "Time set. Tap F8 again for the next line.";
            }
            catch (InvalidDataException e) { status.Text = e.Message; }
        }
        void Shift()
        {
            if (!int.TryParse(offset.Text, out int shift))
            { status.Text = "Enter a whole number of milliseconds, such as 100 or −100."; return; }
            try
            {
                var lrc = LyricDraft.Encode(editor.Text ?? "", shift);
                SetDraft(LyricDraft.FromLines(LyricLine.Parse(System.Text.Encoding.UTF8.GetString(lrc))));
                offset.Text = "0";
                status.Text = $"Shifted the draft by {shift} ms. Save to apply it to this song.";
            }
            catch (InvalidDataException e) { status.Text = e.Message; }
        }
        async void Import()
        {
            if (!ready || busy) return;
            SetBusy(true);
            try
            {
                var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
                {
                    Title = "Replace draft with plain lyrics",
                    FileTypeFilter = [new FilePickerFileType("UTF-8 text") { Patterns = ["*.txt", "*.TXT"] }]
                });
                if (files.Count == 0) return;
                using var file = files[0];
                await using var input = await file.OpenReadAsync();
                var text = await Task.Run(() => LyricDraft.ReadPlain(input));
                if (closing || !pane.IsLoaded) return;
                SetBusy(false);
                SetDraft(text);
                status.Text = "Text loaded. Use F8 or enter times like [00:12.340] at the start of each line.";
            }
            catch (InvalidDataException e) { status.Text = e.Message; }
            catch (Exception) { status.Text = "Couldn’t read that text file."; }
            finally { SetBusy(false); }
        }
        async void Save(bool toFile)
        {
            if (!ready || busy) return;
            SetBusy(true);
            try
            {
                var lrc = LyricDraft.Encode(editor.Text ?? "");
                if (toFile)
                {
                    using var file = await StorageProvider.SaveFilePickerAsync(new FilePickerSaveOptions
                    {
                        Title = "Export timed lyrics", SuggestedFileName = "lyrics.lrc",
                        DefaultExtension = "lrc", ShowOverwritePrompt = true,
                        FileTypeChoices = [new FilePickerFileType("Timed lyrics") { Patterns = ["*.lrc"] }]
                    });
                    if (closing || file == null || !pane.IsLoaded) return;
                    await using (var output = await file.OpenWriteAsync())
                    {
                        if (output.CanSeek) output.SetLength(0);
                        await output.WriteAsync(lrc);
                    }
                    status.Text = "LRC exported. Use Save lyrics to update Pear’s copy.";
                    return;
                }
                await Task.Run(() =>
                {
                    using var input = new MemoryStream(lrc);
                    store.Import(key, input, replace: original != "");
                });
                original = editor.Text ?? "";
                if (lastLyricDraft?.Key == fingerprint) lastLyricDraft = null;
                if (closing || !pane.IsLoaded) return;
                Toast("Lyrics saved for " + title.Text + ".");
                if (key == LyricTarget()) OpenListening();
                else status.Text = "Saved to the original song.";
            }
            catch (InvalidDataException e) { status.Text = e.Message; }
            catch (Exception) { status.Text = "Couldn’t save lyrics. Check your destination and try again."; }
            finally { SetBusy(false); }
        }
        bool tapping = false;
        pane.AddHandler(KeyUpEvent, (_, e) =>
        {
            if (e.Key == Key.F8) tapping = false;
        }, RoutingStrategies.Tunnel);
        pane.AddHandler(KeyDownEvent, (_, e) =>
        {
            if (community.IsVisible) return;
            if (e.Key == Key.F8 && e.KeyModifiers == KeyModifiers.None)
            {
                e.Handled = true;
                if (!tapping) Tap();
                tapping = true;
            }
            else if (e.Key == Key.S && e.KeyModifiers == KeyModifiers.Control) { e.Handled = true; Save(false); }
        }, RoutingStrategies.Tunnel);
        pane.Loaded += async (_, _) =>
        {
            try
            {
                original = await Task.Run(() => LyricDraft.FromLines(store.Load(key)));
                if (closing || !pane.IsLoaded) return;
                ready = true;
                SetBusy(false);
                if (lastLyricDraft is { } draft && draft.Key == fingerprint && draft.Saved == original)
                {
                    SetDraft(draft.Draft);
                    status.Text = "Restored your unsaved draft. Revert returns to the saved lyrics.";
                }
                else
                {
                    SetDraft(original);
                    status.Text = "Save with Ctrl+S. Only the last unsaved draft stays in memory until you quit.";
                }
            }
            catch (Exception) { status.Text = "Couldn’t access the saved lyrics. Close and try again."; }
        };
        pane.Unloaded += (_, _) =>
        {
            if (!ready) return;
            if (editor.Text != original) lastLyricDraft = (fingerprint, original, editor.Text ?? "");
            else if (lastLyricDraft?.Key == fingerprint) lastLyricDraft = null;
        };
        LyricClock(pane, toggle, () =>
        {
            bool same = key == LyricTarget();
            toggle.IsEnabled = stamp.IsEnabled = rewind.IsEnabled = same && !loading;
            clock.Text = same ? LyricDraft.Clock((int)Math.Round(position * 1000)) : "Track changed";
        });
        Dialog(pane, 760);
    }
}
