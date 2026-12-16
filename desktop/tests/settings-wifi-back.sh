#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run on 81 as root. A private labwc and D-Bus session use the installed NM service,
# but the test never invokes nmcli connect or changes a NetworkManager profile.
set -eu
W=$(mktemp -d /tmp/thinksmart-wifi-back.XXXXXX)
cd "$W"
unset WAYLAND_DISPLAY DISPLAY DBUS_SESSION_BUS_ADDRESS WAYLAND_SOCKET
export HOME=$W XDG_RUNTIME_DIR=$W XDG_CONFIG_HOME=$W/config XDG_DATA_HOME=$W/data
export XDG_DATA_DIRS=/usr/share GTK_A11Y=none GDK_BACKEND=wayland GSK_RENDERER=cairo
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1
mkdir -p config/labwc
cp /root/.config/labwc/rc.xml config/labwc/
touch config/labwc/autostart
cat >run <<'RUN'
#!/bin/bash
set -eu
wlr-randr --output HEADLESS-1 --custom-mode 800x1280
wayvnc -u "$HOME/vnc" >vnc.log 2>&1 & v=$!
/usr/local/bin/thinksmart-settings --wifi >settings.log 2>&1 & p=$!
trap 'kill "$p" "$v" 2>/dev/null || true' EXIT
sleep 8
grim -t ppm before.ppm
python3 - <<'PY'
import socket, struct, time
s=socket.socket(socket.AF_UNIX)
s.settimeout(3)
s.connect('vnc')
def read(n):
    data=s.recv(n, socket.MSG_WAITALL)
    if len(data)!=n: raise RuntimeError('WayVNC closed')
    return data
s.sendall(read(12))
if 1 not in read(read(1)[0]): raise RuntimeError('Unexpected RFB security')
s.sendall(bytes([1]))
if read(4)!=bytes(4): raise RuntimeError('RFB authentication failed')
s.sendall(bytes([1]))
h=read(24)
if struct.unpack('>HH',h[:4])!=(800,1280): raise RuntimeError('Wrong dimensions')
read(int.from_bytes(h[20:], 'big'))
for buttons in (0,1,0):
    s.sendall(struct.pack('>BBHH',5,buttons,400,360))
    time.sleep(.15)
PY
sleep 1
grim -t ppm modal.ppm
busctl --user call org.thinksmart.Settings /org/thinksmart/Navigation org.thinksmart.Navigation Back >back.txt
sleep 1
grim -t ppm after.ppm
python3 - <<'PY'
from pathlib import Path
def pixels(path):
    return Path(path).read_bytes().split(b'\n',3)[3]
a,b,c=map(pixels,('before.ppm','modal.ppm','after.ppm'))
changed_modal=sum(x!=y for x,y in zip(a,b))
changed_after=sum(x!=y for x,y in zip(a,c))
print('changed pixel channels',changed_modal,changed_after)
assert changed_modal > 10000, 'Click did not visibly open the Wi-Fi dialog'
assert changed_after < changed_modal//4, 'Back did not restore the Wi-Fi page'
assert Path('back.txt').read_text().strip().endswith('"handled"')
PY
touch passed
RUN
chmod +x run
if ! timeout 30 dbus-run-session -- labwc -C "$W/config/labwc" -S "$W/run"; then
    echo "Wi-Fi Back artifacts retained at $W" >&2
    cat settings.log >&2
    exit 1
fi
test -f "$W/passed"
echo 'Wi-Fi dialog Back handled and returned to Wi-Fi page'
rm -rf "$W"
