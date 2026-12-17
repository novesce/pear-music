// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Text.Json;
using static System.Buffers.Binary.BinaryPrimitives;

namespace PearMusic;

// The decoder receives one local file, no account session or remote URLs.
// Keep the private directory alive while libmpv may still reopen its WAV.
internal sealed class AtmosTrack : IDisposable
{
    private const int MaxFrames = 30 * 60 * 48000;
    private const string Invalid = "Couldn’t render this file. Choose unprotected TrueHD Atmos or E-AC-3 JOC audio up to 30 minutes long.";
    private readonly DirectoryInfo folder;
    private readonly string output;
    private Process? decoder;
    private int disposed;

    internal string FileUrl => new Uri(output).AbsoluteUri;
    internal string Codec { get; private set; } = "";
    internal string Name { get; }
    internal bool Binaural { get; }

    private AtmosTrack(string name, bool binaural)
    {
        Name = name;
        Binaural = binaural;
        folder = Directory.CreateTempSubdirectory("pear-atmos-");
        output = Path.Combine(folder.FullName, "render.wav");
        AppDomain.CurrentDomain.ProcessExit += OnExit;
    }

    internal static Task<AtmosTrack> Open(string absolutePath, bool binaural, CancellationToken token) =>
        OpenWithHelper(absolutePath, binaural, token, Path.Combine(AppContext.BaseDirectory, "pear-atmos"));

    // Only the test harness substitutes a helper. Production never searches PATH.
    internal static async Task<AtmosTrack> OpenWithHelper(string absolutePath, bool binaural,
        CancellationToken token, string helper)
    {
        token.ThrowIfCancellationRequested();
        if (!Path.IsPathFullyQualified(helper) || !File.Exists(helper))
            throw new InvalidDataException("This build is missing the local Atmos decoder.");
        using var limit = CancellationTokenSource.CreateLinkedTokenSource(token);
        limit.CancelAfter(TimeSpan.FromMinutes(10));
        AtmosTrack? track = null;
        try
        {
            await Task.Run(async () =>
            {
                var name = CheckInput(absolutePath);
                track = new AtmosTrack(name, binaural);
                await track.Render(helper, absolutePath, limit.Token).ConfigureAwait(false);
            }, limit.Token).ConfigureAwait(false);
            token.ThrowIfCancellationRequested();
            return track!;
        }
        catch (Exception)
        {
            track?.Dispose();
            token.ThrowIfCancellationRequested();
            // Neither decoder diagnostics nor exception messages can be trusted
            // to exclude the user's path, metadata or file contents.
            throw new InvalidDataException(limit.IsCancellationRequested ? "Local Atmos rendering timed out." : Invalid);
        }
    }

    private static string CheckInput(string path)
    {
        if (path.Length > 4096 || !Path.IsPathFullyQualified(path) || path.Any(char.IsControl) ||
            Path.GetFullPath(path) != path)
            throw new InvalidDataException();
        var source = new FileInfo(path);
        if (!source.Exists || source.LinkTarget != null || source.Length <= 0) throw new InvalidDataException();
        bool supported = source.Extension.ToLowerInvariant() switch
        {
            ".thd" or ".truehd" or ".mlp" or ".eac3" or ".ec3" => source.Length < 512L * 1024 * 1024,
            ".mkv" or ".mka" or ".mp4" or ".m4v" or ".m4a" or ".mov" => source.Length <= 16L * 1024 * 1024 * 1024,
            _ => false
        };
        if (!supported) throw new InvalidDataException();
        string title = Path.GetFileNameWithoutExtension(source.Name).Trim();
        if (title.Any(c => char.GetUnicodeCategory(c) == System.Globalization.UnicodeCategory.Format))
            return "Local Atmos track";
        return title.Length == 0 ? "Local Atmos track" : title;
    }

