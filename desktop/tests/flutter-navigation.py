#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run with the two-page Flutter test binary as the first argument on upright 81."""
import sys
import os
from pathlib import Path
import subprocess
import time

from multitouch import emit, move, output, sync
import fcntl
import struct

os.environ.setdefault('XDG_RUNTIME_DIR', '/run/user/0')
os.environ.setdefault('WAYLAND_DISPLAY', 'wayland-0')


def rotate(angle):
    subprocess.run(['wlr-randr', '--output', 'DSI-1', '--transform', angle], check=True)
    time.sleep(.8)


def frame(width, height):
    ppm = subprocess.check_output(['grim', '-t', 'ppm', '-o', 'DSI-1', '-'], timeout=4)
    magic, size, depth, pixels = ppm.split(b'\n', 3)
    assert (magic, size, depth) == (b'P6', f'{width} {height}'.encode(), b'255')
    assert len(pixels) == 3 * width * height
    return pixels


def gesture(angle, back=True):
    emit(fd, 1, 330, 1)
    emit(fd, 3, 47, 0)
    emit(fd, 3, 57, 1)
    for d in (range(5, 127, 15) if back else (400,)):
        x, y = (d, 320) if back else (320, d)
        physical = {'normal': (x, y), '90': (y, 1279-x), '180': (799-x, 1279-y), '270': (799-y, x)}
        move(fd, 0, *physical[angle])
    emit(fd, 3, 57, -1)
    emit(fd, 1, 330, 0)
    sync(fd)
    time.sleep(.55)


if 'Transform: normal' not in output('wlr-randr') or Path('/etc/thinksmart/rotation.conf').read_text().strip() != 'mode=auto':
    raise SystemExit('Upright auto mode required')
fd = os.open('/dev/uinput', os.O_WRONLY | os.O_NONBLOCK)
try:
    for option, value in [(100, 1), (100, 3), (101, 330), (110, 1)]:
        fcntl.ioctl(fd, 0x40045500 + option, value)
    axes = [0] * 256
    for axis, maximum in [(0, 799), (1, 1279), (47, 4), (53, 799), (54, 1279), (57, 65535)]:
        fcntl.ioctl(fd, 0x40045567, axis)
        axes[axis] = maximum
    os.write(fd, struct.pack('80sHHHHI256i', b'TS flutter', 3, 42, 42, 1, 0, *axes))
    fcntl.ioctl(fd, 0x5501)
    with subprocess.Popen([sys.argv[1]]) as player:
        def check(color, fraction=.92):
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                assert player.poll() is None
                pixels = frame(w, h)
                coverage = pixels.count(bytes.fromhex(color)) / (w*h)
                if coverage > fraction:
                    return
                time.sleep(.25)
            raise RuntimeError((angle, color, coverage))

        try:
            time.sleep(2)
            subprocess.run(['wtype', '-k', 'Shift_L'], check=True)
            for angle in ('normal', '90', '180', '270', 'normal'):
                rotate(angle)
                w, h = (800, 1280) if angle in ('normal', '180') else (1280, 800)
                check('00cc66')
                gesture(angle, False)
                check('cc0066')
                gesture(angle)
                if '--navigation' in sys.argv[2:]:
                    check('00cc66')
                    gesture(angle)
                check('101c30', .25)
                gesture(angle)
                if '--navigation' not in sys.argv[2:]:
                    check('cc0066')
                    gesture(angle, False)
                check('00cc66')
                print(angle, 'Flutter route popped' if '--navigation' in sys.argv else 'Flutter page preserved', flush=True)
        finally:
            if player.poll() is None:
                player.terminate()
finally:
    os.close(fd)
    rotate('normal')
