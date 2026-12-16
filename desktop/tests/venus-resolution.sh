#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Decode three concatenated 30-frame Annex B segments. See driver/venus/README.md.
set -euo pipefail
export LC_ALL=C GST_DEBUG_NO_COLOR=1
clip=${1:?provide drc.h264}
[[ -s $clip ]]
work=$(mktemp -d)
echo "Logs $work"
gst-inspect-1.0 v4l2h264dec >"$work/plugin"
grep 'Filename' "$work/plugin"
for sync in false true; do
    log=$work/$sync.log
    timeout -k 3 15 gst-launch-1.0 -v filesrc location="$clip" ! h264parse ! v4l2h264dec ! \
        fakesink silent=false sync="$sync" >"$log" 2>&1
    awk '
        /GstFakeSink:fakesink0.GstPad:sink: caps =/ {
            if (part && n != 30) bad=1
            part++; n=0
            if (part == 2) {
                if (!index($0,"width=(int)1280, height=(int)720,")) bad=1
            } else if (!index($0,"width=(int)640, height=(int)368,") &&
                       !index($0,"width=(int)640, height=(int)360,")) bad=1
        }
        /GstFakeSink:fakesink0: last-message = chain/ {if (!part) bad=1; n++; total++}
        /^Got EOS from element/ {eos++}
        END {
            print FILENAME, "segments", part, "frames", total, "EOS", eos
            exit (bad || part != 3 || n != 30 || total != 90 || eos != 1)
        }' "$log"
done
