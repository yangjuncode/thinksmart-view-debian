#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
# Guarded test of the Wi-Fi setup (thinksmart-setup) on a device that has a saved Wi-Fi network, run from the build
# machine by a person who is next to the device with a phone or a computer:
#
#   image/tools/setup-device-test.sh root@<device> [minutes] --i-am-at-the-device
#
# The access point has its own interface (ap0), so the device stays on its Wi-Fi and this ssh connection should stay
# too: check it, that is part of the test. Nothing is installed: the program, its page and the list of applications go
# to /run/thinksmart-setup-test (memory) and run as the transient unit thinksmart-setup-test.
# BEFORE that, a watchdog independent of the program is scheduled in systemd (transient timers, gone at reboot):
#   after <minutes> (default 10, 2-30): stop the test, remove the access point, ap0 and the firewall rules, and bring
#     the saved connection back if the device is not connected;
#   5 minutes later: if wlan0 is still not connected, reboot (the saved profile connects at boot).
# The code for the page is printed here before the access point starts (the screen may belong to an application).
#
# Joining a network from the page saves a new profile on the device and deletes older profiles of the same network
# name (the fixed MAC of the old profile is kept): to try it, choose the network the device already uses. The last step
# is real: a login that is not skipped makes that user, host name and time zone are changed if they were edited, and a
# ticked application is installed if the device has thinksmart-app-install.service (do not tick it otherwise), with the
# device's own thinksmart-app-install: that of v0.6-rc2 or before does not know release candidates ("not an application of
# this image").
# Needs on the device: NetworkManager, python3, iw, ip, nft, dnsmasq (package dnsmasq-base); qrencode for the QR code.
set -eu

usage() { echo "usage: $0 root@<device> [minutes] --i-am-at-the-device" >&2; exit 2; }
TARGET=; MIN=10; OK=0
for a in "$@"; do
    case "$a" in
        --i-am-at-the-device) OK=1 ;;
        [0-9]|[0-9][0-9]) MIN=${a#0} ;;     # 08, 09: not octal numbers
        -*) usage ;;
        *) [ -z "$TARGET" ] && TARGET=$a || usage ;;
    esac
done
[ -n "$TARGET" ] || usage
[ "$OK" = 1 ] || { echo "Refusing: this opens an access point on the device for up to $MIN minutes, and its Wi-Fi may drop if that goes wrong. Add --i-am-at-the-device." >&2; exit 2; }
[ "$MIN" -ge 2 ] && [ "$MIN" -le 30 ] || { echo "minutes: 2 to 30" >&2; exit 2; }
REPO=$(cd "$(dirname "$0")/../.." && pwd)
SRC=$REPO/image/rootfs
FILES="usr/local/sbin/thinksmart-setup usr/local/sbin/thinksmart-app-install usr/local/share/thinksmart-setup/index.html etc/thinksmart-setup/apps.d"
for f in $FILES; do
    [ -s "$SRC/$f" ] || { echo "missing $SRC/$f" >&2; exit 1; }
done
D=/run/thinksmart-setup-test

echo "== checks on the device (read only)"
# shellcheck disable=SC2087
INFO=$(ssh -o ConnectTimeout=10 "$TARGET" sh -s <<'EOF'
set -u
fail() { echo "FAIL $*"; exit 1; }
for c in nmcli iw ip nft python3 systemd-run; do command -v $c >/dev/null || fail "no $c"; done
command -v dnsmasq >/dev/null || fail "no dnsmasq: NetworkManager's shared mode needs it (apt install --no-install-recommends dnsmasq-base; ask first)"
systemctl is-active -q thinksmart-setup thinksmart-setup-test && fail "a Wi-Fi setup is already running"
[ -e /sys/class/net/ap0 ] && fail "there already is an interface ap0 (left by an earlier run? iw dev ap0 del)"
iface=$(nmcli -t -f DEVICE,TYPE device | awk -F: '$2 == "wifi" {print $1; exit}')
[ -n "$iface" ] || fail "no Wi-Fi device"
[ "$(nmcli -g GENERAL.STATE device show "$iface" | cut -d' ' -f1)" = 100 ] || fail "$iface is not connected"
uuid=$(nmcli -g GENERAL.CON-UUID device show "$iface")
[ -n "$uuid" ] || fail "no active connection on $iface"
[ "$(nmcli -g 802-11-wireless.mode connection show "$uuid")" != ap ] || fail "the active connection is an access point"
echo "IFACE=$iface"
echo "UUID=$uuid"
echo "SUFFIX=$(tr -d ':' < "/sys/class/net/$iface/address" | tail -c 7)"
command -v qrencode >/dev/null && echo "QR=yes" || echo "QR=no"
EOF
) || { echo "$INFO" | grep FAIL >&2 || echo "ssh failed" >&2; exit 1; }
IFACE=$(echo "$INFO" | sed -n 's/^IFACE=//p')
UUID=$(echo "$INFO" | sed -n 's/^UUID=//p')
SUFFIX=$(echo "$INFO" | sed -n 's/^SUFFIX=//p')
echo "   Wi-Fi $IFACE, saved connection $UUID, QR code on the screen: $(echo "$INFO" | sed -n 's/^QR=//p')"
CODE=$(python3 -c 'import secrets; print(f"{secrets.randbelow(10**6):06d}")')

