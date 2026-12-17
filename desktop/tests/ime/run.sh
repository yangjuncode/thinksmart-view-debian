#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
REPO=$(cd "$(dirname "$0")/../../.." && pwd)
CC=${CC:-cc}
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
SRC=$REPO/desktop/src/ime
"$CC" -Wall -Wextra -Werror -I"$REPO/desktop/src" \
    "$REPO/desktop/tests/ime/core.c" "$SRC/policy.c" "$SRC/layout.c" "$SRC/touch.c" \
    -o "$W/core" "$@"
"$W/core"
