# Verification

The C# app and managed tests target .NET 10 and treat compiler warnings
as errors. Automated account tests use synthetic responses. Earlier live
checks are identified separately below.

## Repeatable checks

From the repository root, install the dependencies in the
[README](README.md), plus Node.js for the JavaScript tests. Run both commands.

```bash
PEAR_TEST_MEDIA=1 ./build.sh
./tests/check-player.sh
```

The first command runs the managed suite and builds the release, including
the local Atmos helper using Rust 1.99 or newer and Cargo. With
the environment variable set, the media checks use a private D-Bus
session and a silent libmpv output. Check the output for skipped codec
tests if FFmpeg or ffprobe is missing. The second command exercises the
Apple playback adapters with simulated page and MusicKit responses and
the Cider bridge with in-memory plugin fixtures.

- **Apple Music** checks windowless playback and reconnection, the explicit
  sign-in window, resuming the requested song, parsing shared song links,
  matching the subscription storefront while keeping the selected chart
  region, rejecting non-player origins, reconnecting after the player
  closes and handling previews. Library tests cover album and playlist
  links, tracks without catalog matches, favorite filters and pagination.
  Radio tests cover the subscription region,
  canceling a delayed start, pausing and rejoining a station, switching
  stations, switching back to songs and ignoring track boundaries.
- **Video tests** check catalog types, shared links, switching storefronts,
  sign-in, distinguishing video from animated cover art, controls,
  one end event per video and returning to windowless audio.
- **Progressive playback** checks delayed and incomplete HTTP bodies,
  forward seeks, cancellation, cleanup, codec identification, reuse of
  an in-progress transfer for an offline save and all four filename
  patterns. The optional media tests hold back part of a FLAC or ALAC
  file until libmpv has started playing through a silent output.
- **Desktop playback** checks MPRIS transport commands, track IDs, seek
  bounds, shuffle, repeat, volume, radio capabilities and metadata.
  Synthetic WAV and FLAC tracks exercise source sample rate and
  channels, pause, seek, replay, replacement,
  end-of-track and error recovery.
- **Theme file tests** check palette, translucency and version 4 glass
  settings, legacy imports, slider bounds, contrast adjustments and
  exclusion of account data.
- **Library and sharing** checks catalog responses, playlists, favorites,
  queue order, playback history and Discord activity over a test socket.
- **Source matching** checks song IDs, Unicode file names, artist and
  album matching, ambiguous copies, symbolic links, files removed after
  indexing and priority for explicit HTTPS links.
- **Download tests** check redirects, cancellation, partial responses,
  collision handling and saved track associations. The encoder tests
  compare decoded PCM hashes for 16-bit WAV and 24-bit ALAC, check AAC
  conversion and verify that an existing FLAC stays byte-identical.

## Music tools

- The room tests use a loopback listener with a temporary invitation.
  They check unauthorized requests, a foreign origin, malformed links,
  restricted controls, valid song requests and shutdown.
- Synthetic listening tests cover LRC parsing, timing, seeking boundaries,
  smart playlist rules, local storage and simulated LRCLIB responses.
- Output tests use simulated devices to check routing to a selected sink,
  default fallback and the separation of unrelated playback streams.
- The catalog tests verify fallback to public search after a rejected
  developer token. They also exercise the chart cache across a change
  from a connected API session to a session without credentials.
- Synthetic library requests exercise song, video and album additions,
  delayed acknowledgements and cancellation. These tests leave real
  Apple Music libraries unchanged.

## C# playback engine

`PlaybackEngineTests` checks rapid selections, Stop during a delayed
player launch and repeated end notifications. With `PEAR_TEST_MEDIA=1`,
the engine overlaps two silent local decks, checks speed and volume
during the handoff, retires the first deck and seeks while paused.
These tests use a simulated subscription session.

