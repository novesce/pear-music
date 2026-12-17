// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace PearMusic;

// Install the official, unmodified Mozilla archive on explicit request.
// Browser profiles are separate and no system packages or keyrings change.
internal static class GeckoInstaller
{
    private const string Source = "https://archive.mozilla.org/pub/firefox/nightly/latest-mozilla-central/";
    // Mozilla Software Releases, with its August 2026 signing subkey.
    private const string Primary = "14F26682D0916CDD81E37B6D61B7B526D98F0353";
    private const string Signer = "827E658608679618CD349F93678E455D76767AA3";
    private const UnixFileMode Private = UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute;
    private sealed class InstallError(string message) : IOException(message);

    internal static string? InstalledBuild => ReadBuild(Path.GetDirectoryName(MusicSurface.PrivateRuntimePath)!);

    internal static string? ReadBuild(string directory)
    {
        try
        {
            var file = new FileInfo(Path.Combine(directory, "application.ini"));
            if (!file.Exists || file.Length > 65536 || !File.Exists(Path.Combine(directory, "firefox"))) return null;
            var lines = File.ReadAllLines(file.FullName);
            if (!lines.Contains("RemotingName=firefox-nightly")) return null;
            var id = lines.FirstOrDefault(s => s.StartsWith("BuildID=", StringComparison.Ordinal))?[8..];
            return DateTime.TryParseExact(id, "yyyyMMddHHmmss", CultureInfo.InvariantCulture,
                DateTimeStyles.None, out _) ? id : null;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return null; }
    }

    internal static string ArchiveName(string listing)
    {
        var match = Regex.Match(listing,
            @"href=""/pub/firefox/nightly/latest-mozilla-central/(firefox-[0-9]{1,4}\.[0-9]{1,3}a[0-9]{1,3}\.en-US\.linux-x86_64\.tar\.xz)""",
            RegexOptions.CultureInvariant, TimeSpan.FromSeconds(1));
        return match.Success ? match.Groups[1].Value : throw new InstallError("Mozilla’s Linux Nightly build was unavailable. Try again later.");
    }

    // Mozilla's small build description can avoid a redundant download. It
    // never authorizes installation or replaces verification of the archive.
    private static bool MatchesInstalled(string file, string archive, string installed)
    {
        using var json = JsonDocument.Parse(File.ReadAllBytes(file),
            new JsonDocumentOptions { AllowDuplicateProperties = false, MaxDepth = 4 });
        string? Field(string name) => json.RootElement.ValueKind == JsonValueKind.Object &&
            json.RootElement.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.String
                ? value.GetString() : null;
        return Field("buildid") == installed && Field("moz_app_name") == "firefox" &&
            Field("moz_update_channel") == "nightly" && Field("moz_pkg_platform") == "linux-x86_64" &&
            archive == $"firefox-{Field("moz_app_version")}.en-US.linux-x86_64.tar.xz";
    }

    internal static bool ValidSignature(string output)
    {
        // KEYEXPIRED can refer to unrelated old subkeys in the same keyring.
        // Require one good signature and bind its primary AND signing keys.
        int count = 0;
        bool good = false;
        foreach (var line in output.Split('\n'))
        {
            var fields = line.Split(' ', StringSplitOptions.RemoveEmptyEntries);
            if (fields.Length < 2 || fields[0] != "[GNUPG:]") continue;
            switch (fields[1])
            {
                case "NEWSIG": if (++count > 1) return false; break;
                case "EXPKEYSIG" or "EXPSIG" or "REVKEYSIG" or "BADSIG" or "ERRSIG" or "NO_PUBKEY": return false;
                case "VALIDSIG":
                    if (good || fields.Length != 12 || fields[2] != Signer || fields[11] != Primary ||
                        fields[9] is not ("8" or "9" or "10") || fields[10] != "00") return false;
                    good = true;
                    break;
            }
        }
        return count == 1 && good;
    }

