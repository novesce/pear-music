// SPDX-License-Identifier: GPL-3.0-only
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Controls.Templates;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Platform.Storage;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private Control CommunityPane(string key, string title, string draft, string saved, Action back, Action<string> apply)
    {
        var store = new CommunityStore(Path.Combine(Environment.GetFolderPath(
            Environment.SpecialFolder.LocalApplicationData), "pear-music", "lyric-versions"));
        CommunityLyrics[] versions = [];
        CommunityLyrics? imported = null, currentVersion = null;
        string? proposed = null;
        bool busy = false;
        var status = PageNote("", size: 13);
        AutomationProperties.SetLiveSetting(status, AutomationLiveSetting.Polite);
        var header = Line("Auto,*,Auto", Btn("Editor", back, "left"), Txt(title, 20, bold: true),
            Btn("", CloseDialog, "close", hint: "Close editor"));
        var selection = new ComboBox { HorizontalAlignment = HorizontalAlignment.Stretch };
        AutomationProperties.SetName(selection, "Versions for this song");
        var credit = Input("Contributor or alias (optional)");
        var language = Input("Language");
        var note = Input("Version note, e.g. corrected first verse");
        AutomationProperties.SetName(credit, "Contributor or alias");
        AutomationProperties.SetName(language, "Contribution language");
        AutomationProperties.SetName(note, "Version note");
        credit.MaxLength = 64;
        language.MaxLength = 48;
        note.MaxLength = 160;
        var kind = new ComboBox
        {
            ItemsSource = Enum.GetNames<ContributionKind>(), SelectedIndex = 0,
            HorizontalAlignment = HorizontalAlignment.Stretch
        };
        AutomationProperties.SetName(kind, "Contribution type");
        var preview = new ListBox { Background = Brushes.Transparent, BorderThickness = new Thickness(0) };
        var details = PageNote("", Accent, 13);
        var summary = PageNote("", size: 13);
        var compare = Line("42,*,*", Caption("Cue"), Caption("Your draft"), Caption("Contribution"));
        var use = Btn("Apply to draft", () => { if (proposed != null) apply(proposed); }, "check", true);
        var times = Btn("Copy times", () =>
        {
            if (currentVersion == null) return;
            try { apply(currentVersion.CopyTimes(draft)); }
            catch (InvalidDataException e) { status.Text = e.Message; }
        }, "timer", hint: "Keep the draft’s words and copy this version’s times in line order");
        var instructions = PageNote("", size: 13);
        var fields = Col(8, Line("*,*,*", kind, credit, language), note, instructions);
        var layerRows = new ListBox { Background = Brushes.Transparent, BorderThickness = new Thickness(0) };
        var draftView = new TextBox
        {
            Text = draft, IsReadOnly = true, AcceptsReturn = true, TextWrapping = TextWrapping.Wrap,
            Background = Brushes.Transparent, Foreground = ContentInk("#e1dce8"), BorderThickness = new(0)
        };
        AutomationProperties.SetName(draftView, "Timed draft for this contribution");
        LyricLine[] lead = [];
        string? error = null;
        string comparison = draft;
        try
        {
            var cues = CommunityLyrics.Cues(draft);
            lead = CommunityLyrics.Lead(cues);
            comparison = LyricDraft.FromLines(cues);
        }
        catch (InvalidDataException e) { error = e.Message; }
        var before = comparison.ReplaceLineEndings("\n").Split('\n',
            StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        var companions = Enumerable.Repeat("", lead.Length).ToArray();
        layerRows.ItemTemplate = new FuncDataTemplate<int>((i, _) =>
        {
            var field = Input("Optional companion line");
            field.MaxLength = 1024;
            field.Text = companions[i];
            AutomationProperties.SetName(field, $"Companion for line {i + 1} · {lead[i].Text}");
            field.TextChanged += (_, _) => companions[i] = field.Text ?? "";
            return Line("80,*,*", Txt(LyricDraft.Clock(lead[i].Milliseconds), 13, Accent),
                PageNote(lead[i].Text, "#e1dce8"), field);
        });
        layerRows.ItemsSource = Enumerable.Range(0, lead.Length).ToArray();

        var empty = Col(12, Txt("No versions for this song", 19, bold: true),
            PageNote("Open an LRC from someone else or create a version from your timed draft. Keep versions on this device and export a file when you want to share one."));

        Grid controls = null!, confirmation = null!, review = null!, compose = null!, body = null!;
        Button keep = null!, remove = null!, create = null!;
        keep = Btn("Keep version", () => { if (imported != null) Keep(imported); }, "plus");
        var export = Btn("Export LRC", Export, "download");
        remove = Btn("Remove", () => Confirm(true), "close");
        controls = Line("Auto,Auto,*,Auto,Auto,Auto", remove, keep, new Border(), export, times, use);
        confirmation = Line("*,Auto,Auto", PageNote("Remove this local version? Your draft and saved lyrics will stay as they are."),
            Btn("Cancel", () => Confirm(false)), Btn("Remove version", Remove, primary: true));
        var open = Btn("Open LRC", Import, "open");
        var reviewHeader = Col(8, Line("*,Auto", selection, open), details, summary, compare);
        review = Rows("Auto,*,Auto", reviewHeader, new Grid { Children = { empty, preview } },
            new Grid { Children = { controls, confirmation } });

        create = Btn("Keep version", Create, "plus", true);
        compose = Rows("Auto,*,Auto", fields, new Grid { Children = { layerRows, draftView } },
            Line("*,Auto", PageNote("Files include your credit, note and lyrics. Pear never uploads them.", size: 13), create));
        compose.IsVisible = false;
        var tabs = Line("*,Auto,Auto", Caption("Community lyrics", Accent),
            Btn("Versions", () => Switch(false), "list"), Btn("Contribute", () => Switch(true), "plus"));
        body = Rows("Auto,*,Auto", Col(6, header, tabs), new Grid { Children = { review, compose } }, status);
        body.RowSpacing = 9;
        body.Height = Math.Clamp(Bounds.Height / scale - 124, 490, 650);
        void Confirm(bool show)
        {
            confirmation.IsVisible = show;
            controls.IsVisible = !show && currentVersion != null;
        }
        void Switch(bool write)
        {
            compose.IsVisible = write;
            review.IsVisible = !write;
            status.Text = "";
            if (write) Describe();
            else Present();
        }
        void Describe()
        {
            var type = (ContributionKind)kind.SelectedIndex;
            bool layer = type is ContributionKind.Translation or ContributionKind.Pronunciation;
            layerRows.IsVisible = layer;
            draftView.IsVisible = !layer;
            create.IsEnabled = error == null;
            instructions.Text = error ?? (type switch
            {
                ContributionKind.Version => "Keep a snapshot of this draft. Credit the original contributor if you made a remix.",
                ContributionKind.Suggestion => "Suggest your draft as an edit to the saved lyrics. The recipient needs the same original version.",
                _ => "Enter the language and write alongside the original. Leave a field blank to skip that cue."
            });
        }
        kind.SelectionChanged += (_, _) => Describe();

        static string Label(CommunityLyrics item)
        {
            string credit = item.Credit == "" ? "Uncredited" : item.Credit;
            return $"{item.Kind} · {credit}" + (item.Language == "" ? "" : " · " + item.Language);
        }
        void Select(int index)
        {
            var labels = versions.Select((item, i) => $"{i + 1}. {Label(item)}" +
                (item.Note == "" ? "" : " · " + item.Note)).ToList();
            if (imported != null) labels.Add("Preview · " + Label(imported));
            selection.ItemsSource = labels;
            selection.SelectedIndex = index;
            selection.PlaceholderText = "No versions kept";
            Present();
        }
        void Present()
        {
            int i = selection.SelectedIndex;
            currentVersion = i < 0 ? null : i < versions.Length ? versions[i] : imported;
            var item = currentVersion;
            Confirm(false);
            preview.IsVisible = compare.IsVisible = summary.IsVisible = details.IsVisible = item != null;
            empty.IsVisible = item == null;
            if (item == null) return;
            keep.IsVisible = item == imported;
            remove.IsVisible = !keep.IsVisible;
            times.IsVisible = item.Kind == ContributionKind.Version && !string.IsNullOrWhiteSpace(draft);
            int credited = item.Credit.Length == 0 ? 0 : versions.Count(v => v.Credit == item.Credit);
            details.Text = Label(item) + (credited > 1 ? $" · {credited} local contributions under this name" : "") +
                (item.Note == "" ? "" : " · " + item.Note);
            string? problem = null;
            proposed = null;
            try { proposed = item.Apply(draft); }
            catch (InvalidDataException e) { problem = e.Message; }
            use.IsEnabled = proposed != null && proposed != comparison;
            var after = (proposed ?? LyricDraft.FromLines(item.Lines)).Split('\n');
            int rows = Math.Max(before.Length, after.Length);
            var indexes = Enumerable.Range(0, rows).ToArray();
            bool Changed(int n) => before.ElementAtOrDefault(n) != after.ElementAtOrDefault(n)?.TrimEnd();
            summary.Text = problem ?? $"{indexes.Count(Changed)} of {rows} rows differ. Select a proposed cue to seek. Applying only changes your draft.";
            preview.ItemsSource = null;
            preview.ItemTemplate = new FuncDataTemplate<int>((n, _) =>
            {
                string value = after.ElementAtOrDefault(n) ?? "";
                var label = PageNote(value, Changed(n) ? Accent : "#e1dce8");
                var stamp = LyricLine.Stamp.Match(value);
                var seek = Btn("", () =>
                {
                    if (!stamp.Success) return;
                    double time = LyricLine.Time(stamp) / 1000d;
                    if (key != LyricTarget() || duration <= 0 || time > duration) { Toast("Wait until this song is ready to seek."); return; }
                    Seek(time);
                }, hint: stamp.Success ? $"Seek to proposed cue {n + 1}" : "Removed cue");
                seek.Height = double.NaN;
                seek.Padding = new(0, 4);
                seek.HorizontalAlignment = seek.HorizontalContentAlignment = HorizontalAlignment.Stretch;
                seek.Content = label;
                seek.IsEnabled = stamp.Success;
                return Line("36,*,*", Txt($"{n + 1}", 13, Accent), PageNote(before.ElementAtOrDefault(n) ?? ""), seek);
            });
            preview.ItemsSource = indexes;
        }
        selection.SelectionChanged += (_, _) => { status.Text = ""; Present(); };
        async Task Run(Func<Task> action)
        {
            if (busy) return;
            busy = true;
            body.IsEnabled = false;
            try { await action(); }
            catch (InvalidDataException e) { status.Text = e.Message; }
            catch (Exception) { status.Text = "Couldn’t access that lyric version. Check the file and its permissions."; }
            finally { body.IsEnabled = true; busy = false; }
        }
        async Task Reload()
        {
            var result = await Task.Run(() => store.Load(key));
            if (closing || !body.IsLoaded) return;
            versions = result.Versions;
            Select(versions.Length > 0 ? 0 : -1);
            if (result.Skipped > 0) status.Text = $"Skipped {result.Skipped} unreadable versions.";
        }
        async void Import() => await Run(async () =>
        {
            var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
            {
                Title = "Review a lyric contribution",
                FileTypeFilter = [new FilePickerFileType("Timed lyrics") { Patterns = ["*.lrc", "*.LRC"] }]
            });
            if (files.Count == 0) return;
            using var file = files[0];
            await using var input = await file.OpenReadAsync();
            var item = await Task.Run(() => CommunityLyrics.Read(input));
            if (closing || !body.IsLoaded) return;
            imported = item;
            Select(versions.Length);
            status.Text = "Preview only. Check the song and credit before keeping or applying this version.";
        });
        async void Export() => await Run(async () =>
        {
            if (currentVersion is not { } item) return;
            using var file = await StorageProvider.SaveFilePickerAsync(new FilePickerSaveOptions
            {
                Title = "Export a credited lyric contribution", SuggestedFileName = "contribution.lrc",
                DefaultExtension = "lrc", ShowOverwritePrompt = true,
                FileTypeChoices = [new FilePickerFileType("Timed lyrics") { Patterns = ["*.lrc"] }]
            });
            if (file == null || closing || !body.IsLoaded) return;
            var bytes = item.Encode();
            await using var output = await file.OpenWriteAsync();
            if (output.CanSeek) output.SetLength(0);
            await output.WriteAsync(bytes);
            status.Text = "Exported. Share this LRC with the other contributor to exchange edits.";
        });
        void Create()
        {
            try
            {
                Keep(CommunityLyrics.Create((ContributionKind)kind.SelectedIndex, credit.Text ?? "",
                    language.Text ?? "", note.Text ?? "", draft, saved, companions));
            }
            catch (InvalidDataException e) { status.Text = e.Message; }
        }
        async void Keep(CommunityLyrics item) => await Run(async () =>
        {
            bool added = await Task.Run(() => store.Save(key, item));
            if (closing || !body.IsLoaded) return;
            imported = null;
            await Reload();
            if (closing || !body.IsLoaded) return;
            int index = Array.FindIndex(versions, item.SameAs);
            if (index >= 0) selection.SelectedIndex = index;
            Switch(false);
            status.Text = added ? "Kept on this device. Export LRC to share this version." : "This version is already here.";
        });
        async void Remove() => await Run(async () =>
        {
            if (currentVersion is not { } item || item == imported) return;
            await Task.Run(() => store.Remove(key, item));
            await Reload();
        });
        body.Loaded += async (_, _) => await Run(Reload);
        Present();
        return body;
    }
}
