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
        Check((bool?)await player.Evaluate(ApplePlayer.Kit) == true &&
            (bool?)await player.Evaluate("typeof globalThis.pearKit.request === 'function'") == true,
            "attach the validated library adapter once per document");
        Check((bool?)await player.Evaluate("Promise.resolve(window === window.top)") == true, "real async bridge");
        Check((bool?)await player.Evaluate("typeof globalThis.pearMediaChanged === 'undefined'") == true, "main world isolation");
        Check((bool?)await player.Evaluate(ApplePlayer.Script("Transport"), true) == true, "attach guest transport");
        Check((bool?)await player.Evaluate("""
            (async () => {
                for (let i = 0; i < 50; ++i) {
                    if (globalThis.pear.read(.7, false).status === 'guest')
                        return innerWidth === 160 && innerHeight === 120 &&
                            getComputedStyle(document.documentElement).opacity === '0' &&
                            !performance.getEntriesByName('first-contentful-paint', 'paint').length;
                    await new Promise(done => setTimeout(done, 200));
                }
                return false;
            })()
            """, true) == true, "hidden viewport skips content paint while real guest controls retain layout");
        Check((bool?)await player.Evaluate("""
            (async () => {
                const video = document.createElement('video');
                document.documentElement.appendChild(video);
                video.src = 'data:video/mp4,';
                video.autoplay = true;
                video.srcObject = document.createElement('canvas').captureStream(1);
                video.load();
                await video.play();
                return video.paused && !video.src && !video.srcObject && !video.currentSrc &&
                    video.readyState === 0 && video.preload === 'none' && !video.autoplay;
            })()
            """) == true, "video guard runs in the headless page before playback");
        Check((bool?)await player.Evaluate("typeof globalThis.pearMediaChanged === 'function'", true) == true,
            "real transport binding");
        // A muted, silent audio stream must still start and signal through
        // the transport world when headless video is suppressed.
        Check((bool?)await player.Evaluate("""
            (async () => {
                const audio = document.createElement('audio');
                document.documentElement.appendChild(audio);
                const context = new AudioContext();
                audio.muted = true;
                audio.srcObject = context.createMediaStreamDestination().stream;
                await audio.play();
                return !audio.paused && audio.readyState > 0;
            })()
            """) == true, "hidden audio is playable");
        await wake.Task.WaitAsync(TimeSpan.FromSeconds(8));
        await player.SuspendAsync();
        Check(!player.IsOpen, "idle Firefox released");
        await player.Navigate("https://music.apple.com/us/home", false);
        Check((bool?)await player.Evaluate("""
            !!HTMLVideoElement.prototype[Symbol.for('Pear.HiddenMedia')] &&
            getComputedStyle(document.documentElement).opacity === '0'
            """) == true, "new hidden session keeps video and painting disabled");
        Console.WriteLine("Firefox passed hidden paint, guest controls, video, isolated audio, suspend and restart checks.");
    }
}
