// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json;
using System.Text.Json.Nodes;
using Avalonia;
using Avalonia.Controls;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private bool shareQueue, guestEdits, guestSliders, shareCover, shareLyrics;
    private RemoteQueue? remoteQueue;
    private JsonArray? remoteSource;
    private string lyricKey = "", coverSource = "", coverVersion = "", coverData = "";
    private LyricLine[] remoteLines = [];
    private long mediaGeneration, lyricRevision;

    private void ResetRemote()
    {
        shareQueue = guestEdits = guestSliders = shareCover = shareLyrics = false;
        remoteQueue = null;
        remoteSource = null;
        ClearRemoteMedia();
    }

    private void ClearRemoteMedia()
    {
        ++mediaGeneration;
        lyricKey = coverSource = coverVersion = coverData = "";
        remoteLines = [];
    }

    private Control RemotePermissions(CheckBox controls)
    {
        static CheckBox Allow(string label, bool initial, Action<bool> change)
        {
            var box = new CheckBox { Content = label, IsChecked = initial };
            box.IsCheckedChanged += (_, _) => change(box.IsChecked == true);
            return box;
        }
        var browse = Allow("Show guests the queue", shareQueue, on =>
        {
            shareQueue = on;
            if (!on) { remoteQueue = null; remoteSource = null; }
        });
        var edit = Allow("Let guests play, move and remove queue entries", guestEdits, on => guestEdits = on);
        var sliders = Allow("Allow seeking and player volume changes", guestSliders, on => guestSliders = on);
        void Update()
        {
            sliders.IsEnabled = controls.IsChecked == true;
            edit.IsEnabled = sliders.IsEnabled && browse.IsChecked == true;
            if (!sliders.IsEnabled) sliders.IsChecked = false;
            if (!edit.IsEnabled) edit.IsChecked = false;
        }
        controls.IsCheckedChanged += (_, _) => Update();
        browse.IsCheckedChanged += (_, _) => Update();
        Update();
        return Col(2, sliders, browse, edit,
            Allow("Share catalog cover art", shareCover, on => { shareCover = on; ClearRemoteMedia(); }),
            Allow("Share saved lyric lines for the current catalog song", shareLyrics,
                on => { shareLyrics = on; ClearRemoteMedia(); }),
            PageNote("Queue edits, seeking and volume require playback controls. Guests can only edit a visible queue."));
    }

    private RemoteQueue? SharedQueue()
    {
        if (!shareQueue || db["queue"] is not JsonArray queue) return null;
        if (queue != remoteSource)
        {
            remoteQueue = new RemoteQueue(queue);
            remoteSource = queue;
        }
        return remoteQueue;
    }

    private string RemoteSong => !isLocal && !isStation && !apple.Preview &&
        FavoriteSongs.Eligible(current) ? TextOf(current, "id") : "";
    private int RemoteLength => RemoteSong != "" && !loading && duration is > 0 and <= 604800 ?
        (int)Math.Ceiling(duration) : 0;

    private bool RemoteCommand(string command, string raw)
    {
        if (!guestControls || Environment.TickCount64 - lastGuestCommand < 450) return false;
        if (command == "toggle") Toggle();
        else if (command is "next" or "previous") Advance(command == "previous");
        else
        {
            if (!RemoteInput.Parse(command, raw, out var input) ||
                !input.Allowed(command, guestControls, guestSliders, guestEdits ? SharedQueue() : null, RemoteSong, RemoteLength)) return false;
            int position = input.Value;
            string expectedQueue = input.Target;
            switch (command)
            {
                case "volume": SetVolume(position / 100d); break;
                case "seek": Seek(position); break;
                case "play-queued": Send("advance", new { queued = true, @explicit = true, position, expectedQueue }); break;
                case "remove": Send("removeQueued", new { position, expectedQueue }); break;
                default: Send("moveQueued", new { position, to = position + (command == "up" ? -1 : 1), expectedQueue }); break;
            }
        }
        lastGuestCommand = Environment.TickCount64;
        return true;
    }

    private string? RemoteContent(string command)
    {
        if (command == "queue") return SharedQueue()?.Json;
        if (command != "cover" || !shareCover || coverData == "" || RemoteSong == "" ||
            coverSource != TextOf(current, "artwork")) return null;
        return coverData;
    }

    // The remote receives only a resized, re-encoded PNG. No source URLs,
    // original image metadata, file paths or requests to third-party sites.
    private async Task PrepareRemoteMedia(string art, string key, long generation)
    {
        if (key != "")
        {
            try
            {
                var lines = await Task.Run(() => LyricStorage().Load(key));
                if (generation != mediaGeneration) return;
                remoteLines = lines;
            }
            catch (Exception) { /* Missing or unreadable lyrics are optional. */ }
        }
        if (art == "" || generation != mediaGeneration) return;
        try
        {
            var bitmap = await covers.Get(art, 320);
            if (generation != mediaGeneration || bitmap == null) return;
            using var thumb = bitmap.CreateScaledBitmap(new PixelSize(256, 256));
            using var bytes = new MemoryStream();
            thumb.Save(bytes);
            string version = Guid.NewGuid().ToString("N");
            coverData = JsonSerializer.Serialize(new { version, png = bytes.ToArray() });
            coverVersion = version;
        }
        catch (Exception) { /* A cover failure must not interrupt playback. */ }
    }

    private string RemoteState()
    {
        string id = RemoteSong;
        string art = shareCover && id != "" ? TextOf(current, "artwork") : "";
        string key = shareLyrics && id != "" ? LyricStore.Key(current) : "";
        long revision = LyricStore.Revision;
        if (art != coverSource || key != lyricKey || key != "" && lyricRevision != revision)
        {
            ClearRemoteMedia();
            lyricRevision = revision;
            coverSource = art;
            lyricKey = key;
            _ = PrepareRemoteMedia(art, key, mediaGeneration);
        }
        var index = LyricLine.Current(remoteLines, position);
        var sliders = guestControls && guestSliders;
        return ListeningRoom.State(isLocal ? "Local playback" : TextOf(nowPlaying, "title"),
            isLocal ? "" : TextOf(nowPlaying, "artist"), playing, guestControls, position, requests,
            apple.EffectiveSpeed == 1 ? id : "", new
            {
                duration = RemoteLength,
                seek = sliders && RemoteLength > 0 ? id : "",
                volume = sliders ? (int?)Math.Round(volume * 100) : null,
                queue = SharedQueue()?.Version, edit = shareQueue && guestControls && guestEdits,
                cover = coverVersion,
                lyric = index < 0 ? "" : remoteLines[index].Text[..Math.Min(remoteLines[index].Text.Length, 512)]
            });
    }
}
