# Pear Music for Linux

This C11 player uses Wayland and Vulkan by default. It also supports
software drawing on Wayland and X11. It builds with GCC on glibc or musl. It is the only
Pear Music client: the C# and Avalonia app was retired after git43. The
Debian and AUR packages install it as `pear-music`.

## Play music

Close any other Pear player using the same private Firefox profile.
Run `pear-native`, or `build/pear-native` from this source directory.
Select a row to start playback. On Wayland, `--legacy` forces software
drawing. If no Wayland display is available, Pear can open a standard
TrueColor X11 display using libX11. Use `--x11` to select it explicitly.
Both software paths draw Liquid Glass on the CPU using the same lens
geometry and material controls as Vulkan. X11 supports mouse, wheel and
keyboard input. Wayland touch gestures and separate Wayland popovers
require a Wayland session.
Pear starts at 100% player volume and leaves system volume alone.
**Remember volume on startup** is on for new profiles. Pear saves your level
when you quit, including mute and the level to restore when you unmute.
Turn it off to start at 100% every time.

Home puts a record from your recommendations beside its artwork. Select
the sleeve for the album, or choose a track in the index to start there.
**Queue** adds the whole record once every page of tracks is available.
Use Ctrl+Z to undo. The index steps aside in narrower windows. When
playback is paused, Home offers to resume the current song. The public
chart uses the same layout without a subscription.

Open **Preferences** with Ctrl+, or start with `--preferences`. In **Layout**,
choose **Bottom dock**, **Mojave LCD** at the top, or **Stage** with a
full-width scrubber above the controls. The queue icon toggles **Up next**
when the window has room for a drawer. Closing it leaves your queue intact.
**Repeat** beside Next cycles through repeat queue, repeat song (marked **1**)
and off. Ctrl+R cycles through the same modes.
The Pear logo opens the command palette. It follows the theme’s **Text**
color, including when the window is too narrow to show the app name.
**Index** beside the logo opens
Apple Music, Library and Playlists side by side. On smaller windows, use
the list icon in the same spot. The arrow keys move between destinations,
Enter opens one and Escape closes the index. The margin index is visible by
default across pages. Press Ctrl+B to hide or restore it. **Podcasts** links to Apple Podcasts in
your browser. **Home layout** switches between Feature and Shelves.

The **Contents** panel in Preferences follows the current chapter. Select a
numbered entry to jump there. On compact windows, all twelve destinations
fit into a grid above the controls. Commands and Music tools show the visible
range while scrolling. An accent mark identifies the row that Enter activates.

In **Appearance**, **Accent color from artwork** and **Follow system accent color**
sit directly below the swatches. Turn both off to keep your chosen accent.

In **Appearance → Liquid Ass**,
choose Regular, Clear, Frosted, Vivid or Crystal. Drag **Intensity**, then
expand **Fine tune** for diffusion, accent tint and roundness. Changes show
up on navigation, search, panels, sidebar and player as you drag.
**Reset** restores just the glass
controls. Start with `--glass` to jump straight to these controls.

Window translucency is separate from glass. It needs a compositor that
supports transparency. Text and artwork stay opaque. **Interface scale → Automatic**
sizes controls from the logical window dimensions after desktop scaling.
It adds room for larger controls on wide, tall windows and more covers per
row as space permits. You can still select a fixed percentage. Small windows
limit enlargement to keep controls reachable. The top player moves to the
bottom if opening a drawer leaves too little room for playback controls.
Drag the title, blank background or empty sidebar space to move the window.

**Scroll speed** defaults to 50%. It controls wheel and touchpad sensitivity
inside Pear. At that setting a mouse notch moves one song or 26 logical
pixels in Preferences. Wheel movement eases to a stop. Touchpad gestures
follow your fingers in pixels, including over the Discover banner.
**Reduce motion** makes scrolling, navigation, panels, hover feedback,
switches and lyric transitions immediate.

Animations are damped springs, as on macOS and iOS. They start without a
jump, keep their momentum when interrupted and settle softly.
Pear uses Wayland frame callbacks for animation timing. The Linux event
loop sleeps between events and waits for the compositor and GPU before
submitting another frame. Idle windows do not run an animation loop.
On CPUs with Linux preferred-core rankings, Pear uses the ranking to
choose between otherwise equal cores. While animating, the UI and raster
threads request a utilization floor of 512/1024. When the UI thread draws
alone it requests 768/1024. Both respect the existing utilization ceiling
and restore the previous floor at rest. This hint can increase
power use during motion. Raster threads park on a private futex between
batches. Pear counts physical cores in its allowed worker mask. Up to
two helpers share normal frames. For software glass lighting, blur and
refraction, a second futex wakes extra helpers, up to six helpers in total.
A single physical core runs the same drawing code on the UI thread.
Use `PEAR_RASTER_THREADS` to override that count, or `PEAR_NO_BOOST=1` to
skip the priority and utilization requests. Pear leaves the system power profile alone.

When Wayland reports a fixed refresh rate, the compositor handles frame
caps at or above that rate. Lower caps still use an io_uring timer.
While a menu scrolls, Pear redraws its rows over the settled glass and
defers background changes until the list stops. Artwork changes render
on the artwork worker while the previous background stays on screen.

On first migration, Pear fills missing appearance settings from the C#
desktop app. **Profiles → Restore C# appearance** reloads that look explicitly.
You can save named looks, import desktop theme files (versions 1–4) and
export version 4 to a new file. Theme export excludes accounts and profiles.

| View or command | What it does |
| --- | --- |
| Discover, Top 50, Search | Browse public charts and search without a browser. Fresh region-specific charts are reused for two hours. Stale charts can display during refresh. |
| Apple Library | Browse catalog-backed songs, albums, artists and playlists. Choose **Collections** to switch. Pear loads pages automatically. **Load more** retries an interrupted page. |
| History, Pear favorites | Import the desktop history and favorites. Hearts update Apple song favorites. The native client also picks up favorites from loaded library pages. |
| Radio and Videos | Tune in to six live stations, favorite an identified song, or search for music videos. Video playback opens a visible Firefox window. |
| Queue, Playlists, Smart playlists | Queue next or later, reorder, shuffle, repeat, create and edit local playlists, create a private Apple playlist or add songs to an editable Apple playlist after review. |
| Downloads | Play local music with audio-only mpv. The default folder is `~/Music/Pear Music`. Save direct HTTPS audio links or convert an unprotected source to FLAC. |
| Music tools | Open timed lyrics, LRC editing, Auto Mix, Audio Studio, playback speed, sleep timer, audio output, stats and more. |

