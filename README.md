<p align="center"><img src="assets/pear-music.svg" width="100" height="100" alt=""></p>

# Pear Music

An independent **Apple Music client for Linux**, built with C# and Avalonia.
Listen to your library, tune in to [live radio](#live-radio), watch music
videos and sync song favorites. Songs and radio play in the background
while you use the desktop app.

[Binary packages](#binary-packages) · [Build on Arch or CachyOS](#install-on-arch-linux-or-cachyos) · [Sign in](#play-apple-music) · [Keyboard shortcuts](#controls-and-preferences) · [Verification](VERIFICATION.md)

The [experimental native player](native/README.md) is a separate C11, Wayland and Vulkan build.
It includes Discover, Apple Library, favorites, timed lyrics, playlists, downloads and music tools.
Use **Preferences → Appearance** to adjust Liquid Ass, scroll speed or motion.
See [native compatibility](native/README.md#data-and-compatibility) for remaining differences.

| What you want to do | Where to start |
| --- | --- |
| Find a song or open an Apple Music link | **Ctrl+K** searches the catalog and accepts links. |
| Save a song across devices | Click its heart. **Pear favorites** combines Apple Music favorites with songs saved on this device. |
| Save a song you hear on the radio | Open **Radio** with **Ctrl+6**, pick a station and click the heart beside the song. |
| Play your own lossless music | [Stream FLAC, ALAC or WAV](#stream-lossless-audio) from a direct link or [save an offline copy](#save-and-play-flac-files). |
| Blend songs or customize headphone playback | Press **Ctrl+Alt+M** for [Auto Mix](#auto-mix) and the [Apple stereo headphone effect](#apple-stereo-headphone-effect). |
| Play a local TrueHD Atmos or E-AC-3 JOC track | Press **Ctrl+Alt+A** for [Local Atmos](#local-atmos). |
| Check the formats Apple offers for a song | Open **Audio details** with **Ctrl+I** and choose [Check catalog formats](#apple-music-catalog-formats). |
| Browse a private library or edit playlists | Open **Apple Library** with **Ctrl+1** and [sign in](#play-apple-music) once. |
| Equalize playback, follow lyrics or host a listening room | Open [Music tools](#music-tools) with **Ctrl+T**. |
| Send audio to a speaker | Open **Audio output** with **Ctrl+Shift+O** for [AirPlay and Google Cast](#network-speakers). |
| Time lyrics or exchange LRC versions | **Ctrl+Alt+Y** opens the [lyric editor](#lyrics-playlists-and-statistics). |
| Share a listening history | Set up [scrobbling](#scrobbling) for Last.fm, Libre.fm or Maloja. |
| Add commands | Manage [Pear plugins](#command-plugins) with **Ctrl+Shift+X** or [Cider plugins](#cider-plugins) with **Ctrl+Alt+X**. |
| Customize playback | Import [stereo effects](#spatial-effects), save profiles or enable [Discord Rich Presence](#discord-rich-presence). |

**No developer account is needed.** Pear uses its own hidden Firefox
player for your Apple Music subscription and library. Public search and
charts run directly in C# without starting Firefox. Full tracks require
a subscription. Local playback uses libmpv and works offline.
Subscription tracks cannot be downloaded or exported by Pear.

## Moving from Girlie Music

Close Girlie Music before you first launch **Pear Music**. The command is
`pear-music`, and the desktop entry and window class are `pear-music` too.
On Arch, install `pear-music-bin` to follow future releases.

Pear reuses your local library, playlists, history, settings, plugins,
private Firefox installation and profile. On first launch it renames
the existing `girlie-music` directories under the XDG configuration, data
and cache roots to `pear-music` and leaves relative links for old paths.
It recognizes the old downloads folder in your Music directory and reads
its track index. Your existing Apple and Last.fm keyring entries stay in
the desktop keyring. Apple may still ask you to sign in if a session expired.

Pear skips existing destinations, symbolic links and unsafe paths.
If you already have both directories, back them up before reconciling
them. Pear keeps the new directory intact. If you enabled monthly
Firefox Nightly updates, the app transfers the unmodified systemd timer
after it verifies the new one is active.

## Binary packages

On **Arch Linux or CachyOS** (x86-64), install
[pear-music-bin](https://aur.archlinux.org/packages/pear-music-bin) from the AUR.

```sh
yay -S pear-music-bin
```

On **Ubuntu** (amd64), download the
`pear-music_*_amd64.deb` from the newest
[Pear Music release in Avernella Packaging](https://github.com/novesce/avernella-packaging/releases?q=pear-music).
The release notes identify the Ubuntu version used for the build.
In the directory containing that one download, run

```sh
sudo apt install ./pear-music_*_amd64.deb
```

Both packages include the .NET desktop player (`/usr/bin/pear-music`) and
the native Wayland player (`/usr/bin/pear-native`). The native player needs
io_uring and a Vulkan driver with `VK_EXT_descriptor_heap`. Close one
player before using the same private Apple Music profile in the other.
For Apple Music, install [private Gecko](#private-gecko) inside Pear
or use an existing native Firefox installation with protected media enabled.

If you previously used `./install.sh`, your per-user launcher and menu entry
may still take precedence. Run `/usr/bin/pear-music` to try the packaged
version. Both installations use the same preferences and library.

Each push to `main` starts a [Debian build](https://github.com/novesce/pear-music/actions/workflows/debian.yml)
on GitHub's `ubuntu-latest` runner for each new first-parent commit. The job
summary records the Ubuntu version used to compile the package. The separate
[Avernella workflow](https://github.com/novesce/avernella-packaging/actions/workflows/pear-music.yml)
checks the queue every five minutes, builds and tests releases on
`ubuntu-latest`, and updates `pear-music-bin` on the AUR. Scheduling and tests can delay
publication. The AUR recipe checks the published Debian package's SHA-256 and
repackages it for pacman.

## Install on Arch Linux or CachyOS

The installer targets **Linux x86-64**. Use an X11 desktop or enable
XWayland on Wayland. Install the build and playback dependencies first.

```bash
sudo pacman -S --needed git dotnet-sdk rust ffmpeg mpv dbus gnupg tar xz alsa-lib gtk3 util-linux fontconfig libx11 libice libsm libxrandr libxrender libxcursor xorg-xwayland
```

Source builds require the .NET 10 SDK and **Rust 1.99 or newer** with
Cargo. Omit `rust` if you already have a suitable toolchain through
`rustup`. The first build restores NuGet packages and fetches the pinned
Rust dependencies for the [local decoder](decoder/README.md).

Auto Mix, the Apple stereo headphone effect and the stereo convolver
are optional. On a PipeWire desktop, check that `pipewire`,
`pipewire-pulse` and `libpulse` are installed. The mixer uses `pw-cli`,
`pw-link`, `pw-loopback`, `pactl` and `setpriv`. For
Apple Music, set up [private Gecko](#private-gecko) or use a recent
Firefox build with WebDriver BiDi and protected media support. For optional credential storage install `libsecret`
on Arch or `libsecret-tools` on Debian and enable a Secret Service keyring.

Build, test and install Pear Music under your home directory.

```bash
git clone https://github.com/novesce/pear-music.git
cd pear-music
./install.sh
~/.local/bin/pear-music
```

You can also launch **Pear Music** from your application menu. The
installer leaves a running copy alone. To update, run `git pull --ff-only`
and `./install.sh` in the checkout, then restart the app. To try the
previous installed release once, launch with
`PEAR_RELEASE=previous ~/.local/bin/pear-music`.

The per-user build needs the .NET 10 runtime to launch.
If you already have the SDK in `~/.dotnet`, you can omit `dotnet-sdk`.
Pear embeds [Google Sans](assets/fonts/GoogleSans.ttf) for the interface,
including Thai. Install system fonts for scripts outside its coverage.
On Arch, `noto-fonts-cjk` provides Japanese, Chinese and Korean glyphs.
No global font settings are changed.

## Private Gecko

On Linux x86-64, open **Preferences → Private Gecko → Install Nightly**
or run `pear-music --install-gecko`. Pear downloads an unmodified
[Firefox Nightly build from Mozilla](https://archive.mozilla.org/pub/firefox/nightly/latest-mozilla-central/)
into your user account. No system browser or root access is needed.
The Debian and AUR packages include the installer. Neither ships a browser.

Pear checks the archive with GnuPG against the [Mozilla release key](https://blog.mozilla.org/security/2026/08/10/updated-gpg-key-for-signing-firefox-and-thunderbird-releases/)
and its pinned signing subkey before extracting it. If Mozilla changes
signing keys, update Pear before retrying. Use **Check for updates** in
the same dialog to install newer builds. Pear checks Mozilla’s build
metadata first and skips the archive when the installed build matches.
If the metadata is unavailable, it checks the signed archive (about 100 MB).
Earlier builds stay in the releases folder. The next player launch uses
the new runtime. Updates leave active playback alone.

### Monthly updates

After installing the private runtime, turn on **Preferences → Private
Gecko → Monthly updates**. This optional systemd user timer runs at
midnight local time on the first of each month, even when Pear is closed.
It catches up after a missed check when your user session next runs.
Failed checks retry up to three times at 30-minute intervals.
This schedule updates only Pear’s private copy.

You can also manage the schedule from a terminal.

```sh
pear-music --monthly-gecko on
systemctl --user list-timers pear-music-gecko-update.timer
journalctl --user -u pear-music-gecko-update.service
```

Turn the switch off or run `pear-music --monthly-gecko off` to
disable the schedule. Manual checks remain available without systemd.

The private copy runs in a separate process. Audio and library access stay
hidden. Sign-in and video playback open a visible window. Nightly uses
its own profile, so you may need to sign in once when switching from stable.
Your default browser and regular Firefox profile are unchanged.

Pear prefers its private runtime. If absent it looks for system Nightly,
Firefox, then Firefox ESR. Set `PEAR_FIREFOX` to an absolute executable
path to override this choice. For example, to run with a stable installation
on Arch, use `PEAR_FIREFOX=/usr/bin/firefox pear-music`.

## Connect the Apple Music API

**Developer setup is optional.** Open **Apple Library** or run
`pear-music --library`. Pear checks its existing Firefox sign-in
automatically. If prompted, sign in once in Apple's window. The same
session handles favorites, playlists, library browsing and regional radio.
Your password, browser cookies and sign-in tokens stay in Firefox.

To switch back from a configured API, open **Preferences → Set up API**
or press **Ctrl+Shift+K** and choose **Use Firefox**. This keeps saved
API credentials in your keyring. Choose **Load saved** to reconnect them.
A missing, locked or expired developer connection falls back to the player.
With a catalog-only token, the player still handles your personal library.
A failed save is never resent through a different connection.

If you prefer direct C# API requests, the four steps in the same window
link to Apple's developer portal. You can also launch the guide with
`pear-music --api-setup`.

1. **Account**. To create your own developer token, use an Account Holder
   or Admin account in the [Apple Developer Program](https://developer.apple.com/programs/enroll/).
   Sign in to [Apple Developer](https://developer.apple.com/account/).
   Find the [Team ID](https://developer.apple.com/help/glossary/team-id/)
   in **Membership details** and enter it in Pear.
2. **Media ID**. Open [Identifiers](https://developer.apple.com/account/resources/identifiers/list).
   Use **+ → Media IDs** to register a unique reverse-domain identifier
   and enable MusicKit. Give it a recognizable name such as Pear Music.
   Apple displays the description during authorization. You can reuse
   a [MusicKit-enabled Media ID](https://developer.apple.com/help/account/capabilities/create-a-media-identifier-and-private-key/).
3. **Private key**. Under [Keys](https://developer.apple.com/account/resources/authkeys/list),
   choose **+ → Media Services**, configure the Media ID and register.
   [Download your key](https://developer.apple.com/help/account/keys/create-a-private-key/)
   and keep it safe. Apple only offers the download once. Choose the
   `.p8` file in Pear and confirm its Key ID against the Apple key
   details. Pear signs a [30-day developer token](https://developer.apple.com/documentation/applemusicapi/generating-developer-tokens)
   on this PC. The key file stays in place.
4. **Connect**. Paste an existing developer token here if you skipped the
   first three steps. A developer token alone enables direct catalog access. For your library, favorites and playlists, click
   **Authorize with Apple** and approve the request in your browser.
   Enter passwords or verification codes only in Apple’s sign-in form.
   You can also paste a [Music User Token](https://developer.apple.com/documentation/applemusicapi/user-authentication-for-musickit)
   authorized for this MusicKit app and device.

**Use once** connects for this session. **Check and save** stores your
connection in the desktop keyring. Pear checks Apple’s response before
saving. It tries an unlocked keyring on startup. Choose **Load saved**
to unlock manually, or **Forget** to disconnect and remove saved tokens.
Regenerate expired developer tokens in the private key step.

Library authorization uses [MusicKit on the Web](https://js-cdn.music.apple.com/musickit/v3/docs/iframe.html?id=user-authorization--page)
in a temporary local page. Allow the Apple pop-up and keep Pear open.
The page uses a random loopback port, so a token restricted to a different
web origin may fail. If Apple blocks the request, use a token authorized
for this device or continue with the catalog. Player sign-in remains separate.

**Add to Apple library** in a song menu or **+** on a catalog album or
video requests a library addition. Apple may take time to confirm it.
Use **Music tools → Apple playlists** to create a private playlist or
append songs to an editable playlist. Select a song, the queue or a local
playlist as the source. Review the track count before saving. Pear
does not upload local files.

## Play Apple Music

1. Click **Sign in** or start with `~/.local/bin/pear-music --sign-in`.
   Enter your Apple Account details and verification code only in Apple’s
   sign-in form. Pear uses a dedicated Firefox profile. Signing in to
   another browser or your regular Firefox profile leaves this session
   unchanged. After sign-in, Pear closes the Apple window and reopens
   your session in the background. If a session expires, Pear prompts
   you inside the app. Click **Sign in** to open Apple’s form.
2. Open **Apple Library** with **Ctrl+1**. Browse songs, albums, artists and
   playlists. Choose an artist to see their albums in your library.
   Open an album or playlist to play its tracks.
3. Open **Pear favorites** with **Ctrl+3** or **Ctrl+8**. You can also launch
   `pear-music --favorites`. Switch tabs to see songs, albums, artists or
   playlists. **From favorite songs** groups the loaded songs by album or
   artist, even if you never starred those albums or artists separately.
4. Open [Radio](#live-radio) with **Ctrl+6** to choose a live station.
5. Open **Videos** with **Ctrl+9** or start with `pear-music --videos`.
   Choose an artist from the chart or search by title or artist. Switch
   between **Songs** and **Videos** to reuse a search. Apple Music video
   links also work in the main search box. Select a video or **Play all**.
   The video opens in a visible Apple player window. Control playback,
   volume and seeking from Pear. Click the cover to show the window
   again or press **Ctrl+I** to check resolution. Choosing a song or
   station returns to windowless playback. Video availability depends on
   your subscription and storefront.

### Live radio

Sign in, open **Radio** with **Ctrl+6** and choose a station such as
**Apple Music 1**. Pear includes a starter list. A signed-in player or a direct API connection can
load stations for the selected catalog region. Choose **Refresh** to
reload it. Playback availability depends on your subscription region.

The station tile changes from **Tuning in…** to **On air** when playback
starts. When the station identifies a song, the tile shows its title
and artist. The player also shows the cover and station name.

Click the **heart** in the full or mini player, or press **Ctrl+L**, to
save the song to [Pear favorites](#pear-favorites) on Apple Music.
The heart appears when Pear can match the broadcast to a single song
in your regional catalog. During interviews or other segments without a
match, you can keep listening but there may be no heart.

Click the station again or press **Space** to pause. This stops the
stream and keeps the station selected. Press **Play** to rejoin the
live broadcast, or choose another station to change channels.

### Pear favorites

Click the **heart** beside a catalog song, use its **…** menu or press
**Ctrl+L** for the current song. When signed in, this updates your Apple
Music favorites. A filled heart marks a saved song. Click again to remove
the favorite. Pear checks the song’s status with Apple after each write.
If the result is uncertain, use **Refresh** before trying again.

**Songs** combines Apple’s Favorite Songs playlist with songs previously
saved on this device. Shared catalog IDs appear once. Choose **Sync** next
to a local song to add it to Apple Music. Pear removes the local marker
only after Apple confirms the save. Opening this view never uploads old
favorites. When signed out, you can still view local favorites and choose
**Save on device** from a heart.

If Apple’s playlist is unavailable, Pear checks favorite flags on songs
in your Apple library and shows a warning. Albums, artists and playlists
have read-only favorite status. The sync action covers catalog songs.

### Browse and search

Use **Refresh** to check for changes. **Load more** fetches another batch.
Filtering, sorting and Play all use the loaded items. Songs that lack a
playable catalog ID appear as unavailable. Library views are held in
memory and cleared when the session ends. Tracks you explicitly queue,
save or play can still appear in local lists and history.

Use **Ctrl+K** to search or paste an Apple Music link. Song links, including
album links with a song ID in `?i=`, play directly and keep your queue.
Album, artist and playlist links use your Apple Music connection. For a song with a known
album, **Song options → View album** opens its track list.

### Playback engine

Pear’s C# engine coordinates Apple Music and local playback. It handles
source changes, pause, seek, volume and the two local decks used by
[Auto Mix](#auto-mix). If you skip a song while the player opens, the
newest selection takes priority. Press **Ctrl+I** on a selected track to
see the engine and source in **Audio details**.

For subscription playback, the existing private Firefox profile keeps
your Apple sign-in. MusicKit runs on Apple’s page and Firefox hosts
Widevine. Media events tell Pear when to check the player immediately.
Periodic checks cover missed events. Local playback uses libmpv and
can start with Firefox closed.

When you switch songs, Pear checks the current MusicKit queue. If Apple
can put the requested catalog song next, Pear skips to it and verifies
the song ID. If the queue does not match, it loads the requested song
through the regular player. Radio, video and previews keep their own
playback paths. Streaming delays still depend on Apple and the connection.

Playback and media keys stay in Pear. Sign-in and video playback use a
visible Apple window. Opening your library, favorites or radio can start
the player in the background. Browsing public charts and searching do not.

### Background resource use

During audio playback, Pear keeps the private Firefox tab visually blank.
It asks Firefox for a 160 × 120 viewport, suppresses page painting and skips
video, remote artwork and web fonts. Pear displays covers itself. Firefox
still runs Apple's scripts, lays out controls for sign-in and preview detection,
and decodes protected audio. Sign-in, browsing and music videos use a normal
visible window with rendering enabled.

After 45 seconds with no track selected or library requests in progress,
Pear closes the hidden Firefox process. Your library stays on screen.
The next request or song restarts Firefox and checks the sign-in again,
which can take a few seconds. **Pause** keeps the selected track ready to
resume. **Stop** clears the track and lets the player close when idle.
Sign-in windows and other Firefox profiles are unaffected.

See the [performance audit and measurements](docs/PERFORMANCE.md).

### Account and playback help

Full songs require an active Apple Music subscription, an authorized
player session and support for protected playback. The region button
beside search changes charts and search results. For playback, Pear
checks the country or region of your subscription. Individual tracks may be unavailable
in that region.

**Previews are off by default.** Pear pauses detected catalog previews.
To opt in, open **Preferences → Playback → Allow Apple Music previews**.
If you see a preview or a sign-in error, check **Player sign-in** in
Preferences, confirm your subscription and try another song.
If the player closed, press Play again. The first launch can
take a little longer while Firefox downloads its Widevine component.
Pear enables [protected media](https://support.mozilla.org/en-US/kb/enable-drm)
in its dedicated profile. It leaves your normal Firefox profile alone.
The hidden player uses a smaller viewport. Pear's default profile skips
spare content processes, limits the in-memory HTTP cache to 8 MiB and
disables rendered history pages. Custom `user.js` settings are preserved.
Sign-in and music videos still open at normal size.
Pear keeps its own sign-in separate from other browser profiles.

Pear prefers its [private Nightly runtime](#private-gecko), then system
Nightly, stable Firefox or Firefox ESR. For a different installation,
point `PEAR_FIREFOX` at the executable.

```bash
PEAR_FIREFOX=/absolute/path/to/firefox ~/.local/bin/pear-music --sign-in
```

Pear starts Firefox with a temporary [WebDriver BiDi listener](https://firefox-source-docs.mozilla.org/remote/Security.html)
on the loopback interface. Only run the desktop player in a trusted
local session. Pear checks the Firefox process ID before navigating,
controls only its own top-level Apple Music tab and closes that Firefox
process when you quit. It never attaches to a sign-in frame. Firefox,
Apple credentials, protected audio and decryption modules are not bundled.

### Apple Music catalog formats

With a catalog song selected, press **Ctrl+I** and choose **Check catalog
formats**. Sign in to Apple Music or connect the catalog API first.
Pear looks up that song ID in your subscription storefront, or in
the selected region for a catalog-only connection. Depending on Apple's
response you may see **Dolby Atmos**, **Dolby Audio**, **Hi-Res Lossless**,
**Lossless** or **Lossy stereo**. Missing format information leaves the
result unknown.

These labels describe versions available in the catalog. Apple's player
chooses the stream. Pear cannot confirm which version is playing or
force a particular format. The [headphone effect](#apple-stereo-headphone-effect)
works on stereo playback. [Local Atmos](#local-atmos) requires a separate
unprotected file.

## Music tools

Open **Music tools** in the sidebar, press **Ctrl+T**, or run
`pear-music --tools`. Use **Ctrl+Shift+P** to search for an individual tool.

### Audio studio and output

- **Audio studio** offers ten EQ bands from 31 Hz to 16 kHz, with up to
  9 dB of cut or boost. Start with Flat, Warm, Clarity, Deep bass or
  Vocal. **Apply EQ** saves a stereo impulse and replaces the current
  effect. **Bypass** turns off the active impulse. Re-select imported impulses in
  **Preferences → Spatial effects**.
- **Live spectrum** visualizes audio entering the active Pear effect.
  It requires PipeWire, `pw-cat` and `pw-link`. Close the studio to stop
  monitoring.
- **Audio output** lists devices exposed through PipeWire Pulse. Pick a
  local device or an available network sink, such as a configured RAOP
  speaker. The choice applies to Pear for this session. Disconnecting
  the speaker returns playback to the desktop default. You can also
  discover compatible [network speakers](#network-speakers) from this panel.
- **Playback speed** adjusts supported songs and videos from 0.5× to 2×.
  Live radio stays at normal speed. The streaming player may reject a rate.

### Auto Mix

Open **Music tools → Auto Mix** with **Ctrl+Alt+M** or launch
`pear-music --mix`. Auto Mix is off by default. Turn it on, choose a fade
length and press **Apply**. Mixing uses private PipeWire streams for Pear
playback. **Ctrl+I** shows the mixer status for the current source.

- **Downloads** uses two local players to overlap saved tracks. The
  default fade is four seconds. Choose 1–10 seconds. Short tracks and
  late skips can shorten the overlap. For automatic transitions, enable
  **Preferences → Playback → Autoplay the next song** and turn off
  repeat-one. Direct HTTPS streams and Local Atmos play separately.
- **Beat and bass matching** fits the fade to whole beats when Pear
  detects a pulse in the outgoing track and hands the bass over early.
  Playback speed stays unchanged. Turn this off for a fixed fade.
- **Apple Music transitions** blends a fading echo of the outgoing
  song into the next song for up to three seconds. Pear uses one
  authorized player session. A slow connection can still leave a gap.
  Previews, radio, videos and repeat-one skip the echo.

Expand **Mix controls and Cider import** to adjust tempo and loudness
sensitivity, energy boost and manual skips. You can exclude playlists,
consecutive songs with the same album title, live albums and DJ mixes.
Live and DJ detection uses album titles, so some releases can be missed.
Pause or seek to cancel a transition.

To try [Cider audio settings](https://taproom.cider.sh/docs/api/audio/), paste an AutoMix or crossfade JSON object
(up to 8,192 characters). Pear also accepts an object under `data`.
Leave out API keys. For example, paste
`{"enabled":true,"durationSec":5,"skipEnabled":false}` for a five-second
fixed fade on automatic changes. Choose **Preview settings**, review
the controls and press **Apply**. The import maps supported settings
locally. Apple transitions and the headphone switch keep their own values.

### Apple stereo headphone effect

Choose your output with **Ctrl+Shift+O**. In **Auto Mix**, enable
**Apple stereo headphone effect** and press **Apply**. This switch
works even with Auto Mix off. Pear remembers it for the selected
output. **System default** shares one setting across devices.

For Apple Music songs, the effect uses measured KEMAR ear responses
on the difference between the two stereo channels. It keeps centered
vocals in place and leaves deep bass nearly unchanged. It supports
PipeWire rates of 44.1, 48, 88.2, 96, 176.4 and 192 kHz. Other rates,
local playback, previews, videos and radio bypass it. This effect
does not decode Atmos objects.

### Local Atmos

1. Press **Ctrl+Alt+A** or open **Music tools → Local Atmos**. Click
   **Choose track** and select a local unprotected 48 kHz TrueHD Atmos
   or E-AC-3 JOC file up to 30 minutes long.
2. Choose **Headphones · Binaural** for a virtual 7.1.4 layout folded
   through KEMAR ear responses, or **Speakers · Stereo** for a two-channel
   speaker downmix. The choice is saved for the selected output.
3. Select **Render and play**. Pear checks the object metadata and
   renders the whole track on the CPU before starting playback. Press
   **Ctrl+I** to see the confirmed source codec and render mode. Switching
   output keeps the current render. Reopen the file to change modes.

Launch the dialog with `pear-music --atmos` or preselect a file with
`pear-music --atmos "/absolute/path/to/track.mka"`. Both modes play
a private, temporary 48 kHz stereo float WAV. Allow space for the WAV
and intermediate files. Pear stops a render after ten minutes and
removes temporary files when it releases the track.

Raw `.thd`, `.truehd`, `.mlp`, `.eac3` and `.ec3` streams must be smaller
than 512 MiB. MP4-family files (`.mp4`, `.m4a`, `.m4v`, `.mov`) and
Matroska files (`.mka`, `.mkv`) can be up to 16 GiB. Pear uses
`ffprobe` and `ffmpeg` to extract one stream, preferring a track labeled
Atmos. The extracted audio has the same size limit as raw input.
Ordinary surround files, URLs, symlinks and protected Apple Music
streams are unsupported. See the [decoder guide](decoder/README.md)
for standalone use.

### Network speakers

Open **Audio output** with **Ctrl+Shift+O**. Both discovery actions run
on demand. Use a trusted local network. Network speakers introduce a
delay, so the audio can trail the desktop playhead and lyrics.

**AirPlay** uses PipeWire’s RAOP modules. Choose **Discover**, wait for
the speakers to appear, then select one and click **Use output**. If a
speaker arrives later, choose **Refresh**. Receivers are visible to Linux
while discovery is running. Select another output before **Stop discovery**.
If discovery stops with a module error, check the PipeWire packages below
and make sure Avahi is running before trying again.
Receivers requiring manual or persistent pairing may be unavailable.

On Arch, install `pipewire-zeroconf`, `avahi`, `libpulse` and `util-linux`
alongside PipeWire Pulse. On Debian, check `libpipewire-0.3-modules`,
`pipewire-bin`, `avahi-daemon`, `pulseaudio-utils` and `util-linux`.
Start the Avahi daemon on your desktop. Pear also recognizes a privately
provisioned Arch module pair for the exact installed PipeWire version.
If that version changes, install the matching system package.

**Google Cast** uses [SharpCaster](https://github.com/Tapanila/SharpCaster).
Choose **Find devices**, check the receiver's name and IPv4 address,
then choose **Cast audio**. This replaces current playback on the receiver.
Each scan clears the previous results. Pear waits for the first MP3
data to reach the stream before switching outputs. Choose **Cancel**
during setup or **Stop casting** once connected. If you stop casting or
the receiver disconnects, Pear tries to restore your previous output.
The sender needs PipeWire Pulse, `pw-cli`, `pw-record`, `pactl`, `setpriv`
and FFmpeg with the `libmp3lame` encoder.

Pear creates a temporary output and sends its audio as a live 320 kbps
stereo MP3 stream. Pear leaves the desktop default alone. Anything you
route to that output from another app is also audible on the receiver.
The receiver needs access to a temporary TCP port on the computer. The
stream uses plain HTTP, a random per-session path and an address check.
Discovery cannot prove a receiver's identity. The receiver receives
neither account credentials nor the original media link. This mode
carries audio only and uses lossy encoding.

### Lyrics, playlists and statistics

In **Lyrics & listening**, pick **Synced lyrics** while a song is selected.
Import a UTF-8 timed LRC file up to 256 KiB. Select a line to seek.
**Clear** removes the saved copy in Pear.

For an Apple catalog song you can also choose **Find lyrics**. Review the
title, artist, album and duration, then confirm the lookup to share those
fields with [LRCLIB](https://lrclib.net/docs.txt). Pear checks the match
before saving synced lyrics. Finding lyrics is optional.

Use **Edit & sync** to enter your own lyrics or open a UTF-8 text file.
Place the caret on the first line and press **F8** when each line begins.
The caret advances automatically. **Fill times** spaces untimed lines
evenly between your existing cues, using the start and end of the song
when needed. Wait for the duration to load if the last line has no time.
Refine the estimates with **F8**. To shift all cues, enter an offset in
milliseconds and choose **Apply**. A positive offset delays every cue.
**Ctrl+S** saves the timed lyrics locally. **Export LRC** saves a separate
file. Only the most recent unsaved draft is kept in memory.

Choose **Immersive lyrics** to follow the song alongside its artwork and
playback controls. Select a cue to seek. Add a translation or pronunciation
after ` | ` on a line in the editor, then use **Companion lines** to show
or hide it. You supply those extra lines.

**Community lyrics** in the editor lets you exchange LRC files with other
people. Pear keeps up to 32 versions per song on this device. You choose
how to share exported files. Pear does not upload contributions.

- Under **Versions**, choose **Open LRC** to compare a file with your
  draft. Select a proposed cue to hear it. **Keep version** stores a copy
  separately. **Apply to draft** changes the editor text. For a full
  version, **Copy times** keeps your words and transfers the timing in
  line order. The lyric line counts must match.
- Under **Contribute**, choose **Version** to keep a timed draft or
  **Suggestion** to propose a change to your saved lyrics. A suggestion
  requires the recipient to start from the same words and times. For a
  **Translation** or **Pronunciation**, enter the language and fill in
  companion lines. You can skip lines. These additions still work after
  retiming if the original words stay in order.
- Choose **Keep version**, then **Export LRC** to share the contribution.
  Check the lyrics and any credit, language and note before sharing.
  **Undo** in the editor reverses the last timing estimate or community
  edit until you change the draft again. Choose **Save lyrics** to make
  the draft the active lyrics.

**Smart playlists** store rules on this computer. Results use loaded
favorites and recent history. **Listening stats** summarizes local play
history, including the top artist and most played tracks. Disable history
in Preferences to stop recording new plays.

### Scrobbling

Press **Ctrl+Shift+F** and select a service. You can share with several
services at once. Each has its own sharing choices and desktop Secret
Service keyring entry. Install `secret-tool` and unlock your keyring first.

- **Last.fm** requires a [Last.fm API account](https://www.last.fm/api/account/create).
  Enter the API key and shared secret, choose **Authorize in browser**,
  approve access and return to Pear to choose **Finish**.
- **Libre.fm** uses its own browser approval. Choose **Authorize in browser**,
  approve access on Libre.fm, then choose **Finish** in Pear.
- **Maloja** uses a [dedicated API key](https://github.com/krateng/maloja#how-to-scrobble).
  Enter your trusted server’s base URL without the API path, enter the key
  and choose **Save server**. Use HTTPS. HTTP works only on loopback, such as
  `http://127.0.0.1:42010`. The server checks the key on the first scrobble.

Sharing starts off. **Scrobble songs** sends the artist, song, album,
length and start time to the selected service. Last.fm and Libre.fm also
offer **Share Now Playing** to announce a song when playback starts.
Only full Apple Music catalog songs longer than 30 seconds qualify. Local
playback, previews, radio and videos are excluded. Pear counts listening
time, skipping pauses and seeks. A scrobble is due after half the song or
four minutes, whichever comes first. Failed submissions are not retried.
Choose **Disconnect** to remove saved access for the selected service.

### Command plugins

Open **Music tools → Plugins** to enable or disable plugins and run their
commands. **Ctrl+Shift+P** also searches enabled commands by plugin name.
**Rehearsal** lets you slow a song, replay five seconds, or mark a phrase
with **Ctrl+F7** and start repeating it with **Ctrl+F8** at least two
seconds later. **Ctrl+F9** clears the loop. **Liner notes** copies track
credits or a song link with the current time, and can search for the
artist or album.

Choose **Save example** to get an editable JSON file. Change the name and
ID, edit the commands, then use **Import JSON** to review and enable it.
See the [format and examples](assets/plugins/README.md).

### Cider plugins

Pear runs a subset of Cider’s [PluginKit](https://github.com/ciderapp/PluginKit/blob/main/docs/API%20Documentation.md)
without installing Cider. Supported features include menus, dialogs,
settings, plugin pages, mini-player events and some immersive layouts and
visualizers. Plugins can also use [player components](https://github.com/ciderapp/PluginKit/blob/main/docs/Custom%20Elements.md)
for controls, media lists, the queue and timed lyrics, including basic
TTML cues. Pear can load local ES modules in a built package, including
literal dynamic imports such as `import("./chunks/page.js")`. Use the
[compatibility checker](tools/cider-compat.md) to inspect a plugin’s
references without running its code.

Plugins that need Electron, Node.js, cross-plugin messaging,
arbitrary network access, Cider’s full interface or its audio engine may work only
partly or fail to load.

To run JavaScript plugins, use a local X11 or XWayland session with
unprivileged user namespaces available. Install the optional runtime
for your distribution.

| Distribution | Command |
| --- | --- |
| Arch Linux / CachyOS | `sudo pacman -S --needed webkitgtk-6.0 bubblewrap` |
| Debian / Ubuntu | `sudo apt install libwebkitgtk-6.0-4 bubblewrap` |

1. Press **Ctrl+Alt+X** or open **Music tools → Plugins → Cider plugins**.
   Use **Import ZIP** for a built [Marketplace](https://marketplace.cider.sh/plugins)
   package (up to 40 MiB) or **Open folder** for a manifest and bundled
   JavaScript. Pear also recognizes a single compiled build under
   `dist/`. Source-only projects must be built before import.
   Try the [Phrase tools example](examples/cider) from this checkout.
2. Review the package and choose **Install**. It stays stopped until you
   choose permissions and press **Run plugin**. For **Replay 12 seconds**,
   allow playback control and start a seekable song.
3. Press **Ctrl+Shift+P** to find the command, or use **Commands** in the
   plugin manager. Closing the window leaves the plugin running. Choose
   **Stop** or quit Pear to end the session. Up to three plugins can
   run at once.

Only run plugins you trust. Package authors are self-reported. Each plugin
runs in a separate offline WebKitGTK process isolated by Bubblewrap. It
receives player status and, for eligible catalog songs, track details,
artwork and saved timed lyrics. Pear keeps the signed-in Firefox session
separate. The plugin window shares your X display. Keep passwords out of
plugin windows. Pear asks before copying plugin text, applying a WAV
effect or adding the current song to your Apple library. A plugin can
open the output, playlist and studio controls. You choose the action.

Each plugin has four optional permissions for the current run.

- **Playback control** allows automatic actions, including starting songs.
- **Queue sharing** shows up to 100 eligible catalog songs from your queue
  and updates as the queue changes. It excludes videos, stations and local
  files. Starting a queued entry also needs playback control.
- **Spectrum sharing** sends 28 frequency levels from an active studio
  effect, without raw audio.
- **Catalog lookups** let Pear fetch public song, album and artist
  details and up to 25 albums per artist in your active storefront.
  Pear handles these limited `v3` and `v3Turbo` requests. Extensions
  and pagination are omitted. Plugins cannot send arbitrary requests,
  access your Apple session or read your private library.

For an effects pack, use **Browse WAV effects** after installation to
import a stereo impulse up to four seconds long without running the code.
You can install up to 12 packages. Each plugin
has 32 KiB for settings. Removing it deletes those settings and keeps
imported effects.

### Listening room

1. Open **Music tools → Listening room**. The default works only on this
   PC. To let someone join over the same trusted network, select a private
   IPv4 address and choose **Start room**.
2. Copy the invitation or use **Show link**. Network rooms also display
   a QR code when the optional `qrencode` package is installed. Pear
   generates the image locally. Open the link on the other device.
   Anyone with the invitation can see the current Apple track and suggest Apple song links
   or catalog IDs. Local titles are hidden. Invitations and requests use
   unencrypted HTTP. Keep the link private.
3. Approve requests with **Queue** or decline them. Optionally enable
   guest controls for play, pause and skipping. Guests can use a phone
   browser without installing an app. You can share artwork, the current
   saved lyric line and the queue separately. Guests can search the shared
   queue. Grant editing to allow playing, moving or removing entries.
   Seeking and changing the player volume have their own permission.
   Queue edits and sliders require playback controls. All extra permissions
   start off for each new room.
4. **Stop room** revokes the link. Closing the panel leaves the room
   running. Rooms end after two hours or when Pear quits.

To listen from a second PC, open **Listening room** there and paste
the invitation under **Join another player**. Pause the guest player and
set both speeds to 1×. Confirm **Join and play**. Each PC plays through
its own Apple Music subscription. Pear checks the current song and
corrects timing differences above two seconds. This is approximate sync
for catalog songs only. Local files, radio and videos stay on the host.
A guest can pause, seek, select another track or choose **Leave room** to
stop following.

## Spatial effects

Press **Ctrl+,** and open **Spatial effects**. Choose **Import WAV** to
add one or more stereo impulse responses, then select an effect in the
list. **Bypass** disables that impulse. [Auto Mix](#auto-mix) and its
headphone switch have separate controls. The impulse starts off and
Pear remembers changes on this computer. **Ctrl+I** shows the selected
effect alongside the playing track’s source information.

Use a stereo RIFF WAV up to four seconds long, sampled at 44.1–192 kHz
in 16-, 24- or 32-bit PCM or 32-bit float. The importer skips duplicate
filenames. The files stay on your computer. No commercial impulse files
are distributed with Pear.

The filter applies separate left and right convolution with a shared
gain estimate for headroom. Start at a comfortable volume when comparing
effects. This is a stereo listening effect. It does not decode Dolby
Atmos objects or select Apple's binaural mix. When enabled, Pear
starts a temporary PipeWire sink and routes its own Firefox and local
playback through it. Your system default stays unchanged.

## Stream lossless audio

For an unprotected **FLAC, ALAC in M4A, or PCM WAV** file, open **Downloads**
(**Ctrl+7**), paste a direct HTTPS link and choose **Stream**. The download
arrow beside the playing track saves it as FLAC using the same transfer.
You can switch songs while a save finishes. Cancelling a save leaves
playback running.

To match copies to Apple Music songs, configure [Sources](#set-up-the-download-button-beside-a-song).
Choose **Try lossless copy** from a matching song’s menu, or turn on
**Preferences → Lossless & offline → Prefer lossless copies**. It starts
off. When enabled, selecting a song tries the saved copy first, then a
configured source if no saved copy exists. If the source is unavailable
or fails the format check, Pear uses the regular Apple player. Use
**Play from Apple Music** in the song menu to skip a match.

Pear checks the audio codec with ffprobe and displays the source format,
bit depth and sample rate when known. **Ctrl+I** also shows buffer status.
These describe the file. They cannot establish how it was mastered or what
reaches a Bluetooth device. Apple controls stream quality in the Firefox
player.

The C# player buffers up to 1 GiB in a private temporary file. Some M4A
files need the entire file before playback can begin. If the server omits
the file size, seeking can be limited to buffered audio until replay.
The temporary file is released when playback and any save have both
released the track. Only explicit saves are added to Downloads.

## Save and play FLAC files

Open **Downloads** with **Ctrl+7** or start directly in offline mode with
`~/.local/bin/pear-music --downloads`. This defers loading the Apple
player and catalog. Click **Choose file** to import an unprotected
recording or paste a direct HTTPS audio link and click **Save FLAC**.
Click a saved song to play or pause it.

**Use unprotected music you have permission to save.** Saving a FLAC
file needs a separate audio source. Pear cannot export Apple Music
subscription streams, song pages or previews from your account.
Downloads use a separate connection without browser cookies.

### Set up the download button beside a song

Open **Downloads → Sources**. Choose a music folder, a JSON file of audio
links, or both. Click **Save and refresh**, then click the download arrow
beside a catalog song. A matching copy starts saving immediately. The
check mark opens the saved copy’s playback and folder controls.
Choose one of four filename patterns under **Preferences → Lossless &
offline**. The default is `{artist} - {title}`. Changes apply to future
song saves. Missing fields fall back to artist and title or just title.

An accented arrow indicates a match. A gray arrow means Pear found
no copy. Click the arrow to set up sources.

By default Pear looks in your system Music directory when it is a
dedicated folder. For a local collection, use any of these naming patterns.

```text
123456789.flac
Artist - Song Title.wav
Artist/Album/01 - Song Title.m4a
```

The number in the first example is the Apple Music **song** ID. Use
**… → Copy catalog ID** on a song to get it. For an
album link ending in `?i=123456789`, use `123456789`. For a song link,
use the number at the end of its path.

A numeric filename takes priority over a name match. Artist and title matches ignore
case and common Latin accents. Album folders also require a matching album.
Pear skips ambiguous matches, hidden entries, symbolic links and its own
output folder. Use **Save and refresh** after editing your sources.

For remote files, save a JSON object with unique song IDs as keys.
Replace the examples with your own IDs and direct HTTPS links.

```json
{
  "123456789": "https://audio.example/first.flac",
  "987654321": "https://audio.example/second.wav"
}
```

An explicit link takes priority over a local file. The link must return
a complete audio file. Keep the JSON file private if it contains signed
links and refresh expired links before trying again. Indexing reads
names and mappings without downloading audio.

### Formats and storage

- **Open folder** shows the saved FLACs in your system Music directory
  under `Pear Music`, usually `~/Music/Pear Music/`. Refresh the list
  after moving or renaming files. Renaming a file can break its link to
  the catalog song. Duplicate filenames get a number.
- Existing FLACs are verified and copied unchanged. FFmpeg and ffprobe
  handle WAV, AIFF, Apple Lossless in M4A, AAC, MP3, Ogg Vorbis and Opus.
  Conversion keeps supported tags and cover art. Converting a lossy file
  to FLAC cannot recover discarded detail. Float and higher-precision PCM
  convert at up to 24 bits.
- Pear saves one file at a time. Input may be up to 1 GiB and output
  must stay below 2 GiB. Allow space for both files. Cancelling discards
  temporary files and leaves completed songs alone.

## Controls and preferences

| Action | Default shortcut |
| --- | --- |
| Search the catalog | Ctrl+K |
| Find a command | Ctrl+Shift+P |
| Open Preferences | Ctrl+, |
| Music tools, audio studio, output | Ctrl+T, Ctrl+E, Ctrl+Shift+O |
| Auto Mix and headphone settings, Local Atmos | Ctrl+Alt+M, Ctrl+Alt+A |
| Synced lyrics, smart playlists, stats | Ctrl+Shift+Y, Ctrl+Shift+S, Ctrl+Shift+H |
| Edit lyrics, open immersive lyrics | Ctrl+Alt+Y, Ctrl+Shift+U |
| Mark a phrase, loop to here, clear loop | Ctrl+F7, Ctrl+F8, Ctrl+F9 |
| Scrobbling, manage plugins | Ctrl+Shift+F, Ctrl+Shift+X |
| Cider plugins | Ctrl+Alt+X |
| Listening room | Ctrl+Shift+R |
| Set up Apple Music API, edit Apple playlists | Ctrl+Shift+K, Ctrl+Shift+N |
| Play or pause | Space |
| Previous or next song | Ctrl+Left / Ctrl+Right |
| Seek ten seconds | Alt+Left / Alt+Right |
| Adjust volume or mute | Ctrl+Up / Ctrl+Down / Ctrl+M |
| Apple Library | Ctrl+1 |
| Library albums, artists or playlists | Ctrl+Shift+A / Ctrl+Shift+I / Ctrl+Shift+L |
| Pear favorites | Ctrl+3 or Ctrl+8 |
| Toggle the current song’s favorite | Ctrl+L |
| Live radio | Ctrl+6 |
| Music videos | Ctrl+9 |
| Go back or forward | Ctrl+Alt+Left / Ctrl+Alt+Right |
| Toggle the sidebar | Ctrl+B |
| Audio details | Ctrl+I |
| Show the queue | Ctrl+Q |
| New playlist | Ctrl+N |
| Toggle mini player | Ctrl+Shift+M |
| Open Downloads | Ctrl+7 or Ctrl+O |

Use **Preferences** to change the accent, interface scale, song density,
sidebar, featured banner, autoplay and history. Select a shortcut to
reassign it. Press **Esc** to cancel. **Profiles** save appearance,
playback preferences and shortcuts while leaving your Apple session,
preview choice and Discord settings alone.

In **Preferences → Appearance**, choose **Customize** next to **Window and
text colors**. Start with Default, Midnight, Ocean, Forest, Paper or Retro.
Select a swatch for the accent, window, sidebar, panels,
player, text or muted text. The default accent is **Pear** (`#D9FA60`),
from the logo. **Rose** remains available. Enter a hex color or use the
RGB sliders. The preview adjusts low-contrast combinations for readability.
**Apply colors** saves your original picks. **Esc** discards the draft.

New installations use rounded controls and **Regular** glass at 70%
intensity. Turn off **Liquid Ass** in **Preferences → Appearance** to
restore the standard layout. Pear remembers your choice and keeps your
glass settings.

Choose **Clear** for more background detail, **Frosted** for softer
detail, **Vivid** for stronger artwork colors or **Crystal** for prismatic
edges. Each look sets **Diffusion** and leaves the other sliders alone.
Lower **Intensity** to show more of your panel color. Under **Fine tune**,
adjust **Diffusion**, **Accent tint** and corner **Roundness**. Choose
**Reset** to restore the glass defaults.

The sidebar and player pick up the cover art and accent color. Their
glass stays visible during updates. Dialogs refract a snapshot of Pear’s
window. This works without desktop blur.
Pear’s C# port of [SaMaili’s Liquid Glass Renderer](https://github.com/SaMaili/liquid-glass-renderer/tree/255d1a1412f5eae789fd0a5bf3444fd57b378b59)
uses the original shaders with EGL and OpenGL 4.5. Unsupported drivers
get a simpler CPU effect. See the [conversion and pixel tests](tools/glass/README.md).

Turn on **Window translucency** to adjust background opacity from 55% to
100% while keeping text and artwork opaque. Blur depends on your desktop
compositor. Pear uses a solid background if transparency is unavailable.
**Sidebar opacity** is separate. **Reduce motion** disables page transitions.

Export a theme as JSON to share colors, glass, translucency, scale, sidebar,
featured banner and row density. Pear uses theme version 4 when the look
or any **Fine tune** value differs from the defaults. Pear still reads
and writes older formats. Importing a theme leaves your accounts,
shortcuts and music folders alone.

The mini player stays on top and includes volume and the same favorite heart.
Click the current song title to inspect the source. For local playback,
Pear reports the decoded sample rate and channel count when available.
For Apple Music, [check catalog formats](#apple-music-catalog-formats)
to see what Apple offers for that release. The actual stream quality
remains unknown.

Use the tray menu for transport, the mini player or **Quit**. **Preferences
→ Playback → Minimize to the system tray** is optional. Pear keeps its
taskbar entry when it cannot confirm a working tray. Desktop players can
control shuffle, repeat and volume through MPRIS.

Pear playlists, the queue and listening history stay on this device. Use
the moon button for a sleep timer. Shuffle, repeat and automatic advance
apply to songs selected in Pear. Apple manages the queue when you start
playback directly in its player.

### Discord Rich Presence

Sharing starts **off**. With Discord desktop running, go to
**Preferences → Discord Rich Presence** and enable **Share listening
activity**. The public application ID is prefilled. Forks can supply
their own public ID from the
[Discord Developer Portal](https://discord.com/developers/applications).
Keep bot tokens and client secrets private.

Activity can show a song, artist, playback time, Apple Music link and
optional artwork. Pausing or stopping clears the activity. Local titles
stay private unless you enable **Share local track titles**. File paths
and local artwork stay off Discord.

## Data and development

The desktop app uses .NET 10 and Avalonia. Small JavaScript adapters
connect the C# player to MusicKit in Firefox. The player, local library,
queue, downloads, MPRIS media controls and Discord integration run without
Qt, NAP or Kapple.

The launcher uses the scalable three-stripe [Pear icon](assets/pear-music.svg).
The window and tray use the matching PNG. To regenerate it after editing
the SVG, run `rsvg-convert -o assets/pear-music.png assets/pear-music.svg`
before rebuilding.

With the standard Linux directory defaults, Pear uses these locations.

| Contents | Location |
| --- | --- |
| Preferences, profiles and selected source paths | `~/.config/pear-music/preferences.json` |
| Local playlists, device favorites, queue and history | `~/.local/share/pear-music/library.json` |
| Private Firefox Nightly runtime | `~/.local/share/pear-music/gecko/` |
| Nightly profile and Apple session | `~/.local/share/pear-music/firefox-nightly/` |
| Stable Firefox profile and Apple session | `~/.local/share/pear-music/firefox/` |
| Synced lyrics | `~/.local/share/pear-music/lyrics/` |
| Kept lyric contributions | `~/.local/share/pear-music/lyric-versions/` |
| Cider plugin packages and settings | `~/.local/share/pear-music/cider-plugins/` |
| Imported stereo impulse responses | `~/.local/share/pear-music/impulses/` |
| Chart metadata | `~/.cache/pear-music/` |
| Public Discover artwork (up to 32 MiB) | `~/.cache/pear-music/chart-artwork/` |
| Installed builds | `~/.local/lib/pear-music/releases/` |

Keep the player profile private. Pear sends catalog searches to Apple
when submitted. Pear reuses recent search results in memory for up to two
minutes. While Discover is open, an authorized session can preload the first
page of songs in memory. Pear's chart cache excludes personal library data,
searches and audio. The decoded artwork cache targets 96 covers or four
million pixels, whichever comes first.

```bash
./build.sh
./install.sh --no-build
dotnet run --project tests/Tests.csproj -c Release
PEAR_TEST_MEDIA=1 ./build.sh
./tests/check-player.sh
```

The optional media checks start a private D-Bus session and play synthetic
tracks through a silent output. The final command requires Node.js and
tests the Apple player adapters against simulated responses. These tests
do not verify live account access or subscription playback. See
[verification](VERIFICATION.md) for more detail.

### Credits and licensing

Pear Music is an independent project licensed under [GPLv3](LICENSE).
The [Google Sans font](assets/fonts/GoogleSans.ttf) is distributed separately
under the [SIL Open Font License 1.1](assets/fonts/OFL.txt).

The [local decoder](decoder/README.md#source-and-credits) uses oadec
by blast1see and adapts the CPU renderer from novesce's nap-atmos.
The decoder and stereo headphone effect use KEMAR measurements by
**Bill Gardner and Keith Martin, MIT Media Laboratory, 1994**.
See the [data notice](decoder/assets/MIT-KEMAR-data.txt).

The library browser draws on [Kapple Music’s MusicKit approach](https://github.com/Kapy2003/Kapple_Music/blob/64d0bfedda03c5b2bf5c266443fb979a3be8c895/electron/src/engine-playback.js#L6697-L6724).
Pear also includes C# ports of the progressive reader and writer from
[Kapple’s streaming cache](https://github.com/Kapy2003/Kapple_Music/blob/960e32754902793c96960c574e6f425f97d2aad4/engine/core/diskcache/diskcache.go)
and the filename rules from
[Kapple’s export templates](https://github.com/Kapy2003/Kapple_Music/blob/960e32754902793c96960c574e6f425f97d2aad4/engine/core/export/template.go).
See the [upstream MIT license and copyright notices](third_party/Kapple-Music/LICENSE).

The favorite controls follow [Kapple’s song action](https://github.com/Kapy2003/Kapple_Music/blob/64d0bfedda03c5b2bf5c266443fb979a3be8c895/electron/src/engine-playback.js#L6209-L6255).
Pear uses the Apple Music API to [add songs to favorites](https://developer.apple.com/documentation/applemusicapi/add-resource-to-favorites)
and checks the catalog’s `inFavorites` flag for the selected song.

Pear is unaffiliated with Apple, Google, Discord or Kapple Music.
