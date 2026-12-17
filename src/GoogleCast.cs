// SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;
using System.Net;
using System.Text;
using Sharpcaster;
using Sharpcaster.Models;
using Sharpcaster.Models.Media;

namespace PearMusic;

// One connection per explicit Cast selection. Discovery does not connect to
// receivers. Cast names are untrusted mDNS data, never destinations or URLs.
internal sealed class GoogleCast : IDisposable
{
    internal sealed record Device(string Name, IPAddress Address, int Port);
    private const string DefaultReceiver = "CC1AD845";
    private readonly CancellationTokenSource lifetime = new();
    private readonly TaskCompletionSource disconnected = new(TaskCreationOptions.RunContinuationsAsynchronously);
    internal Task Disconnected => disconnected.Task;
    private ChromecastClient? client;

    private static bool Lan(IPAddress ip, int port) =>
        port is > 1024 and <= 65535 && ListeningRoom.Private(ip) && !IPAddress.IsLoopback(ip);

    private static string DisplayName(string? raw)
    {
        var label = new StringBuilder();
        foreach (var rune in (raw ?? "").EnumerateRunes())
        {
            if (label.Length + rune.Utf16SequenceLength > 64) break;
            if (Rune.IsWhiteSpace(rune))
            {
                if (label.Length != 0 && label[^1] != ' ') label.Append(' ');
            }
            else if (Rune.GetUnicodeCategory(rune) is not (UnicodeCategory.Control or UnicodeCategory.Format))
                label.Append(rune.ToString());
        }
        return label.ToString().TrimEnd();
    }

    internal static IReadOnlyList<Device> Devices(IEnumerable<ChromecastReceiver> found)
    {
        var devices = new List<Device>();
        var seen = new HashSet<(IPAddress, int)>();
        foreach (var entry in found)
        {
            if (entry.DeviceUri is not { IsAbsoluteUri: true, Scheme: "https", UserInfo: "", AbsolutePath: "/",
                    Query: "", Fragment: "", HostNameType: UriHostNameType.IPv4 } uri ||
                !IPAddress.TryParse(uri.Host, out var ip) || !Lan(ip, entry.Port)) continue;
            string name = DisplayName(entry.Name);
            if (name.Length == 0 || !seen.Add((ip, entry.Port))) continue;
            devices.Add(new(name, ip, entry.Port));
        }
        return devices.OrderBy(d => d.Name, StringComparer.CurrentCultureIgnoreCase).ToArray();
    }

    internal static async Task<IReadOnlyList<Device>> Discover(CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        using var locator = new ChromecastLocator();
        var found = await locator.FindReceiversAsync().WaitAsync(TimeSpan.FromSeconds(8), token).ConfigureAwait(false);
        return Devices(found);
    }

    internal static Media Relay(Uri url)
    {
        // The only payload is the host's short-lived HTTP relay. Never forward
        // an Apple Music URL, a file, a device name or a signed source link.
        if (!url.IsAbsoluteUri || url.Scheme != "http" || !IPAddress.TryParse(url.Host, out var host) ||
            !Lan(host, url.Port) || url.OriginalString != $"http://{host}:{url.Port}{url.AbsolutePath}" ||
            url.AbsolutePath.Length is < 21 or > 133 || !url.AbsolutePath.EndsWith(".mp3", StringComparison.Ordinal) ||
            !url.AbsolutePath[1..^4].All(char.IsAsciiHexDigit))
            throw new ArgumentException("Choose a local Pear audio relay.");
        return new Media
        {
            ContentUrl = url.AbsoluteUri, ContentId = url.AbsoluteUri,
            StreamType = StreamType.Live, ContentType = "audio/mpeg"
        };
    }

    internal async Task Play(Device device, Uri url, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (!Lan(device.Address, device.Port)) throw new ArgumentException("Choose a local Cast receiver.");
        var media = Relay(url);
        var receiver = new ChromecastReceiver
        {
            DeviceUri = new UriBuilder("https", device.Address.ToString()).Uri,
            Port = device.Port, Name = DisplayName(device.Name)
        };
        ChromecastClient connection;
        CancellationTokenSource timeout;
        lock (lifetime)
        {
            ObjectDisposedException.ThrowIf(lifetime.IsCancellationRequested, this);
            if (client != null) throw new InvalidOperationException("This Cast session is already active.");
            connection = client = new ChromecastClient();
            timeout = CancellationTokenSource.CreateLinkedTokenSource(token, lifetime.Token);
        }
        using (timeout)
        {
            // The SDK's connect, launch and load operations have no token.
            // Bound their combined lifetime and close the socket on cancellation.
            timeout.CancelAfter(TimeSpan.FromSeconds(20));
            var linked = timeout.Token;
            try
            {
                await connection.ConnectChromecast(receiver).WaitAsync(linked).ConfigureAwait(false);
                connection.Disconnected += (_, _) => disconnected.TrySetResult();
                linked.ThrowIfCancellationRequested();
                var status = await connection.LaunchApplicationAsync(DefaultReceiver).WaitAsync(linked).ConfigureAwait(false);
                linked.ThrowIfCancellationRequested();
                if (status?.Application?.AppId != DefaultReceiver) throw new IOException();
                var result = await connection.MediaChannel.LoadAsync(media, autoPlay: true)
                    .WaitAsync(linked).ConfigureAwait(false);
                linked.ThrowIfCancellationRequested();
                if (result?.PlayerState is not (PlayerStateType.Playing or PlayerStateType.Buffering))
                    throw new IOException();
            }
            catch (Exception)
            {
                Dispose();
                token.ThrowIfCancellationRequested();
                throw new IOException("Couldn’t start audio on the Cast receiver. Check that it can reach this computer.");
            }
        }
    }

    // A receiver can drop its control connection while the HTTP request
    // is still pending. Abort setup immediately without switching outputs.
    internal async Task WaitForStream(Task connected, CancellationToken token)
    {
        await Task.WhenAny(connected, Disconnected).WaitAsync(token).ConfigureAwait(false);
        token.ThrowIfCancellationRequested();
        if (Disconnected.IsCompleted) throw new IOException("The Cast receiver disconnected.");
        await connected.ConfigureAwait(false);
    }

    public void Dispose()
    {
        lock (lifetime)
        {
            if (lifetime.IsCancellationRequested) return;
            disconnected.TrySetResult();
            lifetime.Cancel();
            lifetime.Dispose();
            if (client != null) _ = Close(client);
            client = null;
        }
    }

    private static async Task Close(ChromecastClient connection)
    {
        // End our sender connection only. Never stop another sender's app.
        try { await connection.DisconnectAsync().ConfigureAwait(false); }
        catch (Exception)
        {
            try { await connection.Dispose().ConfigureAwait(false); }
            catch (Exception) { }
        }
    }
}
