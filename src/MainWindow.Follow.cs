// SPDX-License-Identifier: GPL-3.0-only
using Avalonia.Controls;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private CancellationTokenSource? following;
    private string followingAt = "";
    private void LeaveRoom()
    {
        if (following == null) return;
        following.Cancel();
        following = null;
        followingAt = "";
        if (!closing) Toast("Left listening room");
    }

    private void JoinRoom(string invite)
    {
        RoomFollow guest;
        try { guest = new RoomFollow(invite.Trim()); }
        catch (ArgumentException ex) { Toast(ex.Message); return; }
        Dialog(Col(12, Line("*,Auto", DisplayText("listen together", 30), Btn("", CloseDialog, "close")),
            Caption(guest.Address, Accent),
            PageNote("Join only a host you trust. This PC will play the host’s catalog songs with your subscription at your current volume. Pause, seek or choose another song to leave."),
            PageNote("Both players must use normal speed. Your local queue stays here. Videos, radio and local tracks do not sync."),
            Row(8, Btn("Join and play", () => Run(Follow(guest)), "play", true),
                Btn("Cancel", CloseDialog))), 520);
    }

    private async Task Follow(RoomFollow guest)
    {
        if (following != null || room != null || closing) return;
        if (playing || loading || engine.Switching || apple.Speed != 1)
        { Toast("Pause playback and set speed to 1× before joining."); return; }
        CloseDialog();
        using var lifetime = new CancellationTokenSource(TimeSpan.FromHours(2));
        following = lifetime;
        followingAt = guest.Address;
        var token = lifetime.Token;
        Toast("Following " + guest.Address + " · Use your playback controls to leave");
        string selected = "";
        int resumes = 0;
        bool failed = false;
        try
        {
            while (!token.IsCancellationRequested)
            {
                var host = await guest.Read(token);
                token.ThrowIfCancellationRequested();
                if (apple.Speed != 1 || apple.SigningIn || apple.SessionError != "" || apple.Preview) break;
                if (selected != "" && TextOf(apple.Track, "id") != selected) break;
                var step = RoomFollow.Decide(host, selected, apple.Playing, apple.Loading, apple.Position);
                if (step == RoomFollow.Step.Start)
                {
                    engine.ReleaseLocal();
                    hasSession = false;
                    recorded = "";
                    selected = host.Id;
                    resumes = 0;
                    await apple.PlayTrack(CatalogLink.Track(selected, KnownSongs()), token);
                }
                else if (step == RoomFollow.Step.Pause && selected != "")
                {
                    await apple.Pause();
                    selected = "";
                }
                else if (step == RoomFollow.Step.Resume)
                {
                    if (++resumes > 1) break;
                    await apple.Toggle();
                }
                else if (step == RoomFollow.Step.Seek && apple.Duration > host.Position)
                    await apple.Seek(host.Position);
                if (apple.Playing) resumes = 0;
                await Task.Delay(1250, token);
            }
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { }
        catch (Exception) { failed = true; }
        finally
        {
            if (following == lifetime)
            {
                LeaveRoom();
                if (!closing)
                {
                    if (selected != "") Run(apple.Pause());
                    Toast(failed ? "Room disconnected. Check the link or ask the host for a new one." :
                        "Sync stopped. Check your player sign-in, normal speed and room availability.");
                }
            }
        }
    }
}
