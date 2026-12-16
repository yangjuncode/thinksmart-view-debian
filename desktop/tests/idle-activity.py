#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Shorten timeout temporarily on an unattended upright 81, restore on exit."""
import fcntl
import os
from pathlib import Path
import struct
import subprocess
import time

from multitouch import emit, move, sync, output

os.environ.update(XDG_RUNTIME_DIR='/run/user/0', WAYLAND_DISPLAY='wayland-0')
panel, = Path('/sys/class/drm').glob('card*-DSI-1/dpms')
assert 'Transform: normal' in output('wlr-randr')
assert output('thinksmart-screen', '--get', 'proximity_enabled') == '1'
keys = ('idle_timeout_ms', 'proximity_enter_raw', 'proximity_exit_raw')
original = {k: output('thinksmart-screen', '--get', k) for k in keys}


def configure(**values):
    output('thinksmart-screen', *(item for k, v in values.items() for item in ('--set', k, str(v))))


def rotate(angle):
    output('wlr-randr', '--output', 'DSI-1', '--transform', angle)


def check(expected):
    actual = panel.read_text().strip()
    if actual != expected:
        raise RuntimeError(f'Expected {expected}, got {actual}')


def pointer(touch):
    fd = os.open('/dev/uinput', os.O_WRONLY | os.O_NONBLOCK)
    try:
        events = [(100, 1), (100, 3), (101, 330), (110, 1)] if touch else [
            (100, 1), (101, 272), (100, 2), (102, 0), (102, 1)]
        for option, value in events:
            fcntl.ioctl(fd, 0x40045500 + option, value)
        axes = [0] * 256
        if touch:
            for axis, maximum in [(0,799),(1,1279),(47,4),(53,799),(54,1279),(57,65535)]:
                fcntl.ioctl(fd, 0x40045567, axis)
                axes[axis] = maximum
        os.write(fd, struct.pack('80sHHHHI256i', b'TS idle test', 3, 42, 42, 1, 0, *axes))
        fcntl.ioctl(fd, 0x5501)
        time.sleep(.45)
        if touch:
            emit(fd, 1, 330, 1)
            emit(fd, 3, 57, 1)
            move(fd, 0, 320, 5)
            emit(fd, 3, 57, -1)
            emit(fd, 1, 330, 0)
        else:
            emit(fd, 2, 0, 15)
        sync(fd)
    finally:
        os.close(fd)


try:
    configure(idle_timeout_ms=8000)
    pointer(False)
    time.sleep(1)
    check('On')
    for name, action in [('mouse', lambda: pointer(False)), ('touch', lambda: pointer(True)),
                         ('landscape', lambda: rotate('90')), ('inverted', lambda: rotate('180')),
                         ('portrait', lambda: rotate('normal'))]:
        time.sleep(4)
        check('On')
        action()
        # Cross the preceding 8 s deadline without crossing the new one.
        time.sleep(4.5)
        check('On')
        print(name, 'reset OK', flush=True)
        if name != 'portrait':
            pointer(False)
    configure(proximity_exit_raw=1, proximity_enter_raw=2)
    time.sleep(11)
    check('On')
    configure(proximity_enter_raw=original['proximity_enter_raw'], proximity_exit_raw=original['proximity_exit_raw'])
    time.sleep(5)
    check('On')
    time.sleep(6)
    check('Off')
    print('presence hold and expiry OK')
finally:
    configure(**original)
    rotate('normal')
