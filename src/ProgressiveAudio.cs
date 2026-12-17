// SPDX-License-Identifier: GPL-3.0-only
// StreamingPutWriter.Write and StreamingReader.Read/Abort ported from
// Kapple Music v1.3.0, engine/core/diskcache/diskcache.go (MIT).
// Copyright (c) 2026 Kapy2003 and portions (c) 2026 SilentOne.
// See third_party/Kapple-Music/LICENSE for the upstream license.
using Microsoft.Win32.SafeHandles;

namespace PearMusic;

// A single download feeds independent positional reads. Publish bytes only
// after the write completes. A reader that catches the writer waits for the
// next write, cancellation or final EOF, even when seeking ahead in the file.
internal sealed class ProgressiveAudio : IDisposable
{
    private readonly object gate = new();
    private readonly FileStream file;
    private readonly SafeFileHandle handle;
    private readonly TaskCompletionSource ready = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private readonly TaskCompletionSource completed = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private CancellationTokenSource? transfer;
    private long written, length = -1;
    private bool disposed;

    public string Path { get; }
    public long Length { get { lock (gate) return length; } }
    public Task Completed => completed.Task;

    public ProgressiveAudio()
    {
        Path = System.IO.Path.Combine(System.IO.Path.GetTempPath(), $"pear-{Guid.NewGuid():N}.tmp");
        var options = new FileStreamOptions
        {
            Mode = FileMode.CreateNew, Access = FileAccess.ReadWrite, Share = FileShare.Read | FileShare.Delete,
            Options = FileOptions.Asynchronous | FileOptions.DeleteOnClose, BufferSize = 0
        };
        if (OperatingSystem.IsLinux()) options.UnixCreateMode = UnixFileMode.UserRead | UnixFileMode.UserWrite;
        file = new FileStream(Path, options);
        handle = file.SafeFileHandle;
    }

    // The caller owns body and keeps it alive until the returned task finishes.
    public Task Pump(Stream body, long? size, CancellationToken token)
    {
        lock (gate)
        {
            ObjectDisposedException.ThrowIf(disposed, this);
            if (transfer != null) throw new InvalidOperationException("The stream has already started.");
            transfer = CancellationTokenSource.CreateLinkedTokenSource(token);
            token = transfer.Token;
            length = size ?? -1;
        }
        _ = Write(body, token);
        return Completed;
    }

    private async Task Write(Stream body, CancellationToken token)
    {
        try
        {
            token.ThrowIfCancellationRequested();
            if (length is 0 or < -1 or > Downloads.MaxInput) throw new InvalidDataException("Invalid audio size.");
            var bytes = new byte[64 * 1024];
            int n;
            while ((n = await body.ReadAsync(bytes, token).ConfigureAwait(false)) != 0)
            {
                if (written + n > Downloads.MaxInput || length >= 0 && written + n > length)
                    throw new InvalidDataException("The audio exceeded its size limit.");
                await RandomAccess.WriteAsync(handle, bytes.AsMemory(0, n), written, token).ConfigureAwait(false);
                lock (gate)
                {
                    written += n;
                    if (written >= 256 * 1024) ready.TrySetResult();
                    Monitor.PulseAll(gate);
                }
            }
            token.ThrowIfCancellationRequested();
            if (written == 0 || length >= 0 && length != written)
                throw new InvalidDataException("The audio transfer was incomplete.");
            lock (gate) length = written;
            completed.TrySetResult();
        }
        catch (Exception) when (token.IsCancellationRequested) { completed.TrySetCanceled(token); }
        catch (Exception e)
        {
            // A player may already have closed after the initial probe.
            if (completed.TrySetException(e)) _ = Completed.Exception;
        }
        finally
        {
            ready.TrySetResult();
            lock (gate) Monitor.PulseAll(gate);
        }
    }

    public async Task Ready(CancellationToken token)
    {
        await ready.Task.WaitAsync(token).ConfigureAwait(false);
        lock (gate) ObjectDisposedException.ThrowIf(disposed, this);
        if (Completed.IsCompleted) await Completed.ConfigureAwait(false);
    }

    public int Read(long offset, byte[] buffer, int count, CancellationToken token)
    {
        ArgumentOutOfRangeException.ThrowIfNegative(offset);
        if ((uint)count > buffer.Length) throw new ArgumentOutOfRangeException(nameof(count));
        if (count == 0) return 0;
        using var cancel = token.UnsafeRegister(static g => { lock (g!) Monitor.PulseAll(g); }, gate);
        lock (gate)
        {
            while (!disposed && offset >= written && !Completed.IsCompleted)
            {
                token.ThrowIfCancellationRequested();
                if (length >= 0 && offset >= length) return 0;
                Monitor.Wait(gate);
            }
            token.ThrowIfCancellationRequested();
            ObjectDisposedException.ThrowIf(disposed, this);
            if (Completed.IsCompleted) Completed.GetAwaiter().GetResult();
            if (offset >= written) return 0;
            count = (int)Math.Min(count, written - offset);
        }
        return RandomAccess.Read(handle, buffer.AsSpan(0, count), offset);
    }

    public void Dispose()
    {
        lock (gate)
        {
            if (disposed) return;
            disposed = true;
            // An active writer must finish using the response before its owner
            // sees Completed. Cancellation below interrupts the pending read.
            if (transfer == null) completed.TrySetCanceled();
            ready.TrySetResult();
            Monitor.PulseAll(gate);
        }
        try { transfer?.Cancel(); }
        finally
        {
            transfer?.Dispose();
            file.Dispose();
        }
    }
}
