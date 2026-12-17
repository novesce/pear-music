// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using PearMusic;

internal static class AtmosTrackTests
{
    private static void Check(bool value, string detail)
    {
        if (!value) throw new Exception("Atmos renderer check failed: " + detail);
    }

    private static byte[] Wave(bool extended = false, float sample = .25f)
    {
        using var stream = new MemoryStream();
        using var writer = new BinaryWriter(stream);
        writer.Write("RIFF"u8);
        writer.Write(36 + 16 + (extended ? 24 : 0));
        writer.Write("WAVEfmt "u8);
        writer.Write(extended ? 40 : 16);
        writer.Write((ushort)(extended ? 0xfffe : 3));
        writer.Write((ushort)2);
        writer.Write(48000);
        writer.Write(384000);
        writer.Write((ushort)8);
        writer.Write((ushort)32);
        if (extended)
        {
            writer.Write((ushort)22);
            writer.Write((ushort)32);
            writer.Write(3);
            writer.Write(new Guid("00000003-0000-0010-8000-00aa00389b71").ToByteArray());
        }
        writer.Write("data"u8);
        writer.Write(16);
        for (int i = 0; i < 4; i++) writer.Write(sample);
        return stream.ToArray();
    }

    internal static async Task Run()
    {
        if (!OperatingSystem.IsLinux()) return;
        var root = Directory.CreateTempSubdirectory("pear-atmos-test-");
        try
        {
            string FileAt(string name) => Path.Combine(root.FullName, name);
            string helper = FileAt("fake decoder");
            string input = FileAt("private track #1 $(echo).MKA");
            string Record() => File.ReadAllText(input + ".output").TrimEnd();
            // This synthetic helper never opens media. Require separate arguments,
            // a new output, a private working directory and no inherited HOME.
            File.WriteAllText(helper, """
                #!/bin/sh
                set -eu
                touch "$0.called"
                test "$#" = 3 && test -z "${HOME-}" && test "$TMPDIR" = "$PWD" || exit 2
                test ! -e "$3" && test "$3" = "$PWD/render.wav" || exit 2
                printf '%s\n' "$3" > "$2.output"
                printf '%s\n' "$1" > "$2.mode"
                touch intermediate
                case "$(cat "$2")" in
                    hang) echo $$ > "$2.pid"; exec sleep 60 ;;
                    error) head -c 131072 /dev/zero >&2; echo "$2" >&2; exit 1 ;;
                    flood) head -c 65536 /dev/zero; exit 0 ;;
                    link) ln -s "$2.wav" "$3" ;;
                    *) cp "$2.wav" "$3" ;;
                esac
                cat "$2.json"
                """);
            File.SetUnixFileMode(helper, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
            const string stereo = """{"mode":"stereo","codec":"E-AC-3 JOC","frames":2}""";
            const string headphones = """{"mode":"binaural","codec":"TrueHD Atmos","frames":2}""";
            Task<AtmosTrack> Open(bool binaural = false, CancellationToken token = default) =>
                AtmosTrack.OpenWithHelper(input, binaural, token, helper);

            async Task Reject(string path, bool launched = false)
            {
                File.Delete(input + ".output");
                File.Delete(helper + ".called");
                try
                {
                    using var unexpected = await AtmosTrack.OpenWithHelper(path, false, default, helper)
                        .WaitAsync(TimeSpan.FromSeconds(5));
                }
                catch (InvalidDataException ex)
                {
                    Check(ex.InnerException == null && ex.Message.Length < 200 &&
                        !ex.Message.Contains("private") && !ex.Message.Contains(root.Name), "redacted diagnostics");
                    Check(File.Exists(helper + ".called") == launched, "input checked before decoder launch");
                    if (launched) Check(!Directory.Exists(Path.GetDirectoryName(Record())), "failure cleanup");
                    return;
                }
                throw new Exception("Unexpectedly accepted a malformed Atmos fixture.");
            }
            File.WriteAllText(input, "success");
            foreach (bool binaural in new[] { false, true })
            {
                byte[] wave = Wave(binaural);
                File.WriteAllBytes(input + ".wav", wave);
                File.WriteAllText(input + ".json", (binaural ? headphones : stereo) + "\n");
                using var track = await Open(binaural);
                string wav = Record(), directory = Path.GetDirectoryName(wav)!;
                Check(new Uri(track.FileUrl).LocalPath == wav && File.ReadAllBytes(wav).SequenceEqual(wave),
                    "escaped local WAV URL");
                Check(track.Name == "private track #1 $(echo)" && track.Binaural == binaural, "title and mode");
                Check(track.Codec == (binaural ? "TrueHD Atmos" : "E-AC-3 JOC"), "validated codec");
                Check(File.ReadAllText(input + ".mode").Trim() == (binaural ? "binaural" : "stereo"), "decoder arguments");
                Check((File.GetUnixFileMode(directory) & (UnixFileMode)63) == 0, "private render directory");
                track.Dispose();
                Check(!Directory.Exists(directory) && File.Exists(input), "release render and intermediate files");
            }
            File.WriteAllText(input + ".json", stereo);
            await Reject(new Uri(input).AbsoluteUri);
            await Reject("https://example.invalid/private.mka");
            await Reject("relative.mka");
            await Reject(FileAt("missing.mka"));
            File.CreateSymbolicLink(FileAt("symlink.thd"), input);
            await Reject(FileAt("symlink.thd"));
            File.WriteAllText(FileAt("private.mp3"), "x");
            await Reject(FileAt("private.mp3"));
            string raw = FileAt("huge.ec3");
            using (var large = File.Create(raw)) large.SetLength(512L * 1024 * 1024);
            await Reject(raw);
            string container = FileAt("huge.mka");
            using (var large = File.Create(container)) large.SetLength(16L * 1024 * 1024 * 1024 + 1);
            await Reject(container);
            File.WriteAllText(input, "");
            await Reject(input);
            foreach (string action in new[] { "error", "link", "flood" })
            {
                File.WriteAllText(input, action);
                await Reject(input, true);
            }
            Check(File.Exists(input + ".wav"), "link rejection preserves target");
            File.WriteAllText(input, "success");
            foreach (string bad in new[] { "", "{}", stereo + "\n" + stereo, headphones,
                stereo.Replace("2}", "0}"), stereo.Replace("2}", "86400001}"), stereo.Replace("2}", "3}"),
                stereo.Replace("2}", "2,\"frames\":2}"), stereo.Replace("E-AC-3 JOC", "private") })
            {
                File.WriteAllText(input + ".json", bad);
                await Reject(input, true);
            }
            File.WriteAllText(input + ".json", stereo);
            foreach (var invalid in new[] { Wave()[..^1], Wave(sample:float.NaN), Wave(sample:1.1f), Wave(sample:float.NegativeInfinity) })
            {
                File.WriteAllBytes(input + ".wav", invalid);
                await Reject(input, true);
            }
            foreach (int offset in new[] { 0, 4, 8, 12, 16, 20, 22, 24, 28, 32, 34, 36, 40 })
            {
                var broken = Wave();
                broken[offset] ^= 1;
                File.WriteAllBytes(input + ".wav", broken);
                await Reject(input, true);
            }

            File.WriteAllText(input, "hang");
            using var stop = new CancellationTokenSource();
            using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(5));
            var pending = Open(token:stop.Token);
            int pid;
            while (!File.Exists(input + ".pid") || !int.TryParse(File.ReadAllText(input + ".pid"), out pid))
                await Task.Delay(10, deadline.Token);
            using var child = Process.GetProcessById(pid);
            stop.Cancel();
            foreach (var task in new[] { pending, Open(token:stop.Token) })
            {
                try { using var result = await task.WaitAsync(deadline.Token); throw new Exception("Expected cancellation."); }
                catch (OperationCanceledException ex) when (ex.CancellationToken == stop.Token) { }
            }
            Check(child.HasExited && !Directory.Exists(Path.GetDirectoryName(Record())), "cancellation reaps helper and render");
        }
        finally { root.Delete(true); }
    }
}
