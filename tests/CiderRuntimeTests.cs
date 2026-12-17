// SPDX-License-Identifier: GPL-3.0-only
using System.Text;
using System.Text.Json.Nodes;
using PearMusic;

internal static class CiderRuntimeTests
{
    internal static async Task Run()
    {
        static void Check(bool ok) { if (!ok) throw new Exception("Cider host contract"); }
        var bwrap = CiderWorker.StartInfo(":7", null);
        var args = bwrap.ArgumentList;
        Check(bwrap.FileName == "/usr/bin/bwrap" && bwrap.Environment.Count == 0 &&
            args.Contains("--unshare-all") && args.Contains("--die-with-parent") && args.Contains("--clearenv") &&
            !args.Contains("--share-net") && !args.Contains("/") && args[^1] == "--cider-worker");
        try { CiderWorker.StartInfo("host.example:0", null); throw new Exception("Remote display accepted."); }
        catch (InvalidOperationException) { }
        Check(CiderProtocol.Action("seek", JsonNode.Parse("0")));
        Check(CiderProtocol.Action("repeat", "all"));
        Check(!CiderProtocol.Action("seek", JsonNode.Parse("-1")));
        Check(!CiderProtocol.Action("volume", JsonNode.Parse("1.01")));
        Check(!CiderProtocol.Action("song", "file:///tmp/file"));
        Check(CiderProtocol.Action("save", "123") && !CiderProtocol.Action("save", "library.songs"));
        Check(!CiderProtocol.Action("speed", JsonNode.Parse("7.5")));
        Check(!CiderProtocol.Action("copy", "first\nsecond"));
        Check(!CiderProtocol.Action("shell", null) && !CiderProtocol.Action("favorites", "123"));
        Check(!CiderProtocol.Action("next", "value"));
        Check(CiderProtocol.Action("panel", "airplay") && !CiderProtocol.Action("panel", "launch"));
        var sourceQueue = JsonNode.Parse("""
            [{"id":"123","title":"Song","duration":95,"artist":"Singer","url":"private","artwork":"private","station":"private"},
             {"id":"i.private","title":"private"},{"id":"45","kind":"music-video","title":"private"},
             {"id":"124","url":"https://music.apple.com/station/private","title":"private"},
             {"id":"123","title":"Song","album":"Album","explicit":true}]
            """)!.AsArray();
        var queue = new CiderQueue(sourceQueue);
        Check(queue.Songs.Count == 2 && !queue.Songs.ToJsonString().Contains("private"));
        Check(queue.Revision == new RemoteQueue(sourceQueue).Version);
        var first = (string)queue.Songs[0]!["key"]!;
        var second = (string)queue.Songs[1]!["key"]!;
        Check(CiderProtocol.Action("queued", second) && !CiderProtocol.Action("queued", "123"));
        Check(queue.Select(sourceQueue, first) == 0 && queue.Select(sourceQueue, second) == 4);
        Check(queue.Select(sourceQueue, "123") < 0 && queue.Select(sourceQueue.DeepClone().AsArray(), second) < 0);
        Check(new CiderQueue(sourceQueue).Select(sourceQueue, first) < 0);
        Check(new CiderQueue(new JsonArray(Enumerable.Range(1, 110).Select(i =>
            new JsonObject { ["id"] = i.ToString(), ["title"] = "Song" }).ToArray())).Songs.Count == 100);
        Check(CiderProtocol.Commands(JsonNode.Parse("""[{"label":"Pause"}]""")).Single() == "Pause");
        foreach (var bad in new[] { """[{"label":true}]""", """[{"label":" "}]""", """[null]""" })
        {
            try { CiderProtocol.Commands(JsonNode.Parse(bad)); throw new Exception("Invalid command"); }
            catch (InvalidDataException) { }
        }
        var page = CiderWorker.Page("const value = '</script>';");
        Check(page.Contains("sandbox=\"allow-scripts\"") && !page.Contains("allow-same-origin") &&
            page.Contains("connect-src 'none'") && !page.Contains("value = '</script>'"));
        var source = """
            import { addMainMenuEntry, AppleMusic, useMusicKit, getURLParam, useRouter,
                ContextMenuAPI, DialogAPI, definePluginContext } from '@ciderapp/pluginkit';
            export default definePluginContext({identifier:'test.pear', ce_prefix:'demo',
                CustomElements:{ page:class extends HTMLElement {}, panel:class extends HTMLElement {} }, async setup(){
                customElements.define('demo-page', this.CustomElements.page);
                __PLUGINSYS__.PAPIInstance.addEventListener('app:ready', () => {
                    if (customElements.get('demo-panel')) addMainMenuEntry({label:'Ready',onClick() {}});
                });
                if (!customElements.get('demo-page')) throw Error('Missing declared component');
                const lyrics = document.createElement('cider-simple-lyric-view');
                lyrics.lyricsXml = '<tt xmlns="http://www.w3.org/ns/ttml"><body><p begin="1s">First</p><p begin="00:02.2"><span>Second</span></p></body></tt>';
                const list = document.createElement('cider-amqueue');
                const transport = document.createElement('cider-amplay-action');
                document.body.append(lyrics, list, transport);
                if (lyrics.querySelector('.active')?.textContent !== 'Second' ||
                    list.querySelectorAll('button').length !== 2 || useMusicKit().queue.length !== 3)
                    throw Error('Expected native player elements');
                useRouter().push({path:'/ugc/plugins/ce/cider-amtime',query:{test:'123'}});
                if (getURLParam('test') !== '123') throw Error('Expected router query');
                const confirm = DialogAPI.createConfirm('Continue?', '', {showCancel:false});
                document.querySelector('dialog[open] button').click();
                if (!await confirm) throw Error('Confirmation failed');
                let selected = false;
                ContextMenuAPI.createMenu(({actionItem}) => [actionItem('Test', () => { selected = true; })]).show();
                document.querySelector('dialog[open] button').click();
                if (!selected) throw Error('Menu failed');
                addMainMenuEntry({label:'Pause', onClick:()=>AppleMusic.pause()});
                addMainMenuEntry({label:'Copy', onClick:()=>navigator.clipboard.writeText(AppleMusic.nowPlayingItem.attributes.name)});
                addMainMenuEntry({label:'Queued', onClick:()=>list.querySelectorAll('button')[1].click()});
                addMainMenuEntry({label:'Play', onClick:()=>transport.querySelector('button').click()});
            }});
            """;
        var package = new CiderPackage("test.pear", "Example", "1", "Test", "", "plugin.js",
            new Dictionary<string, byte[]> { ["plugin.js"] = Encoding.UTF8.GetBytes(source), ["test.wav"] = [21, 22] });
        var init = CiderSession.Bootstrap(package, new(), new(){ ["title"] = "Initial", ["id"] = "123",
            ["queue"] = queue.Songs, ["position"] = 3 });
        Check(init.Contains("data:text/javascript;base64,") && !init.Contains("data:audio"));
        if (Environment.GetEnvironmentVariable("PEAR_TEST_CIDER") != "1") return;

        using var session = new CiderSession();
        var finished = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var task = session.Listen(init, message =>
        {
            switch ((string?)message["type"])
            {
                case "ready":
                    Check(CiderProtocol.Commands(message["commands"]).SequenceEqual(["Pause", "Copy", "Queued", "Play", "Ready"]));
                    session.Send(new { type = "run", index = 0 });
                    break;
                case "action" when (string?)message["action"] == "pause":
                    session.Send(new { type = "state", state = new { title = "New track", id = "124" } });
                    session.Send(new { type = "run", index = 1 });
                    break;
                case "action" when (string?)message["action"] == "copy":
                    Check((string?)message["value"] == "New track");
                    session.Send(new { type = "run", index = 2 });
                    break;
                case "action" when (string?)message["action"] == "queued":
                    Check((string?)message["value"] == second);
                    session.Send(new { type = "run", index = 3 });
                    break;
                case "action" when (string?)message["action"] == "toggle":
                    finished.TrySetResult();
                    break;
                case "error": throw new Exception("Sandboxed PluginKit setup failed");
            }
            return Task.CompletedTask;
        });
        await await Task.WhenAny(finished.Task, task).WaitAsync(TimeSpan.FromSeconds(18));
        Check(finished.Task.IsCompletedSuccessfully);
        session.Dispose();
        try { await task.WaitAsync(TimeSpan.FromSeconds(3)); }
        catch (Exception e) when (e is OperationCanceledException or ObjectDisposedException or IOException) { }
        Console.WriteLine("Isolated WebKitGTK Cider plugin checks passed.");
    }
}
