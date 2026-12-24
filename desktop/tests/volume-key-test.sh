#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Compile and run the host regression test for thinksmart-screen's volume mapping and volume-key handling.
set -euo pipefail

REPO=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(mktemp -d "${TMPDIR:-/tmp}/thinksmart-volume-key-test.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
CC=${CC:-cc}
SCANNER=${WAYLAND_SCANNER:-wayland-scanner}

for protocol in wlr-output-power-management-unstable-v1 ext-idle-notify-v1; do
    "$SCANNER" client-header "$REPO/desktop/protocols/$protocol.xml" "$WORK/$protocol.h"
    "$SCANNER" private-code "$REPO/desktop/protocols/$protocol.xml" "$WORK/$protocol.c"
done

# pkg-config output must split into individual compiler and linker arguments.
# shellcheck disable=SC2046
"$CC" -Wall -Wextra -Werror -I"$WORK" \
    "$REPO/desktop/tests/volume-key-test.c" \
    "$WORK/wlr-output-power-management-unstable-v1.c" \
    "$WORK/ext-idle-notify-v1.c" \
    $(pkg-config --cflags --libs wayland-client) \
    -o "$WORK/volume-key-test"

cd "$WORK"
THINKSMART_VOLUME_TEST_FAKE_AMIXER="$REPO/desktop/tests/fake-amixer.sh" ./volume-key-test
