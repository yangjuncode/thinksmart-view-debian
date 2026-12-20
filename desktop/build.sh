#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
# Cross-build the small C desktop daemons for the ThinkSmart View. Run in the Debian build container or on a
# Debian/Ubuntu host with gcc-aarch64-linux-gnu, libwayland-bin and the arm64 libwayland-dev package installed.
# Outputs go to PARTS_DIR (default image/parts) and are installed by image/build.sh when DESKTOP=1.
set -eu

REPO=$(cd "$(dirname "$0")/.." && pwd)
OUT=${PARTS_DIR:-$REPO/image/parts}
DESKTOP=${DESKTOP:-1}
# shellcheck source=../image/keyboard-backend.sh
. "$REPO/image/keyboard-backend.sh"
DESKTOP_KEYBOARD=$(keyboard_backend_resolve "$DESKTOP" ${DESKTOP_KEYBOARD+"$DESKTOP_KEYBOARD"}) || exit 1
W=${DESKTOP_WORK:-/tmp/thinksmart-desktop-build}
CC=${AARCH64_CC:-aarch64-linux-gnu-gcc}
STRIP=${AARCH64_STRIP:-aarch64-linux-gnu-strip}
SCANNER=${WAYLAND_SCANNER:-wayland-scanner}
PKGCONFIG=${AARCH64_PKG_CONFIG:-aarch64-linux-gnu-pkg-config}

for t in "$CC" "$STRIP" "$SCANNER" "$PKGCONFIG" msgfmt; do
    command -v "$t" >/dev/null 2>&1 || { echo "missing $t (see desktop/README.md)" >&2; exit 1; }
done
[ -e /usr/include/wayland-client.h ] || { echo "missing /usr/include/wayland-client.h (libwayland-dev)" >&2; exit 1; }
[ -e /usr/lib/aarch64-linux-gnu/libwayland-client.so ] || {
    echo "missing arm64 libwayland-client.so (dpkg --add-architecture arm64; install libwayland-dev:arm64)" >&2
    exit 1
}
"$PKGCONFIG" --exists gtk4 gtk4-layer-shell-0 gio-unix-2.0 || {
    echo "missing arm64 GTK4 development files (libgtk-4-dev:arm64)" >&2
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

# shellcheck disable=SC2046
compile thinksmart-shell -Wno-unused-parameter "$REPO"/desktop/src/mobile/*.c "$W/wlr-foreign-toplevel-management-unstable-v1.c" $("$PKGCONFIG" --cflags --libs gtk4 gtk4-layer-shell-0 gio-unix-2.0) -lm

compile thinksmart-launcher-watchdog \
    "$REPO/desktop/src/thinksmart-launcher-watchdog.c" \
    "$W/wlr-foreign-toplevel-management-unstable-v1.c"

compile thinksmart-screen \
    "$REPO/desktop/src/thinksmart-screen.c" \
    "$W/wlr-output-power-management-unstable-v1.c" \
    "$W/ext-idle-notify-v1.c"

GTK4_CFLAGS=$("$PKGCONFIG" --cflags gtk4)
GTK4_LIBS=$("$PKGCONFIG" --libs gtk4)
# pkg-config output must split into individual compiler/linker arguments.
# shellcheck disable=SC2086
"$CC" -O2 -Wall -Wextra -Werror -fPIE -DGETTEXT_PACKAGE=\"thinksmart-settings\" \
    $GTK4_CFLAGS "$REPO/desktop/src/thinksmart-settings.c" "$REPO/desktop/src/settings-voice.c" \
    -o "$W/thinksmart-settings" $GTK4_LIBS -lm
"$STRIP" "$W/thinksmart-settings"
install -m 0755 "$W/thinksmart-settings" "$OUT/thinksmart-settings"
msgfmt --check -o "$W/thinksmart-settings.zh_CN.mo" "$REPO/desktop/po/zh_CN.po"
install -m 0644 "$W/thinksmart-settings.zh_CN.mo" "$OUT/thinksmart-settings.zh_CN.mo"

echo "built: $OUT/thinksmart-shell"
echo "built: $OUT/thinksmart-launcher-watchdog"
echo "built: $OUT/thinksmart-screen"
echo "built: $OUT/thinksmart-settings"
if [ "$DESKTOP_KEYBOARD" = touch-ime ]; then
    PARTS_DIR="$OUT" IME_PREFIX=/usr/local "$REPO/desktop/ime/build-parts.sh"
fi
