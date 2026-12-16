#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run as root on 81. Use only a private Wayland display and hide both launchers.
set -eu
exec unshare --mount --propagation private bash -seu <<'NS'
mount -t tmpfs tmpfs /run/user/0
mount -t tmpfs tmpfs /usr/local/bin
cd /run/user/0
chmod 700 .
export HOME=$PWD XDG_RUNTIME_DIR=$PWD WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1
unset WAYLAND_DISPLAY WAYLAND_SOCKET DISPLAY DBUS_SESSION_BUS_ADDRESS
mkdir bin labwc
ln -s /usr/bin/foot bin/foot
touch labwc/autostart
echo '<labwc_config/>' >labwc/rc.xml
cat >run <<'RUN'
#!/bin/bash
set -eu
test "$WAYLAND_DISPLAY" = wayland-0
PATH=$HOME/bin WAYLAND_DEBUG=client /usr/local/sbin/thinksmart-home.sh 2>foot.trace & pid=$!
trap 'kill "$pid" || true' EXIT
for i in {1..50}; do
    if grep -q 'xdg_toplevel.*set_app_id("foot")' foot.trace && grep -q 'wl_surface.*attach(wl_buffer' foot.trace; then
        test "$(readlink /proc/$pid/exe)" = /usr/bin/foot
        touch passed
        exit 0
    fi
    sleep .1
done
tail -10 foot.trace
exit 1
RUN
chmod +x run
timeout 15 dbus-run-session -- labwc -C "$PWD/labwc" -S "$PWD/run"
test -f passed
echo 'Home launched foot and attached a buffer'
NS
