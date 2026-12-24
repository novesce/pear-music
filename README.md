<p align="center"><img src="assets/pear-music.svg" width="100" height="100" alt=""></p>

# Pear Music

An independent **Apple Music client for Linux**, written in C11 for
Wayland and Vulkan. Browse Discover, charts and your Apple Library, tune
in to live radio, sync favorites, follow timed lyrics, and play your own
lossless files.

[Binary packages](#binary-packages) · [Build from source](#build-from-source) · [User guide](native/README.md) · [Keyboard shortcuts](native/README.md#play-music)

**No developer account is needed.** Pear plays your Apple Music
subscription through its own private Firefox player and searches the
public catalog directly. Full tracks require a subscription. Local
playback uses mpv and works offline. Subscription tracks cannot be
downloaded or exported by Pear.

## The C# app is retired

Pear Music used to ship two clients: a C# and Avalonia desktop app and
this native player. From **git44** on, only the native player is
developed and packaged. The `pear-music` command, menu entry and window
class now open it. `pear-native` remains as an alias.

The native player imports history, favorites and local playlists from the
C# app and uses the same private Firefox profile. On first launch it fills
in appearance settings from the C# app. **Profiles → Restore C# appearance**
reloads that look. A few desktop features are not in the native player
yet. See [what is not available](native/README.md#not-yet-available).

Pear needs Linux with io_uring. On Wayland, a compatible Vulkan driver
with `VK_EXT_descriptor_heap` accelerates Liquid Glass. On hybrid laptops
Pear switches to integrated graphics on battery and back to the discrete
GPU when you plug in. You can keep listening in the same window.
Use `pear-music --gpu NVIDIA` or `pear-music --gpu Radeon` to stay on one GPU.
Pear renders glass on the CPU when Vulkan is unavailable or when running on X11.
Use `pear-music --legacy` to force software drawing on Wayland or
`pear-music --x11` to select the X11 window explicitly.

## Binary packages

On **Arch Linux or CachyOS** (x86-64), install
[pear-music-bin](https://aur.archlinux.org/packages/pear-music-bin) from the AUR.

```sh
yay -S pear-music-bin
```

On **Ubuntu** (amd64), download the `pear-music_*_amd64.deb` from the newest
[Pear Music release in Avernella Packaging](https://github.com/novesce/avernella-packaging/releases?q=pear-music).
The release notes identify the Ubuntu version used for the build.
In the directory containing that one download, run

```sh
sudo apt install ./pear-music_*_amd64.deb
```

On x86-64, Pear downloads its own Firefox Nightly directly from Mozilla
on first online launch (about 100 MB). No system Firefox is required.
Choose **Account** during setup and leave the panel open for Apple sign-in.
Pear verifies Mozilla's signature and checks for updates at launch and
every 30 minutes. Updates apply the next time the browser starts.
Manage this under **Private Firefox**. Full songs require protected media
and an Apple Music subscription.

Each push to `main` runs the [native tests and a Debian build](https://github.com/novesce/pear-music/actions/workflows/debian.yml)
on GitHub's `ubuntu-latest` runner. The separate
[Avernella workflow](https://github.com/novesce/avernella-packaging/actions/workflows/pear-music.yml)
builds and tests each new revision in order, publishes the Debian release
and updates `pear-music-bin` on the AUR. The AUR recipe checks the
published Debian package's SHA-256 and repackages it for pacman.

## Build from source

On Arch or CachyOS, install the build and playback dependencies.

```sh
sudo pacman -S --needed base-devel git rust vulkan-headers vulkan-icd-loader wayland \
  wayland-protocols libx11 spirv-tools freetype2 libpng libjpeg-turbo libxkbcommon curl \
  jansson dbus openssl zlib libpulse mpv ffmpeg gnupg
```

Build the player, its helpers and the Atmos decoder, and install them
under your home directory.

```sh
git clone https://github.com/novesce/pear-music.git
cd pear-music
./install.sh
~/.local/bin/pear-music
```

You can also launch **Pear Music** from your application menu. Each install
goes into its own folder under `~/.local/lib/pear-music/releases`, so a
running copy is left alone. To update, run `git pull --ff-only` and
`./install.sh`, then restart the app. To try the previous install once,
launch with `PEAR_RELEASE=previous ~/.local/bin/pear-music`.

The [native guide](native/README.md#build) covers driver requirements,
musl builds and the optional Cider and Audio Studio helpers. The
[local Atmos decoder](decoder/README.md) builds separately with Cargo.
Packages install it as `/usr/lib/pear-music/pear-atmos`.

## Tests

```sh
make -C native check                  # C suites and offscreen GPU checks
node --test tests/*.test.mjs          # Apple and Cider page adapters
cargo test --locked --release --manifest-path decoder/Cargo.toml
```

`make check` needs a compatible Vulkan driver for its last two steps.
CI runs every suite that needs no GPU.

## Credits and licensing

Pear Music is an independent project licensed under [GPLv3](LICENSE).
The [Google Sans font](assets/fonts/GoogleSans.ttf) is distributed separately
under the [SIL Open Font License 1.1](assets/fonts/OFL.txt).

The [local decoder](decoder/README.md#source-and-credits) uses oadec
by blast1see and adapts the CPU renderer from novesce's nap-atmos.
The decoder and stereo headphone effect use KEMAR measurements by
**Bill Gardner and Keith Martin, MIT Media Laboratory, 1994**.
See the [data notice](decoder/assets/MIT-KEMAR-data.txt).

The glass material derives from [SaMaili’s Liquid Glass Renderer](https://github.com/SaMaili/liquid-glass-renderer/tree/255d1a1412f5eae789fd0a5bf3444fd57b378b59).
See its [license](third_party/liquid-glass-core/LICENSE).

The library browser and favorite controls follow
[Kapple Music’s MusicKit approach](https://github.com/Kapy2003/Kapple_Music/blob/64d0bfedda03c5b2bf5c266443fb979a3be8c895/electron/src/engine-playback.js#L6697-L6724)
and [song action](https://github.com/Kapy2003/Kapple_Music/blob/64d0bfedda03c5b2bf5c266443fb979a3be8c895/electron/src/engine-playback.js#L6209-L6255).
See the [upstream MIT license and copyright notices](third_party/Kapple-Music/LICENSE).
Pear uses the Apple Music API to [add songs to favorites](https://developer.apple.com/documentation/applemusicapi/add-resource-to-favorites)
and checks the catalog’s `inFavorites` flag for the selected song.

## Listening tools and desktop integrations

- [Synced lyrics](native/README.md#synced-lyrics-and-timing) support pronunciation, translations, tap sync and a draggable timeline.
- [Artist and album pages](native/README.md#artist-and-album-pages) let you choose and reorder sections. Open a song’s menu for credits, key, tempo and stations.
- [Replay](native/README.md#replay) tracks listening on this computer, with monthly and yearly summaries, goals and PNG export.
- [Music tools](native/README.md#widget-board-and-full-screen-player) includes a customizable widget board and a full-screen player for another display.
- **System tray (`StatusNotifierItem` + `dbusmenu`)**: play/pause, next, previous, show/hide, quit, track tooltip, embedded PNG icon, and opt-in **Close to system tray**.
- **XDG Desktop integration**: track-change OS notifications (`org.freedesktop.Notifications`, replaces previous notification ID, skipped while Pear's window has focus), idle inhibitor while playing with a 10 s pause grace (`org.freedesktop.ScreenSaver`), dark/light OS color-scheme tracking (`org.freedesktop.portal.Settings`), and async native file/folder picker (`org.freedesktop.portal.FileChooser`).
- **Sound Check** uses the measured loudness in the Apple Music stream header. Audio normalization defaults to −14 LUFS. Choose −16, −14 or −11 LUFS in Preferences. Gain stays between −12 and +6 dB, never exceeding full player volume. Songs without metadata keep their original level.
- **Sing** reduces centered vocals in stereo music. Use the microphone in lyrics or open Audio Studio to adjust the strength. This also affects other sounds in the center of the voice range. It needs PipeWire Pulse and adds about 21 ms of processing delay while active.
- **Deep links & single-instance forwarding**: `pear://`, `cider://`, `music://`, `itms://`, `itmss://`, `itunes://`, and `https://music.apple.com/...` URLs via `desktop/pear-music.desktop`, MPRIS `OpenUri`/`Raise`, and `org.pear.Music` D-Bus forwarding.
- **Loopback control API (`127.0.0.1:10767`, opt-in)**: Cider-compatible REST v1/v2 (`/healthcheck`, `/_/config/info`, `/device/ip`, `/api/v1/playback/*`, `/api/v1/diagnostics`), RFC 6455 WebSocket (`/ws`), and MCP JSON-RPC 2.0 (`/api/v2/mcp`) with mandatory Bearer or `apptoken` authentication for control. See [Remote control](native/README.md#remote-control) for Claude Code, Claude Desktop and the stdio bridge.
- **Phone remote and now listening** share a private network address over HTTPS. Turn on phone pairing and read-only sharing independently in [Preferences](native/README.md#phone-remote). Both start off.
- **Scrobbling**: Last.fm, Libre.fm, Maloja, and **ListenBrainz** (`playing_now` and `single`), plus loopback browser OAuth callback listener (`/callback/:provider/:nonce`) with CSRF navigation guard and 5-minute TTL.
- **Discord Rich Presence customization**: custom Client ID override, Track/Artist, Artist/Track, or Track/Album display modes, timestamp toggle, and opt-in RPC buttons.
- **Proxy support**: HTTP/HTTPS/SOCKS5 proxy URL applied to remote requests in `net.c`, `download.c`, and `scrobble.c` while keeping loopback (`127.0.0.1`), Firefox BiDi, and local Cast direct.
- **Diagnostics & GPU Info sheet**: reports Vulkan GPU name, driver version, `VK_EXT_descriptor_heap` status, renderer mode, audio backend, HarfBuzz/Fontconfig/FriBidi versions, tray, portal, OS color scheme, and RPC status.
- **Track actions & Cast metadata**: `Copy Apple Music link`, `Add to Apple Library`, `Create station from artist`, `Suggest Less`, `Clear rating`, enhanced Track Info sheet, and live Cast `MusicTrackMediaMetadata` updates.
- **Cider PluginKit 4.1.0 host hooks**: `playback:state`, `playback:track`, `playback:time`, `lyrics:update`, `theme:change`, `rpc:request`, and `settings:get` plus `handleProtocolURL` and sandboxed `pluginInstall` stubs in `src/Cider/host.js`.

**Out of scope (closed Cider cloud services):** Taproom licensing/HWID (`pixie-wasm.wasm`), `exp-rise.cider.sh` cloud services (Cider FM, Cloud Listening Parties, Community/User Lyrics submissions, Marketplace 1-click installer, OTA SPA updates, Discord Widget sync), and macOS 26+ Apple Intelligence.

Pear is unaffiliated with Apple, Google, Discord or Kapple Music.