    private async Task Render(string helper, string path, CancellationToken token)
    {
        string mode = Binaural ? "binaural" : "stereo";
        var start = new ProcessStartInfo(helper)
        {
            UseShellExecute = false, WorkingDirectory = folder.FullName, RedirectStandardInput = true,
            RedirectStandardOutput = true, RedirectStandardError = true, ArgumentList = { mode, path, output }
        };
        start.Environment.Clear();
        start.Environment["PATH"] = "/usr/bin:/bin";
        start.Environment["LANG"] = "C.UTF-8";
        start.Environment["TMPDIR"] = folder.FullName;
        token.ThrowIfCancellationRequested();
        using var process = decoder = Process.Start(start) ?? throw new IOException();
        var errors = process.StandardError.BaseStream.CopyToAsync(Stream.Null, token);
        byte[] response = new byte[4097];
        int size;
        try
        {
            process.StandardInput.Close();
            size = await process.StandardOutput.BaseStream.ReadAtLeastAsync(response, response.Length,
                throwOnEndOfStream: false, cancellationToken: token).ConfigureAwait(false);
            if (size == response.Length) throw new InvalidDataException();
            await process.WaitForExitAsync(token).ConfigureAwait(false);
            if (process.ExitCode != 0) throw new InvalidDataException();
        }
        finally
        {
            KillDecoder();
            await process.WaitForExitAsync().ConfigureAwait(false);
            decoder = null;
            await errors.ConfigureAwait(false);
        }
        using var json = JsonDocument.Parse(response.AsMemory(0, size),
            new JsonDocumentOptions { MaxDepth = 3, AllowDuplicateProperties = false });
        var result = json.RootElement;
        string? codec = result.GetProperty("codec").GetString();
        if (codec is not ("TrueHD Atmos" or "E-AC-3 JOC") || result.GetProperty("mode").GetString() != mode ||
            !result.GetProperty("frames").TryGetInt32(out int frames) || frames is < 1 or > MaxFrames)
            throw new InvalidDataException();
        CheckWave(output, frames, token);
        Codec = codec;
    }

    // Independently validate the entire render, including its sample count,
    // before routing it to the player. Only 48 kHz stereo float32 is expected.
    private static void CheckWave(string path, int frames, CancellationToken token)
    {
        var file = new FileInfo(path);
        long dataSize = frames * 8L;
        if (file.LinkTarget != null || file.Length < dataSize + 44 || file.Length > dataSize + 4096)
            throw new InvalidDataException();
        using var wave = file.OpenRead();
        Span<byte> header = stackalloc byte[40];
        wave.ReadExactly(header[..12]);
        if (!header[..4].SequenceEqual("RIFF"u8) || ReadUInt32LittleEndian(header[4..]) != wave.Length - 8 ||
            !header[8..12].SequenceEqual("WAVE"u8)) throw new InvalidDataException();
        bool format = false, audio = false;
        while (wave.Position < wave.Length)
        {
            wave.ReadExactly(header[..8]);
            uint size = ReadUInt32LittleEndian(header[4..]);
            long next = wave.Position + size + (size & 1);
            if (next > wave.Length || !audio && wave.Position > 4096) throw new InvalidDataException();
            if (header[..4].SequenceEqual("fmt "u8))
            {
                if (format || size is not (16 or 18 or 40)) throw new InvalidDataException();
                wave.ReadExactly(header[..(int)size]);
                int tag = ReadUInt16LittleEndian(header);
                bool floating = size == 40
                    ? tag == 0xfffe && ReadUInt16LittleEndian(header[16..]) == 22 &&
                      ReadUInt16LittleEndian(header[18..]) == 32 && ReadUInt32LittleEndian(header[20..]) is 0 or 3 &&
                      new Guid(header[24..]) == new Guid("00000003-0000-0010-8000-00aa00389b71")
                    : tag == 3 && (size == 16 || ReadUInt16LittleEndian(header[16..]) == 0);
                if (!floating || ReadUInt16LittleEndian(header[2..]) != 2 || ReadUInt32LittleEndian(header[4..]) != 48000 ||
                    ReadUInt32LittleEndian(header[8..]) != 384000 || ReadUInt16LittleEndian(header[12..]) != 8 ||
                    ReadUInt16LittleEndian(header[14..]) != 32) throw new InvalidDataException();
                format = true;
            }
            else if (header[..4].SequenceEqual("data"u8))
            {
                if (!format || audio || size != dataSize) throw new InvalidDataException();
                var buffer = new byte[65536];
                while (wave.Position < next)
                {
                    token.ThrowIfCancellationRequested();
                    int length = (int)Math.Min(buffer.Length, next - wave.Position);
                    wave.ReadExactly(buffer.AsSpan(0, length));
                    for (int offset = 0; offset < length; offset += 4)
                    {
                        float sample = ReadSingleLittleEndian(buffer.AsSpan(offset));
                        if (!float.IsFinite(sample) || Math.Abs(sample) > 1) throw new InvalidDataException();
                    }
                }
                audio = true;
            }
            wave.Position = next;
        }
        if (!audio) throw new InvalidDataException();
    }

    private void KillDecoder()
    {
        try { if (decoder is { HasExited: false } child) child.Kill(entireProcessTree: true); }
        catch (Exception e) when (e is InvalidOperationException or System.ComponentModel.Win32Exception or AggregateException) { }
    }

    private void OnExit(object? sender, EventArgs args) => Dispose();

    public void Dispose()
    {
        if (Interlocked.Exchange(ref disposed, 1) != 0) return;
        AppDomain.CurrentDomain.ProcessExit -= OnExit;
        KillDecoder();
        try { folder.Delete(recursive: true); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    }
}
