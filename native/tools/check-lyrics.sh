#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Usage: tools/check-lyrics.sh /path/to/spicy-lyrics [line.ttml [duration_ms]]
set -euo pipefail
repo=$(realpath "${1:?provide the Spicy Lyrics checkout}")
file=${2:+$(realpath "$2")}
cd "$(dirname "$0")/.."
build=${BUILD:-build}
out=$(mktemp -d "$build/lyrics-check.XXXXXXXX")
trap 'rm -f "$out"/*; rmdir "$out"' EXIT
if [[ -z $file ]]; then
    file=$(realpath "$out/fixture.ttml")
    cat > "$file" <<'XML'
<tt xmlns="http://www.w3.org/ns/ttml" xmlns:itunes="http://music.apple.com/lyric-ttml-internal" itunes:timing="Line">
<body><div>
<p begin="0.940" end="3.600">One short line</p>
<p begin="3.600" end="6.200">One longer line (with parentheses)</p>
<p begin="6.200" end="9.180">Another line</p>
<p begin="9.180" end="21.950">A long held phrase</p>
<p begin="21.950" end="23.650">Next</p>
<p begin="24.100" end="26.460">Last one</p>
</div></body></tt>
XML
fi
# Independent XML reader. Only numeric timings go to the reference.
PYTHONDONTWRITEBYTECODE=1 python3 - "$file" "${3:-0}" > "$out/times" <<'PY'
import json, sys, xml.etree.ElementTree as ET
def seconds(value):
    total = 0
    for part in value.removesuffix('s').split(':'):
        total = total * 60 + float(part)
    return total
root = ET.parse(sys.argv[1])
lines = []
for p in root.findall('.//{*}body//{*}p'):
    start, end = map(seconds, [p.attrib['begin'], p.attrib['end']])
    if len(p) or not (0 <= start < end) or (lines and start < lines[-1]['EndTime']):
        sys.exit("This comparison needs ordered non-overlapping line TTML without word spans")
    lines.append(dict(StartTime=start, EndTime=end))
if not 1 <= len(lines) <= 512:
    sys.exit("Expected 1 to 512 lines")
duration = int(sys.argv[2]) or round(lines[-1]['EndTime'] * 1000) + 1000
if not round(lines[-1]['EndTime'] * 1000) <= duration <= 900000:
    sys.exit("Provide a duration in ms covering the last line, up to 15 minutes")
import os
trace = []
if os.getenv("PEAR_LYRICS_MPV") == "1":
    from tools.lyrics_clock import capture
    trace = capture(duration)
    print(f"Captured {len(trace)} mpv positions with pause, resume and two seeks", file=sys.stderr)
print(json.dumps(dict(lines=lines, duration=duration, trace=trace)))
PY
cc -O3 -std=c11 -I. -c spicy_lyrics.c -o "$out/clock.o"
nvcc -O3 -arch=native -I. tools/lyrics_compare.cu "$out/clock.o" -o "$out/compare"
for style in spring bloom; do
    export PEAR_SNAPSHOT_LYRIC_TIMES="$style" PEAR_SNAPSHOT_LYRIC_FILE="$file" PEAR_SNAPSHOT_LYRICS=1
    unset PEAR_SNAPSHOT_IMMERSIVE
    "$build/pear-native" --snapshot --offline --legacy > "$out/layout"
    PEAR_SNAPSHOT_IMMERSIVE=1 "$build/pear-native" --snapshot --offline --legacy --scale 2 > "$out/wide"
    cmp "$out/layout" "$out/wide"
    node tools/lyrics_reference.mjs "$repo" "$style" < "$out/times" | "$out/compare" "$out/layout" "$style"
done
