// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using PearMusic;

// Opt-in startup check for a built third-party package. No account, stored
// plugin data, app commands, clipboard, microphone or network broker.
internal static class CiderSmoke
{
    internal static async Task Check(string path)
    {
        using var file = File.OpenRead(path);
        var plugin = CiderPackage.Parse(file);
        using var guest = new CiderSession();
        var input = JsonNode.Parse("""
            {"title":"Test song","artist":"Artist","album":"Album","id":"123","duration":215,
            "position":2,"playing":false,"speed":1,"volume":0.55,"market":"th",
            "lyrics":[{"time":1,"text":"Test"}],"queue":[]}
            """)!.AsObject();
        var init = CiderSession.Bootstrap(plugin, new(), input);
        var status = new TaskCompletionSource<int>(TaskCreationOptions.RunContinuationsAsynchronously);
        var host = guest.Listen(init, message =>
        {
            switch (CiderProtocol.Text(message["type"], 24))
            {
                case "error": status.TrySetResult(-1); break;
                case "ready":
                    var labels = CiderProtocol.Commands(message["commands"]);
                    status.TrySetResult(labels is ["Check compatibility"] ? 0 : labels.Length);
                    break;
            }
            return Task.CompletedTask;
        });
        try
        {
            var done = await Task.WhenAny(status.Task, host).WaitAsync(TimeSpan.FromSeconds(20));
            if (done != status.Task || status.Task.Result < 0) throw new Exception("Plugin startup failed.");
            Console.WriteLine($"{plugin.Id} registered {status.Task.Result} commands.");
            if (status.Task.Result == 0) throw new Exception("No compatible commands.");
        }
        finally
        {
            guest.Dispose();
            try { await host.WaitAsync(TimeSpan.FromSeconds(3)); }
            catch (Exception e) when (e is OperationCanceledException or IOException or ObjectDisposedException) { }
        }
    }
}
