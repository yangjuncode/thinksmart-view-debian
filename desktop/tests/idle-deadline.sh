#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for name in ext-idle-notify-v1 wlr-output-power-management-unstable-v1; do
    wayland-scanner client-header "../protocols/$name.xml" "$work/$name.h"
    wayland-scanner private-code "../protocols/$name.xml" "$work/$name.c"
done
cc -Wall -Wextra -Werror -I"$work" idle-deadline.c "$work"/*.c -lwayland-client -o "$work/check"
"$work/check"
