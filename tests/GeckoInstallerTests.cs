// SPDX-License-Identifier: GPL-3.0-only
namespace PearMusic;

internal static class GeckoInstallerTests
{
    private static void Check(bool value, string detail)
    {
        if (!value) throw new Exception("Private runtime check failed: " + detail);
    }

    internal static void Run()
    {
        const string archive = "firefox-172.0a1.en-US.linux-x86_64.tar.xz";
        const string link = "href=\"/pub/firefox/nightly/latest-mozilla-central/" + archive + "\"";
        Check(GeckoInstaller.ArchiveName("<a " + link + ">Nightly</a>") == archive, "select Linux x64");
        foreach (string invalid in new[] { link.Replace("linux-x86_64", "linux-aarch64"),
            link.Replace("172.0a1", "../172.0a1"), link.Replace("tar.xz", "tar.xz.asc"),
            link.Replace("/pub", "https://example.org/pub"), link.Replace("172.0a1", "172.0") })
        {
            try { GeckoInstaller.ArchiveName(invalid); throw new Exception("Unexpected archive accepted."); }
            catch (IOException) { }
        }

        const string primary = "14F26682D0916CDD81E37B6D61B7B526D98F0353";
        const string sub = "827E658608679618CD349F93678E455D76767AA3";
        const string status = "[GNUPG:] NEWSIG\n[GNUPG:] KEYEXPIRED 1684354261\n[GNUPG:] GOODSIG 678E455D76767AA3 Test\n" +
            "[GNUPG:] VALIDSIG " + sub + " 2026-12-16 1797419323 0 4 0 1 10 00 " + primary + "\n";
        Check(GeckoInstaller.ValidSignature(status), "Mozilla release and current signer");
        foreach (string invalid in new[] { "", status.Replace(primary, sub), status.Replace(sub, primary),
            status.Replace(" 10 00 ", " 2 00 "), status.Replace("VALIDSIG", "GOODSIG"), status + status,
            status + "[GNUPG:] REVKEYSIG bad", status + "[GNUPG:] EXPSIG bad", status + "[GNUPG:] EXPKEYSIG bad" })
            Check(!GeckoInstaller.ValidSignature(invalid), "untrusted or expired signature status");

        var temp = Directory.CreateTempSubdirectory();
        try
        {
            string ini = Path.Combine(temp.FullName, "application.ini");
            const string nightly = "RemotingName=firefox-nightly\nBuildID=20261201000000\n";
            File.WriteAllText(ini, nightly);
            Check(GeckoInstaller.ReadBuild(temp.FullName) == null, "incomplete installation");
            File.WriteAllText(Path.Combine(temp.FullName, "firefox"), "");
            Check(GeckoInstaller.ReadBuild(temp.FullName) == "20261201000000", "installed build");
            File.WriteAllText(ini, nightly.Replace("202612", "202699"));
            Check(GeckoInstaller.ReadBuild(temp.FullName) == null, "invalid timestamp");
            File.WriteAllText(ini, nightly.Replace("-nightly", ""));
            Check(GeckoInstaller.ReadBuild(temp.FullName) == null, "wrong channel");
            if (OperatingSystem.IsLinux())
                CheckDownloads(temp.FullName, nightly, archive, link).GetAwaiter().GetResult();
        }
        finally { temp.Delete(true); }
    }

    // Only the listing and metadata are served. Stop the signed archive
    // path at its first request, before it could launch any external tool.
    private sealed class Release(string listing, string? metadata) : HttpMessageHandler
    {
        internal readonly List<string> Requests = [];
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            const string source = "https://archive.mozilla.org/pub/firefox/nightly/latest-mozilla-central/";
            string url = request.RequestUri!.AbsoluteUri;
            Check(request.Method == HttpMethod.Get && url.StartsWith(source, StringComparison.Ordinal), "official source");
            var name = url[source.Length..];
            Requests.Add(name);
            string? content = name == "" ? listing : name.EndsWith(".json", StringComparison.Ordinal) ? metadata : null;
            return Task.FromResult(content == null ? new HttpResponseMessage(System.Net.HttpStatusCode.NotFound) :
                new HttpResponseMessage { Content = new StringContent(content) });
        }
    }

    private static async Task CheckDownloads(string root, string ini, string archive, string listing)
    {
        const string metadata = """
            {"buildid":"20261201000000","moz_app_name":"firefox","moz_app_version":"172.0a1",
             "moz_update_channel":"nightly","moz_pkg_platform":"linux-x86_64"}
            """;
        string description = archive.Replace(".tar.xz", ".json");
        var current = Directory.CreateDirectory(Path.Combine(root, "current")).FullName;
        File.WriteAllText(Path.Combine(current, "application.ini"), ini);
        foreach (var body in new string?[] { "unused", null, metadata, "{", "[]", metadata + new string(' ', 17000),
            metadata.Replace("20261201", "20261202"), metadata.Replace("172.0a1", "171.0a1"),
            metadata.Replace("nightly", "beta"), metadata.Replace("x86_64", "aarch64"),
            metadata.Replace("{", "{\"buildid\":\"20261202000000\",") })
        {
            var service = new Release(listing, body);
            using var client = new HttpClient(service);
            bool complete = File.Exists(Path.Combine(current, "firefox"));
            bool matches = complete && body == metadata;
            try
            {
                await GeckoInstaller.InstallFromAsync(client, root, new Progress<string>(), CancellationToken.None);
                Check(matches, "only an exact matching build skips verification and download");
            }
            catch (HttpRequestException) when (!matches) { }
            string[] expected = !complete ? ["", "KEY"] : matches ? ["", description] : ["", description, "KEY"];
            Check(service.Requests.SequenceEqual(expected), "expected private update requests");
            File.WriteAllText(Path.Combine(current, "firefox"), "");
        }
    }
}
