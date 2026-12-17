#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Run an isolated synthetic plugin test. Never inherit the user's session."""
import os
import subprocess
import sys
import tempfile

if len(sys.argv) < 2:
    raise SystemExit("Expected a test program to run under virtual KWin")
with tempfile.TemporaryDirectory(prefix="pear-cider-display-") as root:
    env = dict(HOME=root, XDG_RUNTIME_DIR=root, XDG_CONFIG_HOME=root + "/config",
               XDG_CACHE_HOME=root + "/cache", XDG_DATA_HOME=root + "/data",
               LIBGL_ALWAYS_SOFTWARE="1", KWIN_COMPOSE="Q", PATH="/usr/bin")
    subprocess.run(["dbus-run-session", "--", "bash", "-ec", """
kwin_wayland --virtual --no-lockscreen --socket pear-test >"$HOME/log" 2>&1 &
pid=$!
trap 'kill "$pid" 2>/dev/null || true; wait "$pid" || true' EXIT
for i in {1..70}; do test ! -S "$HOME/pear-test" || break; sleep .1; done
if ! test -S "$HOME/pear-test"; then head -10 "$HOME/log"; exit 1; fi
WAYLAND_DISPLAY=pear-test timeout -k 3 45 "$@"
""", "virtual", *sys.argv[1:]], env=env, check=True)
