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
Exec=/usr/bin/foot --app-id=ts-life python3 -u keylog.py
DESK
cat >keylog.py <<'KEYS'
import os
import tty
from pathlib import Path
tty.setraw(0)
with (Path(os.environ["HOME"]) / 'keys').open('wb', buffering=0) as out:
    while True:
        key = os.read(0, 1)
        if not key:
            break
        out.write(key)
KEYS
cat >run <<'RUN'
#!/bin/bash
set -eu
size=$1
wlr-randr --output HEADLESS-1 --custom-mode "$size"
wayvnc -u "$HOME/vnc-$size" >vnc.log 2>&1 & v=$!
thinksmart-shell --diagnostics >shell.log 2>&1 & p=$!
trap 'kill "$p" "$v" || true' EXIT
sleep 2
stdbuf -oL dbus-monitor --session "type='signal',interface='org.freedesktop.Notifications'" >events &
python3 - "$size" <<'PY'
import sys
import re
import socket
import struct
import subprocess
import time
from pathlib import Path

# The temporary WayVNC server only listens on this session's private Unix socket.
s = socket.socket(socket.AF_UNIX)
s.settimeout(3)
s.connect("vnc-" + sys.argv[1])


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
if struct.unpack('>HH', header[:4]) != tuple(map(int, sys.argv[1].split("x"))):
    raise RuntimeError('Unexpected test output dimensions')
read(int.from_bytes(header[20:], 'big'))


def click(x, y):
    for buttons in (0, 1, 0):
        s.sendall(struct.pack('>BBHH', 5, buttons, x, y))
        time.sleep(0.12)


def wait_for(panel, app):
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        events = re.findall(r'panel=([0-9]+) app=([-a-z0-9]+)', Path('shell.log').read_text())
        if events and events[-1] == (panel, app):
            time.sleep(0.4)
            return
        time.sleep(0.1)
    raise RuntimeError(f'Expected panel {panel} for {app}, got {events}')


wait_for('6', '-')
def back():
    for x, button in [(4, 0), (4, 1), (40, 1), (90, 1), (155, 1), (155, 0)]:
        s.sendall(struct.pack('>BBHH', 5, button, x, 400))
        time.sleep(.055)
    time.sleep(.35)


def call(method,*args):
    iface = 'org.freedesktop.Notifications'
    return subprocess.check_output(['busctl','--user','call',iface,'/org/freedesktop/Notifications',
                                    iface,method,*map(str,args)],text=True).strip()


def notify(index, replace=0, ms=0):
    value = call('Notify','susssasa{sv}i','test',replace,'',f'Test {index}','<b>literal</b>',
                 2,'open','Open',0,ms)
    return int(value.split()[1])


def controls():
    for y,b in [(4,0),(4,1),(50,1),(200,1),(200,0)]:
        s.sendall(struct.pack('>BBHH',5,b,350,y))
        time.sleep(.06)
    wait_for('5','ts-life')


click(120,240)
wait_for('0','ts-life')
assert 'body' in call('GetCapabilities') and 'actions' in call('GetCapabilities')
assert 'ThinkSmart Shell' in call('GetServerInformation')
controls()
first=notify(1)
assert notify(2,first)==first
time.sleep(.5)
def expect(signal, note, arg):
    limit = time.monotonic() + 3
    pattern = rf'member={signal}\s+uint32 {note}\s+{arg}(?:\s|$)'
    while time.monotonic() < limit:
        if re.search(pattern, Path('events').read_text()):
            return
        time.sleep(.05)
    raise RuntimeError(pattern)


def closed(note, reason):
    expect('NotificationClosed',note,f'uint32 {reason}')


click(320,610)
expect('ActionInvoked',first,'string "open"')
closed(first,2)
second = notify(3)
time.sleep(.25)
click(320,682)
closed(second,2)
third = notify(4)
call('CloseNotification','u',third)
closed(third,3)
expired = notify(5,ms=200)
closed(expired,1)
# A replaced notification whose old timer elapsed must remain active.
updated = notify(6,ms=500)
assert notify(7,updated)==updated
time.sleep(.7)
call('CloseNotification','u',updated)
closed(updated,3)
click(320,490)
items = [notify(i) for i in range(31)]
closed(items[0],4)
time.sleep(.5)
click(320,490)
for item in items[1:]:
    closed(item,2)
assert Path('events').read_text().count('member=NotificationClosed')==36
# DND suppresses the toolbar, but the action in the history still works.
click(30,442)
back()
wait_for('0','ts-life')
quiet = notify(8)
time.sleep(.6)
wait_for('0','ts-life')
controls()
click(320,610)
expect('ActionInvoked',quiet,'string "open"')
closed(quiet,2)
click(30,442)
back()
wait_for('0','ts-life')
loud = notify(9)
wait_for('4','ts-life')
def type_and_check(key, expected):
    subprocess.run(['wtype', key], check=True)
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        if Path('keys').read_bytes() == expected:
            return
        time.sleep(.05)
    raise RuntimeError('The foreground terminal lost focus or received an unexpected key')


type_and_check('a', b'a')
back()
wait_for('0','ts-life')
type_and_check('b', b'ab')
# Closing the toolbar must leave the notification available in history.
controls()
click(320,610)
expect('ActionInvoked',loud,'string "open"')
closed(loud,2)
back()
wait_for('0','ts-life')
timed = notify(10)
wait_for('4','ts-life')
type_and_check('c', b'abc')
time.sleep(6)
wait_for('0','ts-life')
type_and_check('d', b'abcd')
print('Notification focus and dismissal OK',sys.argv[1],flush=True)
call('CloseNotification','u',timed)
closed(timed,3)
print('Notifications OK',sys.argv[1],flush=True)
PY
touch passed
RUN
chmod +x run
for size in 800x1280 1280x800; do
    rm -f passed
    timeout 90 dbus-run-session -- labwc -C "$W/config/labwc" -S "$W/run $size" || true
    if [ ! -f passed ] || grep -Eq 'CRITICAL|ERROR' shell.log; then
        tail -n 16 shell.log events vnc.log
        exit 1
    fi
done
