#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run as root on an idle test unit. Requires DSI-1 in landscape and temporarily closes Settings.
set -euo pipefail

export XDG_RUNTIME_DIR=/run/user/0
export WAYLAND_DISPLAY=wayland-0
export DBUS_SESSION_BUS_ADDRESS=unix:path=$XDG_RUNTIME_DIR/bus
export XDG_CURRENT_DESKTOP=labwc:wlroots
export XDG_SESSION_TYPE=wayland
export GTK_A11Y=none

bin=${TS_SETTINGS:-/usr/local/bin/thinksmart-settings}
[[ -x $bin ]] || { echo "missing executable: $bin" >&2; exit 1; }
transform=$(wlr-randr | awk '/^DSI-1 /{output=1} output && /Transform:/{print $2; exit}')
mode=$(wlr-randr | awk '/^DSI-1 /{output=1} output && /preferred, current/{print $1; exit}')
[[ $transform == 90 || $transform == 270 ]] || { echo "DSI-1 must be landscape, got transform $transform" >&2; exit 1; }
[[ $mode =~ ^([0-9]+)x([0-9]+)$ ]] || { echo "cannot parse DSI-1 mode: $mode" >&2; exit 1; }
expected="${BASH_REMATCH[2]}x${BASH_REMATCH[1]}"

for pid in $(pgrep -x thinksmart-sett 2>/dev/null || true); do
    kill "$pid" 2>/dev/null || true
done
for _ in {1..30}; do
    pgrep -x thinksmart-sett >/dev/null 2>&1 || break
    sleep .1
done
if pgrep -x thinksmart-sett >/dev/null 2>&1; then
    echo "existing Settings process did not exit" >&2
    exit 1
fi

log=$(mktemp)
trap 'rm -f "$log"' EXIT
WAYLAND_DEBUG=1 "$bin" >"$log" 2>&1 &
pid=$!
sleep 2
kill "$pid" 2>/dev/null || true
wait "$pid" 2>/dev/null || true

last=$(sed -nE 's/.*xdg_toplevel#[0-9]+\.configure\(([0-9]+), ([0-9]+), .*/\1x\2/p' "$log" | awk '$0 != "0x0" { value=$0 } END { print value }')
echo "last configure: $last (expected $expected)"
[[ $last == "$expected" ]]
echo 'Settings remains maximized across the landscape output'