The optional Firefox check requires network access and a Firefox build
supporting the WebDriver BiDi viewport command. It uses a temporary profile.
It checks the Apple Music home page for a 160 × 120 viewport, no first
contentful paint and detectable guest controls. It checks that the notification
channel is isolated from the page, and checks the embedded library adapter.
A canvas video stream must stay blocked while a muted Web Audio stream
plays and delivers an event. The test suspends and relaunches Firefox,
then verifies that the new audio tab still blocks video. It leaves the
signed-in profile alone and plays no song.

```bash
PEAR_TEST_FIREFOX=1 dotnet run --project tests/Tests.csproj -c Release -- --check-surfaces
```

To check a subscription separately, start a song in Pear and press
**Ctrl+I**. Look for Firefox under **Engine**. Check that playback
continues past the preview, try a pause and a seek, then switch tracks
twice. A guest check alone cannot verify subscription playback.

The managed suite also simulates overlapping library reads, a canceled
write during a cold restart, expired authorization and paused playback.
It checks that only an idle hidden window closes, and that waking it
does not submit requests before a fresh authorization check. See the
[performance audit](docs/PERFORMANCE.md) for the measurement procedure.

## Song switching

The JavaScript tests simulate an adjacent match, insertion at the end of
a queue, a different upcoming item, a rejected insert or skip, a changed
media type, preview-only playback, radio and a newer selection arriving
while an insert is pending. The tests verify the selected ID and whether
the player needed to pause or replace its queue.

With a warm, authorized in-memory `IMusicSurface`, we timed 11 requests
per condition from `ApplePlayer.PlayTrack` to the matching playing state.
The median recognition time with a simulated 150 ms readiness delay fell
from 301 to 181 ms. At 350 ms it fell from 601 to 361 ms. An immediately
ready player stayed at 0.2 ms. Pear polls more frequently during the
first 1.5 seconds of an authorized start and near the end of a song.
These measurements exclude the network, actual playback and rendering.

## Private Gecko runtime

`FirefoxRuntimeTests` checks runtime selection, invalid overrides and
separate Nightly and stable profile paths. `GeckoInstallerTests` checks
archive selection, signature status parsing, key fingerprints, invalid
signatures and build metadata. A matching build requests only the listing
and metadata. Invalid or missing metadata must still go through archive
verification. `GeckoScheduleTests` checks the timer, launcher paths,
retry limits and protection of unrelated unit files. These tests use fixtures.

On a systemd desktop, enable monthly checks in **Preferences → Private Gecko**.
Use `systemctl --user list-timers pear-music-gecko-update.timer` to verify
the first day of the next month. Disable and re-enable the timer to check
that the setting persists. The following checks validate the generated
units and the local schedule without triggering an update.

```sh
systemd-analyze --user verify pear-music-gecko-update.timer pear-music-gecko-update.service
systemd-analyze calendar --iterations=3 '*-*-01 00:00:00'
```

For a live installation test, run `pear-music --install-gecko` under
a fresh user data directory. Check that the `current` symlink resolves
to a verified Nightly release. Repeating the install should keep that
build selected. On a signed-in desktop the private Nightly build
`20261216095257` passed the read-only library checks below. This check
did not test protected playback.

## Firefox library fallback

With no developer credentials, start `pear-music --library`. A saved
player sign-in should load your library without a visible browser or
autoplay. Check the Songs, Albums, Artists and Playlists tabs, then
Pear favorites and Radio. For a signed-out profile, expect an Apple
sign-in action and access to local favorites. Opening a view sends no
library changes.

`SignInTests` exercises hidden session reuse, direct API priority and
discarding replies after a disconnect. `AppleSessionTests` uses synthetic
responses for library, favorites and playlist requests, including cancellation
and failed writes. `tests/session.test.mjs` runs the browser adapter against
a simulated MusicKit instance and checks the allowed routes, account changes
and data returned to Pear.

A read-only test with a signed-in Firefox profile and no API keys loaded
songs, albums, artists, playlists, favorites and regional stations. It also
read a song’s favorite status. Playback stayed stopped. Mutations through
this adapter have only been tested with simulated responses.

## Apple Music API

API access and subscription playback have separate authorization paths.
The managed suite uses in-memory HTTP handlers. It needs no Apple account,
MusicKit key, desktop keyring or connection to Apple.

