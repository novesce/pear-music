// SPDX-License-Identifier: GPL-3.0-only
using System.Text;
using System.Text.Json.Nodes;
using PearMusic;

internal static class CiderStoreTests
{
    private static CiderPackage Package(string id)
    {
        var files = new Dictionary<string, byte[]>
        {
            ["plugin.json"] = Encoding.UTF8.GetBytes($$"""{"identifier":"{{id}}","name":"Mock","version":"1.0"}"""),
            ["plugin.js"] = "export default {setup(){}}"u8.ToArray(),
            ["test/room.wav"] = "not audio"u8.ToArray()
        };
        return new CiderPackage(id, "Mock", "1.0", "", "", "plugin.js", files);
    }

    private static void Reject(Action attempt)
    {
        try { attempt(); }
        catch (Exception e) when (e is InvalidDataException or IOException) { return; }
        throw new Exception("Invalid Cider store action succeeded.");
    }

    internal static void Run()
    {
        var temp = Directory.CreateTempSubdirectory();
        try
        {
            string root = Path.Combine(temp.FullName, "plugins");
            var store = new CiderStore(root);
            var first = store.Install(Package("org.example.audio"));
            var reopened = new CiderStore(root);
            if (!reopened.List().Single().Impulses.SequenceEqual(["test/room.wav"]) ||
                !store.Read(first).Files.ContainsKey("plugin.js") || store.Config(first).Count > 0)
                throw new Exception("Cider package storage failed.");
            Reject(() => store.Install(Package("ORG.EXAMPLE.AUDIO")));
            Reject(() => store.Install(Package("../unsafe")));
            Reject(() => store.Remove(first with { Generation = "../unsafe" }));
            Reject(() => store.Read(first with { Id = "../unsafe" }));
            Reject(() => store.ImportImpulse(first, "../hidden.wav").GetAwaiter().GetResult());
            Reject(() => store.ImportImpulse(first, "test/room.wav").GetAwaiter().GetResult());
            var second = store.Install(Package("org.example.b"));
            store.SaveConfig(first, new JsonObject { ["mode"] = "slow" });
            Reject(() => store.SaveConfig(first, new JsonObject { ["mode"] = new string('x', 32769) }));
            if (reopened.Config(first)["mode"]?.ToString() != "slow" || store.Config(second).Count != 0)
                throw new Exception("Plugin settings escaped their scope.");
            store.Remove(first);
            Reject(() => store.Config(first));
            Reject(() => store.SaveConfig(first, new JsonObject()));
            if (Directory.EnumerateFiles(root, "*.json").Any() || store.List().Length != 1)
                throw new Exception("Cider removal left settings behind.");
            if (OperatingSystem.IsLinux())
            {
                var link = Path.Combine(temp.FullName, "link");
                Directory.CreateSymbolicLink(link, root);
                Reject(() => new CiderStore(link).Install(Package("org.test.link")));
                string archive = Directory.EnumerateFiles(root, "*.zip").Single();
                string target = Path.Combine(temp.FullName, "outside");
                File.WriteAllText(target, "original");
                string settings = Path.ChangeExtension(archive, ".json");
                File.CreateSymbolicLink(settings, target);
                Reject(() => store.Config(second));
                Reject(() => store.SaveConfig(second, new JsonObject()));
                File.Delete(settings);
                File.Delete(archive);
                File.CreateSymbolicLink(archive, target);
                Reject(() => store.Read(second));
                Reject(() => store.Remove(second));
                if (File.ReadAllText(target) != "original") throw new Exception("Plugin storage followed a symlink.");
                File.Delete(archive);
                store.Install(Package("org.example.b"));
            }
            for (int i = 1; i < 12; ++i) store.Install(Package("org.example.p" + i));
            Reject(() => store.Install(Package("org.example.limit")));
            if (store.List().Length != 12 || Directory.EnumerateFiles(root, "*.tmp").Any())
                throw new Exception("Cider plugin count or atomicity failed.");
        }
        finally { temp.Delete(recursive: true); }
    }
}
