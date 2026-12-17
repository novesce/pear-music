// SPDX-License-Identifier: GPL-3.0-only
using PearMusic;

internal static class PlayerSurfaceTests
{
    private static void Check(bool ok, string detail)
    {
        if (!ok) throw new Exception("Player surface check failed: " + detail);
    }

    internal static async Task Run()
    {
        if (Environment.GetEnvironmentVariable("PEAR_TEST_FIREFOX") != "1") return;
        var root = Directory.CreateTempSubdirectory("pear-guest-");
        try { await Guest(root.FullName); }
        finally { root.Delete(true); }
    }

    // Temporary Firefox profile. Apple sign-in and playback stay untouched.
    private static async Task Guest(string profile)
    {
        await using var player = new MusicSurface(profile);
        var wake = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        player.MediaChanged += () => wake.TrySetResult();
        await player.Navigate("https://music.apple.com/us/home", false);
        Check((bool?)await player.Evaluate("Promise.resolve(window === window.top)") == true, "real async bridge");
        Check((bool?)await player.Evaluate("typeof globalThis.pearMediaChanged === 'undefined'") == true, "main world isolation");
        Check((bool?)await player.Evaluate("""
            (() => {
                if (typeof globalThis.pearMediaChanged !== 'function') return false;
                const video = document.createElement('video');
                document.documentElement.appendChild(video);
                const canvas = document.createElement('canvas');
                canvas.getContext('2d').fillRect(0, 0, 10, 10);
                video.srcObject = canvas.captureStream(1);
                return true;
            })()
            """, true) == true, "real transport binding");
        await wake.Task.WaitAsync(TimeSpan.FromSeconds(8));
        Console.WriteLine("Firefox passed the isolated media event check.");
    }
}