- `AppleApiTests` checks request method, origin, bearer authorization and
  Music User Token scope. A synthetic Thai subscriber browsing Japanese
  charts exercises the separation between storefront and catalog region.
  Search cases cover punctuation, Unicode, empty results and video IDs.
  Invalid credentials, canceled calls, malformed JSON, invalid storefronts,
  HTTP errors and simulated timeouts exercise failure handling. The tests
  check that synthetic tokens and private error details stay out of
  exceptions and console output.
- `AppleCredentialsTests` signs a developer token with a temporary P-256 key
  in memory. It verifies the ES256 signature, encoding, IDs and 30-day
  lifetime, rejects the wrong curve, checks saved credential parsing and
  inspects the fixed `secret-tool` arguments without starting it.
- `AppleConsentTests` uses an ephemeral loopback listener and synthetic
  credentials. It checks origin and session validation, encrypted replies,
  replay rejection, cancellation, denial and cleanup.
  `tests/consent.test.mjs` simulates the browser and MusicKit, including
  the click to authorize and the encrypted return to Pear. Neither test
  confirms that Apple accepts a particular developer token or browser origin.
- `AppleApiCollectionsTests` exercises resource IDs, pagination, incomplete
  favorites and delayed confirmation of adds and removals.
  `ApplePlaylistsTests` checks editable playlists, creation and appending
  songs using simulated requests. Local tests cover merging favorites by
  catalog ID, unmatched songs and queue order.
- `VariantTests` checks the read-only `audioVariants` lookup with the direct
  API and simulated player. It verifies storefront selection, token scope,
  song IDs, recognized formats, duplicates, missing metadata, malformed
  replies and cancellation. `tests/session.test.mjs` checks the browser
  adapter against a simulated MusicKit instance. The format lookup accepts
  one song in the current storefront and returns only recognized variants.

