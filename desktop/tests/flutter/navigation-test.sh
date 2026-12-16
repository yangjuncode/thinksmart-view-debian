#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run from an unpacked probe bundle on the live mobile desktop.
set -euo pipefail
export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
export WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-wayland-0} GDK_BACKEND=wayland
export DBUS_SESSION_BUS_ADDRESS=${DBUS_SESSION_BUS_ADDRESS:-unix:path=$XDG_RUNTIME_DIR/bus}
entry=${XDG_DATA_HOME:-$HOME/.local/share}/applications/org.thinksmart.FlutterProbe.desktop
mkdir -p "$(dirname "$entry")"
[[ -x ./probe && ! -e $entry && ! -L $entry ]] || exit 1
python3 flutter-navigation.py ./probe
# Create a hidden launcher for the opt-in case. Never overwrite an existing entry.
(set -C; cat >"$entry" <<DESKTOP
[Desktop Entry]
Type=Application
Name=Flutter navigation probe
Exec="$PWD/probe"
NoDisplay=true
X-ThinkSmart-Navigation=true
DESKTOP
)
trap 'rm -f -- "$entry"' EXIT
python3 flutter-navigation.py ./probe --navigation
