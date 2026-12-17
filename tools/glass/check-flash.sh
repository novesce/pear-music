#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Click the published app under a fresh X server, desktop bus and profile.
set -euo pipefail
cd "$(dirname "$0")/../.."
test -x build/managed/pear-music || { echo 'Run ./build.sh first.' >&2; exit 1; }
if [[ -x "$HOME/.dotnet/dotnet" ]]; then export DOTNET_ROOT="${DOTNET_ROOT:-$HOME/.dotnet}"; fi
profile=$(mktemp -d)
trap 'rm -rf -- "$profile"' EXIT
export HOME="$profile" XDG_CONFIG_HOME="$profile/config" XDG_DATA_HOME="$profile/data"
export XDG_CACHE_HOME="$profile/cache" XDG_RUNTIME_DIR="$profile/runtime"
export PEAR_FIREFOX="$profile/no-browser"
unset WAYLAND_DISPLAY
mkdir -pm700 "$XDG_CONFIG_HOME/pear-music" "$XDG_DATA_HOME" "$XDG_CACHE_HOME" "$XDG_RUNTIME_DIR"
echo '{"liquidGlass":true,"glassAmount":85,"sidebarOpacity":80,"level":0}' > "$XDG_CONFIG_HOME/pear-music/preferences.json"
# No host portals, sound daemons or service activation on this private bus.
cat > "$profile/bus.conf" <<'BUS'
<busconfig>
  <type>session</type>
  <listen>unix:tmpdir=/tmp</listen>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow receive_sender="*" eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
BUS
dbus-run-session --config-file="$profile/bus.conf" -- xvfb-run -a -s '-screen 0 1300x900x24' bash -eu <<'SESSION'
build/managed/pear-music --downloads &
app=$!
trap 'kill "$app" 2>/dev/null || true' EXIT
name=org.mpris.MediaPlayer2.pear_music
gdbus wait --session --timeout 15 "$name"
id=$(timeout 8s xdotool search --sync --onlyvisible --name '^Pear Music$' | head -1)
xdotool windowfocus "$id" mousemove 1150 570
xdotool getwindowgeometry "$id" | grep -q '1240x860' || exit 1
xdotool windowmove "$id" 30 20
sleep 2
# Capture the History / Downloads selection, Shuffle and two static regions.
ffmpeg -nostdin -loglevel error -f x11grab -draw_mouse 0 -framerate 30 -video_size 580x650 \
    -i "$DISPLAY+0,220" -frames:v 120 -pix_fmt rgb24 -f rawvideo "$HOME/frames" &
capture=$!
sleep .48
for y in 255 299 255 299; do
    xdotool mousemove 115 "$y" click 1 mousemove 1150 570
    sleep .24
done
for i in 1 2 3 4; do
    xdotool mousemove 550 809 click 1 mousemove 1150 570
    sleep .24
done
wait "$capture"
gdbus call --session --dest "$name" --object-path /org/mpris/MediaPlayer2 --timeout 4 --method org.mpris.MediaPlayer2.Quit >/dev/null
wait "$app"
trap - EXIT
SESSION

python3 - "$profile/frames" <<'PY'
import sys

def patch(frame, x, y, width, height):
    stride = 580 * 3
    start = (y - 220) * stride + 3 * x
    return b"".join(frame[p:p + width * 3] for p in range(start, start + stride * height, stride))

with open(sys.argv[1], "rb") as video:
    changes = [0] * 4
    for i in range(120):
        frame = video.read(580 * 650 * 3)
        if len(frame) != 580 * 650 * 3:
            raise SystemExit("Incomplete Xvfb recording")
        samples = [patch(frame, 55, 540, 80, 45), patch(frame, 332, 855, 23, 15),
                   patch(frame, 55, 240, 85, 72), patch(frame, 540, 800, 20, 20)]
        if i == 0:
            first = samples
            if len(set(first[0][::3])) < 3:
                raise SystemExit("Expected a rendered glass backdrop before clicks")
        for j, sample in enumerate(samples):
            changes[j] += sample != first[j]
print("Frames differing from the initial pane over 120 frames:", dict(zip(
    ("sidebar", "player", "selection", "shuffle"), changes)))
if min(changes[2:]) < 3 or any(changes[:2]):
    raise SystemExit("Missed input or glass flash")
PY
