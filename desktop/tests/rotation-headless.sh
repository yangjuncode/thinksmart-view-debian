#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run as root on the ARM64 device. The test-only GDK connector stub is built
# with clang --target=aarch64-linux-gnu -shared -fPIC -nostdlib -fuse-ld=lld.
set -eu
exec unshare --mount --propagation private bash -seu -- "$(realpath "$1")" <<'NS'
export STUB=$1
export ROUNDS=${ROUNDS:-1}
[[ $ROUNDS == 1 || $ROUNDS == 30 ]]
test -r "$STUB"
mount -t tmpfs tmpfs /sys/bus/iio/devices
mount -t tmpfs tmpfs /etc/thinksmart
export sensor=/sys/bus/iio/devices/iio:device0
mkdir "$sensor"
echo bma253 >"$sensor/name"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
unset WAYLAND_DISPLAY DISPLAY DBUS_SESSION_BUS_ADDRESS WAYLAND_SOCKET
export HOME=$work XDG_RUNTIME_DIR=$work XDG_CONFIG_HOME=$work/config XDG_DATA_HOME=$work/data XDG_CACHE_HOME=$work/cache
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1 GTK_A11Y=none GDK_BACKEND=wayland GSK_RENDERER=cairo
mkdir labwc
touch labwc/autostart
cp /root/.config/labwc/rc.xml labwc/rc.xml
cat >wlr-randr <<'RANDR'
#!/bin/bash
set -eu
[[ $1 == --output && $2 == DSI-1 && $3 == --transform ]]
echo "$4" >>"$HOME/requests"
exec /usr/bin/wlr-randr --output HEADLESS-1 --transform "$4"
RANDR
cat >run <<'RUN'
#!/bin/bash
set -eu
wlr-randr --output HEADLESS-1 --custom-mode 800x1280
python3 -u - <<'PY'
import os, re, socket, struct, subprocess, time
from pathlib import Path

sensor = Path(os.environ['sensor'])
config = Path('/etc/thinksmart/rotation.conf')
requests = Path('requests')
requests.touch()

def pose(x, y, z):
    for axis, value in zip('xyz', (x, y, z)):
        (sensor / f'in_accel_{axis}_raw').write_text(str(value))

