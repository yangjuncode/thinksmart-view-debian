#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the Gallery flower clip on an idle upright 800x1280 desktop."""
import fcntl
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time

from multitouch import emit, move, output, sync


def tap_play():
    fd = os.open('/dev/uinput', os.O_WRONLY | os.O_NONBLOCK)
    try:
        for option, value in [(100, 1), (100, 3), (101, 330), (110, 1)]:
            fcntl.ioctl(fd, 0x40045500 + option, value)
        axes = [0] * 256
        for axis, maximum in [(0, 799), (1, 1279), (47, 4), (53, 799), (54, 1279), (57, 65535)]:
            fcntl.ioctl(fd, 0x40045567, axis)
            axes[axis] = maximum
        os.write(fd, struct.pack('80sHHHHI256i', b'TS Gallery', 3, 42, 42, 1, 0, *axes))
        fcntl.ioctl(fd, 0x5501)
        time.sleep(1)
        emit(fd, 1, 330, 1)
        emit(fd, 3, 47, 0)
        emit(fd, 3, 57, 1)
        move(fd, 0, 267, 355)
        emit(fd, 3, 57, -1)
        emit(fd, 1, 330, 0)
        sync(fd)
    finally:
        os.close(fd)


def run():
    if 'Transform: normal' not in output('wlr-randr'):
        raise SystemExit('Requires upright portrait')
    logs = Path(tempfile.mkdtemp(prefix='gallery-loop-'))
    print('Graphs and logs', logs, flush=True)
    env = dict(os.environ, NSGO_GALLERY_OPEN='Video', GTK_A11Y='none', GDK_BACKEND='wayland',
               GST_DEBUG_DUMP_DOT_DIR=str(logs), GST_DEBUG='2,v4l2videodec:6', GST_DEBUG_NO_COLOR='1')
    subprocess.run(['wtype', '-k', 'Shift_L'], check=True)
    frames = []
    with (logs / 'gallery.log').open('wb') as log:
        proc = subprocess.Popen(['/opt/nsgo-gallery/gallery', '--nsgo-lang=zh-Hans'], env=env,
                                stdout=log, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 25
            while not list(logs.glob('*READY_PAUSED.dot')):
                if proc.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError('Gallery did not reach initial pause')
                time.sleep(.2)
            tap_play()
            for _ in range(46):
                if proc.poll() is not None:
                    raise RuntimeError('Gallery exited early')
                crop = subprocess.check_output(['grim', '-g', '400,165 220x125', '-t', 'ppm', '-'], timeout=5)
                frames.append(hashlib.sha256(crop).hexdigest())
                time.sleep(1)
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
    plays = sum(b'v4l2h264dec' in p.read_bytes().lower() for p in logs.glob('*PAUSED_PLAYING.dot'))
    decoded = (logs / 'gallery.log').read_bytes().count(b'Got buffer for frame number')
    print('Hardware starts', plays, 'decoded', decoded, 'distinct crops', len(set(frames)))
    if plays < 7 or decoded < 900 or len(set(frames)) < 15 or len(set(frames[-10:])) < 3:
        raise SystemExit('Insufficient repeated hardware playback or stalled video')


if __name__ == '__main__':
    run()
