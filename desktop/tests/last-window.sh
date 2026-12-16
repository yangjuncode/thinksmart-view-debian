#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run on the ARM64 mobile desktop as its session user. No input goes to the live session.
set -eu
W=$(mktemp -d)
cleanup() {
    status=$?
    if [ "$status" -eq 0 ]; then
        rm -rf "$W"
    else
        echo "last-window.sh artifacts retained at $W" >&2
    fi
}
trap cleanup EXIT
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
wlr-randr --output HEADLESS-1 --custom-mode 800x1280
wayvnc -u "$HOME/vnc" >vnc.log 2>&1 & v=$!
thinksmart-shell --diagnostics >shell.log 2>&1 & p=$!
trap 'kill "$p" "$v" || true' EXIT
sleep 2
# Compare the grid against a single-app baseline, excluding the clock.
grim -g '0,100 800x1100' baseline.png
kill "$p"
wait "$p" || true
sed 's/ts-life/wrong-app/;s/Test probe/Wrong entry/' data/applications/test.desktop >system/applications/test.desktop
cp system/applications/test.desktop system/applications/masked.desktop
for rule in Hidden=true NoDisplay=true 'OnlyShowIn=KDE;' 'NotShowIn=labwc;'; do
    name=$(echo "$rule" | cut -d= -f1)
    if [ "$name" = Hidden ]; then name=masked; fi
    { cat system/applications/test.desktop; echo "$rule"; } >"data/applications/$name.desktop"
done
thinksmart-shell --diagnostics >shell.log 2>&1 & p=$!
sleep 2
grim -g '0,100 800x1100' filtered.png
cmp baseline.png filtered.png
python3 - <<'PY'
import re
import signal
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


def wait_for(panel, app):
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        events = re.findall(r'panel=([0-9]+) app=([-a-zA-Z0-9.]+)', Path('shell.log').read_text())
        if events and events[-1] == (panel, app):
            time.sleep(0.4)
            return
        time.sleep(0.1)
    raise RuntimeError(f'Expected panel {panel} for {app}, got {events}')


wait_for('6', '-')
for _ in range(2):
    click(120, 240)  # only launcher in this session
    wait_for('0', 'ts-life')
    subprocess.run(['thinksmart-shell', 'show-apps'], check=True)
    wait_for('6', 'ts-life')
    click(320, 165)  # close the only recent task
    wait_for('6', '-')


def back(settle=True):
    for x, button in [(4, 0), (4, 1), (40, 1), (90, 1), (155, 1), (155, 0)]:
        s.sendall(struct.pack('>BBHH', 5, button, x, 400))
        if x == 155 and not button:
            released = time.monotonic()
        else:
            time.sleep(.055)
    if settle:
        time.sleep(.405)
    return released


# Both windows deliberately share their application ID. Check where each key lands.
reader = """
import os, sys, tty
from pathlib import Path
tty.setraw(0)
with Path(sys.argv[1]).open('wb', buffering=0) as f:
    while True:
        f.write(os.read(0, 256))
"""


def record(window, key, expected):
    subprocess.run(['wtype', key], check=True)
    time.sleep(.25)
    assert Path(window).read_text() == expected, (window, Path(window).read_bytes())


