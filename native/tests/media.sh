#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Isolate the session bus, use real player controls and decode only silent
# fixtures with mpv's null output. No compositor, network or account required.
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
export work
python3 - "$work" <<'PY'
from pathlib import Path
import sys, wave
for title in ('First','Second'):
    with wave.open(str(Path(sys.argv[1]) / (title+'.wav')), 'wb') as f:
        f.setparams((1, 2, 8000, 0, 'NONE', ''))
        f.writeframes(bytes(2*8000*15))
PY
cat > "$work/session.c" <<'C'
#include "app.h"
#include "media.h"
#include "studio.h"
void download_cancel_pending_play(struct app *app) { (void)app; }
void pear_transition(struct app *a,int ms,bool adaptive,int tempo,int loudness,bool energy) {
    (void)a; (void)ms; (void)adaptive; (void)tempo; (void)loudness; (void)energy;
}
#include <assert.h>
#include <string.h>

int main(int argc,char **argv) {
    static struct app a;
    assert(argc==3);
    assert(restrict_self());
    a.ring=ring_open(false);
    assert(a.ring);
    local_init(&a);
    a.local.muted_test=true;
    a.offline=true;
    a.volume=.3;
    a.page=FILES;
    a.tabs[FILES].n=2;
    for (int i=0;i<2;i++) {
        struct song *s=&a.tabs[FILES].songs[i];
        s->path=argv[1+i];
        COPY(s->name,i ? "Second" : "First");
        COPY(s->artist,"Pear");
        COPY(s->album,"Samples");
    }
    struct media *m=media_open(&a);
    assert(m);
    assert(ring_timeout(a.ring,10000,TEST_END,false));
    while (!a.finished) {
        uint64_t tag;
        int res;
        bool more;
        assert(ring_next(a.ring,&tag,&res,&more,true)==1 && tag!=TEST_END);
        if (tag>=400 && tag<600) media_event(m,tag,res,more);
        else player_event(&a,tag,res,more);
        media_publish(m);
    }
    media_free(m);
    player_finish(&a);
    ring_close(a.ring);
}
C
cc -std=c11 -O2 -D_GNU_SOURCE -DPEAR_DBUS -I. -Wall -Wextra -ffunction-sections -fdata-sections \
    -Wl,--gc-sections "$work/session.c" media.c player.c queue.c local.c mix.c output.c runtime.c ring.c topology.c firefox.c \
    assets.S -o "$work/pear-session" $(pkg-config --cflags --libs dbus-1 libcurl jansson) -lm
dbus-run-session -- bash -eu <<'SESSION'
export HOME="$work"
"$work/pear-session" "$work/First.wav" "$work/Second.wav" &
pid=$!
trap 'kill "$pid" 2>/dev/null || true' EXIT
service=org.mpris.MediaPlayer2.pear_native
object=/org/mpris/MediaPlayer2
root=org.mpris.MediaPlayer2
player=$root.Player
db() { busctl --user --timeout=2 "$1" "$service" "$object" "${@:2}"; }
command_player() { db call "$player" "$@"; }
get() { db get-property "$player" "$1"; }
expect() {
    for i in {1..75}; do
        if get "$1" | grep -Fq "$2"; then return; fi
        sleep .03
    done
    echo "Unexpected property $1, expected $2" >&2
    get "$1" >&2
    exit 1
}
gdbus wait --session --timeout 3 "$service"
db introspect >/dev/null
expect PlaybackStatus Stopped
expect CanPlay true
db set-property "$player" Volume d .48
expect Volume 0.48
expect MinimumRate 0.5
expect MaximumRate 2
if db set-property "$player" Rate d 3 2>/dev/null; then exit 1; fi
command_player Play
expect PlaybackStatus Playing
expect Metadata First
expect Metadata Samples
expect CanSeek true
db set-property "$player" Rate d 1.25
expect Rate 1.25
db set-property "$player" Rate d 1
expect Rate 1
command_player Pause
expect PlaybackStatus Paused
command_player SetPosition ox /org/mpris/MediaPlayer2/track/99 10000000
if get Position | grep -Fq 10000000; then exit 1; fi
command_player SetPosition ox /org/mpris/MediaPlayer2/track/1 4000000
expect Position 4000000
command_player Seek x 2000000
expect Position 6000000
command_player PlayPause
expect PlaybackStatus Playing
command_player Next
expect Metadata Second
expect CanGoPrevious true
expect CanGoNext false
expect PlaybackStatus Playing
db set-property "$player" LoopStatus s Playlist
expect LoopStatus Playlist
expect CanGoNext true
db set-property "$player" LoopStatus s Track
expect LoopStatus Track
db set-property "$player" LoopStatus s None
expect CanGoNext false
db set-property "$player" Shuffle b true
expect Shuffle true
db set-property "$player" Shuffle b false
expect Shuffle false
command_player Previous
expect Metadata First
command_player Stop
expect PlaybackStatus Stopped
expect CanSeek false
db call "$root" Quit
wait "$pid"
trap - EXIT
echo 'Isolated MPRIS transport, volume, rate, queue, repeat, shuffle, metadata, seek and quit passed.'
SESSION