def gestures(width, height):
    # Reconnect after each rotation so the client sees current logical coordinates.
    endpoint = 'vnc'
    Path(endpoint).unlink(missing_ok=True)
    server = subprocess.Popen(['wayvnc', '-u', str(Path(endpoint).resolve())], stderr=subprocess.DEVNULL)
    try:
        with socket.socket(socket.AF_UNIX) as s:
            s.settimeout(3)
            for _ in range(60):
                if Path(endpoint).exists():
                    break
                time.sleep(.05)
            s.connect(endpoint)

            def read(n):
                data = s.recv(n, socket.MSG_WAITALL)
                if len(data) != n:
                    raise RuntimeError('Short WayVNC response')
                return data

            s.sendall(read(12))
            assert 1 in read(read(1)[0])
            s.sendall(bytes([1]))
            assert read(4) == bytes(4)
            s.sendall(bytes([1]))
            header = read(24)
            assert struct.unpack('>HH', header[:4]) == (width, height), header
            read(int.from_bytes(header[20:], 'big'))
            # Wait for the newly added pointer to reach the application before pressing.
            offset = Path('foot.log').stat().st_size
            for i in range(30):
                s.sendall(struct.pack('>BBHH', 5, 0, 301+i, 300))
                time.sleep(.05)
                if re.search(rb'wl_pointer#[0-9]+[.](enter|motion)[(]', Path('foot.log').read_bytes()[offset:]):
                    break
            else:
                raise RuntimeError('No pointer motion after WayVNC connected')

            def drag(x, y, dx, dy):
                for down, step in [(0,0), (1,0), (1,1), (1,2), (0,2)]:
                    s.sendall(struct.pack('>BBHH', 5, down, x+dx*step//2, y+dy*step//2))
                    time.sleep(.06)
                time.sleep(.25)

            def panels():
                return re.findall('panel=([0-9]+) app=foot', Path('shell.log').read_text())

            def presses():
                return len(re.findall(r'wl_pointer#[0-9]+[.]button[(][^)]*, 272, 1[)]', Path('foot.log').read_text()))

            def passthrough(panel):
                # Start exactly on the first reserved pixel and drag into the panel.
                for x, y, dx, dy in [(width-12, 400, -110, 0), (400, height-18, 0, -110),
                                     (width-4, 4, 0, 100), (4, height-4, 140, 0),
                                     (width-4, height-4, -90, -90)]:
                    history = panels()
                    assert history[-1] == panel, history
                    offset = Path('foot.log').stat().st_size
                    drag(x, y, dx, dy)
                    trace = Path('foot.log').read_bytes()[offset:]
                    buttons = re.findall(rb'wl_pointer#[0-9]+[.]button[(][^)]*, 272, ([01])[)]', trace)
                    assert buttons == [b'1', b'0'] and panels() == history, (panel, x, y, buttons, panels())
                print('Passthrough OK', panel)

            rounds = int(os.environ['ROUNDS'])
            for i, (distance, panel) in enumerate([(80, '4'), (200, '5')] * rounds):
                before = presses()
                drag(300, 4, 0, distance)
                if panels()[-1] != panel:
                    print([l for l in Path('foot.log').read_text().splitlines() if 'wl_pointer#' in l][-16:])
                    print(Path('shell.log').read_text()[-500:])
                assert panels()[-1] == panel, panels()
                assert presses() == before
                if i < 2:
                    passthrough(panel)
                before = presses()
                drag(4, 400, 140, 0)
                assert panels()[-1] == '0', panels()
                assert presses() == before
            passthrough('0')
            subprocess.run(['thinksmart-shell', 'show-apps'], check=True)
            time.sleep(.5)
            passthrough('6')
            drag(4, 400, 140, 0)
            assert panels()[-1] == '0', panels()
            print('Edge routing OK', width, height, 'short/long', rounds, 'back', rounds*2)
    finally:
        server.terminate()
        server.wait(timeout=4)

def verify(angle, events):
    info = subprocess.check_output(['wlr-randr'], text=True)
    assert f'Transform: {angle}' in map(str.strip, info.splitlines()), info
    png = subprocess.check_output(['grim', '-'])
    size = struct.unpack('>II', png[16:24])
    assert size == ((1280,800) if angle in ('90','270') else (800,1280)), size
    trace = Path('foot.log').read_text()
    sizes = re.findall(r'xdg_toplevel#[0-9]+[.]configure[(]([0-9]+), ([0-9]+),', trace)
    assert sizes and tuple(map(int, sizes[-1])) == size, sizes
    assert requests.read_text().split() == events, requests.read_text()
    print(angle, size, events)
    return size

with open('foot.log', 'wb') as log:
    app = subprocess.Popen(['foot', 'sleep', '460'], stderr=log, env=dict(os.environ, WAYLAND_DEBUG='client'))
for mode, expected in [(None, 'normal'), ('portrait','normal'), ('landscape','90'), ('auto','270')]:
    if mode:
        config.write_text(f'mode={mode}\n')
    pose(*((0, -512, 0) if not mode else (-512, 0, 0)))
    requests.write_text('')
    env = dict(os.environ, LD_PRELOAD=os.environ['STUB'], PATH=os.getcwd()+':'+os.environ['PATH'])
    with open('shell.log', 'wb') as log:
        shell = subprocess.Popen(['thinksmart-shell', '--diagnostics'], env=env, stderr=log)
    try:
        time.sleep(2)
        print('mode',mode)
        events = [expected]
        verify(expected, events)
        if mode is None:
            for xyz, angle in [((512,0,0),'90'), ((0,0,512),None), ((360,355,5),None),
                               ((0,512,0),'180'), ((-512,0,0),'270'), ((0,-512,0),'normal')]:
                pose(*xyz)
                time.sleep(1.4)
                if angle:
                    events.append(angle)
                size = verify(events[-1], events)
                if angle:
                    gestures(*size)
        else:
            pose(0,512,0)
            time.sleep(1.4)
            if mode == 'auto':
                events.append('180')
            verify(events[-1], events)
        assert shell.poll() is None and app.poll() is None
    finally:
        shell.terminate()
        shell.wait(timeout=4)
app.terminate()
app.wait(timeout=4)
Path('passed').touch()
PY
RUN
chmod +x run wlr-randr
timeout 450 dbus-run-session -- labwc -C "$work/labwc" -S "$work/run"
test -f passed
echo 'Rotation OK'
NS
