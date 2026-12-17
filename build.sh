#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail
cd "$(dirname -- "$0")"
export DOTNET_CLI_TELEMETRY_OPTOUT=1
if ! command -v dotnet >/dev/null; then export PATH="$HOME/.dotnet:$PATH"; fi

# The optional media checks must never register on the user's desktop bus.
checks=(dotnet run --project tests/Tests.csproj --configuration Release)
if [[ ${PEAR_TEST_MEDIA:-0} == 1 ]]; then
    dbus-run-session -- "${checks[@]}"
else
    "${checks[@]}"
fi

dotnet publish PearMusic.csproj --configuration Release --runtime linux-x64 \
    --no-self-contained --output build/managed

./build-decoder.sh build/managed
