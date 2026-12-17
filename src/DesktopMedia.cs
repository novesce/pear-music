// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Runtime.CompilerServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using Tmds.DBus;

[assembly: InternalsVisibleTo(Connection.DynamicAssemblyName)]

namespace PearMusic;

[DBusInterface("org.mpris.MediaPlayer2")]
internal interface IMediaRoot : IDBusObject
{
    Task RaiseAsync();
    Task QuitAsync();
    Task<object> GetAsync(string property);
    Task<MediaIdentity> GetAllAsync();
}

[DBusInterface("org.mpris.MediaPlayer2.Player")]
internal interface IMediaTransport : IDBusObject
{
    Task NextAsync();
    Task PreviousAsync();
    Task PlayAsync();
    Task PauseAsync();
    Task PlayPauseAsync();
    Task StopAsync();
    Task SeekAsync(long offset);
    Task SetPositionAsync(ObjectPath trackId, long position);
    Task OpenUriAsync(string uri);
    Task<object> GetAsync(string property);
    Task<MediaProperties> GetAllAsync();
    Task SetAsync(string property, object value);
    Task<IDisposable> WatchPropertiesAsync(Action<PropertyChanges> handler);
    Task<IDisposable> WatchSeekedAsync(Action<long> handler);
}

[Dictionary]
internal sealed class MediaIdentity
{
    [Property(Access = PropertyAccess.Read)] public bool CanQuit = true;
    [Property(Access = PropertyAccess.Read)] public bool CanRaise = true;
    [Property(Access = PropertyAccess.Read)] public bool HasTrackList = false;
    [Property(Access = PropertyAccess.Read)] public string Identity = "Pear Music";
    [Property(Access = PropertyAccess.Read)] public string DesktopEntry = "pear-music";
    [Property(Access = PropertyAccess.Read)] public string[] SupportedUriSchemes = [];
    [Property(Access = PropertyAccess.Read)] public string[] SupportedMimeTypes = [];
}

[Dictionary]
internal sealed class MediaProperties
{
    [Property(Access = PropertyAccess.Read)] public string PlaybackStatus = "Stopped";
    [Property(Access = PropertyAccess.Read)] public IDictionary<string, object> Metadata = new Dictionary<string, object>();
    [Property(Access = PropertyAccess.Read)] public long Position;
    [Property(Access = PropertyAccess.Read)] public double MinimumRate = 1;
    [Property(Access = PropertyAccess.Read)] public double MaximumRate = 1;
    [Property(Access = PropertyAccess.Read)] public bool CanGoNext;
    [Property(Access = PropertyAccess.Read)] public bool CanGoPrevious;
    [Property(Access = PropertyAccess.Read)] public bool CanPlay;
    [Property(Access = PropertyAccess.Read)] public bool CanPause;
    [Property(Access = PropertyAccess.Read)] public bool CanSeek;
    [Property(Access = PropertyAccess.Read)] public bool CanControl = true;
    public string LoopStatus = "None";
    public bool Shuffle;
    public double Rate = 1;
    public double Volume = 1;
}

// The desktop talks directly to managed code. Playback and the local library
// continue to work on systems without a D-Bus session or with another owner.
internal sealed class DesktopMedia : IMediaRoot, IMediaTransport, IDisposable
{
    internal static readonly double[] PlaybackRates = [0.5, 0.75, 0.9, 1, 1.1, 1.25, 1.5, 1.75, 2];
    private const string Path = "/org/mpris/MediaPlayer2";
    private const long Second = 1_000_000;
    public ObjectPath ObjectPath => Path;
    public event Action<PropertyChanges>? PropertiesChanged;
    public event Action<long>? Seeked;
    private readonly Action<string, double> control;
    private readonly object gate = new();
    private readonly MediaIdentity identity = new();
    private readonly MediaProperties player = new();
    private readonly Connection? bus;
    private Track? track;
    private long updated, seekTarget = -1;
    private volatile bool disposed;

    public DesktopMedia(Action<string, double> control)
    {
        this.control = control;
        if (Address.Session is not { Length: > 0 } address) return;
        bus = new Connection(address);
        _ = RegisterAsync(bus);
    }

    private async Task RegisterAsync(Connection connection)
    {
        try
        {
            await connection.ConnectAsync().ConfigureAwait(false);
            await connection.RegisterObjectAsync(this).ConfigureAwait(false);
            await connection.RegisterServiceAsync("org.mpris.MediaPlayer2.pear_music", ServiceRegistrationOptions.None)
                .ConfigureAwait(false);
        }
        catch (Exception e)
        {
            if (!disposed) Console.Error.WriteLine($"Desktop media controls unavailable ({e.GetType().Name}).");
            connection.Dispose();
        }
    }

    public void Dispose()
    {
        disposed = true;
        bus?.Dispose();
    }

    private Task Send(string name, double value = 0)
    {
        if (!disposed) control(name, value);
        return Task.CompletedTask;
    }

