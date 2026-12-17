// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Interactivity;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private JsonObject localInfo => engine.LocalInfo;
    private LosslessTrack? lossless => engine.Lossless;
    private bool openingSource => engine.Opening;
    private bool isLocal => engine.IsLocal;
    private bool isVideo => !isLocal && apple.IsVideo;
    private bool isStation => !isLocal && apple.IsStation;
    private bool loading => engine.Loading;
    private bool offline => TextOf(localInfo, "kind") == "download";
    private bool direct => TextOf(localInfo, "kind") == "direct";
    private bool playing => engine.Playing;
    private double position => engine.Position;
    private double duration => engine.Duration;
    private JsonObject current => engine.Track;
    private JsonObject nowPlaying => isStation ? apple.RadioSong ?? current : current;
    private bool shuffle, hasSession, seeking, volumeUpdating, discordActive, radioDeck;
    private int repeat;
    private double volume, lastVolume = .7;
    private string recorded = "", deckId = "";
    private Button play = null!, mute = null!;
    private TextBlock elapsed = null!, remaining = null!;
    private Slider seek = null!, volumeBar = null!;
    private Border now = null!;
    private WindowState normalState;
    private Size normalSize;
    private async void SwitchOutput(Func<CancellationToken, Task> start)
    {
        LeaveRoom();
        if (closing) return;
        try { await engine.Switch(start); }
        catch (OperationCanceledException) { }
        catch (IOException ex) { if (!closing) Toast(ex.Message); }
        catch (Exception) { if (!closing) Toast("Couldn’t switch playback. Choose a song and try again."); }
    }

    private string? PlaybackSource(JsonObject song)
    {
        var saved = savedTracks.GetValueOrDefault(TextOf(song, "id"));
        return saved != null ? TextOf(saved, "url") : SourceFor(song);
    }

    private void SelectTrack(JsonObject song, bool automatic = false) => SwitchOutput(async token =>
    {
        bool fromLocal = isLocal;
        if (isLocal) engine.ReleaseLocal();
        recorded = ""; hasSession = true;
        bool preferCopy = Flag(song, "playCopy", Flag(prefs, "preferLossless"));
        song.Remove("playCopy");
        if (preferCopy && TextOf(song, "kind") != "music-video" && PlaybackSource(song) is { Length: > 0 } source)
        {
            if (await engine.PlaySource(source, song, token)) return;
            token.ThrowIfCancellationRequested();
            Toast("Lossless copy unavailable. Using Apple Music.");
        }
        if (!fromLocal) BeginAppleMix(song, automatic);
        await apple.PlayTrack(song, token);
    });

    private void StreamLink(string link) => SwitchOutput(async token =>
    {
        engine.ReleaseLocal(); hasSession = false; recorded = ""; Send("reset");
        var info = new JsonObject { ["kind"] = "direct", ["title"] = "Audio stream", ["artist"] = "Direct link" };
        if (!await engine.PlaySource(link, info, token))
            Toast("Use a direct link to unprotected FLAC, ALAC or PCM WAV audio.");
    });

    private void PlayLocal(JsonObject info, bool automatic = false) => SwitchOutput(async token =>
    {
        if (CrossLocal(info, automatic)) return;
        hasSession = false; Send("reset");
        await engine.PlayFile(info, token);
    });
    private void PlayCopy(JsonObject song, bool useCopy)
    {
        var selection = song.DeepClone().AsObject();
        selection["playCopy"] = useCopy;
        PlayFrom([selection], 0);
    }
    private void PlayFrom(List<JsonObject> list, int index)
    {
        if (index < 0 || index >= list.Count) return;
        if (TextOf(list[index], "id") == "") { Toast("This song has no catalog match."); return; }
        mixPlaylist = page == "Playlist" || (IsCloudPage && !appleView.Root && appleView.Tab == "playlists");
        int start = Math.Clamp(index, 0, Math.Max(0, list.Count - 1000));
        Send("select", new { tracks = list.Skip(start).Take(1000), index = index - start });
    }
    private void PlayQueued(int index)
    {
        if (index > 0) Send("moveQueued", new { position = index, to = 0 });
        Send("advance", new { queued = true, @explicit = true });
    }
    private void Toggle()
    {
        LeaveRoom();
        CancelMix();
        if (openingSource || isLocal && local.Loading) Stop();
        else if (isLocal || apple.IsStation || apple.Loading || apple.Duration > 0 || TextOf(current, "id") != "") Run(engine.Toggle());
        else if (page == "Downloads")
        {
            if (downloads.Count > 0) PlayDownload(0);
            else Toast("Save a song first to play it offline.");
        }
        else if (page == "Queue" && Songs().Count > 0) PlayQueued(0);
        else if (Playable() is { Count: > 0 } songs) PlayFrom(songs, 0);
        else Toast("Choose a song first.");
        UpdatePlayback();
    }
    private void Pause()
    {
        LeaveRoom();
        CancelMix();
        if (openingSource || isLocal && local.Loading) { Stop(); return; }
        Run(engine.Pause());
        UpdatePlayback();
    }
    private void Stop()
    {
        SwitchOutput(async _ =>
        {
            engine.ReleaseLocal(); Send("reset"); hasSession = false; recorded = "";
            await apple.Stop();
            UpdatePlayback();
        });
    }
    private void Seek(double value)
    {
        LeaveRoom();
        CancelMix();
        Run(engine.Seek(value));
    }
    private void Advance(bool back = false, bool ended = false, bool overlapOnly = false)
    {
        if (ended && following != null) return;
        LeaveRoom();
        if (ended && !Flag(prefs, "autoplay", true) && repeat != 2) return;
        if (isStation) { Toast("Choose a station in Radio to change channels."); return; }
        if (back && position > 4) { Seek(0); return; }
        if (lossless != null && ended && repeat == 2) { lossless.Play(local); return; }
        if (immersiveTrack != null)
        {
            if (ended && repeat == 2) local.Play(immersiveTrack.FileUrl);
            else if (back) Seek(0);
            return;
        }
        if (direct)
        {
            if (back) Seek(0);
            return;
        }
        if (offline && ended && repeat == 2)
        {
            local.Play(TextOf(localInfo, "url")); return;
        }
        if (offline)
        {
            int index = downloads.FindIndex(t => TextOf(t, "url") == TextOf(localInfo, "url")), n = downloads.Count;
            if (index < 0 || ended && repeat == 0 && index == n - 1) return;
            int next = (index + (back ? -1 : shuffle && n > 1 ? Random.Shared.Next(1, n) : 1) + n) % n;
            if (next == index) local.Play(TextOf(localInfo, "url"));
            else PlayDownload(next, ended, overlapOnly);
            return;
        }
        var queued = db["queue"] is JsonArray { Count: > 0 };
        if (hasSession || queued) Send("advance", new { back, ended, queued, repeat, shuffle });
        else if (!isLocal && !ended) Run(back ? apple.Previous() : apple.Next());
    }
    private void MediaCommand(string action, double value)
    {
        if (closing) return;
        switch (action)
        {
            case "raise": if (WindowState == WindowState.Minimized) WindowState = WindowState.Normal; Activate(); break;
            case "quit": Close(); break;
            case "seek": Seek(value); break;
            case "volume": SetVolume(value); break;
            case "setRate":
                if (isLocal || apple.CanChangeSpeed)
                {
                    prefs["playbackSpeed"] = value;
                    SaveSettings();
                }
                break;
            case "setShuffle": shuffle = value != 0; BuildDeck(); UpdatePlayback(); break;
            case "setRepeat": repeat = (int)value; BuildDeck(); UpdatePlayback(); break;
            case "pause": Pause(); break;
            case "stop": Stop(); break;
            case "play": if (!playing) Toggle(); break;
            default: Command(action); break;
        }
    }
    private void SetVolume(double value)
    {
        volume = Math.Clamp(value, 0, 1);
        if (volume > 0) lastVolume = volume;
        if (Flag(prefs, "rememberVolume", true)) prefs["level"] = volume;
        engine.SetVolume(volume);
        if (volume == 0 || !isLocal) CancelMix();
        if (volumeBar != null)
        {
            volumeUpdating = true;
            volumeBar.Value = volume; mute.Content = Icon(volume > 0 ? "volume" : "muted");
            volumeUpdating = false;
        }
        Report();
    }
    private void Report()
    {
        if (closing) return;
        var track = nowPlaying.DeepClone();
        if (isStation)
        {
            // Desktop controllers still control the station, with no seeking or skipping.
            track["stationId"] = TextOf(current, "stationId");
            track["url"] = TextOf(current, "url");
        }
        var state = new JsonObject
        {
            ["track"] = track,
            ["playing"] = playing,
            ["position"] = position,
            ["duration"] = duration,
            ["rate"] = isLocal ? local.Speed : apple.EffectiveSpeed,
            ["canRate"] = isLocal || apple.CanChangeSpeed,
            ["shuffle"] = shuffle,
            ["repeat"] = repeat,
            ["volume"] = volume
        };
        media.Update(state);
        if (Flag(prefs, "discordEnabled"))
        {
            discordActive = true;
            state["enabled"] = true; state["id"] = TextOf(prefs, "discordId");
            state["local"] = isLocal; state["shareLocal"] = Flag(prefs, "discordLocal");
            state["art"] = Flag(prefs, "discordArt", true); Send("discord", state);
        }
        else if (discordActive) { discordActive = false; Send("discord", new { enabled = false }); }
    }
    private void UpdatePlayback()
    {
        if (closing || play == null) return;
        RefreshScene();
        if (radioDeck != isStation) BuildDeck();
        var song = nowPlaying;
        var id = TextOf(song, "id"); var title = TextOf(song, "title");
        if (playing && !offline && !direct && !isVideo && !isStation && id.Length > 0 && id != recorded)
        {
            recorded = id;
            if (Flag(prefs, "historyEnabled", true)) Send("recent", new { track = song });
        }
        var label = isLocal ? (loading ? "Buffering…" : SourceLabel()) :
            isVideo ? (loading ? "Loading video…" : "Apple Music video") :
            apple.Loading ? "Loading Apple Music…" : apple.Preview ? "Apple Music preview" :
            isStation ? "Live  ·  " + (apple.RadioSong == null ? "Apple Music Radio" : TextOf(current, "title")) :
            apple.ProtectedAudio ? "Apple Music" : "";
        var key = $"{id}/{title}/{TextOf(song, "artist")}/{TextOf(song, "artwork")}/{label}/{playing}/{TextOf(current, "stationId")}";
        if (deckId != key)
        {
            GlassArtwork(TextOf(song, "artwork"));
            deckId = key; Title = title.Length > 0 ? title + " · Pear Music" : "Pear Music";
            var name = Txt(title.Length > 0 ? title : "Nothing Playing", mini ? 15 : 16, bold: GlassEnabled);
            name.LetterSpacing = GlassEnabled ? 0 : -.4;
            var details = Col(2, name,
                Txt(TextOf(song, "artist", isLocal ? "Downloads" : "Pear Music"), 13, "#bcb9c3"));
            if (label != "")
            {
                var source = Txt(label.ToUpperInvariant(), 10, Accent, true);
                source.LetterSpacing = 1.2;
                details.Children.Add(source);
            }
            if (title.Length > 0)
            {
                ToolTip.SetTip(details, isStation && apple.RadioSong != null ?
                    $"{title} · {TextOf(song, "artist")} · {TextOf(current, "title")}" : title + " · Audio details");
                details.Cursor = Hand;
                details.PointerPressed += (_, e) => { if (e.GetCurrentPoint(details).Properties.IsLeftButtonPressed) AudioDetails(); };
            }
            var art = Cover(TextOf(song, "artwork"), mini ? 48 : 60);
            if (art is Border cover)
            {
                cover.CornerRadius = new(GlassEnabled ? 10 : 1);
                if (TextOf(song, "artwork") == "")
                {
                    cover.Background = OverlayInk(0x12);
                    cover.Child = Icon("music", mini ? 22 : 27, Accent);
                }
            }
            art.Cursor = Hand;
            art.PointerPressed += (_, _) =>
            {
                if (isVideo) Run(apple.Show());
                else Navigate(offline || direct ? "Downloads" : isStation ? "Radio" : "Apple Music");
            };
            now.Child = direct && lossless != null && !mini ?
                Line("Auto,*,Auto", art, details, Btn("", SaveStream, "download", hint: "Save stream as FLAC")) :
                id.Length > 0 && !isVideo ? Line("Auto,*,Auto", art, details, mini || isStation ? Heart(song) : Row(0, Heart(song), DownloadButton(song))) :
                Line("Auto,*", art, details);
            bool showPause = playing || loading;
            play.Content = Icon(showPause ? "pause" : "play", 21, GlassEnabled ? "on-accent" : Accent);
            ToolTip.SetTip(play, showPause ? "Pause" : "Play");
            AutomationProperties.SetName(play, showPause ? "Pause" : "Play");
            UpdateSongButtons();
        }
        if (!seeking) { seek.Maximum = Math.Max(1, duration); seek.Value = position; }
        seek.IsEnabled = duration > 0 && !isStation;
        elapsed.Text = TimeText(position); remaining.Text = isStation ? "LIVE" : TimeText(duration);
        UpdatePagePlayback(); Report();
    }
    private void Mini()
    {
        if (!mini)
        {
            normalState = WindowState; normalSize = Bounds.Size; mini = true; Topmost = true;
            WindowState = WindowState.Normal; Repaint(); Width = 620; Height = 106;
        }
        else
        {
            mini = false; Topmost = false; Repaint(); Width = normalSize.Width; Height = normalSize.Height;
            WindowState = normalState;
        }
    }
    private void TimerMenu()
    {
        var list = Col(7, Line("*,Auto", Txt("Sleep timer", 21, bold: true), Btn("", CloseDialog, "close")));
        if (sleepAt > 0) list.Children.Add(Txt($"Pausing in {Math.Ceiling((sleepAt - Environment.TickCount64) / 60000d)} min", 14, Accent));
        foreach (int mins in new[] { 15, 30, 45, 60, 90, 0 })
            list.Children.Add(Btn(mins == 0 ? "Turn off" : $"{mins} minutes", () =>
            {
                sleepAt = mins == 0 ? 0 : Environment.TickCount64 + mins * 60000;
                CloseDialog(); Toast(mins == 0 ? "Sleep timer off" : $"Pausing in {mins} minutes");
            }, "timer"));
        Dialog(list, 340);
    }
    private Button TransportButton(string glyph, Action click, string hint, bool main = false)
    {
        var button = Btn("", click, hint: hint);
        var size = main ? 46 : 34;
        button.Width = button.Height = size;
        button.MinWidth = button.MinHeight = 0;
        button.Padding = new(0);
        button.CornerRadius = new(size / 2);
        if (GlassEnabled)
        {
            button.Content = Icon(glyph, main ? 21 : 19, main ? "on-accent" : "#faf8fc");
            button.Background = main ? Ink(Accent) : Brushes.Transparent;
            button.Resources["ButtonBackgroundPointerOver"] = main ? Ink(Accent) : OverlayInk(0x20);
            button.Resources["ButtonBackgroundPressed"] = main ? Tint(Accent, 85) : OverlayInk(0x35);
            return button;
        }
        button.BorderBrush = ContentInk(main ? Accent : "#c2bec9");
        button.BorderThickness = new(main ? 2 : 1.5);
        button.Content = Icon(glyph, main ? 21 : 16, main ? Accent : "#faf8fc");
        button.Resources["ButtonBackgroundPointerOver"] = OverlayInk(0x20);
        button.Resources["ButtonBackgroundPressed"] = OverlayInk(0x35);
        button.Resources["ButtonBorderBrushPointerOver"] = Ink(Accent);
        button.Resources["ButtonBorderBrushPressed"] = colors.Light ? Ink(colors.Text) : Brushes.White;
        return button;
    }
    private Slider DeckSlider(string label, double value = 0)
    {
        var slider = new Slider
        {
            // Keep the Fluent thumb's full hit target, including at touch scale.
            Minimum = 0, Maximum = 1, Value = value, Height = 40, Margin = new(0, -7),
            Foreground = Ink(Accent), Cursor = Hand
        };
        AutomationProperties.SetName(slider, label);
        slider.Resources["SliderHorizontalThumbWidth"] = 10d;
        slider.Resources["SliderHorizontalThumbHeight"] = 10d;
        slider.Resources["SliderTrackThemeHeight"] = 2d;
        slider.Resources["SliderTrackValueFillPointerOver"] = Ink(Accent);
        slider.Resources["SliderTrackValueFillPressed"] = Ink(Accent);
        slider.Resources["SliderThumbBackground"] = Ink(Accent);
        slider.Resources["SliderThumbBackgroundPointerOver"] = colors.Light ? Ink(colors.Text) : Brushes.White;
        slider.Resources["SliderThumbBackgroundPressed"] = Ink(Accent);
        slider.Resources["SliderTrackFill"] = Ink("#56515e");
        slider.Resources["SliderTrackFillDisabled"] = Ink("#48444e");
        slider.Resources["SliderThumbBackgroundDisabled"] = Brushes.Transparent;
        return slider;
    }
    private void BuildDeck()
    {
        deckId = "";
        radioDeck = isStation;
        seeking = false;
        now = new Border();
        play = TransportButton("play", Toggle, "Play", true);
        var controls = Row(mini ? 9 : 13);
        controls.ZIndex = 1;
        controls.HorizontalAlignment = HorizontalAlignment.Center;
        if (!radioDeck && !mini) controls.Children.Add(Mode("shuffle", "Shuffle", shuffle));
        if (!radioDeck) controls.Children.Add(TransportButton("previous", () => Advance(true), "Previous"));
        controls.Children.Add(play);
        if (!radioDeck) controls.Children.Add(TransportButton("next", () => Advance(), "Next"));
        if (!radioDeck && !mini) controls.Children.Add(Mode("repeat", new[] { "Repeat off", "Repeat list", "Repeat song" }[repeat], repeat > 0));
        Button Mode(string name, string hint, bool enabled)
        {
            var btn = Btn("", () => Command(name), name, hint: hint);
            btn.Content = Icon(name, 18, enabled ? Accent : "#c5c1ca");
            if (enabled) btn.Background = OverlayInk(0x11);
            return btn;
        }
        elapsed = Txt("0:00", 12, "#dedbe3"); remaining = Txt("0:00", 12, "#bab6c3");
        seek = DeckSlider("Playback position");
        seek.AddHandler(PointerPressedEvent, (_, _) => seeking = true, RoutingStrategies.Tunnel);
        seek.AddHandler(PointerReleasedEvent, (_, _) => { if (seeking) Seek(seek.Value); seeking = false; }, RoutingStrategies.Tunnel, true);
        seek.PointerCaptureLost += (_, _) => { if (seeking) Seek(seek.Value); seeking = false; };
        seek.KeyUp += (_, _) => Seek(seek.Value);
        var transport = Col(2, controls);
        if (!radioDeck) transport.Children.Add(Line("Auto,*,Auto", elapsed, seek, remaining));
        transport.MaxWidth = 580;
        mute = Btn("", () => Command("mute"), volume > 0 ? "volume" : "muted", hint: "Mute");
        volumeBar = DeckSlider("Volume", volume);
        volumeBar.Width = 88;
        volumeBar.SmallChange = .05;
        volumeBar.LargeChange = .10;
        volumeBar.ValueChanged += (_, _) => { if (!volumeUpdating) SetVolume(volumeBar.Value); };
        var tools = Row(3);
        if (!mini)
        {
            tools.Children.Add(Btn("", TimerMenu, "timer", hint: "Sleep timer"));
            tools.Children.Add(Btn("", () => Navigate("Queue"), "queue", hint: "Open queue"));
        }
        tools.Children.Add(mute);
        if (mini) volumeBar.Width = 64;
        tools.Children.Add(volumeBar);
        tools.Children.Add(Btn("", Mini, "mini", hint: mini ? "Full player" : "Mini player"));
        tools.HorizontalAlignment = HorizontalAlignment.Right;
        if (GlassBrush(footer) == null)
        {
            var rose = Color.Parse(Accent);
            footer.Background = colors != ThemeColors.Default ? Ink(colors.Player) : new LinearGradientBrush
            {
                StartPoint = RelativePoint.TopLeft, EndPoint = new RelativePoint(1, .5, RelativeUnit.Relative),
                GradientStops = [
                    new GradientStop(Color.FromArgb(242, (byte)(16 + rose.R / 20), (byte)(15 + rose.G / 20), (byte)(19 + rose.B / 20)), 0),
                    new GradientStop(Color.Parse("#ec121116"), .48),
                    new GradientStop(Color.Parse("#f015141a"), 1)
                ]
            };
        }
        footer.Padding = new(mini ? 14 : 32, 8);
        footer.BorderBrush = OverlayInk(0x24);
        footer.BorderThickness = GlassEnabled ? new(0) : new(0, 1, 0, 0);
        var columns = radioDeck ? (mini ? "*,Auto,Auto" : "36*,28*,36*") : (mini ? "1*,1.25*,Auto" : "30*,40*,30*");
        footer.Child = Line(columns, now, transport, tools);
        footer.Margin = GlassEnabled && !mini ? new Thickness(12, 9, 12, 12) : new Thickness(0);
        GlassFrame(footer, mini ? 19 : 28);
    }
}
