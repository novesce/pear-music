// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Tmds.DBus;

namespace PearMusic;

[DBusInterface("org.freedesktop.Secret.Service")]
internal interface IDesktopSecretService : IDBusObject
{
    Task<(ObjectPath[] Unlocked, ObjectPath[] Locked)> SearchItemsAsync(IDictionary<string, string> attributes);
}

internal sealed class DesktopSecret(string serviceName, string label, string markerName, string? markerDirectory = null)
{
    private const string Tool = "/usr/bin/secret-tool";
    private readonly (string App, string Marker) identity = Select(markerDirectory, markerName);
    private string Marker => identity.Marker;
    internal bool Saved => File.Exists(Marker) && new FileInfo(Marker).LinkTarget == null;
    internal static bool Available => File.Exists(Tool);

    // A legacy opt-in marker references the original Secret Service item.
    // Keep that scope for lookup, replacement and forget, including when
    // restore is paused. New saves use a distinct marker and application ID.
    private static (string App, string Marker) Select(string? directory, string name)
    {
        directory ??= Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData,
            Environment.SpecialFolderOption.DoNotVerify), LegacyData.CurrentId);
        var legacy = new FileInfo(Path.Combine(directory, name));
        var current = new FileInfo(legacy.FullName + ".v2");
        if (!current.Exists && current.LinkTarget == null && legacy.Exists && legacy.LinkTarget == null &&
            new DirectoryInfo(directory).LinkTarget == null)
            return (LegacyData.LegacyId, legacy.FullName);
        return (LegacyData.CurrentId, current.FullName);
    }

    // A single Secret Service item keeps both halves of a connection together.
    // Never pass a token in a command line, label, attribute or environment variable.
    internal ProcessStartInfo Command(string action)
    {
        if (action is not ("store" or "lookup" or "clear")) throw new ArgumentException(nameof(action));
        var start = new ProcessStartInfo(Tool)
        {
            UseShellExecute = false, RedirectStandardInput = true,
            RedirectStandardOutput = true, RedirectStandardError = true
        };
        start.ArgumentList.Add(action);
        if (action == "store") start.ArgumentList.Add("--label=Pear Music · " + label);
        foreach (var part in new[] { "application", identity.App, "service", serviceName }) start.ArgumentList.Add(part);
        return start;
    }

    private async Task<string> Keyring(string action, CancellationToken token, string? input = null)
    {
        using var limit = CancellationTokenSource.CreateLinkedTokenSource(token);
        limit.CancelAfter(TimeSpan.FromSeconds(25));
        var ct = limit.Token;
        ct.ThrowIfCancellationRequested();
        using var process = Process.Start(Command(action)) ?? throw new IOException();
        try
        {
            var output = process.StandardOutput.ReadToEndAsync(ct);
            var error = process.StandardError.BaseStream.CopyToAsync(Stream.Null, ct);
            if (input != null) await process.StandardInput.WriteAsync(input.AsMemory(), ct).ConfigureAwait(false);
            process.StandardInput.Close();
            await process.WaitForExitAsync(ct).ConfigureAwait(false);
            await error.ConfigureAwait(false);
            var result = await output.ConfigureAwait(false);
            if (process.ExitCode != 0) throw new IOException();
            return result;
        }
        finally { if (!process.HasExited) process.Kill(); }
    }

    private async Task<(ObjectPath[] Unlocked, ObjectPath[] Locked)> Find(CancellationToken token)
    {
        using var limit = CancellationTokenSource.CreateLinkedTokenSource(token);
        limit.CancelAfter(TimeSpan.FromSeconds(3));
        using var bus = new Connection(Address.Session ?? throw new IOException());
        await bus.ConnectAsync().WaitAsync(limit.Token).ConfigureAwait(false);
        var service = bus.CreateProxy<IDesktopSecretService>("org.freedesktop.secrets", "/org/freedesktop/secrets");
        return await service.SearchItemsAsync(new Dictionary<string, string>
        {
            ["application"] = identity.App, ["service"] = serviceName
        }).WaitAsync(limit.Token).ConfigureAwait(false);
    }

    // Missing tokens should never cause a startup prompt. A saved but locked
    // item can be opened explicitly in the connection dialog.
    internal async Task<string?> LoadAsync(CancellationToken token)
    {
        if (!Saved || !Available) return null;
        try
        {
            if (new FileInfo(Marker).Length != 0 || (await Find(token).ConfigureAwait(false)).Unlocked.Length == 0)
                return null;
            return await UnlockAsync(token).ConfigureAwait(false);
        }
        catch (Exception) when (!token.IsCancellationRequested) { return null; }
    }

    // Suspend automatic sharing before a consent change. If the keyring is
    // locked or the app exits mid-write, require manual unlock on startup.
    // A successful save replaces this flag with the normal empty marker.
    internal void PauseRestore()
    {
        var temp = Marker + "." + Guid.NewGuid().ToString("N");
        try
        {
            File.WriteAllText(temp, "paused");
            File.Move(temp, Marker, true);
        }
        finally { File.Delete(temp); }
    }

    internal Task<string> UnlockAsync(CancellationToken token) => Keyring("lookup", token);

    internal async Task SaveAsync(string input, CancellationToken token)
    {
        var marker = Marker;
        Directory.CreateDirectory(Path.GetDirectoryName(marker)!);
        // Ensure we can create the empty opt-in flag before storing anything.
        var temp = marker + "." + Guid.NewGuid().ToString("N");
        using (File.Open(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None)) { }
        try
        {
            await Keyring("store", token, input).ConfigureAwait(false);
            File.Move(temp, marker, true);
        }
        finally { File.Delete(temp); }
    }

    internal async Task ForgetAsync(CancellationToken token)
    {
        if (!Saved) return;
        var (unlocked, locked) = await Find(token).ConfigureAwait(false);
        if (locked.Length > 0) _ = await Keyring("lookup", token).ConfigureAwait(false);
        if (unlocked.Length + locked.Length > 0)
        {
            await Keyring("clear", token).ConfigureAwait(false);
            // secret-tool clear only removes unlocked matching entries.
            var remaining = await Find(token).ConfigureAwait(false);
            if (remaining.Unlocked.Length + remaining.Locked.Length > 0) throw new IOException();
        }
        File.Delete(Marker);
    }
}

