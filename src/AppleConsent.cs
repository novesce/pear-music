// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace PearMusic;

// One short-lived, local MusicKit session. The browser receives the developer
// token only after exchanging its one-use launch fragment, never in the page.
internal static class AppleConsent
{
    private sealed class ConsentError(string message) : IOException(message);
    private static string Secret() => Convert.ToHexString(RandomNumberGenerator.GetBytes(32));

    internal static async Task<string> AuthorizeAsync(string developer, Func<Uri, Task<bool>> launch, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (developer.Length is 0 or > AppleCredentials.MaxLength || developer.Any(c => c < '!' || c > '~'))
            throw new IOException("Enter a valid Apple Music developer token first.");
        using var lifetime = CancellationTokenSource.CreateLinkedTokenSource(token);
        lifetime.CancelAfter(TimeSpan.FromMinutes(3));
        var ct = lifetime.Token;
        try
        {
            using var listener = Listen(out string origin);
            var fragment = Secret();
            var result = Serve(listener, origin, fragment, developer, ct);
            try
            {
                if (!await launch(new Uri(origin + "/#" + fragment)).WaitAsync(ct))
                    throw new ConsentError("Couldn’t open your browser. Check the default browser setting.");
                return await result;
            }
            finally
            {
                lifetime.Cancel();
                listener.Close();
                try { await result; } catch (Exception) { /* Observe shutdown after launch failure. */ }
            }
        }
        catch (Exception) when (token.IsCancellationRequested) { throw new OperationCanceledException(token); }
        catch (ConsentError) { throw; }
        catch (OperationCanceledException) { throw new IOException("Apple Music authorization expired. Start again."); }
        catch (Exception) { throw new IOException("Couldn’t start local Apple Music authorization. Check your browser and try again."); }
    }

    private static HttpListener Listen(out string origin)
    {
        // Bind the port before constructing any launch URL. Never register
        // a wildcard listener, including on machines with multiple interfaces.
        for (int i = 0; i < 8; i++)
        {
            origin = "http://127.0.0.1:" + RandomNumberGenerator.GetInt32(49152, 65536);
            var listener = new HttpListener();
            listener.Prefixes.Add(origin + "/");
            try { listener.Start(); return listener; }
            catch (HttpListenerException) { listener.Close(); }
        }
        throw new ConsentError("Couldn’t open a temporary local port for Apple Music.");
    }

    private static bool Matches(string? supplied, string expected) => supplied?.Length == expected.Length &&
        CryptographicOperations.FixedTimeEquals(Encoding.ASCII.GetBytes(supplied), Encoding.ASCII.GetBytes(expected));

