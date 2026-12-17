// SPDX-License-Identifier: GPL-3.0-only
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Platform.Storage;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private readonly SpatialOutput spatial;
    private bool spatialBusy;
    private event Action? spatialChanged;

    private void SpatialLost()
    {
        if (closing) return;
        (MixSettings.From(prefs) with { Enabled = false }).Save(prefs);
        prefs["impulse"] = "";
        SaveSettings();
        spatialChanged?.Invoke();
        Toast("The audio filter stopped. Playback has returned to the normal output.");
    }

    private async void SelectImpulse(string name)
    {
        if (closing) return;
        spatialBusy = true;
        spatialChanged?.Invoke();
        try { await spatial.Select(name); }
        catch (InvalidDataException) { Toast("Choose a valid stereo impulse WAV up to four seconds long."); }
        catch (FileNotFoundException) { Toast("That impulse was removed. Import the WAV again."); }
        catch (Exception) { Toast("Couldn’t start spatial audio. Check PipeWire, pw-cli, pactl and setpriv."); }
        finally
        {
            spatialBusy = false;
            if (!closing)
            {
                prefs["impulse"] = spatial.Selected;
                SaveSettings();
                spatialChanged?.Invoke();
            }
        }
    }

    private Control SpatialSection()
    {
        var choices = new ComboBox
        {
            HorizontalAlignment = HorizontalAlignment.Stretch,
            MaxDropDownHeight = 320, CornerRadius = new(3)
        };
        AutomationProperties.SetName(choices, "Stereo impulse response");
        var note = PageNote("");
        var browse = Btn("Import WAV", ImportImpulses, "open");
        var off = Btn("Bypass", () => SelectImpulse(""), "sound");
        string[] files = [];
        bool updating = false;
        void Refresh()
        {
            updating = true;
            files = ImpulseLibrary.List();
            choices.ItemsSource = new[] { "Off" }.Concat(files.Select(s => Path.GetFileNameWithoutExtension(s).Replace('_', ' '))).ToArray();
            choices.SelectedIndex = Array.IndexOf(files, spatial.Selected) + 1;
            choices.IsEnabled = !spatialBusy && files.Length > 0;
            browse.IsEnabled = !spatialBusy;
            off.IsEnabled = !spatialBusy && spatial.Selected != "";
            note.Text = spatialBusy ? "Switching audio output…" : files.Length == 0
                ? "Import a stereo impulse response up to four seconds long. Choose a file here to turn the effect on."
                : "Applies to Pear playback only. These stereo effects don’t decode Dolby Atmos.";
            updating = false;
        }
        choices.SelectionChanged += (_, _) =>
        {
            if (updating || spatialBusy || choices.SelectedIndex < 0) return;
            SelectImpulse(choices.SelectedIndex == 0 ? "" : files[choices.SelectedIndex - 1]);
        };
        var card = PreferenceCard("Spatial Effects", "sound", choices, Row(8, browse, off), note,
            Btn("Apple stereo headphone effect", OpenMix, "sound"),
            Btn("Play local Atmos", () => OpenAtmos(), "play"));
        card.Loaded += (_, _) => { spatialChanged += Refresh; Refresh(); };
        card.Unloaded += (_, _) => spatialChanged -= Refresh;
        return card;
    }

    private async void ImportImpulses()
    {
        try
        {
            var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
            {
                Title = "Import stereo impulse responses",
                FileTypeFilter = [new FilePickerFileType("WAV audio") { Patterns = ["*.wav", "*.WAV"] }],
                AllowMultiple = true
            });
            int added = 0;
            foreach (var file in files)
            {
                using (file)
                {
                    if (closing) continue;
                    try
                    {
                        await using var stream = await file.OpenReadAsync();
                        await ImpulseLibrary.Import(file.Name, stream);
                        added++;
                    }
                    catch (Exception e) when (e is IOException or InvalidDataException or UnauthorizedAccessException) { }
                }
            }
            if (closing || files.Count == 0) return;
            spatialChanged?.Invoke();
            Toast(added == files.Count ? $"Imported {added} stereo effect{(added == 1 ? "" : "s")}. Choose one to listen."
                : $"Imported {added} of {files.Count}. Check for duplicates or unsupported WAV files.");
        }
        catch (Exception) { Toast("Couldn’t open the WAV files. Check your folder permissions."); }
    }
}
