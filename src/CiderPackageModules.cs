// SPDX-License-Identifier: GPL-3.0-only
using System.Text;

namespace PearMusic;

// A data: module has no hierarchical base for ./chunk.js. Give each
// packaged module a short import-map name. The archive remains byte-for-byte
// untouched and cycles do not require recursively inlining dependencies.
internal static class CiderPackageModules
{
    private static readonly UTF8Encoding Utf8 = new(false, true);

    internal static Dictionary<string, string> Link(CiderPackage package, Dictionary<string, string> files)
    {
        var names = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var path in package.Files.Keys)
            if (Path.GetExtension(path).ToLowerInvariant() is ".js" or ".mjs" && files.ContainsKey(path))
                names[path] = "@pear/bundle/" + names.Count;
        if (names.Count <= 1) return [];
        var imports = new Dictionary<string, string>();
        // Only scan modules reachable from the declared entry, including
        // lazy chunks. Unrelated scripts stay ordinary package assets.
        var pending = new Queue<string>();
        var discovered = new HashSet<string>(StringComparer.Ordinal) { package.Main };
        pending.Enqueue(package.Main);
        while (pending.TryDequeue(out var path))
        {
            var bytes = package.Files[path];
            if (bytes.AsSpan().IndexOf("import"u8) < 0 && bytes.AsSpan().IndexOf("from"u8) < 0) continue;
            string code;
            try { code = Utf8.GetString(bytes); }
            catch (DecoderFallbackException) { continue; }
            var linked = Rewrite(code, path, names, imports);
            if (linked != null)
            {
                files[path] = "data:text/javascript;base64," + Convert.ToBase64String(Utf8.GetBytes(linked));
                foreach (var dependency in imports.Values)
                    if (discovered.Add(dependency)) pending.Enqueue(dependency);
            }
        }
        return imports;
    }

    // Match exact package keys only. This is URL-like path resolution over
    // an in-memory dictionary, never an OS path, URL request or package lookup.
    private static string? Resolve(string source, ReadOnlySpan<char> request)
    {
        if (request.Length is 0 or > 512 || !(request.StartsWith("./") || request.StartsWith("../") ||
            request.StartsWith("/") && !request.StartsWith("//"))) return null;
        var path = request[0] == '/' ? [] : source.Split('/').SkipLast(1).ToList();
        foreach (var segment in request.TrimStart('/').ToString().Split('/'))
        {
            if (segment == ".") continue;
            if (segment == "..")
            {
                if (path.Count == 0) return null;
                path.RemoveAt(path.Count - 1);
            }
            else if (segment.Length == 0) return null;
            else path.Add(segment);
        }
        return string.Join('/', path);
    }

    private enum Expect { None, Import, From, Dynamic }

    // Only rewrite literal ES module specifiers. In particular, never edit
    // unrelated string data, comments, template text, or computed imports.
    private static string? Rewrite(string code, string path, Dictionary<string, string> names,
        Dictionary<string, string> imports)
    {
        int copied = 0, replacements = 0, braces = 0;
        var templates = new Stack<int>();
        StringBuilder? result = null;
        bool expression = true, template = false, member = false;
        var expect = Expect.None;
        int i = 0;
        while (i < code.Length)
        {
            char c = code[i++];
            char next = i < code.Length ? code[i] : '\0';
            if (template)
            {
                if (c == '\\') i++;
                else if (c == '`') { template = false; expression = false; }
                else if (c == '$' && next == '{')
                {
                    if (templates.Count >= 256) throw new InvalidDataException("Cider module templates are too deeply nested.");
                    templates.Push(++braces);
                    i++;
                    template = false;
                    expression = true;
                }
                continue;
            }
            if (char.IsWhiteSpace(c) || c == '\uFEFF') continue;
            if (c == '/' && next == '/')
            {
                while (i < code.Length && code[i] is not ('\n' or '\r' or '\u2028' or '\u2029')) i++;
                continue;
            }
            if (c == '/' && next == '*')
            {
                int end = code.IndexOf("*/", i + 1, StringComparison.Ordinal);
                if (end < 0) return null;
                i = end + 2;
                continue;
            }
            var prior = expect;
            expect = Expect.None;
            bool property = member;
            member = c == '.';
            if (c == '`') { template = true; continue; }
            if (c == '/' && expression)
            {
                bool bracket = false;
                while (i < code.Length)
                {
                    char part = code[i++];
                    if (part == '\\') i++;
                    else if (part == '[') bracket = true;
                    else if (part == ']') bracket = false;
                    else if (part == '/' && !bracket) break;
                    else if (part is '\r' or '\n') break;
                }
                expression = false;
                continue;
            }
            if (c is '\'' or '"')
            {
                int start = i;
                while (i < code.Length && code[i] != c) i += code[i] == '\\' ? 2 : 1;
                if (i >= code.Length) return null;
                var literal = code.AsSpan(start, i++ - start);
                expression = false;
                if (prior == Expect.None) continue;
                if (prior == Expect.Dynamic)
                {
                    var tail = code.AsSpan(i).TrimStart();
                    if (tail.IsEmpty || tail[0] is not (')' or ',')) continue;
                }
                var target = Resolve(path, literal);
                if (target == null || !names.TryGetValue(target, out string? name)) continue;
                if (++replacements > 8192) throw new InvalidDataException("Too many imports in this Cider module.");
                imports[name] = target;
                result ??= new StringBuilder(code.Length);
                result.Append(code, copied, start - copied).Append(name);
                copied = i - 1;
                continue;
            }
            if (Identifier(c))
            {
                int start = i - 1;
                while (i < code.Length && Identifier(code[i])) i++;
                var word = code.AsSpan(start, i - start);
                if (!property)
                    expect = word switch { "import" => Expect.Import, "from" => Expect.From, _ => Expect.None };
                expression = word is "return" or "throw" or "case" or "typeof" or "void" or "yield" or "await" or "else";
                continue;
            }
            if (c == '(' && prior == Expect.Import) expect = Expect.Dynamic;
            if (c == '{') braces++;
            if (c == '}')
            {
                if (templates.TryPeek(out int depth) && depth == braces) { templates.Pop(); template = true; }
                braces--;
            }
            expression = c is not (')' or ']' or '}' or '.');
        }
        return result?.Append(code, copied, code.Length - copied).ToString();
    }

    private static bool Identifier(char c) => char.IsLetterOrDigit(c) || c is '_' or '$';
}
