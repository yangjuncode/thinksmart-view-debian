#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Validates DESKTOP_KEYBOARD acceptance and the shared image configuration for the desktop matrix.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
# shellcheck source=image/keyboard-backend.sh
. "$REPO/image/keyboard-backend.sh"
reject() {
    if "$@" >/dev/null 2>&1; then
        echo "unexpected acceptance: $*" >&2
        exit 1
    fi
}
[ "$(keyboard_backend_resolve 1)" = touch-ime ]
[ "$(keyboard_backend_resolve 1 stock)" = stock ]
[ "$(keyboard_backend_resolve 1 touch-ime)" = touch-ime ]
[ "$(keyboard_backend_resolve 0)" = stock ]
[ "$(keyboard_backend_resolve 0 stock)" = stock ]
reject keyboard_backend_resolve 0 touch-ime
reject keyboard_backend_resolve 1 other
reject keyboard_backend_resolve 1 ""
reject keyboard_backend_resolve 0 ""
reject keyboard_backend_resolve 2 stock
reject keyboard_backend_resolve 1 STOCK
grep -q '^DESKTOP_KEYBOARD=touch-ime$' "$REPO/image/config.env.example"
grep -q 'keyboard_backend_resolve' "$REPO/image/build.sh"
grep -q 'keyboard_backend_resolve' "$REPO/desktop/build.sh"
grep -q 'touch-ime' "$REPO/image/build.sh"
grep -q 'backend=%s' "$REPO/image/build.sh"
grep -q 'suggestions=1' "$REPO/image/build.sh"
grep -q 'keyboard_backend=' "$REPO/image/verify.sh"
grep -q 'keyboard_suggestions=' "$REPO/image/verify.sh"
grep -Fq '[ -f "$key.stock" ]' "$REPO/image/desktop-rootfs/usr/local/bin/thinksmart-keyboard-session"
grep -Fq 'grep -Fxq "$session" "$key.stock" && exit 0' "$REPO/image/desktop-rootfs/usr/local/bin/thinksmart-keyboard-session"
for f in image/desktop-rootfs/root/.config/labwc/autostart image/mobile-rootfs/root/.config/labwc/autostart; do
    grep -q '/usr/local/bin/thinksmart-keyboard-session' "$REPO/$f"
done
for s in mobile classic; do
    for b in stock touch-ime; do
        DESKTOP=1 DESKTOP_SHELL=$s DESKTOP_KEYBOARD=$b bash "$REPO/desktop/tests/ime/test-image-config.sh" >/dev/null
    done
done
DESKTOP=0 DESKTOP_KEYBOARD=stock bash "$REPO/desktop/tests/ime/test-image-config.sh" >/dev/null
echo "keyboard config ok"