    private static async Task<string> Serve(HttpListener listener, string origin, string fragment, string developer,
        CancellationToken token)
    {
        string? proof = null;
        var key = RandomNumberGenerator.GetBytes(32);
        try
        {
            for (int i = 0; i < 24; i++)
            {
                var context = await listener.GetContextAsync().WaitAsync(token).ConfigureAwait(false);
                var request = context.Request;
                using var response = context.Response;
                response.KeepAlive = false;
                response.Headers["Cache-Control"] = "no-store";
                response.Headers["Referrer-Policy"] = "same-origin";
                response.Headers["X-Frame-Options"] = "DENY";
                response.Headers["X-Content-Type-Options"] = "nosniff";
                response.Headers["Cross-Origin-Resource-Policy"] = "same-origin";
                if (!request.RemoteEndPoint.Address.Equals(IPAddress.Loopback) ||
                    request.Headers["Host"] != origin["http://".Length..])
                {
                    response.StatusCode = 403;
                    continue;
                }
                if (request.HttpMethod == "GET" && request.RawUrl == "/")
                {
                    var nonce = Secret();
                    response.Headers["Content-Security-Policy"] = "default-src 'none'; frame-ancestors 'none'; base-uri 'none'; " +
                        $"script-src 'nonce-{nonce}' https://js-cdn.music.apple.com; style-src 'unsafe-inline'; " +
                        "connect-src 'self' https://*.apple.com https://*.mzstatic.com; frame-src https://*.apple.com; " +
                        "img-src data: https://*.apple.com https://*.mzstatic.com; form-action 'none'";
                    await Reply(response, "text/html", Page.Replace("__NONCE__", nonce), token);
                    continue;
                }
                if (request.HttpMethod != "POST" || request.Headers["Origin"] != origin ||
                    request.Headers["Sec-Fetch-Site"] is not (null or "same-origin") ||
                    !Matches(request.Headers["X-Pear-Session"], proof ?? fragment))
                {
                    response.StatusCode = 403;
                    continue;
                }
                if (proof == null && request.RawUrl == "/begin" && !request.HasEntityBody)
                {
                    proof = Secret();
                    var config = JsonSerializer.Serialize(new { developer, proof, key = Convert.ToBase64String(key) });
                    await Reply(response, "application/json", config, token);
                    continue;
                }
                if (proof != null && request.RawUrl is ("/denied" or "/unsupported") && !request.HasEntityBody)
                {
                    response.StatusCode = 204;
                    throw new ConsentError(request.RawUrl == "/denied" ?
                        "Apple Music didn’t grant access. Check popup permissions or try again." :
                        "MusicKit couldn’t authorize here. Check your developer token, allowed origins and browser.");
                }
                if (proof == null || request.RawUrl != "/finish" || request.ContentType != "application/octet-stream" ||
                    request.ContentLength64 is <= 28 or > AppleCredentials.MaxLength + 28)
                {
                    response.StatusCode = 400;
                    continue;
                }
                response.StatusCode = 400;
                var packet = new byte[(int)request.ContentLength64];
                await request.InputStream.ReadExactlyAsync(packet, token).AsTask()
                    .WaitAsync(TimeSpan.FromSeconds(5), token).ConfigureAwait(false);
                token.ThrowIfCancellationRequested();
                var result = Open(packet, key);
                response.StatusCode = 204;
                return result;
            }
            throw new ConsentError("Too many local requests. Restart Apple Music authorization.");
        }
        finally { CryptographicOperations.ZeroMemory(key); }
    }

    // The browser may finish after Pear closes and another listener takes
    // this port. The completion request contains only authenticated ciphertext.
    private static string Open(byte[] packet, byte[] key)
    {
        var plain = new byte[packet.Length - 28];
        try
        {
            using var cipher = new AesGcm(key, 16);
            cipher.Decrypt(packet.AsSpan(0, 12), packet.AsSpan(12, plain.Length), packet.AsSpan(^16), plain);
            if (plain.Any(b => b is < 33 or > 126)) throw new InvalidDataException();
            return Encoding.ASCII.GetString(plain);
        }
        finally { CryptographicOperations.ZeroMemory(plain); }
    }

    private static async Task Reply(HttpListenerResponse response, string type, string body, CancellationToken token)
    {
        response.ContentType = type + "; charset=utf-8";
        var bytes = Encoding.UTF8.GetBytes(body);
        response.ContentLength64 = bytes.Length;
        await response.OutputStream.WriteAsync(bytes, token).AsTask().WaitAsync(TimeSpan.FromSeconds(5), token)
            .ConfigureAwait(false);
    }