Press **Ctrl+Shift+P** for searchable Commands, **Ctrl+K** for search,
**Enter** to submit or play the selected track, and **Esc** to close a
panel. Right-click a track for more actions. Outside text entry,
**Space** toggles playback, **← / →** change tracks, **↑ / ↓** move
the selection, **S** stops playback and **Ctrl+Q** opens the queue.
**Ctrl+Shift+Q** quits. Click or drag the time bar to scrub. The bar
previews the time while you drag and seeks once when you let go.
Click or drag the volume bar to change player volume.

```sh
build/pear-native --market us
build/pear-native --search 'piano'
build/pear-native --offline --folder "$HOME/Music"
build/pear-native --offline -- "$HOME/Music/one.flac" "$HOME/Music/two.wav"
```

The **account icon** opens a visible Firefox window for Apple sign-in. Only enter
credentials on Apple's page. A signed-in subscription and a Firefox runtime
capable of protected playback are required for full Apple Music tracks.
See [Mozilla's DRM playback guide](https://support.mozilla.org/en-US/kb/enable-drm).
Firefox and Widevine are external to the executable. A musl build of Pear
can start a compatible host Firefox on a glibc desktop.

On x86-64 Pear installs its own Firefox Nightly under
`$XDG_DATA_HOME/pear-music/gecko/current` (by default
`~/.local/share/pear-music/gecko/current`). Choose **Account** to start
sign-in. If setup is still running, leave the panel open and sign-in
will start as soon as Nightly is ready. Closing the panel cancels the
pending sign-in. The separate `firefox-nightly` profile persists across
updates. Pear starts Nightly as its own browser instance, with a private
home for browser-wide configuration and caches. Users switching from a
stable Pear Firefox profile may need to sign in once.

Pear checks Mozilla's Linux x86-64 Nightly builds on online startup and
every 30 minutes. It downloads a newer archive only when needed and checks
the signature against pinned Mozilla fingerprints before switching builds.
Active sessions keep their browser. The Debian and AUR packages also include
a systemd user timer for checks while Pear is closed on a logged-in desktop
using the default data location. **Private Firefox → Automatic updates**
controls both. Run `pear-music --install-gecko` to check manually.

Set `PEAR_FIREFOX` to the absolute path of a trusted executable to override
browser selection and skip in-app checks. The browser is
headless during playback and private library requests. Pause preserves
the stream. Stop releases the player. Pear keeps the last confirmed
account status across a browser restart and rechecks the current document
before allowing playback or account actions. The visible account action ends
any active subscription stream. Offline mode disables catalog and
subscription requests.

**Preferences → Playback → Prepare Apple Music on launch** starts
the hidden player while the initial page loads. This opt-in feature needs
an existing private profile. It checks Apple authorization and the
subscription country without requesting a song or opening the library.
Pear remembers the two-letter playback country separately from your
public chart country and rechecks it with Apple. A click during startup
uses the same player. Pear can send up to eight independent Apple Music
reads through Firefox while playback controls remain responsive. Each
read has its own reply ID and timeout. Writes stay ordered. Player events
wake Pear immediately, with a short polling fallback during startup and
near track boundaries.

Home, New, Radio, Concerts and the first pages of Songs, Albums, Artists,
Playlists and Recently Added can show a saved preview while Apple responds.
Library previews can contain up to four pages (200 rows). Live refresh
always starts at the first page and continues past the preview.
Pear reuses refreshed editorial shelves for five minutes. A failed refresh
keeps the preview visible. The first visit still needs a network response.
Pear reads private metadata from `$XDG_CACHE_HOME/pear-music/pages-v1`
(default `~/.cache/pear-music/pages-v1`) through io_uring. Files are scoped
to the Firefox profile and storefront and are ignored after seven days.
They contain display data, including titles and artwork URLs. Guest and
offline sessions skip previews, as do Library reads via the direct API.
Turning off listening history, starting sign-in or detecting sign-out
clears these files. **Clear cache** under Backup and storage removes them
even when Pear is offline.

Pear checks visible covers before speculative downloads, reuses equivalent
thumbnail URLs and backs off when the image server asks it to retry later.
It can fetch up to five thumbnails
from the next shelf in the direction of scrolling. The artwork worker
keeps up to 512 compressed JPEGs in `$XDG_CACHE_HOME/pear-music/covers-v1`
(default `~/.cache/pear-music/covers-v1`). The file holds at most 64 MiB
of images plus a 24 KiB index of URL hashes, timestamps, lengths and
checksums. Entries expire after seven days. The worker uses Linux
`readahead` for known hits and reports decoded images through io_uring.
Guest mode, offline mode and disabling listening history skip disk artwork
and prefetching. Clearing page previews also removes this file.

For native HTTPS requests Pear prefers HTTP/2 multiplexing, reuses DNS
and connections, and requests TCP Fast Open for direct connections.
Socket options are best effort and local to Pear. Firefox manages its
own remote connections. Set `PEAR_NET_STATS=1` to log status, connection
counts and request timings without URLs or headers. Set `PEAR_HTTP3=1`
to try QUIC with fallback on builds whose libcurl supports HTTP/3.

With preparation enabled, an unused player exits after two minutes ready
and idle. Each completed library request renews this interval. The default
on-demand mode keeps the player for 30 seconds after a library request.
Neither mode polls the idle player. Pausing a selected song preserves it.
Local-file launches, offline mode and snapshots skip early startup.
A fresh empty profile can report
that sign-in is needed as soon as Apple presents its sign-in button.
Existing profiles get time to restore authorization. Pear shows **Checking…**
during startup and reloads the visible Home, New, Radio, Concerts or Library
page when sign-in completes. A failed page load offers Refresh while the
account remains signed in. **Preferences → Connections
→ Set up API** (Ctrl+Shift+K) can use a saved connection or validate
a developer token or MusicKit signing key and an optional Music User Token.
Use absolute paths to private files. Pear stores validated tokens in the
desktop keyring via secret-tool. The signing key stays in its file.
Skip this setup to use the private Firefox profile for your library. Protected playback and changes to
the Apple account still use Firefox.

### Apple favorites

Heart a song from a list, the current player, or a matched radio track.
Pear keeps the original catalog ID through a song change and checks Apple's
`inFavorites` flag before updating the heart. It can do this while a library
page loads. A matching player button or a song-specific MusicKit request
performs the change. A missing response triggers a read-only check.
The approach follows [Kapple's player controls](https://github.com/Kapy2003/Kapple_Music/blob/64d0bfedda03c5b2bf5c266443fb979a3be8c895/electron/src/engine-playback.js#L6210-L6254).

**Pear favorites** also keeps titles from the desktop app. A cached title
alone never triggers removal from Apple. The local list grows as you add favorites.
Use Apple Library's Favorite Songs collection for an online refresh.

## Data and compatibility

- The native player reads the desktop library and stores its own edits
  in `native-library.json` and `native-settings.json` under the Pear data
  directory. The library and queue grow as needed, with a safety limit
  of 262,144 rows per list. Up to 64 local playlists share a 262,144-entry
  limit. The saved library including explicit queue requests must fit in
  128 MiB. Smart playlists can use all your favorites. Recent history keeps 200 rows.
- The download arrow matches an unprotected file or an entry in the
  configured download manifest. Ambiguous matches stop for review.
  Subscription streams and previews are excluded. The Downloads view
  scans regular files directly in the selected folder.
  **Play lossless FLAC** can use a matched local source or a direct
  HTTPS FLAC source. Streaming over HTTPS is forward-only.
- Edit shortcut bindings and choose a color preset or custom swatches
  under Preferences. **Private Firefox** can install or update Nightly
  with signature verification and automatic updates.
- Smart playlists use local filters. Listening stats draw on local history.
  Discord and scrobbling are opt-in. The scrobbling panel can import a
  private JSON file (owned by you, mode 0600) for Last.fm (Key, Secret,
  Session), Libre.fm (Service, Token) or Maloja (Service, Destination,
  Token). Keep account details out of shared folders and source control.

## Music tools

### Artist and album pages

In **Index → Artists** or **Genres**, filter the gallery, choose a cover
and switch between **Albums** and **Songs**. A single album opens beside
its track list when space permits. Use the back arrow above the list to
return to the gallery. Both views group the
tracks as Apple returns each page. Keep the view open while it loads.
Pear stops on a missing or invalid next offset, or after six consecutive
pages without new matches. Use Refresh to resume an interrupted load.
Play, shuffle and queue actions use the selection loaded when you click.

Click an artist’s name in the player or search results, or the chevron by
their library heading, to open their catalog profile. On wider windows,
choose **Artist page** beside the name. It includes Top Songs,
Latest Release, albums, singles and videos where available. Apple Music can
also supply portraits, playlists, similar artists and a biography. The star
appears when Apple reports the artist’s favorite state.

Catalog albums show the sleeve and a numbered track list. Scroll to
**Credits & release** for the release date, label, composition and production
credits when Apple includes them with the album. In **Library → Songs**,
sort by Album to group consecutive tracks under one cover.

Open a track’s menu and choose **Song details** for credits, tempo and key
where Apple supplies them. **Start station from song** uses that track as
the seed. Choose **Radio** on an artist profile to start their station.

On an artist or album, choose **Edit page**. Drag the handles or use the
arrows to reorder sections. Switch on the sections you want, choose a row
or grid for releases and set how many top songs to show. **Done** keeps
one layout for all artists and a separate one for albums. **Reset** restores
the full artist profile or the album track list with release credits.

### Queue and playback order

Right-click a song and choose **Play next** to put it directly after the
current song. **Play later** puts it at the end of your requests.
**Play after this list** puts it after the rest of the source album or
playlist, before Autoplay. The same three choices work for a whole
album, playlist or selected artist. A partial collection shows the
available song count. If the whole batch cannot fit, the queue stays unchanged.

In Songs the current sort and favorites filter determine the order of
playback and which songs can shuffle. Use Home, End, Page Up or Page Down
to navigate visible songs. In Artists you can search for a remembered
song or album title and then open the artist's entire library selection.
Back and Forward restore library destinations, filters and position.
Changing accounts clears those library history entries.

Drag a track to the gap between two upcoming songs in the queue drawer.
Drop it on the Queue tab to append it. Scroll **Up next** independently
or open the full queue with **Ctrl+Q**. Choose **Undo** or press **Ctrl+Z**
to reverse the last removal, clear or batch addition. The undo lasts until
another edit, a playback change or the end of the session.
The drawer shows a remaining
time only when every duration is known. Pear remembers requests between
sessions and leaves out Autoplay suggestions.

**Previous** rewinds a seekable track after three seconds. Press again
near the beginning to go back one track.

### Widget board and player window

In **Music tools**, choose **Widget board → Edit widgets** to show or hide
Up next, Quick controls, Recently played and Favorites. Choose **Player
window and full screen** in Music tools. Open a separate window for artwork
or synced lyrics, or select a display for full screen. The player shares
playback and the queue with the library. Drag the background to move it
and its edges to resize it. Press **L** to switch between artwork and
timed lyrics, **F** or **F11** to switch full screen, and **Esc** to close.
Artwork stays visible when timed lyrics are unavailable.

### Replay

Open **History → Replay** or **Listening stats → Replay**. Choose a month,
a year or all time. Set a daily or weekly listening goal and export a PNG
to share. Replay records listening time locally when you finish a song or
move on. It starts with plays from this version. Older history entries lack
the dates and listening times Replay needs. Guest mode and turning off
listening history pause recording.

### Cider plugins · Ctrl+Alt+X

1. Choose **Import plugin or commands**. Paste an absolute path to a
   built plugin folder, ZIP, .ciderplugin, JS or MJS file. Try the
   [Phrase tools folder](../examples/cider) to replay a phrase or copy the
   current title. A folder can contain a built dist directory.
2. Static commands work without a JavaScript runtime. For a dynamic plugin,
   choose **Review permissions and run**. It can see the current track,
   playback state and available lyrics. Playback controls, queue access and
   Audio Studio spectrum levels are separate permissions, off by default.
3. Start the isolated window. Plugin commands also appear in Commands.
   Review clipboard requests in Pear. Stop the plugin before loading another.

The WebKitGTK worker runs a single package with local modules, without
network or account access. The spectrum API exposes 28 levels while Audio
Studio is active. Configuration lives in memory. Plugins requiring Electron,
Node, arbitrary page injection, direct DSP access or network APIs won't
work. Cider itself is optional.

### Auto Mix · Ctrl+Alt+M

Enable Auto Mix and choose **Apply settings**. A continuous local queue can
overlap songs for 1–10 seconds, with beat detection, tempo sensitivity,
energy and loudness controls. **When to mix** adjusts skips, playlists,
albums, live recordings, DJ mixes and Autoplay suggestions. **Import Cider Auto Mix settings**
accepts JSON. Review the draft before applying it.

For **Apple Music crossfade**, enable **Auto Mix** and **Apple Music
crossfade**, then apply the settings.
Queue two different songs. Turn on **Within an album** to include consecutive
songs on the same album. At normal playback speed, Audio Studio builds a
short lead by gently stretching the outgoing audio without changing pitch.
It starts playing immediately. The tempo adjustment is capped at 6%.
The scrubber and lyrics follow the sound you hear.

Choose a transition length from 1 to 10 seconds. Pear targets that overlap
plus two seconds of extra audio to cover loading. If the next song loads
early, Pear holds its intro until the outgoing ending fits the transition.
When **Beat detection** is on, Pear compares the buffered ending and
intro. It can shorten the overlap to line up compatible beats or strong
four-beat accents. **Tempo sensitivity** controls how readily it trusts a
pulse. If the rhythm is unclear, it keeps a timed crossfade. **Loudness
matching** softens abrupt changes in level and can shorten a loud entrance.
**Energy boost** adds a small lift in the middle.

With Autoplay enabled, Pear looks up suggestions while the last song is
playing. They join the queue only when it ends. Disable **Autoplay
suggestions** in **When to mix** to keep Autoplay without this overlap.

Pear uses a single authorized player and a temporary stereo buffer in its
private PipeWire route. A late seek, early skip, quiet outro or slow load
can shorten the overlap or leave a gap. Pause holds the buffer. Seek,
stop and cancelled loads clear it. Sustained silence can use up the lead.
Previews, radio, videos and repeat-one skip the effect.

### Audio Studio · Ctrl+E

When **System default** is selected, Studio follows desktop output changes.
For a specific output, Pear tries to reconnect to that device after a
disconnect. Choose a different output to cancel the retries. If recovery
times out, reconnect your device and reapply the effects.

Drag the ten EQ sliders or choose a preset and apply. View the live spectrum,
try the measured headphone scene for Apple stereo, or load a stereo WAV
impulse up to four seconds long in place of EQ. The worker processes
Pear's own output at 48 kHz on a temporary PipeWire route.
Local Atmos requires the separate pear-atmos helper for unprotected files.

Use the microphone button in lyrics to toggle **Sing**. Adjust its strength
in Audio Studio. It reduces centered sound in the vocal range, which can also
affect centered instruments. It needs PipeWire Pulse. **Sound Check** uses
loudness data from Apple Music when available. A track without a loudness
measurement plays at its original level.

### Dolby Atmos from Apple Music

Firefox can't decode Atmos itself, so Apple Music songs with a Dolby Atmos
mix play Apple's own headphone render of it, the binaural AAC rendition
of Apple's enhanced stream, which keeps the mix's spatial placement in
stereo. **Show audio quality in the player** labels those songs
**Dolby Atmos · Headphones**. Decryption stays in Firefox's Widevine
module with licences Apple issues to your account. The headphone scene in
Audio Studio pauses for these songs, which are already rendered for
headphones, and resumes after them. Turn the mix off with **Dolby Atmos
as headphone mix** under Preferences › Audio. The change applies from the
next song.

### Synced lyrics and timing

**Ctrl+Shift+Y** opens synced lyrics. **Ctrl+Shift+U** opens immersive lyrics.
Pear loads adjacent LRC files, cached lyrics and available Apple Music lyrics.
Pear highlights a line as a unit when the source gives only line times.
Spring sweeps across its height and Bloom fades the line in and out.
Word and syllable highlights use timestamps supplied with the lyrics.
Choose **Find timed lyrics on LRCLIB** for another source. The renderer uses
HarfBuzz and FriBidi to keep marks and joined letters together during timed
highlighting. Install libthai for dictionary breaks in Thai titles and lyrics.
Without it, Pear can wrap at syllable and grapheme boundaries.
Select a timed line to seek on a track with a known duration. Use
**Ctrl+Alt+Y** to open the lyrics menu. Press **Ctrl+F** while viewing lyrics
to search the original, translations, pronunciation and backing vocals.
Click a timed match or press Enter to jump to it.

In Preferences, enable **Show translated lyrics** to use translations from
Apple when available. **Dual-language lyrics display** keeps the original
above the translation. **Romanization** lets you put the pronunciation
below the original or in its place.

#### Optional local translation

Use the globe in the lyrics column or **Ctrl+Alt+Y → Translate lyrics**.
Choose a target language to translate this song. **Restore original lyrics**
drops the generated text. It also disappears when the song, source lyrics
or profile changes. AI wording can be inaccurate.

Pear expects a running [Ollama](https://ollama.com/) server on your computer.
For example, start `ollama serve` if necessary and use `ollama pull qwen2.5:3b`
to install a multilingual model. Pear never installs models or starts a server.
It uses the first eligible installed model by default. Launch with
`PEAR_OLLAMA_MODEL=qwen2.5:3b pear-music` to choose one explicitly.
`PEAR_OLLAMA_PORT` changes the port on 127.0.0.1 (default 11434).

Only an explicit translation request sends lead lyric lines to the local
server. Pear bypasses proxies, rejects cloud models and leaves Apple
translations, saved lyrics, casting and timestamps untouched. Inference
runs on a worker. You can cancel in the translation menu.

Choose **Synced lyrics → Edit timestamps**. Drag a line on the timeline or
use the arrow keys. Press **T** for tap sync, then press **Space** at the
start of each line. **Backspace** moves back one line. **Save LRC as…**
writes the original lyrics and available word timing to a new file.
Apple’s translation and pronunciation layers stay separate from that export.

### Google Cast and listening rooms

Choose **Google Cast** to scan for devices or enter the receiver's IPv4
address. Confirm the device before replacing its playback. Cast sends
Pear's audio as 320 kbps MP3 over HTTP. Use a trusted LAN. Control traffic
uses TLS without receiver identity verification. Stop Audio Studio before
casting. **Stop casting** restores the previous route. AirPlay uses
PipeWire RAOP and Avahi from Audio output.

Listening rooms start on this computer. Sharing on a LAN requires selecting
an address. Only share the invitation on a trusted network. Traffic is
unencrypted. Guests can request songs. The host verifies them against the
public Apple catalog and approves or declines them. Remote playback
controls are off by default on a LAN. The invitation expires after two hours.

### Remote control

Open **Preferences → Integrations & desktop → Remote control**. The three
switches work independently. Pear remembers the local API switch. Network
sharing always starts off.

#### Claude Code and Claude Desktop

Turn on **AI apps and scripts**. In Claude Code, use **Copy Claude Code
setup command** in Pear and run it in your terminal. The command contains
only the executable path and options. A source build looks like this.

```sh
claude mcp add --scope user pear -- /absolute/path/to/native/build/pear-native --mcp
```

For Claude Desktop, merge the following entry into the existing MCP server
configuration and restart the client. Replace the example path with the
absolute path to the native executable on the same Linux machine.

```json
{
  "mcpServers": {
    "pear": {
      "command": "/absolute/path/to/native/build/pear-native",
      "args": ["--mcp"]
    }
  }
}
```

The stdio bridge answers initialization, ping and tool discovery even when
Pear is closed. Calls require a running player with its local API enabled.
The bridge and Pear check each other's Linux user ID on a local Unix socket.
The bridge reads the token for each call. Run it with the same data directory
as Pear. If the bridge is unavailable, check for another player instance.

Try asking for the current song or queue. The tools are `now_playing`,
`queue_list`, `play`, `pause`, `next`, `previous`, `seek` (seconds),
`set_volume` (0 to 1), `playback_control`, `search` and `search_and_play`.
The last tool starts playback when catalog results arrive. Catalog searches
require an online player.

#### Local HTTP clients

The opt-in API listens on `127.0.0.1:10767`. Pear generates a private
`api-token` file (mode 0600) in `$XDG_DATA_HOME/pear-music`, normally
`~/.local/share/pear-music`. Use the file's single line as a Bearer token or
`apptoken` header. Keep it out of URLs, shell arguments, logs and shared
configuration. Only grant access to trusted apps. The token authorizes
playback and management endpoints. Public health and discovery responses
do not authorize control.

For Claude Code over HTTP, use the following MCP configuration with
`PEAR_API_TOKEN` supplied privately to the client by your environment.
Keep the placeholder in the file. Choose either this transport or stdio.

```json
{
  "mcpServers": {
    "pear": {
      "type": "http",
      "url": "http://127.0.0.1:10767/api/v2/mcp",
      "headers": { "Authorization": "Bearer ${PEAR_API_TOKEN}" }
    }
  }
}
```

Send one JSON-RPC message per POST with a Content-Length. Notifications
receive HTTP 202. There is no GET stream. REST playback uses
`/api/v1/playback/*`, and `/ws` accepts credentials in the upgrade headers.
Socket.IO also accepts the token in its namespace connect packet.
Cross-origin browser access and query-string credentials are disabled.

Use **Change token** in Integrations to paste a new secret or confirm an
empty field to generate one. Rotation invalidates subscriptions and replaces
the private file. Update any clients holding the old token. The stdio
bridge picks up the change automatically. Settings exports omit the token
and API switch.

#### Phone remote

1. Turn on **Phone remote** and choose a private address on a trusted
   network shared with your phone. Keep the Remote control panel open.
2. Open the displayed HTTPS link on the phone. Pear creates a temporary
   self-signed certificate for this sharing session. Before proceeding,
   compare the certificate's full SHA-256 fingerprint with both halves in
   Pear, in order. Stop if they differ or the browser cannot show it.
   The fingerprint changes when you stop all sharing and start again.
3. Enter the six-digit code on the phone. A code lasts five minutes and
   changes after each pairing. **New pairing code** replaces it. Five
   failed attempts lock pairing for the rest of the minute. Twenty failures
   replace the code.
4. Use the phone to pause, resume, skip, seek or adjust volume. Up to four
   phones can pair. Each session is bound to the phone's address and expires
   after 30 minutes of inactivity. The browser keeps its key in tab session
   storage when available. **Forget paired phones** or switching off
   **Phone remote** revokes all phone sessions.

To continue on another Linux computer, pair its browser using the same
steps. Pause an Apple Music song and choose **Continue in Pear here** on
the paired page. The browser opens a link such as
`pear://resume/12345?at=28` in the receiving computer's installed Pear.
Only the catalog ID and position in whole seconds travel in the link.
The receiver needs its own Apple Music session and access to that song in
its region. The link is unavailable for radio, videos and local files.
The public now-listening page has no resume links.

**Share now listening** makes the current title, artist, album, artwork
and progress visible at `/now` to anyone on the selected network without
pairing. Artwork may load from Apple's image servers. This page cannot
control playback. Turn both switches off to close the LAN listener. The
phone service never accepts the desktop API token or serves the desktop API.

### Apple Music streaming quality

**Check available catalog formats** describes what Apple publishes for a song.
The player badge shows the format Pear plays. A Lossless or Hi-Res Lossless
catalog entry does not enable ALAC in Pear’s Firefox player. Apple Music
subscription playback in Pear currently uses AAC or Apple's headphone mix.

### Editing Apple playlists

Select **Apple playlists** in the library and open a playlist that Apple
marks editable. In a track menu you can rename the playlist or review a
removal or move. Pear refreshes the list after Apple confirms a change.
Editing requires the live Firefox library. Cached previews and separate
direct API accounts cannot grant permission.

Use **Move to position…** for long moves. Enter a position starting at 1
and review the move before confirming. Load every page of the playlist
first. Pear can reorder more than 100 tracks when every entry is a
distinct catalog song. Removal by ID also requires a complete list and a
unique match. Repeat appearances stay visible.

A move replaces the whole order in one request. Pear checks the live order
before writing, then reads it back. Avoid simultaneous edits in another
player during this operation. Apple may reject a large request. If the
result is unconfirmed, refresh and check the list before trying again.

You can create a private Apple playlist from the queue or append to an
editable playlist. Pear checks the entire selection before sending ordered
groups of up to 100 catalog songs. A later group can fail after earlier
groups succeeded. If Pear reports a partial result, check the playlist
before retrying. Pear never resends an unconfirmed group automatically.

### Not yet available

Full accessibility (AT-SPI) and Cider's
closed cloud services (Taproom licensing, `exp-rise.cider.sh` FM/Cloud
Parties/Community Lyrics/Marketplace, and macOS Apple Intelligence) are not
implemented. Native system tray integration (`StatusNotifierItem` +
`dbusmenu`), XDG desktop portals (notifications, idle inhibit, color scheme,
file chooser), deep-link URL schemes (`pear://`, `cider://`, `music://`,
`itms://`, `itmss://`, `itunes://`), loopback control API (`127.0.0.1:10767`
REST + `/ws` WebSocket + `/api/v2/mcp` MCP JSON-RPC 2.0), ListenBrainz and
loopback browser OAuth scrobbling, customizable Discord Rich Presence, proxy
configuration, Cast track metadata refreshes, Diagnostics & GPU info, and
HarfBuzz/Fontconfig/FriBidi text shaping are implemented.

## Generated sources

The native executable uses C and assembly. Shortcut definitions,
navigation, SVG icons, markets, rates, lyric lookup, color math, spotlight
geometry, the Auto Mix math and six color presets were once generated from
the C# app. With that app retired, the checked-in files in `tools/` are the
source of truth. Edit them directly.

## Build

Use a recent Linux host with unprivileged io_uring, clone3, pidfds and
a Wayland compositor or X server. Use current kernel headers. Tests exercise
io_uring futex operations and multishot timeouts. The renderer checks
for Vulkan 1.4.340 or newer, `VK_EXT_descriptor_heap`,
`VK_KHR_shader_untyped_pointers`, DRM properties, buffer device address,
timeline semaphores and exportable sync file fences. GPU checks require a
compatible driver. Software drawing still needs the Vulkan loader. The build also needs recent
SPIRV-Tools with [SPV_EXT_descriptor_heap](https://github.khronos.org/SPIRV-Registry/extensions/EXT/SPV_EXT_descriptor_heap.html)
and libcurl with HTTPS and WebSockets.

On Alpine Linux 3.25 the development packages and a Radeon runtime can be
installed with the following commands. Choose the driver for your GPU.
Run the build from this directory in the source tree so the assembler
can embed the font, icon and Apple player scripts from the parent directory.

```sh
apk add build-base linux-headers pkgconf vulkan-headers vulkan-loader-dev \
  wayland-dev wayland-protocols libx11-dev spirv-tools freetype-dev libpng-dev \
  libjpeg-turbo-dev libxkbcommon-dev curl-dev jansson-dev dbus-dev openssl-dev zlib-dev
apk add ca-certificates mesa-vulkan-ati mpv curl ffmpeg
make -j4 CC=gcc
build/pear-native --test
```

Run `make -j4 workers` for the optional Cider and Audio Studio helpers.
Install PulseAudio development headers (pulseaudio-dev on Alpine) to build
the studio worker. Run both helpers beside the executable or set
`PEAR_CIDER_WORKER` and `PEAR_STUDIO_WORKER` to absolute paths. A musl
main executable can launch separate host-built workers. Use a different
build directory for each toolchain, e.g. `make -j4 BUILD=build-host workers`
on the host after a musl cross-build. The plugin
worker needs WebKitGTK 6.0 and bubblewrap on Wayland. Audio routing
uses PipeWire, its PulseAudio server and command-line tools. Cast
needs FFmpeg with libmp3lame and Avahi for discovery. Nightly installation
requires curl, GnuPG, tar and xz. Nightly needs GTK 3, libXtst and ALSA.
Keyring access needs secret-tool and a Secret Service.

Use a musl toolchain with a matching sysroot, Vulkan ICD, loader and
libraries. The binary is dynamically linked. A normal host GCC build
also works with recent headers, but follows the host libc. Avoid mixing
musl and glibc inside one process. Set `WAYLAND_XML` and `DMA_XML` if
the protocol XML files are outside the standard wayland-protocols tree.
The build also uses cursor-shape-v1, tablet-v2 and xdg-decoration. Set
`PROTOCOL_ROOT` to the directory containing stable, staging and unstable. D-Bus support is detected with pkg-config.
Use `make BUILD=build-min DBUS=0` to omit MPRIS. Use a fresh BUILD
directory after changing compilers or flags.

The [Makefile](Makefile) uses C11, -O3, native architecture and tuning,
LTO, hidden visibility, section garbage collection, stack protection,
RELRO, immediate binding and a non-executable stack. x86-64 also enables
control-flow protection. The default binary targets the build machine.
Set `ARCH=x86-64` for a broader x86-64 instruction baseline.

### Profile-guided build

```sh
make -j4 BUILD=build-pgo pgo-generate
make BUILD=build-pgo pgo-train
# Optionally exercise typical listening, scrolling and resizing, then quit.
build-pgo/pear-native
make -j4 BUILD=build-pgo pgo-use
build-pgo/pear-native --test
```

Keep the same compiler, sources and build path for both passes. The built-in
training step uses synthetic data and exercises rendering without signing in.

## Checks

| Command | Coverage |
| --- | --- |
| `make -j4 check` | Assemble and validate both SPIR-V modules, check the ring, mpv with null output, folder scanning, Firefox input checks, GPU readback, cached durations, all twelve views, menu actions, pointer targets and progress damage at 1× and 2×. |
| `make port-check` | Regenerate and compare the C port with the desktop references. |
| `python3 tests/download-https.py build/download-test` | Exercise local HTTPS downloads and direct FLAC streams. |
| `python3 tests/studio-pipewire.py build/pear-studio-worker build/studio-route-test` | Verify routing, spectrum and teardown using an isolated audio server. |
| `PEAR_TEST_LOOPBACK=1 build/ring-test` | Exercise the loopback networking paths. |
| `make ff-check` | Launch a real Firefox against Apple Music with a temporary signed-out profile. Requires network access. Set PEAR_FIREFOX explicitly when using a private installation. |
| `bash tests/media.sh` | Test MPRIS in a separate D-Bus session with null output. Requires bash, cc, Python 3, dbus-run-session, busctl, gdbus and mpv. |
| `build/pear-native --smoke` | Open an offline Wayland window and exit after three seconds. Add `--dmabuf` for direct presentation. |
| `make check-gpu-switch` | Simulate unplugging and reconnecting while scrolling in one Wayland window. Requires compatible discrete and integrated GPUs. |
| `PEAR_TEST_SCROLL=1 build/pear-native --smoke` | Scroll Preferences by three notches in the isolated window. Check for intermediate frames, the exact stopping position and idle animation state. |
| `build/pear-native --snapshot >chart.png` | Fetch a public chart and render the actual native UI offscreen. No private library is read. |

On Wayland, Pear checks Linux power supplies when opening the renderer.
Its [adapter ranking](gpu_policy.h) follows [Avernella](https://github.com/novesce/avernella/blob/1e617e818ade3ab83c41c367deab565e105f4866/src/render/vk_adapter.h)
on AC power or when power information is unavailable. It tries discrete
NVIDIA GPUs first, then other discrete and integrated graphics. Like
[NAP](https://github.com/novesce/nap/blob/dd4fd594ebdeaab7f37547632c3c45b0f6fcf1fa/ZLUDA.md#automatic-gpu-switching),
Pear favors integrated graphics when the laptop battery is discharging.
At startup Pear tries the next compatible device if pipeline creation or
initial window allocation fails, then falls back to software rendering.

With automatic selection on a hybrid laptop, Pear listens for Linux
power supply events through io_uring. It waits 300 ms for charger and
battery readings to settle. If the kernel event socket is unavailable,
Pear checks every five seconds. The new device and shaders are prepared
while the old GPU keeps drawing. As in [Avernella](https://github.com/novesce/avernella/blob/1e617e818ade3ab83c41c367deab565e105f4866/src/ui_gpu.c),
the window stays open while the renderer changes. You may see a brief
pause while the driver replaces the window buffers. If that fails,
Pear tries to restore the previous GPU.

To keep using one device regardless of power source, pass `--gpu Radeon`,
`--gpu NVIDIA` or a DRM node such as `--gpu /dev/dri/renderD128`. This overrides the saved renderer preference.
An explicit `--legacy` or `--x11` still selects CPU rendering. You can
check the active device under **Diagnostics & GPU Info**.

For synchronization checks on a host with
the Khronos validation layer, set `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`
and `VK_LAYER_VALIDATE_SYNC=1` before running the GPU and Wayland tests.

To measure scrolling in an isolated window, run this command from `native`

```sh
PEAR_FRAME_STATS=1 PEAR_BENCH_SCROLL=commands PEAR_BENCH_FLING=1 PEAR_SMOKE_MS=6000 build/pear-native --smoke
```

Use `commands`, `tools` or `1` (Preferences) for offline tests. Use
`discover` for the public chart with online artwork. Omit `PEAR_BENCH_FLING`
to measure the wheel. With monotonic Wayland presentation feedback,
**displayed frame interval** measures the time between presented animation
frames. At 120 Hz one refresh takes 8.33 ms. The missed refresh count
includes intentional skips if you set a lower frame cap.

To exercise single-core rendering, use `taskset` with one CPU from your
allowed set and add `--legacy` to the smoke command. On a machine with
more cores, `PEAR_RASTER_THREADS=0` disables just the raster helpers.
In Preferences, Pear compares drawing commands and recomposes changed
tiles. Each Wayland software buffer accumulates its own outstanding
updates. Changes to lighting or the backdrop require a fresh composite.
With or without helpers, software rendering combines drawing and background
blending in one pass per band. The final raster work falls under
**upload and submit** in frame stats. Compare displayed intervals or
total frame cost across modes.

Set `PEAR_BENCH_DISCOVER=1` when running `--snapshot --scale 2` to
compare CPU redraws of the same chart with and without the retained
spotlight. The check compares pixels and click targets and reports
timing on stderr. It requires the high-resolution artwork to load.
It measures rendering only.

### Comparing line timing with Spicy Lyrics

Run `tools/check-lyrics.sh /path/to/spicy-lyrics` from `native/` after building
Pear. The test needs Python 3.9+, Node with `stripTypeScriptTypes`, CUDA,
and a local [Spicy Lyrics checkout](https://github.com/Spikerko/spicy-lyrics)
containing commit `710ce3fdce6954acb14423b613cbd900e567ecf8`. It runs offline.
To check a song, append a line-timed TTML path and the duration in milliseconds.
Use ordered, non-overlapping lines with explicit start and end times and no spans.

The harness compares the sidebar at 1× with immersive lyrics at 2×. It
replays identical playback reports through the upstream TypeScript clock
and Pear’s C clock at 60, 120, 165 and 240 Hz. It also checks pauses,
seeks, jitter and offset changes. CUDA evaluates the animation time,
active line and progress for each frame and compares the scroll targets.
Only numeric timings reach the reference code. This measures agreement
on the same cues. The original vocal timing and audio device latency
require a separate listening check.

For live position reports, set `PEAR_LYRICS_MPV=1`. The test launches its
own mpv with silent audio and null output, then samples playback, pause,
resume and seeks over a private socket. It never connects to a running player.

### Comparing word timing and motion

[Pass It On](tests/lyrics/pass-it-on.ttml) is an original, synthetic Richard
Stallman song that exercises split syllables, held notes, a missing end time,
duet lines, backing vocals, short notes, instrumental gaps and credits.
The [line](tests/lyrics/pass-it-on-lines.ttml) and
[untimed](tests/lyrics/pass-it-on-static.ttml) versions exercise simpler
inputs. There is no recording. These fixtures are safe to publish.

From `native/`, use a local checkout of the same pinned revision as the
line test. Install the three reference dependencies in its parent directory
once. For example, with the checkout at `build/sync/upstream`, run

```sh
npm install --prefix build/sync --ignore-scripts --no-audit --no-fund --no-package-lock \
    fast-xml-parser@5.11.0 cubic-spline@3.0.3 d3-ease@3.0.1
tools/check-lyrics-motion.sh build/sync/upstream
PEAR_LYRICS_MPV=1 tools/check-lyrics.sh build/sync/upstream tests/lyrics/pass-it-on-lines.ttml
```

The motion script accepts additional local word-timed TTML paths. The Node
adapter runs the pinned TypeScript parser and selected animator functions
offline. Only numeric records cross into the C11 comparator. The native
binary exports its actual layout after wrapping in both views. The suite
checks 32 combinations per song, then tests overlap, focus, scroll targets
and background visibility at 120 Hz and around transitions in each default
style. Untimed TTML is checked for row count and absence of timing. The
[C tests](tests/spicy_lyrics.c) also cover manual untimed scrolling.

The C driver advances stateful springs in order. CUDA compares the numerical
output in batches. Set `PEAR_CPU_ONLY=1` on the motion script to compare on
the CPU. Neither CUDA nor Node is required to display lyrics in Pear.
See [settings coverage](tools/lyrics-options.md) for host differences,
including Spotify-only controls. No reference source or private track files
are bundled.

### Checking the glass

After building Pear, run `tools/check-glass.sh` from `native/` on a
development machine with Vulkan, CUDA and libpng. It compares the Mojave
player and Music tools at 1× and 2× across all six presets. The script
prints the snapshot directory and runs the CUDA harness on each pair.
It counts RGB mismatches and reports the maximum channel error as well as
SSIM and PSNR. A rounded SSIM of 1 can hide a few mismatched pixels.
Different texture samplers and floating-point rounding can affect edges.
CUDA is only a development dependency for these comparisons.

The [software compositor](software_glass.c) builds the blur pyramid in
tiles. It caches the lighting behind controls and blends text and controls
over it each frame. New artwork, resizing or moving a pane can cost more
than scrolling a stationary one. The CPU cache test runs in `make check-cpu`.
`make check` also compares a synthetic color field with Vulkan readback.
These tests cover glass within the window. Desktop translucency and the
animated transition between cover backgrounds remain Vulkan features.

#### Checking the foreground refraction shortcut

Run the software renderer offline with sample tracks at a fixed size. This
measures 61 complete menu redraws after three warmups and prints median and
95th percentile CPU times. It excludes display submission and PNG encoding.
Leave out `--scale 2` to measure 1240 × 860 instead.

```sh
(
    export PEAR_SNAPSHOT_SCRIPTS=1 PEAR_SNAPSHOT_MOJAVE=1 PEAR_BENCH_GLASS=1 PEAR_SNAPSHOT_RECIPE=3
    unset PEAR_GLASS_FULL
    PEAR_GLASS_FULL=1 build/pear-native --snapshot --offline --legacy --top --scale 2 >build/reference.png
    build/pear-native --snapshot --offline --legacy --top --scale 2 >build/fast.png
)
```

`PEAR_GLASS_FULL=1` selects per-pixel floating-point refraction. The default
uses the same full-resolution source for Clear Ice, interpolates displacement
inside the lens and evaluates the rim at each pixel. Change the recipe from
3 to 0 for Regular. Neither rendering path requires CUDA.

On a CUDA development machine, compare the menu area with the optional
[image harness](tools/glass_compare.cu). Halve the four coordinates at 1×
or omit them to compare the entire frame.

```sh
nvcc -O3 -arch=native tools/glass_compare.cu -lpng -o build/glass-compare
build/glass-compare build/reference.png build/fast.png 672 72 1136 1576
```

The harness reports luma SSIM over 8 × 8 windows, RGB PSNR, RMS error and
peak channel difference. A perfect match gives SSIM 1 and zero RGB error.
Check the rim and small lettering visually too.

To time the compositors with fixed synthetic artwork, run the following
from `native`. The first run uses one CPU thread. The GPU runs include
submission, offscreen readback and waiting for a sync file. Each case
reports the median and p95 over 31 samples after warmup, minor page
faults and a final frame hash. Compare hashes on the same device.

```sh
make build/bench-optics
build/bench-optics
build/bench-optics Radeon
build/bench-optics NVIDIA
```

## Implementation

- **Frame loop.** [main.c](main.c) integrates Wayland read preparation,
  frame callbacks, signalfd, GPU sync files and player watches with
  [ring.c](ring.c). One submitted frame can be in flight. No animation
  timer submits frames when idle. Eligible playback ticks repaint just
  the progress strip or the Mojave player. The final Vulkan compute pass
  still composites the entire output image. Software rendering tracks
  changed rectangles separately for both shared buffers. Scrolling menus
  restore the areas occupied by the last frame’s text and controls. Each
  buffer retains its own map of those areas to account for missed frames.
  When both buffers are busy the Wayland buffer release wakes the existing
  io_uring watch.
- **Rendering.** [ui.c](ui.c) rebuilds the backdrop on resize, artwork or theme changes and rasterizes
  text, icons and controls into premultiplied RGBA8 on the CPU. [vk.c](vk.c)
  uses the [descriptor heap extension](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_descriptor_heap.html).
  Two host-mapped buffers have separate driver-reserved tails. Sampled
  and storage image descriptors occupy pairs of slots. The sampler
  lives in its own heap. One bind per heap per command buffer serves the
  blur and glass passes. Device-reported strides and alignments govern
  writes. Placed mappings use `VK_EXT_map_memory_placed` where supported.
- **Glass.** [pack.S](pack.S) and [portable.c](portable.c) implement a
  32-byte lens record, 64-byte push block and damage expansion on x86-64,
  AArch64 and the portable C path. The push block carries four descriptor
  indices, dimensions, mode, lens count, four sampling floats and a
  64-bit lens address at byte 48 followed by padding. [blur.spvasm](shaders/blur.spvasm)
  caches a dual-Kawase backdrop. [glass.spvasm](shaders/glass.spvasm)
  computes the rounded distance field, edge refraction, dispersion,
  rim lighting and foreground composite at output resolution.
  Only requested 64 × 64 tiles need full-size blur reconstruction. Moving
  a pane adds missing tiles without rebuilding the smaller levels.
  [Software glass](software_glass.c) reuses horizontal filter samples across
  16 rows, with SSE2 and AArch64 NEON conversions adapted from
  [GlassyAss](https://github.com/novesce/GlassyAss). Both renderers reuse
  mappings across small resizes with at most 2 MiB of spare capacity.
  On a minimize or hide request Pear lets Linux reclaim the temporary menu
  and refraction workspace with `MADV_FREE`.
- **Presentation.** Default presentation uses Wayland WSI. The optional
  `--dmabuf` path negotiates DRM modifiers, exports buffers, transfers
  foreign queue ownership and bridges sync files with DMA-BUF reservation
  fences. It does not implement the Wayland DRM syncobj protocol. CPU
  overlay uploads still use mapped staging.
- **Scheduling.** The raw ring uses acquire/release publication, fixed
  files and buffers, provided buffers, linked requests and multishot
  readiness. [topology.c](topology.c) starts with the allowed affinity
  mask and reads sibling, L3 and CPU capacity data. `--sqpoll` requests a
  separate physical core in the same cache group, with fallback to a
  deferred single-issuer ring. The default avoids a busy polling thread.
  Affinity is best effort and does not reserve CPUs exclusively.
- **Isolation.** [runtime.c](runtime.c) uses guarded mmap arenas and
  64-byte allocations, DONTDUMP and WIPEONFORK for private buffers,
  optional pkeys and mseal on immutable assets, no-new-privileges and a
  small seccomp denylist. mpv runs with configuration and scripts disabled
  and a Landlock TCP restriction where supported. Guard pages catch
  boundary crossings, not every invalid access within an arena.
- **Process boundaries.** [firefox.c](firefox.c) controls a private
  Firefox over loopback WebDriver BiDi. The existing Pear Apple JavaScript
  runs in Firefox. [local.c](local.c) passes the opened file to mpv.
  libcurl handles TLS and HTTP. These processes and libraries, the Vulkan
  driver, Wayland setup, directory enumeration and child cleanup can use
  their own system calls and allocators. The ring is the native event
  loop, not a replacement for every operation in those components.
