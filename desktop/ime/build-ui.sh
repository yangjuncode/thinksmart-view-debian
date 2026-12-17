#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
REPO=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${1:-$REPO/image/parts}
CC=${CC:-cc}
PKG_CONFIG=${PKG_CONFIG:-pkg-config}
WAYLAND_SCANNER=${WAYLAND_SCANNER:-wayland-scanner}
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
mkdir -p "$OUT"

gen() {
    local xml=$1 base
    base=$(basename "$xml" .xml)
    "$WAYLAND_SCANNER" client-header "$xml" "$W/$base-client-protocol.h"
    "$WAYLAND_SCANNER" private-code "$xml" "$W/$base.c"
}
PROTOS=()
for p in xdg-shell wlr-layer-shell-unstable-v1 virtual-keyboard-unstable-v1 input-method-unstable-v2; do
    [ -f "$REPO/desktop/protocols/$p.xml" ] || { echo "missing protocol $p" >&2; exit 1; }
    gen "$REPO/desktop/protocols/$p.xml"
    PROTOS+=("$W/$p.c")
done

SRC=$REPO/desktop/src/ime
WVKBD=$REPO/desktop/ime/wvkbd
PREFIX=${IME_PREFIX:-/usr/local}
CFLAGS=(-O2 -Wall -Wextra -Werror -Wno-unused-parameter -fPIE)
if [ -n "${IME_KEYBOARD_PATH:-}" ]; then
    CFLAGS+=(-DKEYBOARD_PATH="\"$IME_KEYBOARD_PATH\"")
fi
if [ "${IME_FRAME_TEST:-0}" = 1 ]; then
    CFLAGS+=(-DIME_FRAME_TEST)
fi
PKG=$("$PKG_CONFIG" --cflags --libs wayland-client pangocairo xkbcommon glib-2.0)
"$CC" "${CFLAGS[@]}" -DIME_PREFIX="\"$PREFIX\"" -I"$W" -I"$REPO/desktop/src" -I"$WVKBD" \
    "$SRC/wayland.c" "$SRC/control.c" "$SRC/layout.c" "$SRC/policy.c" "$SRC/touch.c" "$SRC/keymap.c" \
    "$SRC/composition.c" "$SRC/worker.c" "$SRC/engine-msime.c" \
    "$WVKBD/drw.c" "$WVKBD/shm_open.c" "$WVKBD/os-compatibility.c" \
    "${PROTOS[@]}" -ldl -lm -o "$W/thinksmart-ime" \
    $PKG
"$CC" "${CFLAGS[@]}" -I"$W" -I"$REPO/desktop/src" \
    "$SRC/control-cli.c" "$SRC/control.c" -o "$W/thinksmart-ime-control"
install -m 0755 "$W/thinksmart-ime" "$OUT/thinksmart-ime"
install -m 0755 "$W/thinksmart-ime-control" "$OUT/thinksmart-ime-control"
for t in "$OUT/thinksmart-ime" "$OUT/thinksmart-ime-control"; do
    if [ -n "${STRIP:-}" ]; then "$STRIP" "$t"; fi
done
echo "built: $OUT/thinksmart-ime"
echo "built: $OUT/thinksmart-ime-control"
