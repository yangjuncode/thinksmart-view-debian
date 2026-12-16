#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Transient: reboot ends this run. The log stays available for review.
set -euo pipefail
umask 077
cd "$(dirname "$0")"
log=samples.jsonl
for ((i=0; i<1152; i++)); do
    python3 observe-shell.py >> "$log"
    python3 observe-shell.py "$log" >summary.tmp
    mv summary.tmp summary.json
    if grep -q '"week_observed": true' summary.json; then exit 0; fi
    sleep 600
done
exit 1
