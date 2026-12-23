#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Usage: tools/check-lyrics-motion.sh /path/to/spicy-lyrics [word.ttml ...]
set -euo pipefail
repo=$(realpath "$1")
shift
files=()
for file in "$@"; do files+=("$(realpath "$file")"); done
cd "$(dirname "$0")/.."
build=${BUILD:-build}
out=$(mktemp -d "$build/lyrics-motion.XXXXXXXX")
trap 'rm -f "$out"/*; rmdir "$out"' EXIT
cp "$build/pear-native" "$out/pear"
cc=(cc -std=c11 -O3 -Wall -Wextra -I.)
if [[ ${PEAR_CPU_ONLY:-0} == 1 ]]; then
    "${cc[@]}" tools/lyrics_harness.c spicy_lyrics.c -lm -o "$out/test"
else
    "${cc[@]}" -DPEAR_CUDA -c tools/lyrics_harness.c -o "$out/test.o"
    "${cc[@]}" -c spicy_lyrics.c -o "$out/math.o"
    nvcc -O3 -arch=native tools/lyrics_errors.cu "$out/test.o" "$out/math.o" -o "$out/test"
fi
node tools/lyrics_options.mjs "$repo"
ref=(node --disable-warning=ExperimentalWarning tools/lyrics_oracle.mjs "$repo")
"${ref[@]}" motion | "$out/test" motion
export PEAR_SNAPSHOT_LYRIC_WORDS=1 PEAR_SNAPSHOT_LYRICS=1
unset PEAR_SNAPSHOT_IMMERSIVE PEAR_SNAPSHOT_JOIN PEAR_SNAPSHOT_PACE PEAR_SNAPSHOT_MINIMAL
export PEAR_SNAPSHOT_LYRIC_FILE="$(realpath tests/lyrics/pass-it-on-static.ttml)"
PEAR_SNAPSHOT_LYRIC_TIMES=spring "$out/pear" --snapshot --offline --legacy > "$out/static"
"${ref[@]}" static "$PEAR_SNAPSHOT_LYRIC_FILE" | "$out/test" static "$out/static"
for file in "$(realpath tests/lyrics/pass-it-on.ttml)" "${files[@]}"; do
    export PEAR_SNAPSHOT_LYRIC_FILE="$file"
    for style in spring bloom; do
        export PEAR_SNAPSHOT_LYRIC_TIMES="$style"
        for join in off full steady held; do
            export PEAR_SNAPSHOT_JOIN="$join"
            for pace in 0 1; do
                unset PEAR_SNAPSHOT_PACE
                if ((pace)); then export PEAR_SNAPSHOT_PACE=1; fi
                for minimal in 0 1; do
                    unset PEAR_SNAPSHOT_MINIMAL
                    if ((minimal)); then export PEAR_SNAPSHOT_MINIMAL=1; fi
                    echo "$style join=$join pace=$pace fade=$minimal"
                    "$out/pear" --snapshot --offline --legacy > "$out/narrow"
                    PEAR_SNAPSHOT_IMMERSIVE=1 "$out/pear" --snapshot --offline --legacy --scale 2 > "$out/wide"
                    cmp "$out/narrow" "$out/wide"
                    "${ref[@]}" layout "$file" "$style" "$join" "$pace" "$minimal" | "$out/test" layout "$out/narrow"
                    if [[ $join == off && $pace == 0 && $minimal == 0 ]]; then
                        "${ref[@]}" voices "$file" "$style" | "$out/test" voices "$out/narrow"
                    fi
                done
            done
        done
    done
done