internal static class AppleCredentials
{
    private static readonly DesktopSecret Store = new("apple-music-api", "Apple Music API", "api-keyring");
    internal const int MaxLength = 16384;
    internal static bool Saved => Store.Saved;
    internal static bool Available => DesktopSecret.Available;
    internal static ProcessStartInfo Command(string action) => Store.Command(action);
    internal static Task SaveAsync(string developer, string user, CancellationToken token) =>
        Store.SaveAsync(JsonSerializer.Serialize(new[] { developer, user }), token);
    internal static Task ForgetAsync(CancellationToken token) => Store.ForgetAsync(token);

    internal static async Task<AppleApi?> LoadAsync(CancellationToken token)
    {
        try { return await Store.LoadAsync(token).ConfigureAwait(false) is { } value ? Parse(value) : null; }
        catch (Exception) when (!token.IsCancellationRequested) { return null; }
    }

    internal static AppleApi Parse(string value)
    {
        if (value.Length <= 12 * MaxLength + 16 &&
            JsonSerializer.Deserialize<string[]>(value) is [string developer, string user] &&
            developer.Length is > 0 and <= MaxLength && user.Length <= MaxLength)
            return new AppleApi(developer, user);
        throw new InvalidDataException();
    }

    internal static async Task<AppleApi> UnlockAsync(CancellationToken token) =>
        Parse(await Store.UnlockAsync(token).ConfigureAwait(false));

    private static string Encode(ReadOnlySpan<byte> bytes) =>
        Convert.ToBase64String(bytes).TrimEnd('=').Replace('+', '-').Replace('/', '_');

    private static bool Id(string s) => s.Length == 10 && s.All(c => char.IsAsciiLetterUpper(c) || char.IsAsciiDigit(c));

