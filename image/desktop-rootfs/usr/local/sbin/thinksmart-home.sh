#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
export XDG_RUNTIME_DIR=/run/user/0 WAYLAND_DISPLAY=wayland-0 GTK_A11Y=none
export DBUS_SESSION_BUS_ADDRESS=unix:path=$XDG_RUNTIME_DIR/bus
if [ -x /usr/local/bin/thinksmart-shell ]; then
    if systemctl --user start thinksmart-shell.service && /usr/local/bin/thinksmart-shell show-apps; then
        exit 0
    fi
    exec foot
fi
command -v rofi >/dev/null 2>&1 || exec foot
exec rofi -show drun -theme /root/.config/rofi/theme.rasi -me-select-entry '' -me-accept-entry MousePrimary
