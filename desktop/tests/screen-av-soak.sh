#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# On the test desktop, supply a five-second 1080p30 Annex B H.264 clip without B-frames.
# Uses silent PCM and a clocked fake sink. Does not measure speaker sound or visible frames.
set -euo pipefail
export LC_ALL=C
clip=${1:?provide test.h264}
loops=${2:-480}
[[ -f $clip && -s $clip && $loops =~ ^[1-9][0-9]*$ ]] || exit 2
status=/proc/asound/card0/pcm0p/sub0/status
grep -qx closed "$status" || { echo 'Playback device busy'; exit 1; }
logs=$(mktemp -d)
echo "Logs $logs"
seconds=$((loops * 5))
# shellcheck disable=SC2329 # Called by the EXIT trap.
cleanup() {
    if [[ -n ${audio:-} ]]; then kill "$audio" 2>/dev/null || true; fi
    if [[ -n ${video:-} ]]; then kill "$video" 2>/dev/null || true; fi
}
trap cleanup EXIT
wtype -k Shift_L
aplay -q -D default -t raw -f S16_LE -c 2 -r 48000 -d "$((seconds+5))" /dev/zero 2>"$logs/audio" &
audio=$!
# shellcheck disable=SC2016 # The inner shell receives the clip and loop count as arguments.
timeout -k 5 "$((seconds+20))" bash -o pipefail -c '
    for ((i=0;i<$2;i++)); do cat -- "$1" || exit 1; done |
        gst-launch-1.0 -v fdsrc ! h264parse ! v4l2h264dec ! fpsdisplaysink video-sink=fakesink text-overlay=false sync=true
' _ "$clip" "$loops" >"$logs/video" 2>&1 &
video=$!
start=$SECONDS
while ((SECONDS-start < seconds-2)); do
    sleep 5
    frames=$(awk '/last-message = rendered:/ {n=$0;sub(/.*rendered: /,"",n);sub(/,.*/,"",n)} END{print n+0}' "$logs/video")
    ptr=$(awk '/hw_ptr/ {print $NF}' "$status")
    echo "$((SECONDS-start)) $(cat /sys/class/drm/*DSI-1/dpms) ${ptr:-closed} $frames" | tee -a "$logs/samples"
done
rc=0
wait "$audio" || rc=$?
unset audio
wait "$video" || rc=$?
unset video
tail -5 "$logs/video"
cat "$logs/audio"
awk '$2=="On" {on++} $2=="Off" && on {off++}
    $3=="closed" || $3<=p || $4<=f {bad++} {p=$3;f=$4}
    END {print "On",on,"Off after wake",off,"stalls",bad+0; exit !(on && off && !bad)}' "$logs/samples" || rc=1
if ! grep -q 'Got EOS' "$logs/video"; then echo 'Missing video EOS'; rc=1; fi
if grep -Eq 'dropped: [1-9]' "$logs/video"; then echo 'Dropped frames'; rc=1; fi
if grep -qi underrun "$logs/audio"; then rc=1; fi
exit "$rc"
