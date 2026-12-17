// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Net.Http.Headers;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using PearMusic;

internal static class AppleConsentTests
{
    private static void Check(bool ok, string reason)
    {
        if (!ok) throw new Exception("Apple consent test failed: " + reason);
    }

    private static byte[] Packet(byte[] key, string token)
    {
        var plain = Encoding.ASCII.GetBytes(token);
        var packet = new byte[plain.Length + 28];
        RandomNumberGenerator.Fill(packet.AsSpan(0, 12));
        using var cipher = new AesGcm(key, 16);
        cipher.Encrypt(packet.AsSpan(0, 12), plain, packet.AsSpan(12, plain.Length), packet.AsSpan(^16));
        return packet;
    }

    internal static async Task Run()
    {
        const string developer = "fake.developer.test", user = "fixture-user";
        using var http = new HttpClient(new HttpClientHandler { UseProxy = false, AllowAutoRedirect = false })
            { Timeout = TimeSpan.FromSeconds(5) };
        using var limit = new CancellationTokenSource(TimeSpan.FromSeconds(15));
        async Task<HttpResponseMessage> Post(Uri uri, string path, string proof, byte[]? data = null, string? origin = null)
        {
            using var message = new HttpRequestMessage(HttpMethod.Post, new Uri(uri, path));
            message.Headers.Add("Origin", origin ?? uri.GetLeftPart(UriPartial.Authority));
            message.Headers.Add("X-Pear-Session", proof);
            message.Content = new ByteArrayContent(data ?? []);
            message.Content.Headers.ContentType = new MediaTypeHeaderValue("application/octet-stream");
            return await http.SendAsync(message, limit.Token);
        }
        async Task<(string Proof, byte[] Key)> Begin(Uri uri)
        {
            var initial = uri.Fragment[1..];
            using var config = await Post(uri, "/begin", initial);
            Check(config.IsSuccessStatusCode && config.Headers.CacheControl?.NoStore == true, "private response");
            var body = JsonNode.Parse(await config.Content.ReadAsStringAsync())!;
            Check((string?)body["developer"] == developer, "configure with this developer");
            return ((string)body["proof"]!, Convert.FromBase64String((string)body["key"]!));
        }
        var opened = new TaskCompletionSource<Uri>(TaskCreationOptions.RunContinuationsAsynchronously);
        var flow = AppleConsent.AuthorizeAsync(developer, uri => Task.FromResult(opened.TrySetResult(uri)), limit.Token);
        var address = await opened.Task.WaitAsync(limit.Token);
        var initial = address.Fragment[1..];
        Check(address.IsLoopback && address.Host == "127.0.0.1" && address.Port >= 49152 && address.PathAndQuery == "/" &&
            initial.Length == 64 && !address.AbsoluteUri.Contains(developer), "temporary loopback address");
        using var page = await http.GetAsync(address, limit.Token);
        var source = await page.Content.ReadAsStringAsync();
        Check(page.IsSuccessStatusCode && page.Headers.CacheControl?.NoStore == true &&
            page.Headers.Contains("Content-Security-Policy") && page.Headers.Contains("X-Frame-Options") &&
            !source.Contains(initial) && !source.Contains(developer) && !source.Contains("__NONCE__"), "no secrets in page");
        using var foreign = await Post(address, "/begin", initial, origin: "https://example.invalid");
        using var guessed = await Post(address, "/begin", new string('0', 64));
        Check(foreign.StatusCode == HttpStatusCode.Forbidden && guessed.StatusCode == HttpStatusCode.Forbidden,
            "reject cross-origin requests and invalid proof");
        var (proof, key) = await Begin(address);
        Check(proof.Length == 64 && proof != initial && key.Length == 32, "rotate proof");
        using var replay = await Post(address, "/begin", initial);
        using var oversized = await Post(address, "/finish", proof, new byte[AppleCredentials.MaxLength + 29]);
        Check(!replay.IsSuccessStatusCode && !oversized.IsSuccessStatusCode && !flow.IsCompleted, "reject replay and oversized body");
        using var complete = await Post(address, "/finish", proof, Packet(key, user));
        Check(complete.StatusCode == HttpStatusCode.NoContent && await flow == user, "one grant");
        try { using var _ = await http.GetAsync(address, limit.Token); throw new Exception("Listener still open"); }
        catch (HttpRequestException) { }

        async Task Fails(Task<string> task)
        {
            try
            {
                await task;
                throw new Exception("Unexpected consent");
            }
            catch (IOException error)
            {
                Check(!error.ToString().Contains(developer) && !error.ToString().Contains(user), "private failure");
            }
        }
        await Fails(AppleConsent.AuthorizeAsync(developer, _ => throw new InvalidOperationException(developer), limit.Token));
        await Fails(AppleConsent.AuthorizeAsync(developer, _ => Task.FromResult(false), limit.Token));
        foreach (string path in new[] { "/denied", "/unsupported", "/finish" })
        {
            var started = new TaskCompletionSource<Uri>(TaskCreationOptions.RunContinuationsAsynchronously);
            var attempt = AppleConsent.AuthorizeAsync(developer, uri => Task.FromResult(started.TrySetResult(uri)), limit.Token);
            var uri = await started.Task.WaitAsync(limit.Token);
            var (second, secret) = await Begin(uri);
            var packet = Packet(secret, user);
            packet[^1] ^= 1;
            using var response = await Post(uri, path, second, path == "/finish" ? packet : null);
            Check(response.StatusCode == (path == "/finish" ? HttpStatusCode.BadRequest : HttpStatusCode.NoContent),
                "handle refused authorization and reject altered grants");
            await Fails(attempt);
        }
        using var cancel = CancellationTokenSource.CreateLinkedTokenSource(limit.Token);
        try
        {
            await AppleConsent.AuthorizeAsync(developer, _ => { cancel.Cancel(); return Task.FromResult(true); }, cancel.Token);
            throw new Exception("Expected a cancelled consent session");
        }
        catch (OperationCanceledException) when (cancel.IsCancellationRequested) { }
    }
}
