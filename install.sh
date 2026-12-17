#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Per-user installation. Do not stop playback or fetch a browser.
set -euo pipefail
cd "$(dirname -- "$0")"
case "${1:-}" in
  "") ./build.sh ;;
  --no-build) ;;
  *) echo 'Usage: ./install.sh [--no-build]' >&2; exit 2 ;;
esac
if [[ ! -x build/managed/pear-music ]]; then
    echo 'Missing managed build. Run ./build.sh first.' >&2
    exit 1
fi
for file in pear-atmos MIT-KEMAR-data.txt THIRD-PARTY-NOTICES.txt pear-music.dll pear-music.deps.json pear-music.runtimeconfig.json Avalonia.Base.dll; do
    if [[ ! -s build/managed/$file ]]; then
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
release=$(mktemp -d "$lib/releases/$(date -u +%Y%m%dT%H%M%SZ)-XXXXXXXX")
cp -R -- build/managed/. "$release/"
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
touch "$icons"
# The graphical session may not have ~/.local/bin on PATH.
launcher="$bin/pear-music"
launcher=${launcher//%/%%}
launcher=${launcher//\\/\\\\}
launcher=${launcher//\"/\\\"}
tmp=$(mktemp "$app.XXXXXXXX")
while IFS= read -r line; do
    if [[ $line == Exec=* ]]; then printf 'Exec="%s"\n' "$launcher"
    else printf '%s\n' "$line"
    fi
done < desktop/pear-music.desktop > "$tmp"
chmod 644 "$tmp"
mv -fT -- "$tmp" "$app"
if command -v update-desktop-database >/dev/null; then update-desktop-database "$data/applications"; fi
echo "Installed Pear Music at $bin/pear-music"
