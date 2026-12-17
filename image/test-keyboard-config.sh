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
grep -Fq "tr -c 'A-Za-z0-9_.-'" "$REPO/image/desktop-rootfs/usr/local/bin/thinksmart-keyboard"
grep -Fq "tr -c 'A-Za-z0-9_.-'" "$REPO/image/desktop-rootfs/usr/local/bin/thinksmart-keyboard-session"
grep -Fq "LC_ALL=C awk" "$REPO/image/desktop-rootfs/usr/local/bin/thinksmart-keyboard"
grep -Fq "LC_ALL=C awk" "$REPO/image/desktop-rootfs/usr/local/bin/thinksmart-keyboard-session"
grep -Fq "flock -w 2 9" "$REPO/image/desktop-rootfs/usr/local/bin/thinksmart-keyboard-session"
for f in image/desktop-rootfs/root/.config/labwc/autostart image/mobile-rootfs/root/.config/labwc/autostart; do
    grep -q '/usr/local/bin/thinksmart-keyboard-session' "$REPO/$f"
done
for s in mobile classic; do
    for b in stock touch-ime; do
        DESKTOP=1 DESKTOP_SHELL=$s DESKTOP_KEYBOARD=$b bash "$REPO/desktop/tests/ime/test-image-config.sh" >/dev/null
    done
done
DESKTOP=0 DESKTOP_KEYBOARD=stock bash "$REPO/desktop/tests/ime/test-image-config.sh" >/dev/null

T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/bin" "$T/rt" "$T/abs"
for f in thinksmart-keyboard thinksmart-keyboard-session; do
    sed "s|/usr/local/bin|$T/bin|g; s|/etc/thinksmart/keyboard.conf|$T/keyboard.conf|g" \
        "$REPO/image/desktop-rootfs/usr/local/bin/$f" > "$T/bin/$f"
    chmod +x "$T/bin/$f"
done
fail() { echo "FAIL: $*" >&2; exit 1; }
cat > "$T/bin/thinksmart-keyboard-stock" <<'SH'
#!/bin/sh
printf 'stock %s\n' "$1" >> "$STOCK_LOG"
exit 0
SH
write_ime() {
    cat > "$T/bin/thinksmart-ime" <<'SH'
#!/bin/sh
printf 'ime %s\n' "$*" >> "$IME_LOG"
printf '%s\n' "${THINKSMART_IME_VISIBLE_MARKER:-none}" >> "$VISIBLE_LOG"
if [ "${IME_FAIL:-0}" = 0 ]; then touch "$CTL_RUNNING"; fi
sleep "${IME_DELAY:-0}"
exit "${IME_FAIL:-0}"
SH
    chmod +x "$T/bin/thinksmart-ime"
}
write_ime
write_ctl() {
    cat > "$T/bin/thinksmart-ime-control" <<'SH'
#!/bin/sh
printf 'ctl %s\n' "$1" >> "$CTL_LOG"
case "$1" in
    status) [ -f "$CTL_RUNNING" ] || exit 1 ;;
    quit) [ -f "$CTL_RUNNING" ] || exit 1; [ "${CTL_QUIT_FAIL:-0}" = 1 ] && exit 1; rm -f "$CTL_RUNNING" ;;
    reload) [ -f "$CTL_RUNNING" ] || exit 1; [ "${CTL_RELOAD_FAIL:-0}" = 1 ] && exit 1 ;;
