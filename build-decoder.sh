#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail
out=$(realpath -m "${1:?Pass the application output directory}")
cd "$(dirname -- "$0")"
digest=$(sha256sum decoder/Cargo.lock)
if ! grep -Fxq "Cargo.lock SHA-256  ${digest%% *}" decoder/THIRD-PARTY-NOTICES.txt; then
    echo "Review the decoder dependency notices. See decoder/README.md." >&2
    exit 1
fi
cargo build --release --locked --manifest-path decoder/Cargo.toml --target-dir decoder/target
install -Dm755 decoder/target/release/pear-atmos "$out/pear-atmos"
install -Dm644 decoder/assets/MIT-KEMAR-data.txt "$out/MIT-KEMAR-data.txt"
install -Dm644 decoder/THIRD-PARTY-NOTICES.txt "$out/THIRD-PARTY-NOTICES.txt"
