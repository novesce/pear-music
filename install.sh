#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Build the native player and install it for the current user under ~/.local.
# Do not stop playback or fetch a browser.
set -euo pipefail
cd "$(dirname -- "$0")"
build=$(cd native && realpath -m -- "${BUILD:-build}")
case "${1:-}" in
  "") make -C native -j"$(nproc)" all workers ;;
  --no-build) ;;
  *) echo 'Usage: ./install.sh [--no-build]' >&2; exit 2 ;;
esac
for file in pear-native pear-cider-worker pear-studio-worker; do
    if [[ ! -x $build/$file ]]; then
        echo "Incomplete build. Rebuild before installing ($file is missing)." >&2
        exit 1
    fi
done

lib="$HOME/.local/lib/pear-music"
bin="$HOME/.local/bin"
data="${XDG_DATA_HOME:-$HOME/.local/share}"
app="$data/applications/pear-music.desktop"
icons="$data/icons/hicolor"
mkdir -p "$lib/releases" "$bin" "$data/applications" "$icons/scalable/apps" "$icons/256x256/apps"
chmod 755 "$icons" "$icons/scalable" "$icons/scalable/apps" "$icons/256x256" "$icons/256x256/apps" 2>/dev/null || true
release=$(mktemp -d "$lib/releases/$(date -u +%Y%m%dT%H%M%SZ)-XXXXXXXX")
install -m755 -t "$release" "$build"/pear-{native,cider-worker,studio-worker}
# The player looks for the Atmos decoder in current/ (see native/download.c).
./build-decoder.sh "$release"
chmod 700 "$release"
# Every process uses a real release directory. A switch of the current link
# cannot change a running process's dependencies or overwrite its executable.
link_release() {
    local tmp
    tmp=$(mktemp -d "$lib/.link-XXXXXXXX")
    ln -s -- "$1" "$tmp/next"
    mv -fT -- "$tmp/next" "$lib/$2"
    rmdir "$tmp"
}
if [[ -L "$lib/current" ]]; then
    link_release "$(readlink -- "$lib/current")" previous
fi
link_release "releases/${release##*/}" current

publish() {
    local tmp
    tmp=$(mktemp "$2.XXXXXXXX")
    install -m "$3" "$1" "$tmp"
    mv -fT -- "$tmp" "$2"
}
publish desktop/launcher "$bin/pear-music" 755
publish assets/pear-music.svg "$icons/scalable/apps/pear-music.svg" 644
publish assets/pear-music.png "$icons/256x256/apps/pear-music.png" 644
if command -v rsvg-convert >/dev/null; then
    for sz in 16 22 24 32 48 64 128 512; do
        mkdir -p "$icons/${sz}x${sz}/apps"
        tmp_ic=$(mktemp "$icons/${sz}x${sz}/apps/pear-music.png.XXXXXXXX")
        rsvg-convert -w "$sz" -h "$sz" assets/pear-music.svg -o "$tmp_ic"
        chmod 644 "$tmp_ic"
        mv -fT -- "$tmp_ic" "$icons/${sz}x${sz}/apps/pear-music.png"
    done
fi
touch "$icons"
if command -v gtk-update-icon-cache >/dev/null; then
    gtk-update-icon-cache -f -t "$icons" >/dev/null 2>&1 || true
fi
rm -f "${XDG_CACHE_HOME:-$HOME/.cache}/icon-cache.kcache" 2>/dev/null || true
# The graphical session may not have ~/.local/bin on PATH.
launcher="$bin/pear-music"
launcher=${launcher//%/%%}
launcher=${launcher//\\/\\\\}
launcher=${launcher//\"/\\\"}
icon_path="$icons/256x256/apps/pear-music.png"
tmp=$(mktemp "$app.XXXXXXXX")
while IFS= read -r line; do
    if [[ $line == Exec=* ]]; then printf 'Exec="%s" %%U\n' "$launcher"
    elif [[ $line == Icon=* ]]; then printf 'Icon=%s\n' "$icon_path"
    else printf '%s\n' "$line"
    fi
done < desktop/pear-music.desktop > "$tmp"
chmod 644 "$tmp"
mv -fT -- "$tmp" "$app"
if command -v update-desktop-database >/dev/null; then update-desktop-database "$data/applications"; fi
if command -v kbuildsycoca6 >/dev/null; then kbuildsycoca6 --noincremental >/dev/null 2>&1 || true; fi
echo "Installed Pear Music at $bin/pear-music"