esac
exit 0
SH
    chmod +x "$T/bin/thinksmart-ime-control"
}
write_ctl
chmod +x "$T/bin/"*
export STOCK_LOG="$T/stock.log" IME_LOG="$T/ime.log" VISIBLE_LOG="$T/visible.log" CTL_LOG="$T/ctl.log"
export CTL_RUNNING="$T/running"
run_entry() {
    env XDG_RUNTIME_DIR="$T/rt" STOCK_LOG="$STOCK_LOG" IME_LOG="$IME_LOG" VISIBLE_LOG="$VISIBLE_LOG" \
        CTL_LOG="$CTL_LOG" CTL_RUNNING="$CTL_RUNNING" IME_FAIL="${IME_FAIL:-0}" \
        CTL_QUIT_FAIL="${CTL_QUIT_FAIL:-0}" CTL_RELOAD_FAIL="${CTL_RELOAD_FAIL:-0}" \
        WAYLAND_DISPLAY="$1" THINKSMART_SEAT="$2" "$T/bin/thinksmart-keyboard" "$3"
}
run_session() {
    env XDG_RUNTIME_DIR="$T/rt" STOCK_LOG="$STOCK_LOG" IME_LOG="$IME_LOG" VISIBLE_LOG="$VISIBLE_LOG" \
        CTL_LOG="$CTL_LOG" CTL_RUNNING="$CTL_RUNNING" IME_FAIL=5 IME_DELAY="${IME_DELAY:-0}" \
        WAYLAND_DISPLAY="$1" THINKSMART_SEAT="$2" "$T/bin/thinksmart-keyboard-session"
}
python3 - "$T/rt/wayland-0" "$T/abs/wayland-7" <<'PY'
import socket, sys
for path in sys.argv[1:]:
    s = socket.socket(socket.AF_UNIX)
    s.bind(path)
    s.listen(1)
    s.close()
PY
printf 'backend = stock  \r\n' > "$T/keyboard.conf"
touch "$CTL_RUNNING"
run_entry wayland-0 seat0 switch || fail "switch to stock failed"
[ "$(cat "$T/ctl.log")" = "ctl quit" ] || fail "switch did not quit touch-ime"
[ "$(cat "$T/stock.log")" = "stock hide" ] || fail "switch did not hide stock"
id=$(stat -Lc '%d-%i' "$T/rt/wayland-0")
[ "$(cat "$T/rt/ime-wayland-0-seat0.stock")" = "$id" ] || fail "marker not written for relative display"
: > "$T/ctl.log"
run_entry wayland-0 seat0 switch || fail "switch without a running IME failed"
[ "$(cat "$T/rt/ime-wayland-0-seat0.stock")" = "$id" ] || fail "marker not kept without a running IME"
touch "$CTL_RUNNING"
if CTL_QUIT_FAIL=1 run_entry wayland-0 seat0 switch; then fail "failed quit accepted"; fi
rm -f "$CTL_RUNNING"
printf 'backend=stock\n' > "$T/keyboard.conf"
(
    exec 6>"$T/rt/ime-wayland-0-seat0.lock"
    flock -x 6
    if CTL_QUIT_FAIL=1 run_entry wayland-0 seat0 switch; then
        echo "FAIL: quit/status failure with live lock accepted" >&2
        exit 1
    fi
) || fail "live lock case"
printf 'backend = touch-ime\r\n' > "$T/keyboard.conf"
printf '999-999\n' > "$T/rt/ime-wayland-0-seat0.stock"
touch "$CTL_RUNNING"
: > "$T/ctl.log"
run_entry wayland-0 seat0 status || fail "stale marker routed to stock"
[ ! -e "$T/rt/ime-wayland-0-seat0.stock" ] || fail "stale marker kept"
[ "$(cat "$T/ctl.log")" = "ctl status" ] || fail "entry did not reach touch-ime"
rm -f "$CTL_RUNNING"
printf 'backend = touch-ime\r\n' > "$T/keyboard.conf"
rm -f "$T/running"
: > "$T/stock.log"; : > "$T/ime.log"; : > "$T/ctl.log"
run_entry wayland-0 seat0 switch || fail "touch-ime switch failed"
grep -qx 'ime --hidden' "$T/ime.log" || fail "supervisor did not start hidden"
[ "$(cat "$T/stock.log")" = "stock hide" ] || fail "touch-ime switch did not hide stock"
[ ! -e "$T/rt/ime-wayland-0-seat0.stock" ] || fail "touch-ime switch left a stock marker"
run_entry wayland-0 seat0 status || fail "touch-ime status after switch"
grep -q 'ctl status' "$T/ctl.log" || fail "touch-ime not ready"
! grep -q 'ctl show' "$T/ctl.log" || fail "switch showed the keyboard"
printf 'backend = touch-ime\r\n' > "$T/keyboard.conf"
rm -f "$T/running"
: > "$T/stock.log"; : > "$T/ime.log"; : > "$T/ctl.log"
if IME_FAIL=5 run_entry wayland-0 seat0 switch; then fail "failed touch startup accepted"; fi
[ -f "$T/rt/ime-wayland-0-seat0.stock" ] || fail "failed touch startup lacks stock marker"
printf 'backend=stock\n' > "$T/keyboard.conf"
rm -f "$T/running"
touch "$T/running"
run_entry "$T/abs/wayland-7" 'seat-_.x' switch || fail "absolute display switch failed"
id7=$(stat -Lc '%d-%i' "$T/abs/wayland-7")
absd=$(printf '%s' "$T/abs/wayland-7" | LC_ALL=C tr -c 'A-Za-z0-9_.-' '_')
[ "$(cat "$T/rt/ime-$absd-seat-_.x.stock" 2>/dev/null)" = "$id7" ] ||
    fail "marker not written for absolute display and seat"
