#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run as root on an idle 81. Uses isolated input but temporarily changes the system timeout.
set -eu
saved=$(thinksmart-screen --get idle_timeout_ms)
W=$(mktemp -d)
trap 'thinksmart-screen --set idle_timeout_ms "$saved"; rm -rf "$W"' EXIT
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
wayvnc -u "$HOME/vnc" >vnc.log 2>&1 & v=$!
thinksmart-settings >shell.log 2>&1 & shell=$!
sleep 1
trap 'kill "$shell" "$v" || true' EXIT
sleep 2
python3 - <<'PY'
import socket
import struct
import subprocess
import time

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


values = [120000, 300000, 600000, 1200000, 1800000, 3600000]
for size in ('800x1280', '1280x800'):
    subprocess.run(['wlr-randr', '--output', 'HEADLESS-1', '--custom-mode', size],check=True)
    time.sleep(1)
    for index in [1,2,3,4,0,5]:
        click(int(size.split('x')[0])-80,273)
        time.sleep(.3)
        subprocess.run(['wtype','-k','Home']+['-k','Down']*index+['-k','Return'],check=True)
        time.sleep(.45)
        actual=int(subprocess.check_output(['thinksmart-screen','--get','idle_timeout_ms']))
        print(size,index,actual,flush=True)
        assert actual==values[index]
PY
sleep 1
wtype -k Tab; sleep .5
grim -t ppm -g '1150,246 78x26' selected.ppm
kill "$shell"
wait "$shell" || true
thinksmart-settings >>shell.log 2>&1 & shell=$!
sleep 3
wtype -k Tab; sleep .5
grim -t ppm -g '1150,246 78x26' reopened.ppm
cmp selected.ppm reopened.ppm
[[ $(thinksmart-screen --get idle_timeout_ms) == 3600000 ]]
echo '1 hour persisted'
touch passed
RUN
chmod +x run
timeout 65 dbus-run-session -- labwc -C "$W/config/labwc" -S "$W/run" || true
head -10 shell.log
test -f passed
