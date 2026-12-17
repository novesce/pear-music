// SPDX-License-Identifier: GPL-3.0-only
using System.Text;
using System.Text.Json.Nodes;
using PearMusic;

internal static class CiderPackageModuleTests
{
    private static readonly byte[] Main = """
        import {addMainMenuEntry} from '@ciderapp/pluginkit';
        import {label} from './chunks/page.mjs';
        import /* comment */ './chunks/register.js';
        import './chunks/untouched.js';
        export function suffix() { return '!'; }
        export default {identifier:'org.test.split', async setup() {
            const {title} = await import(/* vite */ "./chunks/lazy.js");
            addMainMenuEntry({label:label + title + window.punctuation, onClick() {}});
        }};
        """u8.ToArray();

    internal static void Run()
    {
        const string literals = """
            // import './register.js'
            /* from './register.js' */
            const words = "import('./register.js')";
            const pattern = /import('.\/register.js')/;
            const template = `import('./register.js')`;
            const nested = `example ${`import('./register.js')`}`;
            const skip = obj => obj.import('./register.js');
            const computed = suffix => import('./register.js' + suffix);
            const outside = () => import('../../chunks/register.js');
            const unresolved = () => import('./absent.js');
            const external = () => import('https://invalid.example/register.js');
            """;
        var package = new CiderPackage("org.test.split", "Split plugin", "1", "Test", "", "plugin.js",
            new Dictionary<string, byte[]>
            {
                ["plugin.js"] = Main,
                ["chunks/page.mjs"] = "export { label } from '../shared.js';"u8.ToArray(),
                ["shared.js"] = "export const label = 'Local ';"u8.ToArray(),
                ["chunks/register.js"] = "window.punctuation = '!';"u8.ToArray(),
                ["chunks/lazy.js"] = "import {suffix} from '../plugin.js'; export const title = 'modules' + suffix();"u8.ToArray(),
                ["chunks/untouched.js"] = Encoding.UTF8.GetBytes(literals),
                ["unused.js"] = "import './hidden.js';"u8.ToArray(),
                ["hidden.js"] = "throw new Error('unreachable');"u8.ToArray(),
                ["meta.json"] = "{}"u8.ToArray()
            });
        string init = CiderSession.Bootstrap(package, new(), new());
        var bootstrap = JsonNode.Parse(init)!["pear"]!;
        var map = bootstrap["modules"]!.AsObject();
        var files = bootstrap["files"]!.AsObject();
        string Script(string path)
        {
            string uri = files[path]!.GetValue<string>();
            return Encoding.UTF8.GetString(Convert.FromBase64String(uri[(uri.IndexOf(',') + 1)..]));
        }
        if (map.Count != 6 || !map.Select(p => (string)p.Value!).Order().SequenceEqual(
                new[] { "chunks/lazy.js", "chunks/page.mjs", "chunks/register.js", "chunks/untouched.js", "plugin.js", "shared.js" }) ||
            !Script("plugin.js").Contains("@ciderapp/pluginkit") || Script("plugin.js").Contains("./chunks/") ||
            !Script("chunks/page.mjs").Contains("@pear/bundle/") || !Script("chunks/lazy.js").Contains("@pear/bundle/") ||
            Script("chunks/untouched.js") != literals || !package.Files["plugin.js"].SequenceEqual(Main))
            throw new Exception("Cider package imports lost a dependency or modified unrelated data.");
        if (Environment.GetEnvironmentVariable("PEAR_TEST_CIDER") == "1") Isolated(init).GetAwaiter().GetResult();
    }

    // Execute only this synthetic fixture through the production sandbox.
    private static async Task Isolated(string init)
    {
        using var session = new CiderSession();
        var ready = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var running = session.Listen(init, message =>
        {
            if ((string?)message["type"] == "error") throw new Exception("Split Cider module failed in WebKit.");
            if ((string?)message["type"] == "ready")
            {
                if (CiderProtocol.Commands(message["commands"]).Single() != "Local modules!!")
                    throw new Exception("Missing static, side-effect, re-exported or lazy Cider module.");
                ready.TrySetResult();
            }
            return Task.CompletedTask;
        });
        await await Task.WhenAny(ready.Task, running).WaitAsync(TimeSpan.FromSeconds(18));
        if (!ready.Task.IsCompletedSuccessfully) throw new Exception("Split Cider module stopped before setup.");
        session.Dispose();
        try { await running.WaitAsync(TimeSpan.FromSeconds(3)); }
        catch (Exception e) when (e is OperationCanceledException or ObjectDisposedException or IOException) { }
        Console.WriteLine("Isolated multi-file Cider module checks passed.");
    }
}
