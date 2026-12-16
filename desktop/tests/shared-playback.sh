#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Silent audio only. Check the system default and speaker alias share a running PCM.
set -euo pipefail
export LC_ALL=C
pcm=/proc/asound/card0/pcm0p/sub0
logs=$(mktemp -d)
echo "Audio logs $logs"
grep -qx closed "$pcm/status" || { echo 'Playback device busy'; exit 1; }
cleanup() {
    if [[ -n ${first:-} ]]; then kill "$first" 2>/dev/null || true; fi
    if [[ -n ${second:-} ]]; then kill "$second" 2>/dev/null || true; fi
}
trap cleanup EXIT
start=$SECONDS
timeout -k 2 10 aplay -v -D default -t raw -f S16_LE -r48000 -c2 -d 6 /dev/zero >"$logs/first" 2>&1 &
first=$!
sleep 1
timeout -k 2 6 aplay -v -D speaker -t raw -f S32_LE -r44100 -c1 -d 3 /dev/zero >"$logs/second" 2>&1 &
second=$!
sleep 1
cat "$pcm/hw_params"
grep -qx 'format: S16_LE' "$pcm/hw_params"
grep -q '^rate: 48000 ' "$pcm/hw_params"
grep -qx 'channels: 2' "$pcm/hw_params"
ptr=$(awk '/hw_ptr/{print $NF}' "$pcm/status")
sleep 1
kill -0 "$first" "$second"
awk -v p="$ptr" '/hw_ptr/ {advanced = p > 0 && $NF > p} END {exit !advanced}' "$pcm/status"
wait "$second"
unset second
kill -0 "$first"
wait "$first"
unset first
((SECONDS-start >= 5 && SECONDS-start <= 9))
for log in "$logs/first" "$logs/second"; do
    grep 'Direct Stream Mixing PCM' "$log"
    if grep -Eiq 'underrun|error|busy' "$log"; then exit 1; fi
done
# Check the desktop plugin while aplay already owns the shared speaker.
timeout -k 2 12 aplay -q -D default -t raw -f S16_LE -c2 -r48000 -d 8 /dev/zero &
first=$!
sleep 1
timeout -k 2 6 gst-launch-1.0 audiotestsrc wave=silence num-buffers=120 ! audioconvert ! audioresample ! alsasink device=default >"$logs/gstreamer" 2>&1
grep '^Got EOS from element' "$logs/gstreamer"
kill -0 "$first"
wait "$first"
unset first
grep -qx closed "$pcm/status"
echo 'Shared playback OK'
