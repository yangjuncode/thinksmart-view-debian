#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
cd "$(dirname "$0")"
root=$(mktemp -d)
trap 'rm -r "$root"' EXIT
nm=$root/etc/NetworkManager/system-connections
units=$root/etc/systemd/system
mkdir -p "$nm" "$units/graphical.target.wants" "$root/usr/local/sbin" "$root/root/.ssh"
version=$root/etc/thinksmart-version
printf 'preseeded root password: no\npreseeded Wi-Fi profile: no\npreseeded ssh authorized keys: no\n' > "$version"
verify() { python3 -B verify-policy.py "$root" "${1:-no}" "${2:-no}" no; }
reject() {
    local output
    if output=$(verify "$@" 2>&1) || [[ $output == *dummy-marker* ]]; then
        echo "unexpected policy result at line ${BASH_LINENO[0]}" >&2
        exit 1
    fi
}
shadow=$root/etc/shadow
for lock in '!' '*' '!!' '!*'; do
    printf 'root:%s:0:0:99999:7:::\n' "$lock" > "$shadow"
    verify
done
for row in 'other:!*' 'root:' 'root:!$y$dummy-marker$dummy' 'root:$y$dummy-marker$dummy'; do
    printf '%s:0:0:99999:7:::\n' "$row" > "$shadow"
    reject
done
sed -i 's/password: no/password: yes/' "$version"
reject
verify yes
printf 'root:!*:0:0:99999:7:::\n' > "$shadow"
reject yes
sed -i 's/password: yes/password: no/' "$version"
for file in "$nm/second.nmconnection" "$nm/.hidden" "$root/usr/local/sbin/sample.pyc" "$root/root/.ssh/authorized_keys"; do
    echo dummy-marker > "$file"
    reject
    rm "$file"
done
link=$units/graphical.target.wants/thinksmart-usbsetup.service
ln -s ../thinksmart-usbsetup.service "$link"
reject
rm "$link"
printf '[Unit]\nWants=other.service thinksmart-usbsetup.service\n' > "$units/other.target"
reject
rm "$units/other.target"
verify
if [ "$(id -u)" = 0 ]; then
    sed -i 's/profile: no/profile: yes/' "$version"
    printf 'ssid=example\npsk=dummy-marker\nautoconnect-retries=0\n' > "$nm/wifi.nmconnection"
    chmod 600 "$nm/wifi.nmconnection"
    verify no yes
    touch "$nm/second.nmconnection"
    reject no yes
fi
echo 'image policy tests passed'
