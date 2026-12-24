#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Controllable thinksmart-screen command double for the settings volume regression test.
set -eu

log=${THINKSMART_SETTINGS_TEST_LOG:?missing test log path}
delay=${THINKSMART_SETTINGS_TEST_DELAY:-0.01}
delay_file=${THINKSMART_SETTINGS_TEST_DELAY_FILE-}
if [ -n "$delay_file" ] && [ -f "$delay_file" ]; then
    delay=$(cat "$delay_file")
fi
running_file=$log.running
max_file=$log.max-parallel
lock_dir=$log.lock
release_file=${THINKSMART_SETTINGS_TEST_RELEASE_FILE-}

write_lock() {
    while ! mkdir "$lock_dir" 2>/dev/null; do
        sleep 0.01
    done
}

write_unlock() {
    rmdir "$lock_dir"
}

write_started() {
    write_lock
    running=0
    [ ! -f "$running_file" ] || running=$(cat "$running_file")
    running=$((running + 1))
    echo "$running" > "$running_file"
    max=0
    [ ! -f "$max_file" ] || max=$(cat "$max_file")
    if [ "$running" -gt "$max" ]; then
        max=$running
    fi
    echo "$max" > "$max_file"
    write_unlock
}

write_finished() {
    write_lock
    running=0
    [ ! -f "$running_file" ] || running=$(cat "$running_file")
    running=$((running - 1))
    echo "$running" > "$running_file"
    write_unlock
}

write_wait() {
    if [ -n "$release_file" ]; then
        attempts=0
        while [ ! -f "$release_file" ] && [ "$attempts" -lt 500 ]; do
            sleep 0.01
            attempts=$((attempts + 1))
        done
        if [ -f "$release_file" ]; then
            return 0
        fi
    fi
    sleep "$delay"
}

if [ "$#" -eq 2 ] && [ "$1" = "--get" ] && [ "$2" = "volume_percent" ]; then
    echo "get volume_percent" >> "$log"
    sleep "$delay"
    echo 42
    exit 0
fi
if [ "$#" -eq 3 ] && [ "$1" = "--set" ] && [ "$2" = "volume_percent" ]; then
    case $3 in
        ''|*[!0-9]*)
            echo bad-volume >&2
            exit 2
            ;;
    esac
    write_started
    echo "write-start $3" >> "$log"
    write_wait
    echo "write-end $3" >> "$log"
    write_finished
    exit 0
fi
echo bad-argv >&2
exit 2
