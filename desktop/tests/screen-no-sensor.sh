#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run on an idle 81 with systemd. Only the screen daemon loses IIO access.
set -euo pipefail
export XDG_RUNTIME_DIR=/run/user/0 WAYLAND_DISPLAY=wayland-0
unit=thinksmart-screen.service
panel=(/sys/class/drm/card*-DSI-1/dpms)
[[ $(thinksmart-screen --get idle_timeout_ms) == 120000 ]]
[[ $(thinksmart-screen --get proximity_enabled) == 1 ]]
systemctl is-active --quiet "$unit"
command -v wtype >/dev/null
sensor=$(grep -l '^vcnl4000$' /sys/bus/iio/devices/iio:device*/name)
[[ -r $sensor ]]
path=/run/systemd/system/$unit.d
mkdir -p "$path"
dropin=$(mktemp --suffix=.conf "$path/test-no-sensor-XXXXXX")
restore() {
    rm -f "$dropin"
    systemctl daemon-reload
    systemctl restart "$unit"
}
trap restore EXIT
trap 'exit 1' INT TERM HUP
printf '[Service]\nInaccessiblePaths=/sys/bus/iio/devices\n' >"$dropin"
systemctl daemon-reload
systemctl restart "$unit"
sleep 2
pid=$(systemctl show -p MainPID --value "$unit")
[[ $pid -gt 0 && ! -e /proc/$pid/root$sensor && -r $sensor ]]
journalctl -b -u "$unit" "_PID=$pid" -o cat | grep 'proximity sensor not found'
wtype -k Shift_L
start=$SECONDS
sleep 2
[[ $(cat "${panel[0]}") == On ]]
while [[ $(cat "${panel[0]}") == On && $((SECONDS-start)) -lt 130 ]]; do sleep 1; done
elapsed=$((SECONDS-start))
echo "After $elapsed s, DPMS $(cat "${panel[0]}")"
[[ $(cat "${panel[0]}") == Off && $(systemctl show -p MainPID --value "$unit") == "$pid" ]]
((elapsed >= 118 && elapsed <= 125))
restore
trap - EXIT
sleep 2
pid=$(systemctl show -p MainPID --value "$unit")
[[ $pid -gt 0 && -r /proc/$pid/root$sensor ]]
systemctl is-active "$unit"
