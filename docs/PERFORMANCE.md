# Pear Music performance audit

The baseline is Pear Music [`afe9c9e`](https://github.com/novesce/pear-music/tree/afe9c9e), targeting .NET 10 on Linux.
The inventory covered 122 C# files under [`src/`](../src), about 22,600 lines including generated code.
The two priorities were the hidden Firefox player at idle and temporary glass buffers during redraws.

## Measured baseline

Apple Library was open with a signed-in private Firefox Nightly session. Playback stayed stopped
throughout a 12-second sample. CPU uses one logical processor as 100%.

| Scope | Median proportional memory (PSS) | Mean CPU |
| --- | ---: | ---: |
| Pear desktop process alone | 241 MiB | 0.5% |
| Pear and all its child processes | 1,077 MiB | 71.8% |

Firefox's media decoder had active HEVC threads even with playback stopped. This identifies
background video work. The measurement does not identify which specific page elements caused it.
The desktop process is included in the total. Shared memory is apportioned between processes.

Cider 4.0.9.1 used about 998 MiB PSS at its purchase sign-in screen with a fresh profile on a
virtual desktop. The sessions differed in account state, content and display backend. These figures
cannot establish which client uses fewer resources while streaming music.

## Repeating the measurement

1. Launch a Release build in a dedicated user service. Record the build, runtime, display backend,
   window size, account state and enabled effects. Keep other applications and the test page stable.
2. Record Discover before opening Apple Library, then measure Library with playback stopped.
   Check MPRIS playback status at both ends. Measure warm idle and idle after browser suspension
   separately. Paused playback with a resumable track is a different workload.
3. Read the unit's `ControlGroup` with `systemctl --user show`. Once per second for 12 seconds,
   enumerate its processes from `cgroup.procs` under `/sys/fs/cgroup`. Sum the `Pss:` values in
   `/proc/PID/smaps_rollup` at each sample, divide by 1,024 for MiB, then take the median.
4. Sum changes in user and system CPU ticks from fields 14 and 15 of `/proc/PID/stat` across
   consecutive samples. Divide by `getconf CLK_TCK` and elapsed seconds, then multiply by 100.
   Check decoder thread activity separately. Short-lived processes may escape sampling.
5. For redraws, repeat the same resize and dialog sequence. Compare managed allocation volume,
   garbage collections and frame times separately from idle PSS. Record the graphics driver.
   The [glass checks](../tools/glass/README.md) cover pixel parity and flicker.

## Phase 1 workload and allocation map

Paths below are relative to [`src/`](../src). Sizes are baseline limits or arithmetic estimates.
They are not measured savings. Different features run at different times.

| Workload | Cost and verification target |
| --- | --- |
| Apple Music | `ApplePlayer.cs` kept a live document and polled every 1.5 seconds at idle. `MusicSurface.cs` and `FirefoxConnection.cs` exchange JSON over WebDriver BiDi. Check that headless audio suppresses background video while visible sign-in, selected videos, radio and track changes still work. |
| Glass | `LiquidGlass.cs`, `GlassPipeline.cs` and `GlassDevice.cs` used packed input and output (4 bytes each per pixel) plus float RGBA upload and readback (16 bytes each). At the 720,000-pixel target in `MainWindow.Glass.cs`, that is about 27.5 MiB of managed arrays per large pane per redraw, excluding backdrop, bitmap and GPU storage. Check reuse and cancellation while resizing. |
| Catalog and artwork | `Catalog.cs` and `AppleApi.cs` buffer responses. `AppleCollection.cs` retains loaded pages. `ArtworkCache.cs` limits concurrent loads to four and trims completed entries toward 96 covers or four million square-image pixels. Test long scrolling sessions with mixed cover sizes. |
| Local library and queue | `Client.cs` serializes commands through an unbounded channel. `Library.cs` locks and reads a fresh snapshot, serializes the result and commits changes atomically. Its 32 MiB file limit excludes parsed objects and copies. Check bursts of playlist edits and queue selections. |
| Local lossless audio | `ProgressiveAudio.cs` spools up to 1 GiB in the OS temp directory. `MpvStream.cs` copies each read through a 64 KiB cursor buffer. `LocalPlayer.cs` also enables mpv's seek cache for these streams. Test cancellation, seeking and replay. |
| FLAC and Atmos | `FlacEncoder.cs` launches external tools and decodes the saved result for verification. `AtmosTrack.cs` validates a complete stereo float WAV. At 48 kHz, 30 minutes requires about 659 MiB of sample storage. On this machine `/tmp` was tmpfs, so unmapped temporary files can consume RAM or swap outside process PSS. |
| Mixing and headphones | `MixGraph.cs` starts PipeWire helpers and a separate `MixWorker.cs` process. `AutoMix.cs` reserves 3,072,000 bytes for stereo history. `HeadphoneScene.cs` applies a 256-tap filter at 48 kHz or 1,024 taps at 192 kHz. Check silence, tails and callback allocations across rates. |
| Impulses and spectrum | `ImpulseResponse.cs` can allocate about 11.8 MiB for a maximum WAV and a channel of double-precision taps. `SpatialOutput.cs` delegates convolution to PipeWire. `StudioMonitor.cs` feeds 4,096-frame FFTs to `Studio.cs`. Test Studio and plugin meters together for duplicate capture work. |
| Casting | `CastRelay.cs` sends 48 kHz stereo PCM to FFmpeg for a live 320 kb/s MP3 stream. Count the capture and encoder processes for Cast. Measure `AirPlay.cs` separately with its actual destination. |
| Plugins and integrations | `CiderWorker.cs` starts an isolated WebKit worker per active plugin. `CiderSession.cs` bounds outgoing messages to 12. Compare idle and active plugins separately. Exercise `DesktopMedia.cs`, `DiscordPresence.cs` and `ListeningRoom.cs` with state changes and connected clients. |

For a playback comparison, use the same account, track, position, volume, output and effects in
both clients. Repeat after warm-up. PSS excludes dedicated GPU memory and system-wide services
outside the sampled group, including a separately running PipeWire server.


## Phase 2 implementation

The hidden player uses a document-start guard in the private Apple Music tab.
On current Nightly it requests a 160 × 120 viewport. A transparent document
root suppresses visible content while preserving the element geometry used
by the isolated transport. Hiding the whole DOM with `display: none` broke
guest detection in a temporary profile. With the transparent root, fresh US
and Thai guest pages each produced a single-color viewport and no first
contentful paint. Removing the rule in those test profiles triggered first
contentful paint in both. This does not eliminate JavaScript, layout, all
compositor work or audio decoding. Interactive windows skip both changes.

Firefox closes after a 45-second quiet period with no selected track. A new
document must report MusicKit authorization before a cached connection can
submit a request. The adapter sends only method, route and body on subsequent
calls. Repeated polls reuse their script, target and envelope. WebDriver writes
share a UTF-8 buffer under the send lock. Replies own their parsed data. Buffers
larger than 64 KiB are released after the message.

The .NET 10 Release test in `tests/FirefoxRuntimeTests.cs` measured 776,000
managed bytes for 1,000 original WebDriver command encodes and zero for the
same warmed, cached read. It excludes populating the cache and doing the I/O.
Asynchronous operations, JSON results and UI objects still allocate.

Glass rendering now uses a single native RGBA staging buffer for upload and
readback, then composites into the caller's packed ARGB span. Its lifetime
ends in a `finally` block, including cancellation. CPU-side panel pixel storage
drops from 40 to 20 bytes per pixel. The warmed sidebar and player test measured
14,409,384 managed bytes before and 1,442,976 after, including 1,440,680 bytes
for the retained output. This excludes GPU memory and the native staging buffer.
Shutdown cancels outstanding renders and awaits the active worker's context
release before closing the UI dispatcher.
Run the [pixel and allocation checks](../tools/glass/README.md) to reproduce.

The [project](../PearMusic.csproj) enables `AllowUnsafeBlocks`, `TieredCompilation`
and `TieredPGO`, with `OptimizationPreference` set to `Speed`. Tiered PGO is
already a .NET 10 default. These settings make the intended JIT configuration
explicit. Native AOT remains off because the current D-Bus proxies, runtime
serialization and plugin interfaces need dynamic code or reflection. The
measured changes come from avoiding work and reusing storage.
