// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json;
using System.Text.Json.Nodes;
using Avalonia.Controls;
using Avalonia.Input.Platform;
using Avalonia.Threading;
using Entry = PearMusic.CiderStore.Entry;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private const string CiderRequirements = "Couldn’t start the isolated plugin. Check WebKitGTK 6.0, Bubblewrap, user namespaces and a local X11 or XWayland display.";
    private bool IsCiderActive(ActivePlugin item) => !closing && cider.GetValueOrDefault(item.Package.Generation) == item;

    private async void StartCider(Entry entry, bool playback, bool audio, bool queue, bool catalog)
    {
        if (closing || cider.ContainsKey(entry.Generation)) return;
        if (cider.Count >= 3) { Toast("Stop another plugin first. Up to three can run together."); return; }
        ActivePlugin? active = null;
        try
        {
            active = new(entry, new CiderSession(), playback, audio, queue, catalog);
            cider.Add(entry.Generation, active);
            ciderStatus = "";
            ciderChanged?.Invoke();
            var state = CiderState();
            state["catalog"] = catalog;
            if (queue)
            {
                active.Queue = new(db["queue"] as JsonArray);
                state["queue"] = active.Queue.Songs;
            }
            string init = await Task.Run(() => CiderSession.Bootstrap(packages.Read(entry), packages.Config(entry), state));
            if (!IsCiderActive(active)) return;
            await active.Host.Listen(init, message => Dispatcher.UIThread.InvokeAsync(() =>
            {
                if (IsCiderActive(active)) CiderEvent(active, message);
            }).GetTask());
            if (IsCiderActive(active)) EndCider(active, "Plugin stopped responding.");
        }
        catch (Exception)
        {
            if (active == null) { Toast(CiderRequirements); return; }
            if (IsCiderActive(active)) EndCider(active, active.Ready ? "The plugin stopped responding." : CiderRequirements);
        }
    }

    private void EndCider(ActivePlugin active, string message = "")
    {
        if (cider.GetValueOrDefault(active.Package.Generation) != active) return;
        cider.Remove(active.Package.Generation);
        active.Lookup?.Cancel();
        active.Host.Dispose();
        if (active.Settings != null) SaveCiderConfig(active);
        if (cider.Count == 0) { StopCiderMedia(); previousCiderState = ""; }
        else CiderSpectrum(cider.Values.Any(v => v.Meter));
        if (closing) return;
        ciderStatus = message;
        ciderChanged?.Invoke();
        if (message.Length != 0) Toast(message);
    }

    private Task StopCider()
    {
        var stopping = cider.Values.ToArray();
        foreach (var item in stopping) EndCider(item);
        return Task.WhenAll(stopping.Select(item => item.Saving));
    }

    // Keep one pending snapshot while a disk write is in flight. On shutdown
    // the final snapshot follows the current write without blocking the UI.
    private void SaveCiderConfig(ActivePlugin item)
    {
        if (item.Settings is not { } config) return;
        item.Settings = null;
        var previous = item.Saving;
        item.Saving = Task.Run(async () =>
        {
            await previous.ConfigureAwait(false);
            try { packages.SaveConfig(item.Package, config); }
            catch (Exception)
            {
                Dispatcher.UIThread.Post(() =>
                {
                    if (!IsCiderActive(item) || item.SaveWarning) return;
                    item.SaveWarning = true;
                    Toast("Couldn’t save plugin settings. Check disk space and the 32 KiB limit.");
                });
            }
        });
    }

    private void TickCider()
    {
        if (cider.Count == 0) return;
        foreach (var item in cider.Values.ToArray())
        {
            if (!item.Ready && Environment.TickCount64 >= item.Deadline)
                EndCider(item, "Plugin setup timed out. Check the plugin’s required APIs and WebKitGTK installation.");
            else
            {
                if (item.Settings != null && item.Saving.IsCompleted) SaveCiderConfig(item);
                if (item.Ready && item.ShareQueue && item.Queue?.Current(db["queue"] as JsonArray) != true)
                {
                    item.Queue = new(db["queue"] as JsonArray);
                    item.Host.Send(new { type = "queue", songs = item.Queue.Songs });
                }
            }
        }
        if (cider.Count == 0) return;
        var snapshot = CiderState();
        var message = JsonSerializer.Serialize(new { type = "state", state = snapshot });
        if (message == previousCiderState) return;
        previousCiderState = message;
        foreach (var item in cider.Values) if (item.Ready) item.Host.Update(message);
    }

    private void SendCiderSpectrum(int[] bins)
    {
        foreach (var item in cider.Values)
            if (item.Meter && item.Ready) item.Host.Send(new { type = "spectrum", bins });
    }

    private IEnumerable<(string Id, string Name, string Detail)> CiderChoices() =>
        cider.Values.SelectMany(item => item.Commands.Select((title, index) =>
            ($"cider:{item.Session}:{index}", title, item.Package.Name)));

    private void RunCider(string id)
    {
        var parts = id.Split(':');
        if (parts.Length != 3 || !int.TryParse(parts[2], out int index) ||
            cider.Values.FirstOrDefault(c => c.Session == parts[1]) is not { } active ||
            index < 0 || index >= active.Commands.Length) return;
        active.ShowUntil = Environment.TickCount64 + 4000;
        active.Host.Send(new { type = "run", index });
    }

    private void CiderEvent(ActivePlugin item, JsonObject data)
    {
        long now = Environment.TickCount64;
        string text = CiderProtocol.Text(data["text"], 256);
        switch (CiderProtocol.Text(data["type"], 24))
        {
            case "window" when item.Ready:
                item.Host.Window(CiderProtocol.Text(data["action"], 8));
                break;
            case "catalog":
                ReadPluginItem(item, data);
                break;
            case "ready":
                var labels = CiderProtocol.Commands(data["commands"]);
                if (item.Ready && item.Commands.SequenceEqual(labels)) return;
                item.Session = Guid.NewGuid().ToString("N");
                item.Ready = true;
                item.Commands = labels;
                previousCiderState = "";
                ciderChanged?.Invoke();
                break;
            case "error":
                EndCider(item, "Plugin setup failed. Check that this is a bundled plugin using supported Cider APIs.");
                break;
            case "show" when item.Ready && now <= item.ShowUntil && !overlay.IsVisible:
                item.ShowUntil = 0;
                item.Host.Show();
                break;
            case "toast" when now >= item.NextNotice && text.Length > 0:
                item.NextNotice = now + 1500;
                Toast(item.Package.Name + " · " + text);
                break;
            case "config" when data["value"] is JsonObject config:
                item.Settings = config;
                break;
            case "spectrum":
                bool requested = item.Audio && Flag(data, "value");
                if (item.Meter == requested) return;
                item.Meter = requested;
                CiderSpectrum(cider.Values.Any(v => v.Meter));
                if (item.Meter && spatial.StudioMonitor == "")
                    Toast("Apply an EQ or spatial effect to supply live spectrum levels.");
                break;
            case "action" when item.Ready:
                CiderAction(item, CiderProtocol.Text(data["action"], 20), data["value"]);
                break;
        }
    }

    // Never accept a URL, headers or arbitrary query parameters from a
    // plugin. AppleApi builds the request and projects a public row.
    private async void ReadPluginItem(ActivePlugin item, JsonObject request)
    {
        if (request["key"] is not JsonValue value || !value.TryGetValue<int>(out var key) || key <= 0) return;
        var kind = CiderProtocol.Text(request["kind"], 12);
        var id = CiderProtocol.Text(request["id"], 20);
        long now = Environment.TickCount64;
        var client = api;
        if (!item.Catalog || client == null || item.NextLookup > now || item.Lookup != null ||
            kind is not ("songs" or "albums" or "artists" or "artistAlbums") || id.Length == 0 || id[0] == '0' || !id.All(char.IsAsciiDigit))
        {
            item.Host.Send(new { type = "catalog", key });
            return;
        }
        item.NextLookup = now + 500;
        using var timeout = item.Lookup = new CancellationTokenSource(TimeSpan.FromSeconds(7));
        JsonNode? row = null;
        try
        {
            row = kind == "artistAlbums" ? await client.PluginAlbums(id, timeout.Token)
                : await client.PluginItem(kind, id, timeout.Token);
        }
        catch (Exception) { /* Errors and response bodies stay outside the guest. */ }
        finally { item.Lookup = null; }
        if (IsCiderActive(item)) item.Host.Send(new { type = "catalog", key, row = client == api ? row : null });
    }

    private void CiderAction(ActivePlugin item, string action, JsonNode? value)
    {
        if (!CiderProtocol.Action(action, value)) return;
        long now = Environment.TickCount64;
        if (action is "copy" or "preset" or "save" or "panel")
        {
            if (item.NextPrompt > now || overlay.IsVisible) return;
            item.NextPrompt = now + 2000;
            string text = value!.GetValue<string>();
            if (action == "panel")
            {
                // Show Pear's own picker. The plugin never selects an
                // output, edits a playlist or gets a list of local devices.
                switch (text)
                {
                    case "playlist" when ciderSong.Length > 0 && !isLocal && !isVideo && !isStation &&
                        !apple.Preview && ciderSong == TextOf(current, "id"):
                        PickPlaylist(current.DeepClone().AsObject());
                        break;
                    case "studio": OpenStudio(); break;
                    case "airplay": OpenOutputs(); break;
                    case "mini" when item.Playback: Mini(); break;
                }
            }
            else if (action == "save")
            {
                // A plugin can only propose a save for the current public song.
                if (text != ciderSong || isLocal || isStation || isVideo || apple.Preview || TextOf(current, "id") != text) return;
                string name = TextOf(current, "title");
                ConfirmPreference("Add to Apple Music?", $"{item.Package.Name} wants to add {name} (song {text}) to your Apple library.",
                    "Add song", () => { if (IsCiderActive(item) && text == ciderSong) SaveToAppleLibrary("songs", text, name); });
            }
            else if (action == "preset") ConfirmCiderEffect(item.Package, text);
            else Dialog(Col(12, DisplayText("Copy plugin text?", 25),
                PageNote(item.Package.Name + " wants to copy this text to your clipboard."),
                new ScrollViewer { Content = PageNote(text), MaxHeight = 200 },
                Line("*,Auto,Auto", new Border(), Btn("Cancel", CloseDialog), Btn("Copy", async () =>
                {
                    CloseDialog();
                    if (!IsCiderActive(item)) return;
                    try
                    {
                        if (Clipboard == null) throw new IOException();
                        await Clipboard.SetTextAsync(text);
                        Toast("Copied to clipboard");
                    }
                    catch (Exception) { Toast("Clipboard unavailable."); }
                }, primary: true))));
            return;
        }
        if (!item.Playback || following != null)
        {
            if (now < item.NextNotice) return;
            item.NextNotice = now + 3000;
            Toast(following != null ? "Leave the listening room before changing playback." :
                "Stop the plugin and enable playback control before running it again.");
            return;
        }
        if (item.NextAction > now) return;
        item.NextAction = now + 150;
        switch (action)
        {
            case "queued" when item.ShareQueue && item.Queue is { } queue:
                int position = queue.Select(db["queue"] as JsonArray, CiderProtocol.Text(value, 32));
                if (position >= 0) Send("advance", new { queued = true, @explicit = true, position, expectedQueue = queue.Revision });
                break;
            case "song":
                PlayFrom([CatalogLink.Track(CiderProtocol.Text(value, 20), KnownSongs())], 0);
                break;
            case "speed" when !isStation: MediaCommand("setRate", value!.GetValue<double>()); break;
            case "shuffle": MediaCommand("setShuffle", value!.GetValue<bool>() ? 1 : 0); break;
            case "repeat": MediaCommand("setRepeat", value!.GetValue<string>() switch { "one" => 2, "all" => 1, _ => 0 }); break;
            case "seek" when !isStation && duration > 0: Seek(value!.GetValue<double>()); break;
            case "volume":
                var level = value!.GetValue<double>();
                if (level <= volume) SetVolume(level);
                else if (now >= item.NextPrompt && !overlay.IsVisible)
                {
                    item.NextPrompt = now + 3000;
                    ConfirmPreference("Raise volume?", $"{item.Package.Name} wants to raise Pear’s volume to {level:P0}.",
                        "Raise volume", () => { if (IsCiderActive(item)) SetVolume(level); });
                }
                break;
            case "play" or "pause" or "toggle" or "stop" or "next" or "previous": MediaCommand(action, 0); break;
        }
    }
}