    public Task RaiseAsync() => Send("raise");
    public Task QuitAsync() => Send("quit");
    public Task NextAsync() => Send("next");
    public Task PreviousAsync() => Send("previous");
    public Task PlayAsync() => Send("play");
    public Task PauseAsync() => Send("pause");
    public Task PlayPauseAsync() => Send("toggle");
    public Task StopAsync() => Send("stop");
    public Task OpenUriAsync(string uri) => Task.FromException(
        new DBusException("org.freedesktop.DBus.Error.NotSupported", "Open music from Pear Music."));

    public Task SeekAsync(long offset)
    {
        long target;
        lock (gate)
        {
            if (track is not { Duration: > 0 }) return Task.CompletedTask;
            long now = Position();
            target = offset > track.Duration - now ? -1 : offset < -now ? 0 : now + offset;
            seekTarget = target;
        }
        return target == -1 ? NextAsync() : Send("seek", (double)target / Second);
    }

    public Task SetPositionAsync(ObjectPath trackId, long position)
    {
        lock (gate)
        {
            if (track is not { Duration: > 0 } || trackId.ToString() != track.Id ||
                position < 0 || position > track.Duration) return Task.CompletedTask;
            seekTarget = position;
        }
        return Send("seek", (double)position / Second);
    }

    public Task<IDisposable> WatchPropertiesAsync(Action<PropertyChanges> handler) =>
        SignalWatcher.AddAsync(this, nameof(PropertiesChanged), handler);
    public Task<IDisposable> WatchSeekedAsync(Action<long> handler) =>
        SignalWatcher.AddAsync(this, nameof(Seeked), handler);

    public Task SetAsync(string property, object value)
    {
        if (property == nameof(player.Shuffle) && value is bool enabled)
            return Send("setShuffle", enabled ? 1 : 0);
        if (property == nameof(player.LoopStatus) && value is string mode && mode is "None" or "Playlist" or "Track")
            return Send("setRepeat", mode == "Track" ? 2 : mode == "Playlist" ? 1 : 0);
        if (value is double v && double.IsFinite(v))
        {
            if (property == nameof(player.Volume)) return Send("volume", Math.Clamp(v, 0, 1));
            if (property == nameof(player.Rate) && v == 0) return PauseAsync();
            if (property == nameof(player.Rate))
            {
                lock (gate)
                {
                    if (v == player.Rate) return Task.CompletedTask;
                    if (v < player.MinimumRate || v > player.MaximumRate)
                        return Task.FromException(new DBusException("org.freedesktop.DBus.Error.InvalidArgs", "Unsupported playback rate."));
                }
                return Send("setRate", PlaybackRates.MinBy(rate => Math.Abs(rate - v)));
            }
        }
        return Task.FromException(new DBusException("org.freedesktop.DBus.Error.InvalidArgs", "Unsupported property value."));
    }

    private static Task<object> Read(object obj, string property) =>
        obj.GetType().GetField(property)?.GetValue(obj) is object value ? Task.FromResult(value)
            : Task.FromException<object>(new DBusException("org.freedesktop.DBus.Error.UnknownProperty", "Unknown property."));
    Task<object> IMediaRoot.GetAsync(string property) => Read(identity, property);
    Task<MediaIdentity> IMediaRoot.GetAllAsync() => Task.FromResult(identity);
    Task<object> IMediaTransport.GetAsync(string property)
    {
        lock (gate)
            return property == nameof(player.Position) ? Task.FromResult<object>(Position()) : Read(player, property);
    }
    Task<MediaProperties> IMediaTransport.GetAllAsync()
    {
        lock (gate)
            return Task.FromResult(new MediaProperties
            {
                PlaybackStatus = player.PlaybackStatus,
                Metadata = player.Metadata,
                Position = Position(),
                Rate = player.Rate,
                MinimumRate = player.MinimumRate,
                MaximumRate = player.MaximumRate,
                CanPlay = player.CanPlay,
                CanPause = player.CanPause,
                CanSeek = player.CanSeek,
                CanGoPrevious = player.CanGoPrevious,
                CanGoNext = player.CanGoNext,
                Shuffle = player.Shuffle,
                LoopStatus = player.LoopStatus,
                Volume = player.Volume
            });
    }

    private long Position()
    {
        long elapsed = player.PlaybackStatus == "Playing"
            ? (long)(Stopwatch.GetElapsedTime(updated).Ticks * player.Rate / 10) : 0;
        long current = player.Position + elapsed;
        return track is { Duration: > 0 } ? Math.Min(current, track.Duration) : current;
    }

    // A JsonValue created directly from an integer cannot be cast to double,
    // even though both deserialize as a number after a JSON round trip.
    private static double Number(JsonNode? node)
    {
        if (node is not JsonValue value) return double.NaN;
        if (value.TryGetValue<double>(out var d)) return d;
        if (value.TryGetValue<int>(out var i)) return i;
        return value.TryGetValue<long>(out var l) ? l : double.NaN;
    }

    private static long Micros(JsonNode? node)
    {
        var seconds = Number(node);
        return seconds is > 0 and < 4e12 ? (long)Math.Round(seconds * Second) : 0;
    }

