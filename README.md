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

The native player needs a Wayland session, io_uring and a Vulkan driver
with `VK_EXT_descriptor_heap`. There is no X11 version. To stay on the C#
app, keep `pear-music-bin` 0.1+git43 or earlier, or build commit
[`e14c65e`](https://github.com/novesce/pear-music/tree/e14c65e).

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

For Apple Music, install private Gecko inside Pear (**Preferences →
Private Gecko → Install Nightly**) or use an existing Firefox with
protected media enabled.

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
  wayland-protocols spirv-tools freetype2 libpng libjpeg-turbo libxkbcommon curl \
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

Pear is unaffiliated with Apple, Google, Discord or Kapple Music.
