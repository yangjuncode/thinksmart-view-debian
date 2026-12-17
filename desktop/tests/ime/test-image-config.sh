#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Static checks of the image templates and scripts for one DESKTOP / DESKTOP_SHELL / DESKTOP_KEYBOARD
# combination (no image build): the final autostart, entry scripts and keyboard configuration.
set -eu
REPO=$(cd "$(dirname "$0")/../../.." && pwd)
DESKTOP=${DESKTOP:-1}
DESKTOP_SHELL=${DESKTOP_SHELL:-mobile}
# shellcheck source=../../../image/keyboard-backend.sh
. "$REPO/image/keyboard-backend.sh"
backend=$(keyboard_backend_resolve "$DESKTOP" ${DESKTOP_KEYBOARD+"$DESKTOP_KEYBOARD"})
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }
fill() {  # overlay one rootfs template tree as image/build.sh does, then the other for mobile
    (cd "$1" && find . -type f ! -name '*.in' -print0) |
        while IFS= read -r -d '' f; do
            mkdir -p "$W/root/$(dirname "${f#./}")"
            cp "$1/${f#./}" "$W/root/${f#./}"
        done
}
fill "$REPO/image/rootfs"
if [ "$DESKTOP" = 1 ]; then
    fill "$REPO/image/desktop-rootfs"
    [ "$DESKTOP_SHELL" = classic ] || fill "$REPO/image/mobile-rootfs"
fi
if [ "$DESKTOP" = 1 ]; then
    AS=$W/root/root/.config/labwc/autostart
    grep -q '^/usr/local/bin/thinksmart-keyboard-session' "$AS" || fail "autostart lacks the session script"
    if [ "$DESKTOP_SHELL" = mobile ]; then
        grep -q 'thinksmart-shell.service' "$AS" || fail "mobile autostart lacks the shell"
        ! grep -Eq 'waybar|rofi|thinksmart-launcher-watchdog' "$AS" || fail "classic entries in mobile autostart"
    else
        grep -q '^/usr/local/sbin/thinksmart-launcher-watchdog' "$AS" || fail "classic watchdog missing"
    fi
    grep -q '^wayvnc -r 127\.0\.0\.1' "$AS" || fail "wayvnc entry missing"
    for f in thinksmart-keyboard thinksmart-keyboard-stock thinksmart-keyboard-session; do
        [ -x "$W/root/usr/local/bin/$f" ] || fail "missing $f"
        sh -n "$W/root/usr/local/bin/$f" || fail "syntax error in $f"
    done
    grep -q 'backend=touch-ime' "$W/root/usr/local/bin/thinksmart-keyboard" || fail "missing backend selection"
    grep -q 'backend=stock' "$W/root/usr/local/bin/thinksmart-keyboard-stock" || fail "missing stock status"
    grep -q 'thinksmart-keyboard-session' "$W/root/usr/local/bin/thinksmart-keyboard" ||
        fail "entry does not start through the supervisor"
    grep -q 'thinksmart-keyboard-stock' "$W/root/usr/local/bin/thinksmart-keyboard" || fail "entry lacks stock routing"
    grep -q '^Exec=/usr/local/bin/thinksmart-keyboard$' "$W/root/usr/local/share/applications/wvkbd.desktop" ||
        fail "launcher entry does not call thinksmart-keyboard"
    if [ "$backend" = touch-ime ]; then
        grep -q 'thinksmart-ime --hidden' "$W/root/usr/local/bin/thinksmart-keyboard-session" || fail "session not hidden"
        grep -q 'wait' "$W/root/usr/local/bin/thinksmart-keyboard-session" || fail "supervisor does not wait for the instance"
        grep -q 'flock' "$W/root/usr/local/bin/thinksmart-keyboard-session" || fail "supervisor does not hold a per-session lock"
        grep -q 'stock' "$W/root/usr/local/bin/thinksmart-keyboard-session" || fail "supervisor lacks stock fallback"
    else
        grep -q 'kill -USR1' "$W/root/usr/local/bin/thinksmart-keyboard-stock" || fail "stock signal toggle missing"
        grep -q 'WAYLAND_DISPLAY' "$W/root/usr/local/bin/thinksmart-keyboard-stock" || fail "stock helper does not filter by display"
        grep -q 'flock' "$W/root/usr/local/bin/thinksmart-keyboard-stock" || fail "stock helper is not serialized"
    fi
else
    [ ! -e "$W/root/root/.config/labwc/autostart" ] || fail "desktop off but autostart present"
fi
echo "image config ok: desktop=$DESKTOP shell=$DESKTOP_SHELL keyboard=$backend"
