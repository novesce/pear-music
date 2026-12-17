// SPDX-License-Identifier: GPL-3.0-only
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace PearMusic;

internal static class AppleCredentialsTests
{
    public static void Run()
    {
        // No desktop keyring, external processes or network requests.
        foreach (var action in new[] { "lookup", "store", "clear" })
        {
            var cmd = AppleCredentials.Command(action);
            if (cmd.FileName != "/usr/bin/secret-tool" || cmd.UseShellExecute || !cmd.RedirectStandardInput ||
                !cmd.RedirectStandardOutput || !cmd.RedirectStandardError || cmd.ArgumentList[0] != action ||
                cmd.ArgumentList.TakeLast(4).ToArray() is not
                    ["application", LegacyData.CurrentId or LegacyData.LegacyId, "service", "apple-music-api"] ||
                cmd.ArgumentList.Count != (action == "store" ? 6 : 5))
                throw new Exception("Unexpected Secret Service invocation.");
        }
        if (AppleCredentials.Parse("""["sample",""]""").Personal ||
            !AppleCredentials.Parse("""["sample","personal+/=="]""").Personal)
            throw new Exception("Keyring credentials lost their scope.");
        foreach (string bad in new[] { "[]", "[null,null]", """["","personal"]""", """["one","two","three"]""" })
        {
            try { AppleCredentials.Parse(bad); throw new Exception("Accepted incomplete credentials."); }
            catch (InvalidDataException) { }
        }

        foreach (var file in new[] { "AuthKey_AB12CD34EF.p8", "MusicKit_AB12CD34EF.p8", "MusicKit_AB12CD34EF.P8" })
            if (AppleCredentials.SuggestedKeyId(file) != "AB12CD34EF") throw new Exception("Missed a key ID suggestion.");
        foreach (var file in new[] { "", "AB12CD34EF.p8", "AuthKey_.p8", "MusicKit_AB12CD34EF (1).p8",
            "AuthKey_AB12CD34EF.p8.txt", "Key_AB12CD34EF.p8", "AuthKey_AB12CD34EF_12345ABCDE.p8",
            "AuthKey_ab12cd34ef.p8", "MusicKit_AB12CD34E๐.p8", "AuthKey_AB12CD34E.p8", "AuthKey_AB12CD34EFG.p8",
            "AuthKey_ABC-123456.p8", "AuthKey_AB12CD34EF.p8\n", "/tmp/AuthKey_AB12CD34EF.p8" })
            if (AppleCredentials.SuggestedKeyId(file) != "") throw new Exception("Ambiguous key ID suggestion.");

        using var key = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        var pem = key.ExportPkcs8PrivateKeyPem();
        var now = DateTimeOffset.FromUnixTimeSeconds(1_700_000_000);
        var developer = AppleCredentials.Sign("ABC1234567", "12345ABCDE", pem, now);
        var parts = developer.Split('.');
        if (AppleCredentials.Expiry(developer) != now.AddDays(30)) throw new Exception("Wrong token expiry hint.");
        string WithPayload(string payload) => parts[0] + "." + Convert.ToBase64String(Encoding.UTF8.GetBytes(payload))
            .TrimEnd('=').Replace('+', '-').Replace('/', '_') + "." + parts[2];
        foreach (var payload in new[] { "", "{", "[]", "{}", """{"exp":null}""", """{"exp":true}""",
            """{"exp":"1700000000"}""", """{"exp":1700000000.5}""", """{"exp":-1}""", """{"exp":0}""",
            """{"nested":{"exp":1700000000}}""", """{"exp":1,"exp":2}""", """{"exp":253402300800}""",
            """{"exp":9223372036854775808}""", """{"exp":2,"\ud800":1}""" })
            if (AppleCredentials.Expiry(WithPayload(payload)) != null) throw new Exception("Invalid expiry accepted.");
        foreach (var bad in new[] { "", "one", developer + ".extra", developer + "\n", "." + parts[1] + ".AA",
            "AA." + parts[1] + ".", "AA.====.AA", "AA.a.AA", "AA.@@@.AA", developer + new string('a', 16384) })
            if (AppleCredentials.Expiry(bad) != null) throw new Exception("Malformed token accepted.");
        static byte[] Decode(string value) => Convert.FromBase64String(value.Replace('-', '+').Replace('_', '/')
            .PadRight((value.Length + 3) / 4 * 4, '='));
        if (parts.Length != 3 || parts.Any(p => p.Any(c => !char.IsAsciiLetterOrDigit(c) && c is not ('-' or '_'))) ||
            Decode(parts[2]).Length != 64 ||
            !key.VerifyData(Encoding.ASCII.GetBytes(parts[0] + "." + parts[1]), Decode(parts[2]),
                HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation))
            throw new Exception("Invalid ES256 signature or encoding.");
        using var head = JsonDocument.Parse(Decode(parts[0]));
        using var body = JsonDocument.Parse(Decode(parts[1]));
        if (head.RootElement.GetProperty("alg").GetString() != "ES256" ||
            head.RootElement.GetProperty("kid").GetString() != "12345ABCDE" ||
            body.RootElement.GetProperty("iss").GetString() != "ABC1234567" ||
            body.RootElement.GetProperty("iat").GetInt64() != now.ToUnixTimeSeconds() ||
            body.RootElement.GetProperty("exp").GetInt64() != now.AddDays(30).ToUnixTimeSeconds())
            throw new Exception("Incorrect Apple developer token claims.");
        try { AppleCredentials.Sign("ABC123456!", "12345ABCDE", pem, now); throw new Exception("Accepted invalid ID."); }
        catch (ArgumentException) { }
        using var wrong = ECDsa.Create(ECCurve.NamedCurves.nistP384);
        try
        {
            AppleCredentials.Sign("ABC1234567", "12345ABCDE", wrong.ExportPkcs8PrivateKeyPem(), now);
            throw new Exception("Accepted another signing curve.");
        }
        catch (CryptographicException) { }
    }
}
