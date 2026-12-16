#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""On an idle upright 81, verify first touch from a newly attached device."""
import fcntl
import os
from pathlib import Path
import struct
import subprocess
import time

from multitouch import emit, move, sync

os.environ.setdefault('XDG_RUNTIME_DIR', '/run/user/0')
os.environ.setdefault('WAYLAND_DISPLAY', 'wayland-0')
panel, = Path('/sys/class/drm').glob('card*-DSI-1/dpms')
if 'Transform: normal' not in subprocess.check_output(['wlr-randr'], text=True):
    raise SystemExit('Portrait required')


def check(power):
    deadline = time.monotonic() + 7
    while time.monotonic() < deadline:
        if panel.read_text().strip() == power:
            return
        time.sleep(.05)
    raise RuntimeError('Expected ' + power)


def require_stable(power, duration):
    end = time.monotonic() + duration
    while True:
        actual = panel.read_text().strip()
        if actual != power:
            raise RuntimeError(f'Expected continuous {power}, got {actual}')
        if time.monotonic() >= end:
            return
        time.sleep(.01)


def check_wake():
    deadline = time.monotonic() + 1
    while time.monotonic() < deadline and panel.read_text().strip() != 'On':
        time.sleep(.01)
    if panel.read_text().strip() != 'On':
        raise RuntimeError('First touch did not wake the display')
    require_stable("On", .5)


timeout = subprocess.check_output(['thinksmart-screen', '--get', 'idle_timeout_ms'], text=True).strip()
try:
    subprocess.run(['thinksmart-screen', '--set', 'idle_timeout_ms', '3000'], check=True)
    for trial in range(5):
        check('Off')
        time.sleep(.5)
        fd = os.open('/dev/uinput', os.O_WRONLY | os.O_NONBLOCK)
        try:
            for option, value in [(100, 1), (100, 3), (101, 330), (110, 1)]:
                fcntl.ioctl(fd, 0x40045500 + option, value)
            axes = [0] * 256
            for axis, maximum in [(0, 799), (1, 1279), (47, 4), (53, 799), (54, 1279), (57, 65535)]:
                fcntl.ioctl(fd, 0x40045567, axis)
                axes[axis] = maximum
            os.write(fd, struct.pack('80sHHHHI256i', b'TS wake test', 3, 42, 42, 1, 0, *axes))
            fcntl.ioctl(fd, 0x5501)
            require_stable('Off', .35)
            emit(fd, 1, 330, 1)
            emit(fd, 3, 47, 0)
            emit(fd, 3, 57, trial + 1)
            move(fd, 0, 320, 5)
            emit(fd, 3, 57, -1)
            emit(fd, 1, 330, 0)
            sync(fd)
            check_wake()
            print('First tap woke display', trial + 1)
        finally:
            os.close(fd)
        require_stable('On', 1)
finally:
    subprocess.run(["thinksmart-screen", "--set", "idle_timeout_ms", timeout], check=True)
