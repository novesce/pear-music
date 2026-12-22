#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Run on the ubuntu-latest runner after updating the apt indexes.
set -euo pipefail
# Ubuntu's hosted image can prefer amd64v3 even with :amd64 specified. Keep
# signed baseline indexes separate from both the host lists and dpkg status.
# Only the static inputs cross into the application. Nothing is installed.
if [[ ${1:-} == --baseline ]]; then
    [[ $# == 2 && $2 == /* && $2 != / ]]
    # shellcheck source=/dev/null
    . /etc/os-release
    [[ $ID == ubuntu && $VERSION_CODENAME =~ ^[a-z]+$ ]]
    mkdir -p "$2"
    cd "$2"
    mkdir -p lists/partial empty
    : >status
    export APT_CONFIG="$PWD/apt.conf"
    cat >"$APT_CONFIG" <<EOF
Dir::Etc::parts "$PWD/empty";
Dir::Etc::main "/dev/null";
Dir::Etc::sourcelist "$PWD/ubuntu.list";
Dir::Etc::sourceparts "$PWD/empty";
Dir::State::lists "$PWD/lists";
Dir::State::status "$PWD/status";
Dir::Cache::pkgcache "";
Dir::Cache::srcpkgcache "";
APT::Architecture "amd64";
APT::Architecture-Variants "";
Acquire::Languages "none";
Acquire::Retries "3";
EOF
    key=/usr/share/keyrings/ubuntu-archive-keyring.gpg
    test -s "$key"
    for pocket in "$VERSION_CODENAME" "$VERSION_CODENAME-updates" "$VERSION_CODENAME-security"; do
        mirror=archive.ubuntu.com
        if [[ $pocket == *-security ]]; then mirror=security.ubuntu.com; fi
        echo "deb [arch=amd64 signed-by=$key] https://$mirror/ubuntu $pocket main"
    done >ubuntu.list
    apt-get -o APT::Update::Error-Mode=any update
    gcc_major=$(gcc -dumpversion | cut -d. -f1)
    apt-get download libc6-dev:amd64 "libgcc-${gcc_major}-dev:amd64" \
        libjpeg-turbo8-dev:amd64 libjpeg-turbo8:amd64
    for deb in ./*.deb; do
        [[ $deb == *_amd64.deb && $(dpkg-deb -f "$deb" Architecture) == amd64 ]]
        dpkg-deb -x "$deb" .
    done
    # GCC's -B selects these startup objects instead of host CPU variants.
    # Only expose these link inputs, not another sysroot or compiler.
    crt="$PWD/crt"
    lib="$PWD/usr/lib/x86_64-linux-gnu"
    mkdir "$crt"
    cp "$lib"/{crt1.o,Scrt1.o,crti.o,crtn.o,libc_nonshared.a} "$crt/"
    cp "usr/lib/gcc/x86_64-linux-gnu/$gcc_major"/{crtbegin*.o,crtend*.o,libgcc.a,libgcc_eh.a} "$crt/"
    # glibc's linker script uses an absolute path for its static helper.
    sed "s|/usr/lib/x86_64-linux-gnu/libc_nonshared.a|$crt/libc_nonshared.a|" \
        "$lib/libc.so" >"$crt/libc.so"
    exit 0
fi
[[ $# == 0 ]]
sudo apt-get install -y --no-install-recommends \
    binutils build-essential ca-certificates cmake curl desktop-file-utils ninja-build pkg-config python3 ubuntu-keyring \
    libcurl4-openssl-dev libdbus-1-dev libdrm-dev libfontconfig-dev libfreetype-dev libfribidi-dev libharfbuzz-dev libjansson-dev libjpeg-turbo8-dev \
    libpng-dev libpulse-dev libssl-dev libvulkan-dev libwayland-dev libwayland-bin libx11-dev libxkbcommon-dev \
    linux-libc-dev wayland-protocols zlib1g-dev
