#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Each input must contain a single H.264 track with the specified number of frames.
set -euo pipefail
export LC_ALL=C GST_DEBUG_NO_COLOR=1 GST_DEBUG=v4l2videodec:6
frames=${1:?expected number of frames}
shift
[[ $frames =~ ^[1-9][0-9]*$ && $# -gt 0 ]] || exit 2
work=$(mktemp -d)
echo "Logs $work"
failed=0
for clip in "$@"; do
    [[ -s $clip ]]
    for sync in false true; do
        log=$(mktemp "$work/clip.XXXXXX")
        rc=0
        timeout -k 2 "${TIMEOUT:-12}" gst-launch-1.0 filesrc location="$clip" ! qtdemux ! h264parse ! \
            v4l2h264dec ! fakesink sync="$sync" >"$log" 2>&1 || rc=$?
        got=$(grep -c 'Got buffer for frame number' "$log" || true)
        eos=no
        if grep -q '^Got EOS from element' "$log"; then eos=yes; fi
        printf '%s sync=%s frames=%d eos=%s rc=%d log=%s\n' "$clip" "$sync" "$got" "$eos" "$rc" "$log"
        if [[ $got != "$frames" || $eos != yes || $rc != 0 ]]; then failed=1; fi
    done
done
exit "$failed"
