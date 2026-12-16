#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the live Shell with a fullscreen, moving 16:9 test signal on upright 81."""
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


def verify_video(width, height):
    border = (height - width * 9 // 16) // 2
    n = width * border * 3
    pixels = frame(width, height)
    assert not any(pixels[:n]) and not any(pixels[-n:]), 'Letterbox obscured'
    picture = pixels[n:-n]
    green = picture.count(bytes((0, 204, 102)))
    assert green > width * (height - 2 * border) * .95, (green, width, height)
    return picture


def gesture(angle, back):
    emit(fd, 1, 330, 1)
    emit(fd, 3, 47, 0)
    emit(fd, 3, 57, 1)
    for d in range(5, 127, 15):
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
    os.write(fd, struct.pack('80sHHHHI256i', b'TS fullscreen', 3, 42, 42, 1, 0, *axes))
    fcntl.ioctl(fd, 0x5501)
    command = ['gst-launch-1.0', '-q', 'videotestsrc', 'pattern=ball', 'num-buffers=450',
               'background-color=0xff00cc66', '!', 'video/x-raw,format=BGRx,width=640,height=360,framerate=15/1',
               '!', 'waylandsink', 'fullscreen=true']
    with subprocess.Popen(command) as player:
        try:
            time.sleep(1)
            subprocess.run(['wtype', '-k', 'Shift_L'], check=True)
            for angle in ('normal', '90', '180', '270', 'normal'):
                rotate(angle)
                w, h = (800, 1280) if angle in ('normal', '180') else (1280, 800)
                a = verify_video(w, h)
                time.sleep(.2)
                assert a != verify_video(w, h), 'Static frame'
                gesture(angle, False)
                top = frame(w, h)[:w * 80 * 3]
                assert top.count(bytes((16, 28, 48))) > w * 15, ('Toolbar missing', angle)
                gesture(angle, True)
                assert a != verify_video(w, h), 'No motion after dismissal'
                print(angle, w, h, 'video and toolbar OK', flush=True)
            assert player.wait(timeout=32) == 0
        finally:
            if player.poll() is None:
                player.terminate()
finally:
    os.close(fd)
    rotate('normal')
