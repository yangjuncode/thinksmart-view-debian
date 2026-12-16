#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run as the desktop user on an idle test unit in upright auto mode.
set -euo pipefail
export XDG_RUNTIME_DIR=/run/user/0 WAYLAND_DISPLAY=wayland-0
export DBUS_SESSION_BUS_ADDRESS=unix:path=$XDG_RUNTIME_DIR/bus
panel=(/sys/class/drm/card*-DSI-1/dpms)
transform() { wlr-randr | awk '/^DSI-1 /{d=1} d && /Transform:/{print $2;exit}'; }
confirm() {
    local power=$1 angle=$2
    echo "$SECONDS s $(cat "${panel[0]}") $(transform) $(cat /sys/bus/iio/devices/*/in_proximity_raw)"
    [[ $(cat "${panel[0]}") == "$power" && $(transform) == "$angle" ]]
}
[[ $(cat /etc/thinksmart/rotation.conf) == mode=auto ]]
[[ $(thinksmart-screen --get idle_timeout_ms) == 120000 ]]
[[ $(thinksmart-screen --get proximity_enabled) == 1 ]]
enter=$(thinksmart-screen --get proximity_enter_raw)
leave=$(thinksmart-screen --get proximity_exit_raw)
command -v busctl wtype >/dev/null
confirm Off normal
restore() {
    thinksmart-screen --set proximity_enter_raw "$enter" --set proximity_exit_raw "$leave"
    wlr-randr --output DSI-1 --transform normal
}
trap restore EXIT
trap 'exit 1' INT TERM HUP
wlr-randr --output DSI-1 --transform 90
sleep 2
confirm Off 90
# A real sensor at rest should read several counts. Simulate proximity at that level.
thinksmart-screen --set proximity_exit_raw 1 --set proximity_enter_raw 2
sleep 2
confirm On 90
for _ in {1..25}; do sleep 5; confirm On 90; done
thinksmart-screen --set proximity_enter_raw "$enter" --set proximity_exit_raw "$leave"
start=$SECONDS
while [[ $(cat "${panel[0]}") == On && $((SECONDS-start)) -lt 130 ]]; do sleep 1; done
elapsed=$((SECONDS-start))
confirm Off 90
printf 'Departure to power off %d seconds\n' "$elapsed"
((elapsed >= 118 && elapsed <= 125))
busctl --user call org.freedesktop.Notifications /org/freedesktop/Notifications org.freedesktop.Notifications Notify "susssasa{sv}i" test 0 "" "Display test" "" 0 0 1000
sleep 3
confirm Off 90
wtype -k Shift_L
sleep 2
confirm On 90
restore
trap - EXIT
sleep 2
confirm On normal
