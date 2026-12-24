#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

if (($# >= 1)); then
    BIN_DIR=$1
else
    SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
    BIN_DIR=$(cd -- "$SCRIPT_DIR/.." && pwd)/../build/tts-host/bin
fi
SERVER=$BIN_DIR/thinksmart-ttsd
CTL=$BIN_DIR/thinksmart-ttsctl
TEST=$BIN_DIR/thinksmart-tts-test
for program in "$SERVER" "$CTL" "$TEST"; do
    if [[ ! -x $program ]]; then
        echo "missing executable: $program" >&2
        exit 2
    fi
done

TMPDIR_TEST=$(mktemp -d /tmp/thinksmart-tts-integration.XXXXXX)
DAEMON_PID=
cleanup() {
    if [[ -n $DAEMON_PID ]]; then
        kill "$DAEMON_PID" 2>/dev/null || true
        wait "$DAEMON_PID" 2>/dev/null || true
    fi
    rm -rf -- "$TMPDIR_TEST"
}
trap cleanup EXIT

SOCKET=$TMPDIR_TEST/tts.sock
"$SERVER" --assets "$TMPDIR_TEST/missing-assets" --socket "$SOCKET" --idle-sec 2 \
    >"$TMPDIR_TEST/daemon.log" 2>&1 &
DAEMON_PID=$!
for _ in $(seq 1 100); do
    [[ -S $SOCKET ]] && break
    sleep 0.05
done
[[ -S $SOCKET ]] || {
    echo "daemon socket did not appear" >&2
    cat "$TMPDIR_TEST/daemon.log" >&2
    exit 1
}

first=$("$TEST" raw "$SOCKET" '{"version":1,"operation":"status"}x')
grep -q 'trailing data after the JSON object' <<<"$first"

second=$("$TEST" raw "$SOCKET" '{"version":1,"operation":"speak","text":"bad\u0000text"}')
grep -q '"error_code":"invalid_request"' <<<"$second"

mapfile -t ordered < <("$TEST" raw "$SOCKET" \
    '{"version":1,"operation":"speak","request_id":"ordering","text":"你好"}')
((${#ordered[@]} >= 2))
grep -q '"event":"accepted"' <<<"${ordered[0]}"
grep -q '"event":"error"' <<<"${ordered[1]}"
grep -q '"error_code":"model_unavailable"' <<<"${ordered[1]}"

set +e
timeout 5 "$SERVER" --assets "$TMPDIR_TEST/missing-assets" --socket "$SOCKET" \
    >"$TMPDIR_TEST/second-daemon.log" 2>&1
second_rc=$?
set -e
if ((second_rc == 0 || second_rc == 124)); then
    echo "second daemon unexpectedly started or hung" >&2
    exit 1
fi
grep -q 'already in use by a live service' "$TMPDIR_TEST/second-daemon.log"
[[ -S $SOCKET ]]
"$CTL" --socket "$SOCKET" status | grep -q '"event":"status"'

kill -TERM "$DAEMON_PID"
wait "$DAEMON_PID"
DAEMON_PID=
[[ ! -e $SOCKET ]]
printf 'server_integration_tests=pass\n'
