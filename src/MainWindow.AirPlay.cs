// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private Process? airPlay;
    private bool preparingAirPlay;
    private string airPlayError = "";
    private event Action? airPlayChanged;

    private async void StartAirPlay()
    {
        if (closing || preparingAirPlay || airPlay != null) return;
        preparingAirPlay = true;
        airPlayError = "";
        airPlayChanged?.Invoke();
        try
        {
            var command = await AirPlay.Prepare();
            if (closing) return;
            airPlay = Process.Start(command) ?? throw new IOException();
            _ = MonitorAirPlay(airPlay);
        }
        catch (InvalidOperationException e) { airPlayError = e.Message; }
        catch (Exception) { airPlayError = AirPlay.Dependencies; }
        finally
        {
            preparingAirPlay = false;
            if (!closing) airPlayChanged?.Invoke();
        }
    }

    private async Task MonitorAirPlay(Process child)
    {
        try
        {
            await AirPlay.Monitor(child.StandardOutput, child.StandardError);
        }
        catch (Exception) { /* Stopping discovery closes both pipes. */ }
        if (closing || child != airPlay) return;
        airPlayError = AirPlay.Dependencies;
        StopAirPlay();
    }

    private void StopAirPlay()
    {
        var child = airPlay;
        airPlay = null;
        if (child == null) return;
        try { if (!child.HasExited) child.Kill(); }
        catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception) { }
        child.Dispose();
        if (!closing) airPlayChanged?.Invoke();
    }
}
