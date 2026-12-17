// SPDX-License-Identifier: GPL-3.0-only
using Avalonia.Controls;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private string SourceLabel()
    {
        if (immersiveTrack != null) return immersiveTrack.Codec + (immersiveTrack.Binaural ? " · Binaural" : " · Stereo");
        if (TextOf(localInfo, "kind") == "atmos") return "Checking metadata…";
        var rate = local.Format.SampleRate;
        if (lossless is { } track)
        {
            if (rate <= 0) rate = track.Rate;
            var bits = track.Bits > 0 ? $" · {track.Bits}-bit" : "";
            return track.Codec + bits + (rate > 0 ? $" · {rate / 1000d:0.###} kHz" : "");
        }
        return rate > 0 ? $"FLAC  ·  {rate / 1000d:0.###} kHz" : "FLAC  ·  Offline";
    }

    private void AudioDetails()
    {
        var song = nowPlaying;
        if (TextOf(song, "title") == "") { Toast("Choose a track or station first."); return; }
        var rows = Col(12, Line("*,Auto", DisplayText("audio details", 28), Btn("", CloseDialog, "close", hint: "Close")),
            Line("Auto,*", Cover(TextOf(song, "artwork"), 60), Col(4, Txt(TextOf(song, "title"), 16, bold: true),
                Txt(TextOf(song, "artist"), 14, "#c1bbc9"))));
        void Detail(string label, string value)
        {
            if (value.Length != 0) rows.Children.Add(Line("120,*", Txt(label, 14, "#bcb8c2"), Txt(value, 14, Accent)));
        }
        Detail("Source", lossless?.Buffer != null ? "HTTPS stream" : isLocal ? "Local file" : isVideo ? "Apple Music video" : isStation ? "Apple Music Radio" :
            apple.Preview ? "Apple Music preview" : "Apple Music");
        Detail("Engine", isLocal ? "Pear · libmpv" : "Pear · " + MusicSurface.BrowserName);
        if (isStation && apple.RadioSong != null) Detail("Station", TextOf(current, "title"));
        if (spatial.Mix?.Scene == true) Detail("Headphones", "KEMAR · stereo");
        if (spatial.Mix != null && MixSettings.From(prefs).Enabled)
            Detail("Mixer", isVideo || isStation || direct || immersiveTrack != null ? "Direct" : offline ?
                (engine.Outgoing != null ? "Crossfading" : $"Deck {(spatial.Mix.Deck == 0 ? "A" : "B")}") :
                MixSettings.From(prefs).Apple ? "Stream transitions" : "Direct");
        Detail("Album", TextOf(song, "album"));
        if (spatial.Selected != "") Detail("Stereo effect", Path.GetFileNameWithoutExtension(spatial.Selected));
        if (duration > 0) Detail("Duration", TimeText(duration));
        if (isLocal)
        {
            Detail("Format", SourceLabel());
            if (immersiveTrack != null) Detail("Render", "48 kHz · 32-bit float");
            int channels = local.Format.Channels;
            if (channels > 0) Detail("Channels", channels switch { 1 => "Mono", 2 => "Stereo", _ => channels.ToString() });
            if (lossless?.Buffer != null) Detail("Buffer", lossless.Complete ? "Complete" : "Streaming");
            rows.Children.Add(PageNote("This is the source format. Bluetooth or your output device may change the signal."));
        }
        else if (isVideo)
        {
            if (apple.VideoWidth > 0) Detail("Resolution", $"{apple.VideoWidth} × {apple.VideoHeight}");
            rows.Children.Add(Btn("Show video", () => { CloseDialog(); Run(apple.Show()); }, "video"));
        }
        else
        {
            if (apple.IsStation) Detail("Stream", "Live");
            rows.Children.Add(PageNote("Apple’s player manages the stream. It doesn’t report the source bit depth or sample rate to Pear."));
        }
        if (!isLocal && !isVideo && !isStation && song["pendingMetadata"] == null && FavoriteSongs.Eligible(song))
            rows.Children.Add(CatalogAudioFormats(TextOf(song, "id")));
        Dialog(new ScrollViewer { Content = rows }, 460);
    }

    private Control CatalogAudioFormats(string id)
    {
        var heading = Caption("Apple Music catalog", Accent);
        if (api == null) return Col(6, heading,
            PageNote("Sign in to Apple Music or connect the catalog API to check format availability.", size: 13));
        var note = PageNote("See which formats Apple lists for this song. Playback quality depends on the player and device.", size: 13);
        var badges = new WrapPanel { IsVisible = false };
        CancellationTokenSource? request = null;
        Button check = null!;
        check = Btn("Check catalog formats", () => Run(Lookup()), "search");
        var panel = Col(6, heading, badges, note, check);
        panel.DetachedFromVisualTree += (_, _) => request?.Cancel();
        return panel;

        async Task Lookup()
        {
            if (closing || request != null || api is not { } connection) return;
            using var lifetime = request = CancellationTokenSource.CreateLinkedTokenSource(apiLifetime.Token);
            lifetime.CancelAfter(TimeSpan.FromSeconds(16));
            check.IsEnabled = false;
            note.Text = "Checking Apple Music…";
            try
            {
                var (market, labels) = await connection.AudioVariants(id, lifetime.Token);
                lifetime.Token.ThrowIfCancellationRequested();
                if (api != connection || (!connection.Personal && market != Market) || TextOf(nowPlaying, "id") != id)
                {
                    note.Text = "The song or region changed. Reopen audio details.";
                    return;
                }
                heading.Text = "APPLE MUSIC CATALOG · " + market.ToUpperInvariant();
                foreach (var label in labels)
                {
                    var badge = Card(Txt(label, 13, Accent, true), padding: 7);
                    badge.Margin = new(0, 0, 6, 4);
                    badges.Children.Add(badge);
                }
                badges.IsVisible = labels.Length > 0;
                note.Text = labels.Length == 0 ? "Apple provided no format information for this song in this region." :
                    "These badges show catalog availability only. Pear can’t verify the format Apple is streaming.";
                check.IsVisible = false;
            }
            catch (Exception)
            {
                if (note.IsLoaded) note.Text = "Couldn’t verify catalog formats. Check your Apple Music connection and try again.";
            }
            finally { request = null; check.IsEnabled = true; }
        }
    }
}
