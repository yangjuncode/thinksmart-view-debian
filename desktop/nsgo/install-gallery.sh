#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
cd "$HOME/.local/share/applications"
test -x /opt/nsgo-gallery/gallery-nav
test -x /usr/local/bin/thinksmart-venus
entry=dev.oneo.nsgo.gallery.desktop
test ! -e "$entry"
grep -q '^Exec=.* /opt/nsgo-gallery/gallery ' nsgo-gallery.desktop
backup=$(mktemp -d /var/backups/thinksmart-gallery.XXXXXX)
cp -p nsgo-gallery.desktop "$backup/"
echo "$backup"
sed 's| /opt/nsgo-gallery/gallery | THINKSMART_GALLERY=1 /opt/nsgo-gallery/gallery-nav |' nsgo-gallery.desktop >"$backup/new"
echo 'X-ThinkSmart-Navigation=true' >>"$backup/new"
install -m644 "$backup/new" "$entry"
printf '[Desktop Entry]\nType=Application\nName=NSGo Gallery\nHidden=true\n' >nsgo-gallery.desktop