echo "== copying the program to $D (memory) and scheduling the watchdog ($MIN min, reboot $((MIN + 5)) min if still offline)"
# shellcheck disable=SC2086
tar -C "$SRC" -cf - $FILES |
    ssh "$TARGET" "rm -rf $D && mkdir -m 711 $D && tar -C $D -xf - && umask 077 && echo $CODE > $D/code"
# shellcheck disable=SC2087
ssh "$TARGET" sh -s <<EOF
set -eu
cat > $D/restore.sh <<'R'
#!/bin/sh
# watchdog of image/tools/setup-device-test.sh: no access point left, and the Wi-Fi connected, whatever the test did
systemctl stop thinksmart-setup-test 2>/dev/null
THINKSMART_SETUP_SHARE=$D/usr/local/share/thinksmart-setup python3 -B $D/usr/local/sbin/thinksmart-setup cleanup
case "\$(nmcli -g GENERAL.STATE device show $IFACE)" in 100*) echo "already connected"; exit 0 ;; esac
nmcli --wait 60 connection up uuid $UUID || nmcli --wait 60 device connect $IFACE
R
cat > $D/last-resort.sh <<'R'
#!/bin/sh
# watchdog, second stage: still offline 5 minutes after the restore: reboot (the saved profile connects at boot)
case "\$(nmcli -g GENERAL.STATE device show $IFACE)" in 100*) exit 0 ;; esac
echo "still not connected: rebooting"
systemctl reboot
R
chmod 700 $D/restore.sh $D/last-resort.sh
systemd-run --quiet --unit=thinksmart-setup-test-restore --on-active=${MIN}min /bin/sh $D/restore.sh
systemd-run --quiet --unit=thinksmart-setup-test-reboot --on-active=$((MIN + 5))min /bin/sh $D/last-resort.sh
systemctl list-timers --no-pager 'thinksmart-setup-test-*' | head -n 4
EOF

cat <<EOF

== starting the setup network (about 20 s); this ssh connection should stay
   Join  thinksmart-setup-$SUFFIX  (open network), open  http://10.42.0.1/
   Code: $CODE
   Watch: the screen (if no application holds it); ssh still answering while the setup network is up; a wrong Wi-Fi
   password: the page must stay and say so (about 30 s); then the right one; reload the page in the middle.
   After $MIN minutes the test is stopped and the Wi-Fi checked (log: journalctl -u thinksmart-setup-test
   -u thinksmart-setup-test-restore). To stop the timers early: systemctl stop thinksmart-setup-test-restore.timer
   thinksmart-setup-test-reboot.timer
EOF
# ssh joins its arguments into one command line for the remote shell: quote each one
SHARE=$D/usr/local/share/thinksmart-setup
PROG=$D/usr/local/sbin/thinksmart-setup
# a failed unit of an earlier run would make systemd-run refuse the name
ssh "$TARGET" "systemctl reset-failed 'thinksmart-setup-test*' 2>/dev/null; true"
ssh "$TARGET" "$(printf '%q ' systemd-run --quiet --no-block --unit=thinksmart-setup-test \
    -p RuntimeDirectory=thinksmart-setup \
    -p "ExecStopPost=/usr/bin/env THINKSMART_SETUP_SHARE=$SHARE /usr/bin/python3 -B $PROG cleanup" \
    -E "THINKSMART_SETUP_SHARE=$SHARE" -E "THINKSMART_APPS_DIR=$D/etc/thinksmart-setup/apps.d" \
    -E "THINKSMART_APP_INSTALL=$D/usr/local/sbin/thinksmart-app-install" /usr/bin/python3 -B "$PROG" run --initial-code-file "$D/code")" || true