    private const string Page = """
        <!doctype html>
        <html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
        <title>Connect Apple Music · Pear Music</title>
        <style>
        :root{color-scheme:dark;font:16px/1.55 system-ui,sans-serif;color:#f8f4fb;background:#111015}
        body{margin:0;min-height:100vh;display:grid;place-items:center}
        main{max-width:27rem;padding:2rem}small{color:#d9fa60;letter-spacing:.12em;font-weight:600}
        h1{font-weight:400;font-size:2.25rem;line-height:1.1;margin:.65em 0}
        p{color:#d2cdd7}button{font:inherit;font-weight:600;padding:.7em 1.2em;border:0;border-radius:5px;
        color:#1c290d;background:#d9fa60;cursor:pointer}button:disabled{opacity:.52;cursor:default}
        </style></head><body><main>
        <small>PEAR MUSIC</small><h1>Connect Apple Music</h1>
        <p>Allow Pear Music on this computer to access your Apple Music library, favorites and playlists.
        Enter your account details only in Apple’s sign-in window.</p>
        <button disabled id="connect">Continue with Apple Music</button>
        <p role="status" id="status">Preparing MusicKit…</p>
        </main>
        <script nonce="__NONCE__">
        (async () => {
            const button = document.getElementById('connect');
            const status = document.getElementById('status');
            const expired = 'This connection is no longer available. Start again in Pear Music.';
            let proof = location.hash.slice(1);
            history.replaceState(null, '', '/');
            if (window.top !== window || location.hostname !== '127.0.0.1' ||
                !/^[A-F0-9]{64}$/.test(proof) || navigator.serviceWorker?.controller) {
                status.textContent = expired;
                return;
            }
            const send = window.fetch.bind(window);
            const post = async (path, body = null) => {
                const response = await send('/' + path, {method:'POST', body,
                    mode:'same-origin', redirect:'error', credentials:'omit', cache:'no-store',
                    headers:{'X-Pear-Session': proof, 'Content-Type':'application/octet-stream'}});
                if (!response.ok) throw new Error();
                return response;
            };
            async function fail(reason) {
                button.disabled = true;
                status.textContent = reason === 'denied' ?
                    'Apple Music didn’t grant access. Return to Pear Music to try again.' :
                    'MusicKit isn’t available here. Check your setup in Pear Music.';
                try { await post(reason); } catch {}
            }
            let kit, key;
            try {
                const config = await (await post('begin')).json();
                proof = config.proof;
                key = await crypto.subtle.importKey('raw', Uint8Array.from(atob(config.key), c => c.charCodeAt(0)),
                    'AES-GCM', false, ['encrypt']);
                await new Promise((resolve, reject) => {
                    document.addEventListener('musickitloaded', resolve, {once:true});
                    const script = document.createElement('script');
                    script.src = 'https://js-cdn.music.apple.com/musickit/v3/musickit.js';
                    script.async = true;
                    script.onerror = reject;
                    document.head.append(script);
                    setTimeout(reject, 25000);
                });
                // This temporary origin may be reused. Keep grants out of MusicKit's
                // default local storage. Pear handles optional keyring storage.
                await MusicKit.configure({developerToken:config.developer, persist:'none',
                    app:{name:'Pear Music', build:'1.0'}});
                kit = MusicKit.getInstance();
                if (typeof kit?.authorize !== 'function') throw new Error();
            } catch { await fail('unsupported'); return; }
            status.textContent = 'Ready. Allow popups for Apple’s sign-in window if prompted.';
            button.disabled = false;
            button.addEventListener('click', async event => {
                if (!event.isTrusted || button.disabled) return;
                button.disabled = true;
                status.textContent = 'Waiting for Apple Music…';
                let grant;
                try { grant = await kit.authorize(); }
                catch { await fail('denied'); return; }
                if (typeof grant !== 'string' || !/^[!-~]{1,16384}$/.test(grant)) {
                    await fail(grant == null ? 'denied' : 'unsupported');
                    return;
                }
                try {
                    const iv = crypto.getRandomValues(new Uint8Array(12));
                    const data = await crypto.subtle.encrypt({name:'AES-GCM', iv}, key, new TextEncoder().encode(grant));
                    const packet = new Uint8Array(12 + data.byteLength);
                    packet.set(iv);
                    packet.set(new Uint8Array(data), 12);
                    await post('finish', packet);
                    status.textContent = 'Access sent to Pear Music. Return to the app to finish connecting.';
                } catch { status.textContent = expired; }
                finally { grant = key = proof = null; }
            });
        })();
        </script></body></html>
        """;
}
