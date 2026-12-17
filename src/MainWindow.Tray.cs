// SPDX-License-Identifier: GPL-3.0-only
using Avalonia;
using Avalonia.Controls;
using Avalonia.Threading;
using Tmds.DBus;

namespace PearMusic;

[DBusInterface("org.kde.StatusNotifierWatcher")]
internal interface ITrayWatcher : IDBusObject
{
    Task<object> GetAsync(string property);
}

internal sealed partial class MainWindow
{
    private TrayIcon? tray;
    private Action? refreshTray;
    private WindowState beforeMinimize;
    private int minimizeGeneration;

    private void InitializeTray()
    {
        if (tray != null || Address.Session is not { Length: > 0 }) return;
        try
        {
            var menu = new NativeMenu();
            NativeMenuItem Item(string title, Action action)
            {
                var item = new NativeMenuItem(title);
                item.Click += (_, _) => Dispatcher.UIThread.Post(() => { if (!closing) action(); });
                menu.Items.Add(item);
                return item;
            }
            Item("Show Pear Music", RestoreFromTray);
            var miniItem = Item("Mini player", () => { RestoreFromTray(); Mini(); });
            menu.Items.Add(new NativeMenuItemSeparator());
            Item("Previous", () => Advance(true));
            var transport = Item("Play", Toggle);
            Item("Next", () => Advance());
            menu.Items.Add(new NativeMenuItemSeparator());
            Item("Quit Pear Music", Close);

            void UpdateMenu()
            {
                miniItem.Header = mini ? "Full player" : "Mini player";
                transport.Header = playing || loading ? "Pause" : "Play";
            }
            // Some Linux panels cache the menu without sending NeedsUpdate.
            refreshTray = UpdateMenu;
            playbackChanged += UpdateMenu;
            tray = new TrayIcon { Icon = base.Icon, ToolTipText = "Pear Music", Menu = menu };
            tray.Clicked += (_, _) => Dispatcher.UIThread.Post(RestoreFromTray);
            tray.IsVisible = true;
            beforeMinimize = WindowState;
            PropertyChanged += OnTrayWindowChanged;
        }
        catch (Exception)
        {
            // Playback and the normal taskbar entry work without a tray.
            DisposeTray();
        }
    }

    private void RestoreFromTray()
    {
        if (closing || tray == null) return;
        ShowInTaskbar = true;
        if (WindowState == WindowState.Minimized) WindowState = beforeMinimize;
        Activate();
    }

    private void OnTrayWindowChanged(object? sender, AvaloniaPropertyChangedEventArgs e)
    {
        if (closing) return;
        if (e.Property == MinWidthProperty) refreshTray?.Invoke();
        if (e.Property != WindowStateProperty) return;
        int generation = ++minimizeGeneration;
        if (WindowState != WindowState.Minimized)
        {
            beforeMinimize = WindowState;
            ShowInTaskbar = true;
        }
        else if (Flag(prefs, "minimizeToTray")) _ = CheckTrayAsync(generation);
    }

    // TrayIcon.IsVisible expresses intent, not confirmation from the desktop.
    // Keep the minimized window accessible if the panel exits or never registered us.
    private async Task CheckTrayAsync(int generation)
    {
        bool Current() => !closing && generation == minimizeGeneration && WindowState == WindowState.Minimized;
        try
        {
            var watcher = Connection.Session.CreateProxy<ITrayWatcher>("org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher");
            string prefix = $"org.kde.StatusNotifierItem-{Environment.ProcessId}-";
            while (Current() && Flag(prefs, "minimizeToTray"))
            {
                var host = watcher.GetAsync("IsStatusNotifierHostRegistered");
                var items = watcher.GetAsync("RegisteredStatusNotifierItems");
                await Task.WhenAll(host, items).WaitAsync(TimeSpan.FromSeconds(2));
                if (!Current() || host.Result is not true || items.Result is not string[] registered ||
                    !registered.Any(name => name.StartsWith(prefix, StringComparison.Ordinal))) break;
                ShowInTaskbar = false;
                await Task.Delay(TimeSpan.FromSeconds(5));
            }
        }
        catch (Exception) { /* No watcher, or the desktop stopped responding. */ }
        finally { if (Current()) ShowInTaskbar = true; }
    }

    private void DisposeTray()
    {
        ++minimizeGeneration;
        PropertyChanged -= OnTrayWindowChanged;
        playbackChanged -= refreshTray;
        refreshTray = null;
        tray?.Dispose();
        tray = null;
    }
}
