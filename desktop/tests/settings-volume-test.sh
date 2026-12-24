#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Compile and run the GLib regression test for asynchronous volume handling in thinksmart-settings.
set -euo pipefail

REPO=$(cd "$(dirname "$0")/../.." && pwd)
WORK=$(mktemp -d "${TMPDIR:-/tmp}/thinksmart-settings-volume-build.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
CC=${CC:-cc}

# pkg-config output must split into individual compiler and linker arguments.
# shellcheck disable=SC2046
"$CC" -Wall -Wextra -Werror -DGETTEXT_PACKAGE=\"thinksmart-settings\" \
    "$REPO/desktop/tests/settings-volume-test.c" \
    $(pkg-config --cflags --libs gtk4) \
    -o "$WORK/settings-volume-test"

cd "$WORK"
THINKSMART_SETTINGS_TEST_SCREENCTL="$REPO/desktop/tests/fake-screenctl.sh" ./settings-volume-test
