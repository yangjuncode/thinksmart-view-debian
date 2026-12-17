#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
REPO=$(cd "$(dirname "$0")/../../.." && pwd)
CC=${CC:-cc}
PKG_CONFIG=${PKG_CONFIG:-pkg-config}
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
SRC=$REPO/desktop/src/ime
"$CC" -Wall -Wextra -Werror -I"$REPO/desktop/src" \
    "$REPO/desktop/tests/ime/core.c" "$SRC/policy.c" "$SRC/layout.c" "$SRC/touch.c" \
    -o "$W/core" "$@"
"$W/core"
R="$W/ime-control-run-0123456789abcdef"
mkdir "$R"
"$CC" -Wall -Wextra -Werror -I"$REPO/desktop/src" \
    "$REPO/desktop/tests/ime/control-test.c" "$SRC/control.c" \
    -o "$W/control-test"
"$W/control-test" "$R"
if "$PKG_CONFIG" --exists xkbcommon glib-2.0 2>/dev/null; then
    read -r -a KEYMAP_FLAGS <<<"$("$PKG_CONFIG" --cflags --libs xkbcommon glib-2.0)"
    "$CC" -Wall -Wextra -Werror -I"$REPO/desktop/src" \
        "$REPO/desktop/tests/ime/keymap-test.c" "$SRC/keymap.c" "$SRC/layout.c" "$SRC/policy.c" \
        -o "$W/keymap-test" "${KEYMAP_FLAGS[@]}"
    "$W/keymap-test"
fi
if "$PKG_CONFIG" --exists glib-2.0 2>/dev/null; then
    read -r -a GLIB_FLAGS <<<"$("$PKG_CONFIG" --cflags --libs glib-2.0)"
    "$CC" -Wall -Wextra -Werror -I"$REPO/desktop/src" -I"$REPO/desktop" \
        "$REPO/desktop/tests/ime/engine-open-test.c" "$SRC/engine-msime.c" \
        -o "$W/engine-open-test" "${GLIB_FLAGS[@]}" -ldl
    "$CC" -shared -fPIC -o "$W/libmissing.so" -x c - <<'C'
#include <stdint.h>
uint32_t msime_engine_abi_version(void) { return (1u << 16) | 1u; }
C
    "$W/engine-open-test" "$W/engine-case" "$W/libmissing.so"
fi
