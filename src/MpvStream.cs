// SPDX-License-Identifier: GPL-3.0-only
using System.Runtime.InteropServices;

namespace PearMusic;

// mpv knows only an opaque per-selection URI. A demux thread can block waiting
// for the next chunk, so none of these callbacks may acquire the player lock
// or call libmpv. The caller owns the ProgressiveAudio and its producer.
internal sealed class MpvStream
{
    private const string Scheme = "pear";
    private const int LoadingFailed = -13, Unsupported = -18, Generic = -20;
    [StructLayout(LayoutKind.Sequential)]
    private struct Info
    {
        public nint Cookie, Read, Seek, Size, Close, Cancel;
    }

    private delegate int OpenFn(nint user, nint uri, out Info info);
    private delegate long ReadFn(nint cookie, nint destination, ulong count);
    private delegate long SeekFn(nint cookie, long offset);
    private delegate long SizeFn(nint cookie);
    private delegate void NotifyFn(nint cookie);

    [DllImport("libmpv.so.2")]
    private static extern int mpv_stream_cb_add_ro(nint handle, string scheme, nint user, OpenFn open);

    // mpv holds function pointers until mpv_terminate_destroy returns. Keep
    // the delegates alive for that entire period, even between selections.
    private readonly OpenFn open;
    private static readonly ReadFn read = Read;
    private static readonly SeekFn seek = Seek;
    private static readonly SizeFn size = Size;
    private static readonly NotifyFn close = Close, cancel = Cancel;
    private sealed class Source(ProgressiveAudio audio)
    {
        public readonly string Uri = Scheme + "://" + Guid.NewGuid().ToString("N");
        public readonly ProgressiveAudio Audio = audio;
        public readonly CancellationTokenSource Stop = new();
        public volatile bool Failed;
    }

    private sealed class Cursor(Source source)
    {
        public readonly Source Source = source;
        public readonly CancellationTokenSource Stop = CancellationTokenSource.CreateLinkedTokenSource(source.Stop.Token);
        public readonly byte[] Buffer = new byte[65536];
        public long Offset;
    }

    private Source? current;
    public bool Failed => Volatile.Read(ref current)?.Failed == true;

    public MpvStream() => open = Open;

    public void Register(nint handle)
    {
        if (mpv_stream_cb_add_ro(handle, Scheme, 0, open) < 0) throw new InvalidOperationException();
    }

    public string Select(ProgressiveAudio audio)
    {
        var source = new Source(audio);
        Volatile.Write(ref current, source);
        return source.Uri;
    }

    public void Stop() => Interlocked.Exchange(ref current, null)?.Stop.CancelAsync();

    private int Open(nint user, nint uri, out Info info)
    {
        info = default;
        try
        {
            var source = Volatile.Read(ref current);
            if (source == null || Marshal.PtrToStringUTF8(uri) != source.Uri) return LoadingFailed;
            info.Read = Marshal.GetFunctionPointerForDelegate(read);
            info.Seek = Marshal.GetFunctionPointerForDelegate(seek);
            info.Size = Marshal.GetFunctionPointerForDelegate(size);
            info.Cancel = Marshal.GetFunctionPointerForDelegate(cancel);
            info.Close = Marshal.GetFunctionPointerForDelegate(close);
            info.Cookie = GCHandle.ToIntPtr(GCHandle.Alloc(new Cursor(source)));
            return 0;
        }
        catch (Exception) { return LoadingFailed; }
    }

    private static Cursor Get(nint cookie) => (Cursor)GCHandle.FromIntPtr(cookie).Target!;

    private static long Read(nint cookie, nint destination, ulong count)
    {
        Cursor? cursor = null;
        try
        {
            cursor = Get(cookie);
            var n = cursor.Source.Audio.Read(cursor.Offset, cursor.Buffer,
                (int)Math.Min(count, (ulong)cursor.Buffer.Length), cursor.Stop.Token);
            if (n > 0) Marshal.Copy(cursor.Buffer, 0, destination, n);
            cursor.Offset += n;
            return n;
        }
        catch (Exception)
        {
            if (cursor != null && !cursor.Stop.IsCancellationRequested) cursor.Source.Failed = true;
            return -1;
        }
    }

    private static long Seek(nint cookie, long offset)
    {
        try
        {
            var cursor = Get(cookie);
            long length = cursor.Source.Audio.Length;
            // A chunked M4A may otherwise stall on libavformat's initial
            // tail probe. mpv can still seek within its packet cache.
            if (length < 0) return Unsupported;
            if (cursor.Stop.IsCancellationRequested || offset < 0 || offset > length) return Generic;
            return cursor.Offset = offset;
        }
        catch (Exception) { return Generic; }
    }

    private static long Size(nint cookie)
    {
        try
        {
            long length = Get(cookie).Source.Audio.Length;
            return length < 0 ? Unsupported : length;
        }
        catch (Exception) { return Unsupported; }
    }

    private static void Cancel(nint cookie)
    {
        try { _ = Get(cookie).Stop.CancelAsync(); }
        catch (Exception) { /* Native callbacks cannot propagate a managed exception. */ }
    }

    private static void Close(nint cookie)
    {
        try
        {
            var handle = GCHandle.FromIntPtr(cookie);
            ((Cursor)handle.Target!).Stop.Dispose();
            handle.Free();
        }
        catch (Exception) { /* Native callbacks cannot propagate a managed exception. */ }
    }
}
