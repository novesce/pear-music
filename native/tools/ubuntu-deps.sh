#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Run on the ubuntu-latest runner after updating the apt indexes.
set -euo pipefail
sudo apt-get install -y --no-install-recommends \
    build-essential ca-certificates cmake curl desktop-file-utils ninja-build pkg-config python3 \
    libcurl4-openssl-dev libdbus-1-dev libdrm-dev libfreetype-dev libjansson-dev libjpeg-turbo8-dev \
    libpng-dev libpulse-dev libssl-dev libvulkan-dev libwayland-dev libwayland-bin libxkbcommon-dev \
    linux-libc-dev wayland-protocols zlib1g-dev