    // Only suggest an ID from an unambiguous filename. Never guess the team
    // or infer the key's capabilities from the name.
    internal static string SuggestedKeyId(string filename)
    {
        if (string.IsNullOrEmpty(filename) || !filename.EndsWith(".p8", StringComparison.OrdinalIgnoreCase)) return "";
        int start = filename.StartsWith("AuthKey_", StringComparison.Ordinal) ? 8 :
            filename.StartsWith("MusicKit_", StringComparison.Ordinal) ? 9 : -1;
        if (start < 0 || filename.Length != start + 10 + 3) return "";
        var candidate = filename[start..^3];
        return Id(candidate) ? candidate : "";
    }

    // Display hint only. This unverified claim must never authorize a
    // request or substitute for server-side validation.
    internal static DateTimeOffset? Expiry(string developer)
    {
        if (developer is not { Length: > 0 and <= MaxLength }) return null;
        var parts = developer.Split('.', 4);
        if (parts.Length != 3 || parts.Any(p => p.Length == 0 || p.Length % 4 == 1 ||
            p.Any(c => !char.IsAsciiLetterOrDigit(c) && c is not ('-' or '_')))) return null;
        try
        {
            string payload = parts[1].Replace('-', '+').Replace('_', '/');
            var bytes = Convert.FromBase64String(payload.PadRight((payload.Length + 3) / 4 * 4, '='));
            if (Encode(bytes) != parts[1]) return null;
            using var json = JsonDocument.Parse(bytes, new JsonDocumentOptions { MaxDepth = 16, AllowDuplicateProperties = false });
            if (json.RootElement.ValueKind != JsonValueKind.Object || !json.RootElement.TryGetProperty("exp", out var exp) ||
                exp.ValueKind != JsonValueKind.Number || !exp.TryGetInt64(out long seconds) ||
                seconds <= 0 || seconds > DateTimeOffset.MaxValue.ToUnixTimeSeconds()) return null;
            return DateTimeOffset.FromUnixTimeSeconds(seconds);
        }
        // Invalid surrogate escapes in property names can also throw while
        // the JSON reader checks for duplicate claims.
        catch (Exception e) when (e is JsonException or FormatException or InvalidOperationException) { return null; }
    }

    internal static string Sign(string team, string keyId, ReadOnlySpan<char> pem, DateTimeOffset now)
    {
        if (!Id(team) || !Id(keyId)) throw new ArgumentException("Check the Team ID and Key ID.");
        using var key = ECDsa.Create();
        key.ImportFromPem(pem);
        if (key.ExportParameters(false).Curve.Oid.Value != ECCurve.NamedCurves.nistP256.Oid.Value)
            throw new CryptographicException();
        long iat = now.ToUnixTimeSeconds();
        var header = Encode(JsonSerializer.SerializeToUtf8Bytes(new { alg = "ES256", kid = keyId }));
        var payload = Encode(JsonSerializer.SerializeToUtf8Bytes(new { iss = team, iat, exp = iat + 30 * 86400 }));
        string data = header + "." + payload;
        var signature = key.SignData(Encoding.ASCII.GetBytes(data), HashAlgorithmName.SHA256,
            DSASignatureFormat.IeeeP1363FixedFieldConcatenation);
        return data + "." + Encode(signature);
    }

    internal static async Task<string> SignAsync(string team, string keyId, string path, CancellationToken token)
    {
        using var input = File.OpenRead(path);
        if (input.Length is < 1 or > 8192) throw new InvalidDataException();
        var buffer = new byte[input.Length];
        var pem = new char[buffer.Length];
        try
        {
            await input.ReadExactlyAsync(buffer, token).ConfigureAwait(false);
            Encoding.ASCII.GetChars(buffer, pem);
            return Sign(team, keyId, pem, DateTimeOffset.UtcNow);
        }
        finally
        {
            CryptographicOperations.ZeroMemory(buffer);
            CryptographicOperations.ZeroMemory(MemoryMarshal.AsBytes(pem.AsSpan()));
        }
    }
}
