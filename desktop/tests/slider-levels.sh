#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Only on an idle CD-18781Y. Changes physical backlight and speaker gain briefly.
set -euo pipefail
export XDG_RUNTIME_DIR=/run/user/0 WAYLAND_DISPLAY=wayland-0 GTK_A11Y=none
amp='Speaker Amp Master'
raw() { amixer -c0 sget "$amp" | awk '/Front (Left|Right): Playback/ {print $4}' | paste -sd,; }
idle() {
    for f in /proc/asound/card*/pcm*p/sub*/status; do
        grep -qx closed "$f" || return 1
    done
}
idle
initial=$(thinksmart-screen --get brightness_percent)
channels=$(raw)
[[ $channels =~ ^[0-9]+,[0-9]+$ ]]
backlight=(/sys/class/backlight/*)
max=$(cat "${backlight[0]}/max_brightness")
restore() {
    amixer -q -c0 sset "$amp" "$channels"
    thinksmart-screen --set brightness_percent "$initial"
}
trap restore EXIT
for value in {10..100..10}; do
    shown=$(timeout 4 "$1" brightness "$value")
    test "$shown" = "$value"
    expected=$((max * value / 100))
    for _ in {1..20}; do
        actual=$(cat "${backlight[0]}/actual_brightness")
        [[ $actual == "$expected" ]] && break
        sleep .1
    done
    echo "brightness $shown% actual $actual expected $expected"
    test "$actual" = "$expected"
done
shown=$(timeout 4 "$1" brightness 37 flush)
actual=$(cat "${backlight[0]}/actual_brightness")
echo "brightness flush $shown% actual $actual"
test "$shown" = 37
test "$actual" = "$((max * 37 / 100))"
for value in 0 50 100; do
    idle
    shown=$(timeout 4 "$1" volume "$value")
    levels=$(raw)
    reported=$(amixer -c0 sget "$amp" | awk -F'[][]' '/Front Left: Playback/ {print $2}')
    restore
    echo "gain requested $value% returned $shown% raw $levels"
    [[ $levels == "${levels%,*},${levels%,*}" ]]
    level=${levels%,*}
    test "$reported" = "$shown%"
    (( level == 85*value/100 && shown >= value-1 && shown <= value+1 ))
done
idle
shown=$(timeout 4 "$1" volume 37 flush)
levels=$(raw)
echo "gain flush returned $shown% raw $levels"
restore
[[ $levels == "31,31" ]]
(( shown >= 36 && shown <= 37 ))
restore
sleep .5
test "$(raw)" = "$channels"
test "$(cat "${backlight[0]}/actual_brightness")" = "$((max * initial / 100))"
trap - EXIT
echo "Restored $initial% $channels"
