#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu

REPO=$(cd "$(dirname "$0")/../.." && pwd)
W=$(mktemp -d)
export XDG_RUNTIME_DIR=$W/run
mkdir -m 700 "$XDG_RUNTIME_DIR"
TEST_LOCALE_DIR=$W/locale
BIN=$W/bin
mkdir -p "$TEST_LOCALE_DIR/zh_CN/LC_MESSAGES" "$BIN"

broadway=0
busfile=$W/bus.conf
cat >"$busfile" <<'EOF'
<busconfig>
  <type>session</type>
  <listen>unix:tmpdir=/tmp</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow send_destination="*"/>
    <allow receive_sender="*"/>
    <allow own="*"/>
  </policy>
</busconfig>
EOF

cleanup() {
    if [ "$broadway" -ne 0 ]; then
        kill "$broadway" 2>/dev/null || true
        wait "$broadway" 2>/dev/null || true
    fi
}
trap cleanup EXIT
trap 'exit 130' INT TERM

gtk4-broadwayd -u "$W/web.sock" :7 &
broadway=$!
for _ in $(seq 1 50); do
    [ -S "$W/web.sock" ] && break
    sleep 0.1
done
[ -S "$W/web.sock" ] || { echo "broadwayd did not start" >&2; exit 1; }

export GIO_USE_VFS=local GDK_BACKEND=broadway BROADWAY_DISPLAY=:7 GTK_A11Y=none G_DEBUG=fatal-criticals LC_ALL=C.UTF-8
export TEST_LOCALE_DIR

GTK_CFLAGS=$(pkg-config --cflags gtk4)
GTK_LIBS=$(pkg-config --libs gtk4)
compile() {
    gcc -Wall -Wextra -Werror -DGETTEXT_PACKAGE=\"thinksmart-settings\" -I "$REPO/desktop/src" \
        "$REPO/desktop/src/settings-voice.c" "$1" $GTK_CFLAGS $GTK_LIBS -lm -o "$2"
}
compile "$REPO/desktop/tests/test-voice.c" "$BIN/test-voice"
compile "$REPO/desktop/tests/settings-layout.c" "$BIN/settings-layout"
msgfmt --check -o "$TEST_LOCALE_DIR/zh_CN/LC_MESSAGES/thinksmart-settings.mo" "$REPO/desktop/po/zh_CN.po"

run_locale() {
    local locale_name=$1
    shift
    case $locale_name in
        zh_CN) LC_ALL=zh_CN.UTF-8 ;;
        *) LC_ALL=C.UTF-8 ;;
    esac
    export LC_ALL
    timeout 15 dbus-run-session --config-file="$busfile" -- "$@" || {
        local status=$?
        echo "FAILED (status $status): $* (LC_ALL=$LC_ALL)" >&2
        exit 1
    }
}

run_settings() {
    local locale_name=$1
    export LANGUAGE=$locale_name
    run_locale "$locale_name" "$BIN/settings-layout" --wifi
}

run_locale en_US "$BIN/test-voice"
for language in en_US zh_CN; do
    for wake in /bin/true "$W/absent/thinksmart-wakeword"; do
        for landscape in "" 1; do
            echo "== LANGUAGE=$language TEST_WAKE_BIN=$wake LANDSCAPE=${landscape:-unset}"
            export TEST_WAKE_BIN=$wake
            if [ -n "$landscape" ]; then
                export LANDSCAPE=1
            else
                unset LANDSCAPE
            fi
            run_settings "$language"
        done
    done
done
echo "voice page checks passed"
