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
cp /root/.local/share/applications/dev.oneo.nsgo.gallery.desktop data/applications/
cat >run <<'RUN'
#!/bin/bash
set -eu
wlr-randr --output HEADLESS-1 --custom-mode 800x1280
wayvnc -u "$HOME/vnc" >vnc.log 2>&1 & v=$!
NSGO_GALLERY_OPEN=Text thinksmart-shell --diagnostics >shell.log 2>&1 & shell=$!
sleep 1
trap 'kill "$shell" "$v" || true' EXIT
sleep 5
python3 - <<'PY'
import re
import socket
import struct
import subprocess
import time
from pathlib import Path

# The temporary WayVNC server only listens on this session's private Unix socket.
s = socket.socket(socket.AF_UNIX)
s.settimeout(3)
s.connect('vnc')


def read(n):
    buf = s.recv(n, socket.MSG_WAITALL)
    if len(buf) != n:
        raise RuntimeError('WayVNC closed the test session')
    return buf


s.sendall(read(12))
if 1 not in read(read(1)[0]):
    raise RuntimeError('Unexpected test server configuration')
s.sendall(bytes([1]))
if read(4) != bytes(4):
    raise RuntimeError('WayVNC rejected the local test client')
s.sendall(bytes([1]))
header = read(24)
if struct.unpack('>HH', header[:4]) != (800, 1280):
    raise RuntimeError('Unexpected test output dimensions')
read(int.from_bytes(header[20:], 'big'))


def click(x, y):
    for buttons in (0, 1, 0):
        s.sendall(struct.pack('>BBHH', 5, buttons, x, y))
        time.sleep(0.12)


def back():
    for x, button in [(4,0),(4,1),(40,1),(100,1),(150,1),(150,0)]:
        s.sendall(struct.pack('>BBHH',5,button,x,400))
        time.sleep(.06)
    time.sleep(1)


def panel():
    return re.findall(r'panel=(\d+) app=dev.oneo.nsgo.gallery', Path('shell.log').read_text())[-1]


click(120,240)
time.sleep(6)
owner = subprocess.check_output(['busctl','--user','call','org.freedesktop.DBus','/org/freedesktop/DBus','org.freedesktop.DBus','GetConnectionUnixProcessID','s','dev.oneo.nsgo.gallery'], text=True).split()[1]
proc=Path('/proc') / owner
assert (proc/'exe').resolve()==Path('/opt/nsgo-gallery/gallery-nav')
assert b'thinksmart-venus/plugins' in (proc/'environ').read_bytes()
if panel() == '6':
    back()
for size in ('800x1280','1280x800'):
    subprocess.run(['wlr-randr','--output','HEADLESS-1','--custom-mode',size],check=True)
    time.sleep(2)
    click(350,600)
    subprocess.run(['wtype','-M','ctrl','-k','comma','-m','ctrl'], check=True)
    time.sleep(2)
    back()
    assert panel() == '0'
    back()
    assert panel() == '6'
    back()
    assert panel() == '0'
    print('Back OK',size)
PY
touch passed
RUN
chmod +x run
timeout 60 dbus-run-session -- labwc -C "$W/config/labwc" -S "$W/run" || true
tail -25 shell.log
test -f passed