    internal static double RateFor(JsonObject state)
    {
        var rate = Number(state["rate"]);
        return state["track"]?["stationId"] == null && (bool?)state["canRate"] != false &&
            rate >= PlaybackRates[0] && rate <= PlaybackRates[^1] ? rate : 1;
    }

    private sealed record Track(string Id, string Title, string Artist, string Album, string Url, string Art, long Duration)
    {
        public static Track? From(JsonObject state)
        {
            if (state["track"] is not JsonObject song) return null;
            string Text(string key) => song[key]?.ToString().Replace("\0", "") ?? "";
            var title = Text("title");
            var artist = Text("artist");
            var album = Text("album");
            var id = Text("id");
            if (id == "" && title == "") return null;
            if (id == "") id = $"{title}\n{artist}\n{album}";
            var hash = Convert.ToHexStringLower(SHA256.HashData(Encoding.UTF8.GetBytes(id)));
            return new Track($"{Path}/track/{hash}", title, artist, album, Text("url"), Text("artwork"), Micros(state["duration"]));
        }

        // Never ask the desktop to load an arbitrary URL or disclose a local path.
        private static bool PublicUrl(string url, bool art) =>
            Uri.TryCreate(url, UriKind.Absolute, out var uri) && uri.Scheme == "https" &&
            uri.IsDefaultPort && uri.UserInfo == "" &&
            (art ? uri.Host.EndsWith(".mzstatic.com", StringComparison.Ordinal) : uri.Host == "music.apple.com");

        public Dictionary<string, object> Metadata()
        {
            var result = new Dictionary<string, object>
            {
                ["mpris:trackid"] = new ObjectPath(Id),
                ["xesam:title"] = Title,
                ["xesam:album"] = Album
            };
            if (Artist != "") result["xesam:artist"] = new[] { Artist };
            if (Duration > 0) result["mpris:length"] = Duration;
            if (PublicUrl(Url, false)) result["xesam:url"] = Url;
            if (PublicUrl(Art, true)) result["mpris:artUrl"] = Art;
            return result;
        }
    }

    public void Update(JsonObject state)
    {
        if (disposed || bus == null) return;
        var next = Track.From(state);
        var now = next == null ? 0 : Micros(state["position"]);
        if (next is { Duration: > 0 }) now = Math.Min(now, next.Duration);
        bool seek;
        List<KeyValuePair<string, object>>? changed = null;
        void Set<T>(ref T field, T value, string name) where T : notnull
        {
            if (EqualityComparer<T>.Default.Equals(field, value)) return;
            field = value;
            (changed ??= []).Add(new(name, value));
        }
        lock (gate)
        {
            bool loaded = next != null;
            bool confirmed = seekTarget >= 0 && Math.Abs(now - seekTarget) < Second;
            bool jumped = Math.Abs(now - Position()) > Second;
            seek = next is { Duration: > 0 } && next.Id == track?.Id && now != player.Position && (confirmed || jumped);
            if (confirmed || jumped || next?.Id != track?.Id) seekTarget = -1;
            if (next != track) Set(ref player.Metadata, next?.Metadata() ?? [], nameof(player.Metadata));
            track = next;
            player.Position = now;
            updated = Stopwatch.GetTimestamp();
            Set(ref player.PlaybackStatus, !loaded ? "Stopped" : (bool?)state["playing"] == true ? "Playing" : "Paused", nameof(player.PlaybackStatus));
            var level = Number(state["volume"]);
            if (double.IsFinite(level))
                Set(ref player.Volume, Math.Clamp(level, 0, 1), nameof(player.Volume));
            Set(ref player.CanPlay, loaded, nameof(player.CanPlay));
            Set(ref player.CanPause, loaded, nameof(player.CanPause));
            bool canSkip = loaded && state["track"]?["stationId"] == null;
            bool canRate = canSkip && (bool?)state["canRate"] != false;
            Set(ref player.MinimumRate, canRate ? PlaybackRates[0] : 1, nameof(player.MinimumRate));
            Set(ref player.MaximumRate, canRate ? PlaybackRates[^1] : 1, nameof(player.MaximumRate));
            Set(ref player.Rate, canRate ? RateFor(state) : 1, nameof(player.Rate));
            Set(ref player.CanGoPrevious, canSkip, nameof(player.CanGoPrevious));
            Set(ref player.CanGoNext, canSkip, nameof(player.CanGoNext));
            Set(ref player.Shuffle, (bool?)state["shuffle"] == true, nameof(player.Shuffle));
            Set(ref player.LoopStatus, Number(state["repeat"]) switch
            {
                1 => "Playlist", 2 => "Track", _ => "None"
            }, nameof(player.LoopStatus));
            Set(ref player.CanSeek, next is { Duration: > 0 }, nameof(player.CanSeek));
        }
        if (changed != null) PropertiesChanged?.Invoke(new PropertyChanges(changed.ToArray(), []));
        if (seek) Seeked?.Invoke(now);
    }
}
