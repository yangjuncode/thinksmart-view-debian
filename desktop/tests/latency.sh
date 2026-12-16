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
cat >data/applications/test.desktop <<'DESK'
[Desktop Entry]
Type=Application
Name=Test probe
Exec=/usr/bin/foot --app-id=ts-life /bin/sh
DESK
cat >run <<'RUN'
#!/bin/bash
set -eu
for size in 800x1280 1280x800; do
wlr-randr --output HEADLESS-1 --custom-mode "$size"
wayvnc -u "$HOME/vnc-$size" >vnc.log 2>&1 & v=$!
trap 'kill "$v" || true' EXIT
sleep 1
python3 -u - "$size" <<'PY'
import sys
import statistics
import math
import re
import socket
import struct
import subprocess
import time
from pathlib import Path

# The temporary WayVNC server only listens on this session's private Unix socket.
def visible(region):
    frame = subprocess.check_output(['grim', '-g', region, '-t', 'ppm', '-'], timeout=3)
    pixels = frame.split(bytes([10]), 3)[3]
    return pixels.count(bytes.fromhex('101c30')) >= 100


def wait_frame(region, expected, start):
    while time.monotonic() - start < 4:
        if visible(region) == expected:
            return round((time.monotonic() - start) * 1000, 1)
    raise RuntimeError(f'No expected frame {region} {expected}')


def report(name, samples):
    p95 = sorted(samples)[math.ceil(len(samples) * .95) - 1]
    print('TIMING', name, 'median', statistics.median(samples), 'p95', p95, 'ms', samples)


def drag(points):
    for x, y, pressed in points:
        start = time.monotonic()
        s.sendall(struct.pack('>BBHH', 5, pressed, x, y))
        if (x,y,pressed) != points[-1]:
            time.sleep(.06)
    return start


header_region = '0,0 16x40'
body_region = '0,180 16x40'
def measure(size):
    global s
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(3)
    s.connect('vnc-' + size)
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
    if struct.unpack('>HH', header[:4]) != tuple(map(int, size.split("x"))):
        raise RuntimeError('Unexpected test output dimensions')
    read(int.from_bytes(header[20:], 'big'))
    starts = []
    for trial in range(5):
        wait_frame(body_region, False, time.monotonic())
        with open('shell.log', 'a') as log:
            start = time.monotonic()
            shell = subprocess.Popen(['thinksmart-shell', '--diagnostics'], stderr=log)
        starts.append(wait_frame(body_region, True, start))
        if trial < 4:
            shell.terminate()
            shell.wait(timeout=4)
    report(size + ' startup', starts)
    terminal = subprocess.Popen(['foot', '--app-id=ts-life', '/bin/sh'])
    time.sleep(1)
    drag([(4,400,0), (4,400,1), (55,400,1), (125,400,1), (125,400,0)])
    wait_frame(header_region, False, time.monotonic())
    for distance, panel, region in [(80, 4, header_region), (200, 5, body_region)]:
        opening, closing = [], []
        for _ in range(10):
            start = drag([(300,4,0), (300,4,1), (300,44,1), (300,distance,1), (300,distance,0)])
            opening.append(wait_frame(region, True, start))
            events = re.findall(r'panel=([0-9]+) app=ts-life', Path('shell.log').read_text())
            if not events or int(events[-1]) != panel:
                raise RuntimeError(events)
            time.sleep(.15)
            start = drag([(4,400,0), (4,400,1), (55,400,1), (125,400,1), (125,400,0)])
            closing.append(wait_frame(header_region, False, start))
            time.sleep(.15)
        report(f'{size} panel={panel}', opening)
        report(f'{size} dismiss={panel}', closing)
    s.close()
    for proc in (shell, terminal):
        proc.terminate()
        proc.wait(timeout=4)


measure(sys.argv[1])
PY
kill "$v"
wait "$v" || true
trap - EXIT
done
touch passed
RUN
chmod +x run
if ! timeout 120 dbus-run-session -- labwc -C "$W/config/labwc" -S "$W/run" >session.log 2>&1 ||
    [ ! -f passed ] || grep -q CRITICAL shell.log; then
    tail -n 30 session.log shell.log vnc.log >&2
    exit 1
fi
grep '^TIMING' session.log
