#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run on the ARM64 mobile desktop as its session user. No input goes to the live session.
set -eu
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
cd "$W"
unset WAYLAND_DISPLAY DISPLAY DBUS_SESSION_BUS_ADDRESS WAYLAND_SOCKET
export HOME=$W XDG_RUNTIME_DIR=$W XDG_CONFIG_HOME=$W/config XDG_DATA_HOME=$W/data XDG_DATA_DIRS=$W/system XDG_CACHE_HOME=$W/cache XDG_CURRENT_DESKTOP=labwc:wlroots
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1 GTK_A11Y=none GDK_BACKEND=wayland GSK_RENDERER=cairo
mkdir -p config/labwc data/applications system/applications
cp "${TS_LABWC_RC:-/root/.config/labwc/rc.xml}" config/labwc/
touch config/labwc/autostart
for f in icons glib-2.0 fonts mime; do ln -s /usr/share/$f system/; done
cat >run <<'RUN'
#!/bin/bash
set -eu
wlr-randr --output HEADLESS-1 --custom-mode 800x1280
mkfifo colors
foot -o colors.alpha=1.0 sh -c 'printf "\033[?25l"; while read color; do printf "\033]11;#%s\007\033[2J" "$color"; done <colors' >foot.log 2>&1 & term=$!
exec 3>colors
paint() {
    echo "$1" >&3
    sleep .6
    grim -g '20,100 150x600' -t ppm "$2.ppm"
}
paint ff0000 red
paint 00ff00 green
if cmp -s red.ppm green.ppm; then echo 'Background unchanged'; exit 1; fi
for version in gallery gallery-nav; do
    NSGO_GALLERY_OPEN=Text THINKSMART_GALLERY=1 thinksmart-venus /opt/nsgo-gallery/"$version" --nsgo-lang=zh-Hans >gallery.log 2>&1 & app=$!
    sleep 6
    kill -0 "$app"
    for size in 800x1280 1280x800; do
        wlr-randr --output HEADLESS-1 --custom-mode "$size"
        sleep 2
        paint ff0000 a
        paint 00ff00 b
        paint ff0000 c
        python3 - "$version" "$size" <<'PY'
import sys
from pathlib import Path

def pixels(name):
    return Path(name+'.ppm').read_bytes().split(b'\n',3)[-1]

a,b,c = map(pixels,'abc')
assert len(a)==len(b)==len(c)==150*600*3
assert len(set(a))>20
changed = sum(x!=y for x,y in zip(a,b))
noise = sum(x!=y for x,y in zip(a,c))
print(*sys.argv[1:], 'changed channels',changed,'repeat difference',noise)
if sys.argv[1]=='gallery-nav':
    assert changed==noise==0
else:
    assert changed>90000 and noise==0
PY
    done
    kill "$app"
    wait "$app" || true
    for size in 800x1280 1280x800; do
        wlr-randr --output HEADLESS-1 --custom-mode "$size"
        sleep 1
        paint ff0000 d
        paint 00ff00 e
        if cmp -s d.ppm e.ppm; then exit 1; fi
    done
done
kill "$term" || true
touch passed
RUN
chmod +x run
timeout 65 dbus-run-session -- labwc -C "$W/config/labwc" -S "$W/run" || true
if ! test -f passed; then tail -n 10 foot.log gallery.log; exit 1; fi