    internal static Task InstallAsync(IProgress<string> progress, CancellationToken token) => Task.Run(async () =>
    {
        if (!OperatingSystem.IsLinux() || RuntimeInformation.ProcessArchitecture != Architecture.X64)
            throw new IOException("The private Firefox Nightly runtime requires Linux x86-64.");
        if (!File.Exists("/usr/bin/gpg") || !File.Exists("/usr/bin/tar") || !File.Exists("/usr/bin/xz"))
            throw new IOException("Install GnuPG, tar and xz to set up the private runtime.");
        using var client = new HttpClient(new SocketsHttpHandler
        {
            AllowAutoRedirect = false, UseCookies = false, ConnectTimeout = TimeSpan.FromSeconds(15)
        });
        using var limit = CancellationTokenSource.CreateLinkedTokenSource(token);
        limit.CancelAfter(TimeSpan.FromMinutes(10));
        try
        {
            var root = Path.GetDirectoryName(Path.GetDirectoryName(MusicSurface.PrivateRuntimePath))!;
            await InstallFromAsync(client, root, progress, limit.Token);
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { throw; }
        catch (InstallError) { throw; }
        catch (Exception e) when (e is HttpRequestException or OperationCanceledException)
        { throw new IOException("Couldn’t download Firefox Nightly from Mozilla. Check your connection and retry."); }
        catch (Exception) { throw new IOException("Couldn’t install the private runtime. Check disk space and permissions."); }
    }, token);

    internal static async Task InstallFromAsync(HttpClient http, string root, IProgress<string> progress, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (!OperatingSystem.IsLinux() || !Path.IsPathFullyQualified(root)) throw new IOException();
        Directory.CreateDirectory(root, Private);
        using var exclusive = new FileStream(Path.Combine(root, ".install.lock"), FileMode.OpenOrCreate, FileAccess.Write, FileShare.None);
        var stage = Path.Combine(root, ".install-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(stage, Private);
        try
        {
            async Task Download(string name, string file, long maxBytes, CancellationToken ct)
            {
                using var r = await http.GetAsync(Source + name, HttpCompletionOption.ResponseHeadersRead, ct);
                r.EnsureSuccessStatusCode();
                long length = r.Content.Headers.ContentLength ?? 0;
                if (length > maxBytes) throw new IOException();
                await using var input = await r.Content.ReadAsStreamAsync(ct);
                await using var output = new FileStream(Path.Combine(stage, file), FileMode.CreateNew, FileAccess.Write);
                var block = new byte[65536];
                int read;
                long total = 0, reported = 0;
                while ((read = await input.ReadAsync(block, ct)) > 0)
                {
                    if ((total += read) > maxBytes) throw new IOException();
                    await output.WriteAsync(block.AsMemory(0, read), ct);
                    if (total - reported >= 2 * 1024 * 1024)
                    {
                        reported = total;
                        progress.Report($"Downloading Firefox Nightly · {total / 1048576} MiB");
                    }
                }
                if (total == 0 || length > 0 && total != length) throw new IOException();
            }
            progress.Report("Checking Mozilla’s latest Firefox Nightly…");
            await Download("", "index", 1024 * 1024, token);
            string archive = ArchiveName(File.ReadAllText(Path.Combine(stage, "index")));
            var current = Path.Combine(root, "current");
            if (ReadBuild(current) is { } installed)
            {
                using var check = CancellationTokenSource.CreateLinkedTokenSource(token);
                check.CancelAfter(TimeSpan.FromSeconds(15));
                try
                {
                    await Download(archive[..^".tar.xz".Length] + ".json", "metadata", 16 * 1024, check.Token);
                    token.ThrowIfCancellationRequested();
                    if (MatchesInstalled(Path.Combine(stage, "metadata"), archive, installed))
                    {
                        progress.Report("The private runtime is already current.");
                        return;
                    }
                }
                catch (Exception e) when (!token.IsCancellationRequested &&
                    e is HttpRequestException or IOException or JsonException or InvalidOperationException or OperationCanceledException)
                { /* Missing or incomplete metadata falls back to the signed archive. */ }
            }
            await Download("KEY", "KEY", 256 * 1024, token);
            await Download(archive + ".asc", "signature", 32 * 1024, token);
            await Download(archive, "nightly.tar.xz", 256 * 1024 * 1024, token);

            progress.Report("Verifying Mozilla’s signature…");
            string[] gpg = ["--batch", "--no-options", "--homedir", stage, "--no-autostart", "--no-auto-key-retrieve", "--no-tty"];
            const string verify = "Mozilla’s signature could not be verified. Nothing was installed.";
            await Run("/usr/bin/gpg", [.. gpg, "--import", "KEY"], verify);
            string status = await Run("/usr/bin/gpg", [.. gpg, "--status-fd=1", "--verify", "signature", "nightly.tar.xz"], verify);
            if (!ValidSignature(status)) throw new InstallError(verify);

            progress.Report("Unpacking Firefox Nightly…");
            await Run("/usr/bin/tar", ["--extract", "--xz", "--no-same-owner", "--file", "nightly.tar.xz", "firefox"],
                "Couldn’t unpack Firefox Nightly. Check disk space.");
            var source = Path.Combine(stage, "firefox");
            var build = ReadBuild(source) ?? throw new InstallError("The downloaded runtime is incomplete.");
            var existing = ReadBuild(current);
            if (string.CompareOrdinal(existing, build) >= 0)
            {
                progress.Report("The private runtime is already current.");
                return;
            }

            Directory.CreateDirectory(Path.Combine(root, "releases"), Private);
            string relative = Path.Combine("releases", build);
            string destination = Path.Combine(root, relative);
            token.ThrowIfCancellationRequested();
            if (!Directory.Exists(destination)) Directory.Move(source, destination);
            else if (ReadBuild(destination) != build) throw new IOException();
            // The symlink is relative to its final parent. A single rename
            // switches builds without replacing any files in a running player.
            string next = Path.Combine(stage, "next");
            File.CreateSymbolicLink(next, relative);
            File.Move(next, current, true);
            progress.Report("Firefox Nightly is ready.");
        }
        finally
        {
            try { Directory.Delete(stage, recursive: true); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        }

        async Task<string> Run(string command, string[] args, string failure)
        {
            var start = new ProcessStartInfo(command)
            {
                UseShellExecute = false, WorkingDirectory = stage, RedirectStandardError = true, RedirectStandardOutput = true
            };
            foreach (string arg in args) start.ArgumentList.Add(arg);
            start.Environment["PATH"] = "/usr/bin:/bin";
            foreach (string key in new[] { "TAR_OPTIONS", "XZ_DEFAULTS", "XZ_OPT" }) start.Environment.Remove(key);
            token.ThrowIfCancellationRequested();
            using var process = Process.Start(start) ?? throw new InstallError(failure);
            try
            {
                Task<string> output = process.StandardOutput.ReadToEndAsync(token);
                var errors = process.StandardError.BaseStream.CopyToAsync(Stream.Null, token);
                await process.WaitForExitAsync(token);
                await Task.WhenAll(output, errors);
                if (process.ExitCode != 0) throw new InstallError(failure);
                return await output;
            }
            finally
            {
                if (!process.HasExited)
                {
                    process.Kill(entireProcessTree: true);
                    await process.WaitForExitAsync();
                }
            }
        }
    }
}