To inspect [catalog formats](README.md#apple-music-catalog-formats) in a
connected session, play a catalog song and press **Ctrl+I**. Choose
**Check catalog formats** and check the storefront in the heading. Try
switching songs during the lookup. A late response should never label the
new song. A missing list should leave availability unknown. Neither this
check nor the simulated replies establish which stream Apple played.

For an optional live check, open **Preferences → Set up API**. Try a
developer token with **Use once**, check catalog search, then quit and
reopen. A preexisting saved connection should be unchanged. To test
personal access, choose **Authorize with Apple**, allow the popup and
approve access on Apple's page. Return to Pear, select **Use once** and
open **Apple Library**. Check that changing the chart region leaves your
library intact. Use a separate test keyring for **Check and save**,
**Load saved** and **Forget**. Check that a locked keyring lets startup
continue and that Forget removes the saved item. Keep tokens and private
keys out of screenshots, shell commands and test fixtures.

## Studio and signal routing

`StudioTests` generates a 48 kHz stereo impulse, opens it with Pear’s
impulse reader and checks identical channels and the calibrated response
of all ten bands against the selected curve within 0.25 dB. The spectrum
test feeds opposite-polarity 1 kHz stereo samples and silence directly to
the FFT. It also rejects invalid monitor names and checks the capture
command for disabled automatic links, fallback and reconnection. These
tests never start a recorder or connect to the desktop sound server.

For a manual check with a test audio session, play a local file in Pear.
Open **Music tools → Audio studio**, choose **Warm** and press **Apply EQ**. Reopen Studio
and check the ten slider positions. Start **Live spectrum**. In the
PipeWire graph, confirm that the meter’s only inputs come from the left
and right monitor ports on Pear’s private effect sink. A separate app
playing to its normal output should stay on that output. Minimize Pear
or close Studio and check that the meter disappears. Repeat with
**Bypass** and verify that the spectrum is unavailable until an effect
is active again.

## Auto Mix and stereo headphones

An isolated 48 kHz PipeWire graph with a null output and the actual
Avalonia client played two generated ten-second FLAC files at 440 Hz
and 880 Hz. With a three-second fade and glass enabled, both tones
were present in 28 consecutive 100 ms windows above 0.002 amplitude.
Minimum RMS across the measured 100 ms windows was 0.021.
This exercises local transitions. The Apple echo tests use generated
audio and cannot measure the delay of a live subscription stream.

The managed tests exercise the signal processing with generated audio.
They run without a PipeWire session.

- `AutoMixTests` checks 44.1, 48 and 96 kHz. It tests beat timing on a
  120 BPM pulse, the earlier bass handoff, bounded peaks during overlap,
  direct playback, echo decay and cancellation. It also checks short-track
  limits, repeat and skip rules, exclusions, Cider JSON import and settings
  round trips.
- `HeadphoneSceneTests` checks 44.1, 48, 88.2, 96, 176.4 and 192 kHz
  with the embedded KEMAR bank. It measures changes to out-of-phase
  tones at 40, 80 and 2,000 Hz and checks the mono sum, peak bounds,
  unsupported-rate bypass and interrupted fades. Both test classes check
  for managed allocations during processing after warm-up.

For a manual check, use a test PipeWire session with `pw-cli`, `pw-link`,
`pw-loopback`, `pactl` and `setpriv`. After building, run
`./build/managed/pear-music --mix` or press **Ctrl+Alt+M**.

1. Enable **Auto Mix**, set four seconds and press **Apply**. Play two
   downloaded songs from different albums with autoplay on and repeat-one
   off. Open **Audio details** during the overlap and look for
   **Crossfading**. Pause or seek during another transition. The outgoing
   song should stop. Turn **Mix manual skips** off and try **Next**.
2. Under **Mix controls and Cider import**, paste
   `{"data":{"enabled":true,"durationSec":5,"skipEnabled":false}}`.
   Choose **Preview settings** and verify a fixed five-second fade.
   Close without applying and reopen to confirm that the saved values
   stayed intact. Repeat with **Apply** and check persistence.
3. With a subscription, try **Apple Music transitions** on two full
   catalog songs from different albums. Listen for a brief outgoing
   echo. Only one player session should be active. Try radio, a video
   and repeat-one to check that they skip the echo.
4. Turn off Auto Mix and enable **Apple stereo headphone effect** on
   a named output. Check **Ctrl+I** during an Apple Music song for
   **KEMAR · stereo**. Compare another output with its switch off,
   then switch back. Local tracks and radio should bypass the effect.
5. Use `pw-link -l` to inspect the mixer links. The inputs should come
   from Pear’s two deck monitors. Other applications should retain
   their outputs. Turn both switches off and press **Apply**. Check
   that the temporary deck nodes disappear.

## Local Atmos

`AtmosTrackTests` runs a synthetic helper on Linux. It checks local path
and size limits, private working directories, mode selection, completion
messages, malformed WAV headers, invalid samples, cancellation and cleanup.
This covers the desktop handoff. Run the Rust tests separately to exercise
object decoding with synthetic scenes from the pinned oadec checkout.

```bash
cd decoder
cargo fmt --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked --release -- --include-ignored
```

The last command requires `ffmpeg` and `ffprobe`. It compares raw TrueHD
Atmos and E-AC-3 JOC renders against Matroska and MP4 remuxes in both
modes. It also checks height signals, rejection of ordinary stereo and
7.1 audio, corrupted data, no-overwrite behavior, sample bounds and
output permissions. If offline Cargo metadata is unavailable, set
`OADEC_ROOT` to the [pinned checkout](decoder/README.md#source-and-credits).

For a desktop check, press **Ctrl+Alt+A** or launch
`pear-music --atmos "/absolute/path/to/track.mka"`. Confirm that the
file is preselected and playback waits for **Render and play**. Use
an unprotected 48 kHz object track. Test **Headphones · Binaural** and
**Speakers · Stereo** on separate outputs. Check **Ctrl+I** for the
source codec, mode and 48 kHz float render. Reopen the dialog to verify
the mode saved for each output. Start a different song during rendering
and check that the helper exits and removes its temporary files. Repeat
with an ordinary E-AC-3 file and expect a rejection.

## Earlier desktop checks

The following observations predate the native Apple Music API and Studio
controls. They describe individual test runs and cannot establish current
account access, keyring behavior or spectrum routing.

### Firefox and spatial effects

The repeatable suite covers WebDriver endpoint parsing, player origin
checks, stream tags, stereo WAV validation, gain calibration and seeking
when Firefox reports an infinite media duration.

In a separate live check, Firefox 162 played a guest sample in headless
mode. With an authorized Firefox session and previews disabled, Pear
reported protected playback of a 429-second song. Seeking to 102 seconds
advanced past 104 seconds and the player paused. Firefox initially
reported an infinite duration on the audio element. Pear used the
MusicKit playback timeline until the element exposed a finite length.
This test used an isolated PipeWire output.

A private PipeWire server with a dummy sink received tagged and untagged
streams. Only the tagged streams moved through the effect. Switching
effects and bypassing worked during local playback and bypassing worked
during Firefox playback. All twelve privately supplied stereo responses
produced finite audio in both channels when fed synthetic noise. These
checks verify signal flow and do not measure subjective sound quality.

### Desktop checks

In an isolated X11 session, the client displayed a cached Thai chart.
A generated WAV named with the first song’s catalog ID was placed in
the test Music folder. Clicking the download arrow saved one FLAC
without opening an input dialog. A check mark appeared on the row and
the saved file appeared in Downloads. The test used synthetic audio.
The Preferences and mini player views were also opened.

The installed desktop process registered its MPRIS service and loaded
Avalonia. Its process mappings contained no Qt libraries.

A desktop test streamed a generated 24-bit, 96 kHz FLAC over an isolated
HTTPS server. The server withheld the end of the file while the test
clicked the download arrow beside the playing track. One GET produced
both playback and a byte-identical offline file. This used no Kapple
process and no subscription audio.

### Earlier playback and library checks

The following observations predate the direct REST library. They document
the previous player and desktop tests. They do not verify live Apple API
access with the new credential dialog.

### Library, typography and radio

With an authorized session, the release player fetched the Favorite Songs
playlist, resolved an album from a favorite song, browsed library artists,
albums and playlists, and loaded live radio stations. These checks did
not modify favorites. Separate desktop fixtures
exercised the album grid, track list and back navigation without copying
account data into the repository.

A separate signed-in Firefox test loaded seven regional stations. With
previews disabled, Pear played Apple Music 1, paused, rejoined the
broadcast and switched to a second live station. An isolated PipeWire
output showed audio during playback and zero connected streams after
each pause. Checking the output caught a case where pausing the media
element briefly changed the controls while the broadcast kept playing.
The test confirmed that pausing through MusicKit stopped the live stream.

On two live stations, Pear received timed song metadata, matched the
song against the subscription catalog and read its favorite status.
Switching stations and pausing cleared the previous song. Rejoining
restored the current song. These radio checks made no account changes.

An isolated desktop test with a simulated Apple account saved a radio
song using the player heart, checked it in Pear favorites and toggled
it with **Ctrl+L** in the mini player. Adapter tests cover multiple
editions, missing or ambiguous IDs and a late catalog response after a
song change, station switch or stop.

At 980 × 698 and 1440 × 804, check the expanded and collapsed navigation,
search, Discover, Radio, Downloads and the mini player. An isolated font
check resolved English, French and Thai to the bundled Google Sans and
Japanese, Chinese and Korean to Noto Sans CJK JP on the test system.

### Desktop playback

On KDE Wayland, a cold launch with a saved Apple session followed by Play
and Next registered only the Pear window with the window manager.
PipeWire reported active, unmuted stereo output for both selections.
Playback was paused after the check. An independent test with a fresh
profile and `--sign-in` opened the Apple form in a visible window.

### Music video check

An isolated, muted player using an authorized Apple session reported
a protected 273-second music video with a nonzero frame size. Playback
advanced, seeking to 100 seconds worked and pause stopped the video.
This was a check of one video and subscription.

### Earlier check of subscription duration

A subscriber signed in through the dedicated Apple Music window and
started a song in the desktop client. The player reported 200.08 seconds.
After resuming at 9.52 seconds, the playback position advanced past the
90-second preview boundary to 99.23 seconds. Pause and seek returned
the player to 9.52 seconds. This was a live check of one subscription
and track. The automated suites use no Apple account.

To repeat the playback check, leave previews disabled and use
**Preferences → Player sign-in**. Keep account details in Apple’s form.
Choose a song longer than three minutes in Discover. Check the duration,
let the song play past 90 seconds without seeking, then try pause, resume
and seek.

## Cider plugins and appearance

Use the [compatibility checker](tools/cider-compat.md) for per-plugin
findings. Static REA analysis of six selected JavaScript modules from
Cider 4.0.17 for Linux identified plugin registration, component
registries, the event bus and the shape of the host API. Pear uses
independent implementations. No Cider code or account is needed.
Static inspection did not measure Cider at runtime or prove that a
particular plugin works. The isolated worker tests also cover local
modules, cycles, re-exports and lazy imports. Catalog tests use simulated
responses for each allowed resource, deny private routes and check that
unapproved fields and credentials never reach plugins.

Open **Preferences → Appearance → Liquid Ass**. A fresh install should start
with **Regular** at 70% **Intensity**. Try **Clear**, **Frosted**, **Vivid**
and **Crystal**, then open **Fine tune**. Change **Diffusion**,
**Accent tint** and **Roundness**. Export the theme, choose **Reset**,
then import the theme and check that the look and slider values return.
Switch glass off and restart Pear. The standard layout should persist.
Turn glass back on and check that your settings remain.

Try both intensity limits and open **Auto Mix**. At full intensity the
edges should bend the underlying colors while text stays sharp. The
[glass harness](tools/glass/README.md) compares packed materials and
rendered pixels with the pinned Rust library. Run
`tools/glass/check-flash.sh` after publishing the app locally to check
the background during repeated sidebar selections and shuffle changes.

The managed suite checks Cider manifests, archive paths, storage, removal,
sandbox arguments and command validation. Queue tests check catalog
filtering, the 100-song limit, distinct keys for repeated tracks and
rejection of stale selections. The Node tests exercise the bridge with
synthetic fixtures, including player tags, media lists, queue updates,
mini-player events, nested settings, dialogs and context menus.

Run the second command with the [optional runtime](README.md#cider-plugins)
on a local X11 or XWayland display. It runs a synthetic plugin in the
isolated WebKitGTK worker. The plugin registers a page, reads a route
parameter, checks a timed TTML cue, opens a dialog and uses a context
menu. It requests pause, copies the updated track title, selects the
second copy of a queued song and toggles playback. The test inspects the
requests without using an Apple account, live playback or the clipboard.

```bash
node --test tests/cider.test.mjs
PEAR_TEST_CIDER=1 dotnet run --project tests/Tests.csproj --configuration Release
```

- Press **Ctrl+Alt+X**, use **Open folder** on [Phrase tools](examples/cider)
  and install it. Check that **Replay 12 seconds** appears in **Ctrl+Shift+P**
  only while the plugin runs. Try it on a seekable song with playback
  permission off, then stop and rerun with permission on. Only the second
  attempt should seek. Decline **Copy track and artist** during catalog
  playback and check that the clipboard stays unchanged.
- In an offline WebKitGTK worker on Xvfb, [Centered Lyrics](https://marketplace.cider.sh/plugins/20)
  showed the current and upcoming synthetic lyric lines and
  [Better Visualizer](https://marketplace.cider.sh/plugins/30) drew six bars
  from simulated spectrum levels. To test live levels, apply a Pear EQ
  or spatial effect, allow spectrum sharing and open **Now Playing**.
- Under **Preferences → Appearance → Customize**, edit a swatch, press
  **Esc** and confirm the draft was discarded. Apply a new palette, enable
  **Window translucency**, change opacity and export the theme. Reimport
  after choosing another palette. Verify the colors and opacity return,
  text stays opaque and the window stays solid without compositing.

## Listening tools and network output

- The C# suite simulates Last.fm and Libre.fm authorization, signed requests
  and ignored submissions. It checks Maloja server addresses, JSON requests
  and rejected submissions. It also covers separate credential scopes,
  listening timers, cancellation, pauses, seeks and replay. These tests
  use fake HTTP handlers and leave real accounts and keyring entries alone.
- For a live check, press **Ctrl+Shift+F** and connect test accounts.
  All sharing switches should start off. Enable **Share Now Playing** on
  Libre.fm and **Scrobble songs** on Maloja. Play an eligible catalog song
  past halfway. Check that only Libre.fm announces it and only Maloja
  records it. Enable Last.fm scrobbling, play another song past halfway
  and verify one entry on each enabled history. Disconnect one service
  and restart to check the others retain their settings. Live checks
  change the connected accounts’ histories.
- Check the lyric editor with a local test song. Enter two lines and a
  companion line, tap F8 on each cue, save and export. Reopen immersive
  lyrics and click the second line. Check the resulting playback position.
- In **Edit & sync**, start with `[00:02] First`, `Middle` and
  `[00:06] Last` on separate lines. **Fill times** should place the
  middle line at four seconds and leave both existing times alone.
  Choose **Undo** and verify the untimed line returns.
- Fill the times again. Under **Community lyrics → Contribute**, keep a
  **Version** with a credit and note. Export the LRC and reopen it under
  **Versions**. Check the credit, compare the proposed cues, and verify
  that keeping the same file twice leaves a single version. Return to
  the editor, enter three new untimed lines, and use **Copy times** on
  that version. Confirm the words stay intact and the cues are at two,
  four and six seconds. Check **Undo** before saving.
- Automated lyric tests cover all four contribution types, stale edits,
  translations after retiming, instrumental breaks, invalid files,
  duplicate imports, per-song limits and removal.
- Import a renamed example plugin. Check that disabling it removes its
  commands from the palette and that removing it survives a restart.
  Automated tests cover malformed files, duplicate fields, allowed actions,
  clip boundaries and seek throttling.
- Room tests use loopback and synthetic tracks. They cover permission checks,
  stale queue revisions, command validation and the mobile browser controls.
- On Linux the suite simulates a running RAOP discovery process reporting
  a module error on either output stream. Cast checks cover discovery
  records, receiver addresses, relay access, HTTP probes, waiting for
  the first audio write, disconnection during setup and cancellation.
  With FFmpeg, ffprobe and setpriv installed, a loopback test sends a
  synthetic tone through the production encoder and checks the received
  MP3 for 48 kHz stereo at 320 kbps. It also stops an active stream.
  These checks need no receiver.
- For hardware testing, use a trusted network and a test track. Discover
  each speaker separately, select it, change tracks and confirm sound.
  Repeat **Find devices** and check that stale Cast results disappear.
  Try **Cancel** during connection, **Stop casting** during playback
  and disconnecting the receiver during a separate run. Check that
  Pear returns to the previous output when available and that other
  desktop apps retain their outputs. Stop AirPlay discovery after
  switching away from its speaker. Verify that the temporary nodes
  are gone and the system default is unchanged.

### Marketplace startup checks

With an isolated X server and synthetic now-playing data, the
[opt-in startup check](tools/cider-compat.md#checking-real-plugin-startup)
received the following initial registrations. No plugin packages are bundled.

| Package identifier | Commands |
| --- | ---: |
| `sh.cider.audiolabs` | 16 |
| `dev.masterain.cider-netease-lyrics` | 2 |
| `daz-public-sources-lr` | 1 |
| `com.joelmgallant.spotify-link` | 2 |
| `dev.booploops.centered-immersive` | 1 |
| `me.thebroz.better-visualizer` | 2 |
| `org.yoreyore.immersive` | 3 |

These checks exercise module loading and plugin setup, including plugins
that register their own custom elements. They do not test third-party
services, actual song lyrics or live user account changes.