rm -f "$CTL_RUNNING"
printf 'backend=touch-ime\n' > "$T/keyboard.conf"
printf '999-999\n' > "$T/rt/ime-wayland-0-seat0.stock"
touch "$CTL_RUNNING"
: > "$T/ctl.log"
run_entry wayland-0 seat0 reload || fail "stale marker reload failed"
[ "$(cat "$T/ctl.log")" = "ctl reload" ] || fail "stale marker reload skipped reload"
if CTL_RELOAD_FAIL=1 run_entry wayland-0 seat0 reload; then fail "reload failure accepted"; fi
rm -f "$CTL_RUNNING"
printf 'backend=touch-ime\n' > "$T/keyboard.conf"
rm -f "$T/rt/ime-wayland-0-seat0.stock"
touch "$CTL_RUNNING"
chmod 600 "$T/bin/thinksmart-ime-control"
if run_entry wayland-0 seat0 reload; then fail "missing control reload accepted"; fi
chmod +x "$T/bin/thinksmart-ime-control"
rm -f "$T/bin/thinksmart-ime"
if run_entry wayland-0 seat0 reload; then fail "absent engine reload accepted"; fi
write_ime
rm -f "$T/bin/thinksmart-ime-control"
if run_entry wayland-0 seat0 reload; then fail "absent control reload accepted"; fi
write_ctl
touch "$CTL_RUNNING"
printf 'backend=stock\r\n' > "$T/keyboard.conf"
: > "$T/ctl.log"
run_entry wayland-0 seat0 reload || fail "stock reload failed"
[ ! -s "$T/ctl.log" ] || fail "stock reload called touch-ime-control"
printf 'backend=stock\r\n  backend = touch-ime \r\n' > "$T/keyboard.conf"
rm -f "$T/rt/ime-wayland-0-seat0.stock"
: > "$T/ctl.log"
touch "$CTL_RUNNING"
run_entry wayland-0 seat0 status || fail "last valid line not applied"
[ "$(cat "$T/ctl.log")" = "ctl status" ] || fail "last valid line was not touch-ime"
printf 'backend =\n' > "$T/keyboard.conf"
: > "$T/stock.log"
run_entry wayland-0 seat0 status || fail "invalid config status"
grep -qx 'stock status' "$T/stock.log" || fail "invalid config must use stock"
rm -f "$T/keyboard.conf"
: > "$T/stock.log"
run_entry wayland-0 seat0 status || fail "missing config status"
grep -qx 'stock status' "$T/stock.log" || fail "missing config must use stock"
printf 'backend=touch-ime\r\n' > "$T/keyboard.conf"
rm -f "$T/rt/ime-wayland-0-seat0.stock" "$T/running"
: > "$T/visible.log"; : > "$T/ime.log"; : > "$T/stock.log"
IME_DELAY=0.1 run_session wayland-0 seat0 &
spid=$!
i=0
while [ "$i" -lt 80 ] && [ ! -s "$T/visible.log" ]; do sleep 0.025; i=$((i + 1)); done
marker=$(head -n1 "$T/visible.log")
if [ -n "$marker" ] && [ "$marker" != none ]; then printf '1\n' > "$marker"; fi
wait "$spid" || fail "supervisor failed"
grep -q 'stock show' "$T/stock.log" || fail "supervisor fallback did not show stock"
[ "$(cat "$T/rt/ime-wayland-0-seat0.stock")" = "$id" ] || fail "fallback marker"
printf 'backend=stock\n' > "$T/keyboard.conf"
: > "$T/ime.log"
run_session wayland-0 seat0 || fail "session under stock failed"
! grep -q . "$T/ime.log" || fail "session started the engine under stock"
echo "keyboard script regression ok"
echo "keyboard config ok"
