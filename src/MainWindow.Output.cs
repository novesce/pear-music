// SPDX-License-Identifier: GPL-3.0-only
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Layout;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private void OutputDisconnected()
    {
        if (closing) return;
        spatialChanged?.Invoke();
        Toast("Pear lost its output connection and switched to the system default.");
    }

    private void OpenOutputs()
    {
        spatial.OutputChanged -= OutputDisconnected;
        spatial.OutputChanged += OutputDisconnected;
        var devices = new ComboBox { HorizontalAlignment = HorizontalAlignment.Stretch, MaxDropDownHeight = 280 };
        AutomationProperties.SetName(devices, "Pear playback device");
        var currentOutput = Txt("", 18, Accent, true);
        var detail = PageNote("", size: 13);
        var status = PageNote("", size: 13);
        List<SpatialOutput.Destination> outputs = [];
        bool busy = false, closedPanel = false;
        var discovery = PageNote("", size: 13);
        var start = Btn("Discover", StartAirPlay, "search");
        var stop = Btn("Stop discovery", StopAirPlay, "stop");
        Button refresh = null!, apply = null!;
        refresh = Btn("Refresh", Refresh, "reload");
        apply = Btn("Use output", Apply, "sound", true);
        var panel = Col(14,
            Line("*,Auto", DisplayText("audio output", 30), Btn("", CloseDialog, "close", hint: "Close outputs")),
            Caption("Pear Music only"), currentOutput, devices, detail,
            status, Line("*,Auto,Auto", new Border(), refresh, apply),
            PreferenceRule(), Line("*,Auto,Auto", Caption("AirPlay · RAOP"), start, stop),
            discovery, PreferenceRule(), CastControls());
        devices.SelectionChanged += (_, _) => Update();
        panel.Loaded += (_, _) =>
        {
            airPlayChanged += DiscoveryChanged;
            castChanged += Refresh;
            spatial.OutputChanged += Refresh;
            spatialChanged += Update;
            Refresh();
        };
        panel.Unloaded += (_, _) =>
        {
            closedPanel = true;
            airPlayChanged -= DiscoveryChanged;
            castChanged -= Refresh;
            spatial.OutputChanged -= Refresh;
            spatialChanged -= Update;
        };
        Dialog(new ScrollViewer { Content = panel }, 530);

        SpatialOutput.Destination? Choice() => devices.SelectedIndex > 0 && devices.SelectedIndex <= outputs.Count
            ? outputs[devices.SelectedIndex - 1] : null;
        async void DiscoveryChanged()
        {
            Update();
            if (preparingAirPlay) return;
            var session = airPlay;
            await Task.Delay(session == null ? 350 : 1800);
            if (!closedPanel && session == airPlay && !devices.IsDropDownOpen) Refresh();
        }
        void Update()
        {
            if (closedPanel) return;
            currentOutput.Text = spatial.Output?.Label ?? "System default";
            devices.IsEnabled = !busy && !spatialBusy;
            refresh.IsEnabled = !busy && !spatialBusy;
            apply.IsEnabled = devices.IsEnabled && devices.SelectedIndex >= 0 && Choice() != spatial.Output;
            detail.Text = Choice()?.Name ?? "Follow the desktop’s audio output.";
            bool found = outputs.Any(AirPlay.Receiver);
            start.IsVisible = airPlay == null;
            start.IsEnabled = devices.IsEnabled && !preparingAirPlay && !found;
            stop.IsVisible = airPlay != null;
            stop.IsEnabled = devices.IsEnabled && !AirPlay.Receiver(spatial.Output);
            discovery.Text = preparingAirPlay ? "Checking Avahi and PipeWire…" :
                airPlayError != "" ? airPlayError :
                airPlay != null && AirPlay.Receiver(spatial.Output) ? "Choose a different output before stopping discovery." :
                found ? "Select an AirPlay speaker above and choose Use output. Network audio can have a delay." :
                airPlay != null ? "Looking for compatible receivers. Check the same Wi-Fi network and use Refresh to search again." :
                "Use a trusted network. Discovered receivers appear as Linux outputs until you stop discovery or quit. Choose a speaker above to route Pear’s audio.";
        }
        async void Refresh()
        {
            if (busy || closedPanel) return;
            busy = true;
            var prior = Choice();
            if (cast?.Ready == true) prior = cast.Audio.Output;
            status.Text = "Checking available outputs…";
            Update();
            try
            {
                outputs = await SpatialOutput.ListOutputs();
                outputs.RemoveAll(d => d.Name.StartsWith("pearcast-", StringComparison.Ordinal) && d != cast?.Audio.Output);
                status.Text = outputs.Count == 0 ? "No additional speakers available." :
                    "This selection lasts until you quit Pear or the device disconnects.";
            }
            catch (Exception)
            {
                outputs = [];
                status.Text = "Couldn’t list outputs. Check pactl and the PipeWire Pulse service.";
            }
            if (closedPanel) return;
            devices.ItemsSource = outputs.Select(d =>
                d.Name.StartsWith("pearcast-", StringComparison.Ordinal) ? "Google Cast · " + d.Label :
                AirPlay.Receiver(d) ? "AirPlay · " + d.Label : d.Network ? "Network · " + d.Label : d.Label)
                .Prepend("System default").ToArray();
            devices.SelectedIndex = prior != null && outputs.Contains(prior) ? outputs.IndexOf(prior) + 1 :
                spatial.Output is { } active ? outputs.IndexOf(active) + 1 : 0;
            busy = false;
            Update();
        }
        async void Apply()
        {
            if (busy || closedPanel || closing || spatialBusy) return;
            var target = Choice();
            busy = spatialBusy = true;
            spatialChanged?.Invoke();
            status.Text = "Switching audio…";
            try
            {
                await spatial.SelectOutput(target);
                if (cast != null) CloseCast();
                if (closedPanel || closing) return;
                status.Text = "Selected " + (target?.Label ?? "the system default") + " for this session.";
            }
            catch (Exception)
            {
                status.Text = "Couldn’t switch devices. Check the connection and refresh the list.";
                if (closedPanel) Toast(status.Text);
            }
            finally
            {
                busy = spatialBusy = false;
                if (!closing) spatialChanged?.Invoke();
            }
        }
    }
}
