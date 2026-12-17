// SPDX-License-Identifier: GPL-3.0-only
using System.IO.Compression;
using System.Text;
using PearMusic;

internal static class CiderPackageTests
{
    private const string Yaml = """
        ce_prefix: jukebox
        identifier: org.example.jukebox
        pluginKitVersion: "4"
        name: 'Jukebox'
        description: Play music
          on your own terms.
        version: 1.2.3
        author: Example
        repo: https://invalid.example/fixture
        entry:
          plugin.js:
            type: main
        """;
    private static readonly byte[] Code = "export default {setup() { throw new Error('must not run'); }}"u8.ToArray();

    private static MemoryStream Zip(params (string Name, byte[] Data)[] files)
    {
        var stream = new MemoryStream();
        using (var zip = new ZipArchive(stream, ZipArchiveMode.Create, leaveOpen: true))
        {
            foreach (var (path, data) in files)
            {
                var entry = zip.CreateEntry(path);
                if (path == "link") entry.ExternalAttributes = unchecked((int)0xa1ff0000);
                using var item = entry.Open();
                item.Write(data);
            }
        }
        stream.Position = 0;
        return stream;
    }

    internal static void Run()
    {
        static void Reject(Action action)
        {
            try { action(); throw new Exception("Accepted an invalid Cider package."); }
            catch (InvalidDataException) { }
        }
        var manifest = Encoding.UTF8.GetBytes(Yaml);
        using var wrapped = Zip(("org.example.jukebox/", []), ("org.example.jukebox/plugin.yml", manifest),
            ("org.example.jukebox/plugin.js", Code), ("org.example.jukebox/media/song.wav", [0xff, 0x42]));
        var p = CiderPackage.Parse(wrapped);
        if (!wrapped.CanRead || p.Id != "org.example.jukebox" || p.Name != "Jukebox" || p.Main != "plugin.js" ||
            p.Version != "1.2.3" || p.Author != "Example" || p.Description != "Play music on your own terms." ||
            !p.Files[p.Main].SequenceEqual(Code) || p.Files["media/song.wav"][1] != 0x42)
            throw new Exception("Wrapped Cider package metadata or file mismatch.");
        using var flat = new MemoryStream();
        p.Write(flat);
        flat.Position = 0;
        var saved = CiderPackage.Parse(flat);
        if (!flat.CanRead || saved.Files.Count != 3 || !saved.Files["plugin.js"].SequenceEqual(Code))
            throw new Exception("Cider package round trip lost a file.");
        using var json = Zip(("plugin.json", """
            {"identifier":"org.test","name":"音楽","entry":{"assets/main.mjs":{"type":"main"}}}
            """u8.ToArray()), ("assets/main.mjs", Code));
        if (CiderPackage.Parse(json) is not { Main: "assets/main.mjs", Name: "音楽" }) throw new Exception("JSON Cider entry");

        using var project = Zip(("repo/src/assets/plugin.yml", manifest), ("repo/development.txt", Code),
            ("repo/dist/org.example/plugin.yml", manifest), ("repo/dist/org.example/plugin.js", Code),
            ("repo/dist/org.example/.env", "secret"u8.ToArray()), ("repo/dist/org.example/assets/file.css", [1]),
            ("__MACOSX/repo/dist/._plugin.yml", Code));
        var build = CiderPackage.Parse(project);
        if (!build.Files.Keys.Order().SequenceEqual(["assets/file.css", "plugin.js", "plugin.yml"]))
            throw new Exception("ZIP import must include only the compiled dist build.");
        using var separate = Zip(("dist/one/plugin.yml", manifest), ("dist/one/plugin.js", Code),
            ("dist/two/plugin.yml", manifest), ("dist/two/plugin.js", Code));
        Reject(() => CiderPackage.Parse(separate));
        using var prefixed = Zip(("./", []), ("./Plugin/plugin.yml", """
            identifier: org.example.bundle
            name: 'Ann''s #1' # inline comment
            author: "Release #3" # publisher
            entry: { "./main.mjs": { type: main } }
            """u8.ToArray()), ("./Plugin/main.mjs", Code), ("./.DS_Store", [1]));
        if (CiderPackage.Parse(prefixed) is not { Name: "Ann's #1", Author: "Release #3", Main: "main.mjs" })
            throw new Exception("Prefixed archive, quoted metadata and inline YAML entry.");
        using var nested = Zip(("bundle/build/package/plugin.json", """
            {"identifier":"example","name":"Module","main":"./main.mjs"}
            """u8.ToArray()), ("bundle/build/package/main.mjs", Code));
        if (CiderPackage.Parse(nested).Main != "main.mjs") throw new Exception("Nested package entry");
        using var doubleEntry = Zip(("plugin.json", """
            {"identifier":"example","name":"Module","main":"plugin.js","entry":"plugin.js"}
            """u8.ToArray()), ("plugin.js", Code));
        Reject(() => CiderPackage.Parse(doubleEntry));
        using var prefixedEscape = Zip(("./plugin.yml", manifest), ("./plugin.js", Code), ("./../bad.js", Code));
        Reject(() => CiderPackage.Parse(prefixedEscape));
        CiderPackageModuleTests.Run();

        foreach (string bad in new[] { "../x", "dir/../../x", "dir\\x", "C:/x", "/file", "./x", "x//y",
            "%2e%2e/x", "x\u202ey", "link", "plugin.js/a", "plugin.js", "PLUGIN.JS", "plugin.yaml", "folder/plugin.yml" })
        {
            using var input = Zip(("plugin.yml", manifest), ("plugin.js", Code), (bad, Code));
            Reject(() => CiderPackage.Parse(input));
        }
        foreach (string bad in new[] { Yaml + "\nname: duplicate", Yaml.Replace("org.example", "./../path"),
            Yaml.Replace("plugin.js", "../plugin.js"), Yaml.Replace("main", "other"), Yaml.Replace("'Jukebox'", "!!js"),
            Yaml.Replace("name:", "other:"), Yaml.Replace("plugin.js", "missing.js") })
        {
            using var input = Zip(("plugin.yml", Encoding.UTF8.GetBytes(bad)), ("plugin.js", Code));
            Reject(() => CiderPackage.Parse(input));
        }
        using var many = Zip(Enumerable.Range(0, 513).Select(i => (i.ToString(), Code)).ToArray());
        Reject(() => CiderPackage.Parse(many));
        using var oversized = Zip(("plugin.yaml", manifest), ("plugin.js", new byte[4 * 1024 * 1024 + 1]));
        Reject(() => CiderPackage.Parse(oversized));
        using var invalid = Zip(("plugin.yml", manifest), ("plugin.js", [0xff]));
        Reject(() => CiderPackage.Parse(invalid));
        using var broken = new MemoryStream("invalid"u8.ToArray());
        Reject(() => CiderPackage.Parse(broken));

        var folder = Directory.CreateTempSubdirectory();
        try
        {
            string PathFor(string name) => Path.Combine(folder.FullName, name);
            var dist = Directory.CreateDirectory(PathFor("dist/org.example"));
            File.WriteAllText(Path.Combine(dist.FullName, "plugin.yml"), Yaml);
            File.WriteAllBytes(Path.Combine(dist.FullName, "plugin.js"), Code);
            File.WriteAllText(PathFor("private.txt"), "ignore development files");
            if (CiderPackage.FromFolder(folder.FullName).Files.Count != 2 ||
                CiderPackage.FromFolder(PathFor("dist")).Main != "plugin.js") throw new Exception("Vite project folder");
            if (OperatingSystem.IsLinux())
            {
                var other = Directory.CreateDirectory(PathFor("source"));
                Directory.CreateSymbolicLink(Path.Combine(other.FullName, "dist"), dist.FullName);
                Reject(() => CiderPackage.FromFolder(other.FullName));
                other.Delete(true);
            }
            Directory.Delete(PathFor("dist"), true);
            File.Delete(PathFor("private.txt"));
            File.WriteAllText(PathFor("plugin.yaml"), Yaml.Replace("type: main", "type: \"main\""));
            File.WriteAllBytes(PathFor("plugin.js"), Code);
            File.WriteAllText(PathFor(".env"), "ignored");
            if (CiderPackage.FromFolder(folder.FullName).Files.Count != 2) throw new Exception("Cider folder import");
            if (OperatingSystem.IsLinux())
            {
                File.CreateSymbolicLink(PathFor("symlink"), PathFor("plugin.js"));
                Reject(() => CiderPackage.FromFolder(folder.FullName));
            }
        }
        finally { folder.Delete(true); }
    }
}
