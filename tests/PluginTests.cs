// SPDX-License-Identifier: GPL-3.0-only
using System.Text;
using PearMusic;

internal static class PluginTests
{
    internal static void Run()
    {
        if (CommandPlugin.Bundled.Length != 2 || CommandPlugin.Bundled.Select(x => x.Id).Distinct().Count() != 2)
            throw new Exception("Missing bundled plugins");
        if (!CommandPlugin.Rehearsal.Commands.Take(3).Select(c => c.Action).SequenceEqual(["mark", "loop", "clear"]))
            throw new Exception("Keyboard bindings no longer match rehearsal commands.");
        foreach (var p in CommandPlugin.Bundled)
        {
            using var stream = new MemoryStream(p.Export());
            var copy = CommandPlugin.Read(stream).GetAwaiter().GetResult();
            if (copy.Id != p.Id || !copy.Commands.SequenceEqual(p.Commands)) throw new Exception("Plugin roundtrip");
        }
        const string valid = """
            {"format":1,"name":"Custom","id":"example","description":"Practice","commands":[{"title":"More","action":"sleep","value":55}]}
            """;
        var ok = CommandPlugin.Parse(Encoding.UTF8.GetBytes(valid));
        if (ok.Commands.Single().Value != 55) throw new Exception("Custom sleep");
        foreach (string bad in new[] {
            valid.Replace("example", "../etc"), valid.Replace("sleep", "exec"), valid.Replace("sleep", "speed"),
            valid.Replace("55", "1e400"), valid.Replace("55", "0"), valid.Replace("55", "181"), valid.Replace("55", "3.5"),
            valid.Replace("55", "null"), valid.Replace("55", "55,\"url\":\"bad\""),
            valid.Replace("55", "55,\"value\":40"), valid.Replace("sleep", "copy"),
            valid.Replace("Custom", "name\\nname"), valid.Replace("\"format\":1", "\"format\":2"),
            valid.Replace("\"commands\":[", "\"commands\":[null,"), valid + new string(' ', CommandPlugin.MaxBytes)
        })
        {
            try { CommandPlugin.Parse(Encoding.UTF8.GetBytes(bad)); throw new Exception("Invalid plugin accepted"); }
            catch (InvalidDataException) { }
        }
        var format = new CommandPlugin.Item("share", "copy", Text: "{title} by {artist} at {time}");
        if (format.Render("{artist}", "A", "", "0:03", "") != "{artist} by A at 0:03") throw new Exception("Expanded user text");
        var loop = new PhraseLoop("p", "track", 4);
        if (loop.Rewind(9, 0) || loop.SetEnd(5) || !loop.SetEnd(8) || loop.Rewind(7, 500) ||
            !loop.Rewind(8, 1000) || loop.Rewind(9, 1500) || !loop.Rewind(8, 5000))
            throw new Exception("Invalid phrase boundary or repeated seek");
    }
}
