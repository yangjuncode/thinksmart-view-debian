#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read-only panel and physical key observations on CD-18781Y over SSH."""
import argparse
import csv
import fcntl
import os
from pathlib import Path
import subprocess
import sys
import time


def read(path):
    return path.read_text().strip()


def transform():
    output = subprocess.check_output(['wlr-randr'], text=True, timeout=3)
    dsi = False
    for line in output.splitlines():
        if line and not line[0].isspace():
            dsi = line.split()[0] == 'DSI-1'
        if dsi and line.strip().startswith('Transform:'):
            return line.split()[-1]
    raise RuntimeError('DSI-1 transform unavailable')


def physical_buttons():
    codes = {'gpio-keys': (115, 'up'), 'pm8941_resin': (114, 'down')}
    devices = {}
    for path in Path('/sys/class/input').glob('event*/device/name'):
        name = read(path)
        if name in codes and '/virtual/' not in str(path.resolve()):
            code, label = codes[name]
            fd = os.open('/dev/input/' + path.parents[1].name, os.O_RDONLY | os.O_NONBLOCK)
            devices[label] = fd, code
    if len(devices) != 2:
        raise RuntimeError('Expected both onboard volume buttons')
    return devices


def pressed(fd, code):
    # EVIOCGKEY(16) on arm64. Query state without taking a grab or reading events.
    bitmap = bytearray(16)
    fcntl.ioctl(fd, 0x80104518, bitmap)
    return int(bool(bitmap[code // 8] & (1 << (code % 8))))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seconds', type=int, default=360)
    args = parser.parse_args()
    if args.seconds <= 0:
        parser.error('duration must be positive')
    os.environ.setdefault('XDG_RUNTIME_DIR', '/run/user/0')
    os.environ.setdefault('WAYLAND_DISPLAY', 'wayland-0')
    devices = physical_buttons()
    sensors = {read(p): p.parent for p in Path('/sys/bus/iio/devices').glob('iio:device*/name')}
    accel = sensors['bma253']
    prox = sensors['vcnl4000'] / 'in_proximity_raw'
    panel, = Path('/sys/class/drm').glob('card*-DSI-1/dpms')
    config = Path('/etc/thinksmart/rotation.conf')
    writer = csv.writer(sys.stdout, lineterminator=chr(10))
    writer.writerow(['uptime_s', 'dpms', 'counts', 'x', 'y', 'z', 'mode', 'transform', 'up', 'down'])
    start = time.monotonic()
    last_keys = None
    last_sample = last_rotation = -10
    while (now := time.monotonic()) - start < args.seconds:
        keys = tuple(pressed(*devices[k]) for k in ('up', 'down'))
        if now - last_rotation >= 1:
            angle = transform()
            last_rotation = now
        if now - last_sample >= 0.25 or keys != last_keys:
            xyz = [read(accel / f'in_accel_{axis}_raw') for axis in 'xyz']
            mode = read(config).removeprefix('mode=') if config.exists() else 'auto'
            writer.writerow([f'{now:.3f}', read(panel), round(float(read(prox)) * 16), *xyz,
                             mode, angle, *keys])
            sys.stdout.flush()
            last_keys, last_sample = keys, now
        time.sleep(0.025)


if __name__ == '__main__':
    main()
