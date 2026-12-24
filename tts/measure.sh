#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
umask 077
bin=${1:?usage: measure.sh BIN_DIRECTORY ASSET_DIRECTORY THREADS RUNS}
assets=${2:?missing asset directory}
threads=${3:?missing thread count}
runs=${4:?missing run count}
result=$(mktemp -d "${TMPDIR:-/tmp}/tts-measure.XXXXXXXX")
printf 'results=%s\n' "$result"
export LD_LIBRARY_PATH="$bin"
awk '/^pswp(in|out) /' /proc/vmstat > "$result/swap.before"
"$bin/thinksmart-tts-smoke" "$assets" "$assets/data" "$assets" "$threads" "$runs" > "$result/audio.f32le" 2> "$result/timing" &
pid=$!
while kill -0 "$pid" 2>/dev/null; do
    pss=$(awk '$1 == "Pss:" {print $2}' "/proc/$pid/smaps_rollup" 2>/dev/null) || break
    [[ -n $pss ]] || break
    read -r uptime _ < /proc/uptime
    read -r freq < /sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq
    temp=$(awk 'NR == 1 || $1 > max {max=$1} END {print max}' /sys/class/thermal/thermal_zone[0-7]/temp)
    printf '%s %s %s %s\n' "$uptime" "$pss" "$freq" "$temp" >> "$result/samples"
    sleep 0.2
done
status=0
wait "$pid" || status=$?
awk '/^pswp(in|out) /' /proc/vmstat > "$result/swap.after"
awk 'NR==FNR {before[$1]=$2; next} {print $1, $2-before[$1]}' "$result/swap.before" "$result/swap.after"
cat "$result/timing"
if [[ -s $result/samples ]]; then
    awk 'NR == 1 || $2 > p {p=$2} NR == 1 || $3 < lo {lo=$3} $3 > hi {hi=$3} $4 > t {t=$4} END {print "peak_pss_kib",p,"min_khz",lo,"max_khz",hi,"peak_mC",t}' "$result/samples"
fi
(( status == 0 )) || exit "$status"
if [[ $runs != cancel ]]; then
    if [[ $runs == trace ]]; then runs=10; fi
    bytes=$(stat -c %s "$result/audio.f32le")
    awk -v runs="$runs" -v bytes="$bytes" '/^index=/ {count++; split($3,a,"="); n+=a[2]} END {exit !(count==runs && bytes==4*n && n>0)}' "$result/timing"
    sha256sum "$result/audio.f32le"
fi
