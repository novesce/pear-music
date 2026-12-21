#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Stage the C player alongside the desktop client and its local Atmos decoder.
set -euo pipefail
umask 022
root=$(realpath -m -- "${1:?Pass a package staging directory}")
[[ "$root" != / && $# == 1 ]] || exit 2
cd "$(dirname -- "$0")/.."
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT

# -march applies to our sources, but the runner's precompiled startup
# objects and JPEG archive may themselves require x86-64-v3.
base="$scratch/baseline"
tools/ubuntu-deps.sh --baseline "$base"
compiler=(gcc "-B$base/crt/")
[[ $("${compiler[@]}" -print-file-name=Scrt1.o) == "$base/crt/Scrt1.o" ]]
check_isa() {
    local notes
    notes=$(LC_ALL=C readelf --notes "$1")
    if grep -E 'x86 ISA needed:.*x86-64-v[234]' <<<"$notes"; then
        echo "Unexpected CPU requirement in $1" >&2
        exit 1
    fi
}
check_isa "$base/crt/Scrt1.o"

# Use matching Khronos sources from Vulkan SDK 1.4.363.0. Distribution
# assemblers may predate SPV_EXT_descriptor_heap. Build the two host tools
# from verified source and embed only the validated Pear shaders.
fetch() {
    local repo=$1 revision=$2 digest=$3
    local archive="$scratch/$repo.tar.gz"
    curl --proto '=https' -fsSL --retry 3 --connect-timeout 20 --max-time 120 \
        "https://codeload.github.com/KhronosGroup/$repo/tar.gz/$revision" -o "$archive"
    printf '%s  %s\n' "$digest" "$archive" | sha256sum --check --strict
    mkdir "$scratch/$repo"
    tar -xzf "$archive" --strip-components=1 --no-same-owner -C "$scratch/$repo"
}
fetch Vulkan-Headers 6802bb4733b63ed5efd3adb308a6c885ef180ea1 \
    9044fbb356160e43201dc2094acb44c8a906722a63a35f48fc0f051579db9bb6
fetch SPIRV-Headers 496543121ce6419f23d6fa5d7194ba66c36212d2 \
    a9bb9c48713245eacf97cc539b6f1d45405a92d8813f8b82e635f0a085ee9898
fetch SPIRV-Tools ef96ed763b43b59b33b31b362f09a02b729fa1c9 \
    82c62146083fd558735a3171cf97cfc47903ca7d368482e87f94bd44883c0f00
cmake -G Ninja -S "$scratch/SPIRV-Tools" -B "$scratch/compiler" \
    -DSPIRV_SKIP_TESTS=ON -DSPIRV_WERROR=OFF "-DSPIRV-Headers_SOURCE_DIR=$scratch/SPIRV-Headers" \
    -DCMAKE_BUILD_TYPE=Release '-DCMAKE_CXX_FLAGS_RELEASE=-O1 -DNDEBUG'
cmake --build "$scratch/compiler" --parallel 4 --target spirv-as spirv-val
export PATH="$scratch/compiler/tools:$PATH"
export C_INCLUDE_PATH="$scratch/Vulkan-Headers/include${C_INCLUDE_PATH:+:$C_INCLUDE_PATH}"

pkg-config --exists wayland-client vulkan libpng freetype2 libjpeg libcurl jansson xkbcommon \
    openssl zlib dbus-1 libpulse wayland-protocols
protocols=$(pkg-config --variable=supported_protocols libcurl)
[[ " $protocols " == *" WS "* && " $protocols " == *" HTTPS "* ]] || {
    echo "Native playback needs libcurl with HTTPS and WebSockets." >&2
    exit 1
}
jpeg="$base/usr/lib/x86_64-linux-gnu/libjpeg.a"
notice="$base/usr/share/doc/libjpeg-turbo8/copyright"
test -s "$jpeg"
test -s "$notice"
build="$scratch/native"
make -j4 BUILD="$build" CC="${compiler[*]}" ARCH=x86-64 TUNE=generic DBUS=1 JPEG_LIBS="$jpeg" \
    all "$build/pear-cider-worker" "$build/pear-studio-worker" \
    "$build/keys-test" "$build/smart-test" "$build/style_import-test" \
    "$build/scroll-test" "$build/frame_clock-test"
# These checks require no graphical session, kernel ring privileges or account.
"$build/keys-test"
"$build/smart-test"
"$build/style_import-test"
"$build/scroll-test"
"$build/frame_clock-test"
desktop-file-validate ../desktop/pear-music.desktop
app="$root/usr/lib/pear-music"
for exe in pear-native pear-cider-worker pear-studio-worker; do
    install -Dm755 -s "$build/$exe" "$app/$exe"
    check_isa "$app/$exe"
    /lib64/ld-linux-x86-64.so.2 --list "$app/$exe"
done
"$app/pear-native" --help 2>&1 | grep '^Usage: pear-native '
install -Dm644 "$notice" "$root/usr/share/doc/pear-music/libjpeg-copyright"
install -Dm644 ../desktop/pear-music.desktop "$root/usr/share/applications/pear-music.desktop"
install -Dm644 ../assets/pear-music.svg "$root/usr/share/icons/hicolor/scalable/apps/pear-music.svg"
install -Dm644 ../assets/pear-music.png "$root/usr/share/icons/hicolor/256x256/apps/pear-music.png"
if command -v rsvg-convert >/dev/null 2>&1; then
    for sz in 16 22 24 32 48 64 128 512; do
        mkdir -p "$root/usr/share/icons/hicolor/${sz}x${sz}/apps"
        rsvg-convert -w "$sz" -h "$sz" ../assets/pear-music.svg -o "$root/usr/share/icons/hicolor/${sz}x${sz}/apps/pear-music.png"
        chmod 644 "$root/usr/share/icons/hicolor/${sz}x${sz}/apps/pear-music.png"
    done
fi
mkdir -p "$root/usr/bin"
# pear-music is the only client. pear-native stays for existing launchers.
ln -s ../lib/pear-music/pear-native "$root/usr/bin/pear-music"
ln -s ../lib/pear-music/pear-native "$root/usr/bin/pear-native"
