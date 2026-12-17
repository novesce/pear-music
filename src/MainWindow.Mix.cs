// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private bool mixPlaylist;
    private bool ScenePreference(string output) => Flag(prefs["headphoneScene"], output);
    private bool NeedsGraph(string output) => ScenePreference(output) || MixSettings.From(prefs).Enabled;
    private void RefreshScene()
    {
        spatial.Mix?.SetScene(!isLocal && !isVideo && !isStation && !apple.Preview && ScenePreference(RenderOutput));
    }
    private bool CanMix => spatial.Mix is { Alive: true } && !spatialBusy && following == null &&
        phrase == null && !seeking && !closing;

    private void RouteLocal(string target)
    {
        engine.RetireDeck();
        local.SetSpatialSink(target);
    }

    private void CancelMix(bool reset = false)
    {
        engine.RetireDeck();
        if (spatial.Mix is not { } mix) return;
        if (reset && mix.Deck != 0) local.SetSpatialSink(mix.Primary);
        bool changed = reset && mix.Deck != 0;
        mix.Send(MixAction.Direct, reset ? 0 : mix.Deck);
        if (changed && !closing) spatialChanged?.Invoke();
    }

    // Both streams are decoded locally. The incoming deck starts muted in
    // the mixer, and the overlap clock starts on its first audible frame.
    private bool CrossLocal(JsonObject song, bool automatic)
    {
        if (!CanMix || !offline || !local.Playing || spatial.Mix is not { } mix) return false;
        var config = MixSettings.From(prefs);
        if (!config.Allows(automatic, false, TextOf(current, "album"), TextOf(song, "album"))) return false;
        int ms = MixPlan.Window(config.Seconds, duration, position, local.Speed);
        if (ms == 0) return false;
        int deck = 1 - mix.Deck;
        if (!engine.Overlap(song, deck == 0 ? mix.Primary : mix.Secondary, ms)) return false;
        mix.Send(MixAction.Overlap, deck, ms, config);
        spatialChanged?.Invoke();
        UpdatePlayback();
        return true;
    }

    private void TickMix(long now)
    {
        engine.Tick(now);
        if (!CanMix || !offline || !playing || repeat == 2 || downloads.Count < 2 ||
            engine.Switching || engine.Outgoing != null || !Flag(prefs, "autoplay", true)) return;
        var settings = MixSettings.From(prefs);
        if (settings.Enabled && MixPlan.Due(settings.Seconds, duration, position, local.Speed))
            Advance(ended: true, overlapOnly: true);
    }

    private void BeginAppleMix(JsonObject song, bool automatic)
    {
        if (spatial.Mix is not { } mix) return;
        var settings = MixSettings.From(prefs);
        bool blend = settings.Allows(automatic, mixPlaylist, TextOf(current, "album"), TextOf(song, "album"));
        var mode = MixPlan.Stream(CanMix && !isLocal && apple.ProtectedAudio && apple.Authorized &&
            !apple.Preview && !isStation && !isVideo && !loading && (playing || automatic),
            TextOf(current, "id"), TextOf(song, "id"), TextOf(song, "kind"), repeat,
            settings.Apple && blend);
        // Keep one subscriber session. The echo decays even if the network
        // stalls. A stopped stream never leaves a background deck playing.
        mix.Send(mode, 0, Math.Min(3000, settings.Seconds * 1000), settings);
    }

    private async Task<bool> ChangeMix(bool enable)
    {
        if (closing) return false;
        spatialBusy = true;
        spatialChanged?.Invoke();
        try
        {
            await spatial.SetMix(enable);
            return !closing && enable == (spatial.Mix != null);
        }
        catch (Exception)
        {
            if (!closing) Toast("Couldn’t start the mixer. Check PipeWire, pw-loopback and pw-link.");
            return false;
        }
        finally
        {
            spatialBusy = false;
            if (!closing) spatialChanged?.Invoke();
        }
    }

    private void OpenMix()
    {
        var config = MixSettings.From(prefs);
        string device = RenderOutput;
        var scene = StyledToggle("Apple stereo headphone effect", ScenePreference(device));
        var on = StyledToggle("Auto Mix", config.Enabled);
        var adaptive = StyledToggle("Beat and bass matching", config.Adaptive);
        var appleMix = StyledToggle("Apple Music transitions", config.Apple);
        var albums = StyledToggle("Mix consecutive album tracks", config.Albums);
        var length = new Slider { Minimum = 1, Maximum = 10, Value = config.Seconds, Foreground = Ink(Accent), TickFrequency = 1,
            IsSnapToTickEnabled = true, HorizontalAlignment = HorizontalAlignment.Stretch };
        AutomationProperties.SetName(length, "Crossfade length in seconds");
        var seconds = Txt("", 21, Accent, true);
        var example = new MixPreview(Ink(Accent)) { Height = 72 };
        void Update()
        {
            seconds.Text = $"{length.Value:0} s";
            example.Adaptive = adaptive.IsChecked == true;
            example.InvalidateVisual();
        }
        length.ValueChanged += (_, _) => Update();
        adaptive.IsCheckedChanged += (_, _) => Update();
        Update();
        var skip = StyledToggle("Mix manual skips", config.Skips);
        var energy = StyledToggle("Energy boost", config.Energy);
        var playlists = StyledToggle("Mix playlists", config.Playlists);
        var live = StyledToggle("Mix live albums", config.Live);
        var dj = StyledToggle("Mix DJ sets", config.Dj);
        Slider Sensitivity(int value, string name)
        {
            var slider = new Slider { Minimum = 0, Maximum = 100, Value = value, Width = 195,
                TickFrequency = 5, IsSnapToTickEnabled = true, Foreground = Ink(Accent) };
            AutomationProperties.SetName(slider, name);
            return slider;
        }
        var tempo = Sensitivity(config.Tempo, "Tempo sensitivity");
        var loudness = Sensitivity(config.Loudness, "Loudness sensitivity");
        var json = Input("Paste Cider AutoMix or crossfade JSON");
        json.MaxLength = 8192;
        var result = PageNote("Only audio settings are imported. Leave out API keys.", size: 13);
        MixSettings Read() => new(on.IsChecked == true, (int)length.Value, adaptive.IsChecked == true,
            appleMix.IsChecked == true, skip.IsChecked == true, albums.IsChecked == true,
            playlists.IsChecked == true, live.IsChecked == true, dj.IsChecked == true,
            (int)tempo.Value, (int)loudness.Value, energy.IsChecked == true);
        void Import()
        {
            try
            {
                var draft = Read().Import(json.Text ?? "");
                on.IsChecked = draft.Enabled;
                length.Value = draft.Seconds;
                adaptive.IsChecked = draft.Adaptive;
                skip.IsChecked = draft.Skips;
                albums.IsChecked = draft.Albums;
                playlists.IsChecked = draft.Playlists;
                live.IsChecked = draft.Live;
                dj.IsChecked = draft.Dj;
                tempo.Value = draft.Tempo;
                loudness.Value = draft.Loudness;
                energy.IsChecked = draft.Energy;
                json.Clear();
                result.Text = "Settings loaded. Review the controls and press Apply.";
            }
            catch (InvalidDataException) { result.Text = "Use a Cider crossfade or AutoMix settings object."; }
        }
        var advanced = new Expander { Header = "Mix controls and Cider import",
            HorizontalAlignment = HorizontalAlignment.Stretch,
            HorizontalContentAlignment = HorizontalAlignment.Stretch,
            Content = Col(8,
                Line("*,Auto", Txt("Mix manual skips"), skip),
                Line("*,Auto", Txt("Energy boost during transitions"), energy),
                Line("*,Auto", Txt("Tempo sensitivity"), tempo),
                Line("*,Auto", Txt("Loudness sensitivity"), loudness),
                Caption("Also mix", Accent),
                Line("*,Auto", Txt("Tracks from the same Apple album"), albums),
                Line("*,Auto", Txt("Playlists"), playlists),
                Line("*,Auto", Txt("Live albums"), live),
                Line("*,Auto", Txt("DJ mixes"), dj),
                Caption("Cider settings", Accent),
                json, Btn("Preview settings", Import, "open"), result) };
        var status = PageNote(spatial.Mix == null ? "Direct playback" : "Mixer running", Accent, 13);
        Button save = null!;
        save = Btn("Apply", Apply, "check", true);
        async void Apply()
        {
            if (spatialBusy || closing) return;
            if (RenderOutput != device) { OpenMix(); Toast("Output changed. Check the new output before applying."); return; }
            save.IsEnabled = false;
            var draft = Read();
            bool enableScene = scene.IsChecked == true;
            bool enabled = draft.Enabled || enableScene;
            status.Text = "Connecting audio…";
            bool ok = await ChangeMix(enabled);
            save.IsEnabled = true;
            if (!ok) { status.Text = "Couldn’t change the output. Try again."; return; }
            if (prefs["headphoneScene"] is not JsonObject) prefs["headphoneScene"] = new JsonObject();
            prefs["headphoneScene"]![device] = enableScene;
            draft.Save(prefs);
            if (!draft.Enabled) CancelMix();
            RefreshScene();
            SaveSettings();
            status.Text = enabled ? "Mixer running" : "Direct playback";
        }
        Dialog(Rows("Auto,*,Auto",
            Line("*,Auto", DisplayText("auto mix", 34), Btn("", CloseDialog, "close", hint: "Close")),
            new ScrollViewer { Margin = new Thickness(0, 14), Content = Col(13,
            Line("*,Auto", Col(2, Txt("Auto Mix", 18, bold: true), status), on),
            Card(Col(9, Line("*,Auto", Caption("Download crossfade", Accent), seconds), example, length,
                PageNote("Two decks overlap your downloaded tracks. The fade shortens on brief songs.", size: 13))),
            Line("*,Auto", Txt("Beat and bass matching"), adaptive),
            PageNote("Follow the outgoing beat and switch bass earlier. Turn off for a fixed fade.", size: 13),
            PreferenceRule(),
            Line("*,Auto", Txt("Apple Music transitions"), appleMix),
            PageNote("Blend a short echo of the last beat into the next song for up to 3 seconds. Radio and videos play directly.", size: 13),
            PreferenceRule(),
            Line("*,Auto", Txt("Apple stereo headphone effect"), scene),
            PageNote("KEMAR spatial rendering for stereo songs · " + (spatial.Output?.Label ?? "System default") +
                ". This works independently of Auto Mix and does not decode Atmos.", size: 13),
            advanced) },
            Line("*,Auto", PageNote("Applies only to Pear’s output.", size: 13), save)), 520);
    }

    private sealed class MixPreview(IBrush accent) : Control
    {
        public bool Adaptive;
        public override void Render(DrawingContext context)
        {
            double w = Bounds.Width, h = Bounds.Height;
            var fading = new Pen(Ink("#99b6b3ca"), 2);
            var rising = new Pen(accent, 2.5);
            var bass = new Pen(Ink("#70d7d4ec"), 1, DashStyle.Dash);
            Point PointAt(int i, int band)
            {
                float t = i / 100f;
                float gain = AutoMix.Curve(t, band == 2);
                return new Point(w * t, 5 + (h - 10) * (1 - (band == 2 ? gain : Math.Sqrt(band == 0 ? 1 - gain : gain))));
            }
            for (int i = 1; i <= 100; i++)
                for (int band = 0; band < (Adaptive ? 3 : 2); band++)
                    context.DrawLine(band == 0 ? fading : band == 1 ? rising : bass, PointAt(i - 1, band), PointAt(i, band));
        }
    }
}
