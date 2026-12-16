#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# On an ARM64 test device, run one copy per preset as root in a private mount namespace.
set -euo pipefail
presence=0
case "$1" in
    presence) seconds=120; presence=1;;
    2|5|10|20|30|60) seconds=$((60 * $1));;
    smoke) seconds=8;;
    *) exit 2;;
esac
exec unshare --mount --propagation private bash -seu -- "$seconds" "$presence" <<'NS'
seconds=$1
export presence=$2
limit=$((seconds+30))
if ((presence)); then
    mount -t tmpfs tmpfs /sys/bus/iio/devices
    sensor=/sys/bus/iio/devices/iio:device0
    mkdir "$sensor"
    echo vcnl4000 >"$sensor/name"
    echo 2.625 >"$sensor/in_proximity_raw"
    limit=$((3*seconds+30))
fi
mount -t tmpfs tmpfs /run
mount -t tmpfs tmpfs /dev/input
mount -t tmpfs tmpfs /etc/thinksmart
mount -t tmpfs tmpfs /sys/class/backlight
mkdir /sys/class/backlight/backlight
echo 4095 >/sys/class/backlight/backlight/max_brightness
echo 0 >/sys/class/backlight/backlight/brightness
printf 'idle_timeout_ms=%d\nproximity_enabled=%d\nblank_mode=dpms\n' "$((seconds*1000))" "$presence" >/etc/thinksmart/screen.conf
unset WAYLAND_DISPLAY WAYLAND_SOCKET DISPLAY DBUS_SESSION_BUS_ADDRESS
export XDG_RUNTIME_DIR=/run/test HOME=/run/test WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=pixman seconds
mkdir -m700 /run/test
cd /run/test
mkdir labwc
touch labwc/autostart
echo '<labwc_config/>' >labwc/rc.xml
cat >run <<'RUN'
#!/bin/bash
set -eu
wlr-randr --output HEADLESS-1 --custom-mode 320x240
sleep 1
python3 -u - <<'PY'
import hashlib, os, re, subprocess, time
from pathlib import Path
seconds = int(os.environ['seconds'])
assert int(subprocess.check_output(['thinksmart-screen','--get','idle_timeout_ms'])) == seconds*1000
trace = Path('power.trace')
with trace.open('wb') as log:
    daemon = subprocess.Popen(['thinksmart-screen','--debug','--display',os.environ['WAYLAND_DISPLAY']],
                              stderr=log, env=dict(os.environ, WAYLAND_DEBUG='client'))


def modes():
    assert daemon.poll() is None
    return re.findall(r'zwlr_output_power_v1#[0-9]+[.]mode[(]([01])[)]',trace.read_text())


def check_presence():
    raw = Path('/sys/bus/iio/devices/iio:device0/in_proximity_raw')

    def set_counts(counts):
        temp = raw.with_suffix('.tmp')
        temp.write_text(f'{counts / 16}\n')
        temp.replace(raw)
        return time.monotonic()

    def wait_for(expected, start, limit):
        while time.monotonic() - start < limit:
            if modes() == list(expected):
                return time.monotonic() - start
            time.sleep(.05)
        raise RuntimeError(trace.read_text())

    set_counts(54)
    time.sleep(2)
    assert modes() == list('10')
    print('Wake at 55', wait_for('101', set_counts(55), 3))
    time.sleep(seconds + 2)
    assert modes() == list('101')
    print('Held near', seconds + 2)
    # Inside the hysteresis band the previous near state must persist.
    set_counts(43)
    time.sleep(4)
    elapsed = wait_for('1010', set_counts(42), seconds + 4)
    print('Off after leaving', elapsed)
    assert elapsed >= seconds - .25


def shift():
    subprocess.run(['wtype','-k','Shift_L'],check=True)
    return time.monotonic()


try:
    time.sleep(1)
    with open(f'/proc/{daemon.pid}/exe', 'rb') as exe:
        print('Daemon', hashlib.file_digest(exe, 'sha256').hexdigest())
    assert modes() == ['1']
    start = shift()
    print('Started',seconds, time.time())
    time.sleep(seconds - 1)
    assert modes() == ['1'], trace.read_text()
    while time.monotonic() - start < seconds + 5:
        if modes() == ['1','0']:
            elapsed = time.monotonic() - start
            print('Off', elapsed)
            assert elapsed >= seconds - .25
            break
        time.sleep(.1)
    else:
        raise RuntimeError(trace.read_text())
    if int(os.environ['presence']):
        check_presence()
        Path('passed').touch()
        raise SystemExit(0)
    # A change while asleep should neither wake the panel nor swallow the next key.
    new_ms = '120000' if seconds == 3600 else '3600000'
    subprocess.run(['thinksmart-screen','--set','idle_timeout_ms',new_ms],check=True)
    time.sleep(.5)
    assert modes() == ['1','0']
    shift()
    time.sleep(1)
    assert modes() == ['1','0','1'], trace.read_text()
    assert f', {new_ms}, wl_seat' in trace.read_text()
    if seconds == 8:
        time.sleep(8)
        assert modes() == ['1','0','1']
    Path('passed').touch()
finally:
    daemon.terminate()
    daemon.wait(timeout=5)
PY
RUN
chmod +x run
timeout "$limit" dbus-run-session -- labwc -C "$HOME/labwc" -S "$HOME/run"
test -f passed
echo "PASS $seconds seconds"
NS
