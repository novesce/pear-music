// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Platform.Storage;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private AtmosTrack? immersiveTrack => engine.Atmos;
    private string RenderOutput => spatial.Output?.Name ?? "default";

    private void OpenAtmos(string? file = null)
    {
        string output = RenderOutput;
        var mode = new ComboBox
        {
            ItemsSource = new[] { "Headphones · Binaural", "Speakers · Stereo" },
            SelectedIndex = Flag(prefs["atmosModes"], output, true) ? 0 : 1,
            HorizontalAlignment = HorizontalAlignment.Stretch
        };
        AutomationProperties.SetName(mode, "Local Atmos rendering mode");
        var source = PageNote(file == null ? "No track selected" : Path.GetFileName(file), Accent);
        var note = PageNote("Choose an unprotected track up to 30 minutes long. Pear checks for spatial metadata before playback.", size: 13);
        Button start = null!;
        start = Btn("Render and play", () =>
        {
            if (file == null) return;
            if (RenderOutput != output)
            {
                OpenAtmos(file);
                Toast("Output changed. Check the rendering mode and try again.");
                return;
            }
            bool binaural = mode.SelectedIndex == 0;
            if (prefs["atmosModes"] is not JsonObject) prefs["atmosModes"] = new JsonObject();
            prefs["atmosModes"]![output] = binaural;
            SaveSettings();
            CloseDialog();
            PlayAtmos(file, binaural);
        }, "play", true);
        start.IsEnabled = file != null;
        async void Choose()
        {
            try
            {
                var selected = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
                {
                    Title = "Choose a local Atmos track", AllowMultiple = false,
                    FileTypeFilter = [new FilePickerFileType("TrueHD Atmos or E-AC-3 JOC")
                    {
                        Patterns = ["*.thd", "*.truehd", "*.mlp", "*.eac3", "*.ec3", "*.mkv", "*.mka",
                            "*.mp4", "*.m4v", "*.m4a", "*.mov"]
                    }]
                });
                if (selected.Count == 0 || closing) return;
                using var item = selected[0];
                file = item.TryGetLocalPath();
                source.Text = file == null ? "Choose a file on this computer." : Path.GetFileName(file);
                start.IsEnabled = file != null;
            }
            catch (Exception) { note.Text = "Couldn’t open the file picker. Check the desktop portal."; }
        }
        Dialog(new ScrollViewer { Content = Col(14,
            Line("*,Auto", DisplayText("local atmos", 32), Btn("", CloseDialog, "close", hint: "Close")),
            Caption("TrueHD Atmos   ·   E-AC-3 JOC", Accent),
            Card(Col(10, source, Btn("Choose track", Choose, "open"), note)),
            Line("*,Auto", Caption("Output"), Btn("Change", OpenOutputs, "sound")),
            Txt(spatial.Output?.Label ?? "System default", 18, bold: true), mode,
            PageNote("Pear remembers this mode for the selected output. Both modes produce two channels. Changing output during a track keeps the current render.", size: 13),
            PreferenceRule(),
            PageNote("Apple Music streams use Apple’s player. The catalog can list Atmos even when the stream is stereo.", size: 13),
            start) }, 500);
    }

    private void PlayAtmos(string path, bool binaural) => SwitchOutput(async token =>
    {
        hasSession = false;
        recorded = "";
        Send("reset");
        await engine.PlayAtmos(path, binaural, token);
    });
}
