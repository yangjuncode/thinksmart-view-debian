#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Shared validation of DESKTOP_KEYBOARD for image/build.sh and desktop/build.sh.
# The default is touch-ime on the desktop and stock without a desktop; an explicit empty or unknown value is rejected.
keyboard_backend_resolve() {  # keyboard_backend_resolve DESKTOP [DESKTOP_KEYBOARD]
    kb_resolve_desktop=${1:-1}
    case "$kb_resolve_desktop" in
        0) kb_resolve_keyboard=${2-stock} ;;
        1) kb_resolve_keyboard=${2-touch-ime} ;;
        *) echo "DESKTOP must be 0 or 1" >&2; return 1 ;;
    esac
    [ -n "$kb_resolve_keyboard" ] || { echo "DESKTOP_KEYBOARD must be stock or touch-ime" >&2; return 1; }
    case "$kb_resolve_keyboard" in
        stock|touch-ime) ;;
        *) echo "DESKTOP_KEYBOARD must be stock or touch-ime" >&2; return 1 ;;
    esac
    if [ "$kb_resolve_desktop" = 0 ] && [ "$kb_resolve_keyboard" = touch-ime ]; then
        echo "DESKTOP_KEYBOARD=touch-ime requires DESKTOP=1" >&2
        return 1
    fi
    printf '%s\n' "$kb_resolve_keyboard"
}
