// SPDX-License-Identifier: GPL-3.0-only
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Input.Platform;
using Avalonia.Media.Imaging;
using Avalonia.Threading;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private void OpenTools()
    {
        Button Tool(string title, string detail, string icon, Action open)
        {
            var button = Btn("", open);
            button.HorizontalContentAlignment = button.HorizontalAlignment = HorizontalAlignment.Stretch;
            button.Padding = new(14, 12);
            button.Height = 66;
            button.Background = Ink("#10ffffff");
            button.Content = Line("Auto,*,Auto", Icon(icon, 23, Accent),
                Col(3, Txt(title, 17, bold: true), Txt(detail, 13, "#c6c2cf")), Icon("right", 16));
            AutomationProperties.SetName(button, title);
            return button;
        }
        var panel = Col(10,
            Line("*,Auto", DisplayText("music tools", 34), Btn("", CloseDialog, "close", hint: "Close")),
            Caption("Listening", Accent),
            Tool("Lyrics & listening", "Synced lyrics, smart playlists and listening stats", "music", OpenListening),
            Tool("Auto Mix", "Beat detection, spectral crossfades and stream transitions", "shuffle", OpenMix),
            Tool("Local Atmos", "TrueHD and E-AC-3 JOC for headphones or speakers", "sound", () => OpenAtmos()),
            Tool("Audio studio", "Ten-band equalizer and live spectrum", "sound", OpenStudio),
            Tool("Audio output", "This computer and available network speakers", "radio", OpenOutputs),
            SpeedControls(),
            Caption("Sharing & library", Accent),
            Tool("Listening room", following != null ? "Following " + followingAt : room?.Active == true ? "Hosting  ·  " + requests.Count + " pending requests" :
                "Remote control and shared song requests", "queue", OpenRoom),
            Tool("Apple playlists", "Create a playlist or add songs from Pear", "list", () => OpenApplePlaylists()),
            Tool("Apple Music connection", ConnectionLabel, "user", OpenApiSetup),
            Caption("Extensions", Accent),
            Tool("Last.fm", "Connect your account and choose what to scrobble", "user", OpenLastFm),
            Tool("Plugins", "Manage commands and import your own", "settings", OpenPlugins));
        Dialog(new ScrollViewer { Content = panel }, 560);
    }

    private ListeningRoom? room;
    private bool guestControls;
    private readonly List<string> requests = [];
    private event Action? requestsChanged;
    private long lastGuestCommand;

    private void StopRoom()
    {
        room?.Dispose();
        room = null;
        requests.Clear();
        guestControls = false;
        ResetRemote();
        requestsChanged?.Invoke();
    }

    private async Task<string?> RoomCommand(ListeningRoom sender, string command, string id) =>
        await Dispatcher.UIThread.InvokeAsync(() =>
        {
            if (closing || room != sender || !sender.Active) return null;
            if (command == "suggest")
            {
                if (!requests.Contains(id))
                {
                    if (requests.Count >= 20) return null;
                    requests.Add(id);
                    requestsChanged?.Invoke();
                    Toast("New song request in Music tools → Listening room");
                }
            }
            else if (command is "cover" or "queue") return RemoteContent(command);
            else if (command != "state" && !RemoteCommand(command, id)) return null;
            return RemoteState();
        });

    private void OpenRoom()
    {
        var heading = Line("*,Auto", DisplayText("listening room", 31), Btn("", CloseDialog, "close", hint: "Close"));
        if (following != null)
        {
            Dialog(Col(14, heading, Caption("Following " + followingAt, Accent),
                PageNote("Playback follows this room. Leave to return to individual controls."),
                Btn("Leave room", () => { LeaveRoom(); Pause(); CloseDialog(); }, "close", true)));
            return;
        }
        if (room?.Active != true)
        {
            StopRoom();
            var addresses = ListeningRoom.Addresses().ToArray();
            var selector = new ComboBox { ItemsSource = addresses.Select((a,i) => i == 0 ? "Only this PC" : "Local network  ·  " + a).ToArray(),
                SelectedIndex = 0, HorizontalAlignment = HorizontalAlignment.Stretch };
            AutomationProperties.SetName(selector, "Network for the room");
            void Host()
            {
                if (selector.SelectedIndex < 0) return;
                try { room = new ListeningRoom(addresses[selector.SelectedIndex], RoomCommand); }
                catch (Exception) { Toast("Couldn’t start the room. Check the selected network."); return; }
                OpenRoom();
            }
            var invite = Input("Paste a Pear room invitation");
            invite.PasswordChar = '●'; invite.IsUndoEnabled = false; invite.MaxLength = 150;
            Dialog(Col(14, heading, PageNote("Guests can request songs. You choose what enters the queue. Other Pear players can follow with their own subscription."),
                Caption("Network", Accent), selector,
                PageNote("Use a trusted network. Invitations and commands use plain HTTP. Anyone with the link can join until you stop the room or two hours pass."),
                Btn("Start room", Host, "radio", true),
                Caption("Join another player", Accent),
                Line("*,Auto", invite, Btn("Join", () => JoinRoom(invite.Text ?? ""), "right"))), 540);
            return;
        }
        var active = room;
        var controls = new CheckBox { Content = "Allow guests to play, pause and skip", IsChecked = guestControls };
        controls.IsCheckedChanged += (_, _) => guestControls = controls.IsChecked == true;
        var rows = Col(6);
        void Refresh()
        {
            rows.Children.Clear();
            if (room != active) { rows.Children.Add(Txt("Room closed")); return; }
            if (requests.Count == 0) rows.Children.Add(PageNote("No requests yet."));
            foreach (string id in requests)
            {
                var track = CatalogLink.Track(id, KnownSongs());
                string label = Flag(track, "pendingMetadata") ? "Apple song " + id : TextOf(track, "title");
                void Remove() { requests.Remove(id); Refresh(); }
                rows.Children.Add(Line("*,Auto,Auto", Txt(label),
                    Btn("Queue", () => { Send("enqueue", new { track }); Remove(); }, "plus"),
                    Btn("", Remove, "close", hint: "Decline request")));
            }
        }
        var panel = Col(14, heading, Caption("Hosting  ·  " + new Uri(active.Invite).Authority, Accent),
            PageNote("Only share this link with trusted guests. Closing this panel keeps the room open."),
            Row(8, Btn("Copy invitation", () => CopyRoom(active), "link", true),
                Btn("Show link", () => ShowRoomLink(active)),
                Btn("Stop room", () => { StopRoom(); CloseDialog(); }, "close")),
            controls, RemotePermissions(controls), Caption("Song requests", Accent), rows);
        requestsChanged += Refresh;
        panel.DetachedFromVisualTree += (_, _) => requestsChanged -= Refresh;
        Refresh();
        Dialog(new ScrollViewer { Content = panel }, 560);
    }

    private async void CopyRoom(ListeningRoom active)
    {
        if (room != active || !active.Active) return;
        bool copied = false;
        try
        {
            if (Clipboard != null)
            {
                await Clipboard.SetTextAsync(active.Invite);
                copied = await Clipboard.TryGetTextAsync().WaitAsync(TimeSpan.FromSeconds(2)) == active.Invite;
            }
        }
        catch (Exception) { }
        if (room == active && active.Active)
            Toast(copied ? "Invitation copied" : "Clipboard unavailable. Use Show link to share the invitation.");
    }

    private async void ShowRoomLink(ListeningRoom active)
    {
        if (room != active || !active.Active) { OpenRoom(); return; }
        bool localOnly = new Uri(active.Invite).IsLoopback;
        var field = Input("");
        field.Text = active.Invite;
        field.IsReadOnly = true;
        field.TextWrapping = Avalonia.Media.TextWrapping.Wrap;
        field.Height = 92;
        AutomationProperties.SetName(field, "Private room invitation");
        var picture = new Image { HorizontalAlignment = HorizontalAlignment.Center };
        var note = PageNote(localOnly ? "This link only works on this PC. To invite a phone, stop the room and host on a local network address." :
            "Share only with trusted guests. Stop the room to revoke access.", size: 13);
        var body = Col(12,
            Line("*,Auto", DisplayText("room invitation", 29), Btn("", OpenRoom, "close", hint: "Back to room")),
            picture, field, note,
            Row(6, Btn("Copy invitation", () => CopyRoom(active), "link", true), Btn("Back to room", OpenRoom)));
        var stop = new CancellationTokenSource();
        Bitmap? image = null;
        void CheckRoom() { if (room != active) CloseDialog(); }
        requestsChanged += CheckRoom;
        body.DetachedFromVisualTree += (_, _) =>
        {
            requestsChanged -= CheckRoom;
            stop.Cancel();
            stop.Dispose();
            image?.Dispose();
        };
        Dialog(new ScrollViewer { Content = body }, 510);
        if (localOnly) return;
        var token = stop.Token;
        try
        {
            if (!RoomInvitation.CanDraw) throw new IOException();
            var bytes = await RoomInvitation.Draw(active.Invite, token);
            if (token.IsCancellationRequested) return;
            using var data = new MemoryStream(bytes);
            image = new Bitmap(data);
            picture.Width = picture.Height = image.PixelSize.Width;
            picture.Source = image;
        }
        catch (Exception)
        {
            if (!token.IsCancellationRequested) note.Text = "Use the link above. Install qrencode for a scannable invitation.";
        }
    }
}
