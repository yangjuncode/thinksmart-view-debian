#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run in portrait with a visible app, no open panel, and the Shell in --diagnostics mode."""
import fcntl
import os
from pathlib import Path
import re
import struct
import subprocess
import time


def output(*args):
    return subprocess.check_output(args, text=True).strip()


def emit(fd, kind, code, value):
    os.write(fd, struct.pack('llHHi', 0, 0, kind, code, value))


def sync(fd):
    emit(fd, 0, 0, 0)
    time.sleep(0.045)


def move(fd, slot, x, y):
    emit(fd, 3, 47, slot)
    emit(fd, 3, 53, x)
    emit(fd, 3, 54, y)
    if slot == 0:
        emit(fd, 3, 0, x)
        emit(fd, 3, 1, y)
    sync(fd)


def swipe(fd, case):
    emit(fd, 1, 330, 1)
    emit(fd, 3, 47, 0)
    emit(fd, 3, 57, 10 * case)
    move(fd, 0, 320, 5)
    if case == 2:
        move(fd, 0, 320, 185)
    if case != 3:
        emit(fd, 3, 47, 1)
        emit(fd, 3, 57, 10 * case + 1)
        move(fd, 1, 520, 5)
    for y in range(190 if case == 2 else 35, 255, 25):
        move(fd, 0, 320, y)
    if case != 3:
        emit(fd, 3, 47, 1)
        emit(fd, 3, 57, -1)
        sync(fd)
    emit(fd, 3, 47, 0)
    emit(fd, 3, 57, -1)
    emit(fd, 1, 330, 0)
    sync(fd)


def main():
    pid = output('systemctl', '--user', 'show', 'thinksmart-shell', '-p', 'MainPID', '--value')
    if b'--diagnostics' not in Path('/proc', pid, 'cmdline').read_bytes():
        raise SystemExit('Start the Shell with --diagnostics first')
    if 'Transform: normal' not in output('wlr-randr'):
        raise SystemExit('Portrait required')
    fd = os.open('/dev/uinput', os.O_WRONLY | os.O_NONBLOCK)
    try:
        for option, value in [(100, 1), (100, 3), (101, 330), (110, 1)]:
            fcntl.ioctl(fd, 0x40045500 + option, value)
        axes = [0] * 256
        for axis, maximum in [(0, 799), (1, 1279), (47, 4), (53, 799), (54, 1279), (57, 65535)]:
            fcntl.ioctl(fd, 0x40045567, axis)
            axes[axis] = maximum
        os.write(fd, struct.pack('80sHHHHI256i', b'TS multi test', 3, 42, 42, 1, 0, *axes))
        fcntl.ioctl(fd, 0x5501)
        time.sleep(1)
        for case in (1, 2, 3):
            start = '@%.6f' % time.time()
            swipe(fd, case)
            time.sleep(1)
            log = output('journalctl', '--user', '_PID=' + pid, '--since', start, '-o', 'cat')
            panels = re.findall(r'panel=([0-9]+)', log)
            expected = ['5'] if case == 3 else []
            if panels != expected:
                raise SystemExit(f'case {case}: panel sequence {panels}, expected {expected}')
            print(f'case {case} passed')
    finally:
        os.close(fd)


if __name__ == '__main__':
    main()
