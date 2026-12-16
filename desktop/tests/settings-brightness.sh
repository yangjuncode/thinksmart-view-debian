#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run as root on the device. Keep screen.conf, daemon PID and system bus private.
set -eu
SETTINGS=$(realpath "${1:-/usr/local/bin/thinksmart-settings}")
export SETTINGS
test -x "$SETTINGS"
exec unshare --mount --propagation private bash -seu <<'NS'
mount -t tmpfs tmpfs /run
mount -t tmpfs tmpfs /etc/thinksmart
echo brightness_percent=50 >/etc/thinksmart/screen.conf
unset WAYLAND_DISPLAY WAYLAND_SOCKET DISPLAY DBUS_SESSION_BUS_ADDRESS DBUS_SYSTEM_BUS_ADDRESS
export HOME=/run/test XDG_RUNTIME_DIR=/run/test GTK_A11Y=none GDK_BACKEND=wayland GSK_RENDERER=cairo
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1 LC_ALL=C.UTF-8
mkdir -m700 "$HOME"
cd "$HOME"
mkdir labwc
cp /root/.config/labwc/rc.xml labwc/
touch labwc/autostart
sha256sum "$SETTINGS"
cat >run <<'RUN'
#!/bin/bash
set -eu
python3 -u - <<'PY'
import os
import socket
import struct
import subprocess
import time
from pathlib import Path

def brightness():
    return int(subprocess.check_output(['thinksmart-screen', '--get', 'brightness_percent']))

for size, key, expected in [('800x1280', 'End', 100), ('1280x800', 'Home', 1)]:
    subprocess.run(['wlr-randr', '--output', 'HEADLESS-1', '--custom-mode', size], check=True)
    vnc = subprocess.Popen(["wayvnc", "-u", size + ".sock"])
    app = subprocess.Popen([os.environ['SETTINGS']])
    try:
        time.sleep(2)
        assert app.poll() is None and brightness() != expected
        client = socket.socket(socket.AF_UNIX)
        client.settimeout(3)
        client.connect(size + ".sock")
        def read(n):
            data = client.recv(n, socket.MSG_WAITALL)
            if len(data) != n: raise RuntimeError('WayVNC closed')
            return data
        client.sendall(read(12))
        if 1 not in read(read(1)[0]): raise RuntimeError('Unexpected RFB security')
        client.sendall(bytes([1]))
        if read(4) != bytes(4): raise RuntimeError('RFB authentication failed')
        client.sendall(bytes([1]))
        header = read(24)
        width, height = struct.unpack('>HH', header[:4])
        assert f"{width}x{height}" == size, (width, height)
        read(int.from_bytes(header[20:], 'big'))
        x, y = (600, 190) if width == 800 else (width - 36, 190)
        for buttons in (0, 1, 0):
            client.sendall(struct.pack('>BBHH', 5, buttons, x, y))
            time.sleep(.12)
        client.close()
        time.sleep(.6)
        assert brightness() != expected
        start = time.monotonic()
        subprocess.run(['wtype', '-k', key, '-s', '60', '-M', 'alt', '-k', 'F4', '-m', 'alt'], check=True)
        assert app.wait(timeout=2) == 0
        elapsed = time.monotonic() - start
        assert elapsed < .45, elapsed
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline and brightness() != expected:
            time.sleep(.05)
        actual = brightness()
        print(size, 'exit seconds', elapsed, 'brightness', actual)
        assert actual == expected
    finally:
        vnc.terminate()
        vnc.wait(timeout=3)
        if app.poll() is None:
            app.terminate()
            app.wait(timeout=3)
Path('passed').touch()
PY
RUN
chmod +x run
timeout 25 dbus-run-session -- labwc -C "$HOME/labwc" -S "$HOME/run"
test -f passed
NS