for size in ('800x1280', '1280x800'):
    subprocess.run(['wlr-randr', '--output', 'HEADLESS-1', '--custom-mode', size], check=True)
    time.sleep(.6)
    first, second = size + '-first', size + '-second'
    a = subprocess.Popen(['foot', '--app-id=pair', '--title=First', 'python3', '-c', reader, first])
    wait_for('6', 'pair')
    back()
    wait_for('0', 'pair')
    record(first, 'a', 'a')
    b = subprocess.Popen(['foot', '--app-id=pair', '--title=Second', 'python3', '-c', reader, second])
    time.sleep(1)
    record(second, 'b', 'b')
    for target, key, expected in [(first, 'c', 'ac'), (second, 'd', 'bd')]:
        back()
        wait_for('6', 'pair')
        click(460, 165)  # previous task
        wait_for('0', 'pair')
        record(target, key, expected)
    back()
    wait_for('6', 'pair')
    # FlowBox distributes space according to the title widths and output size.
    # Locate the first close button by its two background gaps above the glyphs.
    row = subprocess.check_output(['grim', '-t', 'ppm', '-g', '0,147 800x1', '-']).split(b'\n', 3)[3]
    spans = list(re.finditer(b'(?:' + re.escape(bytes.fromhex('233954')) + b'){24,}', row))
    assert len(spans) >= 2 and 30 <= len(spans[1][0]) // 3 <= 55, spans
    click((spans[1].start() + spans[1].end()) // 6, 165)
    b.wait(timeout=4)
    assert a.poll() is None
    record(first, 'e', 'ace')
    assert Path(second).read_text() == 'bd'
    a.terminate()
    a.wait(timeout=4)
    wait_for('6', '-')
    print('Same ID switching OK', size, flush=True)
subprocess.run(['wlr-randr', '--output', 'HEADLESS-1', '--custom-mode', '800x1280'], check=True)
time.sleep(.6)

# The terminal remains in insert mode across both opening and closing the task list.
vim = subprocess.Popen(['foot', 'vi', '-Nu', 'NONE', '-i', 'NONE', 'draft'])
time.sleep(1)
back()
wait_for('0', 'foot')
subprocess.run(['wtype', 'ibefore'], check=True)
back()
wait_for('6', 'foot')
back()
wait_for('0', 'foot')
subprocess.run(['wtype', 'after', '-k', 'Escape', ':wq', '-k', 'Return'], check=True)
assert vim.wait(timeout=4) == 0
assert Path('draft').read_text() == 'beforeafter\n'
wait_for('6', '-')
print('Vim insert mode preserved')

# Capture terminal key sequences under test app IDs. No browser profile is used.
probe = """
import os, tty, time, select
from pathlib import Path
tty.setraw(0)
Path('ready').touch()
keys = bytearray()
while select.select([0], [], [], 12)[0]:
    keys.extend(os.read(0, 256))
    if keys == b'a':
        Path('received').write_text(str(time.monotonic()))
    if keys.endswith(b'z'):
        break
Path('keys').write_bytes(keys)
"""
for app in ('firefox', 'firefox-esr', 'chromium', 'chromium-browser', 'unknown-client', 'flutter-test'):
    Path('ready').unlink(missing_ok=True)
    Path('keys').unlink(missing_ok=True)
    client = subprocess.Popen(['foot', '--app-id=' + app, 'python3', '-c', probe])
    wait_for('6', app)
    assert Path('ready').exists()
    back()
    wait_for('0', app)
    back()
    browser = app in ('firefox', 'firefox-esr', 'chromium', 'chromium-browser')
    if not browser:
        wait_for('6', app)
        back()
    wait_for('0', app)
    subprocess.run(['wtype', 'z'], check=True)
    assert client.wait(timeout=4) == 0
    keys = Path('keys').read_bytes()
    assert keys == (b'\x1b[1;3Dz' if browser else b'z'), (app, keys)
    wait_for('6', '-')
    print(app, 'key routing OK')

# Pause only our private Settings instance. Confirm the Back call really went
# out before measuring the timeout or transferring focus to another client.
def wait_until(check, limit):
    deadline = time.monotonic() + limit
    while time.monotonic() < deadline:
        if check():
            return time.monotonic()
        time.sleep(.005)
    raise RuntimeError('Timed out waiting for navigation event')


with open('calls', 'w') as log:
    monitor = subprocess.Popen(['stdbuf', '-oL', 'dbus-monitor', '--session',
                                "type='method_call',interface='org.thinksmart.Navigation',member='Back'"], stdout=log)
Path('ready').unlink(missing_ok=True)
Path('keys').unlink(missing_ok=True)
target = subprocess.Popen(['foot', 'python3', '-c', probe])
wait_until(Path('ready').exists, 2)
wait_for('6', 'foot')
settings = subprocess.Popen(['thinksmart-settings'])
try:
    wait_for('6', 'org.thinksmart.Settings')
    back()
    wait_for('0', 'org.thinksmart.Settings')
    settings.send_signal(signal.SIGSTOP)
    for switch in (False, True):
        offset = Path('shell.log').stat().st_size
        calls = Path('calls').stat().st_size
        released = back(settle=False)
        wait_until(lambda: b'member=Back' in Path('calls').read_bytes()[calls:], .2)
        def opened():
            return b'panel=6 ' in Path('shell.log').read_bytes()[offset:]
        if not switch:
            elapsed = wait_until(opened, 1) - released
            assert .28 <= elapsed < .9, elapsed
            print('Navigation timeout OK', elapsed, flush=True)
            back()
            wait_for('0', 'org.thinksmart.Settings')
        else:
            subprocess.run(['wtype', '-M', 'alt', '-k', 'Tab', '-m', 'alt'], check=True)
            subprocess.run(['wtype', 'a'], check=True)
            time.sleep(.6)
            focused = float(Path('received').read_text()) - released
            assert 0 < focused < .3, focused
            settings.send_signal(signal.SIGCONT)
            subprocess.run(['busctl', '--user', '--timeout=2', 'call', 'org.thinksmart.Settings',
                            '/org/thinksmart/Navigation', 'org.freedesktop.DBus.Peer', 'Ping'], check=True)
            time.sleep(.3)
            assert not opened()
            subprocess.run(['wtype', 'z'], check=True)
            assert target.wait(timeout=1) == 0
            assert Path('keys').read_bytes() == b'az'
            print('Navigation focus switch OK', focused, flush=True)
finally:
    settings.send_signal(signal.SIGCONT)
    settings.terminate()
    settings.wait(timeout=4)
    monitor.terminate()
    monitor.wait(timeout=4)
wait_for('6', '-')

# Optional real browser check, with a fresh profile and local pages only.
import os
if browser_path := os.environ.get('TS_BROWSER'):
    profile = Path('browser-profile').resolve()
    profile.mkdir()
    (profile / 'user.js').write_text('''
user_pref("browser.shell.checkDefaultBrowser", false);
user_pref("browser.startup.homepage_override.mstone", "ignore");
user_pref("browser.aboutwelcome.enabled", false);
user_pref("browser.tabs.warnOnClose", false);
user_pref("datareporting.policy.dataSubmissionPolicyBypassNotification", true);
''')
    for page, color in [('first', '00cc66'), ('second', 'cc0066')]:
        Path(page + '.html').write_text(f'<body style="background:#{color}">'
            '<a href="second.html" style="position:fixed;inset:0"></a></body>')

    def page_visible(color):
        limit = time.monotonic() + 20
        while time.monotonic() < limit:
            assert proc.poll() is None, 'Browser exited'
            pixels = subprocess.check_output(['grim', '-t', 'ppm', '-g', '300,600 100x100', '-'])
            if pixels.count(bytes.fromhex(color)) > 9500:
                return
            time.sleep(.4)
        raise RuntimeError(('Missing page', color, pixels[-3:].hex()))

    url = Path('first.html').resolve().as_uri()
    if 'chromium' in Path(browser_path).name:
        command = [browser_path, '--ozone-platform=wayland', '--no-first-run',
                   '--no-default-browser-check', '--disable-background-networking',
                   '--disable-gpu', f'--user-data-dir={profile}', url]
    else:
        command = [browser_path, '--no-remote', '--profile', str(profile), url]
    proc = subprocess.Popen(command, env=dict(os.environ, MOZ_ENABLE_WAYLAND='1'))
    try:
        limit = time.monotonic() + 25
        while not re.search(r'panel=6 app=[^-]', Path('shell.log').read_text().splitlines()[-1]):
            if proc.poll() is not None or time.monotonic() > limit:
                raise RuntimeError('Browser did not open')
            time.sleep(.25)
        back()  # dismiss the launcher
        page_visible('00cc66')
        for width, height in [(800, 1280), (1280, 800)]:
            subprocess.run(['wlr-randr', '--output', 'HEADLESS-1', '--custom-mode', f'{width}x{height}'], check=True)
            time.sleep(1)
            click(350, 500)
            page_visible('cc0066')
            back()
            page_visible('00cc66')
            print('Browser history OK', width, height, flush=True)
    finally:
        proc.terminate()
        proc.wait(timeout=8)
PY
touch passed
RUN
chmod +x run
if ! timeout 145 dbus-run-session -- labwc -C "$W/config/labwc" -S "$W/run" >session.log 2>&1 ||
    [ ! -f passed ] || grep -Eq 'rotation failed|CRITICAL' shell.log; then
    cat session.log shell.log vnc.log >&2
    exit 1
fi
grep 'panel=' shell.log
grep -E 'Same ID switching OK|insert mode preserved|key routing OK|Browser history OK|Navigation .* OK' session.log
