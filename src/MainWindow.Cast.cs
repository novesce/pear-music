// SPDX-License-Identifier: GPL-3.0-only
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Threading;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private sealed class CastSession(GoogleCast.Device device, SpatialOutput.Destination? previous) : IDisposable
    {
        internal readonly GoogleCast.Device Receiver = device;
        internal readonly SpatialOutput.Destination? Previous = previous;
        internal readonly GoogleCast Client = new();
        internal readonly CastAudio Audio = new();
        internal readonly CancellationTokenSource Stop = new();
        internal CastRelay? Relay;
        internal bool Ready;

        public void Dispose()
        {
            Stop.Cancel();
            Relay?.Dispose();
            Audio.Dispose();
            Client.Dispose();
        }
    }

    private CastSession? cast;
    private string castStatus = "";
    private event Action? castChanged;

    private void CloseCast()
    {
        var old = cast;
        cast = null;
        spatialChanged -= CheckCastOutput;
        old?.Dispose();
        if (!closing) castChanged?.Invoke();
    }

    private void CheckCastOutput()
    {
        if (cast is { Ready: true } session && spatial.Output != session.Audio.Output) CloseCast();
    }

    private async Task FinishCast(CastSession session, string message)
    {
        if (cast != session || closing) return;
        session.Ready = false;
        spatialBusy = true;
        // Cut network delivery before awaiting a device switch.
        session.Stop.Cancel();
        session.Relay?.Dispose();
        if (session.Audio.Output != null && spatial.Output == session.Audio.Output)
        {
            try { await spatial.SelectOutput(session.Previous); }
            catch (Exception)
            {
                try { await spatial.SelectOutput(null); }
                catch (Exception) { /* Sink removal triggers the normal disconnect handler. */ }
            }
        }
        if (cast != session || closing) return;
        spatialBusy = false;
        castStatus = message;
        CloseCast();
        spatialChanged?.Invoke();
        if (message.Length > 0) Toast(message);
    }

    private async void BeginCast(GoogleCast.Device device)
    {
        if (closing || cast != null || spatialBusy) return;
        var session = cast = new CastSession(device, spatial.Output);
        spatialBusy = true;
        castStatus = "";
        spatialChanged?.Invoke();
        castChanged?.Invoke();
        string failure = "Check PipeWire, pw-record, pactl and FFmpeg with MP3 support.";
        try
        {
            using var setup = CancellationTokenSource.CreateLinkedTokenSource(session.Stop.Token);
            setup.CancelAfter(TimeSpan.FromSeconds(24));
            var output = await session.Audio.Create(setup.Token);
            setup.Token.ThrowIfCancellationRequested();
            failure = "Couldn’t reach the Cast receiver. Check the Wi-Fi network and firewall.";
            session.Relay = new CastRelay(CastRelay.LocalFor(device.Address), device.Address,
                (target, started, token) => Dispatcher.UIThread.InvokeAsync(() => session.Audio.StreamTo(target, started, token)));
            await session.Client.Play(device, session.Relay.Url, setup.Token);
            await session.Client.WaitForStream(session.Relay.Connected, setup.Token);
            if (session.Relay.Completion.IsCompleted) throw new IOException();
            setup.Token.ThrowIfCancellationRequested();
            failure = "Couldn’t switch to the Cast output.";
            await spatial.SelectOutput(output);
            if (closing || cast != session) return;
            session.Stop.Token.ThrowIfCancellationRequested();
            failure = "The Cast stream disconnected.";
            if (session.Client.Disconnected.IsCompleted || session.Relay.Completion.IsCompleted) throw new IOException();
            session.Ready = true;
            spatialBusy = false;
            spatialChanged += CheckCastOutput;
            spatialChanged?.Invoke();
            castChanged?.Invoke();
            Toast("Casting to " + device.Name);
            await Task.WhenAny(session.Relay.Completion, session.Client.Disconnected);
            if (session.Ready) await FinishCast(session, failure);
        }
        catch (Exception)
        {
            if (!session.Stop.IsCancellationRequested) await FinishCast(session, failure);
            else if (cast == session && !closing) await FinishCast(session, "");
        }
    }

    private Control CastControls()
    {
        var list = new ComboBox { HorizontalAlignment = HorizontalAlignment.Stretch, MaxDropDownHeight = 175 };
        AutomationProperties.SetName(list, "Google Cast receiver");
        var hint = PageNote(castStatus, size: 13);
        IReadOnlyList<GoogleCast.Device> devices = [];
        CancellationTokenSource? searching = null;
        Button scan = null!, connect = null!, disconnect = null!;
        scan = Btn("Find devices", Scan, "reload");
        connect = Btn("Cast audio", Start, "sound", true);
        disconnect = Btn("Stop casting", () =>
        {
            if (cast is not { } active) return;
            if (active.Ready) Run(FinishCast(active, ""));
            else active.Stop.Cancel();
        });
        var controls = Col(9, Caption("Google Cast", Accent),
            PageNote("Use trusted Wi-Fi. Check the receiver address first. All audio routed to the temporary output streams over HTTP as 320 kbps MP3.", size: 13),
            list, Line("Auto,*,Auto,Auto", scan, new Border(), connect, disconnect), hint);
        void Update()
        {
            list.IsVisible = devices.Count > 0 && cast == null;
            scan.IsVisible = connect.IsVisible = cast == null;
            scan.IsEnabled = searching == null && !spatialBusy;
            connect.IsEnabled = scan.IsEnabled && list.SelectedIndex >= 0 && list.SelectedIndex < devices.Count;
            disconnect.IsVisible = cast != null;
            disconnect.IsEnabled = cast?.Stop.IsCancellationRequested == false;
            string stopLabel = cast?.Ready == true ? "Stop casting" : "Cancel";
            disconnect.Content = Txt(stopLabel, 14, bold: true);
            AutomationProperties.SetName(disconnect, stopLabel);
            if (cast != null) hint.Text = (cast.Ready ? "Casting to " : "Connecting to ") + cast.Receiver.Name + "…";
            else if (searching == null) hint.Text = castStatus;
            hint.IsVisible = !string.IsNullOrEmpty(hint.Text);
        }
        void Start()
        {
            if (connect.IsEnabled) BeginCast(devices[list.SelectedIndex]);
        }
        async void Scan()
        {
            if (searching != null || closing) return;
            using var token = searching = new CancellationTokenSource(TimeSpan.FromSeconds(10));
            // An expired mDNS address may now belong to a different receiver.
            devices = [];
            list.ItemsSource = null;
            list.SelectedIndex = -1;
            hint.Text = "Looking for speakers and displays…";
            Update();
            try
            {
                devices = await GoogleCast.Discover(token.Token);
                if (token.IsCancellationRequested || closing) return;
                list.ItemsSource = devices.Select(d => $"{d.Name} · {d.Address}:{d.Port}").ToArray();
                list.SelectedIndex = devices.Count == 1 ? 0 : -1;
                castStatus = devices.Count > 0 ? "Choose a receiver. Casting replaces its current audio." :
                    "No receivers found on this network.";
            }
            catch (OperationCanceledException) when (!list.IsLoaded) { }
            catch (Exception) { castStatus = "Couldn’t discover receivers. Check your Wi-Fi connection."; }
            finally { searching = null; Update(); }
        }
        list.SelectionChanged += (_, _) => Update();
        controls.Loaded += (_, _) => { castChanged += Update; spatialChanged += Update; Update(); };
        controls.Unloaded += (_, _) => { castChanged -= Update; spatialChanged -= Update; searching?.Cancel(); };
        Update();
        return controls;
    }
}
