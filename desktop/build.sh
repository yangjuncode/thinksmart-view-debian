#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
# Cross-build the small C desktop daemons for the ThinkSmart View. Run in the Debian build container or on a
# Debian/Ubuntu host with gcc-aarch64-linux-gnu, libwayland-bin and the arm64 libwayland-dev package installed.
# Outputs go to PARTS_DIR (default image/parts) and are installed by image/build.sh when DESKTOP=1.
set -eu

REPO=$(cd "$(dirname "$0")/.." && pwd)
OUT=${PARTS_DIR:-$REPO/image/parts}
W=${DESKTOP_WORK:-/tmp/thinksmart-desktop-build}
CC=${AARCH64_CC:-aarch64-linux-gnu-gcc}
STRIP=${AARCH64_STRIP:-aarch64-linux-gnu-strip}
SCANNER=${WAYLAND_SCANNER:-wayland-scanner}

for t in "$CC" "$STRIP" "$SCANNER"; do
    command -v "$t" >/dev/null 2>&1 || { echo "missing $t (see desktop/README.md)" >&2; exit 1; }
done
[ -e /usr/include/wayland-client.h ] || { echo "missing /usr/include/wayland-client.h (libwayland-dev)" >&2; exit 1; }
[ -e /usr/lib/aarch64-linux-gnu/libwayland-client.so ] || {
    echo "missing arm64 libwayland-client.so (dpkg --add-architecture arm64; install libwayland-dev:arm64)" >&2
    exit 1
}

mkdir -p "$W" "$OUT"
generate() {
    local xml=$1 base
    base=$(basename "$xml" .xml)
    "$SCANNER" client-header "$xml" "$W/$base.h"
    "$SCANNER" private-code "$xml" "$W/$base.c"
}
generate "$REPO/desktop/protocols/wlr-foreign-toplevel-management-unstable-v1.xml"
generate "$REPO/desktop/protocols/wlr-output-power-management-unstable-v1.xml"
generate "$REPO/desktop/protocols/ext-idle-notify-v1.xml"

compile() {
    local output=$1; shift
    "$CC" -O2 -Wall -Wextra -Werror -fPIE -I"$W" -I/usr/include "$@" \
        -L/usr/lib/aarch64-linux-gnu -lwayland-client -o "$W/$output"
    "$STRIP" "$W/$output"
    install -m 0755 "$W/$output" "$OUT/$output"
}

compile thinksmart-launcher-watchdog \
    "$REPO/desktop/src/thinksmart-launcher-watchdog.c" \
    "$W/wlr-foreign-toplevel-management-unstable-v1.c"

compile thinksmart-screen \
    "$REPO/desktop/src/thinksmart-screen.c" \
    "$W/wlr-output-power-management-unstable-v1.c" \
    "$W/ext-idle-notify-v1.c"

echo "built: $OUT/thinksmart-launcher-watchdog"
echo "built: $OUT/thinksmart-screen"
